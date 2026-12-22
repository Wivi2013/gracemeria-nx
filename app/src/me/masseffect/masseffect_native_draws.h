#pragma once

#include <rex/ui/vulkan/device.h>
#include "me_sample_count_contract.h"
#include "me_stencil_clear_ownership.h"

#include <array>
#include <atomic>
#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <utility>
#include <vector>

namespace rex::memory {
class Memory;
}

namespace masseffect::native {

static_assert(VK_SAMPLE_COUNT_1_BIT == 1 && VK_SAMPLE_COUNT_2_BIT == 2 &&
              VK_SAMPLE_COUNT_4_BIT == 4);

struct ShaderEntry;

struct ImageNative {
  VkImage image = VK_NULL_HANDLE;
  VkDeviceMemory memory = VK_NULL_HANDLE;
  uint32_t pool_block = 0xFFFFFFFFu;
  VkImageView view = VK_NULL_HANDLE;
  uint32_t width = 0;
  uint32_t height = 0;
  uint32_t guest_width = 0;
  uint32_t guest_height = 0;
  bool accepts_target_of_copy = true;
  VkFormat format = VK_FORMAT_UNDEFINED;
  VkSampleCountFlagBits sample_count = VK_SAMPLE_COUNT_1_BIT;
  uint8_t edram_format = 0;
  bool edram_depth = false;
  bool depth_float24_half = false;
  bool resolved_depth_guestspace = false;
  uint32_t resolved_guest_format = 0xFFFFFFFFu;
  uint16_t edram_base = 0;
  bool edram_64bpp = false;
  uint32_t raster_grid_x = 0;
  uint8_t edram_msaa_x = 0;
  uint8_t edram_msaa_y = 0;
  bool prepared = false;
  bool swap_rb = false;
  bool invalid_content = false;
  uint32_t resolved_base = 0;
  uint64_t edram4_epoch = 0;
  VkRect2D edram4_own{};
  bool edram4_exported = true;
  bool edram4_usa_stencil = false;
  uint8_t edram4_bits_stencil = 0;
};

inline constexpr uint32_t kGpuOther = 0;
inline constexpr uint32_t kGpuShadows = 1;
inline constexpr uint32_t kGpuScene = 2;
inline constexpr uint32_t kGpuMirror = 3;
inline constexpr uint32_t kGpu320 = 4;
inline constexpr uint32_t kGpuSmaller = 5;
inline constexpr uint32_t kGpuCopies = 6;
inline constexpr uint32_t kGpuCleared = 7;
inline constexpr uint32_t kGpuSceneNoDepth = 8;
inline constexpr uint32_t kGpuGapBetweenJobs = 9;
inline constexpr uint32_t kGpuEdramImport = 10;
inline constexpr uint32_t kGpuEdramExport = 11;
inline constexpr uint32_t kGpuEdramAlias = 12;
inline constexpr uint32_t kGpuEdramImport9 = 13;
inline constexpr uint32_t kGpuCategories = 14;

inline constexpr uint32_t kStagesDraw = 12;

class ContextTargets {
 public:
  virtual ~ContextTargets() = default;
  virtual VkCommandBuffer CommandsWork() = 0;
  virtual VkCommandBuffer CommandsUpload() = 0;
  virtual uint64_t GenerationCommands() const = 0;
  virtual ImageNative* TargetColor(uint32_t base, uint32_t format, uint32_t pitch) = 0;
  virtual ImageNative* TargetDepth(uint32_t base, uint32_t format, uint32_t pitch) = 0;
  virtual const ImageNative* ResolvedTexture(uint32_t address) = 0;
  virtual void GpuMemoryIsShort() {}
  virtual const ImageNative* ResolvedTextureForFetch(uint32_t address,
                                                     const uint32_t fetch[6],
                                                     const ImageNative& source) {
    (void)address;
    (void)fetch;
    return &source;
  }
  virtual bool SendAndWait() = 0;
  virtual bool WaitGpuOfTheAll() = 0;
  virtual void MarkGpu(uint32_t category) = 0;
  virtual void LabelMarkGpu(uint32_t label) { (void)label; }
  virtual void SplitMarkGpu(uint32_t label) { (void)label; }
  virtual void DescribeMarkGpu(uint64_t description) { (void)description; }
  virtual void CountDrawMarkGpu() {}

  virtual uint32_t BeginStats(uint32_t category) = 0;
  virtual void FinishStats(uint32_t index) = 0;

  virtual uint32_t BeginStatsDraw(uint32_t label, uint32_t category,
                                             uint32_t vs_more_one = 0) = 0;
  virtual void FinishStatsDraw(uint32_t index) = 0;
};

struct SubmissionDraw {
  const uint32_t* registers = nullptr;
  const ShaderEntry* vs = nullptr;
  const ShaderEntry* ps = nullptr;
  std::span<const uint32_t> vs_microcode;
  uint64_t vs_program_hash = 0;
  std::span<const uint32_t> ps_microcode;
  std::optional<uint32_t> edram_used_height_estimate;
  uint32_t tiles_once = 0;
  uint32_t tiles_window[3] = {};
  me::native::StencilClearOwnershipProof edram_stencil_clear;
  std::optional<std::array<int32_t, 4>> edram_overwrite_rect;
  const char* edram_proof_note = nullptr;
  uint32_t edram_overwrite_slots = 0;
  std::optional<float> edram_overwrite_depth;
  std::optional<std::array<float, 4>> edram_overwrite_color0;
  std::optional<std::array<int32_t, 4>> edram_stencil_replace_rect;
  std::optional<std::array<int32_t, 4>> edram_bounds_rect;
  std::array<std::array<int32_t, 4>, 8> edram_overwrite_rects{};
  uint32_t edram_overwrite_rect_count = 0;
  std::array<std::array<int32_t, 4>, 2> banjo_padding_rects{};
  uint32_t banjo_padding_count = 0;
  bool banjo_clear_own_surface = false;
  uint64_t generation_vs = 0;
  uint64_t generation_constants_vs = 0;
  uint64_t generation_constants_ps = 0;
  uint64_t generation_fetch = 0;
  uint64_t generation_framing = 0;
};

struct StatsDraws {
  uint64_t drawn = 0;
  uint64_t rejected = 0;
  uint64_t pipelines = 0;
  uint64_t textures = 0;
  uint64_t uploads_texture = 0;
  uint64_t uploaded_megabytes = 0;
  uint64_t megabytes_textures = 0;
  uint64_t ms_pipelines = 0;
  uint64_t passes = 0;
  uint64_t full_sends = 0;
  uint64_t ns_full_sends = 0;
  uint64_t bytes_vertices = 0;
  uint64_t dedupe_hits = 0;
  uint64_t dedupe_bytes = 0;
  uint64_t dedupe_collisions = 0;
  uint64_t bytes_indices = 0;
  uint64_t samplers = 0;
  uint64_t samplers_cache = 0;
  uint64_t ns_passes = 0;
  uint64_t ns_vertices = 0;
  uint64_t computed_inputs = 0;
  uint64_t ns_inputs = 0;
  uint64_t reused_inputs = 0;
  uint64_t passes_per_generation = 0;
  uint64_t passes_per_target = 0;
  uint64_t resumed_passes = 0;
  uint64_t ns_render_pass = 0;
  uint64_t texels_passes = 0;
  std::array<uint64_t, kGpuCategories> texels_per_category{};
  std::array<uint64_t, kGpuCategories> passes_per_category{};
  std::array<uint64_t, kGpuCategories> draws_per_category{};
  uint64_t draws_ps_useless = 0;
  uint64_t draws_ps_required = 0;
  uint64_t shadows_active_alpha = 0;
  uint64_t shadows_off_alpha = 0;
  std::array<uint64_t, kGpuCategories> triangles_per_category{};
  uint64_t sends_ubo = 0;
  uint64_t sends = 0;
  uint64_t shared_looked = 0;
  uint64_t shared_changed = 0;
  uint64_t bytes_repeated_frame = 0;
  uint64_t bytes_equal_previous = 0;
  uint64_t ns_hash_vertices = 0;
  std::vector<std::pair<uint32_t, uint64_t>> causes;
  std::array<uint64_t, kStagesDraw> stages_ns{};
  uint64_t scene_with_discard = 0;
  uint64_t scene_no_discard = 0;
  uint64_t drawn_timed = 0;
  uint64_t vegetation_soon = 0;
};

class DrawsVulkan {
 public:
  static std::unique_ptr<DrawsVulkan> Create(const rex::ui::vulkan::VulkanDevice* vulkan_device,
                                              rex::memory::Memory* memory,
                                              ContextTargets* context);
  virtual ~DrawsVulkan() = default;

  virtual bool Draw(const SubmissionDraw& submission) = 0;
  virtual void FinishPass() = 0;
  virtual void NotifyGraphicsExternalState() = 0;
  virtual void RaiseUtilHeight(uint32_t pitch, uint32_t rows) = 0;
  virtual bool ClearDepthInPass(VkCommandBuffer commands, const ImageNative& image,
                                       float depth, uint32_t stencil,
                                       const VkRect2D* area = nullptr) = 0;
  virtual bool ClearStencilInPass(VkCommandBuffer commands, const ImageNative& image,
                                   uint32_t stencil, const VkRect2D& area) = 0;
  virtual bool ClearOnlyDepthInPass(VkCommandBuffer commands, const ImageNative& image,
                                           float depth, const VkRect2D& area) {
    (void)commands; (void)image; (void)depth; (void)area;
    return false;
  }
  virtual bool ClearRectsInPass(VkCommandBuffer commands, const ImageNative& image, VkImageAspectFlags aspects,
                                const VkClearValue& value, const VkRect2D* rects, uint32_t count) {
    (void)commands; (void)image; (void)aspects; (void)value; (void)rects; (void)count;
    return false;
  }
  virtual bool ClearColorInPass(VkCommandBuffer commands, const ImageNative& image, const VkClearColorValue& color,
                                 const VkRect2D& area) {
    (void)commands;
    (void)image;
    (void)color;
    (void)area;
    return false;
  }
  virtual void BeforeSend() = 0;
  virtual void UseSlot(uint32_t slot) = 0;
  virtual void ForgetImage(VkImage image) = 0;
  virtual void ForgetView(VkImageView view) { (void)view; }
  virtual bool DropTexturesPerMissingOfMemory() = 0;
  virtual void InvalidateTextures() = 0;
  virtual void InvalidateTexturesAt(uint32_t address, uint64_t bytes) { (void)address; (void)bytes; InvalidateTextures(); }

  virtual void InvalidateImages(VkImage a, VkImage b) = 0;
  virtual StatsDraws Stats() const = 0;
  virtual uint64_t Drawn() const = 0;
  virtual void WaitUploads() = 0;
  virtual size_t PendingCopies() const { return 0; }
};

extern std::atomic<uint32_t> g_synchronizations_ring;

struct RingProgress {
  uint64_t position = 0;
  uint32_t pos = 0;
  uint32_t mask = 0;
  const std::atomic<uint32_t>* write_pointer = nullptr;
};
extern RingProgress g_ring_progress;
inline uint64_t RingSubmitted() {
  const RingProgress& p = g_ring_progress;
  if (!p.write_pointer || !p.position) return 0;
  return p.position + ((p.write_pointer->load(std::memory_order_acquire) - p.pos) & p.mask);
}

inline constexpr uint32_t kCommandBufferPageShift = 12;
inline std::array<std::atomic<uint64_t>, (0x20000000u >> kCommandBufferPageShift) / 64> g_command_buffer_pages{};
inline void NoteCommandBufferPages(uint32_t physical, uint32_t bytes) {
  if (!bytes) return;
  const uint32_t last = ((physical + bytes - 1) & 0x1FFFFFFFu) >> kCommandBufferPageShift;
  for (uint32_t page = (physical & 0x1FFFFFFFu) >> kCommandBufferPageShift; page <= last; ++page) {
    auto& bits = g_command_buffer_pages[page / 64];
    const uint64_t bit = uint64_t(1) << (page % 64);
    if (!(bits.load(std::memory_order_relaxed) & bit)) bits.fetch_or(bit, std::memory_order_relaxed);
  }
}
inline bool InCommandBufferPages(uint64_t physical, uint64_t bytes) {
  if (!bytes) return false;
  const uint64_t last = ((physical + bytes - 1) & 0x1FFFFFFFu) >> kCommandBufferPageShift;
  for (uint64_t page = (physical & 0x1FFFFFFFu) >> kCommandBufferPageShift; page <= last; ++page)
    if ((g_command_buffer_pages[page / 64].load(std::memory_order_relaxed) >> (page % 64)) & 1) return true;
  return false;
}

void DeferredReport(std::string line);

#define MASSEFFECT_REPORT_RING(...) ::masseffect::native::DeferredReport(fmt::format(__VA_ARGS__))

}
