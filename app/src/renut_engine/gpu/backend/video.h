#pragma once

#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <unordered_map>
#include <array>
#include <vector>

#include <plume_render_interface.h>

#include "renut_engine/gpu/render/upload_ring.h"

namespace renut::gpu {

constexpr uint32_t kFramesInFlight = 2;
constexpr uint32_t kTextureDescriptorCount = 8192;
#if defined(PLUME_DEKO3D)
constexpr uint32_t kSamplerDescriptorCount = 4096;
#else
constexpr uint32_t kSamplerDescriptorCount = 1024;
#endif
constexpr uint32_t kInvalidDescriptor = UINT32_MAX;

constexpr uint32_t kNullTextureSlot = 0;
constexpr uint32_t kNullTexture3DSlot = 1;
constexpr uint32_t kNullTextureCubeSlot = 2;
constexpr uint32_t kFirstDynamicTextureSlot = 3;
constexpr uint32_t kLinearClampSamplerSlot = 0;
constexpr uint32_t kPointClampSamplerSlot = 1;
constexpr uint32_t kSamplerVariants = 5;
constexpr uint32_t kFirstDynamicSamplerSlot = 6;

constexpr plume::RenderFormat kDepthResolveFormat = plume::RenderFormat::R32_FLOAT;
constexpr plume::RenderFormat kDepthResolveWordsFormat = plume::RenderFormat::R8G8B8A8_UNORM;

struct UtilityPush {
  float scale[2];
  float translate[2];
  uint32_t texture_index;
  uint32_t sampler_index;
  float param0;
  float param1;
};
static_assert(sizeof(UtilityPush) == 32);

constexpr uint32_t kStreamConvertMaxElements = 8;
constexpr uint32_t kStreamConvertTotalElements = 16;
struct StreamConvertPush {
  uint32_t source;
  uint32_t source_offset;
  uint32_t dest_offset;
  uint32_t vertices;
  uint32_t guest_stride_words;
  uint32_t host_stride_words;
  uint32_t element_count;
  uint32_t pad;
  uint32_t elements[2 * kStreamConvertMaxElements];
};
static_assert(sizeof(StreamConvertPush) == 96);
struct FetchCopyPush {
  uint32_t source;
  uint32_t source_offset;
  uint32_t dest_offset;
  uint32_t words;
};
static_assert(sizeof(FetchCopyPush) == 16);
constexpr uint32_t kFetchCopyBuffers = 4;
constexpr uint32_t kStreamConvertBuffers = kFramesInFlight + 1;
constexpr uint32_t kStreamConvertMaxStrideWords = 255;

struct TargetReadbackPush {
  uint32_t texture_index;
  uint32_t width;
  uint32_t height;
  uint32_t scale_numerator;
  uint32_t scale_denominator;
  uint32_t pad[3];
};
static_assert(sizeof(TargetReadbackPush) == 32);

struct PresentImage {
  plume::RenderTexture *texture = nullptr;
  plume::RenderTextureLayout *layout = nullptr;
  uint32_t descriptor = kInvalidDescriptor;
  uint32_t width = 0;
  uint32_t height = 0;
  uint32_t source_width = 0;
  uint32_t source_height = 0;
  float gamma = 0.0f;
  bool unorm8 = false;
};

using OverlayHook = std::function<void(plume::RenderCommandList *, plume::RenderFramebuffer *,
                                       uint32_t width, uint32_t height)>;

struct VideoState {
  std::unique_ptr<plume::RenderInterface> render_interface;
  std::unique_ptr<plume::RenderDevice> device;
  std::unique_ptr<plume::RenderCommandQueue> queue;
  std::string backend_description;

  std::unique_ptr<plume::RenderCommandList> command_lists[kFramesInFlight];
  std::unique_ptr<plume::RenderCommandFence> fences[kFramesInFlight];
  std::unique_ptr<plume::RenderCommandSemaphore> acquire_semaphores[kFramesInFlight];
  bool submitted[kFramesInFlight] = {};
  UploadRing uploads[kFramesInFlight];
  uint32_t frame = 0;
  plume::RenderCommandList *command_list = nullptr;
  bool list_open = false;
  static constexpr uint32_t kKickLists = 6;
  std::unique_ptr<plume::RenderCommandList> kick_lists[kFramesInFlight][kKickLists];
  plume::RenderCommandList *slot_list[kFramesInFlight] = {};
  uint32_t kick_lists_used[kFramesInFlight] = {};
  plume::RenderCommandList *pending_list = nullptr;
  uint64_t pending_ticket = 0;
  uint32_t list_draws = 0;
  uint32_t frame_draws = 0, last_frame_draws = 0;
  uint64_t list_generation = 0;

  static constexpr uint32_t kTimedLists = 32;
  std::unique_ptr<plume::RenderQueryPool> timestamps[kFramesInFlight];
  uint32_t timed_lists[kFramesInFlight] = {};
  bool timing_open = false;
  std::unique_ptr<plume::RenderSwapChain> swap_chain;
  std::vector<std::unique_ptr<plume::RenderFramebuffer>> swap_framebuffers;
  std::vector<std::unique_ptr<plume::RenderCommandSemaphore>> present_semaphores;
  std::atomic<bool> resize_requested{false};

  std::unique_ptr<plume::RenderDescriptorSet> texture_set;
  std::unique_ptr<plume::RenderDescriptorSet> sampler_set;
  std::vector<bool> texture_slot_used;
  uint32_t texture_slots_in_use = 0;
  std::vector<std::array<uint32_t, 3>> texture_slot_dims;
  std::vector<uint8_t> texture_slot_dims_ok;
  std::vector<bool> sampler_slot_used;
  std::unique_ptr<plume::RenderTexture> null_texture;
  std::unique_ptr<plume::RenderTextureView> null_texture_view;
  std::unique_ptr<plume::RenderTexture> null_texture_3d;
  std::unique_ptr<plume::RenderTextureView> null_texture_3d_view;
  std::unique_ptr<plume::RenderTexture> null_texture_cube;
  std::unique_ptr<plume::RenderTextureView> null_texture_cube_view;
  std::unique_ptr<plume::RenderTexture> poison_texture;
  std::unique_ptr<plume::RenderTextureView> poison_texture_view;
  bool null_texture_initialized = false;
  bool rcp_table_requested = false;
  int rcp_table_slot = -1;
  std::unique_ptr<plume::RenderBuffer> rcp_table_buffer;
  std::unique_ptr<plume::RenderDescriptorSet> rcp_table_set;
  std::unique_ptr<plume::RenderBuffer> rcp_mantissa_buffer;
  std::unique_ptr<plume::RenderDescriptorSet> rcp_mantissa_set;
  std::unique_ptr<plume::RenderSampler> linear_clamp_sampler;
  std::unique_ptr<plume::RenderSampler> point_clamp_sampler;

  std::unique_ptr<plume::RenderPipelineLayout> utility_layout;
  std::unique_ptr<plume::RenderShader> present_vs;
  std::unique_ptr<plume::RenderShader> present_ps;
  std::unique_ptr<plume::RenderPipeline> present_pipeline;
  std::unique_ptr<plume::RenderShader> present_lut_ps;
  std::unique_ptr<plume::RenderPipeline> present_lut_pipeline;
  float output_gamma = 1.0f;
  uint32_t last_front_buffer = 0;
  std::unique_ptr<plume::RenderShader> depth_resolve_ps[2];
  std::unique_ptr<plume::RenderShader> resolve_copy_ps;
  std::unique_ptr<plume::RenderShader> stencil_from_colour_ps;
  std::unordered_map<uint32_t, std::unique_ptr<plume::RenderPipeline>> resolve_copy_pipelines;
  std::unique_ptr<plume::RenderShader> resolve_ms_ps[2];
  std::unordered_map<uint32_t, std::unique_ptr<plume::RenderPipeline>> resolve_ms_pipelines;
  std::unique_ptr<plume::RenderShader> view_fp10_encode_ps;
  std::unordered_map<uint32_t, std::unique_ptr<plume::RenderPipeline>> view_fp10_encode_pipelines;
  std::unique_ptr<plume::RenderShader> view_fp10_encode_1x_ps;
  std::unordered_map<uint32_t, std::unique_ptr<plume::RenderPipeline>> view_fp10_encode_1x_pipelines;
  std::unique_ptr<plume::RenderShader> view_fp10_decode_ps;
  std::unordered_map<uint32_t, std::unique_ptr<plume::RenderPipeline>> view_fp10_decode_pipelines;
  std::unique_ptr<plume::RenderShader> view_fp10_decode_m0_ps;
  std::unordered_map<uint32_t, std::unique_ptr<plume::RenderPipeline>> view_fp10_decode_m0_pipelines;
  std::unique_ptr<plume::RenderShader> s4ep2_view_bits_ps;
  std::unordered_map<uint32_t, std::unique_ptr<plume::RenderPipeline>> s4ep2_view_bits_pipelines;
  std::unique_ptr<plume::RenderShader> sample_grid_resolve_ps;
  std::unordered_map<uint32_t, std::unique_ptr<plume::RenderPipeline>> sample_grid_pipelines;
  std::unique_ptr<plume::RenderShader> edram_inherit_ps;
  std::unique_ptr<plume::RenderShader> edram_inherit_src_ms_ps;
  std::unique_ptr<plume::RenderShader> edram_inherit_dst_ms_ps;
  std::unique_ptr<plume::RenderShader> edram_inherit_ms_ms_ps;
  std::unordered_map<uint32_t, std::unique_ptr<plume::RenderPipeline>> edram_inherit_pipelines;
  std::unique_ptr<plume::RenderPipeline> depth_resolve_pipeline[2];
  std::unique_ptr<plume::RenderPipeline> depth_resolve_float_pipeline[2];
  std::unique_ptr<plume::RenderShader> sasrt_depth_float_ps;
  std::unique_ptr<plume::RenderPipeline> sasrt_depth_float_pipeline;
  std::unique_ptr<plume::RenderPipeline> sasrt_depth_float_only_pipeline;
  std::unique_ptr<plume::RenderShader> texture_mip_ps;
  std::unique_ptr<plume::RenderShader> rectangle_list_gs;
  std::unique_ptr<plume::RenderShader> point_sprite_gs;
  std::unique_ptr<plume::RenderShader> rectangle_list_noclip_gs;
  std::unique_ptr<plume::RenderShader> point_sprite_noclip_gs;
  std::unique_ptr<plume::RenderShader> point_sprite_lean_gs;
  std::unique_ptr<plume::RenderShader> point_sprite_lean_noclip_gs;

  std::unique_ptr<plume::RenderPipelineLayout> draw_layout;
  std::unique_ptr<plume::RenderBuffer> memexport_buffer[kFramesInFlight];
  uint64_t memexport_capacity[kFramesInFlight] = {};
  std::unique_ptr<plume::RenderBuffer> memexport_readback[kFramesInFlight];
  uint64_t memexport_readback_capacity[kFramesInFlight] = {};
  std::unique_ptr<plume::RenderBuffer> memexport_scratch[kFramesInFlight];
  uint64_t memexport_scratch_capacity[kFramesInFlight] = {};
  uint64_t memexport_scratch_used[kFramesInFlight] = {};
  std::unique_ptr<plume::RenderPipelineLayout> stream_convert_layout;
  std::unique_ptr<plume::RenderShader> stream_convert_cs;
  std::unique_ptr<plume::RenderPipeline> stream_convert_pipeline;
  std::unique_ptr<plume::RenderDescriptorSet> stream_convert_set;
  const plume::RenderBuffer *stream_convert_set_buffers[kStreamConvertBuffers] = {};
  std::unique_ptr<plume::RenderPipelineLayout> fetch_copy_layout;
  std::unique_ptr<plume::RenderShader> fetch_copy_cs;
  std::unique_ptr<plume::RenderPipeline> fetch_copy_pipeline;
  std::unique_ptr<plume::RenderDescriptorSet> fetch_copy_set[kFramesInFlight];
  const plume::RenderBuffer *fetch_copy_set_buffers[kFramesInFlight][kFetchCopyBuffers] = {};
  std::unique_ptr<plume::RenderDescriptorSet> seed_copy_set[kFramesInFlight];
  std::unique_ptr<plume::RenderDescriptorSet> readback_copy_set[kFramesInFlight];
  const plume::RenderBuffer *readback_copy_set_buffers[kFramesInFlight][kFetchCopyBuffers] = {};
  const plume::RenderBuffer *seed_copy_set_buffers[kFramesInFlight][kFetchCopyBuffers] = {};
  std::unique_ptr<plume::RenderBuffer> exported_streams[kFramesInFlight];
  uint64_t exported_streams_capacity[kFramesInFlight] = {};
  uint64_t exported_streams_used[kFramesInFlight] = {};
  std::unique_ptr<plume::RenderBuffer> gpu_fetch_data[kFramesInFlight];
  uint64_t gpu_fetch_data_capacity[kFramesInFlight] = {};
  uint64_t gpu_fetch_data_used[kFramesInFlight] = {};
  std::unique_ptr<plume::RenderPipelineLayout> target_readback_layout;
  std::unique_ptr<plume::RenderShader> target_readback_cs;
  std::unique_ptr<plume::RenderPipeline> target_readback_pipeline;
  std::unique_ptr<plume::RenderShader> texel_readback_cs;
  std::unique_ptr<plume::RenderPipeline> texel_readback_pipeline;
  std::unique_ptr<plume::RenderShader> rcp_table_cs;
  std::unique_ptr<plume::RenderPipeline> rcp_table_pipeline;
  std::unique_ptr<plume::RenderShader> rcp_mantissa_cs;
  std::unique_ptr<plume::RenderPipeline> rcp_mantissa_pipeline;
  std::unique_ptr<plume::RenderShader> present_lut_cs;
  std::unique_ptr<plume::RenderPipelineLayout> present_cs_layout;
  std::unique_ptr<plume::RenderPipeline> present_cs_pipeline;
  std::vector<uint32_t> present_cs_image_slots;
  std::vector<bool> present_cs_image_written;
  std::unique_ptr<plume::RenderBuffer> present_cs_table[kFramesInFlight];
  std::unique_ptr<plume::RenderDescriptorSet> present_cs_table_set[kFramesInFlight];
  uint32_t present_cs_table_version[kFramesInFlight] = {};
  std::unique_ptr<plume::RenderTexture> present_check_target;
  std::unique_ptr<plume::RenderFramebuffer> present_check_framebuffer;
  std::unique_ptr<plume::RenderBuffer> present_check_readback[2];
  uint32_t present_check_width = 0, present_check_height = 0, present_check_row = 0;
  int present_check_slot = -1;
  std::unique_ptr<plume::RenderDescriptorSet> texel_readback_set[kFramesInFlight];
  const plume::RenderBuffer *texel_readback_set_buffer[kFramesInFlight] = {};

  std::vector<std::unique_ptr<plume::RenderTexture>> retired_textures[kFramesInFlight];
  std::vector<std::unique_ptr<plume::RenderTextureView>> retired_views[kFramesInFlight];
  std::vector<std::unique_ptr<plume::RenderBuffer>> retired_buffers[kFramesInFlight];
  std::vector<std::unique_ptr<plume::RenderFramebuffer>> retired_framebuffers[kFramesInFlight];
  std::vector<std::unique_ptr<plume::RenderDescriptorSet>> retired_sets[kFramesInFlight];
  struct PooledTexture {
    plume::RenderTextureDesc desc;
    std::unique_ptr<plume::RenderTexture> texture;
    uint64_t bytes = 0;
  };
  std::vector<PooledTexture> retired_pool[kFramesInFlight];
  std::vector<PooledTexture> texture_pool;
  uint64_t texture_pool_bytes = 0;
  std::atomic<uint64_t> texture_pool_hits{0}, texture_pool_misses{0}, texture_pool_dropped{0};
  std::atomic<uint64_t> texture_pool_kept{0}, texture_pool_kept_bytes{0};
  std::vector<uint32_t> retired_texture_slots[kFramesInFlight];

  OverlayHook overlay_hook;

  std::mutex mutex;
  bool host_ready = false;
  bool guest_ready = false;
  std::atomic<uint32_t> guest_device{0};
  std::atomic<int64_t> last_guest_present_ms{0};
  std::atomic<bool> shutting_down{false};
};

extern VideoState *g_state;
VideoState &StateSlow();
inline VideoState &State() {
  VideoState *s = g_state;
  return s ? *s : StateSlow();
}

extern uint64_t g_texture_slot_dims_epoch;
uint64_t QueueBackgroundReads(std::function<void()> &&work);
void WaitBackgroundReads();

class Video {
public:
  static bool CreateHostDevice();
  static bool HostReady();

  static void BeginShutdown();

  static plume::RenderDevice *Device();

  static void RequestResize();

  static void SetOverlayHook(OverlayHook hook);

  static void Present(const PresentImage *image);
  static void NoteGameGamma(const uint8_t *ramp, bool piecewise);
  static void NotePresentingSwap(uint64_t swap);
  static std::string LatencyTrimReport();
  static std::string PresentWaitReport();
  static uint64_t PresentCount();
  static int PresentDone(uint64_t index);

  static void PresentOverlayOnly();

  static void SetGuestDevice(uint32_t device_va);
  static uint32_t GuestDevice();

  static bool EnsureCommandListLocked();
  static void KickLocked();
  static void NoteDrawLocked();
  static plume::RenderCommandList *CommandListLocked() { return State().command_list; }
  static UploadRing &UploadsLocked() {
    auto &s = State();
    return s.uploads[s.frame];
  }

  static void RetirePooledLocked(std::unique_ptr<plume::RenderTexture> texture, const plume::RenderTextureDesc &desc);
  static std::unique_ptr<plume::RenderTexture> TakePooledLocked(const plume::RenderTextureDesc &desc);
  static std::string TexturePoolReportLocked();
  static size_t DropTexturePoolLocked();
  static uint32_t AllocateTextureSlotLocked();
  static void SetTextureSlotLocked(uint32_t slot, plume::RenderTexture *texture,
                                   plume::RenderTextureView *view);
  static void FreeTextureSlotLocked(uint32_t slot);
  static const uint32_t *TextureSlotDimsLocked(uint32_t slot);
  static const uint8_t *TextureSlotDimsOkLocked(uint32_t &count);
  static uint64_t TextureSlotDimsEpochLocked() { return g_texture_slot_dims_epoch; }
  static uint32_t TextureSlotsInUseLocked();

  static void RetireLocked(std::unique_ptr<plume::RenderTexture> texture);
  static void RetireLocked(std::unique_ptr<plume::RenderTextureView> view);
  static void RetireLocked(std::unique_ptr<plume::RenderBuffer> buffer);
  static void RetireLocked(std::unique_ptr<plume::RenderFramebuffer> framebuffer);
  static void DropFramebufferLocked(std::unique_ptr<plume::RenderFramebuffer> &framebuffer);
  static void RetireLocked(std::unique_ptr<plume::RenderDescriptorSet> set);

  static bool UploadRGBA8Locked(plume::RenderTexture *texture, uint32_t width,
                                uint32_t height, const uint8_t *rgba);
};

}
