#include "renut_engine/gpu/backend/lsfg_present.h"
#include "renut_engine/gpu/banjo_renut_tuning.h"

#include <plume_deko3d.h>
#include <deko3d.h>
#include <lsfg/backend/binding.hpp>
#include <lsfg/backend/cache_load.hpp>
#include <lsfg/backend/layout.hpp>
#include <lsfg/backend/schedule.hpp>
#include <lsfg/common/cache_format.hpp>
#include <lsfg/common/cache_store.hpp>
#include <lsfg/common/dksh.hpp>
#include <lsfg/common/error.hpp>
#include <lsfg/common/image_graph.hpp>
#include <rex/cvar.h>
#include <rex/filesystem.h>
#include <rex/logging.h>
#include <switch.h>
#include <sys/stat.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <condition_variable>
#include <cstdio>
#include <deque>
#include <mutex>
#include <thread>
#include <cstring>
#include <memory>
#include <span>
#include <stdexcept>
#include <string>
#include <vector>

REXCVAR_DEFINE_INT32(renut_lsfg_mode, 0, "Renut",
                     "Frame generation (LSFG), one generated frame per real one: 1 the real frames held at 30 (60 "
                     "shown), 2 at 25 (50 shown), 3 at 20 (40 shown); 0 off (the default since r111). Renut's menu "
                     "changes it at once")
    .range(0, 3);
REXCVAR_DEFINE_BOOL(renut_lsfg_performance, true, "Renut",
                    "LSFG's light (performance) network, as colosia-nx runs it");
REXCVAR_DEFINE_INT32(renut_lsfg_flow, 4, "Renut",
                     "LSFG's flow scale divisor (1, 2 or 4; colosia-nx: 4)")
    .range(1, 4);
REXCVAR_DEFINE_INT32(renut_lsfg_dump, 0, "Renut",
                     "LSFG check: this many dumps (from 2 minutes on, one every 10 s) of the previous real, the generated and the new real "
                     "picture into the port's folder, lsfgdump (raw RGBA, w and h first)")
    .range(0, 10);
REXCVAR_DEFINE_STRING(renut_lsfg_folder, "sdmc:/config/lsfg", "Renut",
                      "LSFG's shared folder: its shader cache is read from <folder>/Cache/Deko3D/Performance and /Quality "
                      "first (one copy for every port and emulator), then from the port's own lsfg/Cache. \"\": the "
                      "port's own folder only")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_BOOL(renut_lsfg_low_latency, true, "Renut",
                    "LSFG: the game's frame limiter holds its real frames at 30, 25 or 20 (no frame queued behind the one "
                    "on screen). false: the present thread and the display hold them, as before (one more interval of "
                    "latency)")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_INT32(renut_lsfg_max_height, 720, "Renut",
                     "The generator works at the output size up to this many lines (docked 1080p: 1280x720, blitted)")
    .range(360, 1080);

#if defined(RENUT_LSFG_WITHOUT_MENU)
namespace blur {
inline std::atomic<bool> g_renut_game_menu_open{false};
}
static int BlurFrameCapNow() { return 0; }
inline std::atomic<int> g_renut_lsfg_hold_fps{0};
#else
namespace blur {
extern std::atomic<bool> g_renut_game_menu_open;
}
int BlurFrameCapNow();
extern std::atomic<int> g_renut_lsfg_hold_fps;
#endif

namespace renut::gpu::lsfg_present {
namespace {

namespace backend = ::lsfg::backend;
namespace graph = ::lsfg::graph;

constexpr uint32_t kDescriptorSize = sizeof(DkImageDescriptor);
static_assert(sizeof(DkImageDescriptor) == sizeof(DkSamplerDescriptor));
static_assert(backend::uniform_buffer_stride % DK_UNIFORM_BUF_ALIGNMENT == 0);
static_assert(backend::max_texture_slots <= DK_NUM_TEXTURE_BINDINGS);
static_assert(backend::max_storage_slots <= DK_NUM_IMAGE_BINDINGS);
constexpr uint64_t kMemoryBudget = 128ull * 1024 * 1024;
constexpr uint8_t kHazardRead = 1, kHazardWritten = 2;
constexpr uint32_t kSlices = 4, kSliceSize = 256 * 1024;

std::string PortFolder() {
  return rex::filesystem::GetExecutableFolder().generic_string();
}
std::vector<std::string> CacheDirectories(bool performance) {
  const char *mode = performance ? "/Performance" : "/Quality";
  std::vector<std::string> dirs;
  std::string shared = REXCVAR_GET(renut_lsfg_folder);
  while (!shared.empty() && (shared.back() == '/' || shared.back() == '\\'))
    shared.pop_back();
  if (!shared.empty())
    dirs.push_back(shared + "/Cache/Deko3D" + mode);
  dirs.push_back(PortFolder() + "/lsfg/Cache" + mode);
  return dirs;
}

[[noreturn]] void Fail(const std::string &why) { throw std::runtime_error(why); }
std::string Name(::lsfg::ErrorCode code) { return std::string(::lsfg::error_name(code)); }

uint32_t AlignUp(uint32_t v, uint32_t a) { return (v + a - 1) & ~(a - 1); }

struct Block {
  DkMemBlock block = nullptr;
  Block() = default;
  Block(DkDevice dev, uint32_t size, uint32_t flags) {
    DkMemBlockMaker m;
    dkMemBlockMakerDefaults(&m, dev, AlignUp(std::max<uint32_t>(size, 1), DK_MEMBLOCK_ALIGNMENT));
    m.flags = flags;
    block = dkMemBlockCreate(&m);
    if (!block)
      Fail("out of memory");
  }
  ~Block() {
    if (block)
      dkMemBlockDestroy(block);
  }
  Block(const Block &) = delete;
  Block &operator=(const Block &) = delete;
  void *cpu() const { return dkMemBlockGetCpuAddr(block); }
  DkGpuAddr gpu() const { return dkMemBlockGetGpuAddr(block); }
};

DkImageFormat FormatOf(graph::Format format) {
  switch (format) {
    case graph::Format::rgba8: return DkImageFormat_RGBA8_Unorm;
    case graph::Format::r8: return DkImageFormat_R8_Unorm;
    case graph::Format::rgba16f: return DkImageFormat_RGBA16_Float;
  }
  return DkImageFormat_None;
}

void DescribeSampler(uint32_t index, DkSampler *sampler) {
  dkSamplerDefaults(sampler);
  sampler->minFilter = DkFilter_Linear;
  sampler->magFilter = DkFilter_Linear;
  sampler->mipFilter = DkMipFilter_Linear;
  const bool edge = index == uint32_t(graph::Sampler::edge) || index == backend::introduced_sampler;
  for (DkWrapMode &mode : sampler->wrapMode)
    mode = edge ? DkWrapMode_ClampToEdge : DkWrapMode_ClampToBorder;
  if (index == uint32_t(graph::Sampler::border_white))
    for (auto &channel : sampler->borderColor)
      channel.value_f = 1.0f;
}

struct OwnImage {
  std::unique_ptr<Block> memory;
  DkImageLayout layout{};
  DkImage image{};
  uint32_t w = 0, h = 0;
  OwnImage(DkDevice dev, uint32_t width, uint32_t height, DkImageFormat format = DkImageFormat_RGBA8_Unorm)
      : w(width), h(height) {
    DkImageLayoutMaker m;
    dkImageLayoutMakerDefaults(&m, dev);
    m.flags = DkImageFlags_UsageRender | DkImageFlags_Usage2DEngine |
              (format == DkImageFormat_RGBA8_Unorm ? uint32_t(DkImageFlags_UsageLoadStore) : 0u);
    m.format = format;
    m.dimensions[0] = width;
    m.dimensions[1] = height;
    dkImageLayoutInitialize(&layout, &m);
    memory = std::make_unique<Block>(dev, uint32_t(dkImageLayoutGetSize(&layout)),
                                     DkMemBlockFlags_GpuCached | DkMemBlockFlags_Image | DkMemBlockFlags_ZeroFillInit);
    dkImageInitialize(&image, &layout, memory->block, 0);
  }
};

class FrameGen {
 public:
  FrameGen(DkDevice dev, uint32_t width, uint32_t height, uint32_t flow, bool performance, uint32_t generated_frames)
      : device_(dev), w_(width), h_(height) {
    config_.performance = performance;
    config_.generated_frames = std::clamp(generated_frames, 1u, graph::max_generated_frames);
    config_.flow_numerator = 1;
    config_.flow_denominator = flow >= 3 ? 4u : flow >= 2 ? 2u : 1u;

    auto code = ::lsfg::ErrorCode{};
    std::string tried;
    bool read = false;
    for (const std::string &dir : CacheDirectories(performance)) {
      code = ::lsfg::cache::read(dir.c_str(), cache_);
      if (::lsfg::succeeded(code)) {
        REXLOG_INFO("[lsfg] shader cache from {}", dir);
        read = true;
        break;
      }
      tried += (tried.empty() ? "" : ", ") + dir;
    }
    if (!read)
      Fail("shader cache not readable (" + Name(code) + "): prepare it from your own Lossless.dll into "
           "sdmc:/config/lsfg/Cache/Deko3D (the web installer does it; tried " + tried + ")");
    if (const auto code = graph::build(config_, cache_.graph); !::lsfg::succeeded(code))
      Fail("no chain for this configuration (" + Name(code) + ")");
    ::lsfg::cache::describe(cache_.header, cache_.graph);
    {
      std::vector<::lsfg::cache::PassEntry> passes;
      std::vector<::lsfg::cache::SlotEntry> slots;
      for (const auto &pass : cache_.passes) {
        auto entry = pass.entry;
        entry.slot_first = uint32_t(slots.size());
        passes.push_back(entry);
        slots.insert(slots.end(), pass.slots.begin(), pass.slots.end());
      }
      if (const auto code = ::lsfg::cache::validate(cache_.header, passes, slots, cache_.graph); !::lsfg::succeeded(code))
        Fail("the prepared shaders do not fit this configuration (" + Name(code) + ")");
    }
    if (const auto code = backend::schedule(cache_.graph, schedule_); !::lsfg::succeeded(code))
      Fail("the chain cannot be scheduled (" + Name(code) + ")");
    if (schedule_.cycle == 0)
      Fail("an empty schedule");

    {
      std::vector<uint32_t> offsets;
      backend::Arena arena;
      for (const auto &pass : cache_.passes) {
        ::lsfg::dksh::FileHeader header;
        std::memcpy(&header, pass.dksh.data(), sizeof(header));
        offsets.push_back(arena.place(header.code_size, DK_SHADER_CODE_ALIGNMENT));
      }
      (void)arena.place(DK_SHADER_CODE_UNUSABLE_SIZE, 1);
      if (arena.overflowed())
        Fail("its shaders do not fit in one code block");
      code_ = std::make_unique<Block>(device_, uint32_t(arena.block_size()),
                                      DkMemBlockFlags_CpuUncached | DkMemBlockFlags_GpuCached | DkMemBlockFlags_Code);
      auto *bytes = static_cast<uint8_t *>(code_->cpu());
      shaders_.assign(cache_.passes.size(), DkShader{});
      for (size_t i = 0; i < cache_.passes.size(); ++i) {
        const auto &pass = cache_.passes[i];
        ::lsfg::dksh::FileHeader header;
        std::memcpy(&header, pass.dksh.data(), sizeof(header));
        std::memcpy(bytes + offsets[i], pass.dksh.data() + header.control_size, header.code_size);
        DkShaderMaker maker;
        dkShaderMakerDefaults(&maker, code_->block, offsets[i]);
        maker.control = pass.dksh.data();
        dkShaderInitialize(&shaders_[i], &maker);
        ::lsfg::dksh::ComputeProgram program;
        if (::lsfg::succeeded(::lsfg::dksh::validate(
                std::span<const std::uint8_t>(pass.dksh.data(), pass.dksh.size()), program)))
          max_scratch_ = std::max(max_scratch_, program.per_warp_scratch_bytes);
        if (!dkShaderIsValid(&shaders_[i]))
          Fail("one of its shaders would not load");
      }
    }

    if (max_scratch_ > (64u << 10))
      Fail("its shaders need " + std::to_string(max_scratch_) + " bytes of scratch a warp, the queue has 65536");
    const backend::Request request{
        .config = config_,
        .precision = ::lsfg::cache::Precision::high,
        .output = {width, height},
        .memory_budget_bytes = kMemoryBudget,
    };
    backend::Rejection why;
    if (!backend::accept(cache_, request, plan_, why))
      Fail("the chain cannot run at " + std::to_string(width) + "x" + std::to_string(height) + " (" +
           std::string(why.reason) + ")");
    if (const auto code = backend::describe(cache_.graph, layout_); !::lsfg::succeeded(code))
      Fail("its descriptors cannot be laid out (" + Name(code) + ")");
    for (uint32_t d = 0; d < cache_.graph.dispatches.size(); ++d)
      for (uint32_t phase = 0; phase < cache_.graph.dispatches[d].variant_count; ++phase) {
        backend::DispatchBinding binding;
        if (const auto code = backend::bind(cache_, plan_, layout_, d, phase, binding); !::lsfg::succeeded(code))
          Fail("dispatch " + std::to_string(d) + " cannot be bound (" + Name(code) + ")");
      }

    const size_t count = plan_.images.size();
    std::vector<DkImageLayout> layouts(count);
    std::vector<uint32_t> offsets(count, 0);
    std::vector<bool> owned(count, false);
    images_.assign(count, DkImage{});
    chain_.assign(count, nullptr);
    backend::Arena arena;
    for (uint32_t i = 0; i < count; ++i) {
      const auto &image = plan_.images[i];
      if (image.role == graph::ImageRole::history || image.role == graph::ImageRole::generated) {
        auto made = std::make_unique<OwnImage>(device_, image.extent.width, image.extent.height);
        chain_[i] = &made->image;
        if (image.role == graph::ImageRole::history) {
          if (i >= graph::history_image_count)
            Fail("a history image out of place");
          history_[i] = std::move(made);
        } else {
          if (i != graph::history_image_count + generated_.size())
            Fail("a generated image out of place");
          generated_.push_back(std::move(made));
        }
        continue;
      }
      DkImageLayoutMaker maker;
      dkImageLayoutMakerDefaults(&maker, device_);
      maker.flags = DkImageFlags_UsageLoadStore | (image.extent.height <= 8 ? DkImageFlags_CustomTileSize : 0u);
      maker.tileSize = DkTileSize_OneGob;
      maker.format = FormatOf(image.format);
      maker.dimensions[0] = image.extent.width;
      maker.dimensions[1] = image.extent.height;
      dkImageLayoutInitialize(&layouts[i], &maker);
      offsets[i] = arena.place(dkImageLayoutGetSize(&layouts[i]), dkImageLayoutGetAlignment(&layouts[i]));
      owned[i] = true;
    }
    if (!history_[0] || !history_[1] || generated_.size() != config_.generated_frames)
      Fail("unexpected history / output images");
    if (arena.overflowed())
      Fail("its images do not fit in one memory block");
    image_memory_ = std::make_unique<Block>(device_, uint32_t(arena.block_size()),
                                            DkMemBlockFlags_GpuCached | DkMemBlockFlags_Image | DkMemBlockFlags_ZeroFillInit);
    for (uint32_t i = 0; i < count; ++i)
      if (owned[i]) {
        dkImageInitialize(&images_[i], &layouts[i], image_memory_->block, offsets[i]);
        chain_[i] = &images_[i];
      }

    image_descriptors_ = layout_.image_descriptors;
    image_set_ = std::make_unique<Block>(device_, image_descriptors_ * kDescriptorSize,
                                         DkMemBlockFlags_CpuUncached | DkMemBlockFlags_GpuCached);
    sampler_set_ = std::make_unique<Block>(device_, backend::sampler_descriptor_count * kDescriptorSize,
                                           DkMemBlockFlags_CpuUncached | DkMemBlockFlags_GpuCached);
    auto *table = static_cast<uint8_t *>(image_set_->cpu());
    for (uint32_t i = 0; i < layout_.images.size(); ++i) {
      const auto &entry = layout_.images[i];
      if (i >= chain_.size() || !chain_[i])
        continue;
      DkImageView view;
      dkImageViewDefaults(&view, chain_[i]);
      if (entry.sampled != backend::no_descriptor)
        dkImageDescriptorInitialize(reinterpret_cast<DkImageDescriptor *>(table + entry.sampled * kDescriptorSize), &view,
                                    false, false);
      if (entry.storage != backend::no_descriptor)
        dkImageDescriptorInitialize(reinterpret_cast<DkImageDescriptor *>(table + entry.storage * kDescriptorSize), &view,
                                    true, false);
    }
    auto *samplers = static_cast<uint8_t *>(sampler_set_->cpu());
    for (uint32_t i = 0; i < backend::sampler_descriptor_count; ++i) {
      DkSampler sampler;
      DescribeSampler(i, &sampler);
      dkSamplerDescriptorInitialize(reinterpret_cast<DkSamplerDescriptor *>(samplers + i * kDescriptorSize), &sampler);
    }
    if (plan_.uniform_buffers) {
      uniforms_ = std::make_unique<Block>(device_, plan_.uniform_buffers * backend::uniform_buffer_stride,
                                          DkMemBlockFlags_CpuUncached | DkMemBlockFlags_GpuCached);
      auto *u = static_cast<uint8_t *>(uniforms_->cpu());
      for (uint32_t i = 0; i < plan_.uniform_buffers; ++i) {
        const graph::ConstantBuffer contents = graph::constant_buffer(i, config_);
        std::memcpy(u + i * backend::uniform_buffer_stride, &contents, sizeof(contents));
      }
    }
    hazards_.assign(cache_.graph.images.size(), 0);
    hazard_images_.reserve(cache_.graph.images.size());
    REXLOG_INFO("[lsfg] ready {}x{} {} flow 1/{} x{}: {} passes, {} dispatches, cycle {}, warmup {}, {:.1f} MiB own, scratch {}",
                width, height, performance ? "performance" : "quality", config_.flow_denominator,
                config_.generated_frames + 1, cache_.passes.size(), cache_.graph.dispatches.size(), schedule_.cycle,
                schedule_.warmup_frames, double(arena.used()) / 1048576.0, max_scratch_);
  }

  const DkImage &Input() const { return history_[phase_ % graph::history_image_count]->image; }
  const DkImage &History(uint32_t i) const { return history_[i % graph::history_image_count]->image; }
  uint32_t Phase() const { return phase_; }
  const DkImage &Generated(uint32_t i) const { return generated_.at(i)->image; }
  uint32_t GeneratedCount() const { return uint32_t(generated_.size()); }
  uint32_t width() const { return w_; }
  uint32_t height() const { return h_; }
  uint32_t flow() const { return config_.flow_denominator; }
  bool performance() const { return config_.performance; }
  void Reset() { frames_since_reset_ = 0; }
  bool Ready() const { return frames_since_reset_ > schedule_.warmup_frames; }

  bool RecordInput(DkCmdBuf cmd) {
    dkCmdBufBindImageDescriptorSet(cmd, image_set_->gpu(), image_descriptors_);
    dkCmdBufBindSamplerDescriptorSet(cmd, sampler_set_->gpu(), backend::sampler_descriptor_count);
    dkCmdBufBarrier(cmd, DkBarrier_Full, DkInvalidateFlags_Image | DkInvalidateFlags_Descriptors);
    for (const uint32_t image : hazard_images_)
      hazards_[image] = 0;
    hazard_images_.clear();
    for (uint32_t d = 0; d < cache_.graph.dispatches.size(); ++d)
      Record(cmd, d);
    dkCmdBufBarrier(cmd, DkBarrier_Full, DkInvalidateFlags_Image | DkInvalidateFlags_Descriptors);
    phase_ = (phase_ + 1) % schedule_.cycle;
    ++frames_since_reset_;
    return Ready();
  }

 private:
  DkDevice device_;
  uint32_t w_, h_;
  graph::Config config_;
  ::lsfg::cache::Loaded cache_;
  backend::Schedule schedule_;
  backend::Plan plan_;
  backend::DescriptorLayout layout_;
  std::unique_ptr<Block> code_, image_memory_, image_set_, sampler_set_, uniforms_;
  std::vector<DkShader> shaders_;
  std::vector<DkImage> images_;
  std::vector<const DkImage *> chain_;
  std::array<std::unique_ptr<OwnImage>, 2> history_;
  std::vector<std::unique_ptr<OwnImage>> generated_;
  std::vector<uint8_t> hazards_;
  std::vector<uint32_t> hazard_images_;
  uint32_t image_descriptors_ = 0, phase_ = 0, frames_since_reset_ = 0;
  uint32_t max_scratch_ = 0;

  void Barrier(DkCmdBuf cmd, uint32_t invalidate) {
    dkCmdBufBarrier(cmd, DkBarrier_Primitives, invalidate);
    for (const uint32_t image : hazard_images_)
      hazards_[image] = 0;
    hazard_images_.clear();
  }
  void Mark(uint32_t image, uint8_t hazard) {
    if (hazards_[image] == 0)
      hazard_images_.push_back(image);
    hazards_[image] |= hazard;
  }
  void Record(DkCmdBuf cmd, uint32_t dispatch) {
    backend::DispatchBinding binding;
    if (const auto code = backend::bind(cache_, plan_, layout_, dispatch, phase_, binding); !::lsfg::succeeded(code))
      Fail("dispatch " + std::to_string(dispatch) + " cannot be bound (" + Name(code) + ")");
    bool wait = false;
    uint32_t invalidate = 0;
    for (uint32_t i = 0; i < binding.texture_count; ++i)
      if (hazards_[binding.textures[i].image] & kHazardWritten) {
        wait = true;
        invalidate |= DkInvalidateFlags_Image;
      }
    for (uint32_t i = 0; i < binding.storage_count; ++i)
      if (hazards_[binding.storages[i].image] != 0)
        wait = true;
    if (wait)
      Barrier(cmd, invalidate);
    for (uint32_t i = 0; i < binding.texture_count; ++i)
      Mark(binding.textures[i].image, kHazardRead);
    for (uint32_t i = 0; i < binding.storage_count; ++i)
      Mark(binding.storages[i].image, kHazardWritten);
    const DkShader *shader = &shaders_[binding.pass];
    dkCmdBufBindShaders(cmd, DkStageFlag_Compute, &shader, 1);
    std::array<DkResHandle, backend::max_texture_slots> textures{};
    uint32_t texture_slots = 0;
    for (uint32_t i = 0; i < binding.texture_count; ++i) {
      const auto &t = binding.textures[i];
      textures[t.slot] = dkMakeTextureHandle(t.descriptor, t.sampler);
      texture_slots = std::max(texture_slots, t.slot + 1);
    }
    if (texture_slots)
      dkCmdBufBindTextures(cmd, DkStage_Compute, 0, textures.data(), texture_slots);
    std::array<DkResHandle, backend::max_storage_slots> storages{};
    uint32_t storage_slots = 0;
    for (uint32_t i = 0; i < binding.storage_count; ++i) {
      const auto &st = binding.storages[i];
      storages[st.slot] = dkMakeImageHandle(st.descriptor);
      storage_slots = std::max(storage_slots, st.slot + 1);
    }
    if (storage_slots)
      dkCmdBufBindImages(cmd, DkStage_Compute, 0, storages.data(), storage_slots);
    if (binding.uniform_slot != backend::no_slot)
      dkCmdBufBindUniformBuffer(cmd, DkStage_Compute, binding.uniform_slot,
                                uniforms_->gpu() + binding.uniform_buffer * backend::uniform_buffer_stride,
                                backend::uniform_buffer_stride);
    dkCmdBufDispatchCompute(cmd, binding.groups_x, binding.groups_y, 1);
  }
};


struct Job {
  uint32_t k = 0;
  uint32_t gens = 0;
  int interval_gen = 1, interval_real = 1;
  double step_ns = 0;
  bool hold = false;
};
constexpr uint32_t kMaxGens = 1;

struct State {
  DkDevice device = nullptr;
  DkQueue queue = nullptr;
  DkCmdBuf cmd = nullptr;
  std::unique_ptr<Block> commands;
  DkFence fences[kSlices]{};
  bool fence_used[kSlices]{};
  uint32_t slice = 0;
  std::unique_ptr<FrameGen> gen;
  uint32_t failed_key = 0;
  uint64_t last_ns = 0;
  double real_ema_ns = 0;
  uint64_t real = 0, shown = 0, report_ns = 0;
  std::unique_ptr<Block> dump;
  uint32_t dump_w = 0, dump_h = 0;
  std::unique_ptr<OwnImage> disp_real[2], disp_gen[2][kMaxGens];
  DkImageFormat disp_format = DkImageFormat_None;
  DkFence ready[2]{};
  DkFence done[2]{};
  bool done_used[2]{};
  uint32_t next_k = 0;
  plume::Deko3DSwapChain *swap = nullptr;
  DkQueue present_queue = nullptr;
  DkCmdBuf present_cmd = nullptr;
  std::unique_ptr<Block> present_commands;
  std::mutex mutex;
  std::condition_variable cv;
  std::deque<Job> jobs;
  bool busy[2]{};
  bool active = false;
  int interval_now = 1;
};
State g_state;

uint64_t NowNs() { return armTicksToNs(armGetSystemTick()); }

void Blit(DkCmdBuf cmd, const DkImage &src, uint32_t sw, uint32_t sh, const DkImage &dst, uint32_t dw, uint32_t dh) {
  DkImageView sv, dv;
  dkImageViewDefaults(&sv, &src);
  dkImageViewDefaults(&dv, &dst);
  const DkImageRect sr{0, 0, 0, sw, sh, 1}, dr{0, 0, 0, dw, dh, 1};
  dkCmdBufBlitImage(cmd, &sv, &sr, &dv, &dr, (sw == dw && sh == dh) ? 0u : uint32_t(DkBlitFlag_FilterLinear), 0);
}

void Copy(DkCmdBuf cmd, const DkImage &src, const DkImage &dst, uint32_t w, uint32_t h) {
  DkImageView sv, dv;
  dkImageViewDefaults(&sv, &src);
  dkImageViewDefaults(&dv, &dst);
  const DkImageRect r{0, 0, 0, w, h, 1};
  dkCmdBufCopyImage(cmd, &sv, &r, &dv, &r, 0);
}

void Submit(DkQueue queue, DkCmdBuf cmd) {
  const DkCmdList list = dkCmdBufFinishList(cmd);
  dkQueueSubmitCommands(queue, list);
}

void PresentWorker() {
  State &st = g_state;
  for (;;) {
    Job job;
    {
      std::unique_lock lock(st.mutex);
      st.cv.wait(lock, [&] { return !st.jobs.empty(); });
      job = st.jobs.front();
    }
    plume::Deko3DSwapChain *swap = st.swap;
    const uint32_t k = job.k;
    const uint32_t w = swap->width, h = swap->height;
    dkCmdBufClear(st.present_cmd);
    dkCmdBufAddMemory(st.present_cmd, st.present_commands->block, k * 64 * 1024, 64 * 1024);
    dkQueueWaitFence(st.present_queue, &st.ready[k]);
    const auto show = [&](const DkImage &from, int interval, bool generated) {
      const int target = dkQueueAcquireImage(st.present_queue, swap->swapchain);
      dkCmdBufBarrier(st.present_cmd, DkBarrier_Full, DkInvalidateFlags_Image);
      Copy(st.present_cmd, from, swap->textures[uint32_t(target)]->image, w, h);
      dkCmdBufBarrier(st.present_cmd, DkBarrier_Full, DkInvalidateFlags_Image);
      Submit(st.present_queue, st.present_cmd);
      if (interval != st.interval_now) {
        dkSwapchainSetSwapInterval(swap->swapchain, uint32_t(interval));
        st.interval_now = interval;
      }
      dkQueuePresentImage(st.present_queue, swap->swapchain, target);
      static uint64_t last = 0, start = 0;
      static uint32_t gens = 0, reals = 0, over25 = 0;
      static double sum_gen = 0, sum_real = 0, worst = 0;
      const uint64_t t = NowNs();
      if (last) {
        const double ms = double(t - last) / 1e6;
        (generated ? sum_gen : sum_real) += ms;
        worst = std::max(worst, ms);
        over25 += ms > 25.0;
      }
      (generated ? gens : reals) += 1;
      last = t;
      if (!start)
        start = t;
      if (t - start >= 10000000000ull) {
        const double sec = double(t - start) / 1e9;
        REXLOG_INFO("[lsfg pace] {:.0f} s: presented {:.1f} a second ({} generated, {} real); mean before a generated "
                    "{:.1f} ms, before a real {:.1f} ms; worst {:.1f} ms; {} over 25 ms",
                    sec, double(gens + reals) / sec, gens, reals, gens ? sum_gen / gens : 0.0,
                    reals ? sum_real / reals : 0.0, worst, over25);
        start = t;
        gens = reals = over25 = 0;
        sum_gen = sum_real = worst = 0;
      }
    };
    for (uint32_t g = 0; g < job.gens; ++g) {
      show(st.disp_gen[k][g]->image, job.interval_gen, true);
      const uint64_t shown_at = NowNs();
      const uint64_t until = shown_at + uint64_t(std::max(0.0, job.step_ns - 2e6));
      while (NowNs() < until)
        svcSleepThread(int64_t(std::min<uint64_t>(until - NowNs(), 1000000)));
    }
    show(st.disp_real[k]->image, job.interval_real, false);
    if (job.hold) {
      const uint64_t until = NowNs() + uint64_t(std::max(0.0, job.step_ns - 2e6));
      while (NowNs() < until)
        svcSleepThread(int64_t(std::min<uint64_t>(until - NowNs(), 1000000)));
    }
    dkQueueSignalFence(st.present_queue, &st.done[k], false);
    dkQueueFlush(st.present_queue);
    {
      std::lock_guard lock(st.mutex);
      st.jobs.pop_front();
      st.busy[k] = false;
      st.done_used[k] = true;
    }
    st.cv.notify_all();
  }
}

void EnsurePresentThread(DkDevice dev) {
  State &st = g_state;
  if (st.present_queue)
    return;
  DkQueueMaker qm;
  dkQueueMakerDefaults(&qm, dev);
  qm.flags = DkQueueFlags_Graphics;
  qm.commandMemorySize = DK_QUEUE_MIN_CMDMEM_SIZE;
  qm.flushThreshold = DK_QUEUE_MIN_CMDMEM_SIZE / 8;
  st.present_queue = dkQueueCreate(&qm);
  if (!st.present_queue)
    Fail("no present queue");
  DkCmdBufMaker m;
  dkCmdBufMakerDefaults(&m, dev);
  st.present_cmd = dkCmdBufCreate(&m);
  st.present_commands = std::make_unique<Block>(dev, 2 * 64 * 1024, DkMemBlockFlags_CpuUncached | DkMemBlockFlags_GpuCached);
  banjo::renut_gpu::StartLongLivedThread(&PresentWorker, 64 * 1024);
}

}

uint32_t Planned(bool, uint32_t swap_images) {
  const int mode = REXCVAR_GET(renut_lsfg_mode);
  static bool logged = false;
  if (!logged) {
    logged = true;
    REXLOG_INFO("[lsfg] mode {}, {} swap images", mode, swap_images);
  }
  if (mode <= 0 || blur::g_renut_game_menu_open.load(std::memory_order_relaxed)) {
    g_renut_lsfg_hold_fps.store(0, std::memory_order_relaxed);
    return 0;
  }
  const int cap = BlurFrameCapNow();
  if (cap > 0 && cap < 40) {
    g_renut_lsfg_hold_fps.store(0, std::memory_order_relaxed);
    return 0;
  }
  if (plume::Deko3DGetOptions().swapchainCompression) {
    static bool said = false;
    if (!said)
      REXLOG_WARN("[lsfg] off: it needs ssasr_present_uncompressed = true (swap images without hardware compression)");
    said = true;
    g_renut_lsfg_hold_fps.store(0, std::memory_order_relaxed);
    return 0;
  }
  return 1u;
}

bool Active() {
  std::lock_guard lock(g_state.mutex);
  return g_state.active;
}

void Drain() {
  State &st = g_state;
  {
    std::unique_lock lock(st.mutex);
    if (!st.active)
      return;
    st.cv.wait(lock, [&] { return st.jobs.empty() && !st.busy[0] && !st.busy[1]; });
    st.active = false;
  }
  dkQueueWaitIdle(st.present_queue);
  if (st.interval_now != 1 && st.swap && st.swap->swapchain) {
    dkSwapchainSetSwapInterval(st.swap->swapchain, 1);
    st.interval_now = 1;
  }
  if (st.gen)
    st.gen->Reset();
  st.last_ns = 0;
}

void SubmitFrame(plume::Deko3DSwapChain *swap, const DkImage &real) {
  State &st = g_state;
  DkDevice dev = swap->device->dk;
  DkQueue queue = swap->device->queue;
  const uint32_t ow = swap->width, oh = swap->height;
  if (!st.cmd) {
    st.device = dev;
    st.queue = queue;
    DkCmdBufMaker m;
    dkCmdBufMakerDefaults(&m, dev);
    st.cmd = dkCmdBufCreate(&m);
    st.commands = std::make_unique<Block>(dev, kSlices * kSliceSize,
                                          DkMemBlockFlags_CpuUncached | DkMemBlockFlags_GpuCached);
  }
  EnsurePresentThread(dev);

  const uint32_t k = st.next_k++ % 2;
  {
    std::unique_lock lock(st.mutex);
    st.cv.wait(lock, [&] { return !st.busy[k]; });
    st.swap = swap;
    st.active = true;
  }
  const DkImageFormat format = swap->textures[0]->format;
  if (!st.disp_real[k] || st.disp_real[k]->w != ow || st.disp_real[k]->h != oh || st.disp_format != format) {
    for (uint32_t j = 0; j < 2; ++j) {
      st.disp_real[j] = std::make_unique<OwnImage>(dev, ow, oh, format);
      for (uint32_t g = 0; g < kMaxGens; ++g)
        st.disp_gen[j][g] = std::make_unique<OwnImage>(dev, ow, oh, format);
    }
    st.disp_format = format;
  }

  const uint32_t max_h = uint32_t(REXCVAR_GET(renut_lsfg_max_height));
  uint32_t gw = ow, gh = oh;
  if (gh > max_h) {
    gw = (ow * max_h / oh) & ~1u;
    gh = max_h;
  }
  const bool perf = REXCVAR_GET(renut_lsfg_performance);
  const uint32_t flow = uint32_t(REXCVAR_GET(renut_lsfg_flow));
  const uint32_t gens_wanted = 1u;
  const uint32_t key = (gw << 18) ^ (gh << 4) ^ (perf ? 2u : 0u) ^ (flow << 24) ^ gens_wanted;
  if (st.gen && (st.gen->width() != gw || st.gen->height() != gh || st.gen->performance() != perf ||
                 st.gen->flow() != (flow >= 3 ? 4u : flow >= 2 ? 2u : 1u) || st.gen->GeneratedCount() != gens_wanted)) {
    dkQueueWaitIdle(queue);
    st.gen.reset();
  }
  if (!st.gen && st.failed_key != key) {
    try {
      st.gen = std::make_unique<FrameGen>(dev, gw, gh, flow, perf, gens_wanted);
    } catch (const std::exception &e) {
      st.failed_key = key;
      REXLOG_WARN("[lsfg] unavailable: {} (real frames only)", e.what());
    }
  }

  const uint64_t now = NowNs();
  if (st.last_ns) {
    const double d = std::min(100e6, double(now - st.last_ns));
    if (d >= 250e6 && st.gen)
      st.gen->Reset();
    st.real_ema_ns = st.real_ema_ns > 0 ? st.real_ema_ns * 0.85 + d * 0.15 : d;
  }
  st.last_ns = now;

  const uint32_t i = st.slice++ % kSlices;
  if (st.fence_used[i])
    dkFenceWait(&st.fences[i], -1);
  dkCmdBufClear(st.cmd);
  dkCmdBufAddMemory(st.cmd, st.commands->block, i * kSliceSize, kSliceSize);
  if (st.done_used[k])
    dkQueueWaitFence(queue, &st.done[k]);
  dkCmdBufBarrier(st.cmd, DkBarrier_Full, DkInvalidateFlags_Image | DkInvalidateFlags_L2Cache);
  Copy(st.cmd, real, st.disp_real[k]->image, ow, oh);
  bool ready = false;
  bool dumping = false;
  if (st.gen) {
    Blit(st.cmd, real, ow, oh, st.gen->Input(), gw, gh);
    const uint32_t phase_now = st.gen->Phase();
    ready = st.gen->RecordInput(st.cmd);
    static int dumps_left = -1;
    static uint64_t next_dump_ns = 0;
    if (dumps_left < 0) {
      dumps_left = REXCVAR_GET(renut_lsfg_dump);
      next_dump_ns = now + 120000000000ull;
    }
    if (ready && dumps_left > 0 && now >= next_dump_ns) {
      dumping = true;
      next_dump_ns = now + 10000000000ull;
      if (!st.dump || st.dump_w != gw || st.dump_h != gh) {
        st.dump = std::make_unique<Block>(dev, gw * gh * 12u, DkMemBlockFlags_CpuCached | DkMemBlockFlags_GpuCached);
        st.dump_w = gw;
        st.dump_h = gh;
      }
      const DkImage *images[3] = {&st.gen->History(phase_now + 1), &st.gen->Generated(0), &st.gen->History(phase_now)};
      for (int j = 0; j < 3; ++j) {
        DkImageView v;
        dkImageViewDefaults(&v, images[j]);
        const DkImageRect r{0, 0, 0, gw, gh, 1};
        const DkCopyBuf d{st.dump->gpu() + uint64_t(j) * gw * gh * 4u, gw * 4u, gw * gh * 4u};
        dkCmdBufCopyImageToBuffer(st.cmd, &v, &r, &d, 0);
      }
      dkCmdBufBarrier(st.cmd, DkBarrier_Full, DkInvalidateFlags_L2Cache);
      if (dumps_left > 0)
        --dumps_left;
      static int dump_index = 0;
      st.dump_w = gw | (uint32_t(dump_index++) << 24);
    }
    if (ready)
      for (uint32_t g = 0; g < st.gen->GeneratedCount() && g < kMaxGens; ++g)
        Blit(st.cmd, st.gen->Generated(g), gw, gh, st.disp_gen[k][g]->image, ow, oh);
  }
  dkCmdBufBarrier(st.cmd, DkBarrier_Full, DkInvalidateFlags_Image | DkInvalidateFlags_L2Cache);
  Submit(queue, st.cmd);
  dkQueueSignalFence(queue, &st.ready[k], true);
  dkQueueSignalFence(queue, &st.fences[i], false);
  st.fence_used[i] = true;
  dkQueueFlush(queue);
  if (dumping) {
    dkQueueWaitIdle(queue);
    const uint32_t index = st.dump_w >> 24;
    st.dump_w &= 0xFFFFFFu;
    armDCacheFlush(st.dump->cpu(), size_t(gw) * gh * 12u);
    const std::string dump_folder = PortFolder() + "/lsfgdump";
    mkdir(dump_folder.c_str(), 0777);
    const std::string path = dump_folder + "/d" + std::to_string(index) + ".rgba";
    if (FILE *f = std::fopen(path.c_str(), "wb")) {
      const uint32_t wh[2] = {gw, gh};
      std::fwrite(wh, sizeof(wh), 1, f);
      std::fwrite(st.dump->cpu(), 1, size_t(gw) * gh * 12u, f);
      std::fclose(f);
    }
    REXLOG_INFO("[lsfg] dump {} written (previous real, generated, new real; {}x{})", path, gw, gh);
  }

  constexpr double kRefreshNs = 1e9 / 60.0;
  Job job;
  job.k = k;
  job.gens = ready ? std::min(st.gen->GeneratedCount(), kMaxGens) : 0u;
  job.interval_real = 1;
  const int mode_now = REXCVAR_GET(renut_lsfg_mode);
  const double hold_ns = mode_now == 2 ? 1e9 / 25.0 : mode_now == 3 ? 1e9 / 20.0 : 0.0;
  static const bool low_latency = REXCVAR_GET(renut_lsfg_low_latency);
  const bool held = hold_ns > 0 && st.gen != nullptr;
  const int hold_fps = mode_now == 1 ? 30 : mode_now == 2 ? 25 : mode_now == 3 ? 20 : 0;
  g_renut_lsfg_hold_fps.store(low_latency && st.gen ? hold_fps : 0, std::memory_order_relaxed);
  job.hold = held && !low_latency;
  job.step_ns = std::max(st.real_ema_ns, hold_ns) / double(job.gens + 1);
  job.interval_gen = std::clamp(int(job.step_ns / kRefreshNs), 1, 4);
  {
    std::lock_guard lock(st.mutex);
    st.busy[k] = true;
    st.jobs.push_back(job);
  }
  st.cv.notify_all();
  ++st.real;
  st.shown += job.gens + 1;
  if (!st.report_ns)
    st.report_ns = now;
  if (now - st.report_ns >= 10000000000ull) {
    const double sec = double(now - st.report_ns) / 1e9;
    REXLOG_INFO("[lsfg] last {:.0f} s: {:.1f} real fps, {:.1f} shown (generated frame interval {})", sec,
                double(st.real) / sec, double(st.shown) / sec, job.interval_gen);
    st.real = st.shown = 0;
    st.report_ns = now;
  }
}

}
