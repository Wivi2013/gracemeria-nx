#include "masseffect_deferred_recording.h"
#include "masseffect_native_draws.h"
#include "me_formats_color.h"
#include "masseffect_waits_hitch.h"

#include "masseffect_native_vertices_dedupe.h"
#include "banjo_vertices_persistent.h"
#include "../banjo_d3d_locks.h"
#include "me_primitives.h"
#include "me_depth.h"
#include "me_rectangle_spirv.h"
#include "me_depth_spirv.h"
#include "me_depth_quantize_spirv.h"
#include "cpu/banjo_enhancements.h"
#include "me_verify.h"
#include "me_fragcoord_xy_spirv.h"
#include "me_edram_ownership.h"
#include "me_raster_state.h"
#include "../me_vertex_fetch_selection.h"
#include "masseffect_native_textures_pool.h"

#include "masseffect_native_shaders.h"
#include "masseffect_native_hooks.h"
#include "masseffect_shader_library.h"

#include <condition_variable>
#include <deque>
#include <rex/cvar.h>
#include <rex/filesystem.h>

#include <rex/graphics/registers.h>
#include <rex/graphics/pipeline/texture/info.h>
#include <rex/graphics/xenos.h>
#include <rex/logging.h>
#include <rex/system/xmemory.h>
#include <rex/thread.h>
#include <rex/ui/vulkan/util.h>

REXCVAR_DEFINE_STRING(banjo_native_skip_vs, "", "Nuts&Bolts/Graphics",
                      "Diagnostic: comma-separated library numbers of vertex shaders whose draws are skipped");
REXCVAR_DEFINE_BOOL(banjo_native_alpha_to_mask_test, true, "Nuts&Bolts/Graphics",
                    "Native renderer: draw alpha-to-coverage (RB_COLORCONTROL alpha to mask) as an alpha test at 0.5");
REXCVAR_DEFINE_BOOL(banjo_native_memexport, true, "Nuts&Bolts/Graphics",
                    "Native renderer: emulate memory export (vertex shaders that write vertex data for later draws: "
                    "water, animated meshes). Written to the upload buffer and copied to guest memory when the GPU is "
                    "done with that submission, so the draws that read it see it a few frames later");
REXCVAR_DEFINE_BOOL(banjo_native_tess_flip, false, "Nuts&Bolts/Graphics",
                    "Native renderer: reverse the winding of the triangles of tessellated patches (banjoTessDomain)");
REXCVAR_DEFINE_BOOL(banjo_native_memexport_log, false, "Nuts&Bolts/Graphics",
                    "Diagnostic: log the memory export streams of memexport vertex shaders and the draws whose vertex "
                    "buffers lie in what they wrote (memexport is not emulated by the native renderer)");
REXCVAR_DEFINE_BOOL(banjo_native_skip_indexed, false, "Nuts&Bolts/Graphics",
                    "Diagnostic: skip the draws whose vertex shader reads vertex buffers by a computed index (skinning)");
REXCVAR_DEFINE_INT32(masseffect_native_float24_ps_mode, 0, "Mass Effect",
                    "Experimental MODE4 half-range D24FS8 fragment depth quantization: "
                    "0 original D32 precision, 1 truncate, 2 round-even. Includes explicit depth "
                    "and synthetic depth-only fragment stages. Not GPU conformance.").range(0, 2);
REXCVAR_DEFINE_INT32(masseffect_native_diag_msaa2_phase, 2, "Mass Effect",
                    "Diagnostic collapsed-2x raster phase: 0 unchanged, 1 SDK native-2x sample0, "
                    "2 measured ME viewport jitter cancellation. Clipped XY-transformed draws only, "
                    "remaps supported material FragCoord XY inversely. NOT complete MSAA or a default correction.").range(0, 2);
REXCVAR_DEFINE_BOOL(masseffect_native_gpu_labels, false, "Mass Effect",
                    "Diagnostic GPU draw labels: shader fingerprints, target and draw number");
REXCVAR_DEFINE_BOOL(masseffect_native_sort_updates_texture, true, "Mass Effect",
                    "Submit earlier draws before replacing an already uploaded texture's texels");

#include "../me_platform_compat.h"

#include <algorithm>
#include <array>
#include <bit>
#include <chrono>
#include <atomic>
#include <cmath>
#include <condition_variable>
#include <cstring>
#include <filesystem>
#include <mutex>
#include <new>
#include <thread>
#include <type_traits>
#include <utility>
#include <fstream>
#include <set>
#include <string>
#include <system_error>
#include <unordered_map>
#include <bitset>
#include <optional>
#include <span>
#include <unordered_set>
#include <vector>

#if defined(XXH_IMPLEM_13a8737387)
#error "xxhash.h was already included with its implementation before this point: XXH_FORCE_MEMORY_ACCESS 0 would take effect too late"
#endif
#undef XXH_FORCE_MEMORY_ACCESS
#define XXH_FORCE_MEMORY_ACCESS 0
#define XXH_INLINE_ALL
#include <xxhash.h>
#include "masseffect_crc_fingerprint.h"
#include "banjo_pmull_fingerprint.h"

REXCVAR_DEFINE_BOOL(masseffect_native_tile_fast, true, "MASSEFFECT",
                    "Native renderer: texture untiling in 16-byte steps, with the row "
                    "computation done once. The first 2000 levels are checked against the regular path "
                    "and, if one differs, the fast path switches itself off. false = regular block-by-block path");

REXCVAR_DEFINE_BOOL(masseffect_native_framebuffers_forget_views, true, "MASSEFFECT",
                    "Native renderer: when a C2 image is destroyed, the "
                    "framebuffers that use its view are destroyed too, so a reused handle cannot return a stale one. false = "
                    "previous behavior");

REXCVAR_DEFINE_INT32(masseffect_native_fingerprints_kb_frame, 6144, "MASSEFFECT",
                     "Native renderer: KB of STABLE textures the ring may recheck at most "
                     "in one frame; those that do not fit wait 1-2 frames (at most 8 times "
                     "in a row). Spreads out rechecks that used to land in the same frame. "
                     "0 = no limit, as before");

REXCVAR_DEFINE_INT32(masseffect_native_texture_interval_max, 32, "Mass Effect",
                     "Longest interval, in frames, between guest-memory rechecks of a stable texture (default 32, "
                     "plus 0-7 jitter). A game that streams new texel data into an already-sampled address (texture "
                     "pool reuse) shows the old content for up to this many frames, which looks like texture "
                     "popping; lower it (8, 4) to trade ring CPU time for less popping. Must be a power of two.")
    .range(2, 32);

REXCVAR_DEFINE_BOOL(masseffect_native_adaptive_texture, true, "Mass Effect",
                    "A texture whose guest memory was seen to change after it had looked stable (streaming into a "
                    "reused address, animated lookup tables) never goes back to a long recheck interval: its maximum "
                    "becomes 4 frames after the first late change and 2 after the third. Fixes textures that jump "
                    "every ~32 frames; costs a few extra hashes only for those textures. false = every texture "
                    "backs off to masseffect_native_texture_interval_max again");

REXCVAR_DEFINE_INT32(masseffect_native_fingerprints_sampling, 8, "MASSEFFECT",
                     "Native renderer: STABLE textures are rechecked with the fingerprint of "
                     "a sample (first and last 4 KB block plus 1 in 8, base and mips) instead of all their "
                     "bytes; if the sample changes, the full path is taken. 1 in N rechecks of "
                     "each texture is still a full one, and the first 3000 compute both fingerprints: a single "
                     "disagreement switches the sampling off. 0 = always the full fingerprint, as before")
    .range(0, 64);

REXCVAR_DEFINE_BOOL(masseffect_shadows_no_vegetation, false, "MASSEFFECT",
                    "Do not draw alpha-tested geometry into the shadow map: trees, bushes and "
                    "wire fences. They are 55 % of the pass draws and 12 % of its triangles, "
                    "so this saves little GPU time (-1.2 ms) and quite a lot of CPU time (-3.1 ms). Trees stop "
                    "casting shadows");

REXCVAR_DEFINE_BOOL(masseffect_native_constants_ubo, true, "MASSEFFECT",
                    "Native renderer: shaders read their constants from dynamic UBOs (constant bank on "
                    "Maxwell) instead of through a 64-bit pointer. Same bytes: the image does not change. Needs the "
                    "shader library built with SPEC_CONSTANT_CONSTANTS_UBO; false goes back to the pointer");
REXCVAR_DEFINE_BOOL(masseffect_native_set4_differences, true, "MASSEFFECT",
                    "Native renderer: descriptor set 4 (UBO constants) by differences in "
                    "NVK: only the descriptors that change are sent and rebound. Same result (self-checked "
                    "in NVK). Needs the Mesa build with patch_nvk_set4; false = as usual");
REXCVAR_DEFINE_INT32(masseffect_native_nvk_measure, 64, "MASSEFFECT",
                     "Native renderer: measures by parts inside NVK on 1 in N calls "
                     "(power of 2; 'C6 NVK parts' report every 10 s). 0 = no measuring")
    .range(0, 4096);
REXCVAR_DEFINE_BOOL(masseffect_native_nvk_measure_failures, false, "MASSEFFECT",
                    "Native renderer: reads ahead what the pipeline bind and the shader "
                    "flush will use and times it separately (how much is cache misses). Does extra work: for "
                    "measuring only");
REXCVAR_DEFINE_BOOL(masseffect_native_nvk_emission, true, "MASSEFFECT",
                    "Native renderer: NVK writes each draw command in one go, with the "
                    "same bytes (self-checked in NVK). false = as usual");
REXCVAR_DEFINE_BOOL(masseffect_native_nvk_cbufs, true, "MASSEFFECT",
                    "Native renderer: NVK only looks at the cbuf slots that can get dirty "
                    "and skips the cbuf flush when nothing is dirty (self-checked in NVK). false = as usual");
REXCVAR_DEFINE_BOOL(masseffect_native_nvk_dynamic, true, "MASSEFFECT",
                    "Native renderer: NVK only emits the dynamic state groups with "
                    "dirty bits (self-checked in NVK). false = as usual");
REXCVAR_DEFINE_BOOL(masseffect_native_nvk_preload, true, "MASSEFFECT",
                    "Native renderer: cache hints (PRFM) for the pipeline and shaders before "
                    "they are used, and the pipeline handed to NVK after PipelineFor. Changes nothing visible. false = no hints");

extern "C" {
struct NvkSwitchSet4Counts {
  uint64_t bindings_difference;
  uint64_t complete_bindings;
  uint64_t writes_root;
  uint64_t dwords_root;
  uint64_t cbufs_dirty;
  uint64_t cbufs_saved;
  uint64_t draws;
  uint64_t checks;
  uint64_t differences;
};
struct NvkSwitchSet4 {
  int32_t version;
  int32_t request;
  int32_t environment;
  int32_t off;
  NvkSwitchSet4Counts total;
};
extern NvkSwitchSet4 nvk_switch_set4 __attribute__((weak));
uint32_t g_banjo_last_reject_cause = 0;
}
static_assert(sizeof(NvkSwitchSet4) == 16 + 9 * 8, "NvkSwitchSet4 must have the same size as in NVK");
extern "C" {
struct NvkSwPart {
  uint64_t times;
  uint64_t ticks;
};
struct NvkSwImprovement {
  int32_t request;
  int32_t off;
  uint64_t uses;
  uint64_t validated;
  uint64_t differences;
  uint64_t no_check;
};
struct NvkSwitchDraw {
  int32_t version;
  int32_t measure;
  int32_t measure_failures;
  int32_t environment;
  uint64_t ticks_per_second;
  NvkSwPart parts[16];
  uint64_t counts[13];
  NvkSwImprovement improvements[5];
};
extern NvkSwitchDraw nvk_switch_draw __attribute__((weak));
extern NvkSwitchDraw nvk_switch_dibujo __attribute__((weak));
void vk_switch_preload_pipeline(VkPipeline pipeline) __attribute__((weak));
}
REXCVAR_DEFINE_BOOL(banjo_gpu_nvk_draw_contract, true, "Banjo",
                    "GPU / driver (non-CPU enhancement, sa2-nx): NVK's per-draw contract is also looked up under the "
                    "name the linked Mesa tree exports (nvk_switch_dibujo), so its per-draw paths (draw emission in one "
                    "go, only dirty cbuf slots and dynamic state groups, prefetch hints; each self-checked in NVK and "
                    "switched off by its guard on a difference) are requested. false = only the name nvk_switch_draw, "
                    "as before (never found: nothing requested)")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
static NvkSwitchDraw* NvkSwitchDrawContract() {
  NvkSwitchDraw* const named = &nvk_switch_draw;
  if (named != nullptr) return named;
  static const bool also_dibujo =
      banjo::EnhancementActive(banjo::EnhancementGroup::kNonCpu, REXCVAR_GET(banjo_gpu_nvk_draw_contract));
  return also_dibujo ? &nvk_switch_dibujo : nullptr;
}
static_assert(sizeof(NvkSwitchDraw) == 24 + 16 * 16 + 13 * 8 + 5 * 40, "NvkSwitchDraw: same size as in NVK");
REXCVAR_DEFINE_BOOL(masseffect_native_cache_textures_between_frames, true, "MASSEFFECT",
                    "Native renderer: sampler caches stay valid across frames as long as it is not time to "
                    "recheck the texture contents. false: they expire every frame, as before")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_BOOL(masseffect_native_mipmaps, true, "MASSEFFECT",
                    "Native renderer: uploads the mip levels that the game provides (as on the Xbox 360). false: base "
                    "level only, as before")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
constexpr int32_t kTexturesMbMaxByDefault = 512;
REXCVAR_DEFINE_INT32(masseffect_native_textures_mb_max, kTexturesMbMaxByDefault, "MASSEFFECT",
                     "Native renderer: MB of textures above which those unused for the longest time are released "
                     "(at least 120 frames), down to 75 %. If the game asks for them again, they are uploaded "
                     "again. 0 = no limit, as before")
    .range(0, 4096)
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_BOOL(masseffect_native_textures_binding_thread, true, "MASSEFFECT",
                    "Native renderer: the vkBindImageMemory of new textures (address reservation and mapping on Horizon, ~0.6 ms each) "
                    "runs on a separate thread while the ring keeps recording; "
                    "whatever is still missing is awaited before submitting. Same result (self-checked). false = on the ring")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_INT32(masseffect_native_textures_binding_thread_priority, 0x2D, "MASSEFFECT",
                     "Native renderer: priority of the texture-binding thread. 0x2D, the ring's: "
                     "above the guest (0x3B) so a finished ioctl does not wait for a core, and outside the "
                     "audio (0x2B) and presentation (0x2C) slots. It sleeps in the ioctl almost all the time")
    .range(0x2C, 0x3B)
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_BOOL(masseffect_native_diag_reuse, true, "MASSEFFECT",
                    "Native renderer (measurement only): counts how many new textures have the "
                    "same content and shape as another live one in the cache (the game reloads packs at another address) "
                    "and how many of those other ones have gone unused for more than 120 frames. Changes nothing. false = no "
                    "counting")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_BOOL(masseffect_shaders_preload, true, "Mass Effect",
                    "With the shader index (masseffect_shaders.mesp.idx, SPIR-V read on first use), a background "
                    "thread reads at start-up the SPIR-V of every shader in the pipeline prewarm list "
                    "(cache/masseffect_native_pipelines.bin), so the ring does not read the SD card when it first uses them")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_BOOL(banjo_ring_constants_dedupe, true, "Banjo",
                    "Native renderer (CPU enhancement): shader constants whose bytes equal the block uploaded last "
                    "reuse it (no upload, no new constant-buffer offset, fewer set-4 rebinds). Same bytes")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DECLARE(bool, banjo_cpu_verify);
REXCVAR_DECLARE(int32_t, banjo_ab_target);
REXCVAR_DECLARE(int32_t, banjo_direct_state_ab_s);
REXCVAR_DEFINE_BOOL(banjo_ring_bound_plan_memo, true, "Banjo",
                    "Ring thread (CPU enhancement, sa2-nx): the draw's EDRAM bound-range plan (PlanEdramBoundRanges, a "
                    "pure function of its request) is reused when the request equals the previous draw's")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_BOOL(banjo_gpu_blend_skip, true, "Banjo",
                    "GPU (non-CPU enhancement, sa2-nx): transparent pixels whose blend would leave the RGBA8 target "
                    "unchanged are discarded before the blend (no depth/stencil write, op ADD, destination factor 1 "
                    "once the source is 0; a NaN output is never discarded)")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_BOOL(banjo_gpu_structured_cf, true, "Banjo",
                    "GPU (non-CPU enhancement, sa2-nx): shaders whose forward-only control flow the translator proved "
                    "equivalent as nested if/else run that form instead of an `if (skipTo <= pc)` test per CF "
                    "instruction")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_BOOL(banjo_gpu_early_alpha, true, "Banjo",
                    "GPU (non-CPU enhancement): an alpha-tested pixel shader that has an early alpha copy "
                    "(tools/early_alpha.py, SPEC_CONSTANT_EARLY_ALPHA) tests its alpha right after the last instruction "
                    "the alpha needs, and a 2x2 quad whose four pixels all fail there stops before the rest of the "
                    "shader instead of at its end. Exact: the copy is the same operations on the same values (checked "
                    "against the original by the tool), a pixel fails early only when the test fails for every alpha "
                    "within (|alpha| + |ref|) * 2^-12 of it, and no shaded pixel loses a derivative neighbour. In-run "
                    "A/B target 26")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_BOOL(banjo_gpu_texcoords_unswapped, true, "Banjo",
                    "GPU (non-CPU enhancement, sa2-nx): vertex shaders skip the swapped-texcoord test of every "
                    "texcoord input (the native renderer never swaps them: g_SwappedTexcoords is always 0)")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_BOOL(banjo_gpu_no_texture_signs, true, "Banjo",
                    "GPU (non-CPU enhancement, sa2-nx): when no texture of a draw (pixel and vertex shader slots) has a "
                    "biased or gamma component, its shaders skip the per-fetch sign test (a 'signed' component, sign 1, "
                    "is fetched as sampled by the sign code too, so it counts as none from 2026-10-15)")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_BOOL(banjo_gpu_texture_signs_per_slot, true, "Banjo",
                    "GPU (non-CPU enhancement): a draw with signed, biased or gamma textures keeps the per-fetch sign "
                    "and gamma code only in the fetches of the fetch constants whose texture has them; the pipeline's "
                    "specialization constant 61 folds every other fetch to the path it takes anyway (packed signs 0: "
                    "the texel as sampled). Exact: a fetch constant whose texture words all have packed signs 0 gives "
                    "0 at run time too. The heavy material shaders have ~30 fetches and one or two such textures. "
                    "Needs a shader package from 2026-10-15 on (older ones ignore constant 61). In-run A/B target 27")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_BOOL(banjo_gpu_vfetch_block, true, "Banjo",
                    "GPU (non-CPU enhancement): a vertex shader with fetches indexed by a computed register (the bone "
                    "palettes of skinned meshes) tests each element's range once and loads its words side by side "
                    "with no branch per word: each word loaded at its index clamped into the buffer and replaced by 0 "
                    "when the index is outside it, one uniform test for an empty buffer. Before, a range test and a "
                    "branch around every 32-bit load (48 per vertex in the 4-bone skinning shaders, ~1,400 NAK "
                    "instructions and 16,500 static cycles). Exact: the same word, or 0, for every word. false = the "
                    "old form (SPEC_CONSTANT_VFETCH_WORDWISE, bit 7, set on those vertex shaders only); a package "
                    "before 2026-10-15 has only the old form. In-run A/B target 29")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_BOOL(banjo_gpu_branchless_select, true, "Banjo",
                    "GPU (non-CPU enhancement): the translator's conditional values (predicate set / push / pop / "
                    "restore, kill tests, early alpha copies) are select() / and() instead of HLSL 2021's short-circuit "
                    "?: and &&, which DXC writes as a branch each and NAK keeps (it flattens nothing): 26 of the heavy "
                    "material shader's 73 branches. Same values: the operands have no side effects. false = the old "
                    "forms (SPEC_CONSTANT_SHORT_CIRCUIT, bit 3); a package before 2026-10-15 has only those. In-run "
                    "A/B target 30")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_BOOL(banjo_gpu_pred_select, true, "Banjo",
                    "GPU (non-CPU enhancement): a vertex shader's predicated blocks (if (p0) { ... }) that hold only "
                    "register arithmetic, static constants and indexed vertex fetches run for every vertex, each "
                    "register they write saved first and put back with select() where the predicate does not hold "
                    "(shader_recompiler.cpp banjoFlattenPredicated). NVK flattens an if only up to 8 ALU operations "
                    "and no load, so each bone of the 4-bone skinning shaders was a branch whose loads waited for the "
                    "previous bone's block: four memory latencies in a row per vertex, in small draws. Exact: the "
                    "statements have no side effect and cannot fault (the fetches are clamped into their buffer). "
                    "false = the old form (SPEC_CONSTANT_PRED_BRANCHES, bit 2); a package before 2026-10-16 has only "
                    "that. In-run A/B target 37")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_BOOL(banjo_gpu_tess_grid, true, "Banjo",
                    "GPU (non-CPU enhancement): tessellated triangle patches (Nuts & Bolts' water: 33 patches at 16 "
                    "segments, 25,344 vertex invocations a draw, VS n414 1.8-2.9 ms a frame on the console) are drawn "
                    "indexed, one vertex invocation per grid point ((N + 1)(N + 2) / 2 a patch instead of 3 N^2; each "
                    "point is shared by up to six triangles). The index list, built once per patch count, level and "
                    "winding, gives each corner of the old triangle list the grid point it decodes to, in the same "
                    "order (same triangles, same corners, same first vertex). Exact: the domain of a point is "
                    "computed from the same (a, b) with the same operations (banjoTessDomain, bit 30 of the level "
                    "word). Needs a shader package from 2026-10-16 on. In-run A/B target 39")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_BOOL(banjo_gpu_clamp_cbuf, true, "Banjo",
                    "GPU (non-CPU enhancement): the Xenos RCP / RSQ / LOG clamps read -FLT_MAX / FLT_MAX from two words "
                    "of the shared block (a free constant-buffer operand of NAK's min / max on Maxwell) instead of two "
                    "32-bit immediates moved into registers before every use (12-27 moves in each heavy pixel shader). "
                    "The same values. false = SPEC2_CLAMP_IMMEDIATE. In-run A/B target 49")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_BOOL(banjo_gpu_sign_mask_skip, true, "Banjo",
                    "GPU (non-CPU enhancement): a texture slot's word loses its packed sign 1 (\"signed\", which the "
                    "shaders fetch as sampled, like 0), so a slot without an effective sign has a top byte of 0 and "
                    "the shaders skip their `& 0x00FFFFFF` there. false = SPEC2_SIGN_MASK_ALWAYS and the words as "
                    "before. In-run A/B target 50")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_BOOL(banjo_gpu_vs_outputs_unwritten, true, "Banjo",
                    "GPU (non-CPU enhancement): a vertex output the pipeline's pixel shader does not read (constant "
                    "60) is not written at all, instead of written as 0, so the driver drops its store and its "
                    "attribute (the 4-bone skinning shaders stored 16 zero attributes a vertex). false = "
                    "SPEC2_OUTPUTS_WRITE_ZERO. In-run A/B target 51")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_BOOL(banjo_gpu_bone_padding, true, "Banjo",
                    "GPU (non-CPU enhancement): every indexed vertex fetch buffer (bone palettes, the water's grid) is "
                    "uploaded with zeros after it, so an indexed fetch is a clamp and a load without a compare and a "
                    "select per word (48 selects a vertex in the 4-bone skinning shaders). A draw whose buffer is not "
                    "one of these uploads (a memory export, a copy found by the dedupe) keeps the old form. false = "
                    "SPEC2_BONES_SELECT. In-run A/B target 52")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_BOOL(banjo_gpu_robustness_off, true, "Banjo",
                    "GPU (non-CPU enhancement): the game's pipelines are created with buffer and image robustness "
                    "disabled (VK_EXT_pipeline_robustness; vertex input as the device has it), so NVK drops its two "
                    "descriptor index clamps from every texture handle (nvk_nir_lower_descriptors.c, "
                    "clamp_desc_array_bounds). The renderer's indices are in range by construction. A pipeline key "
                    "bit (spec2 bit 8, no shader reads it) keeps the two forms apart. In-run A/B target 53")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_BOOL(banjo_gpu_literals_cbuf, true, "Banjo",
                    "GPU (non-CPU enhancement, package 26): a shader's literal constants that NAK cannot encode as "
                    "immediates (any of the low 12 mantissa bits set) are read from the constant registers Direct3D "
                    "loaded them into: a free constant-buffer operand instead of a move before each use (107-117 moves "
                    "in the in-place material shaders: their shadow taps' Poisson offsets). The renderer compares "
                    "those registers with the definitions at every draw and takes the old form "
                    "(SPEC2_LITERALS_IMMEDIATE) for a draw where one differs. In-run A/B target 56")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_BOOL(banjo_gpu_pred_select_ps, true, "Banjo",
                    "GPU (non-CPU enhancement): banjo_gpu_pred_select for pixel shaders, blocks of at most 12 "
                    "statements (a flattened block also runs for the warps a branch skipped whole, so only short "
                    "ones; no texture fetch, kill, output or derivative in them). The heavy material shaders keep "
                    "19-25 of their 37 branches (offline). Exact, as banjo_gpu_pred_select. false = the old form "
                    "(SPEC_CONSTANT_PRED_BRANCHES_PS, bit 4). In-run A/B target 38")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_BOOL(banjo_gpu_bool_spec, true, "Banjo",
                    "GPU (non-CPU enhancement): a pipeline is created with the values of the bool constants its shaders "
                    "test (specialization constants 1000 + N, BANJO_BOOL in shader_common.h), so the code behind a "
                    "bool that is off goes and the ones that are on lose their branch. Nuts & Bolts' material shaders "
                    "test 14 (twelve lights, two output paths): PS536 1,980 SPIR-V instructions unspecialised, 879 "
                    "with every bool off. The values are in the pipeline key (PipelineKey::bools). Exact: the value is "
                    "the one the shader reads at run time (verify compares). A new combination draws with the "
                    "generic pipeline while its own compiles (banjo_gpu_bool_spec_async). Needs a shader package from "
                    "2026-10-15 on. In-run A/B target 31")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_BOOL(banjo_gpu_bool_spec_async, true, "Banjo",
                    "banjo_gpu_bool_spec: a pipeline with specialised bools that does not exist yet is created by a "
                    "background thread (at the prewarm's priority) while its draws use the generic pipeline (the same "
                    "pixels); false = the ring creates it at once, like any new pipeline (a stop of up to ~1 s on the "
                    "console for a material shader)")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_BOOL(banjo_gpu_bool_spec_direct, true, "Banjo",
                    "GPU (non-CPU enhancement), banjo_gpu_bool_spec: the generic pipeline stands in only when it costs "
                    "no compile (already created, or in the cache). Otherwise the ring creates the specialised one at "
                    "once: a cache lookup when it is in the prewarm list, else one compile of the smaller variant "
                    "instead of two. The prewarm also skips the generic twins of specialised records. Exact: the "
                    "specialised and generic pipelines draw the same pixels; only which one is compiled changes")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_BOOL(banjo_gpu_spec_per_stage, true, "Banjo",
                    "GPU (non-CPU enhancement): each stage of a pipeline is given only the specialization constants "
                    "its SPIR-V reads (constant 0 reduced to the bits it tests, 60/61 and the bools only if declared), "
                    "so the driver's per-stage cache finds a shader it already compiled instead of compiling it "
                    "again for each pairing. A module whose use of constant 0 is not a plain bit test is given "
                    "everything, as before. Exact: every constant a module reads has the same value")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_BOOL(banjo_gpu_identity_remap, true, "Banjo",
                    "GPU (non-CPU enhancement, sa2-nx): a pipeline whose vertex inputs all keep their component order "
                    "skips the per-input remap test in its vertex shader")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_BOOL(banjo_gpu_index_base_held, true, "Banjo",
                    "GPU (non-CPU enhancement, sa2-nx): vertex shaders the translator proved never read the vertex "
                    "index run with r0 starting at 0 and the per-draw vertex index base is held at 0, so draws keep the "
                    "same shared constant block")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_BOOL(banjo_diag_no_mips, false, "Banjo",
                    "Diagnostic: every sampler stays on its base level (to tell a wrong mip level from a wrong texture)")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_BOOL(banjo_native_mip_range, true, "Banjo",
                    "Renderer (correctness, non-CPU group): a sampler's range of mip levels follows the console's rule "
                    "(the reference renderer's GetSubresourcesFromFetchConstant): both ends limited by the texture's "
                    "size, level 0 only without a mip address, and from level 1 when the base address is null (the "
                    "texture loader already leaves that level unread). Not met in the scenes tested so far; false = "
                    "as before")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_BOOL(banjo_native_stacked_baseless, true, "Banjo",
                    "Renderer (correctness, non-CPU group): a stacked texture (several 2D layers, sampled as 3D) "
                    "whose fetch constant starts at a mip level above 0 is built from that level, read from the mip "
                    "chain, as the console samples it. The game streams textures in from the small levels and points "
                    "base and mip address at the same memory until the largest level has arrived; reading that "
                    "memory as the largest level put the 64x64 level in a corner of each 128x128 layer and nothing in "
                    "the rest: Banjo's fur mask, hence fur only in rectangular patches. false = as before")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_BOOL(banjo_native_tfetch_filters, true, "Banjo",
                    "Renderer (correctness, non-CPU group): a sampler takes the filters the shader's texture fetch "
                    "instruction asks for (mag / min / mip / anisotropy, each unless the instruction says 'from the "
                    "fetch constant'), as the console does. false = only the fetch constant's filters, as before: "
                    "textures a shader magnifies with its own bilinear filter then come out in hard-edged texels")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_BOOL(banjo_gpu_push_once, true, "Banjo",
                    "GPU (non-CPU enhancement, sa2-nx): the push constants (three addresses the set-4 shaders never "
                    "read) are recorded once per pass / command buffer instead of on every draw whose constant "
                    "offsets moved")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_BOOL(banjo_vertices_base_zero_r0, true, "Banjo",
                    "Ring thread: draws whose vertex shader reads r0 also take the base-zero vertex binding (one "
                    "upload-buffer binding per command buffer instead of one per draw), the vertex index base "
                    "compensated so r0 is unchanged")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_BOOL(banjo_ring_vertex_containment, true, "Banjo",
                    "Native renderer (CPU enhancement, sasrt-nx): a draw's vertex window inside a larger copy of the "
                    "same vertex buffer already in this upload buffer reuses it instead of copying again (large ranges, "
                    "the dedupe's rules; the first 4096 reuses, all in verify mode, checked against guest memory)")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_BOOL(banjo_ring_constants_adaptive, true, "Banjo",
                    "Native renderer (CPU enhancement): banjo_ring_constants_dedupe stops comparing (and keeping its "
                    "shadow copy) for a shader stage whose last 1024 compares found fewer than 16 equal blocks, for "
                    "that stage's next 16384 uploads, then looks again. Same output: it only stops trying")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_BOOL(banjo_ring_vertex_epoch, true, "Banjo",
                    "Native renderer (CPU enhancement): within a synchronization interval a vertex window of any size "
                    "is matched to its earlier copy by address (the rule the windows above 16 KB, their containment "
                    "and the index cache already use), without a sampled fingerprint on every draw; containment for "
                    "every size too. Not for ranges in the command buffer pages. The first 4096 small reuses, all in "
                    "verify mode, compared with guest memory")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_INT32(banjo_diag_gpu_groups, 0, "Banjo",
                     "Native renderer (measurement only): the GPU time report splits every pass by the state of its "
                     "draws: 1 = alpha test / blend / depth write / depth test / no color write, 2 = also by pixel "
                     "shader. Adds one timestamp per change of group")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_INT32(banjo_native_textures_reserve_mb, 192, "Nuts&Bolts/Graphics",
                     "Native renderer (stability): MB of the GPU memory budget kept free. Below it cold textures "
                     "are evicted as at the texture cache's limit; below half of it a batch of them. 0 = off")
    .range(0, 1024)
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_BOOL(banjo_ring_sampler_fast, true, "Banjo",
                    "Native renderer (CPU enhancement): a hit of the per-register sampler cache compares the fetch "
                    "constant in line and writes 1/size from the entry instead of dividing on every draw. Same words")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_BOOL(banjo_ring_vertex_proven_first, true, "Banjo",
                    "Native renderer (CPU enhancement): a vertex window already proven in the persistent arena for "
                    "this synchronization interval is bound from it before the upload buffer's reuse tables are "
                    "searched (two lookups that cannot find it). Same binding")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_BOOL(banjo_ring_vertex_lock_rule, false, "Banjo",
                    "Native renderer (CPU enhancement): a persistent vertex block (banjo_ring_vertex_persistent) whose "
                    "memory pages no Direct3D vertex or index buffer Lock has touched since its last fingerprint keeps "
                    "that fingerprint without reading its bytes again. 1 in 64 such uses still reads and compares (every "
                    "one with banjo_cpu_verify); a difference switches the rule off for the session. In-run A/B "
                    "target 23")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_BOOL(banjo_ring_texture_invalidate_range, true, "Banjo",
                    "Native renderer (CPU enhancement): a resolve that changes the texture an address is sampled from "
                    "clears only the sampler cache entries whose texture memory (base level and mips, sized at 16 bytes "
                    "a texel on 32x32 tiles: never smaller than the real one) can overlap the resolved range, instead of "
                    "the whole cache. Verify mode prepares every entry the whole-cache rule would have cleared and "
                    "compares; a difference switches the rule off. In-run A/B target 24")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_BOOL(banjo_ring_index_persistent, true, "Banjo",
                    "Native renderer (CPU enhancement): a 16-bit index range keeps its converted copy across frames in "
                    "the persistent arena of banjo_ring_vertex_persistent, under the same proof as a vertex block (the "
                    "same synchronization interval, or its bytes fingerprinted again), instead of being converted and "
                    "copied into the upload buffer on every frame. The first 4096 arena uses (all of them with "
                    "banjo_cpu_verify) are converted again and compared. In-run A/B target 25")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_BOOL(banjo_ring_vertex_persistent, true, "Banjo",
                    "Native renderer (CPU enhancement): a vertex window whose bytes were the same in three frames keeps "
                    "its converted copy in a persistent buffer; each later use fingerprints all its guest bytes once per "
                    "synchronization interval instead of copying them (the first 4096 uses, all in verify mode, compared "
                    "byte by byte)")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_BOOL(banjo_ring_vertex_persistent_submitted, true, "Banjo",
                    "banjo_ring_vertex_persistent: a block whose bytes were read stays proven, past synchronization "
                    "points, for the draws the game had already submitted at that moment (their vertices were final and "
                    "stay untouched until the GPU has run them). false = bytes read again after every synchronization "
                    "point")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_BOOL(banjo_ring_vs_hash_given, true, "Banjo",
                    "Native renderer (CPU enhancement, step 7 of docs/d3d-full-replacement.md): the vertex input cache's "
                    "key takes the XXH3 of the vertex program the ring computed when the program was loaded instead of "
                    "hashing the whole program again on every draw. The first 4096 keys (all with banjo_cpu_verify) "
                    "hash it again and compare. In-run A/B target 44")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_BOOL(banjo_diag_vertex_persistent_check, false, "Banjo",
                    "Diagnostic: banjo_ring_vertex_persistent fingerprints the guest's bytes again on every use it takes "
                    "as proven without reading them (same synchronization interval, or submitted before the last "
                    "read) and compares with the fingerprint its block was made from. Cheap enough for the game to keep "
                    "its speed, which the uses proven by submission need (banjo_cpu_verify, which compares bytes, slows "
                    "the ring until the game no longer runs ahead)")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_BOOL(banjo_diag_vertex_overlap, false, "Banjo",
                    "Diagnostic: banjo_ring_vertex_persistent reports how many of the bytes it fingerprints whole are "
                    "bytes of another window it already fingerprinted in the same synchronization interval (what a "
                    "proof shared between overlapping windows would save)");
REXCVAR_DEFINE_INT32(banjo_ring_vertex_persistent_mb, 64, "Banjo",
                     "banjo_ring_vertex_persistent: size of the persistent vertex buffer in MB. When it fills, every "
                     "block is given up and it starts over")
    .range(8, 512)
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_BOOL(banjo_ring_index_epoch, true, "Banjo",
                    "Native renderer (CPU enhancement): the index cache matches index ranges of any size by address "
                    "within a synchronization epoch, as it already did above 16 KB (no XXH3 of every draw's indices; "
                    "self-checked)")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_BOOL(banjo_ring_memexport_bounds, true, "Banjo",
                    "Native renderer (CPU enhancement): vertex streams that overlap no memexport mirror skip the walk "
                    "over every mirror (a sorted index of the mirrors answers it). Same redirections")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_BOOL(banjo_diag_vertex_union, false, "Banjo",
                    "Diagnostic (sasrt-nx): the vertex bytes the draws use, how many no earlier draw of the same upload "
                    "buffer covered, and how many lie inside one earlier copy of the same buffer (every 10 s)")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_BOOL(banjo_repack_cached, true, "Banjo",
                    "Native renderer (CPU enhancement): k_10_11_11 / k_11_11_10 vertex attributes are converted in a "
                    "cached scratch copy and written to the upload buffer once, instead of converted in place in the "
                    "upload buffer (no CPU cache on the Switch: every word was read back from it). Same bytes")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);

REXCVAR_DEFINE_INT32(banjo_prewarm_threads, 1, "Banjo",
                     "Native renderer: threads that prewarm the pipeline list (masseffect_native_pipelines_prewarm), "
                     "all at the lowest priority. 1 = as before")
    .range(1, 3)
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_INT32(banjo_prewarm_threads_rebuild, 1, "Banjo",
                     "Native renderer: prewarm threads when the session starts without the file's pipeline cache "
                     "(none yet, another shader package, or over banjo_pipeline_cache_max_mb), i.e. when the list is "
                     "compiled for real; banjo_prewarm_threads otherwise (the larger of the two is used)")
    .range(1, 3)
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_INT32(banjo_background_compile_core, 2, "Banjo",
                     "Native renderer: the background compile threads (pipeline prewarm, banjo_gpu_bool_spec's "
                     "background compiles, the shader statistics copies, the shader preload) are pinned to this core, "
                     "so together they never take more than one core from the game (their priority cannot go below "
                     "the game threads' 0x3B on the console). -1 = not pinned (any core, as before)")
    .range(-1, 2)
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_INT32(banjo_pipeline_cache_max_mb, 128, "Banjo",
                     "Native renderer: the pipeline cache part of cache/masseffect_native_pipelines.bin is loaded only "
                     "if it was built with the shader package in use and is at most this many MB; otherwise the "
                     "session starts with an empty cache (the prewarm list is kept and compiles it again), so entries of "
                     "old packages do not pile up")
    .range(16, 1024)
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_BOOL(masseffect_native_pipelines_prewarm, true, "MASSEFFECT",
                    "Native renderer: at start-up, a lowest-priority thread re-creates "
                    "in the Vulkan cache the pipelines the ring created in earlier sessions "
                    "(its list is in cache/masseffect_native_pipelines.bin), with the same function as the ring, and destroys them: when the "
                    "ring requests them they are already compiled (no 70-160 ms hitches per pipeline on the first "
                    "run after a change). Changes no pipeline and no draw. false = no prewarming (the "
                    "list is still saved)")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_BOOL(banjo_gpu_pass_narrow_end, true, "Banjo",
                    "GPU (non-CPU enhancement, sa2-nx): a render pass's end dependency names its consumers (shader, "
                    "transfer and attachment access) instead of MEMORY_READ | MEMORY_WRITE, so NVK does not invalidate "
                    "its constant, QMD and macro caches at every pass end")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_BOOL(masseffect_native_pass_narrow_dependency, true, "Mass Effect",
                    "Native renderer: the draw render pass's start dependency orders only attachment and transfer "
                    "writes (no MEMORY_WRITE: on NVK that flushes L1 and shader caches at every pass begin)")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_BOOL(masseffect_native_vs_pruned_outputs, true, "Mass Effect",
                    "Vertex shaders (package v30+) write only the outputs the pipeline's pixel shader reads "
                    "(specialization constant 60). false = all 22 outputs, as before. banjo-nx: Banjo's shader "
                    "packages have it from 2026-10-15 (before, the constant was passed and ignored); in the non-CPU "
                    "group (banjo_noncpu_enhancements = false turns it off). Exact: the pixel shader never reads the "
                    "outputs it removes. A pipeline without a pixel shader keeps only the position");
REXCVAR_DEFINE_BOOL(masseffect_nvk_cache_per_stage, false, "Mass Effect",
                    "NVK: per-stage shader cache keys (runtime disable_lto), so a VS or PS already compiled for "
                    "another pipeline is not compiled again; needs the patched driver");
REXCVAR_DEFINE_STRING(masseffect_diag_trace_tile, "", "Mass Effect",
                      "Diagnostic: physical EDRAM tile (0-2047) whose ownership/sync events are logged "
                      "(sets MASSEFFECT_EDRAM_TRACE_TILE before the renderer starts)")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_BOOL(masseffect_native_normalized_remap, true, "Mass Effect",
                    "Vertex input remap codes: slots that do not change their component are written as 'unchanged' "
                    "(7), so the vertex shader's identity fast path skips the per-vertex select chain (exact)");
REXCVAR_DEFINE_BOOL(masseffect_cold_startup, false, "Mass Effect",
                    "Cold-start test: no Mesa shader disk cache (MESA_SHADER_CACHE_DISABLE) and the pipeline cache / "
                    "prewarm list from cache/cold.bin (deleted by the test cycle) instead of the normal file")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_BOOL(masseffect_native_pass_shadows_no_load, true, "MASSEFFECT",
                    "Native renderer: opens the shadow map pass without loading its "
                    "previous contents (loadOp = DONT_CARE). Measured in build 112: nothing to gain, the "
                    "depth loadOp is not paid for on this GPU (the pass with 0 triangles costs "
                    "0.037 ms)");
REXCVAR_DEFINE_BOOL(masseffect_native_diag_vertices_repeated, false, "MASSEFFECT",
                    "Native renderer: counts the vertex bytes that repeat "
                    "address, size and contents within the same frame or against an earlier one");
REXCVAR_DEFINE_BOOL(masseffect_native_uploads_thread, false, "MASSEFFECT",
                    "Native renderer: copies vertices on a separate thread. On Mass Effect it is experimental: "
                    "dynamic buffers can be rewritten before the thread reads them; false keeps "
                    "a coherent snapshot on the ring thread")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_INT32(masseffect_native_uploads_thread_priority, 0x2E, "MASSEFFECT",
                     "Native renderer: priority of the vertex-copy thread. 0x2E: below "
                     "the ring (0x2D) and above the guest (0x3A-0x3B), so it copies while the "
                     "ring records. 0x3B = as up to build 186")
    .range(0x2C, 0x3B)
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_INT32(masseffect_native_uploads_thread_core, -2, "MASSEFFECT",
                     "Native renderer: preferred core of the vertex-copy thread. -2 = one "
                     "different from the ring's; -1 = no preference (as up to build 190); 0-2 = that core")
    .range(-2, 2)
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_BOOL(masseffect_native_indices_neon, true, "MASSEFFECT",
                    "Native renderer: 16-bit indices are copied and measured (minimum and "
                    "maximum) with NEON, 16 per iteration. Same result (self-checked). false = the plain loop")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_BOOL(masseffect_native_uploads_help, true, "MASSEFFECT",
                    "Native renderer: when the ring thread has to wait for vertex copies, "
                    "it copies by itself those the copy thread has not started yet and waits for the one in "
                    "progress with priority inheritance. Same data (self-checked). false = waits as before")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);

REXCVAR_DEFINE_BOOL(masseffect_native_inv_tex_size, true, "MASSEFFECT",
                    "Native renderer: shaders take 1/texture size from the "
                    "constants instead of asking the texture on every offset sample. It is "
                    "the same computation with the same number: the image does not change. Needs a "
                    "shader library regenerated with the new helper");
REXCVAR_DEFINE_BOOL(masseffect_native_pcf_cheap, true, "MASSEFFECT",
                    "Native renderer: a single shadow map sample instead of the "
                    "3x3 half-texel pattern. Smoke (p_000101) takes eleven per pixel on full-screen "
                    "rectangles and is 21 % of the scene. The shadow edge gets slightly less smooth "
                    "(true by default again; the bands on walls were acne and are "
                    "removed by the depth bias). Needs the regenerated shader library");

REXCVAR_DEFINE_INT32(masseffect_anisotropic_native, 0, "MASSEFFECT",
                     "Native renderer: anisotropic filtering of world textures "
                     "(linear samplers with mips). 0 = like the Xbox 360 (trilinear, blurry at grazing angles and in the "
                     "distance); 2, 4, 8 or 16 = sharper, at a GPU cost")
    .range(0, 16)
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);

REXCVAR_DEFINE_INT32(masseffect_native_shadows_pending_bias, 20, "MASSEFFECT",
                     "Native renderer: slope-scaled depth bias in the shadow map, "
                     "in tenths (20 = 2.0). Removes acne (diagonal dot grid on walls and garage "
                     "doors). Too high detaches shadows from objects. 0 = as before. Can be changed at runtime")
    .range(0, 100);

REXCVAR_DEFINE_INT32(masseffect_native_filter_aniso, 0, "Mass Effect",
                     "Samplers the game requests with anisotropy: 0 = point mips, no anisotropy (old); 1 = linear "
                     "mips (trilinear, like the SDK); 2 = linear mips + the requested anisotropy")
    .range(0, 2)
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_BOOL(masseffect_native_skip_prepass, true, "Mass Effect",
                    "Skip the scene depth prepass (EDRAM mode 5 draws at the screen width, not clears): its depth, "
                    "rendered in the 2x view, disagrees with the material pass and caused black shards (B1)");

REXCVAR_DEFINE_BOOL(masseffect_native_send_after_shadows, false, "MASSEFFECT",
                    "Native renderer: submit work to the GPU as soon as the shadow pass "
                    "closes, instead of all together at the end of the frame. The GPU stops idling "
                    "while the CPU finishes recording");
REXCVAR_DEFINE_INT32(masseffect_native_stats_per_draw_s, 0, "MASSEFFECT",
                     "Native renderer: with N > 0, measures one frame every N "
                     "seconds with one query per draw and distributes fragments per pixel shader");
REXCVAR_DEFINE_STRING(banjo_diag_shader_stats, "", "Banjo",
                      "Measurement: log the driver's statistics (registers, max warps per SM, instructions, static "
                      "cycles, spills, code size) of each shader's first pipeline: 'all', or a list of pixel shader "
                      "numbers such as '536,447,555'. Needs vulkan_pipeline_executable_info = true. Each costs one "
                      "extra pipeline compile on the ring; empty = off")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_STRING(banjo_diag_shader_asm, "", "Banjo",
                      "Measurement: for these pixel shaders (a list such as '538,449,201'; 'v173' names a vertex "
                      "shader drawn without a pixel shader) the banjo_diag_shader_stats copy also captures the "
                      "driver's internal representations (NVK: NIR and NAK assembly) into shader_asm/ next to the "
                      "executable. Needs vulkan_pipeline_executable_info = true; works with banjo_diag_shader_stats "
                      "empty too. Empty = off")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_BOOL(masseffect_native_indices_cache, false, "Mass Effect",
                    "Same-frame index buffer cache (16-bit fast path): a draw that repeats the guest index range "
                    "(address, count, byte order) of an earlier draw in this upload buffer reuses its uploaded copy "
                    "and its min/max instead of converting and copying again (the x5 per-light re-draws). Ranges of "
                    "up to 16 KB are also fingerprinted (transient UI buffers)")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_INT32(masseffect_native_dedupe_max_fingerprint, 0, "Mass Effect",
                     "Same-frame vertex dedupe: ranges larger than this many bytes are matched by address, size and "
                     "byte order only, without the content fingerprint (static meshes; the transient UI/movie buffers "
                     "that need the check are small). 0 = fingerprint every range")
    .range(0, 1 << 24)
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_BOOL(masseffect_native_compare_fast, false, "Mass Effect",
                    "Per-draw state caches (sampler/fetch constants, pass key, shared block, push constants, viewport, "
                    "pipeline keys) compare their 8-130 byte keys with an inline NEON/word loop instead of a libc memcmp "
                    "call (~15 per draw); the EDRAM trace-tile query returns at once when no tile is traced. Same answers")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
namespace masseffect::native {
bool CompareActiveFast() { return REXCVAR_GET(masseffect_native_compare_fast); }
}
REXCVAR_DEFINE_BOOL(masseffect_native_fast_copy, false, "Mass Effect",
                    "Vertex copy into the upload buffer: 64 bytes per iteration with the guest source prefetched ahead "
                    "(the guest data is cold: written frames ago by another core). Same bytes; checked against the plain "
                    "loop for the first masseffect_native_fast_copy_verify copies")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_INT32(masseffect_native_fast_copy_verify, 256, "Mass Effect",
                     "Self-check of masseffect_native_fast_copy: copies compared with the plain loop (0 = none)")
    .range(0, 2147483647)
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_INT32(masseffect_native_fingerprint_mode, 0, "Mass Effect",
                     "Content fingerprint of the sampled vertex/index/texture blocks (SampleFingerprint, index cache): "
                     "0 = XXH3 seeded per block (every seeded call over 240 bytes first regenerates XXH3's 192-byte "
                     "secret), 1 = unseeded XXH3 per block chained with a bijective mix (same 64-bit strength, no secret "
                     "setup), 2 = two-polynomial hardware CRC32 pair (masseffect_crc_fingerprint.h; same 2^-64 argument, needs "
                     "+crc, otherwise mode 1)")
    .range(0, 2)
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_BOOL(banjo_ring_pmull_fingerprint, true, "Banjo",
                    "Native renderer (CPU enhancement, ARM only): where masseffect_native_fingerprint_mode = 2 hashes with "
                    "the CRC32 pair, a 64-bit CRC folded with PMULL carry-less multiplies takes its place "
                    "(banjo_pmull_fingerprint.h): half the instructions per byte on the A57, the same guarantees "
                    "(every change under 64 bits seen, otherwise 2^-64). Checked against its bit-by-bit reference on "
                    "the first 256 calls and 1 in 65536 after (1 in 64 with banjo_cpu_verify); a difference switches it "
                    "off for the session. No in-run A/B (fingerprints are compared across draws): A/B by toml")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_BOOL(masseffect_native_dedupe_sample, true, "Mass Effect",
                    "Vertex dedupe content check hashes sampled blocks (every 8th, SampleFingerprint) instead of the "
                    "whole range. false = full XXH3 of every range, as before");
REXCVAR_DEFINE_BOOL(masseffect_native_dedupe_vertices, true, "MASSEFFECT",
                    "Native renderer: if two draws in the same frame request the same vertex "
                    "range, it is uploaded only once. The C6 report lists hits and MB saved");

REXCVAR_DEFINE_BOOL(masseffect_native_vertices_base_zero, true, "MASSEFFECT",
                    "Native renderer: for draws with a single vertex bind, the upload "
                    "buffer stays bound at 0 and the draw is shifted with vertexOffset/firstVertex, without a "
                    "vkCmdBindVertexBuffers per draw. The GPU reads the same bytes. false = as before");

REXCVAR_DEFINE_BOOL(masseffect_native_ps_alpha_only, true, "MASSEFFECT",
                    "Native renderer: in passes without a color target, compiles the "
                    "pixel shader without the color writes. The image does not change (Vulkan discards them) and the "
                    "driver removes as dead what only fed the color: the alpha test remains");

REXCVAR_DEFINE_BOOL(masseffect_native_z_early, true, "MASSEFFECT",
                    "Native renderer: for draws that test depth but do NOT "
                    "write it (smoke, particles, glass, decals), declares EarlyFragmentTests in the "
                    "pixel shader so the GPU tests depth BEFORE shading instead of after. "
                    "Without this, any shader with an alpha test or kill shades all its fragments "
                    "even when they end up hidden. The image is identical: there is no Z write to move ahead");
REXCVAR_DEFINE_BOOL(masseffect_native_postponed_sky, true, "MASSEFFECT",
                    "Native renderer: defer the sky draw until after the opaque draws "
                    "of the same pass, instead of drawing it first over an empty Z-buffer. It is a single "
                    "opaque draw that tests depth and does not write it, so the image is identical: "
                    "what is overwritten today is discarded by the depth test instead");
REXCVAR_DEFINE_BOOL(masseffect_native_skip_invisibles, true, "MASSEFFECT",
                    "Native renderer: skip draws that cannot change a single pixel "
                    "(blend that copies the destination, or alpha test with the NEVER function). The image is "
                    "identical by definition");
REXCVAR_DEFINE_BOOL(masseffect_native_framing_cache, true, "MASSEFFECT",
                    "Native renderer: the viewport, ndc and scissor of a draw are reused "
                    "as long as the framing registers (their generation) and the pass do not change. Self-checked. "
                    "false = computed on every draw, as before");
REXCVAR_DEFINE_BOOL(masseffect_native_util_height_memo, true, "MASSEFFECT",
                    "Native renderer: the usable height of the target is stored in the map entry "
                    "of the last pitch, without looking it up on every draw. Self-checked. false = as before");
REXCVAR_DEFINE_BOOL(masseffect_native_key_fast_pass, true, "MASSEFFECT",
                    "Native renderer: if a draw's targets are the same bytes as those "
                    "of the open pass, their XXH3 is not recomputed. Self-checked. false = XXH3 on every draw");
REXCVAR_DEFINE_BOOL(masseffect_native_cvars_per_frame, true, "MASSEFFECT",
                    "Native renderer: masseffect_native_ps_alpha_only and masseffect_native_no_ps_no_color "
                    "are read once per frame and not on every color-less draw. false = as before");
REXCVAR_DEFINE_BOOL(masseffect_native_no_ps_no_color, true, "MASSEFFECT",
                    "Native renderer: for draws that write no color, "
                    "builds the pipeline without a fragment stage if the pixel shader cannot discard pixels "
                    "or write depth. The image does not change and the GPU does no shading (shadow map)");
REXCVAR_DEFINE_BOOL(masseffect_native_fix_tonemap_7e3, false, "Mass Effect",
                    "Legacy diagnostic override of UE3 tone-map c0.x. Off: retain the game's constant; "
                    "HDR resolve now applies RB_COPY_DEST_INFO exponent bias at the actual conversion");
REXCVAR_DEFINE_DOUBLE(masseffect_native_tonemap_7e3_scale, 0.03125, "Mass Effect",
                      "Scale applied to c0.x of the UE3 tone map when the 7e3 correction is active. "
                      "The default is 1/32; allows A/B sweeps without recompiling");
constexpr uint64_t kMeFingerprintTonemap = 0x44EC14CFD16EF8F8ull;
REXCVAR_DEFINE_INT32(masseffect_native_upload_memory, 0, "MASSEFFECT",
                     "Native renderer: upload buffer memory. 0 = the one the SDK picks (on the Switch, without "
                     "CPU cache), 1 = with CPU cache (published with vkFlushMappedMemoryRanges before "
                     "submitting), 2 = without CPU cache")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_BOOL(masseffect_shared_native_cache, true, "MASSEFFECT",
                    "Native renderer: the per-draw shared constants (488 bytes) "
                    "in a small buffer WITH CPU cache, separate from the upload buffer. Measured in build 155: writing them without "
                    "cache cost 2.0 us per draw and with cache 0.4. Only with UBO constants")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_BOOL(masseffect_native_pipelines_direct, true, "MASSEFFECT",
                    "Native renderer: direct-mapped cache of 256 pipelines in front of the "
                    "PipelineFor map. Same result as the map (self-checked). false = map only, as before");
REXCVAR_DEFINE_BOOL(masseffect_native_count_changes_pipeline, false, "MASSEFFECT",
                    "Native renderer: counts what changes on each vkCmdBindPipeline (measurement "
                    "only, changes no draw). C6 pipeline-change lines every 20 s. false = not counted");
REXCVAR_DEFINE_BOOL(masseffect_native_canonical_key, false, "MASSEFFECT",
                    "Native renderer: the pipeline is looked up with the key in canonical form (only "
                    "what Vulkan reads): fewer pipelines and fewer vkCmdBindPipeline. Self-checked. false = the "
                    "usual key");
REXCVAR_DEFINE_BOOL(masseffect_native_pipeline_between_passes, true, "MASSEFFECT",
                    "Native renderer: the bound pipeline is kept when a pass of the "
                    "same command buffer begins (Vulkan keeps it). false = rebound on every pass, as "
                    "before");
REXCVAR_DEFINE_BOOL(masseffect_native_dynamic_state, false, "MASSEFFECT",
                    "Native renderer: cull face, front face, topology, Z, stencil, bias and restart "
                    "with vkCmdSet* (Vulkan 1.3 EDS1/EDS2) instead of in the pipeline: fewer vkCmdBindPipeline. "
                    "Self-checked. false = everything in the pipeline, as before");
REXCVAR_DEFINE_BOOL(masseffect_native_dynamic_state3, false, "MASSEFFECT",
                    "Native renderer: blend, equation and color mask with vkCmdSet* "
                    "(VK_EXT_extended_dynamic_state3) instead of in the pipeline. Self-checked. false = in the "
                    "pipeline, as before");
REXCVAR_DEFINE_BOOL(masseffect_native_diag_memory_upload, true, "MASSEFFECT",
                    "Native renderer: when creating the upload buffer, measures once how many MB/s can be written from the "
                    "CPU into each visible memory type (8 MB) and how much publishing them costs")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);

namespace masseffect::native {

std::atomic<uint32_t> g_synchronizations_ring{0};
RingProgress g_ring_progress;
namespace {

inline uint32_t CategoryOfTarget(uint32_t pitch, const uint64_t* keys) {
  const bool color = keys[0] || keys[1] || keys[2] || keys[3];
  if (!color && keys[4] && pitch >= 1600) {
    return kGpuShadows;
  }
  if (pitch >= 1280) {
    return keys[4] ? kGpuScene : kGpuSceneNoDepth;
  }
  if (pitch >= 640) {
    return kGpuMirror;
  }
  if (pitch >= 320) {
    return kGpu320;
  }
  return kGpuSmaller;
}

namespace gr = rex::graphics;
namespace xenos = rex::graphics::xenos;
using rex::ui::vulkan::VulkanDevice;

constexpr uint32_t kRegConstantsVs = 0x4000;
constexpr uint32_t kRegConstantsPs = 0x4400;
constexpr uint32_t kRegFetch = 0x4800;
constexpr uint32_t kRegBooleans = 0x4900;
constexpr uint32_t kRegistersConstants = 0x400;

constexpr uint32_t kCapacityHeap[4] = {4096, 16, 64, 512};
constexpr size_t kSlotsOfWork = 3;
constexpr VkDeviceSize kUploadSize = VkDeviceSize(64) << 20;
constexpr VkDeviceSize kSharedSize = VkDeviceSize(4) << 20;
constexpr const char* kFolderCache = "cache";
constexpr const char* kFilePipelines = "masseffect_native_pipelines.bin";
constexpr uint32_t kMagicFilePipelines = 0x4350464Eu;
constexpr uint32_t kVersionFilePipelines = 2;
constexpr size_t kHeaderFilePipelinesV1 = 2 * sizeof(uint32_t) + 2 * sizeof(uint64_t);
constexpr size_t kHeaderFilePipelines = kHeaderFilePipelinesV1 + sizeof(uint64_t);
constexpr const char* kFileCacheOld = "masseffect_native_pipelines.bin";
constexpr const char* kFileOldList = "masseffect_native_pipelines_list.bin";
constexpr uint32_t kMagicPipelinesList = 0x4C50464Eu;
constexpr uint32_t kVersionPipelinesList = 3;
constexpr size_t kHeaderList = 4 * sizeof(uint32_t);
constexpr size_t kMaxRegistersList = 4096;
constexpr uint32_t kSharedWords = 200;
constexpr uint32_t kWordClampBounds = 196;
constexpr uint32_t kWordPsHighTextures = 184;
constexpr uint32_t kWordTess = 180;
constexpr uint32_t kWordVsTextures = 140;
constexpr uint32_t kVsTextureSlots = 4;
constexpr uint32_t kWordMemexport = 164;
constexpr uint32_t kMemexportStreams = 4;
constexpr uint32_t kMemexportMaxBytes = 8u << 20;
constexpr uint32_t kWordInvSize = 90;
constexpr uint32_t kSpecConstantsUbo = uint32_t(1) << 8;
constexpr uint32_t kSpecInvTexSize = uint32_t(1) << 9;
constexpr uint32_t kSpecAlphaOnly = uint32_t(1) << 14;
constexpr uint32_t kSpecPcfCheap = uint32_t(1) << 15;
constexpr uint32_t kSpecFunctionAlphaDisplacement = 16;
constexpr uint32_t kSpecZEarly = uint32_t(1) << 20;
constexpr uint32_t kSpecTarget7e3 = uint32_t(1) << 24;
constexpr uint32_t kSpecRectangle = uint32_t(1) << 29;
constexpr uint32_t kSpecDepthFloat24Half = uint32_t(1) << 21;
constexpr uint32_t kSpecDepthFloat24Quantize = uint32_t(1) << 30;
constexpr uint32_t kSpecDepthFloat24Round = uint32_t(1) << 31;
constexpr uint32_t kSpecRasterGridX = uint32_t(1) << 22;
constexpr uint32_t kSpecMask7e3Displacement = 25;
constexpr uint32_t kSpecMask7e3 = uint32_t(0xF) << kSpecMask7e3Displacement;
constexpr uint32_t kSpecBlendSkipAlpha = uint32_t(1) << 10;
constexpr uint32_t kSpecBlendSkipZero = uint32_t(1) << 11;
constexpr uint32_t kSpecVertexIndexUnused = uint32_t(1) << 19;
constexpr uint32_t kSpecTexcoordsUnswapped = uint32_t(1) << 5;
constexpr uint32_t kSpecNoTextureSigns = uint32_t(1) << 6;
constexpr uint32_t kSignsEffective = 0xAAu;
constexpr uint32_t kBoolsSpecialized = 1u << 31;
constexpr uint32_t kBoolSpecBase = 1000;
constexpr uint32_t kBoolsMax = 31;
constexpr uint32_t kSpecVfetchWordwise = uint32_t(1) << 7;
constexpr uint32_t kSpecShortCircuit = uint32_t(1) << 3;
constexpr uint32_t kSpecPredBranches = uint32_t(1) << 2;
constexpr uint32_t kSpecPredBranchesPs = uint32_t(1) << 4;
constexpr uint32_t kSpecIdentityRemap = uint32_t(1) << 13;
constexpr uint32_t kSpecStructuredCf = uint32_t(1) << 12;
constexpr uint32_t kSpecEarlyAlpha = uint32_t(1) << 23;
constexpr uint32_t kSpec2ClampImmediate = 1u << 0;
constexpr uint32_t kSpec2SignMaskAlways = 1u << 1;
constexpr uint32_t kSpec2OutputsWriteZero = 1u << 2;
constexpr uint32_t kSpec2BonesSelect = 1u << 3;
constexpr uint32_t kSpec2LiteralsImmediate = 1u << 4;
inline bool LiteralsInRegisters(const ShaderEntry& e, const uint32_t* constants) {
  if (!e.literals_known) return false;
  for (const ShaderEntry::Literal& literal : e.literals)
    for (uint32_t k = 0; k < 4; ++k)
      if (((literal.mask >> k) & 1u) && constants[size_t(literal.reg) * 4 + k] != literal.words[k]) return false;
  return true;
}
constexpr uint32_t kSpec2ShaderBits = 0xFFu;
constexpr uint32_t kSpec2Robust = 1u << 8;
constexpr uint32_t kOrderPadded = 1u << 30;
inline uint8_t EffectiveSigns(uint8_t signs) {
  const uint8_t high = signs & 0xAAu;
  return uint8_t(signs & (high | (high >> 1)));
}

bool SpirvTestsSpecBit(std::span<const uint32_t> spirv, uint32_t bit) {
  if (spirv.size() < 5 || spirv[0] != 0x07230203u) return false;
  std::unordered_set<uint32_t> spec_ids, bit_constants;
  std::vector<std::pair<uint32_t, uint32_t>> ands;
  for (size_t i = 5; i < spirv.size();) {
    const uint32_t words = spirv[i] >> 16, op = spirv[i] & 0xFFFF;
    if (!words || i + words > spirv.size()) return false;
    if (op == 71 && words == 4 && spirv[i + 2] == 1 && spirv[i + 3] == 0) spec_ids.insert(spirv[i + 1]);
    if (op == 43 && words == 4 && spirv[i + 3] == bit) bit_constants.insert(spirv[i + 2]);
    if (op == 52 && words == 6 && spirv[i + 3] == 199) ands.push_back({spirv[i + 4], spirv[i + 5]});
    i += words;
  }
  for (const auto& [a, b] : ands)
    if ((spec_ids.count(a) && bit_constants.count(b)) || (spec_ids.count(b) && bit_constants.count(a))) return true;
  return false;
}
uint32_t BlendSkipBits(const uint32_t* r, uint32_t control_depth, bool depth_target, uint32_t mask) {
  const uint32_t info = r[gr::XE_GPU_REG_RB_COLOR_INFO];
  if (((info >> 16) & 0xF) != 0 || (int32_t(info << 6) >> 26) != 0 ||
      HostFormatTargetColor(0) != VK_FORMAT_R8G8B8A8_UNORM)
    return 0;
  if ((r[gr::XE_GPU_REG_RB_COLORCONTROL] >> 4) & 0x1) return 0;
  if (depth_target) {
    if (((control_depth >> 1) & 0x1) && ((control_depth >> 2) & 0x1)) return 0;
    if (control_depth & 0x1) {
      const bool front_keeps = ((control_depth >> 11) & 0x1FF) == 0 ||
                               ((r[gr::XE_GPU_REG_RB_STENCILREFMASK] >> 16) & 0xFF) == 0;
      const bool back_keeps = !((control_depth >> 7) & 0x1)
          ? front_keeps
          : ((control_depth >> 23) & 0x1FF) == 0 || ((r[gr::XE_GPU_REG_RB_STENCILREFMASK_BF] >> 16) & 0xFF) == 0;
      if (!front_keeps || !back_keeps) return 0;
    }
  }
  const uint32_t blend = r[gr::XE_GPU_REG_RB_BLENDCONTROL0];
  const uint32_t source_color = blend & 0x1F, op_color = (blend >> 5) & 0x7, destination_color = (blend >> 8) & 0x1F;
  const uint32_t op_alpha = (blend >> 21) & 0x7, destination_alpha = (blend >> 24) & 0x1F;
  const auto one = [](uint32_t factor, bool source_zero) {
    return factor == 1 || factor == 7 || (source_zero && factor == 5);
  };
  const bool color = (mask & 0x7) != 0, alpha = (mask & 0x8) != 0;
  if (!color && !alpha) return 0;
  if ((!color || ((source_color == 6 || source_color == 0) && one(destination_color, false) && op_color == 0)) &&
      (!alpha || (one(destination_alpha, true) && op_alpha == 0)))
    return kSpecBlendSkipAlpha;
  if ((!color || (one(destination_color, true) && op_color == 0)) &&
      (!alpha || (one(destination_alpha, true) && op_alpha == 0)))
    return kSpecBlendSkipZero;
  return 0;
}

REXCVAR_DEFINE_BOOL(masseffect_native_pass_area_util, true, "MASSEFFECT",
                    "Native renderer: open each pass over the rectangle the game really uses "
                    "instead of over the whole image. The target height is deduced from the pitch, "
                    "so the scene opens 1280x1280 to draw 1280x720 and the cube 320x720 to draw "
                    "320x256. The image is identical: Vulkan only loads and stores the renderArea");
constexpr uint64_t kSkyFingerprint = 0x28AA3CDAC6C19705ull;
constexpr uint32_t kIndicesDomeSky = 480;
constexpr uint32_t kSkyFramesTest = 90;
constexpr uint32_t kSkyFramesWithOne = 90;
constexpr VkDeviceSize kUboBytesVs = 256 * 16;
constexpr VkDeviceSize kUboBytesPs = 256 * 16;
constexpr VkDeviceSize kUboBytesShared = 50 * 16;
constexpr uint32_t kRemapIdentity = 0xFFF;
constexpr uint32_t kMaxVerticesPerDraw = uint32_t(1) << 20;
constexpr uint32_t kPhysicalMemory = 0x20000000;
constexpr uint64_t kIndexedFetchMaxBytes = uint64_t(4) << 20;
#define MASSEFFECT_SUB(k, ...) \
  do { \
    if (time_) { \
      const auto t0_sub_ = std::chrono::steady_clock::now(); \
      __VA_ARGS__; \
      sub_ns_[k] += uint64_t(std::chrono::duration_cast<std::chrono::nanoseconds>( \
                                 std::chrono::steady_clock::now() - t0_sub_) \
                                 .count()); \
      ++sub_n_[k]; \
    } else { \
      __VA_ARGS__; \
    } \
  } while (0)

constexpr uint32_t kStopwatchEach = 64;
constexpr size_t kCopiesPerWarning = 64;
constexpr size_t kCopiesPerChunk = 16;
constexpr uint64_t kWaitsCopiesLooking = 512;

struct WorkCopy {
  const uint8_t* source = nullptr;
  uint8_t* target = nullptr;
  uint32_t words = 0;
  xenos::Endian order = xenos::Endian::kNone;
};

void CopyVerticesBase(const WorkCopy& t) {
  const uint8_t* const source = t.source;
  uint8_t* const target = t.target;
  const uint32_t words = t.words;
  const xenos::Endian order = t.order;
  if (order == xenos::Endian::k8in32) {
    for (uint32_t i = 0; i < words; ++i) {
      uint32_t v;
      std::memcpy(&v, source + size_t(i) * 4, 4);
      v = std::byteswap(v);
      std::memcpy(target + size_t(i) * 4, &v, 4);
    }
  } else {
    for (uint32_t i = 0; i < words; ++i) {
      uint32_t v;
      std::memcpy(&v, source + size_t(i) * 4, 4);
      v = xenos::GpuSwap(v, order);
      std::memcpy(target + size_t(i) * 4, &v, 4);
    }
  }
}

template <int kOrder>
inline uint8x16_t PermuteBytes(uint8x16_t v) {
  if constexpr (kOrder == 1) return vrev16q_u8(v);
  else if constexpr (kOrder == 2) return vrev32q_u8(v);
  else if constexpr (kOrder == 3) return vreinterpretq_u8_u16(vrev32q_u16(vreinterpretq_u16_u8(v)));
  else return v;
}
template <int kOrder>
void CopyBlocks64(const uint8_t* source, uint8_t* target, size_t blocks) {
  for (size_t b = 0; b < blocks; ++b) {
    __builtin_prefetch(source + 640);
    const uint8x16_t a = vld1q_u8(source), c = vld1q_u8(source + 16), d = vld1q_u8(source + 32), e = vld1q_u8(source + 48);
    vst1q_u8(target, PermuteBytes<kOrder>(a));
    vst1q_u8(target + 16, PermuteBytes<kOrder>(c));
    vst1q_u8(target + 32, PermuteBytes<kOrder>(d));
    vst1q_u8(target + 48, PermuteBytes<kOrder>(e));
    source += 64;
    target += 64;
  }
}

std::atomic<int32_t> g_fast_copy_verify{-1};
std::atomic<bool> g_fast_off_copy{false};

void CopyVerticesFast(const WorkCopy& t) {
  const size_t blocks = size_t(t.words) / 16;
  switch (t.order) {
    case xenos::Endian::k8in16: CopyBlocks64<1>(t.source, t.target, blocks); break;
    case xenos::Endian::k8in32: CopyBlocks64<2>(t.source, t.target, blocks); break;
    case xenos::Endian::k16in32: CopyBlocks64<3>(t.source, t.target, blocks); break;
    default: CopyBlocks64<0>(t.source, t.target, blocks); break;
  }
  const uint32_t done = uint32_t(blocks * 16);
  if (done < t.words) {
    CopyVerticesBase({t.source + size_t(done) * 4, t.target + size_t(done) * 4, t.words - done, t.order});
  }
}

void CopyVertices(const WorkCopy& t) {
  static const bool fast = REXCVAR_GET(masseffect_native_fast_copy);
  if (fast && t.words >= 32 && !g_fast_off_copy.load(std::memory_order_relaxed)) {
    CopyVerticesFast(t);
    int32_t remain = g_fast_copy_verify.load(std::memory_order_relaxed);
    if (remain < 0) {
      int32_t initial = REXCVAR_GET(masseffect_native_fast_copy_verify);
      g_fast_copy_verify.compare_exchange_strong(remain, initial);
      remain = g_fast_copy_verify.load(std::memory_order_relaxed);
    }
    if (remain > 0 && g_fast_copy_verify.fetch_sub(1, std::memory_order_relaxed) > 0) {
      const size_t bytes = size_t(t.words) * 4;
      std::vector<uint8_t> snapshot(t.source, t.source + bytes), fast_bytes(bytes), expected(bytes);
      CopyVerticesFast({snapshot.data(), fast_bytes.data(), t.words, t.order});
      CopyVerticesBase({snapshot.data(), expected.data(), t.words, t.order});
      if (std::memcmp(expected.data(), fast_bytes.data(), bytes) != 0) {
        g_fast_off_copy.store(true, std::memory_order_relaxed);
        ::me::native::VerifyDifference();
        REXLOG_ERROR("[native] MISMATCH: the fast vertex copy ({} words, order {}) does not give the same bytes as "
                     "the plain loop; using the plain loop from now on", t.words, uint32_t(t.order));
        CopyVerticesBase(t);
      }
    }
    return;
  }
  CopyVerticesBase(t);
}

template <class T>
struct NoInitialize : std::allocator<T> {
  using value_type = T;
  NoInitialize() = default;
  template <class U>
  NoInitialize(const NoInitialize<U>&) noexcept {}
  template <class U>
  struct rebind {
    using other = NoInitialize<U>;
  };
  template <class U>
  void construct(U* p) noexcept(std::is_nothrow_default_constructible_v<U>) {
    ::new (static_cast<void*>(p)) U;
  }
  template <class U, class... Args>
  void construct(U* p, Args&&... args) {
    ::new (static_cast<void*>(p)) U(std::forward<Args>(args)...);
  }
};

using FnBufferAddress = VkDeviceAddress(VKAPI_PTR*)(VkDevice, const VkBufferDeviceAddressInfo*);

inline bool EqualInLine(const void* a, const void* b, size_t n) {
  const uint8_t* p = static_cast<const uint8_t*>(a);
  const uint8_t* q = static_cast<const uint8_t*>(b);
  uint64_t rest = 0;
  uint8x16_t accumulated = vdupq_n_u8(0);
  while (n >= 16) {
    accumulated = vorrq_u8(accumulated, veorq_u8(vld1q_u8(p), vld1q_u8(q)));
    p += 16;
    q += 16;
    n -= 16;
  }
  rest = vmaxvq_u8(accumulated);
  while (n >= 8) {
    uint64_t x, y;
    std::memcpy(&x, p, 8);
    std::memcpy(&y, q, 8);
    rest |= x ^ y;
    p += 8;
    q += 8;
    n -= 8;
  }
  if (n >= 4) {
    uint32_t x, y;
    std::memcpy(&x, p, 4);
    std::memcpy(&y, q, 4);
    rest |= x ^ y;
    p += 4;
    q += 4;
    n -= 4;
  }
  while (n) {
    rest |= uint8_t(*p ^ *q);
    ++p;
    ++q;
    --n;
  }
  return rest == 0;
}

inline bool Equal(const void* a, const void* b, size_t n) {
  static const bool in_line = REXCVAR_GET(masseffect_native_compare_fast);
  return in_line ? EqualInLine(a, b, n) : std::memcmp(a, b, n) == 0;
}

float Float(uint32_t value) {
  return std::bit_cast<float>(value);
}

uint32_t Log2Ceiling(uint32_t v) {
  return v <= 1 ? 0 : 32 - uint32_t(std::countl_zero(v - 1));
}

uint32_t Log2Floor(uint32_t v) {
  return v ? 31 - uint32_t(std::countl_zero(v)) : 0;
}

constexpr uint64_t kBlockSample = 4096;
constexpr uint64_t kSampleEach = 8;

inline uint64_t BytesSample(uint64_t bytes) {
  if (!bytes) {
    return 0;
  }
  const uint64_t last = (bytes - 1) / kBlockSample;
  return (last + kSampleEach - 1) / kSampleEach * kBlockSample + (bytes - last * kBlockSample);
}

inline int ModeFingerprint() {
  static const int mode = [] {
    int m = REXCVAR_GET(masseffect_native_fingerprint_mode);
    if (m == 2 && !crc_fingerprint::kAvailable) m = 1;
    return m;
  }();
  return mode;
}

inline uint64_t ChainFingerprint(uint64_t previous, uint64_t block) {
  uint64_t m = previous * 0x9E3779B97F4A7C15ull;
  m ^= m >> 32;
  m *= 0xC2B2AE3D27D4EB4Full;
  m ^= m >> 29;
  return m + block;
}

std::atomic<bool> g_pmull_failed{false};
std::atomic<uint64_t> g_pmull_calls{0}, g_pmull_checked{0};
inline bool PmullOn() {
  static const bool key = banjo::pmull_fingerprint::kAvailable &&
                          banjo::EnhancementActive(banjo::EnhancementGroup::kCpu, REXCVAR_GET(banjo_ring_pmull_fingerprint));
  return key && !g_pmull_failed.load(std::memory_order_relaxed);
}
#if MASSEFFECT_CRC_FINGERPRINT
inline uint64_t CrcFingerprint(const uint8_t* data, size_t bytes, uint64_t seed) {
#if BANJO_PMULL_FINGERPRINT
  if (PmullOn()) {
    const uint64_t f = banjo::pmull_fingerprint::Fingerprint(data, bytes, seed);
    static const bool verify = REXCVAR_GET(banjo_cpu_verify);
    const uint64_t n = g_pmull_calls.fetch_add(1, std::memory_order_relaxed);
    if ((n < 256 || (n & (verify ? 63 : 65535)) == 0) && bytes <= 65536) [[unlikely]] {
      g_pmull_checked.fetch_add(1, std::memory_order_relaxed);
      ::me::native::g_verify_native_checks.fetch_add(1, std::memory_order_relaxed);
      const uint64_t reference = banjo::pmull_fingerprint::Reference(data, bytes, seed);
      if (reference != f) {
        g_pmull_failed.store(true, std::memory_order_relaxed);
        ::me::native::VerifyDifference();
        REXLOG_ERROR("[native] DIFFERENCE: the PMULL fingerprint of {} bytes is {:016X}, its reference {:016X}; "
                     "banjo_ring_pmull_fingerprint off for the session (the CRC32 pair from now on)", bytes, f,
                     reference);
        return crc_fingerprint::Fingerprint64(data, bytes, seed);
      }
    }
    return f;
  }
#endif
  return crc_fingerprint::Fingerprint64(data, bytes, seed);
}
#endif

inline uint64_t PmullFingerprintOrXxh3(const uint8_t* data, size_t bytes, uint64_t seed, bool seeded) {
#if MASSEFFECT_CRC_FINGERPRINT && BANJO_PMULL_FINGERPRINT
  if (PmullOn()) return CrcFingerprint(data, bytes, seed);
#endif
  return seeded ? XXH3_64bits_withSeed(data, bytes, seed) : XXH3_64bits(data, bytes);
}

inline uint64_t BlockFingerprint(const uint8_t* data, size_t bytes, uint64_t previous) {
  switch (ModeFingerprint()) {
#if MASSEFFECT_CRC_FINGERPRINT
    case 2:
      return CrcFingerprint(data, bytes, previous);
#endif
    case 1:
      return ChainFingerprint(previous, XXH3_64bits(data, bytes));
    default:
      return XXH3_64bits_withSeed(data, bytes, previous);
  }
}

inline uint64_t RangeFingerprint(const uint8_t* data, size_t bytes) {
#if MASSEFFECT_CRC_FINGERPRINT
  if (ModeFingerprint() == 2) return CrcFingerprint(data, bytes, 0);
#endif
  return XXH3_64bits(data, bytes);
}

inline uint64_t SampleFingerprint(const uint8_t* data, uint64_t bytes, uint64_t seed) {
  if (!bytes) {
    return seed;
  }
  const uint64_t last = (bytes - 1) / kBlockSample;
  uint64_t fingerprint = seed;
  for (uint64_t b = 0; b < last; b += kSampleEach) {
    fingerprint = BlockFingerprint(data + b * kBlockSample, size_t(kBlockSample), fingerprint);
  }
  return BlockFingerprint(data + last * kBlockSample, size_t(bytes - last * kBlockSample), fingerprint);
}

uint32_t PackedLevel(uint32_t width, uint32_t height) {
  const uint32_t l = Log2Ceiling(std::min(width, height));
  return l > 4 ? l - 4 : 0;
}

void PackedDisplacement(uint32_t width, uint32_t height, uint32_t block, uint32_t level, uint32_t& x,
                               uint32_t& y) {
  const uint32_t l2_width = Log2Ceiling(width);
  const uint32_t l2_height = Log2Ceiling(height);
  const uint32_t l2 = std::min(l2_width, l2_height);
  x = 0;
  y = 0;
  if (l2 > 4 + level) {
    return;
  }
  const uint32_t base = l2 > 4 ? l2 - 4 : 0;
  const uint32_t m = level - base;
  if (m < 3) {
    if (l2_width > l2_height) {
      y = 16u >> m;
    } else {
      x = 16u >> m;
    }
  } else if (l2_width > l2_height) {
    x = (1u << (l2_width - base)) >> (m - 2);
  } else {
    y = (1u << (l2_height - base)) >> (m - 2);
  }
  x /= block;
  y /= block;
}

int32_t TileDisplacement2D(int32_t x, int32_t y, uint32_t pitch, uint32_t log2_bytes) {
  pitch = (pitch + 31) & ~uint32_t(31);
  const int32_t macro = ((x >> 5) + (y >> 5) * int32_t(pitch >> 5)) << (log2_bytes + 7);
  const int32_t micro = ((x & 7) + ((y & 0xE) << 2)) << log2_bytes;
  const int32_t offset = macro + ((micro & ~0xF) << 1) + (micro & 0xF) + ((y & 1) << 4);
  return ((offset & ~0x1FF) << 3) + ((y & 16) << 7) + ((offset & 0x1C0) << 2) +
         (((((y & 8) >> 2) + (x >> 3)) & 3) << 6) + (offset & 0x3F);
}

template <uint32_t kLog2>
void UntileLevel(const uint8_t* source, uint32_t pitch, uint32_t ox, uint32_t oy, uint32_t bx, uint32_t by,
                        uint32_t bx_host, uint8_t* target) {
  constexpr uint32_t kBytes = 1u << kLog2;
  constexpr uint32_t kGroup = (16u >> kLog2) < 8u ? (16u >> kLog2) : 8u;
  const int32_t macros_row = int32_t(((pitch + 31) & ~uint32_t(31)) >> 5);
  for (uint32_t row = 0; row < by; ++row) {
    const int32_t y = int32_t(oy + row);
    const int32_t macro_y = (y >> 5) * macros_row;
    const int32_t micro_y = (y & 0xE) << 2;
    const int32_t y1 = (y & 1) << 4;
    const int32_t y16 = (y & 16) << 7;
    const int32_t y8 = (y & 8) >> 2;
    uint8_t* output = target + size_t(row) * bx_host * kBytes;
    uint32_t column = 0;
    while (column < bx) {
      const int32_t x = int32_t(ox + column);
      const int32_t macro = ((x >> 5) + macro_y) << (kLog2 + 7);
      const int32_t micro = ((x & 7) + micro_y) << kLog2;
      const int32_t offset = macro + ((micro & ~0xF) << 1) + (micro & 0xF) + y1;
      const int32_t displacement = ((offset & ~0x1FF) << 3) + y16 + ((offset & 0x1C0) << 2) +
                                     (((y8 + (x >> 3)) & 3) << 6) + (offset & 0x3F);
      if (kGroup > 1 && (uint32_t(x) % kGroup) == 0 && column + kGroup <= bx) {
        std::memcpy(output + size_t(column) * kBytes, source + displacement, kGroup * kBytes);
        column += kGroup;
      } else {
        std::memcpy(output + size_t(column) * kBytes, source + displacement, kBytes);
        ++column;
      }
    }
  }
}

inline void ChangeOrderBytes(uint8_t* data, size_t bytes, uint32_t unit, uint32_t order) {
  constexpr uint32_t k8in16 = 1, k8in32 = 2, k16in32 = 3;
  size_t n = unit == 2 ? bytes & ~size_t(1) : bytes & ~size_t(3);
  if ((unit == 2 && order != k8in16) || (unit != 2 && unit != 4) || order == 0) {
    return;
  }
  size_t i = 0;
  for (; i + 16 <= n; i += 16) {
    const uint8x16_t v = vld1q_u8(data + i);
    uint8x16_t r;
    if (unit == 2 || order == k8in16) {
      r = vrev16q_u8(v);
    } else if (order == k8in32) {
      r = vrev32q_u8(v);
    } else {
      r = vreinterpretq_u8_u16(vrev32q_u16(vreinterpretq_u16_u8(v)));
    }
    vst1q_u8(data + i, r);
  }
  if (unit == 2 || order == k8in16) {
    for (; i + 2 <= n; i += 2) {
      std::swap(data[i], data[i + 1]);
    }
  } else if (order == k8in32) {
    for (; i + 4 <= n; i += 4) {
      std::swap(data[i], data[i + 3]);
      std::swap(data[i + 1], data[i + 2]);
    }
  } else if (order == k16in32) {
    for (; i + 4 <= n; i += 4) {
      std::swap(data[i], data[i + 2]);
      std::swap(data[i + 1], data[i + 3]);
    }
  }
}

int32_t TileDisplacement3D(int32_t x, int32_t y, int32_t z, uint32_t pitch, uint32_t height,
                                uint32_t log2_bytes) {
  pitch = (pitch + 31) & ~uint32_t(31);
  height = (height + 31) & ~uint32_t(31);
  const int32_t macro_outer = ((y >> 4) + (z >> 2) * int32_t(height >> 4)) * int32_t(pitch >> 5);
  const int32_t macro = ((((x >> 5) + macro_outer) << (log2_bytes + 6)) & 0xFFFFFFF) << 1;
  const int32_t micro = (((x & 7) + ((y & 6) << 2)) << (log2_bytes + 6)) >> 6;
  const int32_t outer = ((y >> 3) + (z >> 2)) & 1;
  const int32_t offset1 = outer + ((((x >> 3) + (outer << 1)) & 3) << 1);
  const int32_t offset2 = ((macro + (micro & ~15)) << 1) + (micro & 15) +
                          ((z & 3) << (log2_bytes + 6)) + ((y & 1) << 4);
  int32_t address = (offset1 & 1) << 3;
  address += (offset2 >> 6) & 7;
  address <<= 3;
  address += offset1 & ~1;
  address <<= 2;
  address += offset2 & ~511;
  address <<= 3;
  address += offset2 & 63;
  return address;
}

int32_t LocationOfUsage(uint8_t usage, uint8_t index) {
  switch (usage) {
    case 0:
      return index == 0 ? 0 : (index == 1 ? 15 : -1);
    case 3:
      return index == 0 ? 1 : -1;
    case 6:
      return index == 0 ? 2 : -1;
    case 7:
      return index == 0 ? 3 : -1;
    case 5:
      return index < 4 ? 4 + index : index < 8 ? 12 + (index - 4) : index < 12 ? index - 8 : index < 16 ? 8 + (index - 12) : -1;
    case 10:
      return index == 0 ? 8 : (index == 1 ? 11 : -1);
    case 2:
      return index == 0 ? 9 : -1;
    case 1:
      return index == 0 ? 10 : -1;
    default:
      return -1;
  }
}

bool WholeEntry(uint8_t usage) {
  return usage == 2;
}

uint32_t RemapCode(uint32_t original, uint32_t patched) {
  uint32_t code = kRemapIdentity;
  for (uint32_t i = 0; i < 4; ++i) {
    const uint32_t o = (original >> (i * 3)) & 0x7;
    const uint32_t d = (patched >> (i * 3)) & 0x7;
    if (o <= 3 && d != 7) {
      code = (code & ~(uint32_t(0x7) << (o * 3))) | (d << (o * 3));
    }
  }
  return code;
}

uint32_t ComponentsVertexFormat(VkFormat f) {
  switch (f) {
    case VK_FORMAT_R8_UNORM: case VK_FORMAT_R16_UNORM: case VK_FORMAT_R16_SFLOAT:
    case VK_FORMAT_R32_SFLOAT: case VK_FORMAT_R32_SINT: case VK_FORMAT_R32_UINT:
      return 1;
    case VK_FORMAT_R8G8_UNORM: case VK_FORMAT_R16G16_SFLOAT: case VK_FORMAT_R16G16_SINT:
    case VK_FORMAT_R16G16_SNORM: case VK_FORMAT_R16G16_SSCALED: case VK_FORMAT_R16G16_UINT:
    case VK_FORMAT_R16G16_UNORM: case VK_FORMAT_R16G16_USCALED: case VK_FORMAT_R32G32_SFLOAT:
    case VK_FORMAT_R32G32_SINT: case VK_FORMAT_R32G32_UINT:
      return 2;
    case VK_FORMAT_R32G32B32_SFLOAT: case VK_FORMAT_R32G32B32_UINT:
      return 3;
    default:
      return 4;
  }
}

uint32_t NormalizeRemap(uint32_t code, uint32_t components) {
  for (uint32_t o = 0; o < 4; ++o) {
    const uint32_t d = (code >> (o * 3)) & 0x7;
    const bool equal = d == o || (o >= components && ((o == 3 && d == 5) || (o != 3 && d == 4)));
    if (equal) code |= uint32_t(0x7) << (o * 3);
  }
  return code;
}

VkFormat AttributeFormat(uint32_t format, bool whole_entry, bool with_sign, bool whole,
                         bool red_blue, bool& r11g11b10) {
  r11g11b10 = false;
  const auto choose = [&](VkFormat unorm, VkFormat snorm, VkFormat uscaled, VkFormat sscaled,
                          VkFormat uint_, VkFormat sint) {
    if (whole_entry) {
      return with_sign ? sint : uint_;
    }
    if (whole) {
      return with_sign ? sscaled : uscaled;
    }
    return with_sign ? snorm : unorm;
  };
  switch (format) {
    case 6:
      return red_blue ? choose(VK_FORMAT_B8G8R8A8_UNORM, VK_FORMAT_B8G8R8A8_SNORM,
                                VK_FORMAT_B8G8R8A8_USCALED, VK_FORMAT_B8G8R8A8_SSCALED,
                                VK_FORMAT_B8G8R8A8_UINT, VK_FORMAT_B8G8R8A8_SINT)
                       : choose(VK_FORMAT_R8G8B8A8_UNORM, VK_FORMAT_R8G8B8A8_SNORM,
                                VK_FORMAT_R8G8B8A8_USCALED, VK_FORMAT_R8G8B8A8_SSCALED,
                                VK_FORMAT_R8G8B8A8_UINT, VK_FORMAT_R8G8B8A8_SINT);
    case 7:
      if (red_blue) break;
      return choose(VK_FORMAT_A2B10G10R10_UNORM_PACK32, VK_FORMAT_A2B10G10R10_SNORM_PACK32,
                    VK_FORMAT_A2B10G10R10_USCALED_PACK32, VK_FORMAT_A2B10G10R10_SSCALED_PACK32,
                    VK_FORMAT_A2B10G10R10_UINT_PACK32, VK_FORMAT_A2B10G10R10_SINT_PACK32);
    case 16:
      if (!whole_entry || red_blue) break;
      r11g11b10 = true;
      return VK_FORMAT_R32_UINT;
    case 25:
      if (red_blue) break;
      return choose(VK_FORMAT_R16G16_UNORM, VK_FORMAT_R16G16_SNORM, VK_FORMAT_R16G16_USCALED,
                    VK_FORMAT_R16G16_SSCALED, VK_FORMAT_R16G16_UINT, VK_FORMAT_R16G16_SINT);
    case 26:
      if (red_blue) break;
      return choose(VK_FORMAT_R16G16B16A16_UNORM, VK_FORMAT_R16G16B16A16_SNORM,
                    VK_FORMAT_R16G16B16A16_USCALED, VK_FORMAT_R16G16B16A16_SSCALED,
                    VK_FORMAT_R16G16B16A16_UINT, VK_FORMAT_R16G16B16A16_SINT);
    case 31:
      return whole_entry || red_blue ? VK_FORMAT_UNDEFINED : VK_FORMAT_R16G16_SFLOAT;
    case 32:
      return whole_entry || red_blue ? VK_FORMAT_UNDEFINED : VK_FORMAT_R16G16B16A16_SFLOAT;
    case 33:
      return whole_entry && !red_blue ? (with_sign ? VK_FORMAT_R32_SINT : VK_FORMAT_R32_UINT)
                                         : VK_FORMAT_UNDEFINED;
    case 34:
      return whole_entry && !red_blue
                 ? (with_sign ? VK_FORMAT_R32G32_SINT : VK_FORMAT_R32G32_UINT)
                 : VK_FORMAT_UNDEFINED;
    case 35:
      return whole_entry && !red_blue
                 ? (with_sign ? VK_FORMAT_R32G32B32A32_SINT : VK_FORMAT_R32G32B32A32_UINT)
                 : VK_FORMAT_UNDEFINED;
    case 36:
      return red_blue ? VK_FORMAT_UNDEFINED
                       : (whole_entry ? VK_FORMAT_R32_UINT : VK_FORMAT_R32_SFLOAT);
    case 37:
      return red_blue ? VK_FORMAT_UNDEFINED
                       : (whole_entry ? VK_FORMAT_R32G32_UINT : VK_FORMAT_R32G32_SFLOAT);
    case 57:
      return red_blue ? VK_FORMAT_UNDEFINED
                       : (whole_entry ? VK_FORMAT_R32G32B32_UINT : VK_FORMAT_R32G32B32_SFLOAT);
    case 38:
      return red_blue ? VK_FORMAT_UNDEFINED
                       : (whole_entry ? VK_FORMAT_R32G32B32A32_UINT
                                         : VK_FORMAT_R32G32B32A32_SFLOAT);
    default:
      break;
  }
  return VK_FORMAT_UNDEFINED;
}

constexpr uint16_t kSwizzleRRRR = 0;
constexpr uint16_t kSwizzleRGGG = (1 << 3) | (1 << 6) | (1 << 9);
constexpr uint16_t kSwizzleRGBA = (1 << 3) | (2 << 6) | (3 << 9);
constexpr uint16_t kSwizzleBGRA = 2 | (1 << 3) | (0 << 6) | (3 << 9);

struct TextureFormat {
  VkFormat format = VK_FORMAT_UNDEFINED;
  uint8_t block = 1;
  uint8_t bytes = 1;
  uint8_t unit_order = 0;
  uint16_t swizzle_host = kSwizzleRGBA;
};

inline void DecodeCtx1Block(const uint8_t* block, uint8_t* target, size_t stride, uint32_t columns, uint32_t rows) {
  const uint32_t g0 = block[0], r0 = block[1], g1 = block[2], r1 = block[3];
  uint32_t codes;
  std::memcpy(&codes, block + 4, 4);
  const uint8_t r[4] = {uint8_t(r0), uint8_t(r1), uint8_t((2 * r0 + r1) / 3), uint8_t((r0 + 2 * r1) / 3)};
  const uint8_t g[4] = {uint8_t(g0), uint8_t(g1), uint8_t((2 * g0 + g1) / 3), uint8_t((g0 + 2 * g1) / 3)};
  for (uint32_t y = 0; y < rows; ++y) {
    uint8_t* const row = target + size_t(y) * stride;
    for (uint32_t x = 0; x < columns; ++x) {
      const uint32_t code = (codes >> ((y * 4 + x) * 2)) & 0x3;
      row[x * 2] = r[code];
      row[x * 2 + 1] = g[code];
    }
  }
}

static const char* FormatShortName(VkFormat f) {
  switch (f) {
    case VK_FORMAT_BC1_RGBA_UNORM_BLOCK: return "BC1";
    case VK_FORMAT_BC2_UNORM_BLOCK: return "BC2";
    case VK_FORMAT_BC3_UNORM_BLOCK: return "BC3";
    case VK_FORMAT_BC4_UNORM_BLOCK: return "BC4";
    case VK_FORMAT_BC5_UNORM_BLOCK: return "BC5";
    case VK_FORMAT_R8G8B8A8_UNORM: return "R8G8B8A8";
    case VK_FORMAT_B8G8R8A8_UNORM: return "B8G8R8A8";
    case VK_FORMAT_R8G8_UNORM: return "R8G8";
    case VK_FORMAT_R8_UNORM: return "R8";
    case VK_FORMAT_R5G6B5_UNORM_PACK16: return "R5G6B5";
    case VK_FORMAT_B5G6R5_UNORM_PACK16: return "B5G6R5";
    case VK_FORMAT_R4G4B4A4_UNORM_PACK16: return "R4G4B4A4";
    case VK_FORMAT_A1R5G5B5_UNORM_PACK16: return "A1R5G5B5";
    case VK_FORMAT_R16G16B16A16_SFLOAT: return "R16G16B16A16F";
    case VK_FORMAT_R16G16_SFLOAT: return "R16G16F";
    case VK_FORMAT_R16_SFLOAT: return "R16F";
    case VK_FORMAT_R32_SFLOAT: return "R32F";
    case VK_FORMAT_R16G16B16A16_UNORM: return "R16G16B16A16";
    case VK_FORMAT_R16G16_UNORM: return "R16G16";
    case VK_FORMAT_A2B10G10R10_UNORM_PACK32: return "A2B10G10R10";
    case VK_FORMAT_B10G11R11_UFLOAT_PACK32: return "B10G11R11F";
    default: return "other";
  }
}

bool TextureFormatFor(uint32_t format, TextureFormat& f) {
  switch (format) {
    case 2:
    case 8:
      f = {VK_FORMAT_R8_UNORM, 1, 1, 0, kSwizzleRRRR};
      return true;
    case 10:
      f = {VK_FORMAT_R8G8_UNORM, 1, 2, 2, kSwizzleRGGG};
      return true;
    case 6:
    case 50:
      f = {VK_FORMAT_R8G8B8A8_UNORM, 1, 4, 4, kSwizzleRGBA};
      return true;
    case 7:
    case 54:
      f = {VK_FORMAT_A2B10G10R10_UNORM_PACK32, 1, 4, 4, kSwizzleRGBA};
      return true;
    case 60:
      f = {VK_FORMAT_R8G8_UNORM, 4, 8, 2, kSwizzleRGGG};
      return true;
    case 15:
      f = {VK_FORMAT_B4G4R4A4_UNORM_PACK16, 1, 2, 2, uint16_t(3 | (0 << 3) | (1 << 6) | (2 << 9))};
      return true;
    case 4:
      f = {VK_FORMAT_R5G6B5_UNORM_PACK16, 1, 2, 2, uint16_t(2 | (1 << 3) | (0 << 6) | (0 << 9))};
      return true;
    case 3:
      f = {VK_FORMAT_A1R5G5B5_UNORM_PACK16, 1, 2, 2, kSwizzleBGRA};
      return true;
    case 18:
    case 51:
      f = {VK_FORMAT_BC1_RGBA_UNORM_BLOCK, 4, 8, 2, kSwizzleRGBA};
      return true;
    case 19:
    case 52:
      f = {VK_FORMAT_BC2_UNORM_BLOCK, 4, 16, 2, kSwizzleRGBA};
      return true;
    case 20:
    case 53:
      f = {VK_FORMAT_BC3_UNORM_BLOCK, 4, 16, 2, kSwizzleRGBA};
      return true;
    case 49:
      f = {VK_FORMAT_BC5_UNORM_BLOCK, 4, 16, 2, kSwizzleRGGG};
      return true;
    case 59:
      f = {VK_FORMAT_BC4_UNORM_BLOCK, 4, 8, 2, kSwizzleRRRR};
      return true;
    case 24:
      f = {VK_FORMAT_R16_UNORM, 1, 2, 2, kSwizzleRRRR};
      return true;
    case 25:
      f = {VK_FORMAT_R16G16_UNORM, 1, 4, 2, kSwizzleRGGG};
      return true;
    case 26:
      f = {VK_FORMAT_R16G16B16A16_UNORM, 1, 8, 2, kSwizzleRGBA};
      return true;
    case 30:
      f = {VK_FORMAT_R16_SFLOAT, 1, 2, 2, kSwizzleRRRR};
      return true;
    case 31:
      f = {VK_FORMAT_R16G16_SFLOAT, 1, 4, 2, kSwizzleRGGG};
      return true;
    case 32:
      f = {VK_FORMAT_R16G16B16A16_SFLOAT, 1, 8, 2, kSwizzleRGBA};
      return true;
    case 36:
      f = {VK_FORMAT_R32_SFLOAT, 1, 4, 4, kSwizzleRRRR};
      return true;
    case 37:
      f = {VK_FORMAT_R32G32_SFLOAT, 1, 8, 4, kSwizzleRGGG};
      return true;
    case 38:
      f = {VK_FORMAT_R32G32B32A32_SFLOAT, 1, 16, 4, kSwizzleRGBA};
      return true;
    default:
      return false;
  }
}

bool IsDepth(VkFormat format) {
  return format == VK_FORMAT_D24_UNORM_S8_UINT || format == VK_FORMAT_D32_SFLOAT_S8_UINT;
}

VkComponentMapping MappingComponents(uint32_t swizzle_guest, uint16_t swizzle_host) {
  VkComponentMapping mapping{};
  VkComponentSwizzle* output[4] = {&mapping.r, &mapping.g, &mapping.b, &mapping.a};
  for (uint32_t i = 0; i < 4; ++i) {
    const uint32_t value = (swizzle_guest >> (i * 3)) & 0x7;
    if (value <= 3) {
      const uint32_t host = (swizzle_host >> (value * 3)) & 0x7;
      *output[i] = VkComponentSwizzle(VK_COMPONENT_SWIZZLE_R + host);
    } else if (value == 4) {
      *output[i] = VK_COMPONENT_SWIZZLE_ZERO;
    } else {
      *output[i] = VK_COMPONENT_SWIZZLE_ONE;
    }
  }
  return mapping;
}

uint8_t RemappedSigns(const uint32_t* fetch) {
  const uint32_t swizzle = (fetch[3] >> 1) & 0xFFF;
  uint8_t signs = 0;
  bool signed_any = false, any_no_signed = false;
  uint8_t constant_mask = 0;
  for (uint32_t i = 0; i < 4; ++i) {
    const uint32_t component = (swizzle >> (i * 3)) & 0x7;
    if (component & 0x4) {
      constant_mask |= uint8_t(1) << (i * 2);
      continue;
    }
    const uint32_t sign = (fetch[0] >> (2 + component * 2)) & 0x3;
    signs |= uint8_t(sign << (i * 2));
    signed_any |= sign == uint32_t(xenos::TextureSign::kSigned);
    any_no_signed |= sign != uint32_t(xenos::TextureSign::kSigned);
  }
  uint32_t sign_constants = uint32_t(xenos::TextureSign::kUnsigned);
  if ((constant_mask == 0x55 && ((fetch[0] >> 2) & 0xFF) == 0x55) ||
      (constant_mask != 0x55 && signed_any && !any_no_signed)) {
    sign_constants = uint32_t(xenos::TextureSign::kSigned);
  }
  signs |= uint8_t(sign_constants) * constant_mask;
  return signs;
}

struct AttributeVertices {
  uint32_t location;
  uint32_t binding;
  VkFormat format;
  uint32_t offset;
};

struct BindingVertices {
  uint32_t slot;
  uint32_t stride;
};

struct RepackVertices {
  uint32_t binding;
  uint32_t offset;
  uint32_t format;
  bool with_sign;
};

void RepackWord1011(uint8_t* p, uint32_t format, bool with_sign) {
  uint32_t v;
  std::memcpy(&v, p, 4);
  const uint32_t widths[3] = {format == 16 ? 11u : 10u, 11u, format == 16 ? 10u : 11u};
  uint32_t out = 0, shift = 0;
  for (uint32_t c = 0; c < 3; ++c) {
    const uint32_t width = widths[c];
    uint32_t value = (v >> shift) & ((1u << width) - 1u);
    shift += width;
    if (width == 11) {
      value = with_sign ? uint32_t(int32_t(value << 21) >> 22) & 0x3FFu : value >> 1;
    }
    out |= (value & 0x3FFu) << (c * 10);
  }
  out |= (with_sign ? 1u : 3u) << 30;
  std::memcpy(p, &out, 4);
}

struct VerticesEntry {
  std::vector<AttributeVertices> attributes;
  std::vector<BindingVertices> bindings;
  std::vector<RepackVertices> repacks;
  std::array<uint32_t, 16> remaps{};
  uint32_t specialization = 0;
  uint64_t fingerprint = 0;
};

std::vector<uint32_t> PruneWritesOfColor(const std::vector<uint32_t>& spirv, uint32_t& removed) {
  constexpr uint32_t kMagic = 0x07230203u;
  constexpr uint32_t kOpEntryPoint = 15, kOpDecorate = 71, kOpVariable = 59, kOpStore = 62;
  constexpr uint32_t kOpAccessChain = 65, kOpInBoundsAccessChain = 66;
  constexpr uint32_t kDecorationBuiltIn = 11, kDecorationLocation = 30, kDecorationIndex = 29;
  constexpr uint32_t kStoreOutput = 3;
  removed = 0;
  if (spirv.size() < 5 || spirv[0] != kMagic) {
    return {};
  }
  std::unordered_set<uint32_t> with_location, discarded;
  for (size_t i = 5; i < spirv.size();) {
    const uint32_t words = spirv[i] >> 16;
    const uint32_t code = spirv[i] & 0xFFFF;
    if (words == 0 || i + words > spirv.size()) {
      return {};
    }
    if (code == kOpDecorate && words >= 3) {
      const uint32_t goal = spirv[i + 1];
      const uint32_t decoration = spirv[i + 2];
      if (decoration == kDecorationLocation && words >= 4 && spirv[i + 3] <= 3) {
        with_location.insert(goal);
      } else if (decoration == kDecorationBuiltIn ||
                 (decoration == kDecorationIndex && words >= 4 && spirv[i + 3] != 0)) {
        discarded.insert(goal);
      }
    }
    i += words;
  }
  std::unordered_set<uint32_t> pointers;
  for (size_t i = 5; i < spirv.size();) {
    const uint32_t words = spirv[i] >> 16;
    const uint32_t code = spirv[i] & 0xFFFF;
    if (code == kOpVariable && words >= 4 && spirv[i + 3] == kStoreOutput) {
      const uint32_t id = spirv[i + 2];
      if (with_location.count(id) && !discarded.count(id)) {
        pointers.insert(id);
      }
    } else if ((code == kOpAccessChain || code == kOpInBoundsAccessChain) && words >= 4 &&
               pointers.count(spirv[i + 3])) {
      pointers.insert(spirv[i + 2]);
    }
    i += words;
  }
  if (pointers.empty()) {
    return {};
  }
  std::vector<uint32_t> output;
  output.reserve(spirv.size());
  output.insert(output.end(), spirv.begin(), spirv.begin() + 5);
  for (size_t i = 5; i < spirv.size();) {
    const uint32_t words = spirv[i] >> 16;
    const uint32_t code = spirv[i] & 0xFFFF;
    const bool outside = code == kOpStore && words >= 3 && pointers.count(spirv[i + 1]);
    if (outside) {
      ++removed;
    } else {
      output.insert(output.end(), spirv.begin() + i, spirv.begin() + i + words);
    }
    i += words;
  }
  (void)kOpEntryPoint;
  return removed ? output : std::vector<uint32_t>();
}

std::vector<uint32_t> LimitOutputs7e3(const std::vector<uint32_t>& spirv, uint32_t outputs_mask) {
  constexpr uint32_t kMagic = 0x07230203u;
  constexpr uint32_t kOpExtInstImport = 11, kOpExtInst = 12, kOpTypeFloat = 22;
  constexpr uint32_t kOpTypeVector = 23, kOpConstant = 43, kOpConstantComposite = 44;
  constexpr uint32_t kOpFunction = 54, kOpVariable = 59, kOpStore = 62, kOpDecorate = 71;
  constexpr uint32_t kDecorationLocation = 30, kStoreOutput = 3, kNClamp = 81;
  if (!outputs_mask || spirv.size() < 5 || spirv[0] != kMagic) {
    return {};
  }
  uint32_t glsl = 0, float_type = 0, v_type4 = 0;
  size_t before_functions = 0;
  std::unordered_map<uint32_t, uint32_t> locations;
  std::unordered_set<uint32_t> outputs;
  for (size_t i = 5; i < spirv.size();) {
    const uint32_t words = spirv[i] >> 16, code = spirv[i] & 0xFFFF;
    if (!words || i + words > spirv.size()) return {};
    if (code == kOpExtInstImport && words >= 3 && !glsl) glsl = spirv[i + 1];
    if (code == kOpTypeFloat && words >= 3 && spirv[i + 2] == 32) float_type = spirv[i + 1];
    if (code == kOpTypeVector && words >= 4 && spirv[i + 2] == float_type && spirv[i + 3] == 4)
      v_type4 = spirv[i + 1];
    if (code == kOpDecorate && words >= 4 && spirv[i + 2] == kDecorationLocation)
      locations[spirv[i + 1]] = spirv[i + 3];
    if (code == kOpVariable && words >= 4 && spirv[i + 3] == kStoreOutput) {
      const auto l = locations.find(spirv[i + 2]);
      if (l != locations.end() && l->second < 4 && (outputs_mask & (1u << l->second)))
        outputs.insert(spirv[i + 2]);
    }
    if (code == kOpFunction && !before_functions) before_functions = i;
    i += words;
  }
  if (!glsl || !float_type || !v_type4 || !before_functions || outputs.empty()) return {};
  uint32_t next = spirv[3];
  const uint32_t zero = next++, one = next++, max_rgb = next++;
  const uint32_t min = next++, max = next++;
  std::vector<uint32_t> output;
  output.reserve(spirv.size() + 40);
  output.insert(output.end(), spirv.begin(), spirv.begin() + before_functions);
  const auto constant = [&](uint32_t id, uint32_t bits) {
    output.insert(output.end(), {(4u << 16) | kOpConstant, float_type, id, bits});
  };
  constant(zero, 0x00000000u);
  constant(one, 0x3F800000u);
  constant(max_rgb, 0x41FF0000u);
  output.insert(output.end(), {(7u << 16) | kOpConstantComposite, v_type4, min,
                               zero, zero, zero, zero});
  output.insert(output.end(), {(7u << 16) | kOpConstantComposite, v_type4, max,
                               max_rgb, max_rgb, max_rgb, one});
  uint32_t limited = 0;
  for (size_t i = before_functions; i < spirv.size();) {
    const uint32_t words = spirv[i] >> 16, code = spirv[i] & 0xFFFF;
    if (!words || i + words > spirv.size()) return {};
    if (code == kOpStore && words >= 3 && outputs.count(spirv[i + 1])) {
      const uint32_t limited_value = next++;
      output.insert(output.end(), {(8u << 16) | kOpExtInst, v_type4, limited_value, glsl,
                                   kNClamp, spirv[i + 2], min, max});
      output.push_back(spirv[i]);
      output.push_back(spirv[i + 1]);
      output.push_back(limited_value);
      ++limited;
    } else {
      output.insert(output.end(), spirv.begin() + i, spirv.begin() + i + words);
    }
    i += words;
  }
  if (!limited) return {};
  output[3] = next;
  return output;
}

std::vector<uint32_t> WithEarlyTests(const std::vector<uint32_t>& spirv, const char*& reason) {
  constexpr uint32_t kMagic = 0x07230203u;
  constexpr uint32_t kOpEntryPoint = 15, kOpExecutionMode = 16;
  constexpr uint32_t kModelFragment = 4;
  constexpr uint32_t kEarlyMode = 9, kDepthModeReplacing = 12;
  reason = "";
  if (spirv.size() < 5 || spirv[0] != kMagic) {
    reason = "not SPIR-V";
    return {};
  }
  uint32_t entry = 0;
  size_t where = 0;
  for (size_t i = 5; i < spirv.size();) {
    const uint32_t words = spirv[i] >> 16;
    const uint32_t code = spirv[i] & 0xFFFF;
    if (words == 0 || i + words > spirv.size()) {
      reason = "malformed module";
      return {};
    }
    if (code == kOpEntryPoint && words >= 3) {
      if (spirv[i + 1] == kModelFragment) {
        if (entry) {
          reason = "more than one fragment entry point";
          return {};
        }
        entry = spirv[i + 2];
      }
      if (where < i + words) {
        where = i + words;
      }
    } else if (code == kOpExecutionMode && words >= 3) {
      if (spirv[i + 2] == kEarlyMode) {
        reason = "already declared";
        return {};
      }
      if (spirv[i + 2] == kDepthModeReplacing) {
        reason = "escribe gl_FragDepth";
        return {};
      }
      if (where < i + words) {
        where = i + words;
      }
    }
    i += words;
  }
  if (!entry || !where) {
    reason = "no fragment entry point";
    return {};
  }
  std::vector<uint32_t> output;
  output.reserve(spirv.size() + 3);
  output.insert(output.end(), spirv.begin(), spirv.begin() + where);
  output.push_back((3u << 16) | kOpExecutionMode);
  output.push_back(entry);
  output.push_back(kEarlyMode);
  output.insert(output.end(), spirv.begin() + where, spirv.end());
  return output;
}

struct PipelineKey {
  uint32_t vs = 0;
  uint32_t ps = 0;
  uint64_t entry = 0;
  uint32_t topology = 0;
  uint32_t specialization = 0;
  uint32_t formats[5] = {};
  uint32_t blend[4] = {};
  uint32_t masks = 0;
  uint32_t depth = 0;
  uint32_t rasterization = 0;
  uint32_t no_signs = 0;
  uint32_t fill2 = 0;
  uint32_t bools = 0;
  uint32_t spec2 = 0;
};
static_assert(std::has_unique_object_representations_v<PipelineKey>,
              "PipelineKey cannot have implicit padding: it is hashed and compared byte by byte");

struct AttributeRegister {
  uint32_t location = 0;
  uint32_t binding = 0;
  uint32_t format = 0;
  uint32_t offset = 0;
};

struct RegisterPipeline {
  static constexpr uint32_t kMaxAttributes = 16;
  static constexpr uint32_t kMaxBindings = 16;
  PipelineKey key;
  uint64_t vs_fingerprint = 0;
  uint64_t ps_fingerprint = 0;
  uint32_t n_attributes = 0;
  uint32_t n_bindings = 0;
  AttributeRegister attributes[kMaxAttributes] = {};
  uint32_t strides[kMaxBindings] = {};
};
constexpr size_t kKeyListV2 = sizeof(PipelineKey) - 8;
constexpr size_t kRecordListV2 = sizeof(RegisterPipeline) - 8;
static_assert(offsetof(PipelineKey, bools) == kKeyListV2, "the bools are the key's last 8 bytes");
static_assert(std::has_unique_object_representations_v<RegisterPipeline>,
              "RegisterPipeline is saved to disk byte by byte: no implicit padding");

struct Texture {
  ImageNative image;
  uint32_t layers = 1;
  uint32_t background = 0;
  uint64_t fingerprint = 0;
  uint64_t frame = UINT64_MAX;
  uint64_t raw_fingerprint = 0;
  uint64_t next = 0;
  uint32_t interval = 1;
  uint8_t late_changes = 0;
  uint32_t postponements = 0;
  uint64_t sample_fingerprint = 0;
  bool valid_sample = false;
  uint8_t consecutive_samples = 0;
  bool needs_upload = false;
  std::vector<uint8_t> data;
  uint32_t levels = 1;
  std::array<uint32_t, 16> level_displacement{};
  uint64_t bytes = 0;
  uint32_t in_flight = 0;
  uint64_t shape_content = 0;
  uint64_t content_key = 0;
  uint32_t address = 0;
  bool content_per_measure = false;
};

struct View {
  VkImage image = VK_NULL_HANDLE;
  VkImageView view = VK_NULL_HANDLE;
  uint32_t slot = 0;
  uint32_t heap = 0;
};

class DrawsVulkanImpl final : public DrawsVulkan {
 public:
  DrawsVulkanImpl(const VulkanDevice* vulkan_device, rex::memory::Memory* memory,
                    ContextTargets* context)
      : vulkan_device_(vulkan_device),
        dfn_(deferred::Table(vulkan_device->functions())),
        device_(vulkan_device->device()),
        memory_(memory),
        context_(context) {}

  ~DrawsVulkanImpl() override {
    ReportPayloadAudit("shutdown");
    StopBoolUpgrades();
    StopStats();
    StopPrewarmed();
    StopPreloadShaders();
    StopCopies();
    StopBindings();
    SaveCachePipelines();
    StopWriterCache();
    for (auto& [key, par] : pipelines_) {
      dfn_.vkDestroyPipeline(device_, par.second, nullptr);
    }
    if (cache_pipelines_ != VK_NULL_HANDLE) {
      destroy_cache_(device_, cache_pipelines_, nullptr);
    }
    for (auto& [key, framebuffer] : framebuffers_) {
      dfn_.vkDestroyFramebuffer(device_, framebuffer, nullptr);
    }
    for (VkFramebuffer framebuffer : fb_retired_) {
      dfn_.vkDestroyFramebuffer(device_, framebuffer, nullptr);
    }
    for (auto& [key, pass] : passes_) {
      dfn_.vkDestroyRenderPass(device_, pass, nullptr);
    }
    for (auto& [entry, shader_module] : modules_) {
      dfn_.vkDestroyShaderModule(device_, shader_module, nullptr);
    }
    for (auto& [entry, shader_module] : modules_rectangle_) {
      if (shader_module) dfn_.vkDestroyShaderModule(device_, shader_module, nullptr);
    }
    for (const auto& [hash, bucket] : modules_depth_half_) {
      for (const auto& entry : bucket)
        if (entry.module) dfn_.vkDestroyShaderModule(device_, entry.module, nullptr);
    }
    for (const auto& [hash, bucket] : modules_fragcoord_xy_) {
      for (const auto& entry : bucket)
        if (entry.module) dfn_.vkDestroyShaderModule(device_, entry.module, nullptr);
    }
    for (const auto& [hash, bucket] : modules_depth_quantize_) {
      for (const auto& entry : bucket)
        if (entry.module) dfn_.vkDestroyShaderModule(device_, entry.module, nullptr);
    }
    for (auto& [entry, shader_module] : modules_alpha_only_) {
      if (shader_module != VK_NULL_HANDLE) {
        dfn_.vkDestroyShaderModule(device_, shader_module, nullptr);
      }
    }
    for (auto& [entry, shader_module] : modules_z_early_) {
      if (shader_module != VK_NULL_HANDLE) {
        dfn_.vkDestroyShaderModule(device_, shader_module, nullptr);
      }
    }
    for (auto& [key, shader_module] : modules_7e3_) {
      if (shader_module != VK_NULL_HANDLE) {
        dfn_.vkDestroyShaderModule(device_, shader_module, nullptr);
      }
    }
    for (auto& [key, view] : views_) {
      dfn_.vkDestroyImageView(device_, view.view, nullptr);
    }
    for (auto& [key, texture] : textures_) {
      DestroyImage(texture.image);
    }
    for (auto& [key, par] : samplers_) {
      dfn_.vkDestroySampler(device_, par.first, nullptr);
    }
    for (ImageNative& empty : empty_) {
      DestroyImage(empty);
    }
    pool_textures_.Finish();
    if (sampler_empty_ != VK_NULL_HANDLE) dfn_.vkDestroySampler(device_, sampler_empty_, nullptr);
    if (layout_pipeline_ != VK_NULL_HANDLE)
      dfn_.vkDestroyPipelineLayout(device_, layout_pipeline_, nullptr);
    if (pool_ != VK_NULL_HANDLE) dfn_.vkDestroyDescriptorPool(device_, pool_, nullptr);
    if (pool_ubo_ != VK_NULL_HANDLE) dfn_.vkDestroyDescriptorPool(device_, pool_ubo_, nullptr);
    if (layout_ubo_ != VK_NULL_HANDLE) dfn_.vkDestroyDescriptorSetLayout(device_, layout_ubo_, nullptr);
    for (VkDescriptorSetLayout layout : layouts_) {
      if (layout != VK_NULL_HANDLE) dfn_.vkDestroyDescriptorSetLayout(device_, layout, nullptr);
    }
    for (const BufferUpload& s : shared_bufs_) {
      if (s.data) dfn_.vkUnmapMemory(device_, s.memory);
      if (s.buffer != VK_NULL_HANDLE) dfn_.vkDestroyBuffer(device_, s.buffer, nullptr);
      if (s.memory != VK_NULL_HANDLE) dfn_.vkFreeMemory(device_, s.memory, nullptr);
    }
    for (const BufferUpload& s : uploads_) {
      if (s.data) dfn_.vkUnmapMemory(device_, s.memory);
      if (s.buffer != VK_NULL_HANDLE) dfn_.vkDestroyBuffer(device_, s.buffer, nullptr);
      if (s.memory != VK_NULL_HANDLE) dfn_.vkFreeMemory(device_, s.memory, nullptr);
    }
    if (persist_data_) dfn_.vkUnmapMemory(device_, persist_memory_);
    if (persist_buffer_ != VK_NULL_HANDLE) dfn_.vkDestroyBuffer(device_, persist_buffer_, nullptr);
    if (persist_memory_ != VK_NULL_HANDLE) dfn_.vkFreeMemory(device_, persist_memory_, nullptr);
  }

  bool Initialize() {
    const auto& properties = vulkan_device_->properties();
    const std::pair<bool, const char*> requirements[] = {
        {properties.shaderInt64, "shaderInt64"},
        {properties.bufferDeviceAddress, "bufferDeviceAddress"},
        {properties.runtimeDescriptorArray, "runtimeDescriptorArray"},
        {properties.shaderSampledImageArrayDynamicIndexing,
         "shaderSampledImageArrayDynamicIndexing"},
        {properties.descriptorBindingPartiallyBound, "descriptorBindingPartiallyBound"},
        {properties.descriptorBindingSampledImageUpdateAfterBind,
         "descriptorBindingSampledImageUpdateAfterBind"},
        {properties.descriptorBindingUpdateUnusedWhilePending,
         "descriptorBindingUpdateUnusedWhilePending"},
    };
    for (const auto& [present, name] : requirements) {
      if (!present) {
        REXLOG_ERROR("[native] C6: the Vulkan device does not have {}: nothing is drawn", name);
        return false;
      }
    }
    buffer_address_ = reinterpret_cast<FnBufferAddress>(
        deferred::Proc(vulkan_device_->vulkan_instance()->functions().vkGetDeviceProcAddr, device_, "vkGetBufferDeviceAddress"));
    if (REXCVAR_GET(masseffect_native_gpu_labels) &&
        vulkan_device_->vulkan_instance()->extensions().ext_EXT_debug_utils) {
      label_gpu_ = reinterpret_cast<PFN_vkCmdInsertDebugUtilsLabelEXT>(
          deferred::Proc(vulkan_device_->vulkan_instance()->functions().vkGetDeviceProcAddr, device_, "vkCmdInsertDebugUtilsLabelEXT"));
      REXLOG_INFO("[native] ME GPU draw labels: {}", label_gpu_ ? "enabled" : "unavailable");
    }
    LoadCachePipelines();
    LoadDynamicState();
    if (!buffer_address_ || !CreateUpload() || !CreateDescriptors()) {
      return false;
    }
    pool_textures_.Start(vulkan_device_, textures_mb_max_);
    return CreateEmpty();
  }

  bool Draw(const SubmissionDraw& p) override {
    time_ = (++stopwatch_counter_ & (kStopwatchEach - 1)) == 0;
    auto mark = time_ ? std::chrono::steady_clock::now() : std::chrono::steady_clock::time_point{};
    const uint32_t* r = p.registers;
    if (!r || !p.vs) {
      return false;
    }
    if (ResolveFetchAuditEnabled()) {
      me_resolve_fetch_vs_ = p.vs->number;
      me_resolve_fetch_ps_ = p.ps ? int(p.ps->number) : -1;
    }
    if (PayloadAuditEnabled()) {
      me_payload_vs_ = p.vs->number;
      me_payload_ps_ = p.ps ? int(p.ps->number) : -1;
      for (uint32_t info : {gr::XE_GPU_REG_RB_COLOR_INFO, gr::XE_GPU_REG_RB_COLOR1_INFO,
                            gr::XE_GPU_REG_RB_COLOR2_INFO, gr::XE_GPU_REG_RB_COLOR3_INFO}) {
        const uint32_t format = (r[info] >> 16) & 15;
        if (format == 3 || format == 7 || format == 12) me_payload_hdr_ = true;
      }
    }
    const uint32_t edram_mode = r[gr::XE_GPU_REG_RB_MODECONTROL] & 0x7;
    if (edram_mode != uint32_t(xenos::EdramMode::kColorDepth) && edram_mode != 5) {
      return Reject(1, "EDRAM mode without color or depth");
    }
    const ShaderEntry* ps =
        edram_mode == uint32_t(xenos::EdramMode::kColorDepth) ? p.ps : nullptr;
    if (!ps && edram_mode == uint32_t(xenos::EdramMode::kColorDepth)) {
      return false;
    }
    const uint32_t starter = r[gr::XE_GPU_REG_VGT_DRAW_INITIATOR];
    const uint32_t type = starter & 0x3F;
    const uint32_t src_data = (starter >> 6) & 0x3;
    const bool indices32 = (starter >> 11) & 0x1;
    uint32_t count = starter >> 16;
    if (!count) {
      return true;
    }
    VkPrimitiveTopology topology;
    bool quads = false;
    bool fan = false;
    bool accepts_reset = false;
    bool tessellated = false;
    switch (type) {
      case 1:
        topology = VK_PRIMITIVE_TOPOLOGY_POINT_LIST;
        break;
      case 2:
        topology = VK_PRIMITIVE_TOPOLOGY_LINE_LIST;
        break;
      case 3:
        topology = VK_PRIMITIVE_TOPOLOGY_LINE_STRIP;
        accepts_reset = true;
        break;
      case 4:
        topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
        break;
      case 5:
        topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
        fan = true;
        accepts_reset = true;
        break;
      case 6:
        topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP;
        accepts_reset = true;
        break;
      case 8:
        topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
        break;
      case 13:
        topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
        quads = true;
        break;
      case 17:
        if ((r[gr::XE_GPU_REG_VGT_OUTPUT_PATH_CNTL] & 0x3) != 1) {
          return Reject(117, "triangle patches without tessellation");
        }
        topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
        tessellated = true;
        break;
      default:
        return Reject(100 + type, "primitive type not supported yet");
    }
    if (src_data == uint32_t(xenos::SourceSelect::kImmediate)) {
      return Reject(2, "immediate indices");
    }
    const bool no_clip = (r[gr::XE_GPU_REG_PA_CL_CLIP_CNTL] >> 16) & 0x1;
    const uint32_t sc_mode = r[gr::XE_GPU_REG_PA_SU_SC_MODE_CNTL];
    if (((sc_mode >> 3) & 0x3) == 2 && ((sc_mode >> 5) & 0x7) != 2) {
      return Reject(4, "polygons drawn as points or lines");
    }

    const VerticesEntry* entry = EntryFor(p);
    if (!entry) {
      return false;
    }
    Stage(0, mark);
    std::chrono::steady_clock::time_point t_indices_185 = mark;

    const uint32_t pitch = r[gr::XE_GPU_REG_RB_SURFACE_INFO] & 0x3FFF;
    static const uint32_t screen_width = uint32_t(rex::cvar::HasNonDefaultValue("video_mode_width") ?
        std::max<int32_t>(1, std::atoi(rex::cvar::GetFlagByName("video_mode_width").c_str())) : 1280);
    if (edram_mode == 5 && (pitch == 1280 || pitch == screen_width) && type != 8 &&
        REXCVAR_GET(masseffect_native_skip_prepass)) {
      return true;
    }
    const uint32_t register_mask =
        edram_mode == uint32_t(xenos::EdramMode::kColorDepth) ? r[gr::XE_GPU_REG_RB_COLOR_MASK] : 0;
    static constexpr uint32_t kInfoColor[4] = {
        gr::XE_GPU_REG_RB_COLOR_INFO, gr::XE_GPU_REG_RB_COLOR1_INFO,
        gr::XE_GPU_REG_RB_COLOR2_INFO, gr::XE_GPU_REG_RB_COLOR3_INFO};
    uint64_t keys[5] = {};
    uint32_t masks = 0;
    bool has_target = false;
    for (uint32_t i = 0; i < 4; ++i) {
      const uint32_t mask = (register_mask >> (i * 4)) & 0xF;
      if (!mask || !ps || !((ps->outputs >> i) & 0x1)) {
        continue;
      }
      const uint32_t info = r[kInfoColor[i]];
      const uint32_t format = (info >> 16) & 0xF;
      if (HostFormatTargetColor(format) == VK_FORMAT_UNDEFINED) {
        return Reject(200 + format, "color target format not supported yet");
      }
      keys[i] = (uint64_t(1) << 63) | (uint64_t(info & 0xFFF) << 24) | (uint64_t(format) << 16) |
                  (uint64_t((r[gr::XE_GPU_REG_RB_SURFACE_INFO] >> 16) & 3) << 40) | pitch;
      masks |= mask << (i * 4);
      has_target = true;
    }
    if (skip_invisibles_ && masks) {
      static constexpr uint32_t kBlendFor[4] = {
          gr::XE_GPU_REG_RB_BLENDCONTROL0, gr::XE_GPU_REG_RB_BLENDCONTROL1,
          gr::XE_GPU_REG_RB_BLENDCONTROL2, gr::XE_GPU_REG_RB_BLENDCONTROL3};
      const uint32_t control_color_inv = r[gr::XE_GPU_REG_RB_COLORCONTROL];
      const bool alpha_never =
          ((control_color_inv >> 3) & 0x1) && (control_color_inv & 0x7) == 0;
      uint32_t useful_masks = 0;
      for (uint32_t i = 0; i < 4; ++i) {
        const uint32_t i_mask = (masks >> (i * 4)) & 0xF;
        if (!i_mask) {
          continue;
        }
        const uint32_t m = r[kBlendFor[i]] & 0x1FFF1FFF;
        const bool copy_color = (m & 0x1F) == 0 && ((m >> 8) & 0x1F) == 1 && ((m >> 5) & 0x7) == 0;
        const bool copy_alpha =
            ((m >> 16) & 0x1F) == 0 && ((m >> 24) & 0x1F) == 1 && ((m >> 21) & 0x7) == 0;
        const bool writes_rgb = (i_mask & 0x7) != 0 && !copy_color;
        const bool writes_alpha = (i_mask & 0x8) != 0 && !copy_alpha;
        if (writes_rgb || writes_alpha) {
          useful_masks |= i_mask << (i * 4);
        }
      }
      if ((!useful_masks || alpha_never)) {
        const uint32_t dc = r[gr::XE_GPU_REG_RB_DEPTHCONTROL];
        const bool leaves_trail =
            !alpha_never && ((((dc >> 1) & 0x1) && ((dc >> 2) & 0x1)) || (dc & 0x1));
        ++counts_z_[alpha_never ? kInvisibleAlpha : kInvisibleBlend];
        if (!leaves_trail) {
          return true;
        }
        ++counts_z_[kInvisibleColorOnly];
      }
    }
    if (masks && ps && has_target) {
      const uint32_t control_color_now = r[gr::XE_GPU_REG_RB_COLORCONTROL];
      const bool test_alpha =
          ((control_color_now >> 3) & 0x1) && (control_color_now & 0x7) != 7;
      const bool discards = test_alpha || ps->discards || (ps->outputs & 0x10);
      if (pitch >= 1600) {
      } else if (discards) {
        ++scene_with_discard_;
      } else {
        ++scene_no_discard_;
      }
    }
    const bool target_shadows =
        pitch >= 1600 && keys[4] && !keys[0] && !keys[1] && !keys[2] && !keys[3];
    bool alpha_only = false;
    if (!masks && ps) {
      const uint32_t control_color_now = r[gr::XE_GPU_REG_RB_COLORCONTROL];
      const bool test_alpha =
          ((control_color_now >> 3) & 0x1) && (control_color_now & 0x7) != 7;
      const bool ps_writes_z = (ps->outputs & 0x10) != 0;
      if (!test_alpha && !ps->discards && !ps_writes_z) {
        ++draws_ps_useless_;
        if (cvars_per_frame_ ? no_ps_no_color_frame_ : NoPsNoColor()) {
          ps = nullptr;
        }
      } else {
        ++draws_ps_required_;
        if (pitch >= 1600) {
          (Float(r[kRegConstantsPs + 4]) != 0.0f ? ++shadows_active_alpha_ : ++shadows_off_alpha_);
        }
        if (cvars_per_frame_ ? ps_alpha_only_frame_ : PsAlphaOnly()) {
          alpha_only = true;
        }
      }
    }
    const bool early_vegetation = alpha_only && no_vegetation_;
    if (early_vegetation) {
      ++draws_vegetation_soon_;
      return true;
    }
    const uint32_t control_depth = r[gr::XE_GPU_REG_RB_DEPTHCONTROL];
    if (control_depth & 0x3) {
      const uint32_t info = r[gr::XE_GPU_REG_RB_DEPTH_INFO];
      keys[4] = (uint64_t(1) << 62) | (uint64_t(info & 0xFFF) << 24) |
                  (uint64_t((info >> 16) & 0x1) << 16) |
                  (uint64_t((r[gr::XE_GPU_REG_RB_SURFACE_INFO] >> 16) & 3) << 40) | pitch;
      has_target = true;
    }
    me::native::EdramBoundRequest bound_request;
    bound_request.pitch_pixels = pitch;
    bound_request.msaa = (r[gr::XE_GPU_REG_RB_SURFACE_INFO] >> 16) & 3;
    bound_request.depth_used = keys[4] != 0;
    bound_request.normalized_color_mask = uint16_t(masks);
    bound_request.views[0].base = uint32_t(keys[4] >> 24) & 0xFFF;
    for (uint32_t i = 0; i < 4; ++i)
      bound_request.views[i + 1].base = uint32_t(keys[i] >> 24) & 0xFFF;
    static const bool bound_memo_on =
        banjo::EnhancementActive(banjo::EnhancementGroup::kCpu, REXCVAR_GET(banjo_ring_bound_plan_memo));
    static const bool bound_memo_verify = REXCVAR_GET(banjo_cpu_verify);
    if (!(bound_memo_on && bound_memo_valid_ && me::native::SameBoundRequest(bound_request, bound_memo_request_))) {
      bound_memo_plan_ = me::native::PlanEdramBoundRanges(bound_request);
      bound_memo_request_ = bound_request;
      bound_memo_valid_ = true;
    } else {
      ++bound_memo_hits_;
      if (bound_memo_verify) [[unlikely]] {
        if (!me::native::SameBoundPlan(bound_memo_plan_, me::native::PlanEdramBoundRanges(bound_request))) {
          ::me::native::VerifyDifference();
          REXLOG_ERROR("[native] DIFFERENCE: EDRAM bound-plan memo (banjo_ring_bound_plan_memo) differs from the plan "
                       "for the same request");
          bound_memo_plan_ = me::native::PlanEdramBoundRanges(bound_request);
        }
      }
    }
    const auto& bound_plan = bound_memo_plan_;
    if (bound_plan.valid && bound_plan.suppressed_mask) {
      if (bound_plan.suppressed_mask & 1) keys[4] = 0;
      for (uint32_t i = 0; i < 4; ++i) {
        if (!(bound_plan.suppressed_mask & (1u << (i + 1)))) continue;
        keys[i] = 0;
        masks &= ~(0xFu << (4 * i));
      }
      if (++me_bound_collisions_ <= 8)
        REXLOG_INFO("[native] EDRAM same-base binding: requested {:02X}, active {:02X}, VS n{} PS n{}",
                    bound_plan.requested_mask, bound_plan.active_mask, p.vs->number,
                    ps ? int(ps->number) : -1);
      has_target = bound_plan.active_mask != 0;
    }
    if (!has_target || !pitch) {
      return true;
    }
    CutSubstage(15, t_indices_185);
    const uint32_t displacement = r[gr::XE_GPU_REG_VGT_INDX_OFFSET] & 0xFFFFFF;
    const bool reset = accepts_reset && ((sc_mode >> 21) & 0x1);
    float scale_bias = 0.0f, bias_displacement = 0.0f;
    if (type >= 4 && type != 8) {
      if (((sc_mode >> 11) & 0x1) && !(sc_mode & 0x1)) {
        scale_bias = Float(r[gr::XE_GPU_REG_PA_SU_POLY_OFFSET_FRONT_SCALE]);
        bias_displacement = Float(r[gr::XE_GPU_REG_PA_SU_POLY_OFFSET_FRONT_OFFSET]);
      }
      if (((sc_mode >> 12) & 0x1) && !((sc_mode >> 1) & 0x1) && scale_bias == 0.0f &&
          bias_displacement == 0.0f) {
        scale_bias = Float(r[gr::XE_GPU_REG_PA_SU_POLY_OFFSET_BACK_SCALE]);
        bias_displacement = Float(r[gr::XE_GPU_REG_PA_SU_POLY_OFFSET_BACK_OFFSET]);
      }
    } else if ((sc_mode >> 13) & 0x1) {
      scale_bias = Float(r[gr::XE_GPU_REG_PA_SU_POLY_OFFSET_FRONT_SCALE]);
      bias_displacement = Float(r[gr::XE_GPU_REG_PA_SU_POLY_OFFSET_FRONT_OFFSET]);
    }
    float bias[2] = {
        bias_displacement * (((r[gr::XE_GPU_REG_RB_DEPTH_INFO] >> 16) & 0x1)
                                    ? float(uint32_t(1) << 24)
                                    : float((uint32_t(1) << 24) - 1)),
        scale_bias * (1.0f / 16.0f)};
    if (target_shadows && type >= 4 && bias[0] == 0.0f && bias[1] == 0.0f && shadows_pending_bias_ != 0) {
      bias[1] = float(shadows_pending_bias_) * 0.1f;
    }
    const bool with_bias = bias[0] != 0.0f || bias[1] != 0.0f;
    if (with_bias && warnings_bias_ < 8 &&
        !Equal(bias, warned_bias_, sizeof(bias))) {
      ++warnings_bias_;
      std::memcpy(warned_bias_, bias, sizeof(bias));
      REXLOG_INFO("[native] C6: depth bias: scale {} offset {} "
                  "(mode {:08X}) -> constant {} slope {}",
                  scale_bias, bias_displacement, sc_mode, bias[0], bias[1]);
    }
    CutSubstage(16, t_indices_185);
    uint32_t vmin = UINT32_MAX;
    uint32_t vmax = 0;
    bool with_indices = false;
    bool indices_from_16 = false;
    bool indices_cache_hit = false, indices_cache_registrar = false;
    uint64_t indices_cache_offset = 0, indices_cache_frame_hit = 0, indices_cache_key = 0;
    uint64_t indices_cache_fingerprint = 0;
    uint64_t indices_cache_real_fingerprint = 0;
    const uint8_t* indices_cache_data = nullptr;
    bool indices_cache_rotate = false;
    indices_.clear();
    idx_entry_ = nullptr;
    idx_from_arena_ = idx_promote_ = false;
    if (src_data == uint32_t(xenos::SourceSelect::kDMA)) {
      const uint32_t size = r[gr::XE_GPU_REG_VGT_DMA_SIZE];
      const auto order = static_cast<xenos::Endian>(size >> 30);
      const uint32_t bytes = indices32 ? 4 : 2;
      const uint32_t base = r[gr::XE_GPU_REG_VGT_DMA_BASE] & ~(bytes - 1);
      if (count > (size & 0xFFFFFF) || uint64_t(base & 0x1FFFFFFF) + uint64_t(count) * bytes >
                                               kPhysicalMemory) {
        if (warnings_indices_ < 8) {
          ++warnings_indices_;
          REXLOG_WARN("[native] C6 diag: indices: count {} words {} VGT_DMA_SIZE {:08X} "
                      "VGT_DMA_BASE {:08X} 32-bit {} type {} VS n{} PS n{}",
                      count, size & 0xFFFFFF, size, r[gr::XE_GPU_REG_VGT_DMA_BASE], indices32,
                      type, p.vs->number, ps ? int(ps->number) : -1);
        }
        return Reject(7, "indices outside their buffer");
      }
      const uint8_t* data = memory_->TranslatePhysical(base & 0x1FFFFFFF);
      const uint32_t reset_index = r[gr::XE_GPU_REG_VGT_MULTI_PRIM_IB_RESET_INDX] & 0xFFFFFF;
      if (banjo_index_layouts_.insert(uint32_t(order) | (indices32 ? 4u : 0u) | (reset ? 8u : 0u)).second)
        REXLOG_INFO("[native] index layout seen: {} bit, endian {}, restart {}, type {}", indices32 ? 32 : 16,
                    uint32_t(order), reset, type);
      if (!indices32 && !reset && !displacement && !quads && !fan &&
          (order == xenos::Endian::k8in16 || order == xenos::Endian::kNone)) {
        indices16_.resize(count);
        uint16_t* output = indices16_.data();
        uint32_t min = 0xFFFF;
        uint32_t max = 0;
        if (indices_cache_active_ && type != 8 && !tessellated) {
          const uint32_t sinc = g_synchronizations_ring.load(std::memory_order_relaxed);
          if (sinc != indices_cache_sinc_view_) {
            indices_cache_sinc_view_ = sinc;
            ++indices_cache_generation_;
          }
          indices_cache_data = data;
          indices_cache_rotate = order == xenos::Endian::k8in16;
          indices_cache_key = (uint64_t(base & 0x1FFFFFFF) << 2) | (indices_cache_rotate ? 1u : 0u);
          const uint64_t bytes_i = uint64_t(count) * 2;
          static const bool epoch_key =
              banjo::EnhancementActive(banjo::EnhancementGroup::kCpu, REXCVAR_GET(banjo_ring_index_epoch));
          static const bool epoch_verify = REXCVAR_GET(banjo_cpu_verify);
          const bool epoch_rule = epoch_key && !index_epoch_failed_ && !InCommandBufferPages(base & 0x1FFFFFFF, bytes_i);
          const bool epoch_check = epoch_rule && (index_epoch_checks_left_ > 0 || epoch_verify);
          const uint64_t real = (!epoch_rule || epoch_check) && bytes_i <= 16384
                                    ? std::max<uint64_t>(1, RangeFingerprint(data, size_t(bytes_i)))
                                    : 0;
          indices_cache_fingerprint = epoch_rule ? 0 : real;
          indices_cache_real_fingerprint = real;
          IndicesEntryCache& e = indices_cache_[(indices_cache_key * 0x9E3779B97F4A7C15ull >> 40) &
                                                  (indices_cache_.size() - 1)];
          bool same = e.frame == frame_ && e.generation == indices_cache_generation_ &&
                      e.key == indices_cache_key && e.count == count && e.fingerprint == indices_cache_fingerprint;
          if (same && epoch_check && e.real_fingerprint && real) {
            if (index_epoch_checks_left_ > 0) --index_epoch_checks_left_;
            ++index_epoch_checked_;
            if (e.real_fingerprint != real) {
              ::me::native::VerifyDifference();
              index_epoch_failed_ = true;
              same = false;
              REXLOG_ERROR("[native] DIFFERENCE: index range {:08X} ({} indices) changed within a synchronization "
                           "epoch; banjo_ring_index_epoch off for the session", base, count);
            }
          }
          if (same) {
            min = e.vmin;
            max = e.vmax;
            indices_cache_hit = true;
            indices_cache_offset = e.offset;
            indices_cache_frame_hit = frame_;
            ++indices_cache_hits_;
            indices_cache_bytes_saved_ += bytes_i;
            if (indices_cache_hits_ % 50000 == 0) {
              REXLOG_INFO("[native] ME index cache: {} hits, {:.0f} MB neither converted nor copied, {} lost "
                          "due to buffer changes; banjo_ring_index_epoch {}, {} hits checked",
                          indices_cache_hits_, double(indices_cache_bytes_saved_) / 1048576.0,
                          indices_cache_lost_, index_epoch_failed_ ? "OFF after a difference" : "on",
                          index_epoch_checked_);
            }
          } else {
            indices_cache_registrar = true;
          }
        }
        idx_entry_ = nullptr;
        idx_from_arena_ = idx_promote_ = false;
        const bool arena = !indices_cache_hit && type != 8 && !tessellated &&
                           IndexPersistLookup(data, base & 0x1FFFFFFFu, count, order, min, max);
        if (!indices_cache_hit && (!arena || IndexCheckDue())) {
          uint32_t mn = 0xFFFF, mx = 0;
          IndicesFrom16(data, count, output, order == xenos::Endian::k8in16, mn, mx);
          if (arena) IndexCheck(output, count, mn, mx, min, max);
          if (!idx_from_arena_) {
            min = mn;
            max = mx;
          }
        }
        vmin = min;
        vmax = max;
        indices_from_16 = true;
      } else {
        indices_.resize(count);
        uint32_t* output = indices_.data();
        for (uint32_t i = 0; i < count; ++i) {
          uint32_t v;
          if (indices32) {
            uint32_t raw_bits;
            std::memcpy(&raw_bits, data + size_t(i) * 4, 4);
            v = xenos::GpuSwap(raw_bits, order) & 0xFFFFFF;
          } else {
            const bool in32 = order == xenos::Endian::k8in32 || order == xenos::Endian::k16in32;
            uint16_t raw_bits;
            std::memcpy(&raw_bits, data + size_t(in32 ? (i ^ 1u) : i) * 2, 2);
            v = order == xenos::Endian::k8in32 ? uint16_t((raw_bits >> 8) | (raw_bits << 8))
                : in32 ? raw_bits : xenos::GpuSwap(raw_bits, order);
          }
          if (reset && v == reset_index) {
            output[i] = UINT32_MAX;
            continue;
          }
          v = (v + displacement) & 0xFFFFFF;
          vmin = std::min(vmin, v);
          vmax = std::max(vmax, v);
          output[i] = v;
        }
      }
      if (vmin > vmax) {
        return true;
      }
      with_indices = true;
    } else {
      vmin = displacement;
      vmax = displacement + count - 1;
      if (quads || fan) {
        indices_.resize(count);
        for (uint32_t i = 0; i < count; ++i) {
          indices_[i] = displacement + i;
        }
        with_indices = true;
      }
    }
    uint32_t tess_word[4] = {};
    if (tessellated) {
      const uint32_t patches = count / 3;
      const uint32_t mode = r[gr::XE_GPU_REG_VGT_HOS_CNTL] & 0x3;
      float level_min, level_max;
      std::memcpy(&level_min, &r[gr::XE_GPU_REG_VGT_HOS_MIN_TESS_LEVEL], 4);
      std::memcpy(&level_max, &r[gr::XE_GPU_REG_VGT_HOS_MAX_TESS_LEVEL], 4);
      level_min += 1.0f;
      level_max += 1.0f;
      if (!patches || !with_indices) return Reject(117, "triangle patches without patch data");
      const auto index_at = [&](uint32_t i) -> uint32_t {
        return indices_from_16 ? uint32_t(indices16_[i]) : ((indices_[i] - displacement) & 0xFFFFFF);
      };
      float level = level_max;
      uint32_t first_patch = displacement;
      if (mode == 2) {
        level = level_min;
        for (uint32_t i = 0; i < patches * 3; ++i)
          level = std::max(level, std::min(std::max(float(index_at(i)) + 1.0f, level_min), level_max));
      } else {
        first_patch = index_at(0) + displacement;
        for (uint32_t k = 1; k < patches; ++k)
          if (index_at(k * 3) + displacement != first_patch + k)
            return Reject(117, "patch indices not consecutive");
      }
      uint32_t n = uint32_t(std::ceil(std::max(level, 1.0f)));
      if (mode != 0) n = (n + 1) & ~1u;
      n = std::min<uint32_t>(std::max<uint32_t>(n, 1), 64);
      static const bool flip = REXCVAR_GET(banjo_native_tess_flip);
      tess_word[0] = n | (flip ? 0x80000000u : 0u);
      tess_word[1] = first_patch;
      tess_word[2] = r[gr::XE_GPU_REG_VGT_MIN_VTX_INDX] & 0xFFFFFF;
      tess_word[3] = r[gr::XE_GPU_REG_VGT_MAX_VTX_INDX] & 0xFFFFFF;
      if (tess_logs_ < 8) {
        ++tess_logs_;
        REXLOG_INFO("[native] tessellated triangle patches: VS n{} mode {} patches {} level {:.2f} (range {:.1f}..{:.1f})"
                    " -> {} segments, first patch {}", p.vs->number, mode, patches, level, level_min, level_max, n,
                    first_patch);
      }
      count = patches * 3 * n * n;
      indices_.clear();
      indices16_.clear();
      static const bool tess_grid =
          banjo::EnhancementActive(banjo::EnhancementGroup::kNonCpu, REXCVAR_GET(banjo_gpu_tess_grid));
      const uint32_t points = (n + 1) * (n + 2) / 2;
      if (tess_grid && ::me::native::AbOn(39) && uint64_t(patches) * points < 0xFFFF) {
        const std::vector<uint16_t>& grid = TessGridIndices(patches, n, flip);
        indices16_.resize(grid.size());
        std::memcpy(indices16_.data(), grid.data(), grid.size() * sizeof(uint16_t));
        with_indices = true;
        indices_from_16 = true;
        indices_cache_hit = indices_cache_registrar = false;
        vmin = 0;
        vmax = patches * points - 1;
        tess_word[0] |= 0x40000000u;
        ++tess_grid_draws_;
        tess_grid_invocations_saved_ += uint64_t(count) - uint64_t(patches) * points;
      } else {
        with_indices = false;
        indices_from_16 = false;
        indices_cache_hit = indices_cache_registrar = false;
        vmin = 0;
        vmax = count - 1;
      }
    }
    if (vmax - vmin >= kMaxVerticesPerDraw) {
      return Reject(8, "vertex range too large");
    }
    if (quads) {
      const size_t n = indices_.size() / 4;
      converted_.resize(n * 6);
      for (size_t q = 0; q < n; ++q) {
        const uint32_t* i = &indices_[q * 4];
        uint32_t* o = &converted_[q * 6];
        o[0] = i[0]; o[1] = i[1]; o[2] = i[2];
        o[3] = i[0]; o[4] = i[2]; o[5] = i[3];
      }
      indices_.swap(converted_);
    }
    if (fan) {
      me::native::ConvertFan(indices_, converted_);
      indices_.swap(converted_);
      if (indices_.empty()) return true;
    }
    CutSubstage(17, t_indices_185);
    const uint32_t vertices = vmax - vmin + 1;

    struct Source {
      const uint8_t* data;
      xenos::Endian order;
      uint32_t bytes;
      uint64_t address;
      uint64_t base = 0;
    };
    std::array<Source, 16> sources{};
    if (entry->bindings.size() > sources.size()) {
      return Reject(9, "too many vertex streams");
    }
    VkDeviceSize bytes_vertices = 0;
    static const bool memexport_log = REXCVAR_GET(banjo_native_memexport_log);
    if (memexport_log && p.vs->memexport) {
      if (memexport_raw_logs_ < 400 && p.vs->number != 272) {
        ++memexport_raw_logs_;
        std::string raw;
        for (uint32_t reg = 128; reg < 132; ++reg) {
          const uint32_t* c = r + kRegConstantsVs + reg * 4;
          raw += fmt::format(" c{}={:08X},{:08X},{:08X},{:08X}", reg, c[0], c[1], c[2], c[3]);
        }
        std::string list;
        for (uint8_t reg : p.vs->memexport_constants) list += fmt::format(" {}", reg);
        REXLOG_INFO("[native] memexport raw: frame {} VS n{} type {} count {} vertices {}..{}{} | ALU constants{}", frame_,
                    p.vs->number, type, count, vmin, vmax, raw, list);
      }
      for (uint32_t reg = 0; reg < 256; ++reg) {
        const uint32_t* c = r + kRegConstantsVs + reg * 4;
        if (c[1] != 0x4B000000u || (c[2] >> 20) != 0x4B0u || (c[3] >> 23) != 0x96u) continue;
        const uint32_t base = (c[0] & 0x3FFFFFFFu) << 2;
        const uint32_t count = c[3] & 0x7FFFFF;
        memexport_ranges_.push_back({base, count * 16, frame_, p.vs->number});
        if (memexport_logged_.insert((uint64_t(p.vs->number) << 32) | base).second && memexport_logged_.size() < 200)
          REXLOG_INFO("[native] memexport: VS n{} c{} stream base {:08X} format {} num {} endian {} count {}",
                      p.vs->number, reg, base, (c[2] >> 8) & 0x3F, (c[2] >> 16) & 0x7, c[2] & 0x7, count);
      }
      if (memexport_ranges_.size() > 4096) memexport_ranges_.erase(memexport_ranges_.begin(), memexport_ranges_.begin() + 2048);
    }
    for (size_t b = 0; b < entry->bindings.size(); ++b) {
      const BindingVertices& binding = entry->bindings[b];
      const uint32_t d0 = r[kRegFetch + binding.slot * 2];
      const uint32_t d1 = r[kRegFetch + binding.slot * 2 + 1];
      if ((d0 & 0x3) != uint32_t(xenos::FetchConstantType::kVertex)) {
        return Reject(10, "invalid vertex fetch constant");
      }
      const uint64_t address = uint64_t(d0 & 0x1FFFFFFC);
      if (memexport_log && !p.vs->memexport) {
        for (const auto& range : memexport_ranges_) {
          if (range.frame + 2 < frame_ || address < range.base || address >= uint64_t(range.base) + range.bytes)
            continue;
          if (memexport_logged_.insert((uint64_t(0x80000000u | p.vs->number) << 32) | range.base).second &&
              memexport_logged_.size() < 400)
            REXLOG_INFO("[native] memexport consumer: VS n{} PS n{} binding {} stride {} address {:08X} in stream "
                        "{:08X} of VS n{}", p.vs->number, ps ? int32_t(ps->number) : -1, b, binding.stride,
                        uint32_t(address), range.base, range.vs);
          break;
        }
      }
      const uint64_t available = uint64_t((d1 >> 2) & 0xFFFFFF) * 4;
      const uint64_t begin = uint64_t(vmin) * binding.stride;
      uint64_t required = uint64_t(vertices) * binding.stride;
      if (begin + required > available) {
        Warn(11, "vertices beyond the end of their buffer: clipped");
        required = available > begin ? (available - begin) / binding.stride * binding.stride : 0;
      }
      if (!required || address + begin + required > kPhysicalMemory) {
        if (banjo_vertex_range_logs_ < 12) {
          ++banjo_vertex_range_logs_;
          REXLOG_INFO("[native] vertices outside their buffer: VS n{} binding {} slot {} stride {} address {:08X} "
                      "available {} vmin {} vmax {} indexed {} count {} type {} offset {}", p.vs->number, b,
                      binding.slot, binding.stride, address, available, vmin, vmax, with_indices, count, type,
                      displacement);
        }
        return Reject(12, "vertices outside memory");
      }
      sources[b] = {memory_->TranslatePhysical(uint32_t(address + begin)),
                     static_cast<xenos::Endian>(d1 & 0x3), uint32_t(required),
                     address + begin, address};
      bytes_vertices += (required + 3) & ~VkDeviceSize(3);
    }

    VerticesEntry rectangle_entry;
    std::array<std::vector<uint8_t>, 16> data_rectangle;
    static const bool audit_depth_rectangle = [] {
      const char* value = std::getenv("MASSEFFECT_NATIVE_AUDIT_DEPTH_RECTANGLE");
      return value && *value == '1';
    }();
    if (audit_depth_rectangle && me_constant_audit_hdr_ && type == 8 &&
        !masks && (control_depth & 0x76) == 0x76 &&
        me_depth_rectangle_audits_ < 16) {
      ++me_depth_rectangle_audits_;
      REXLOG_INFO("[native] depth rectangle audit {} VS n{} PS n{} pitch {} MSAA {} depthinfo {:08X} "
                  "stencil {:08X} clip {:08X} VTE {:08X} viewportZ {:08X}/{:08X}",
                  me_depth_rectangle_audits_, p.vs->number, ps ? int(ps->number) : -1,
                  pitch, (r[gr::XE_GPU_REG_RB_SURFACE_INFO] >> 16) & 3,
                  r[gr::XE_GPU_REG_RB_DEPTH_INFO], r[gr::XE_GPU_REG_RB_STENCILREFMASK],
                  r[gr::XE_GPU_REG_PA_CL_CLIP_CNTL], r[gr::XE_GPU_REG_PA_CL_VTE_CNTL],
                  r[gr::XE_GPU_REG_PA_CL_VPORT_ZSCALE], r[gr::XE_GPU_REG_PA_CL_VPORT_ZOFFSET]);
      for (const AttributeVertices& a : entry->attributes) {
        const Source& origin = sources[a.binding];
        const uint32_t stride = entry->bindings[a.binding].stride;
        for (uint32_t v = 0; v < std::min(vertices, 3u); ++v) {
          const uint64_t start = uint64_t(v) * stride + a.offset;
          uint32_t words[4]{};
          if (start < origin.bytes) {
            std::memcpy(words, origin.data + start,
                        std::min<uint64_t>(sizeof(words), origin.bytes - start));
            for (auto& word : words) word = xenos::GpuSwap(word, origin.order);
          }
          REXLOG_INFO("[native] depth rectangle attr {} format {} stride {} offset {} v{} "
                      "words {:08X} {:08X} {:08X} {:08X} asfloat {} {} {} {}",
                      a.location, uint32_t(a.format), stride, a.offset, v,
                      words[0], words[1], words[2], words[3], Float(words[0]),
                      Float(words[1]), Float(words[2]), Float(words[3]));
        }
      }
    }
    if (type == 8) {
      auto [it, inserted] = shaders_rectangle_.try_emplace(p.vs);
      if (inserted) it->second = me::native::ExpandRectangleShader(p.vs->shader->Spirv());
      const auto& shader = it->second;
      if (shader.words.empty()) return Reject(108, "rectangle VS interface unsupported");
      rectangle_entry = *entry;
      rectangle_entry.attributes.clear();
      for (const auto& mapping : shader.inputs) {
        const auto attr = std::find_if(entry->attributes.begin(), entry->attributes.end(),
            [&](const AttributeVertices& a) { return a.location == mapping[0]; });
        if (attr == entry->attributes.end()) return Reject(108, "rectangle missing VS input");
        for (uint32_t c = 0; c < 3; ++c) {
          auto a = *attr; a.location = mapping[c+1];
          a.offset += c * entry->bindings[a.binding].stride;
          rectangle_entry.attributes.push_back(a);
        }
      }
      const uint32_t rectangles = count / 3;
      if (!rectangles) {
        return true;
      }
      bytes_vertices = 0;
      for (size_t b = 0; b < entry->bindings.size(); ++b) {
        const uint32_t stride = entry->bindings[b].stride;
        const uint64_t bytes = uint64_t(rectangles) * 6 * 3 * stride;
        if (bytes > kUploadSize || stride > 2048 / 3)
          return Reject(108, "rectangle expanded stream exceeds limits");
        auto& data = data_rectangle[b]; data.resize(size_t(bytes));
        for (uint32_t q = 0; q < rectangles; ++q) {
          for (uint32_t c = 0; c < 3; ++c) {
            const uint32_t guest_index = with_indices
                ? (indices_from_16 ? indices16_[q*3+c] : indices_[q*3+c]) : displacement + q*3+c;
            const uint64_t offset = uint64_t(guest_index - vmin) * stride;
            if (guest_index < vmin || offset + stride > sources[b].bytes)
              return Reject(108, "rectangle corner outside stream");
            for (uint32_t v = 0; v < 6; ++v)
              std::memcpy(data.data() + (size_t(q)*18 + v*3 + c)*stride,
                          sources[b].data + offset, stride);
          }
        }
        sources[b].data = data.data(); sources[b].bytes = uint32_t(bytes);
        rectangle_entry.bindings[b].stride = stride * 3;
        bytes_vertices += bytes;
      }
      rectangle_entry.fingerprint = XXH3_64bits(rectangle_entry.attributes.data(),
          rectangle_entry.attributes.size()*sizeof(AttributeVertices));
      entry = &rectangle_entry;
      count = rectangles * 6; with_indices = false; indices_from_16 = false;
      indices_.clear(); indices16_.clear(); vmin = 0; vmax = count - 1;
      if (recorded_rectangles_.insert(p.vs->number).second)
        REXLOG_INFO("[native] rectangle post-VS expansion: VS n{}, {} attributes, {} rectangles",
                    p.vs->number, shader.inputs.size(), rectangles);
      if (rectangles_recorded_constants_.insert(p.vs->number).second) {
        for (uint32_t reg = 252; reg < 256; ++reg)
          REXLOG_INFO("[native] rectangle VS n{} guest c{} = {:08X} {:08X} {:08X} {:08X}",
                      p.vs->number, reg, r[kRegConstantsVs+reg*4], r[kRegConstantsVs+reg*4+1],
                      r[kRegConstantsVs+reg*4+2], r[kRegConstantsVs+reg*4+3]);
      }
    }
    CutSubstage(18, t_indices_185);
    Stage(1, mark);
    me_resolved_fetch_failed_this_draw_ = false;
    uint32_t shared[kSharedWords] = {};
    shared[kWordClampBounds] = 0xFF7FFFFFu;
    shared[kWordClampBounds + 1] = 0x7F7FFFFFu;
    uint32_t draw_signs = 0;
    uint32_t sign_slots = 0;
    VkDeviceSize bytes_textures = 0;
    textures_to_upload_.clear();
    const auto t_samplers =
        time_ ? std::chrono::steady_clock::now() : std::chrono::steady_clock::time_point{};
    const size_t samplers_ps = ps ? ps->samplers.size() : 0;
    const size_t samplers_vs = p.vs ? std::min<size_t>(p.vs->samplers.size(), kVsTextureSlots) : 0;
    for (size_t sampler_index = 0; sampler_index < samplers_ps + samplers_vs; ++sampler_index) {
      const bool vertex_stage = sampler_index >= samplers_ps;
      const SamplerShader& sampler =
          vertex_stage ? p.vs->samplers[sampler_index - samplers_ps] : ps->samplers[sampler_index];
      uint32_t* const vs_slot =
          vertex_stage ? shared + kWordVsTextures + (sampler_index - samplers_ps) * 6
          : sampler.register_value == 16 || sampler.register_value == 17
              ? shared + kWordPsHighTextures + (sampler.register_value - 16) * 6
              : nullptr;
      if (sampler.register_value >= (vertex_stage ? 32 : 18)) {
        if (const ShaderEntry* const skipped = vertex_stage ? p.vs : ps;
            tfetch_lod_logged_.size() < 96 &&
            tfetch_lod_logged_.insert((uint64_t(skipped->number) << 8) | 0x80u | sampler.register_value).second) {
          std::string all;
          for (const SamplerShader& each : skipped->samplers) all += fmt::format(" {}", each.register_value);
          REXLOG_WARN("[native] sampler NOT bound: {} n{} samples fetch constant {} (type {}); its samplers:{}",
                      vertex_stage ? "VS" : "PS", skipped->number, sampler.register_value, sampler.type, all);
        }
        continue;
      }
      const uint32_t* fetch = r + kRegFetch + uint32_t(sampler.register_value) * 6;
      uint32_t fetch_filtered[6];
      if (const ShaderEntry* const stage_entry = vertex_stage ? p.vs : ps;
          tfetch_filters_ && stage_entry->filters_override) {
        if (const uint16_t o = stage_entry->tfetch_filters[sampler.register_value & 31]) {
          const uint32_t mag = (o & 0x3) ^ 0x3, min = ((o >> 2) & 0x3) ^ 0x3, mip = ((o >> 4) & 0x3) ^ 0x3;
          const uint32_t aniso = ((o >> 6) & 0x7) ^ 0x7;
          const uint32_t g3 = fetch[3];
          uint32_t f3 = g3;
          if (mag != 3) f3 = (f3 & ~(0x3u << 19)) | (mag << 19);
          if (min != 3) f3 = (f3 & ~(0x3u << 21)) | (min << 21);
          if (mip != 3) f3 = (f3 & ~(0x3u << 23)) | (mip << 23);
          if (aniso != 7) f3 = (f3 & ~(0x7u << 25)) | (aniso << 25);
          if (f3 != g3) {
            std::memcpy(fetch_filtered, fetch, sizeof(fetch_filtered));
            fetch_filtered[3] = f3;
            fetch = fetch_filtered;
            ++tfetch_filter_uses_;
            if (tfetch_filter_logged_.size() < 48 &&
                tfetch_filter_logged_.insert((uint64_t(stage_entry->number) << 8) | sampler.register_value).second) {
              REXLOG_INFO("[native] sampler filters from the shader's fetch instruction (banjo_native_tfetch_filters): "
                          "{} n{} fetch constant {}: mag/min/mip/aniso {}/{}/{}/{} in the constant, {}/{}/{}/{} "
                          "in the instruction (3 and 7 = from the constant){}",
                          vertex_stage ? "VS" : "PS", stage_entry->number, sampler.register_value,
                          (g3 >> 19) & 0x3, (g3 >> 21) & 0x3, (g3 >> 23) & 0x3, (g3 >> 25) & 0x7, mag, min, mip, aniso,
                          stage_entry->filters_conflict ? "; this shader has fetches of one constant that disagree" : "");
            }
          }
        }
      }
      if (const ShaderEntry* const lod_entry = vertex_stage ? p.vs : ps;
          lod_entry->tfetch_lod_bias[sampler.register_value & 31] != 0 ||
          (((lod_entry->tfetch_register_lod | lod_entry->tfetch_register_gradients |
             (vertex_stage ? 0u : lod_entry->tfetch_no_computed_lod)) >> (sampler.register_value & 31)) & 1u)) [[unlikely]] {
        if (tfetch_lod_logged_.size() < 96 &&
            tfetch_lod_logged_.insert((uint64_t(lod_entry->number) << 8) | sampler.register_value).second) {
          const uint32_t reg = sampler.register_value & 31;
          REXLOG_INFO("[native] fetch with its own level of detail (not applied): {} n{} fetch constant {}: bias {:.3f} "
                      "levels, level from a register {}, computed level used {}, gradients from registers {}; texture "
                      "{:08X} {}x{} format {}",
                      vertex_stage ? "VS" : "PS", lod_entry->number, sampler.register_value,
                      float(lod_entry->tfetch_lod_bias[reg]) / 16.0f, (lod_entry->tfetch_register_lod >> reg) & 1u,
                      ((lod_entry->tfetch_no_computed_lod >> reg) & 1u) ? 0 : 1,
                      (lod_entry->tfetch_register_gradients >> reg) & 1u, fetch[1] & 0xFFFFF000u,
                      (fetch[2] & 0x1FFF) + 1, ((fetch[2] >> 13) & 0x1FFF) + 1, fetch[1] & 0x3F);
        }
      }
      ++samplers_prepared_;
      CacheSampler& cache = cache_samplers_[sampler.register_value];
      static const bool sampler_fast =
          banjo::EnhancementActive(banjo::EnhancementGroup::kCpu, REXCVAR_GET(banjo_ring_sampler_fast));
      const auto same_fetch = [](const uint32_t* a, const uint32_t* b) {
        uint64_t x[3], y[3];
        std::memcpy(x, a, sizeof(x));
        std::memcpy(y, b, sizeof(y));
        return ((x[0] ^ y[0]) | (x[1] ^ y[1]) | (x[2] ^ y[2])) == 0;
      };
      if ((cache_between_frames_ ? frame_ <= cache.valid_until : cache.frame == frame_) &&
          cache.generation == generation_textures_ && !RangeCheckDue(cache) &&
          (sampler_fast ? same_fetch(cache.fetch.data(), fetch) : Equal(cache.fetch.data(), fetch, sizeof(cache.fetch)))) {
        draw_signs |= (cache.slot >> 24) & kSignsEffective;
        sign_slots |= uint32_t(((cache.slot >> 24) & kSignsEffective) != 0) << sampler.register_value;
        if (vs_slot) {
          WriteVsTexture(vs_slot, cache.heap, cache.slot, cache.sampler, cache.width, cache.height);
        } else {
          shared[cache.heap * 16 + sampler.register_value] = cache.slot;
          shared[48 + sampler.register_value] = cache.sampler;
          if (sampler_fast) {
            std::memcpy(shared + kWordInvSize + sampler.register_value * 2, cache.inv, sizeof(cache.inv));
          } else {
            WriteInvSize(shared, sampler.register_value, cache.width, cache.height);
          }
        }
        ++samplers_cache_;
        continue;
      }
      uint32_t slot_texture = 0;
      uint32_t heap = 0;
      uint32_t slot_sampler = 0;
      uint32_t host_width = 0, host_height = 0;
      CacheSampler& per_fetch =
          cache_fetch_[XXH3_64bits(fetch, sizeof(uint32_t) * 6) & (cache_fetch_.size() - 1)];
      uint64_t valid_until = frame_;
      const CacheSampler checked = RangeCheckDue(per_fetch) && per_fetch.generation == generation_textures_ &&
                                           Equal(per_fetch.fetch.data(), fetch, sizeof(per_fetch.fetch))
                                       ? per_fetch : CacheSampler{};
      if ((cache_between_frames_ ? frame_ <= per_fetch.valid_until : per_fetch.frame == frame_) &&
          per_fetch.generation == generation_textures_ && !RangeCheckDue(per_fetch) &&
          Equal(per_fetch.fetch.data(), fetch, sizeof(per_fetch.fetch))) {
        slot_texture = per_fetch.slot;
        heap = per_fetch.heap;
        slot_sampler = per_fetch.sampler;
        valid_until = per_fetch.valid_until;
        host_width = per_fetch.width;
        host_height = per_fetch.height;
        ++samplers_cache_fetch_;
      } else {
        if (!Equal(per_fetch.fetch.data(), fetch, sizeof(per_fetch.fetch))) {
          ++(per_fetch.frame == UINT64_MAX ? fetch_empty_failures_ : fetch_failures_clash_);
        } else if (per_fetch.generation != generation_textures_) {
          ++fetch_failures_generation_;
        } else {
          ++fetch_expired_failures_;
        }
        bool punctual_sampling = false;
        me_resolve_fetch_sampler_ = sampler.register_value;
        PrepareTexture(fetch, slot_texture, heap, bytes_textures, punctual_sampling, valid_until,
                        host_width, host_height);
        if (me_resolved_fetch_failed_this_draw_) {
          return false;
        }
        slot_texture |= uint32_t(gpu_round_.sign_mask_skip ? EffectiveSigns(RemappedSigns(fetch))
                                                           : RemappedSigns(fetch)) << 24;
        slot_sampler = SlotSampler(fetch, punctual_sampling);
        if (checked.frame != UINT64_MAX) RangeCompare(checked, slot_texture, heap, slot_sampler, host_width, host_height);
        per_fetch.frame = frame_;
        LiveSync();
        if (per_fetch.generation != generation_textures_ || per_fetch.live != live_generation_) {
          per_fetch.live = live_generation_;
          fetch_live_.push_back(uint16_t(&per_fetch - cache_fetch_.data()));
          if (fetch_live_.size() > cache_fetch_.size()) LiveRebuild();
        }
        per_fetch.generation = generation_textures_;
        per_fetch.selective = generation_selective_;
        std::memcpy(per_fetch.fetch.data(), fetch, sizeof(per_fetch.fetch));
        per_fetch.slot = slot_texture;
        per_fetch.heap = heap;
        per_fetch.sampler = slot_sampler;
        per_fetch.valid_until = valid_until;
        per_fetch.width = host_width;
        per_fetch.height = host_height;
      }
      draw_signs |= (slot_texture >> 24) & kSignsEffective;
      sign_slots |= uint32_t(((slot_texture >> 24) & kSignsEffective) != 0) << sampler.register_value;
      if (vs_slot) {
        WriteVsTexture(vs_slot, heap, slot_texture, slot_sampler, host_width, host_height);
      } else {
        shared[heap * 16 + sampler.register_value] = slot_texture;
        shared[48 + sampler.register_value] = slot_sampler;
        WriteInvSize(shared, sampler.register_value, host_width, host_height);
      }
      cache.frame = frame_;
      cache.generation = generation_textures_;
      cache.selective = generation_selective_;
      std::memcpy(cache.fetch.data(), fetch, sizeof(cache.fetch));
      cache.slot = slot_texture;
      cache.heap = heap;
      cache.sampler = slot_sampler;
      cache.valid_until = valid_until;
      cache.width = host_width;
      cache.height = host_height;
      cache.inv[0] = host_width ? 1.0f / float(host_width) : 0.0f;
      cache.inv[1] = host_height ? 1.0f / float(host_height) : 0.0f;
    }
    if (time_) {
      sub_ns_[14] += uint64_t(std::chrono::duration_cast<std::chrono::nanoseconds>(
                                  std::chrono::steady_clock::now() - t_samplers)
                                  .count());
      ++sub_n_[14];
    }
    Stage(2, mark);
    if (used_upload_ && REXCVAR_GET(masseffect_native_sort_updates_texture)) {
      for (const Texture* texture : textures_to_upload_) {
        if (!texture->needs_upload || !texture->image.prepared) continue;
        if (++me_ordered_updates_ <= 16 || (me_ordered_updates_ & 255) == 0) {
          REXLOG_INFO("[native] ME texture update ordering: split {} before replacing {:08X} "
                      "{}x{} (command generation {})",
                      me_ordered_updates_, texture->address, texture->image.width,
                      texture->image.height, context_->GenerationCommands());
        }
        if (!context_->SendAndWait()) return false;
        break;
      }
    }
    struct IndexedSource {
      const uint8_t* data = nullptr;
      xenos::Endian order = xenos::Endian::kNone;
      uint32_t bytes = 0;
      uint64_t address = 0;
    };
    std::array<IndexedSource, 2> indexed_sources{};
    VkDeviceSize bytes_indexed = 0;
    bool indexed_unaligned = false;
    bool indexed_unpadded = false;
    static const bool skip_indexed = REXCVAR_GET(banjo_native_skip_indexed);
    if (skip_indexed && !p.vs->indexed_constants.empty()) return true;
    static const std::unordered_set<uint32_t> skip_vs = [] {
      std::unordered_set<uint32_t> numbers;
      const std::string list = REXCVAR_GET(banjo_native_skip_vs);
      size_t start = 0;
      while (start < list.size()) {
        const size_t comma = list.find(',', start);
        const std::string item = list.substr(start, comma == std::string::npos ? std::string::npos : comma - start);
        if (!item.empty()) numbers.insert(uint32_t(std::strtoul(item.c_str(), nullptr, 10)));
        if (comma == std::string::npos) break;
        start = comma + 1;
      }
      return numbers;
    }();
    if (!skip_vs.empty() && skip_vs.count(p.vs->number)) return true;
    for (size_t k = 0; k < p.vs->indexed_constants.size() && k < indexed_sources.size(); ++k) {
      const uint32_t slot = p.vs->indexed_constants[k];
      const uint32_t d0 = r[kRegFetch + slot * 2];
      const uint32_t d1 = r[kRegFetch + slot * 2 + 1];
      if ((d0 & 0x3) != uint32_t(xenos::FetchConstantType::kVertex)) continue;
      const uint64_t address = uint64_t(d0 & 0x1FFFFFFC);
      const uint64_t bytes = std::min<uint64_t>(uint64_t((d1 >> 2) & 0xFFFFFF) * 4, kIndexedFetchMaxBytes);
      if (!bytes || address + bytes > kPhysicalMemory) continue;
      indexed_sources[k] = {memory_->TranslatePhysical(uint32_t(address)), static_cast<xenos::Endian>(d1 & 0x3),
                            uint32_t(bytes), address};
      bytes_indexed += bytes + 16;
    }
    struct MemexportStream {
      uint32_t base;
      uint32_t bytes;
      uint32_t endian;
    };
    std::array<MemexportStream, kMemexportStreams> memexport_streams{};
    uint32_t n_memexport = 0;
    VkDeviceSize bytes_memexport = 0;
    if (p.vs->memexport && memexport_on_) {
      for (uint8_t reg : p.vs->memexport_constants) {
        const uint32_t* c = r + kRegConstantsVs + uint32_t(reg) * 4;
        if (c[1] != 0x4B000000u || (c[2] >> 20) != 0x4B0u || (c[3] >> 23) != 0x96u || (c[0] >> 30) != 1u) continue;
        const uint32_t base = (c[0] & 0x3FFFFFFFu) << 2;
        const uint32_t element = MemexportElementBytes((c[2] >> 8) & 0x3F);
        const uint64_t bytes = uint64_t(c[3] & 0x7FFFFF) * element;
        if (!element || !bytes || bytes > kMemexportMaxBytes || base + bytes > kPhysicalMemory) {
          ++memexport_refused_;
          continue;
        }
        bool repeated = false;
        for (uint32_t i = 0; i < n_memexport; ++i) repeated |= memexport_streams[i].base == base;
        if (repeated) continue;
        memexport_streams[n_memexport++] = {base, uint32_t(bytes), (c[2] & 0x7) >= 4 ? 2u : (c[2] & 0x7)};
        if (n_memexport == kMemexportStreams) break;
      }
    }
    const VkDeviceSize bytes_indices =
        indices_from_16 ? VkDeviceSize(indices16_.size()) * 2 : VkDeviceSize(indices_.size()) * 4;
    const VkDeviceSize gap_base_zero =
        vertices_base_zero_ && entry->bindings.size() == 1 ? VkDeviceSize(entry->bindings[0].stride) : 0;
    const VkDeviceSize required = gap_base_zero + bytes_vertices + bytes_indices + bytes_textures + bytes_indexed +
                                    bytes_memexport +
                                    2 * VkDeviceSize(kRegistersConstants) * 4 +
                                    kSharedWords * 4 + 64 * 8 +
                                    (use_ubo_ ? kUboBytesVs + kUboBytesPs + kUboBytesShared +
                                                     3 * alignment_ubo_
                                               : 0);
    if (required > kUploadSize) {
      return Reject(13, "draw larger than the upload buffer");
    }
    const bool shared_full =
        shared_separate_ && use_ubo_ &&
        shared_used_ + kUboBytesShared + alignment_ubo_ > kSharedSize;
    if (used_upload_ + required > kUploadSize || shared_full) {
      const auto before_send = std::chrono::steady_clock::now();
      const bool sent = context_->SendAndWait();
      ++full_sends_;
      ns_full_sends_ += uint64_t(std::chrono::duration_cast<std::chrono::nanoseconds>(
                                        std::chrono::steady_clock::now() - before_send)
                                        .count());
      if (!sent) {
        return false;
      }
    }

    if (memexport_on_ && (p.vs->memexport ? memexport_war_pending_ : memexport_raw_pending_)) {
      if (active_pass_) FinishPass();
      memexport_barrier_now_ = true;
    }
    uint64_t pass_key;
    if (key_fast_pass_ && pass_valid_keys_ && Equal(keys, pass_keys_, sizeof(keys))) {
      const uint64_t n = ++keys_fast_pass_;
      pass_key = (n <= kKeysPassToCheck || (n & 4095) == 0) ? CheckPassKey(keys, n) : pass_key_;
    } else {
      pass_key = XXH3_64bits(keys, sizeof(keys));
    }
    if (!active_pass_ || pass_key != pass_key_ ||
        pass_generation_ != context_->GenerationCommands()) {
      const auto before_pass = std::chrono::steady_clock::now();
      if (pass_generation_ != context_->GenerationCommands()) {
        ++passes_per_generation_;
      } else if (!active_pass_ && pass_key == pass_key_) {
        ++resumed_passes_;
      } else {
        ++passes_per_target_;
      }
      FinishPass();
      const auto after_finish = std::chrono::steady_clock::now();
      if (time_) {
        stages_ns_[8] += uint64_t(std::chrono::duration_cast<std::chrono::nanoseconds>(
            after_finish - before_pass).count());
      }
      const bool started = BeginPass(r, keys, pitch, pass_key);
      const auto after_pass = std::chrono::steady_clock::now();
      ns_passes_ += uint64_t(
          std::chrono::duration_cast<std::chrono::nanoseconds>(after_pass - before_pass).count());
      if (time_) {
        stages_ns_[7] += uint64_t(
            std::chrono::duration_cast<std::chrono::nanoseconds>(after_pass - before_pass).count());
      }
      if (!started) {
        return false;
      }
    }
    const VkCommandBuffer cmd = pass_commands_;
    if (recording_generation_ != context_->GenerationCommands()) {
      recording_generation_ = context_->GenerationCommands();
      pipeline_bound_ = VK_NULL_HANDLE;
      eds_valid_ = false;
      bound_valid_key_ = false;
      sets_bound_ = false;
      ubo_bound_ = false;
      recorded_state_ = false;
      recorded_bindings_ = 0;
    }

    Stage(3, mark);
    for (Texture* texture : textures_to_upload_) {
      if (!UploadTexture(*texture)) {
        return false;
      }
    }
    std::array<VkDeviceSize, 16> offsets_vertices{};
    bool memexport_redirected = false;
    std::array<VkBuffer, 16> buffers_foreign{};
    if (dedupe_active_) PersistSync();
    const bool persist_on = persist_ready_ && dedupe_active_ && persist_.active() && type != 8 &&
                            ::me::native::g_ab_off_target.load(std::memory_order_relaxed) != 11 &&
                            !(ps && ps->shader && ps->shader->fingerprint == kSkyFingerprint);
    const uint64_t persist_position = persist_submitted_ ? g_ring_progress.position : 0;
    const auto before_vertices =
        time_ ? std::chrono::steady_clock::now() : std::chrono::steady_clock::time_point{};
    for (size_t b = 0; b < entry->bindings.size(); ++b) {
      const Source& source = sources[b];
      if (diag_vertices_repeated_) {
        NoteVerticesRepeated(source.address, source.bytes, uint32_t(source.order), source.data);
      }
      static const bool diag_union = REXCVAR_GET(banjo_diag_vertex_union);
      if (diag_union) NoteVertexUnion(source.address, source.bytes, source.base, uint32_t(source.order));
      VkDeviceSize offset;
      static const uint32_t max_fingerprint = uint32_t(REXCVAR_GET(masseffect_native_dedupe_max_fingerprint));
      const bool in_command_buffer = InCommandBufferPages(source.address, source.bytes);
      static const bool epoch_key =
          banjo::EnhancementActive(banjo::EnhancementGroup::kCpu, REXCVAR_GET(banjo_ring_vertex_epoch));
      const bool epoch_rule = epoch_key && !vertex_epoch_failed_ && max_fingerprint &&
                              ::me::native::g_ab_off_target.load(std::memory_order_relaxed) != 13;
      const bool small_by_address = epoch_rule && !in_command_buffer && source.bytes <= max_fingerprint;
      const uint64_t vertices_fingerprint = dedupe_active_ && type != 8 && !small_by_address &&
                                                (!max_fingerprint || source.bytes <= max_fingerprint || in_command_buffer)
          ? std::max<uint64_t>(1, REXCVAR_GET(masseffect_native_dedupe_sample)
                                      ? SampleFingerprint(source.data, source.bytes, source.bytes)
                                      : XXH3_64bits(source.data, source.bytes)) : 0;
      const uint64_t discrepancies_before = dedupe_.discrepancies();
      const bool repacked = std::any_of(entry->repacks.begin(), entry->repacks.end(),
                                        [b](const RepackVertices& rp) { return rp.binding == b; });
      if (memexport_on_ && type != 8 && !repacked &&
          MemexportRedirect(source.address, source.bytes, uint32_t(source.order), offset)) {
        offsets_vertices[b] = offset;
        memexport_redirected = true;
        buffers_foreign[b] = memexport_buffer_;
        ++memexport_redirects_;
        continue;
      }
      static const bool proven_first =
          banjo::EnhancementActive(banjo::EnhancementGroup::kCpu, REXCVAR_GET(banjo_ring_vertex_proven_first));
      if (proven_first && persist_on && !in_command_buffer && source.bytes >= kPersistMinBytes && !persist_.stopped()) {
        const PersistVertices::Entry* const proven_entry = persist_.Peek(
            source.address, source.bytes, uint32_t(source.order), repacked ? RepackSignature(*entry, b) : 0);
        if (proven_entry) {
          const int proven = persist_.Proven(*proven_entry, vertices_fingerprint, persist_position);
          if (proven && CheckPersistent(source.data, source.bytes, source.order, *entry, b, repacked,
                                        proven_entry->offset, source.address)) {
            persist_.NoteHit(source.bytes, proven);
            ++persist_proven_first_;
            offsets_vertices[b] = proven_entry->offset;
            buffers_foreign[b] = persist_buffer_;
            continue;
          }
        }
      }
      if (dedupe_active_ && type != 8 && !repacked &&
          dedupe_.Search(source.address, source.bytes, uint32_t(source.order), offset,
                         vertices_fingerprint) &&
          (!small_by_address || CheckEpochCopy(source.data, source.bytes, source.order, offset, source.address))) {
        vertex_epoch_reuses_ += small_by_address ? 1 : 0;
        offsets_vertices[b] = offset;
        continue;
      }
      static const bool contain_key =
          banjo::EnhancementActive(banjo::EnhancementGroup::kCpu, REXCVAR_GET(banjo_ring_vertex_containment));
      const bool contain = dedupe_active_ && contain_key && !contain_failed_ && type != 8 && !repacked &&
                           max_fingerprint && (source.bytes > max_fingerprint || epoch_rule) && !in_command_buffer;
      if (contain && contain_.Search(source.base, source.address, source.bytes, uint32_t(source.order), offset)) {
        static const bool verify = REXCVAR_GET(banjo_cpu_verify);
        if (contain_checks_left_ > 0 || verify) {
          if (contain_checks_left_ > 0) --contain_checks_left_;
          CheckContained(source.data, source.bytes, source.order, offset, source.address);
        }
        offsets_vertices[b] = offset;
        continue;
      }
      if (dedupe_.discrepancies() != discrepancies_before && dedupe_.discrepancies() <= 8) {
        REXLOG_WARN("[native] stale vertex reuse prevented: address {:08X}, {} bytes, "
                    "frame {}, discrepancy {}", source.address, source.bytes,
                    frame_, dedupe_.discrepancies());
      }
      PersistVertices::Entry* persist_entry = nullptr;
      bool persist_promote = false;
      if (persist_on && !in_command_buffer && source.bytes >= kPersistMinBytes) {
        if (contain && contain_arena_.Search(source.base, source.address, source.bytes, uint32_t(source.order), offset) &&
            CheckPersistent(source.data, source.bytes, source.order, *entry, b, false, offset, source.address)) {
          persist_.NoteHit(source.bytes, true);
          offsets_vertices[b] = offset;
          buffers_foreign[b] = persist_buffer_;
          continue;
        }
        persist_entry = persist_.Open(source.address, source.bytes, uint32_t(source.order),
                                      repacked ? RepackSignature(*entry, b) : 0);
      }
      uint64_t persist_through = 0;
      if (persist_entry && !persist_.stopped()) {
        const int proven = persist_.Proven(*persist_entry, vertices_fingerprint, persist_position);
        bool hit = proven != 0;
        if (!proven && !persist_.LeftAlone(*persist_entry)) {
          persist_through = persist_submitted_ ? RingSubmitted() : 0;
          static const bool diag_overlap = REXCVAR_GET(banjo_diag_vertex_overlap);
          if (diag_overlap) NoteJudgedRange(source.address, source.bytes);
          const uint32_t lock_now = ::banjo::d3d::locks::Now();
          const size_t lock_slot = persist_.SlotOf(*persist_entry);
          static const bool lock_rule_key =
              banjo::EnhancementActive(banjo::EnhancementGroup::kCpu, REXCVAR_GET(banjo_ring_vertex_lock_rule));
          static const bool lock_rule_verify = REXCVAR_GET(banjo_cpu_verify);
          const bool lock_rule = lock_rule_key && !lock_rule_failed_ && ::me::native::AbOn(23) &&
                                 persist_entry->seen && lock_slot < lock_seq_.size() && lock_seq_[lock_slot] &&
                                 ::banjo::d3d::locks::Untouched(uint32_t(source.address), source.bytes,
                                                                lock_seq_[lock_slot]);
          const bool lock_rule_reads = !lock_rule || lock_rule_verify || (++lock_rule_uses_ & 63u) == 0;
          const uint64_t fingerprint =
              lock_rule_reads ? RangeFingerprint(source.data, source.bytes)
                              : persist_entry->hash;
          if (lock_rule && !lock_rule_reads) {
            ++lock_rule_skipped_;
            lock_rule_bytes_ += source.bytes;
          } else if (lock_rule) {
            ++lock_rule_checked_;
            if (fingerprint != persist_entry->hash) {
              lock_rule_failed_ = true;
              ::me::native::VerifyDifference();
              REXLOG_ERROR("[native] DIFFERENCE: a vertex block changed without a Lock of its pages ({:08X}, {} bytes, "
                           "frame {}); banjo_ring_vertex_lock_rule off for the session", uint32_t(source.address),
                           source.bytes, frame_);
            }
          }
          if (persist_entry->seen && lock_slot < lock_seq_.size() && lock_seq_[lock_slot]) {
            const bool untouched = ::banjo::d3d::locks::Untouched(uint32_t(source.address), source.bytes,
                                                                  lock_seq_[lock_slot]);
            const bool same = persist_entry->hash == fingerprint;
            ++lock_census_[(untouched ? 0 : 2) + (same ? 0 : 1)];
            if (untouched && !same && lock_census_logged_ < 16) {
              ++lock_census_logged_;
              REXLOG_INFO("[native] Lock census: a vertex block changed without a Lock of its pages ({:08X}, {} bytes, "
                          "frame {})", uint32_t(source.address), source.bytes, frame_);
            }
          }
          if (lock_slot < lock_seq_.size()) lock_seq_[lock_slot] = lock_now;
          const auto outcome = persist_.Judge(*persist_entry, fingerprint, vertices_fingerprint, persist_through);
          hit = outcome == PersistVertices::Outcome::kHit;
          persist_promote = outcome == PersistVertices::Outcome::kPromote;
        }
        static const bool check_rules = REXCVAR_GET(banjo_diag_vertex_persistent_check);
        if (proven && check_rules) {
          ++persist_rule_checked_[proven - 1];
          if (RangeFingerprint(source.data, source.bytes) != persist_entry->hash) {
            ::me::native::VerifyDifference();
            REXLOG_ERROR("[native] DIFFERENCE: a persistent vertex block ({:08X}, {} bytes) taken as proven ({}) no "
                         "longer has its guest bytes; banjo_ring_vertex_persistent off for the session", source.address,
                         source.bytes, proven == 2 ? "submitted before the last read" : "same interval");
            persist_.Stop();
            contain_arena_.Forget();
            hit = false;
          }
        }
        if (hit && CheckPersistent(source.data, source.bytes, source.order, *entry, b, repacked, persist_entry->offset,
                                   source.address)) {
          persist_.NoteHit(source.bytes, proven);
          offset = persist_entry->offset;
          offsets_vertices[b] = offset;
          buffers_foreign[b] = persist_buffer_;
          if (contain) contain_arena_.Note(source.base, source.address, source.bytes, uint32_t(source.order), offset);
          continue;
        }
      }
      const bool in_arena =
          persist_promote && !persist_.stopped() &&
          persist_.Allocate(source.bytes,
                            vertices_base_zero_ && entry->bindings.size() == 1 ? entry->bindings[0].stride : 0, offset);
      if (in_arena) {
      } else if (vertices_base_zero_ && entry->bindings.size() == 1) {
        ReserveMultiple(source.bytes, entry->bindings[0].stride, offset);
      } else {
        Reserve(source.bytes, 4, offset);
      }
      const WorkCopy work{source.data, (in_arena ? persist_data_ : upload_data_) + offset, source.bytes / 4,
                          source.order};
      const uint64_t audit_bytes = uint64_t(work.words) * 4;
      const bool audit_vertex = (type == 8 || !active_copies_) &&
          source.address + audit_bytes <= kPhysicalMemory && StartPayloadAudit(1, audit_bytes);
      const uint64_t audit_before = audit_vertex ? XXH3_64bits(source.data, size_t(audit_bytes)) : 0;
      static const bool repack_cached =
          banjo::EnhancementActive(banjo::EnhancementGroup::kCpu, REXCVAR_GET(banjo_repack_cached));
      if (repacked && repack_cached) {
        std::vector<uint8_t>& scratch = repack_scratch_;
        const size_t bytes = size_t(work.words) * 4;
        if (scratch.size() < bytes) scratch.resize(bytes);
        CopyVertices({work.source, scratch.data(), work.words, work.order});
        const uint32_t stride = entry->bindings[b].stride;
        for (const RepackVertices& rp : entry->repacks) {
          if (rp.binding != b || !stride) continue;
          for (uint64_t at = rp.offset; at + 4 <= bytes; at += stride)
            RepackWord1011(scratch.data() + at, rp.format, rp.with_sign);
        }
        std::memcpy(work.target, scratch.data(), bytes);
      } else {
        if (repacked || in_arena || type == 8 || !active_copies_ || !EnqueueCopy(work)) {
          CopyVertices(work);
        }
        if (repacked) {
          const uint32_t stride = entry->bindings[b].stride;
          for (const RepackVertices& rp : entry->repacks) {
            if (rp.binding != b || !stride) continue;
            for (uint64_t at = rp.offset; at + 4 <= source.bytes; at += stride)
              RepackWord1011(work.target + at, rp.format, rp.with_sign);
          }
        }
      }
      if (audit_vertex) {
        std::vector<uint8_t> raw(size_t(audit_bytes), 0);
        for (uint32_t i = 0; i < work.words; ++i) {
          uint32_t word;
          std::memcpy(&word, work.target + size_t(i) * 4, 4);
          word = xenos::GpuSwap(word, work.order);
          std::memcpy(raw.data() + size_t(i) * 4, &word, 4);
        }
        FinalizePayloadAudit(1, source.address, audit_bytes, audit_before,
                              XXH3_64bits(source.data, size_t(audit_bytes)),
                              XXH3_64bits(raw.data(), raw.size()));
      }
      bytes_vertices_ += source.bytes;
      offsets_vertices[b] = offset;
      if (in_arena) {
        persist_.Commit(*persist_entry, offset, vertices_fingerprint, persist_through);
        persist_dirty_lo_ = std::min<uint64_t>(persist_dirty_lo_, offset);
        persist_dirty_hi_ = std::max<uint64_t>(persist_dirty_hi_, offset + source.bytes);
        buffers_foreign[b] = persist_buffer_;
        if (contain) contain_arena_.Note(source.base, source.address, source.bytes, uint32_t(source.order), offset);
        continue;
      }
      if (dedupe_active_ && type != 8 && !repacked) {
        dedupe_.Note(source.address, source.bytes, uint32_t(source.order), offset,
                       vertices_fingerprint);
      }
      if (contain) contain_.Note(source.base, source.address, source.bytes, uint32_t(source.order), offset);
    }
    if (time_) {
      ns_vertices_ += uint64_t(std::chrono::duration_cast<std::chrono::nanoseconds>(
                                   std::chrono::steady_clock::now() - before_vertices)
                                   .count());
    }
    VkDeviceSize offset_indices = 0;
    VkBuffer buffer_indices = upload_;
    if (with_indices && indices_from_16 && idx_from_arena_) {
      offset_indices = idx_offset_;
      buffer_indices = persist_buffer_;
      ++idx_hits_;
      idx_bytes_saved_ += uint64_t(indices16_.size()) * 2;
    } else if (with_indices && indices_from_16 && idx_promote_ && idx_entry_ && !persist_.stopped() &&
               persist_.Allocate(uint32_t(indices16_.size() * 2), 4, idx_offset_)) {
      const size_t bytes = indices16_.size() * 2;
      std::memcpy(persist_data_ + idx_offset_, indices16_.data(), bytes);
      persist_.Commit(*idx_entry_, idx_offset_, 0, idx_through_);
      persist_dirty_lo_ = std::min<uint64_t>(persist_dirty_lo_, idx_offset_);
      persist_dirty_hi_ = std::max<uint64_t>(persist_dirty_hi_, idx_offset_ + bytes);
      IndexBlock& block = index_blocks_[persist_.SlotOf(*idx_entry_)];
      block = {idx_entry_->key, uint32_t(bytes), uint32_t(idx_offset_), vmin, vmax};
      offset_indices = idx_offset_;
      buffer_indices = persist_buffer_;
      ++idx_promoted_;
    } else if (with_indices && indices_cache_hit && indices_cache_frame_hit == frame_) {
      offset_indices = indices_cache_offset;
    } else if (with_indices) {
      if (indices_cache_hit) {
        uint32_t mn = 0xFFFF, mx = 0;
        IndicesFrom16(indices_cache_data, uint32_t(indices16_.size()), indices16_.data(), indices_cache_rotate, mn, mx);
        ++indices_cache_lost_;
      }
      Reserve(bytes_indices, 4, offset_indices);
      bytes_indices_uploaded_ += bytes_indices;
      std::memcpy(upload_data_ + offset_indices,
                  indices_from_16 ? static_cast<const void*>(indices16_.data())
                                : static_cast<const void*>(indices_.data()),
                  size_t(bytes_indices));
      if (indices_cache_registrar || indices_cache_hit) {
        IndicesEntryCache& e = indices_cache_[(indices_cache_key * 0x9E3779B97F4A7C15ull >> 40) &
                                                (indices_cache_.size() - 1)];
        e.key = indices_cache_key;
        e.count = uint32_t(indices16_.size());
        e.vmin = vmin;
        e.vmax = vmax;
        e.offset = offset_indices;
        e.fingerprint = indices_cache_fingerprint;
        e.real_fingerprint = indices_cache_real_fingerprint;
        e.frame = frame_;
        e.generation = indices_cache_generation_;
      }
    }
    for (uint32_t info : {gr::XE_GPU_REG_RB_COLOR_INFO, gr::XE_GPU_REG_RB_COLOR1_INFO,
                          gr::XE_GPU_REG_RB_COLOR2_INFO, gr::XE_GPU_REG_RB_COLOR3_INFO}) {
      const uint32_t format = (r[info] >> 16) & 15;
      if (format == 3 || format == 7 || format == 12) me_constant_audit_hdr_ = true;
    }
    const uint32_t bytes_vs = std::min<uint32_t>(p.vs->constants_bytes, kRegistersConstants * 4);
    static const bool dedupe =
        banjo::EnhancementActive(banjo::EnhancementGroup::kCpu, REXCVAR_GET(banjo_ring_constants_dedupe));
    static const bool dedupe_verify = REXCVAR_GET(banjo_cpu_verify);
    static const bool adaptive =
        banjo::EnhancementActive(banjo::EnhancementGroup::kCpu, REXCVAR_GET(banjo_ring_constants_adaptive));
    const auto looks = [this](int stage) { return !adaptive || adaptive_pause_[stage] == 0; };
    const auto looked = [this](int stage, bool equal) {
      if (!adaptive) return;
      adaptive_hits_[stage] += equal ? 1 : 0;
      if (++adaptive_tries_[stage] < 1024) return;
      if (adaptive_hits_[stage] < 16) {
        adaptive_pause_[stage] = 16384;
        ++adaptive_pauses_;
      }
      adaptive_tries_[stage] = adaptive_hits_[stage] = 0;
    };
    const auto shadow = [this, &looks](int stage, uint8_t* to, const uint8_t* from, uint32_t bytes) {
      if (looks(stage)) {
        std::memcpy(to, from, bytes);
        shadow_current_[stage] = true;
      } else {
        shadow_current_[stage] = false;
        --adaptive_pause_[stage];
      }
    };
    const uint8_t* const constants_vs = reinterpret_cast<const uint8_t*>(r + kRegConstantsVs);
    const bool compare_vs =
        dedupe && !dedupe_failed_ && ::me::native::g_ab_off_target.load(std::memory_order_relaxed) != 3 &&
        constants_vs_generation_ != p.generation_constants_vs && constants_vs_epoch_ == epoch_upload_ &&
        bytes_vs <= constants_vs_bytes_ && looks(0) && (shadow_current_[0] || !adaptive);
    const bool equal_vs = compare_vs && std::memcmp(shadow_constants_vs_.data(), constants_vs, bytes_vs) == 0;
    if (compare_vs) looked(0, equal_vs);
    if (equal_vs &&
        (!dedupe_verify || DedupeStillUploaded(upload_data_ + constants_vs_offset_, constants_vs, bytes_vs, "VS"))) {
      constants_vs_generation_ = p.generation_constants_vs;
      ++deduped_constants_[0];
    } else if (constants_vs_generation_ != p.generation_constants_vs ||
        constants_vs_epoch_ != epoch_upload_ || bytes_vs > constants_vs_bytes_) {
      ++reuploaded_vs_[constants_vs_generation_ != p.generation_constants_vs ? 0
                      : constants_vs_epoch_ != epoch_upload_                 ? 1
                                                                              : 2];
      Reserve(use_ubo_ ? std::max<VkDeviceSize>(bytes_vs, kUboBytesVs) : bytes_vs, use_ubo_ ? alignment_ubo_ : 16,
               constants_vs_offset_);
      std::memcpy(upload_data_ + constants_vs_offset_, r + kRegConstantsVs, bytes_vs);
      if (dedupe) shadow(0, shadow_constants_vs_.data(), constants_vs, bytes_vs);
      constants_vs_generation_ = p.generation_constants_vs;
      constants_vs_epoch_ = epoch_upload_;
      constants_vs_bytes_ = bytes_vs;
    } else {
      AuditCacheConstants(true, p.vs->number, p.generation_constants_vs,
                             r + kRegConstantsVs, constants_vs_offset_, bytes_vs);
    }
    const uint32_t bytes_ps =
        ps ? std::min<uint32_t>(ps->constants_bytes, kRegistersConstants * 4) : 0;
    uint8_t constants_mode_ps = 0;
    uint32_t tonemap_scale_bits = 0;
    float tonemap_scale = 0.0f;
    if (ps && ps->shader->fingerprint == kMeFingerprintTonemap && bytes_ps >= 4) {
      if (REXCVAR_GET(masseffect_native_fix_tonemap_7e3)) {
        constants_mode_ps = 1;
        tonemap_scale = static_cast<float>(
            std::clamp(REXCVAR_GET(masseffect_native_tonemap_7e3_scale), 0.0, 8.0));
        std::memcpy(&tonemap_scale_bits, &tonemap_scale, sizeof(tonemap_scale_bits));
      }
    }
    const uint8_t* const constants_ps = reinterpret_cast<const uint8_t*>(r + kRegConstantsPs);
    const bool compare_ps =
        dedupe && !dedupe_failed_ && ::me::native::g_ab_off_target.load(std::memory_order_relaxed) != 3 && ps &&
        !constants_mode_ps && !constants_ps_mode_ && constants_ps_generation_ != p.generation_constants_ps &&
        constants_ps_epoch_ == epoch_upload_ && bytes_ps <= constants_ps_bytes_ && looks(1) &&
        (shadow_current_[1] || !adaptive);
    const bool equal_ps = compare_ps && std::memcmp(shadow_constants_ps_.data(), constants_ps, bytes_ps) == 0;
    if (compare_ps) looked(1, equal_ps);
    if (equal_ps &&
        (!dedupe_verify || DedupeStillUploaded(upload_data_ + constants_ps_offset_, constants_ps, bytes_ps, "PS"))) {
      constants_ps_generation_ = p.generation_constants_ps;
      ++deduped_constants_[1];
    } else if (ps && (constants_ps_generation_ != p.generation_constants_ps ||
               constants_ps_epoch_ != epoch_upload_ || bytes_ps > constants_ps_bytes_ ||
               constants_mode_ps != constants_ps_mode_ ||
               tonemap_scale_bits != constants_ps_tonemap_scale_bits_)) {
      ++reuploaded_ps_[constants_ps_generation_ != p.generation_constants_ps ? 0
                      : constants_ps_epoch_ != epoch_upload_                 ? 1
                                                                              : 2];
      Reserve(use_ubo_ ? std::max<VkDeviceSize>(bytes_ps, kUboBytesPs) : bytes_ps, use_ubo_ ? alignment_ubo_ : 16,
               constants_ps_offset_);
      std::memcpy(upload_data_ + constants_ps_offset_, r + kRegConstantsPs, bytes_ps);
      if (dedupe) shadow(1, shadow_constants_ps_.data(), constants_ps, bytes_ps);
      if (constants_mode_ps) {
        std::memcpy(upload_data_ + constants_ps_offset_, &tonemap_scale, sizeof(tonemap_scale));
      }
      constants_ps_generation_ = p.generation_constants_ps;
      constants_ps_epoch_ = epoch_upload_;
      constants_ps_bytes_ = bytes_ps;
      constants_ps_mode_ = constants_mode_ps;
      constants_ps_tonemap_scale_bits_ = tonemap_scale_bits;
    } else if (ps && !constants_mode_ps) {
      AuditCacheConstants(false, ps->number, p.generation_constants_ps,
                             r + kRegConstantsPs, constants_ps_offset_, bytes_ps);
    }

    Stage(4, mark);
    const uint32_t vte = r[gr::XE_GPU_REG_PA_CL_VTE_CNTL];
    const auto phase_probe = me::native::GetMsaa2PhaseProbe(
        uint32_t(REXCVAR_GET(masseffect_native_diag_msaa2_phase)),
        (r[gr::XE_GPU_REG_RB_SURFACE_INFO] >> 16) & 3u, no_clip, vte);
    if (!phase_probe.valid) return Reject(53, "unsupported collapsed-2x phase diagnostic raster contract");
    if (phase_probe.active && (pass_scale_ != 1.0f || pass_raster_scale_x_ != 1.0f))
      return Reject(53, "collapsed-2x phase diagnostic requires unscaled raster pixels");
    if (pass_raster_scale_x_ != 1.0f && pass_scale_ != 1.0f)
      return Reject(53, "guest FragCoord XY grid remapping does not support shadow resolution scaling");
    const uint32_t phase_probe_identity = phase_probe.active ?
        uint32_t(REXCVAR_GET(masseffect_native_diag_msaa2_phase)) : 0;
    VkViewport viewport{};
    float ndc[4] = {1.0f, 1.0f, 0.0f, 0.0f};
    VkRect2D scissor{};
    uint32_t empty_framing = 0;
    const bool framing_in_cache = framing_cache_ && valid_framing_ &&
                                   p.generation_framing == framing_generation_ && pass_series_ == framing_pass_series_ &&
                                   framing_depth_half_ == pass_depth_float24_half_ &&
                                   framing_phase_probe_ == phase_probe_identity;
    bool check_framing = false;
    if (framing_in_cache) {
      const uint64_t n = ++framing_hits_;
      check_framing = n <= kFramingsToCheck || (n & 4095) == 0;
      ++framing_hits_report_;
    }
    if (framing_in_cache && !check_framing) {
      viewport = framing_viewport_;
      std::memcpy(ndc, framing_ndc_, sizeof(ndc));
      scissor = framing_scissor_;
      empty_framing = empty_framing_;
    } else {
      empty_framing = ComputeFraming(r, vte, no_clip, sc_mode, viewport, ndc, scissor, phase_probe);
      ++framing_computations_report_;
      if (check_framing) {
        CompareFraming(viewport, ndc, scissor, empty_framing);
      }
      framing_viewport_ = viewport;
      std::memcpy(framing_ndc_, ndc, sizeof(ndc));
      framing_scissor_ = scissor;
      empty_framing_ = empty_framing;
      framing_generation_ = p.generation_framing;
      framing_pass_series_ = pass_series_;
      framing_depth_half_ = pass_depth_float24_half_;
      framing_phase_probe_ = phase_probe_identity;
      valid_framing_ = true;
    }
    if (empty_framing != 0) {
      return true;
    }

    uint32_t specialization = entry->specialization;
    if (pass_depth_float24_half_) specialization |= kSpecDepthFloat24Half;
    const int float24_mode = REXCVAR_GET(masseffect_native_float24_ps_mode);
    if (float24_mode < 0 || float24_mode > 2)
      return Reject(51, "FLOAT24 quantization mode must be 0 (off), 1 (truncate), or 2 (round)");
    if (pass_depth_float24_half_ && float24_mode && (r[gr::XE_GPU_REG_RB_DEPTHCONTROL] & 2)) {
      if (me::native::QuantizeDepthHalfCpu(viewport.minDepth, float24_mode == 2) != viewport.minDepth ||
          me::native::QuantizeDepthHalfCpu(viewport.maxDepth, float24_mode == 2) != viewport.maxDepth)
        return Reject(51, "FLOAT24 quantization needs exactly representable viewport depth bounds");
      specialization |= kSpecDepthFloat24Quantize;
      if (float24_mode == 2) specialization |= kSpecDepthFloat24Round;
    }
    if (pass_raster_scale_x_ != 1.0f) specialization |= kSpecRasterGridX;
    if (type == 8) specialization |= kSpecRectangle;
    const uint32_t control_color = r[gr::XE_GPU_REG_RB_COLORCONTROL];
    float threshold_alpha = 0.0f;
    uint32_t function_alpha = 7;
    if (ps && ((control_color >> 3) & 0x1) && (control_color & 0x7) != 7) {
      threshold_alpha = Float(r[gr::XE_GPU_REG_RB_ALPHA_REF]);
      function_alpha = control_color & 0x7;
      specialization |= 0x2;
      specialization |= (function_alpha & 0x7u) << kSpecFunctionAlphaDisplacement;
    } else if (ps && ((control_color >> 4) & 0x1) && REXCVAR_GET(banjo_native_alpha_to_mask_test)) {
      threshold_alpha = 0.5f;
      function_alpha = 6;
      specialization |= 0x2;
      specialization |= (function_alpha & 0x7u) << kSpecFunctionAlphaDisplacement;
    }
    shared[64] = (r[kRegBooleans] & 0xFFFF) | ((r[kRegBooleans + 4] & 0xFFFF) << 16);
    for (uint32_t i = 0; i < 8; ++i) shared[122 + i] = r[kRegBooleans + i];
    bool base_zero = false;
    uint32_t first_vertex = 0;
    const bool r0_compensated =
        p.vs->reads_r0 && base_zero_r0_ && !(ps && ps->shader && ps->shader->fingerprint == kSkyFingerprint);
    if (vertices_base_zero_ && type != 8 && entry->bindings.size() == 1 && (!p.vs->reads_r0 || r0_compensated) &&
        !memexport_redirected) {
      const VkDeviceSize stride = entry->bindings[0].stride;
      if (stride && offsets_vertices[0] % stride == 0) {
        base_zero = CheckBaseZero(offsets_vertices[0], stride, sources[0].bytes, vmin, first_vertex,
                                  buffers_foreign[0] ? persist_real_size_
                                                     : std::min<VkDeviceSize>(kUploadSize, upload_real_size_));
      } else {
        ++base_misaligned_zero_;
      }
    } else if (entry->bindings.size() > 1) {
      ++base_zero_several_bindings_;
    }
    if (base_zero && p.vs->reads_r0) ++base_zero_r0_draws_;
    const bool index_unused = gpu_round_.index_base_held && type != 8 && !tess_word[0] && VsIndexUnused(*p.vs);
    if (index_unused) {
      specialization |= kSpecVertexIndexUnused;
      ++gpu_round_uses_[5];
    }
    shared[136] = index_unused ? 0 : base_zero && p.vs->reads_r0 ? vmin - first_vertex : vmin;
    std::memcpy(shared + kWordTess, tess_word, sizeof(tess_word));
    for (uint32_t m_index = 0; m_index < n_memexport; ++m_index) {
      const MemexportStream& stream = memexport_streams[m_index];
      const MemexportMirror* mirror = MirrorFor(stream.base, stream.bytes, stream.endian, p.vs->number);
      if (!mirror) continue;
      const VkDeviceAddress device_address = memexport_address_ + mirror->offset;
      shared[kWordMemexport + m_index * 4] = stream.base;
      shared[kWordMemexport + m_index * 4 + 1] = mirror->bytes;
      shared[kWordMemexport + m_index * 4 + 2] = uint32_t(device_address);
      shared[kWordMemexport + m_index * 4 + 3] = uint32_t(device_address >> 32);
      memexport_raw_pending_ = true;
    }
    for (size_t k = 0; k < indexed_sources.size(); ++k) {
      const IndexedSource& source = indexed_sources[k];
      if (!source.bytes) {
        if (k < p.vs->indexed_constants.size()) {
          VkDeviceAddress empty = upload_address_;
          if (gpu_round_.bone_padding) {
            VkDeviceSize zeros = 0;
            Reserve(32, 16, zeros);
            std::memset(upload_data_ + zeros, 0, 32);
            empty = upload_address_ + zeros;
          }
          shared[130 + k * 2] = uint32_t(empty);
          shared[131 + k * 2] = uint32_t(empty >> 32);
          shared[134 + k] = 0;
        }
        continue;
      }
      VkDeviceSize offset = 0;
      if (memexport_on_ && MemexportRedirect(source.address, source.bytes, uint32_t(source.order), offset)) {
        const VkDeviceAddress device_address = memexport_address_ + offset;
        shared[130 + k * 2] = uint32_t(device_address);
        shared[131 + k * 2] = uint32_t(device_address >> 32);
        shared[134 + k] = source.bytes / 4;
        ++memexport_redirects_;
        indexed_unaligned = true;
        indexed_unpadded = true;
        continue;
      }
      const uint64_t fingerprint = dedupe_active_ ? std::max<uint64_t>(1, REXCVAR_GET(masseffect_native_dedupe_sample)
                                       ? SampleFingerprint(source.data, source.bytes, source.bytes)
                                       : XXH3_64bits(source.data, source.bytes)) : 0;
      const bool padded = gpu_round_.bone_padding;
      const uint32_t order_dedupe = uint32_t(source.order) | (padded ? kOrderPadded : 0u);
      if (!(dedupe_active_ &&
            dedupe_.Search(source.address, source.bytes, order_dedupe, offset, fingerprint))) {
        const VkDeviceSize rounded = (VkDeviceSize(source.bytes) + 15) & ~VkDeviceSize(15);
        Reserve(rounded + (padded ? 16 : 0), 16, offset);
        const WorkCopy work{source.data, upload_data_ + offset, source.bytes / 4, source.order};
        if (!active_copies_ || !EnqueueCopy(work)) CopyVertices(work);
        if (padded) std::memset(upload_data_ + offset + source.bytes, 0, size_t(rounded + 16 - source.bytes));
        if (dedupe_active_) dedupe_.Note(source.address, source.bytes, order_dedupe, offset, fingerprint);
      }
      const VkDeviceAddress device_address = upload_address_ + offset;
      shared[130 + k * 2] = uint32_t(device_address);
      shared[131 + k * 2] = uint32_t(device_address >> 32);
      shared[134 + k] = source.bytes / 4;
      ++indexed_fetch_uploads_;
      if ((device_address & 15) || offset + ((VkDeviceSize(source.bytes) + 15) & ~VkDeviceSize(15)) > kUploadSize)
        indexed_unaligned = true;
    }
    shared[65] = 0;
    if (!(r[gr::XE_GPU_REG_PA_SU_VTX_CNTL] & 0x1)) {
      const float mid[2] = {pass_raster_scale_x_ / viewport.width,
                              -1.0f / std::abs(viewport.height)};
      std::memcpy(&shared[66], mid, sizeof(mid));
    }
    std::memcpy(&shared[68], &threshold_alpha, sizeof(threshold_alpha));
    shared[69] = function_alpha;
    std::memcpy(&shared[70], ndc, sizeof(ndc));
    std::copy(entry->remaps.begin(), entry->remaps.end(), shared + 74);
    VkDeviceSize offset_shared;
    ++shared_looked_;
    const auto t_shared =
        time_ ? std::chrono::steady_clock::now() : std::chrono::steady_clock::time_point{};
    if (shared_epoch_ == epoch_upload_ &&
        Equal(shared, shared_previous_, sizeof(shared))) {
      offset_shared = shared_offset_;
    } else {
      ++shared_changed_;
      if (shared_separate_ && use_ubo_) {
        offset_shared = (shared_used_ + alignment_ubo_ - 1) & ~(alignment_ubo_ - 1);
        shared_used_ = offset_shared + kUboBytesShared;
        std::memcpy(shared_data_ + offset_shared, shared, sizeof(shared));
      } else {
        Reserve(use_ubo_ ? kUboBytesShared : kSharedWords * 4, use_ubo_ ? alignment_ubo_ : 16,
                 offset_shared);
        std::memcpy(upload_data_ + offset_shared, shared, sizeof(shared));
      }
      std::memcpy(shared_previous_, shared, sizeof(shared));
      shared_offset_ = offset_shared;
      shared_epoch_ = epoch_upload_;
    }
    if (time_) {
      sub_ns_[12] += uint64_t(std::chrono::duration_cast<std::chrono::nanoseconds>(
                                  std::chrono::steady_clock::now() - t_shared)
                                  .count());
      ++sub_n_[12];
    }

    PipelineKey key;
    key.vs = p.vs->number + 1;
    key.ps = ps ? ps->number + 1 : 0;
    key.entry = entry->fingerprint;
    key.topology = uint32_t(topology);
    if (use_ubo_) {
      specialization |= kSpecConstantsUbo;
    }
    if (inv_tex_size_) {
      specialization |= kSpecInvTexSize;
    }
    if (pcf_cheap_) {
      specialization |= kSpecPcfCheap;
    }
    if (gpu_round_.texcoords_unswapped) {
      specialization |= kSpecTexcoordsUnswapped;
      ++gpu_round_uses_[1];
      if (gpu_round_.verify && shared[65] != 0) [[unlikely]] {
        ::me::native::VerifyDifference();
        REXLOG_ERROR("[native] DIFFERENCE: banjo_gpu_texcoords_unswapped with g_SwappedTexcoords {:08X}", shared[65]);
      }
    }
    if (!p.vs->indexed_constants.empty()) {
      if (gpu_round_.vfetch_block && ::me::native::AbOn(29) && !indexed_unaligned) ++gpu_round_uses_[8];
      else specialization |= kSpecVfetchWordwise;
      if (indexed_unaligned) ++vfetch_unaligned_draws_;
    }
    if (gpu_round_.branchless_select && ::me::native::AbOn(30)) ++gpu_round_uses_[9];
    else specialization |= kSpecShortCircuit;
    if (gpu_round_.pred_select && ::me::native::AbOn(37)) ++gpu_round_uses_[11];
    else specialization |= kSpecPredBranches;
    if (gpu_round_.pred_select_ps && ::me::native::AbOn(38)) ++gpu_round_uses_[12];
    else specialization |= kSpecPredBranchesPs;
    uint32_t spec2 = 0;
    if (gpu_round_.clamp_cbuf && ::me::native::AbOn(49)) ++round25_uses_[0];
    else spec2 |= kSpec2ClampImmediate;
    if (gpu_round_.sign_mask_skip && ::me::native::AbOn(50)) ++round25_uses_[1];
    else spec2 |= kSpec2SignMaskAlways;
    if (gpu_round_.outputs_unwritten && ::me::native::AbOn(51)) ++round25_uses_[2];
    else spec2 |= kSpec2OutputsWriteZero;
    if (!p.vs->indexed_constants.empty()) {
      if (gpu_round_.bone_padding && ::me::native::AbOn(52) && !indexed_unpadded) ++round25_uses_[3];
      else spec2 |= kSpec2BonesSelect;
      if (gpu_round_.bone_padding && indexed_unpadded) ++round25_unpadded_;
    }
    if (gpu_round_.robustness_off && robustness_supported_ && ::me::native::AbOn(53)) ++round25_uses_[4];
    else spec2 |= kSpec2Robust;
    if (gpu_round_.literals_cbuf && ::me::native::AbOn(56)) {
      if (LiteralsInRegisters(*p.vs, r + kRegConstantsVs) &&
          (!ps || (!constants_mode_ps && LiteralsInRegisters(*ps, r + kRegConstantsPs)))) {
        ++literals_uses_;
      } else {
        spec2 |= kSpec2LiteralsImmediate;
        ++literals_mismatch_;
      }
    } else {
      spec2 |= kSpec2LiteralsImmediate;
    }
    if (gpu_round_.no_texture_signs && draw_signs == 0) {
      specialization |= kSpecNoTextureSigns;
      ++gpu_round_uses_[2];
      if (gpu_round_.verify) [[unlikely]] {
        for (uint32_t i = 0; i < 48; ++i)
          if ((shared[i] >> 24) & kSignsEffective) {
            ::me::native::VerifyDifference();
            REXLOG_ERROR("[native] DIFFERENCE: banjo_gpu_no_texture_signs with signs {:02X} in slot {}", shared[i] >> 24, i);
            break;
          }
      }
    }
    if (gpu_round_.signs_per_slot && !(specialization & kSpecNoTextureSigns) && ::me::native::AbOn(27)) {
      key.no_signs = ~sign_slots;
      ++gpu_round_uses_[7];
      if (gpu_round_.verify) [[unlikely]] {
        const auto check = [&](uint32_t word, uint32_t reg, const char* where) {
          if (((word >> 24) & kSignsEffective) && reg < 32 && ((key.no_signs >> reg) & 1u)) {
            ::me::native::VerifyDifference();
            REXLOG_ERROR("[native] DIFFERENCE: banjo_gpu_texture_signs_per_slot: signs {:02X} in {} register {} "
                         "marked without signs (no_signs {:08X})", word >> 24, where, reg, key.no_signs);
            return false;
          }
          return true;
        };
        bool ok = true;
        for (uint32_t i = 0; i < 48 && ok; ++i) ok = check(shared[i], i & 15, "pixel shader slot of");
        for (uint32_t s = 0; s < 2 && ok; ++s)
          for (uint32_t h = 0; h < 3 && ok; ++h)
            ok = check(shared[kWordPsHighTextures + s * 6 + h], 16 + s, "pixel shader high slot of");
        const size_t samplers_vs = p.vs ? std::min<size_t>(p.vs->samplers.size(), kVsTextureSlots) : 0;
        for (size_t s = 0; s < samplers_vs && ok; ++s)
          for (uint32_t h = 0; h < 3 && ok; ++h)
            ok = check(shared[kWordVsTextures + s * 6 + h], p.vs->samplers[s].register_value, "vertex shader slot of");
      }
    }
    if (gpu_round_.bool_spec && ::me::native::AbOn(31)) {
      const BoolsPair& bp = BoolsFor(p.vs, ps);
      if (bp.n && bp.n <= kBoolsMax) {
        uint32_t v = kBoolsSpecialized;
        for (uint32_t i = 0; i < bp.n; ++i) v |= ((r[kRegBooleans + (bp.list[i] >> 5)] >> (bp.list[i] & 31)) & 1u) << i;
        key.bools = v;
        ++gpu_round_uses_[10];
        if (gpu_round_.verify) [[unlikely]] {
          for (uint32_t i = 0; i < bp.n; ++i)
            if (((shared[122 + (bp.list[i] >> 5)] >> (bp.list[i] & 31)) & 1u) != ((v >> i) & 1u)) {
              ::me::native::VerifyDifference();
              REXLOG_ERROR("[native] DIFFERENCE: banjo_gpu_bool_spec: bool {} specialised as {} in the key", bp.list[i],
                           (v >> i) & 1u);
              break;
            }
        }
      } else if (bp.n) {
        ++bool_spec_too_many_;
      }
    }
    if (specialization & kSpecIdentityRemap) {
      ++gpu_round_uses_[3];
      if (gpu_round_.verify) [[unlikely]] {
        for (uint32_t i = 0; i < 16; ++i)
          if (shared[74 + i] != kRemapIdentity) {
            ::me::native::VerifyDifference();
            REXLOG_ERROR("[native] DIFFERENCE: banjo_gpu_identity_remap with remap {:03X} at location {}",
                         shared[74 + i], i);
            break;
          }
      }
    }
    if (gpu_round_.structured_cf && (HasStructuredCf(*p.vs) || (ps && HasStructuredCf(*ps)))) {
      specialization |= kSpecStructuredCf;
      ++gpu_round_uses_[4];
    }
    if (alpha_only && ps) {
      if (no_vegetation_) {
        return true;
      }
      specialization |= kSpecAlphaOnly;
    }
    if (ps && keys[4] && masks) {
      const bool test_z = ((control_depth >> 1) & 0x1) != 0;
      const bool writes_z = test_z && ((control_depth >> 2) & 0x1) != 0;
      const bool stencil = (control_depth & 0x1) != 0;
      const bool ps_writes_z = (ps->outputs & 0x10) != 0;
      const bool late = (specialization & 0x2) || ps->discards || ps_writes_z;
      if (!test_z) {
      } else if (!late) {
        ++counts_z_[kZAlreadyEarly];
      } else if (writes_z || ps_writes_z) {
        ++counts_z_[kZWritesZ];
      } else if (stencil) {
        ++counts_z_[kZStencil];
      } else if (ps->shader) {
        ++counts_z_[kZSet];
        if (z_early_) {
          specialization |= kSpecZEarly;
        }
      }
    }
    uint32_t outputs_mask_7e3 = 0;
    for (uint32_t i = 0; i < 4; ++i) {
      if (!keys[i]) continue;
      const uint32_t format = (r[kInfoColor[i]] >> 16) & 0xF;
      const int32_t bias_color = int32_t(r[kInfoColor[i]] << 6) >> 26;
      if (bias_color && biases_color_recorded_.insert(r[kInfoColor[i]]).second) {
        REXLOG_WARN("[native] ME output-merger RT{} info {:08X}: format {} exponent bias {} (factor {})",
                    i, r[kInfoColor[i]], format, bias_color, std::ldexp(1.0f, bias_color));
      }
      if (format == uint32_t(xenos::ColorRenderTargetFormat::k_2_10_10_10_FLOAT) ||
          format == uint32_t(xenos::ColorRenderTargetFormat::k_2_10_10_10_FLOAT_AS_16_16_16_16)) {
        outputs_mask_7e3 |= 1u << i;
      }
    }
    if (outputs_mask_7e3) {
      specialization |= kSpecTarget7e3 |
                          (outputs_mask_7e3 << kSpecMask7e3Displacement);
    }
    if (gpu_round_.blend_skip && ps && keys[0] && !keys[1] && !keys[2] && !keys[3]) {
      if (const uint32_t bits = BlendSkipBits(r, control_depth, keys[4] != 0, masks & 0xF)) {
        specialization |= bits;
        ++gpu_round_uses_[0];
      }
    }
    if (gpu_round_.early_alpha && ps && (specialization & 0x2)) {
      const uint32_t function = (specialization >> kSpecFunctionAlphaDisplacement) & 0x7;
      if (function != 5 && function != 7 && HasEarlyAlpha(*ps) && ::me::native::AbOn(26)) {
        specialization |= kSpecEarlyAlpha;
        ++gpu_round_uses_[6];
      }
    }
    key.specialization = specialization;
    key.spec2 = spec2;
    std::copy(std::begin(pass_formats_), std::end(pass_formats_), std::begin(key.formats));
    static constexpr uint32_t kBlend[4] = {
        gr::XE_GPU_REG_RB_BLENDCONTROL0, gr::XE_GPU_REG_RB_BLENDCONTROL1,
        gr::XE_GPU_REG_RB_BLENDCONTROL2, gr::XE_GPU_REG_RB_BLENDCONTROL3};
    for (uint32_t i = 0; i < 4; ++i) {
      if (keys[i]) {
        key.blend[i] = r[kBlend[i]] & 0x1FFF1FFF;
      }
    }
    key.masks = masks;
    key.depth = keys[4] ? control_depth : 0;
    key.rasterization = (sc_mode & 0x7) | (reset && !fan ? 0x8 : 0) | (with_bias ? 0x10 : 0);
    if (phase_probe.active) {
      key.rasterization |= me::native::kNativeMsaa2PhaseProbe;
      if (phase_probe_identity == 2) key.rasterization |= me::native::kNativeMsaa2PhaseMode2;
    }
    if (me::native::XenosDepthClamp(r[gr::XE_GPU_REG_PA_CL_CLIP_CNTL], vulkan_device_->properties().depthClamp))
      key.rasterization |= me::native::kNativeDepthClamp;
    if (type == 8) key.rasterization &= ~0x3u;
    VkPipeline pipeline = VK_NULL_HANDLE;
    MASSEFFECT_SUB(11, pipeline = PipelineFor(SearchKey(key), *entry, p));
    if (pipeline == VK_NULL_HANDLE) {
      return false;
    }
    if (nvk_preload_app_ && pipeline != pipeline_bound_ && vk_switch_preload_pipeline) {
      vk_switch_preload_pipeline(pipeline);
    }

    Stage(5, mark);
    if (area_util_) {
      const uint32_t until = uint32_t(std::max(0, scissor.offset.y + int32_t(scissor.extent.height)));
      const uint32_t rounded = (until + 63u) & ~63u;
      uint32_t& pointed = UtilHeightFor(pitch);
      if (rounded > pointed) {
        pointed = rounded;
      }
    }
    const float blend_constant[4] = {Float(r[gr::XE_GPU_REG_RB_BLEND_RED]),
                                       Float(r[gr::XE_GPU_REG_RB_BLEND_GREEN]),
                                       Float(r[gr::XE_GPU_REG_RB_BLEND_BLUE]),
                                       Float(r[gr::XE_GPU_REG_RB_BLEND_ALPHA])};
    const uint32_t stencil_front = r[gr::XE_GPU_REG_RB_STENCILREFMASK];
    const uint32_t stencil_back = ((control_depth >> 7) & 0x1)
                                       ? r[gr::XE_GPU_REG_RB_STENCILREFMASK_BF]
                                       : stencil_front;
    bool opaque_in_all = true;
    for (uint32_t i = 0; i < 4 && opaque_in_all; ++i) {
      const uint32_t i_mask = (masks >> (i * 4)) & 0xF;
      if (!i_mask) {
        continue;
      }
      const uint32_t m = key.blend[i];
      const bool color_direct = (m & 0x1F) == 1 && ((m >> 8) & 0x1F) == 0 && ((m >> 5) & 0x7) == 0;
      const bool direct_alpha =
          ((m >> 16) & 0x1F) == 1 && ((m >> 24) & 0x1F) == 0 && ((m >> 21) & 0x7) == 0;
      const bool on_blend =
          (((i_mask & 0x7) != 0) && !color_direct) || (((i_mask & 0x8) != 0) && !direct_alpha);
      if (on_blend) {
        opaque_in_all = false;
      }
    }
    const bool test_z_draw = ((control_depth >> 1) & 0x1) != 0;
    const bool writes_z_draw = test_z_draw && ((control_depth >> 2) & 0x1) != 0 &&
                                  keys[4] != 0;
    bool is_sky = false;
    if (ps && ps->shader && ps->shader->fingerprint == kSkyFingerprint && masks) {
      ++seen_sky_;
      const bool stencil = (control_depth & 0x1) != 0;
      const bool in_the_scene = CategoryOfTarget(pitch, keys) == kGpuScene;
      const uint32_t indices_draw =
          uint32_t(indices_from_16 ? indices16_.size() : indices_.size());
      const bool geometry_of_dome = indices_draw == kIndicesDomeSky;
      const bool first_of_the_pass = draws_in_pass_ == 0;
      const bool is_the_dome = in_the_scene && opaque_in_all && test_z_draw &&
                              !writes_z_draw && !stencil && !(ps->outputs & 0x10) &&
                              geometry_of_dome && first_of_the_pass;
      if (is_the_dome) {
        ++sky_candidates_;
        if (++sky_guard_in_frame_ > 1 && sky_guard_ != kDiscardedSky) {
          sky_guard_ = kDiscardedSky;
          REXLOG_WARN("[native] C6 sky: the guard sees {} domes in the SAME frame; nothing is deferred "
                      "for the whole session (build 137 failure). The image is left untouched",
                      sky_guard_in_frame_);
        }
      }
      is_sky = postponed_sky_ && is_the_dome && sky_guard_ == kSkyPostponing;
      if (!is_sky && postponed_sky_) {
        ++sky_no_postponable_;
      }
    }
    if (pending_sky_) {
      if (is_sky) {
        ++sky_two_in_pass_;
        EmitPostponedSky(cmd, kSkyPerOtherSky);
      } else if (!(opaque_in_all && writes_z_draw)) {
        EmitPostponedSky(cmd, opaque_in_all ? kSkyPerNoZ : kSkyPerBlend);
      }
    }
    if (is_sky) {
      PostponedSky& c = sky_;
      c.pipeline = pipeline;
      c.buffer = upload_;
      c.usa_ubo = use_ubo_;
      c.push[0] = upload_address_ + constants_vs_offset_;
      c.push[1] = upload_address_ + constants_ps_offset_;
      c.push[2] = upload_address_ + offset_shared;
      c.offsets_ubo = use_ubo_ ? std::array<uint32_t, 3>{uint32_t(constants_vs_offset_),
                                                          uint32_t(constants_ps_offset_),
                                                          uint32_t(offset_shared)}
                                : std::array<uint32_t, 3>{0, 0, 0};
      c.slot_ubo = slot_current_;
      c.viewport = viewport;
      c.scissor = scissor;
      std::memcpy(c.blend, blend_constant, sizeof(c.blend));
      std::memcpy(c.bias, bias, sizeof(c.bias));
      c.with_stencil = keys[4] != 0;
      c.stencil[0] = stencil_front;
      c.stencil[1] = stencil_back;
      c.n_bindings = uint32_t(entry->bindings.size());
      c.offsets_vertices = offsets_vertices;
      c.with_indices = with_indices;
      c.indices_from_16 = indices_from_16;
      c.indices = uint32_t(indices_from_16 ? indices16_.size() : indices_.size());
      c.first_index = uint32_t(offset_indices / (indices_from_16 ? 2 : 4));
      c.vmin = vmin;
      c.count = count;
      c.ps_more_one = ps ? ps->number + 1 : 0;
      c.vs_more_one = p.vs ? p.vs->number + 1 : 0;
      c.category = CategoryOfTarget(pitch, keys);
      c.draws_on_postpone = draws_in_pass_;
      c.eds_mode = eds_mode_;
      if (eds_mode_) {
        EdsStateFor(key, c.eds, eds_mode_);
      }
      pending_sky_ = true;
      ++postponed_sky_count_;
      ++draws_per_category_[c.category];
      triangles_per_category_[c.category] += (with_indices ? c.indices : count) / 3;
      Stage(6, mark);
      ++drawn_;
      drawn_timed_ += time_ ? 1 : 0;
      return true;
    }
    static const int32_t diag_groups = REXCVAR_GET(banjo_diag_gpu_groups);
    if (diag_groups) {
      const uint32_t* gr_ = p.registers;
      const uint32_t cc = gr_[gr::XE_GPU_REG_RB_COLORCONTROL], dc = gr_[gr::XE_GPU_REG_RB_DEPTHCONTROL];
      const uint32_t blend = gr_[gr::XE_GPU_REG_RB_BLENDCONTROL0];
      const bool blended = (blend & 0x1F1F1F1Fu) != 0x00010001u;
      const uint32_t state = ((cc >> 3) & 1u) | (blended ? 2u : 0u) | ((dc & 4u) ? 4u : 0u) | ((dc & 2u) ? 8u : 0u) |
                             ((gr_[gr::XE_GPU_REG_RB_COLOR_MASK] & 0xFu) ? 0u : 16u);
      const uint32_t label = ((60000u + state) << 16) |
                             (diag_groups >= 2 ? (p.ps ? p.ps->number & 0xFFFFu : 0xFFFFu) : 0u);
      if (label_pass_ || label != diag_group_label_) {
        diag_group_label_ = label;
        context_->SplitMarkGpu(label);
      }
    }
    context_->CountDrawMarkGpu();
    if (label_pass_) {
      label_pass_ = false;
      context_->LabelMarkGpu((uint32_t(p.vs ? p.vs->number : 0xFFFF) << 16) | (p.ps ? p.ps->number & 0xFFFF : 0xFFFF));
    }
    if (pipeline != pipeline_bound_) {
      if (count_changes_pipeline_) {
        CountChangePipeline(key, pipeline_bound_ == VK_NULL_HANDLE);
      }
      MASSEFFECT_SUB(0, CmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline));
      pipeline_bound_ = pipeline;
    }
    if (eds_mode_ && !PinDynamicState(cmd, key)) {
      MASSEFFECT_SUB(11, pipeline = PipelineFor(SearchKey(key), *entry, p));
      if (pipeline == VK_NULL_HANDLE) {
        return false;
      }
      MASSEFFECT_SUB(0, CmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline));
      pipeline_bound_ = pipeline;
      bound_valid_key_ = false;
    }
    if (!sets_bound_) {
      MASSEFFECT_SUB(1, CmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, layout_pipeline_, 0, 4,
                                                sets_.data(), 0, nullptr));
      sets_bound_ = true;
    }
    const bool recorded = recorded_state_;
    {
      const uint64_t push[3] = {upload_address_ + constants_vs_offset_,
                                upload_address_ + constants_ps_offset_,
                                upload_address_ + offset_shared};
      const bool push_unread = push_once_ && (key.specialization & kSpecConstantsUbo) != 0;
      if (!recorded || (!push_unread && !Equal(push, push_recorded_, sizeof(push)))) {
        CmdPushConstants(cmd, layout_pipeline_,
                                VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0,
                                sizeof(push), push);
        std::memcpy(push_recorded_, push, sizeof(push));
      } else if (push_unread && !Equal(push, push_recorded_, sizeof(push))) [[likely]] {
        ++push_once_skipped_;
        if (!use_ubo_) [[unlikely]] {
          push_once_ = false;
          ::me::native::VerifyDifference();
          REXLOG_ERROR("[native] DIFFERENCE: banjo_gpu_push_once skipped a push for a pipeline without set-4 "
                       "constants; pushing every draw from now on");
        }
      }
    }
    {
      const std::array<uint32_t, 3> offsets_ubo =
          use_ubo_ ? std::array<uint32_t, 3>{uint32_t(constants_vs_offset_), uint32_t(constants_ps_offset_),
                                              uint32_t(offset_shared)}
                    : std::array<uint32_t, 3>{0, 0, 0};
      ++set4_draws_;
      if (!ubo_bound_ || slot_ubo_bound_ != slot_current_ || offsets_ubo != offsets_ubo_bound_) {
        if (!ubo_bound_ || slot_ubo_bound_ != slot_current_) {
          ++set4_first_;
        } else {
          ++set4_changes_[(offsets_ubo[0] != offsets_ubo_bound_[0] ? 1u : 0u) |
                          (offsets_ubo[1] != offsets_ubo_bound_[1] ? 2u : 0u) |
                          (offsets_ubo[2] != offsets_ubo_bound_[2] ? 4u : 0u)];
        }
        MASSEFFECT_SUB(2, CmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, layout_pipeline_, 4, 1,
                                                  &sets_ubo_[slot_current_], 3, offsets_ubo.data()));
        offsets_ubo_bound_ = offsets_ubo;
        slot_ubo_bound_ = slot_current_;
        ubo_bound_ = true;
      }
    }
    if (!recorded || !Equal(&viewport, &viewport_recorded_, sizeof(viewport))) {
      MASSEFFECT_SUB(3, CmdSetViewport(cmd, 0, 1, &viewport));
      viewport_recorded_ = viewport;
    }
    if (!recorded || !Equal(&scissor, &recorded_scissor_, sizeof(scissor))) {
      MASSEFFECT_SUB(4, CmdSetScissor(cmd, 0, 1, &scissor));
      recorded_scissor_ = scissor;
    }
    if (!recorded ||
        !Equal(blend_constant, recorded_blend_, sizeof(blend_constant))) {
      MASSEFFECT_SUB(5, CmdSetBlendConstants(cmd, blend_constant));
      std::memcpy(recorded_blend_, blend_constant, sizeof(blend_constant));
    }
    if (!recorded || !Equal(bias, recorded_bias_, sizeof(bias))) {
      MASSEFFECT_SUB(6, CmdSetDepthBias(cmd, bias[0], 0.0f, bias[1]));
      std::memcpy(recorded_bias_, bias, sizeof(bias));
    }
    if (!recorded) {
      stencil_recorded_valid_ = false;
      indices_type_recorded_ = VK_INDEX_TYPE_MAX_ENUM;
    }
    if (keys[4]) {
      const uint32_t front = stencil_front;
      const uint32_t back = stencil_back;
      if (!stencil_recorded_valid_ || front != stencil_recorded_[0] ||
          back != stencil_recorded_[1]) {
        MASSEFFECT_SUB(7, CmdStencil(cmd, front, back));
        stencil_recorded_[0] = front;
        stencil_recorded_[1] = back;
        stencil_recorded_valid_ = true;
      }
    }
    recorded_state_ = true;
    if (!entry->bindings.empty() && persist_ready_) {
      static constexpr VkDeviceSize kBindingInZero = 0;
      const VkDeviceSize* a_bind = base_zero ? &kBindingInZero : offsets_vertices.data();
      const uint32_t n_bindings = uint32_t(entry->bindings.size());
      bool equal = n_bindings == recorded_bindings_;
      for (uint32_t i = 0; equal && i < n_bindings; ++i) {
        equal = a_bind[i] == offsets_recorded_[i] &&
                buffers_vertices_[i] == (buffers_foreign[i] ? buffers_foreign[i] : upload_);
      }
      if (!equal) {
        for (uint32_t i = 0; i < n_bindings; ++i) {
          buffers_vertices_[i] = buffers_foreign[i] ? buffers_foreign[i] : upload_;
          offsets_recorded_[i] = a_bind[i];
        }
        MASSEFFECT_SUB(8, CmdBindVertexBuffers(cmd, 0, n_bindings, buffers_vertices_.data(), a_bind));
        ++base_zero_recorded_bindings_;
        recorded_bindings_ = n_bindings;
      }
      ++base_zero_total_;
      base_zero_draws_ += base_zero ? 1 : 0;
    } else if (!entry->bindings.empty()) {
      if (buffers_vertices_[0] != upload_ || vertices_foreign_bound_) {
        buffers_vertices_.fill(upload_);
        recorded_bindings_ = 0;
        vertices_foreign_bound_ = false;
      }
      if (memexport_redirected) {
        for (size_t i = 0; i < entry->bindings.size(); ++i) {
          if (!buffers_foreign[i]) continue;
          buffers_vertices_[i] = buffers_foreign[i];
          vertices_foreign_bound_ = true;
          recorded_bindings_ = 0;
        }
      }
      static constexpr VkDeviceSize kBindingInZero = 0;
      const VkDeviceSize* a_bind = base_zero ? &kBindingInZero : offsets_vertices.data();
      const uint32_t n_bindings = uint32_t(entry->bindings.size());
      bool equal = n_bindings == recorded_bindings_;
      for (uint32_t i = 0; equal && i < n_bindings; ++i) {
        equal = a_bind[i] == offsets_recorded_[i];
      }
      if (!equal) {
        MASSEFFECT_SUB(8, CmdBindVertexBuffers(cmd, 0, n_bindings, buffers_vertices_.data(), a_bind));
        ++base_zero_recorded_bindings_;
        recorded_bindings_ = n_bindings;
        for (uint32_t i = 0; i < n_bindings; ++i) {
          offsets_recorded_[i] = a_bind[i];
        }
      }
      ++base_zero_total_;
      base_zero_draws_ += base_zero ? 1 : 0;
    }
    {
      const uint32_t category = CategoryOfTarget(pitch, keys);
      const uint32_t vertices_draw = with_indices ? uint32_t(indices_from_16 ? indices16_.size() : indices_.size())
                                                   : count;
      ++draws_per_category_[category];
      triangles_per_category_[category] += vertices_draw / 3;
    }
    const uint32_t query_draw =
        !diag_stats_draw_
            ? UINT32_MAX
            : context_->BeginStatsDraw(
                  ps ? ps->number + 1 : 0,
                  CategoryOfTarget(pitch, keys), p.vs ? p.vs->number + 1 : 0);
    if (label_gpu_) {
      const auto name = fmt::format(
          "ME frame {} draw {} VS n{}/{:016X} PS n{}/{:016X} pitch {} RT0 {:03X}/{} mask {:04X}",
          frame_, drawn_ + 1, p.vs->number, p.vs->fingerprint,
          ps ? int32_t(ps->number) : -1, ps ? ps->fingerprint : uint64_t(0), pitch,
          uint32_t(keys[0] >> 24) & 0xFFF, uint32_t(keys[0] >> 16) & 0xF,
          r[gr::XE_GPU_REG_RB_COLOR_MASK] & 0xFFFF);
      VkDebugUtilsLabelEXT label{VK_STRUCTURE_TYPE_DEBUG_UTILS_LABEL_EXT};
      label.pLabelName = name.c_str();
      label_gpu_(cmd, &label);
    }
    if (with_indices) {
      const VkIndexType indices_type = indices_from_16 ? VK_INDEX_TYPE_UINT16 : VK_INDEX_TYPE_UINT32;
      if (indices_type != indices_type_recorded_ || buffer_indices != indices_buffer_recorded_) {
        MASSEFFECT_SUB(9, CmdBindIndexBuffer(cmd, buffer_indices, 0, indices_type));
        indices_type_recorded_ = indices_type;
        indices_buffer_recorded_ = buffer_indices;
      }
      const int32_t vertices_displacement =
          base_zero ? int32_t(int64_t(first_vertex) - int64_t(vmin)) : -int32_t(vmin);
      const uint32_t indices_draw = uint32_t(indices_from_16 ? indices16_.size() : indices_.size());
      MASSEFFECT_SUB(10, CmdDrawIndexed(cmd, indices_draw,
                                          1, uint32_t(offset_indices / (indices_from_16 ? 2 : 4)),
                                          vertices_displacement, 0));
    } else {
      MASSEFFECT_SUB(10, CmdDraw(cmd, count, 1,
                                   base_zero ? first_vertex : 0, 0));
    }
    if (query_draw != UINT32_MAX) {
      context_->FinishStatsDraw(query_draw);
    }
    Stage(6, mark);
    if (time_) {
      ++sub_samples_;
      ReportSubstages();
    }
    ++drawn_;
    ++draws_in_pass_;
    drawn_timed_ += time_ ? 1 : 0;
    return true;
  }

  void EmitPostponedSky(VkCommandBuffer cmd, uint32_t reason) {
    if (!pending_sky_ || cmd == VK_NULL_HANDLE) {
      return;
    }
    pending_sky_ = false;
    const PostponedSky& c = sky_;
    ++emitted_sky_[reason < kSkyReasons ? reason : kSkyReasons - 1];
    const uint64_t position = draws_in_pass_ - c.draws_on_postpone;
    sky_position_sum_ += position;
    sky_position_max_ = std::max(sky_position_max_, position);
    CmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, c.pipeline);
    pipeline_bound_ = c.pipeline;
    if (c.eds_mode) {
      EmitDynamicState(cmd, c.eds, true, c.eds_mode);
    }
    eds_valid_ = false;
    bound_valid_key_ = false;
    if (!sets_bound_) {
      CmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, layout_pipeline_, 0, 4,
                                   sets_.data(), 0, nullptr);
      sets_bound_ = true;
    }
    {
      CmdPushConstants(cmd, layout_pipeline_,
                              VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0,
                              sizeof(c.push), c.push);
    }
    CmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, layout_pipeline_, 4, 1,
                                 &sets_ubo_[c.slot_ubo], 3, c.offsets_ubo.data());
    CmdSetViewport(cmd, 0, 1, &c.viewport);
    CmdSetScissor(cmd, 0, 1, &c.scissor);
    CmdSetBlendConstants(cmd, c.blend);
    CmdSetDepthBias(cmd, c.bias[0], 0.0f, c.bias[1]);
    if (c.with_stencil) {
      dfn_.vkCmdSetStencilReference(cmd, VK_STENCIL_FACE_FRONT_BIT, c.stencil[0] & 0xFF);
      dfn_.vkCmdSetStencilReference(cmd, VK_STENCIL_FACE_BACK_BIT, c.stencil[1] & 0xFF);
      dfn_.vkCmdSetStencilCompareMask(cmd, VK_STENCIL_FACE_FRONT_BIT, (c.stencil[0] >> 8) & 0xFF);
      dfn_.vkCmdSetStencilCompareMask(cmd, VK_STENCIL_FACE_BACK_BIT, (c.stencil[1] >> 8) & 0xFF);
      dfn_.vkCmdSetStencilWriteMask(cmd, VK_STENCIL_FACE_FRONT_BIT, (c.stencil[0] >> 16) & 0xFF);
      dfn_.vkCmdSetStencilWriteMask(cmd, VK_STENCIL_FACE_BACK_BIT, (c.stencil[1] >> 16) & 0xFF);
    }
    if (c.n_bindings) {
      std::array<VkBuffer, 16> buffers{};
      buffers.fill(c.buffer);
      CmdBindVertexBuffers(cmd, 0, c.n_bindings, buffers.data(), c.offsets_vertices.data());
    }
    const uint32_t query = !diag_stats_draw_
                                  ? UINT32_MAX
                                  : context_->BeginStatsDraw(c.ps_more_one, c.category, c.vs_more_one);
    if (c.with_indices) {
      const VkIndexType type = c.indices_from_16 ? VK_INDEX_TYPE_UINT16 : VK_INDEX_TYPE_UINT32;
      CmdBindIndexBuffer(cmd, c.buffer, 0, type);
      CmdDrawIndexed(cmd, c.indices, 1, c.first_index, -int32_t(c.vmin), 0);
    } else {
      CmdDraw(cmd, c.count, 1, 0, 0);
    }
    if (query != UINT32_MAX) {
      context_->FinishStatsDraw(query);
    }
    ++draws_in_pass_;
    recorded_state_ = false;
    ubo_bound_ = false;
    recorded_bindings_ = 0;
    stencil_recorded_valid_ = false;
    indices_type_recorded_ = VK_INDEX_TYPE_MAX_ENUM;
  }

  void ReportSubstages() {
    const auto now = std::chrono::steady_clock::now();
    if (now < sub_next_) {
      return;
    }
    const bool first = sub_next_ == std::chrono::steady_clock::time_point{};
    sub_next_ = now + std::chrono::seconds(10);
    if (first || !sub_samples_) {
      sub_ns_.fill(0);
      sub_n_.fill(0);
      sub_samples_ = 0;
      return;
    }
    static constexpr const char* kNames[19] = {
        "BindPipeline", "sets 0-3", "set 4 (UBO)", "Viewport", "Scissor", "BlendConstants", "DepthBias",
        "Stencil (6)", "BindVertexBuffers", "BindIndexBuffer", "Draw", "PipelineFor", "shared",
        "(unused)", "samplers (textures stage)",
        "indices stage: targets and discards", "indices stage: depth bias",
        "indices stage: indices", "indices stage: vertices and diagnostics"};
    std::string line;
    double total = 0.0;
    for (size_t k = 0; k < 19; ++k) {
      if (!sub_n_[k]) {
        continue;
      }
      const double per_draw = double(sub_ns_[k]) / 1e3 / double(sub_samples_);
      total += per_draw;
      line += fmt::format(" | {} {:.2f} us/draw ({:.2f} us x {:.2f} per draw)", kNames[k], per_draw,
                           double(sub_ns_[k]) / 1e3 / double(sub_n_[k]),
                           double(sub_n_[k]) / double(sub_samples_));
    }
    MASSEFFECT_REPORT_RING("[native] C6 substages ({} timed draws; sum {:.2f} us per draw){}", sub_samples_,
                total, line);
    sub_ns_.fill(0);
    sub_n_.fill(0);
    sub_samples_ = 0;
  }

  bool CheckBaseZero(VkDeviceSize offset, VkDeviceSize stride, uint64_t bytes, uint32_t vmin,
                         uint32_t& first_vertex, VkDeviceSize buffer_size) {
    const VkDeviceSize first = offset / stride;
    if (first > VkDeviceSize(INT32_MAX)) {
      return false;
    }
    const uint64_t n = ++base_checked_zero_;
    if (n <= kBaseZeroToCheck || (n & 4095) == 0) {
      const int64_t displacement = int64_t(first) - int64_t(vmin);
      const bool ok = first * stride == offset &&
                        (displacement + int64_t(vmin)) * int64_t(stride) == int64_t(offset) &&
                        displacement >= int64_t(INT32_MIN) && displacement <= int64_t(INT32_MAX) &&
                        offset + bytes <= buffer_size;
      if (!ok) {
        vertices_base_off_zero_ = true;
        vertices_base_zero_ = false;
        ::me::native::VerifyDifference();
        REXLOG_ERROR("[native] C6 zero-base vertices: MISMATCH (offset {} stride {} bytes {} vmin {} first {}): "
                     "this draw and the rest of the session bind as usual",
                     offset, stride, bytes, vmin, first);
        return false;
      }
      if (n == kBaseZeroToCheck) {
        MASSEFFECT_REPORT_RING("[native] C6 zero-base vertices: {} draws checked, 0 mismatches; still checking 1 in "
                    "every 4096", n);
      }
    }
    first_vertex = uint32_t(first);
    return true;
  }

  void ControlSet4() {
    const bool request = REXCVAR_GET(masseffect_native_set4_differences);
    NvkSwitchSet4* const nvk = &nvk_switch_set4;
    const bool with_patch = nvk != nullptr && nvk->version == 1;
    if (request != set4_request_ || !set4_recorded_request_) {
      set4_request_ = request;
      set4_recorded_request_ = true;
      REXLOG_INFO("[native] C6 set 4 by differences: {} (frame {}){}",
                  request ? "requested from NVK" : "NOT requested: NVK binds the whole set", frame_,
                  with_patch ? "" : "; this NVK lacks patch_nvk_set4 (older Mesa or PC): binds as usual");
    }
    if (with_patch) {
      __atomic_store_n(&nvk->request, request ? 1 : 0, __ATOMIC_RELAXED);
      if (!set4_warned_difference_ && __atomic_load_n(&nvk->off, __ATOMIC_RELAXED) != 0) {
        set4_warned_difference_ = true;
        ::me::native::VerifyDifference();
        REXLOG_ERROR("[native] C6 set 4 by differences: MISMATCH seen by the NVK guard ({} cbufs wrongly "
                     "bound, each fixed in its own draw; details in rex_stderr.log). Switched off for the rest "
                     "of the session: NVK binds the whole set, as usual",
                     __atomic_load_n(&nvk->total.differences, __ATOMIC_RELAXED));
      }
    }
  }

  void ControlDrawNvk() {
    NvkSwitchDraw* const nvk = NvkSwitchDrawContract();
    if (nvk == nullptr || nvk->version != 1) {
      nvk_preload_app_ = false;
      if (!nvk_recorded_draw_) {
        nvk_recorded_draw_ = true;
        REXLOG_INFO("[native] C6 NVK per draw: this NVK lacks the nvk_switch_draw / nvk_switch_dibujo contract "
                    "(or banjo_gpu_nvk_draw_contract is off): no measurement and no improvements");
      }
      return;
    }
    int32_t measure = std::max<int32_t>(0, REXCVAR_GET(masseffect_native_nvk_measure));
    if (measure > 0) {
      measure = int32_t(std::bit_floor(uint32_t(measure)));
    }
    const int32_t requests[5] = {REXCVAR_GET(masseffect_native_nvk_emission) ? 1 : 0,
                                REXCVAR_GET(masseffect_native_nvk_cbufs) ? 1 : 0,
                                REXCVAR_GET(masseffect_native_nvk_dynamic) ? 1 : 0,
                                0,
                                REXCVAR_GET(masseffect_native_nvk_preload) ? 1 : 0};
    __atomic_store_n(&nvk->measure, measure, __ATOMIC_RELAXED);
    __atomic_store_n(&nvk->measure_failures, REXCVAR_GET(masseffect_native_nvk_measure_failures) ? 1 : 0, __ATOMIC_RELAXED);
    for (size_t m = 0; m < 5; ++m) {
      __atomic_store_n(&nvk->improvements[m].request, requests[m], __ATOMIC_RELAXED);
    }
    nvk_preload_app_ = requests[4] != 0;
    if (!nvk_recorded_draw_) {
      nvk_recorded_draw_ = true;
      REXLOG_INFO("[native] C6 NVK per draw: improvements requested (emission {}, cbufs {}, dynamic {}, prefetch {}); "
                  "measuring 1 in {} calls{}; environment NVK_SWITCH_DRAW {} (frame {})",
                  requests[0], requests[1], requests[2], requests[4], measure,
                  REXCVAR_GET(masseffect_native_nvk_measure_failures) ? " with cache misses separate" : "",
                  __atomic_load_n(&nvk->environment, __ATOMIC_RELAXED), frame_);
    }
    static constexpr const char* kNames[5] = {"emission", "cbufs", "dynamic", "fast set 4", "prefetch"};
    for (size_t m = 0; m < 5; ++m) {
      if (!nvk_off_warned_[m] && __atomic_load_n(&nvk->improvements[m].off, __ATOMIC_RELAXED) != 0) {
        nvk_off_warned_[m] = true;
        ::me::native::VerifyDifference();
        REXLOG_ERROR("[native] C6 NVK per draw: MISMATCH seen by the guard of '{}' ({} differing checks; "
                     "details in rex_stderr.log). Switched off for the rest of the session: NVK does it as "
                     "usual",
                     kNames[m], __atomic_load_n(&nvk->improvements[m].differences, __ATOMIC_RELAXED));
      }
    }
  }

  void ReportDrawNvk() {
    const auto now = std::chrono::steady_clock::now();
    if (now - nvk_report_ < std::chrono::seconds(10)) {
      return;
    }
    const bool first = nvk_report_ == std::chrono::steady_clock::time_point{};
    nvk_report_ = now;
    NvkSwitchDraw* const nvk = NvkSwitchDrawContract();
    if (nvk == nullptr || nvk->version != 1) {
      return;
    }
    uint64_t times[16], ticks[16], counts[13], improvements[5][4];
    for (size_t i = 0; i < 16; ++i) {
      const uint64_t v = __atomic_load_n(&nvk->parts[i].times, __ATOMIC_RELAXED);
      const uint64_t t = __atomic_load_n(&nvk->parts[i].ticks, __ATOMIC_RELAXED);
      times[i] = v - nvk_previous_parts_[i][0];
      ticks[i] = t - nvk_previous_parts_[i][1];
      nvk_previous_parts_[i][0] = v;
      nvk_previous_parts_[i][1] = t;
    }
    for (size_t i = 0; i < 13; ++i) {
      const uint64_t c = __atomic_load_n(&nvk->counts[i], __ATOMIC_RELAXED);
      counts[i] = c - nvk_previous_counts_[i];
      nvk_previous_counts_[i] = c;
    }
    for (size_t m = 0; m < 5; ++m) {
      const uint64_t c[4] = {__atomic_load_n(&nvk->improvements[m].uses, __ATOMIC_RELAXED),
                             __atomic_load_n(&nvk->improvements[m].validated, __ATOMIC_RELAXED),
                             __atomic_load_n(&nvk->improvements[m].differences, __ATOMIC_RELAXED),
                             __atomic_load_n(&nvk->improvements[m].no_check, __ATOMIC_RELAXED)};
      for (size_t k = 0; k < 4; ++k) {
        improvements[m][k] = c[k] - nvk_previous_improvements_[m][k];
        nvk_previous_improvements_[m][k] = c[k];
      }
    }
    if (first) {
      return;
    }
    const uint64_t tps = __atomic_load_n(&nvk->ticks_per_second, __ATOMIC_RELAXED);
    const double us_tick = tps ? 1e6 / double(tps) : 0.0;
    const uint64_t draws = counts[0];
    const auto part = [&](size_t i) {
      return fmt::format("{:.2f} [{:.2f}]", times[i] ? double(ticks[i]) * us_tick / double(times[i]) : 0.0,
                         draws ? double(ticks[i]) * us_tick / double(draws) : 0.0);
    };
    const auto per_draw = [&](size_t i) { return draws ? double(counts[i]) / double(draws) : 0.0; };
    if (draws) {
      MASSEFFECT_REPORT_RING(
          "[native] C6 NVK parts (us per measured call [us per measured draw]; {} measured draws): "
          "whole draw {} | push desc {} | dynamic {} | touch shaders {} | shaders {} | cbufs {} | emit {} | "
          "BindPipeline: shaders {} touch {} state copy {} | sets {} (root {} dirty {}) | root table {} | "
          "new chunk {} | BindVertexBuffers {}",
          draws, part(0), part(1), part(2), part(3), part(4), part(5), part(6), part(7), part(8),
          part(9), part(10), part(11), part(12), part(13), part(14), part(15));
      MASSEFFECT_REPORT_RING(
          "[native] C6 NVK per draw, measured: {:.1f} dwords; {:.2f} with dirty dynamic state ({:.1f} bits); {:.2f} with "
          "dirty shaders; {:.2f} cbufs rebound | pipelines: {} binds measured, {:.1f} % copies that changed "
          "nothing, {:.2f} new bits per bind | {} root-table uploads ({:.1f} words each), {} new chunks",
          per_draw(1), per_draw(2), counts[2] ? double(counts[3]) / double(counts[2]) : 0.0, per_draw(4),
          per_draw(5), counts[6], counts[6] ? 100.0 * double(counts[7]) / double(counts[6]) : 0.0,
          counts[6] ? double(counts[8]) / double(counts[6]) : 0.0, counts[10],
          counts[10] ? double(counts[11]) / double(counts[10]) : 0.0, counts[12]);
    }
    static constexpr size_t kShown[4] = {0, 1, 2, 4};
    static constexpr const char* kNames[5] = {"emission", "cbufs", "dynamic", "fast set 4", "prefetch"};
    std::string text;
    for (const size_t m : kShown) {
      const char* state = __atomic_load_n(&nvk->improvements[m].off, __ATOMIC_RELAXED) != 0 ? "SWITCHED OFF by the guard"
                           : __atomic_load_n(&nvk->improvements[m].request, __ATOMIC_RELAXED) == 0 ? "not requested"
                                                                                              : "on";
      text += fmt::format(" | {} ({}): {} uses, {} checked equal, {} differing, {} unchecked", kNames[m],
                           state, improvements[m][0], improvements[m][1], improvements[m][2], improvements[m][3]);
    }
    MASSEFFECT_REPORT_RING("[native] C6 NVK improvements (last 10 s){}", text);
  }

  void ReportSet4() {
    const auto now = std::chrono::steady_clock::now();
    if (now - set4_report_ < std::chrono::seconds(10)) {
      return;
    }
    const bool first = set4_report_ == std::chrono::steady_clock::time_point{};
    set4_report_ = now;
    uint64_t bindings = set4_first_;
    for (const uint64_t n : set4_changes_) {
      bindings += n;
    }
    if (!first && set4_draws_ && bindings) {
      const auto pct = [bindings](uint64_t n) { return 100.0 * double(n) / double(bindings); };
      MASSEFFECT_REPORT_RING(
          "[native] C6 set 4: {:.2f} binds per draw ({} in {} draws); changes only VS {:.1f} %, only PS "
          "{:.1f} %, only shared {:.1f} %, VS+PS {:.1f} %, VS+shared {:.1f} %, PS+shared {:.1f} %, "
          "all three {:.1f} %, after buffer, slot or sky {:.1f} % | constants uploaded again: VS {} by "
          "generation, {} by epoch and {} because the shader reads more; PS {}, {} and {} | the same bytes kept "
          "bound (banjo_ring_constants_dedupe): VS {}, PS {} ({} checked against the uploaded block)",
          double(bindings) / double(set4_draws_), bindings, set4_draws_, pct(set4_changes_[1]),
          pct(set4_changes_[2]), pct(set4_changes_[4]), pct(set4_changes_[3]), pct(set4_changes_[5]),
          pct(set4_changes_[6]), pct(set4_changes_[7]), pct(set4_first_), reuploaded_vs_[0], reuploaded_vs_[1],
          reuploaded_vs_[2], reuploaded_ps_[0], reuploaded_ps_[1], reuploaded_ps_[2], deduped_constants_[0],
          deduped_constants_[1], dedupe_checked_);
      if (NvkSwitchSet4* const nvk = &nvk_switch_set4; nvk != nullptr && nvk->version == 1) {
        const uint64_t counts[9] = {__atomic_load_n(&nvk->total.bindings_difference, __ATOMIC_RELAXED),
                                     __atomic_load_n(&nvk->total.complete_bindings, __ATOMIC_RELAXED),
                                     __atomic_load_n(&nvk->total.writes_root, __ATOMIC_RELAXED),
                                     __atomic_load_n(&nvk->total.dwords_root, __ATOMIC_RELAXED),
                                     __atomic_load_n(&nvk->total.cbufs_dirty, __ATOMIC_RELAXED),
                                     __atomic_load_n(&nvk->total.cbufs_saved, __ATOMIC_RELAXED),
                                     __atomic_load_n(&nvk->total.draws, __ATOMIC_RELAXED),
                                     __atomic_load_n(&nvk->total.checks, __ATOMIC_RELAXED),
                                     __atomic_load_n(&nvk->total.differences, __ATOMIC_RELAXED)};
        uint64_t d[9];
        for (size_t i = 0; i < 9; ++i) {
          d[i] = counts[i] - set4_nvk_previous_[i];
          set4_nvk_previous_[i] = counts[i];
        }
        const char* const state = __atomic_load_n(&nvk->off, __ATOMIC_RELAXED) != 0 ? "SWITCHED OFF by the guard"
                                   : __atomic_load_n(&nvk->environment, __ATOMIC_RELAXED) == 0
                                       ? "switched off by NVK_SWITCH_DYN_UBO_DELTA"
                                   : !set4_request_ ? "switched off by the cvar"
                                                   : "on";
        MASSEFFECT_REPORT_RING(
            "[native] C6 set 4 by differences (NVK, {}): {} binds by differences and {} full; {:.2f} writes "
            "to the root table per bind (4 before) with {:.2f} words; cbufs dirtied {} and not dirtied {} ({:.1f} % "
            "fewer); guard: {} cbufs checked ({} draws through the new path), {} mismatches",
            state, d[0], d[1], d[0] ? double(d[2]) / double(d[0]) : 0.0, d[0] ? double(d[3]) / double(d[0]) : 0.0,
            d[4], d[5], d[4] + d[5] ? 100.0 * double(d[5]) / double(d[4] + d[5]) : 0.0, d[7], d[6], d[8]);
      }
    }
    set4_changes_.fill(0);
    set4_first_ = 0;
    set4_draws_ = 0;
    reuploaded_vs_.fill(0);
    reuploaded_ps_.fill(0);
    deduped_constants_.fill(0);
  }

  void ReportBaseZero() {
    const auto now = std::chrono::steady_clock::now();
    if (now - base_zero_report_ < std::chrono::seconds(10)) {
      return;
    }
    const bool first = base_zero_report_ == std::chrono::steady_clock::time_point{};
    base_zero_report_ = now;
    if (!first && base_zero_total_) {
      MASSEFFECT_REPORT_RING("[native] C6 zero-base vertices ({}): {} of {} draws with vertices not bound at their own "
                  "offset ({:.1f} %); {} with several binds and {} with the dedupe copy outside a "
                  "multiple of the stride; {:.2f} vkCmdBindVertexBuffers per draw; {} of them reading r0 "
                  "(banjo_vertices_base_zero_r0 {})",
                  vertices_base_off_zero_ ? "SWITCHED OFF by the guard"
                  : vertices_base_zero_       ? "on"
                                              : "off",
                  base_zero_draws_, base_zero_total_, 100.0 * double(base_zero_draws_) / double(base_zero_total_),
                  base_zero_several_bindings_, base_misaligned_zero_,
                  double(base_zero_recorded_bindings_) / double(base_zero_total_), base_zero_r0_draws_,
                  base_zero_r0_ ? "on" : "off");
      if (push_once_skipped_)
        MASSEFFECT_REPORT_RING("[native] push constants not recorded again (banjo_gpu_push_once): {}",
                               push_once_skipped_);
      if (ctx1_expanded_)
        MASSEFFECT_REPORT_RING("[native] k_CTX1 textures decoded to R8G8 (cumulative): {} uploads, {} MB of texels",
                               ctx1_expanded_, ctx1_expanded_bytes_ >> 20);
      if (!uploads_by_format_.empty()) {
        std::vector<std::pair<VkFormat, std::pair<uint64_t, uint64_t>>> formats(uploads_by_format_.begin(),
                                                                                uploads_by_format_.end());
        std::sort(formats.begin(), formats.end(),
                  [](const auto& a, const auto& b) { return a.second.second > b.second.second; });
        std::string text;
        for (size_t i = 0; i < formats.size() && i < 16; ++i)
          text += fmt::format(" | {} ({}): {} uploads, {:.1f} MB", FormatShortName(formats[i].first),
                              int(formats[i].first), formats[i].second.first,
                              double(formats[i].second.second) / 1048576.0);
        MASSEFFECT_REPORT_RING("[native] texture uploads by host format (cumulative){}", text);
      }
      if (samplers_baseless_)
        MASSEFFECT_REPORT_RING("[native] samplers of textures without a base level, sampled from level 1 "
                               "(banjo_native_mip_range, cumulative lookups): {}", samplers_baseless_);
      if (tfetch_filter_uses_)
        MASSEFFECT_REPORT_RING("[native] samplers with filters from the shader's fetch instruction "
                               "(banjo_native_tfetch_filters, cumulative): {}", tfetch_filter_uses_);
      if (bound_memo_hits_)
        MASSEFFECT_REPORT_RING("[native] EDRAM bound plans reused (banjo_ring_bound_plan_memo): {}", bound_memo_hits_);
      MASSEFFECT_REPORT_RING("[native] GPU specializations (sa2-nx rounds 1-2) since the last report: blend skip {}, "
                             "texcoords unswapped {}, no texture signs {}, identity remap {}, structured CF {}, "
                             "index base held {}, early alpha {}, per-slot texture signs {}, vfetch block {} ({} word "
                             "by word: bone buffer not 16-byte placeable), branchless select {}, bool spec {}, "
                             "predicated blocks flattened {} (pixel shaders {}), tessellated patches as a grid {} "
                             "({} vertex invocations fewer)",
                             gpu_round_uses_[0], gpu_round_uses_[1],
                             gpu_round_uses_[2], gpu_round_uses_[3], gpu_round_uses_[4], gpu_round_uses_[5],
                             gpu_round_uses_[6], gpu_round_uses_[7], gpu_round_uses_[8], vfetch_unaligned_draws_,
                             gpu_round_uses_[9], gpu_round_uses_[10], gpu_round_uses_[11], gpu_round_uses_[12],
                             tess_grid_draws_, tess_grid_invocations_saved_);
      tess_grid_draws_ = tess_grid_invocations_saved_ = 0;
      vfetch_unaligned_draws_ = 0;
      MASSEFFECT_REPORT_RING("[native] package 25 shader forms since the last report: clamp bounds from constants {} "
                             "(banjo_gpu_clamp_cbuf), sign mask skipped {} (banjo_gpu_sign_mask_skip), unread outputs "
                             "not written {} (banjo_gpu_vs_outputs_unwritten), padded indexed fetches {} ({} draws "
                             "with an unpadded buffer kept the selects; banjo_gpu_bone_padding), robustness off {} "
                             "(banjo_gpu_robustness_off, {})",
                             round25_uses_[0], round25_uses_[1], round25_uses_[2], round25_uses_[3],
                             round25_unpadded_, round25_uses_[4],
                             robustness_supported_ ? "available" : "not available");
      std::fill(std::begin(round25_uses_), std::end(round25_uses_), 0);
      round25_unpadded_ = 0;
      MASSEFFECT_REPORT_RING("[native] literal constants from the constant registers (banjo_gpu_literals_cbuf) since "
                             "the last report: {} draws, {} draws in the old form (a register differed from its "
                             "definition, or the table was not read)", literals_uses_, literals_mismatch_);
      literals_uses_ = literals_mismatch_ = 0;
      if (gpu_round_uses_[10] || bool_queued_count_ || bool_spec_too_many_)
        MASSEFFECT_REPORT_RING("[native] bool specialization (banjo_gpu_bool_spec, async {}): {} draws since the last "
                               "report ({} with more than {} bools, not specialised); cumulative: {} pipelines queued, "
                               "{} compiled in the background ({:.1f} ms each, {} failed), {} not queued, {} draws on "
                               "the generic pipeline while theirs compiled; created at once (banjo_gpu_bool_spec_direct "
                               "{}): {} from the cache, {} compiled",
                               gpu_round_.bool_async, gpu_round_uses_[10], bool_spec_too_many_, kBoolsMax,
                               bool_queued_count_, bool_compiled_,
                               bool_compiled_ ? double(bool_ns_compiled_) / 1e6 / double(bool_compiled_) : 0.0,
                               bool_failed_, bool_not_queued_, bool_fallback_draws_, gpu_round_.bool_direct,
                               bool_direct_cached_, bool_direct_compiled_);
      bool_spec_too_many_ = 0;
    }
    std::fill(std::begin(gpu_round_uses_), std::end(gpu_round_uses_), 0);
    push_once_skipped_ = 0;
    bound_memo_hits_ = 0;
    base_zero_r0_draws_ = 0;
    base_zero_draws_ = 0;
    base_zero_total_ = 0;
    base_zero_several_bindings_ = 0;
    base_misaligned_zero_ = 0;
    base_zero_recorded_bindings_ = 0;
  }

  uint32_t ComputeFraming(const uint32_t* r, uint32_t vte, bool no_clip, uint32_t sc_mode, VkViewport& viewport,
                            float ndc[4], VkRect2D& scissor, me::native::Msaa2PhaseProbe phase_probe) {
    float scale_x = (vte & 0x1) ? Float(r[gr::XE_GPU_REG_PA_CL_VPORT_XSCALE]) : 1.0f;
    float center_x = (vte & 0x2) ? Float(r[gr::XE_GPU_REG_PA_CL_VPORT_XOFFSET]) : 0.0f;
    float scale_y = (vte & 0x4) ? Float(r[gr::XE_GPU_REG_PA_CL_VPORT_YSCALE]) : 1.0f;
    float center_y = (vte & 0x8) ? Float(r[gr::XE_GPU_REG_PA_CL_VPORT_YOFFSET]) : 0.0f;
    const float scale_z = (vte & 0x10) ? Float(r[gr::XE_GPU_REG_PA_CL_VPORT_ZSCALE]) : 1.0f;
    const float center_z = (vte & 0x20) ? Float(r[gr::XE_GPU_REG_PA_CL_VPORT_ZOFFSET]) : 0.0f;
    const uint32_t window = r[gr::XE_GPU_REG_PA_SC_WINDOW_OFFSET];
    const int32_t window_x = int32_t((window & 0x7FFF) << 17) >> 17;
    const int32_t window_y = int32_t(((window >> 16) & 0x7FFF) << 17) >> 17;
    if ((sc_mode >> 16) & 0x1) {
      center_x += float(window_x);
      center_y += float(window_y);
    }
    if (phase_probe.active) {
      center_x += phase_probe.geometry_x;
      center_y += phase_probe.geometry_y;
    }
    if (pass_scale_ != 1.0f) {
      scale_x *= pass_scale_;
      center_x *= pass_scale_;
      scale_y *= pass_scale_;
      center_y *= pass_scale_;
    }
    scale_x *= pass_raster_scale_x_;
    center_x *= pass_raster_scale_x_;
    viewport = VkViewport{};
    viewport.x = center_x - std::abs(scale_x);
    viewport.width = 2.0f * std::abs(scale_x);
    viewport.y = center_y + scale_y;
    viewport.height = -2.0f * scale_y;
    if (!((r[gr::XE_GPU_REG_PA_CL_CLIP_CNTL] >> 19) & 0x1)) {
      Warn(14, "OpenGL clip space (dx_clip_space_def = 0): Z not adjusted");
    }
    viewport.minDepth = std::clamp(me::native::GuestDepthToNative(center_z, pass_depth_float24_half_), 0.0f, 1.0f);
    viewport.maxDepth = std::clamp(me::native::GuestDepthToNative(center_z + scale_z, pass_depth_float24_half_), 0.0f, 1.0f);
    ndc[0] = 1.0f;
    ndc[1] = 1.0f;
    ndc[2] = 0.0f;
    ndc[3] = 0.0f;
    if (no_clip) {
      const float width = float(pass_width_);
      const float height = float(pass_height_);
      ndc[0] = scale_x * 2.0f / width;
      ndc[2] = (center_x - width * 0.5f) * 2.0f / width;
      ndc[1] = -scale_y * 2.0f / height;
      ndc[3] = -(center_y - height * 0.5f) * 2.0f / height;
      viewport.x = 0.0f;
      viewport.y = 0.0f;
      viewport.width = width;
      viewport.height = height;
    }
    scissor = VkRect2D{};
    if (viewport.width < 1.0f || std::abs(viewport.height) < 1.0f) {
      return 1;
    }
    const uint32_t tl = r[gr::XE_GPU_REG_PA_SC_WINDOW_SCISSOR_TL];
    const uint32_t br = r[gr::XE_GPU_REG_PA_SC_WINDOW_SCISSOR_BR];
    int32_t x0 = int32_t(tl & 0x3FFF), y0 = int32_t((tl >> 16) & 0x3FFF);
    int32_t x1 = int32_t(br & 0x3FFF), y1 = int32_t((br >> 16) & 0x3FFF);
    if (!((tl >> 31) & 0x1)) {
      x0 += window_x;
      y0 += window_y;
      x1 += window_x;
      y1 += window_y;
    }
    const float scale_scissor_x = pass_scale_ * pass_raster_scale_x_;
    if (scale_scissor_x != 1.0f) {
      x0 = int32_t(std::floor(float(x0) * scale_scissor_x));
      x1 = int32_t(std::ceil(float(x1) * scale_scissor_x));
    }
    if (pass_scale_ != 1.0f) {
      y0 = int32_t(std::floor(float(y0) * pass_scale_));
      y1 = int32_t(std::ceil(float(y1) * pass_scale_));
    }
    x0 = std::clamp(x0, 0, int32_t(pass_width_));
    x1 = std::clamp(x1, 0, int32_t(pass_width_));
    y0 = std::clamp(y0, 0, int32_t(pass_height_));
    y1 = std::clamp(y1, 0, int32_t(pass_height_));
    if (x1 <= x0 || y1 <= y0) {
      return 2;
    }
    scissor = VkRect2D{{x0, y0}, {uint32_t(x1 - x0), uint32_t(y1 - y0)}};
    return 0;
  }

  void CompareFraming(const VkViewport& viewport, const float ndc[4], const VkRect2D& scissor, uint32_t empty) {
    ++checked_framing_;
    const bool equal = empty == empty_framing_ &&
                       Equal(&viewport, &framing_viewport_, sizeof(viewport)) &&
                       Equal(ndc, framing_ndc_, sizeof(framing_ndc_)) &&
                       Equal(&scissor, &framing_scissor_, sizeof(scissor));
    if (!equal) {
      framing_cache_off_ = true;
      framing_cache_ = false;
      ::me::native::VerifyDifference();
      REXLOG_ERROR("[native] C6 cached framing: MISMATCH at check {} (empty {} / {}; viewport {},{} "
                   "{}x{} / {},{} {}x{}; scissor {},{} {}x{} / {},{} {}x{}). Switched off for the rest of the session: this "
                   "draw uses the recomputed one",
                   checked_framing_, empty, empty_framing_, viewport.x, viewport.y, viewport.width,
                   viewport.height, framing_viewport_.x, framing_viewport_.y, framing_viewport_.width,
                   framing_viewport_.height, scissor.offset.x, scissor.offset.y, scissor.extent.width,
                   scissor.extent.height, framing_scissor_.offset.x, framing_scissor_.offset.y,
                   framing_scissor_.extent.width, framing_scissor_.extent.height);
    } else if (checked_framing_ == kFramingsToCheck) {
      MASSEFFECT_REPORT_RING("[native] C6 cached framing: {} hits checked against the computation, 0 mismatches; still "
                  "checking 1 in 4096", checked_framing_);
    }
  }

  uint32_t& UtilHeightFor(uint32_t pitch) {
    if (!util_height_memo_active_) {
      return util_height_[pitch];
    }
    if (util_height_memo_ == nullptr || pitch != util_height_memo_pitch_) {
      util_height_memo_ = &util_height_[pitch];
      util_height_memo_pitch_ = pitch;
      return *util_height_memo_;
    }
    const uint64_t n = ++util_height_memo_hits_;
    if (n <= kUtilHeightToCheck || (n & 4095) == 0) {
      uint32_t* const of_the_map = &util_height_[pitch];
      if (of_the_map != util_height_memo_) {
        util_height_memo_off_ = true;
        util_height_memo_active_ = false;
        util_height_memo_ = nullptr;
        ::me::native::VerifyDifference();
        REXLOG_ERROR("[native] C6 remembered usable height: MISMATCH (pitch {}, check {}): not the map's "
                     "element. Switched off for the rest of the session", pitch, n);
        return *of_the_map;
      }
      if (n == kUtilHeightToCheck) {
        MASSEFFECT_REPORT_RING("[native] C6 remembered usable height: {} checks against the map, 0 mismatches; still "
                    "checking 1 in 4096", n);
      }
    }
    return *util_height_memo_;
  }

  uint64_t CheckPassKey(const uint64_t keys[5], uint64_t n) {
    const uint64_t computed = XXH3_64bits(keys, sizeof(uint64_t) * 5);
    if (computed != pass_key_) {
      key_fast_off_pass_ = true;
      key_fast_pass_ = false;
      ::me::native::VerifyDifference();
      REXLOG_ERROR("[native] C6 pass key: MISMATCH (check {}: {:016X} computed, {:016X} stored). "
                   "Switched off for the rest of the session", n, computed, pass_key_);
    } else if (n == kKeysPassToCheck) {
      MASSEFFECT_REPORT_RING("[native] C6 pass key: {} reused keys checked with XXH3, 0 mismatches; still "
                  "checking 1 in 4096", n);
    }
    return computed;
  }

  void ReportMinutiae() {
    const auto now = std::chrono::steady_clock::now();
    if (now - minutiae_report_ < std::chrono::seconds(10)) {
      return;
    }
    const bool first = minutiae_report_ == std::chrono::steady_clock::time_point{};
    minutiae_report_ = now;
    const uint64_t framings = framing_hits_report_ + framing_computations_report_;
    if (!first && framings) {
      MASSEFFECT_REPORT_RING("[native] C6 small savings: cached framing in {} of {} draws ({:.1f} %; {}{}); "
                  "pass key without XXH3 {} times ({}); remembered usable height {} times ({}); settings of "
                  "color-less draws {}",
                  framing_hits_report_, framings,
                  100.0 * double(framing_hits_report_) / double(framings),
                  framing_cache_off_ ? "SWITCHED OFF by the guard" : framing_cache_ ? "on" : "off",
                  checked_framing_ >= kFramingsToCheck ? ", guard passed" : ", checking",
                  keys_fast_pass_ - keys_fast_previous_pass_,
                  key_fast_off_pass_ ? "SWITCHED OFF by the guard" : key_fast_pass_ ? "on" : "off",
                  util_height_memo_hits_ - util_height_memo_previous_hits_,
                  util_height_memo_off_ ? "SWITCHED OFF by the guard" : util_height_memo_active_ ? "on" : "off",
                  cvars_per_frame_ ? "once per frame" : "on every draw");
    }
    framing_hits_report_ = 0;
    framing_computations_report_ = 0;
    keys_fast_previous_pass_ = keys_fast_pass_;
    util_height_memo_previous_hits_ = util_height_memo_hits_;
  }

  bool CheckCellPipeline(uint64_t fingerprint, const PipelineKey& key, VkPipeline in_cell, uint64_t n) {
    ++pipelines_direct_checked_;
    VkPipeline of_the_map = VK_NULL_HANDLE;
    if (const auto it = pipelines_.find(fingerprint);
        it != pipelines_.end() && Equal(&it->second.first, &key, sizeof(key))) {
      of_the_map = it->second.second;
    }
    if (of_the_map != in_cell) {
      pipelines_direct_off_ = true;
      pipelines_direct_ = false;
      ::me::native::VerifyDifference();
      REXLOG_ERROR("[native] C6 pipelines: MISMATCH between the direct cache and the map (check {}, VS {} PS {} "
                   "specialization {:08X}). Switched off for the rest of the session: the map rules",
                   n, key.vs, key.ps, key.specialization);
      return false;
    }
    if (n == kPipelinesToCheck) {
      MASSEFFECT_REPORT_RING("[native] C6 pipelines: {} direct-cache hits checked against the map, 0 "
                  "mismatches; still checking 1 in 4096", n);
    }
    return true;
  }

  static uint32_t ClassTopology(uint32_t topology) {
    switch (topology) {
      case VK_PRIMITIVE_TOPOLOGY_POINT_LIST:
        return 0;
      case VK_PRIMITIVE_TOPOLOGY_LINE_LIST:
      case VK_PRIMITIVE_TOPOLOGY_LINE_STRIP:
      case VK_PRIMITIVE_TOPOLOGY_LINE_LIST_WITH_ADJACENCY:
      case VK_PRIMITIVE_TOPOLOGY_LINE_STRIP_WITH_ADJACENCY:
        return 1;
      case VK_PRIMITIVE_TOPOLOGY_PATCH_LIST:
        return 3;
      default:
        return 2;
    }
  }

  static void CanonicalState(const PipelineKey& c, uint32_t blend[4], uint32_t& masks, uint32_t& depth) {
    masks = 0;
    for (uint32_t i = 0; i < 4; ++i) {
      blend[i] = 0;
      if (!c.formats[i]) {
        continue;
      }
      const uint32_t mask = (c.masks >> (i * 4)) & 0xF;
      masks |= mask << (i * 4);
      const uint32_t m = c.blend[i];
      const bool color_direct = (m & 0x1F) == 1 && ((m >> 8) & 0x1F) == 0 && ((m >> 5) & 0x7) == 0;
      const bool direct_alpha = ((m >> 16) & 0x1F) == 1 && ((m >> 24) & 0x1F) == 0 && ((m >> 21) & 0x7) == 0;
      if (((mask & 0x7) && !color_direct) || ((mask & 0x8) && !direct_alpha)) {
        blend[i] = m;
      }
    }
    uint32_t d = c.formats[4] ? c.depth : 0;
    d &= ~0x8u;
    if (!((d >> 1) & 0x1)) {
      d &= ~0x74u;
    }
    if (!(d & 0x1)) {
      d &= 0x77u;
    } else if (!((d >> 7) & 0x1)) {
      d &= 0x000FFFF7u;
    }
    depth = d;
  }

  void CountChangePipeline(const PipelineKey& new_entry, bool after_begin_pass) {
    uint64_t* const n = changes_pipeline_.data();
    ++n[kChangeBindings];
    n[kChangeAfterPass] += after_begin_pass ? 1 : 0;
    const PipelineKey& a = bound_key_;
    constexpr uint32_t kBitsTestAlpha = 0x2u | (0x7u << kSpecFunctionAlphaDisplacement);
    if (!bound_valid_key_) {
      ++n[kFirstChange];
    } else if (Equal(&a, &new_entry, sizeof(new_entry))) {
      ++n[kIdenticalChange];
    } else if (a.vs != new_entry.vs || a.ps != new_entry.ps) {
      ++n[kChangeShaders];
    } else if (a.entry != new_entry.entry) {
      ++n[kChangeEntry];
    } else if (!Equal(a.formats, new_entry.formats, sizeof(a.formats))) {
      ++n[kChangeFormats];
    } else if (const uint32_t spec = a.specialization ^ new_entry.specialization; spec != 0) {
      ++n[(spec & ~kBitsTestAlpha) == 0                      ? kChangeSpecAlpha
          : (spec & ~(kBitsTestAlpha | kSpecZEarly)) == 0 ? kChangeSpecZEarly
                                                              : kChangeSpecOther];
    } else {
      uint32_t blend_a[4], blend_n[4], masks_a, masks_n, prof_a, prof_n;
      CanonicalState(a, blend_a, masks_a, prof_a);
      CanonicalState(new_entry, blend_n, masks_n, prof_n);
      const bool topology = a.topology != new_entry.topology;
      const bool class_value = ClassTopology(a.topology) != ClassTopology(new_entry.topology);
      const bool blend = !Equal(blend_a, blend_n, sizeof(blend_a));
      const bool masks = masks_a != masks_n;
      const uint32_t prof = prof_a ^ prof_n;
      const uint32_t rast = a.rasterization ^ new_entry.rasterization;
      if (!topology && !blend && !masks && !prof && !rast) {
        ++n[kChangeNoEffect];
        n[kChangeNoEffectAfterPass] += after_begin_pass ? 1 : 0;
      } else {
        const bool eds12 = !blend && !masks && !class_value;
        ++n[kChangeOnlyState];
        n[kChangeAfterStatePass] += after_begin_pass ? 1 : 0;
        n[kChangeEds12] += eds12 ? 1 : 0;
        n[kChangeEds12AfterPass] += (eds12 && after_begin_pass) ? 1 : 0;
        n[kFieldTopology] += topology ? 1 : 0;
        n[kFieldClassTopology] += class_value ? 1 : 0;
        n[kFieldBlend] += blend ? 1 : 0;
        n[kFieldMasks] += masks ? 1 : 0;
        n[kFieldZ] += (prof & 0x76u) ? 1 : 0;
        n[kFieldStencil] += (prof & ~0x76u) ? 1 : 0;
        n[kFieldFace] += (rast & 0x7u) ? 1 : 0;
        n[kFieldReset] += (rast & 0x8u) ? 1 : 0;
        n[kFieldBias] += (rast & 0x10u) ? 1 : 0;
      }
    }
    bound_key_ = new_entry;
    bound_valid_key_ = true;
  }

  void ReportChangesPipeline(std::chrono::steady_clock::time_point now) {
    const bool count = REXCVAR_GET(masseffect_native_count_changes_pipeline);
    if (count != count_changes_pipeline_) {
      count_changes_pipeline_ = count;
      bound_valid_key_ = false;
    }
    if (now - changes_report_ < std::chrono::seconds(20)) {
      return;
    }
    const bool first = changes_report_ == std::chrono::steady_clock::time_point{};
    const double seconds = std::chrono::duration<double>(now - changes_report_).count();
    changes_report_ = now;
    const uint64_t draws = drawn_ - changes_previous_draws_;
    const uint64_t frames = frame_ - changes_previous_frames_;
    changes_previous_draws_ = drawn_;
    changes_previous_frames_ = frame_;
    const std::array<uint64_t, kChangesN> n = changes_pipeline_;
    changes_pipeline_.fill(0);
    if (first || !count_changes_pipeline_ || !n[kChangeBindings] || !draws || !frames) {
      return;
    }
    const double bindings = double(n[kChangeBindings]);
    const double f = double(frames);
    const auto per_draw = [&](uint64_t x) { return double(x) / double(draws); };
    const auto pct = [&](uint64_t x) { return 100.0 * double(x) / bindings; };
    const uint64_t spec = n[kChangeSpecAlpha] + n[kChangeSpecZEarly] + n[kChangeSpecOther];
    MASSEFFECT_REPORT_RING(
        "[native] C6 pipeline changes (measurement only): {} vkCmdBindPipeline in {:.0f} s ({:.3f} per "
        "draw, {:.1f} per frame; {} are the first of a pass) | no previous key {} | the SAME key after "
        "starting a pass {} ({:.1f} %) | shaders change {} ({:.1f} %) | other entry {} | other formats {} | "
        "specialization {} ({:.1f} %: alpha test {}, with early Z {}, other {}) | no effect (bits that "
        "PipelineFor does not read) {} ({:.1f} %) | STATE ONLY {} ({:.1f} %, {:.3f} per draw): EDS1/EDS2 without touching the SDK "
        "{}, the rest needs EDS3",
        n[kChangeBindings], seconds, per_draw(n[kChangeBindings]), bindings / f, n[kChangeAfterPass],
        n[kFirstChange], n[kIdenticalChange], pct(n[kIdenticalChange]), n[kChangeShaders], pct(n[kChangeShaders]),
        n[kChangeEntry], n[kChangeFormats], spec, pct(spec), n[kChangeSpecAlpha], n[kChangeSpecZEarly],
        n[kChangeSpecOther], n[kChangeNoEffect], pct(n[kChangeNoEffect]), n[kChangeOnlyState],
        pct(n[kChangeOnlyState]), per_draw(n[kChangeOnlyState]), n[kChangeEds12]);
    constexpr double kUsPerBinding = 3.0;
    const uint64_t canonical = n[kChangeNoEffect] - n[kChangeNoEffectAfterPass];
    const uint64_t eds12 = n[kChangeEds12] - n[kChangeEds12AfterPass];
    const uint64_t eds123 = n[kChangeOnlyState] - n[kChangeAfterStatePass];
    MASSEFFECT_REPORT_RING(
        "[native] C6 pipeline changes, state-only fields: topology {} (of class {}), blend {}, masks {}, "
        "Z {}, stencil {}, face {}, restart {}, bias {}; {} of them the first of a pass | avoidable binds per "
        "frame (at ~3 us each): {:.1f} with the canonical key ({:.2f} ms), {:.1f} without forgetting the pipeline at "
        "pass start ({:.2f} ms), {:.1f} with EDS1/EDS2 ({:.2f} ms), {:.1f} with EDS1/EDS2/EDS3 ({:.2f} ms)",
        n[kFieldTopology], n[kFieldClassTopology], n[kFieldBlend], n[kFieldMasks], n[kFieldZ],
        n[kFieldStencil], n[kFieldFace], n[kFieldReset], n[kFieldBias], n[kChangeAfterStatePass],
        double(canonical) / f, double(canonical) / f * kUsPerBinding / 1000.0, double(n[kIdenticalChange]) / f,
        double(n[kIdenticalChange]) / f * kUsPerBinding / 1000.0, double(eds12) / f,
        double(eds12) / f * kUsPerBinding / 1000.0, double(eds123) / f, double(eds123) / f * kUsPerBinding / 1000.0);
  }

  void ReportPipelinesDirect() {
    const auto now = std::chrono::steady_clock::now();
    ReportChangesPipeline(now);
    TryPrewarm();
    PrewarmedReport(now);
    if (now - pipelines_direct_report_ < std::chrono::seconds(10)) {
      return;
    }
    const bool first = pipelines_direct_report_ == std::chrono::steady_clock::time_point{};
    pipelines_direct_report_ = now;
    const uint64_t hits = pipelines_direct_hits_ - pipelines_direct_previous_hits_;
    const uint64_t failures = pipelines_direct_failures_ - pipelines_direct_previous_failures_;
    pipelines_direct_previous_hits_ = pipelines_direct_hits_;
    pipelines_direct_previous_failures_ = pipelines_direct_failures_;
    if (!first && (hits || failures)) {
      MASSEFFECT_REPORT_RING("[native] C6 pipelines: direct cache {} hits and {} misses ({:.1f} % of the "
                  "lookups the single-entry shortcut does not resolve); {} checked against the map ({})",
                  hits, failures, 100.0 * double(hits) / double(hits + failures),
                  pipelines_direct_checked_,
                  pipelines_direct_off_ ? "SWITCHED OFF by the guard"
                  : pipelines_direct_checked_ >= kPipelinesToCheck ? "guard passed"
                                                                           : "checking");
    }
  }

  void CutSubstage(size_t k, std::chrono::steady_clock::time_point& t) {
    if (!time_) {
      return;
    }
    const auto now = std::chrono::steady_clock::now();
    sub_ns_[k] += uint64_t(std::chrono::duration_cast<std::chrono::nanoseconds>(now - t).count());
    ++sub_n_[k];
    t = now;
  }

  void CmdBindPipeline(VkCommandBuffer c, VkPipelineBindPoint point, VkPipeline pipeline) {
    if (point != VK_PIPELINE_BIND_POINT_GRAPHICS || !deferred::PacketBindPipeline(c, pipeline))
      dfn_.vkCmdBindPipeline(c, point, pipeline);
  }
  void CmdBindDescriptorSets(VkCommandBuffer c, VkPipelineBindPoint point, VkPipelineLayout layout, uint32_t first,
                             uint32_t n, const VkDescriptorSet* sets, uint32_t nd, const uint32_t* offsets) {
    if (point != VK_PIPELINE_BIND_POINT_GRAPHICS || !deferred::PacketBindSets(c, layout, first, n, sets, nd, offsets))
      dfn_.vkCmdBindDescriptorSets(c, point, layout, first, n, sets, nd, offsets);
  }
  void CmdPushConstants(VkCommandBuffer c, VkPipelineLayout layout, VkShaderStageFlags stages, uint32_t offset,
                        uint32_t size, const void* data) {
    if (!deferred::PacketPush(c, layout, stages, offset, size, data))
      dfn_.vkCmdPushConstants(c, layout, stages, offset, size, data);
  }
  void CmdSetViewport(VkCommandBuffer c, uint32_t first, uint32_t n, const VkViewport* v) {
    if (first != 0 || n != 1 || !deferred::PacketViewport(c, *v)) dfn_.vkCmdSetViewport(c, first, n, v);
  }
  void CmdSetScissor(VkCommandBuffer c, uint32_t first, uint32_t n, const VkRect2D* r) {
    if (first != 0 || n != 1 || !deferred::PacketScissor(c, *r)) dfn_.vkCmdSetScissor(c, first, n, r);
  }
  void CmdSetBlendConstants(VkCommandBuffer c, const float k[4]) {
    if (!deferred::PacketBlend(c, k)) dfn_.vkCmdSetBlendConstants(c, k);
  }
  void CmdSetDepthBias(VkCommandBuffer c, float constant, float clamp, float slope) {
    if (!deferred::PacketBias(c, constant, clamp, slope)) dfn_.vkCmdSetDepthBias(c, constant, clamp, slope);
  }
  void CmdStencil(VkCommandBuffer c, uint32_t front, uint32_t back) {
    if (deferred::PacketStencil(c, front, back)) return;
    dfn_.vkCmdSetStencilReference(c, VK_STENCIL_FACE_FRONT_BIT, front & 0xFF);
    dfn_.vkCmdSetStencilReference(c, VK_STENCIL_FACE_BACK_BIT, back & 0xFF);
    dfn_.vkCmdSetStencilCompareMask(c, VK_STENCIL_FACE_FRONT_BIT, (front >> 8) & 0xFF);
    dfn_.vkCmdSetStencilCompareMask(c, VK_STENCIL_FACE_BACK_BIT, (back >> 8) & 0xFF);
    dfn_.vkCmdSetStencilWriteMask(c, VK_STENCIL_FACE_FRONT_BIT, (front >> 16) & 0xFF);
    dfn_.vkCmdSetStencilWriteMask(c, VK_STENCIL_FACE_BACK_BIT, (back >> 16) & 0xFF);
  }
  void CmdBindVertexBuffers(VkCommandBuffer c, uint32_t first, uint32_t n, const VkBuffer* buffers,
                            const VkDeviceSize* offsets) {
    if (!deferred::PacketVertexBuffers(c, first, n, buffers, offsets))
      dfn_.vkCmdBindVertexBuffers(c, first, n, buffers, offsets);
  }
  void CmdBindIndexBuffer(VkCommandBuffer c, VkBuffer buffer, VkDeviceSize offset, VkIndexType type) {
    if (!deferred::PacketIndexBuffer(c, buffer, offset, type)) dfn_.vkCmdBindIndexBuffer(c, buffer, offset, type);
  }
  void CmdDrawIndexed(VkCommandBuffer c, uint32_t count, uint32_t instances, uint32_t first, int32_t vertex_offset,
                      uint32_t first_instance) {
    if (!deferred::PacketDrawIndexed(c, count, instances, first, vertex_offset, first_instance))
      dfn_.vkCmdDrawIndexed(c, count, instances, first, vertex_offset, first_instance);
  }
  void CmdDraw(VkCommandBuffer c, uint32_t count, uint32_t instances, uint32_t first, uint32_t first_instance) {
    if (!deferred::PacketDraw(c, count, instances, first, first_instance))
      dfn_.vkCmdDraw(c, count, instances, first, first_instance);
  }

  void Stage(size_t stage, std::chrono::steady_clock::time_point& mark) {
    if (!time_) {
      return;
    }
    const auto now = std::chrono::steady_clock::now();
    stages_ns_[stage] += uint64_t(
        std::chrono::duration_cast<std::chrono::nanoseconds>(now - mark).count());
    mark = now;
  }

  void NoteVerticesRepeated(uint64_t address, uint32_t bytes, uint32_t order,
                               const uint8_t* data) {
    const auto before = std::chrono::steady_clock::now();
    const uint64_t fingerprint = XXH3_64bits(data, bytes);
    const uint64_t key =
        XXH3_64bits_withSeed(&address, sizeof(address), (uint64_t(bytes) << 2) | order);
    if (vertices_seen_.size() > 200000) {
      vertices_seen_.clear();
    }
    VerticesSeen& seen = vertices_seen_[key];
    if (seen.fingerprint == fingerprint && seen.frame == frame_) {
      bytes_repeated_frame_ += bytes;
    } else if (seen.fingerprint == fingerprint && seen.frame != UINT64_MAX &&
               seen.frame < frame_) {
      bytes_equal_previous_ += bytes;
    }
    seen.frame = frame_;
    seen.fingerprint = fingerprint;
    bytes_recorded_ += bytes;
    if (before - repeated_report_ >= std::chrono::seconds(10)) {
      repeated_report_ = before;
      REXLOG_INFO("[native] ME repeated vertices (10 s): {:.1f} MB seen; same range and contents within the "
                  "frame {:.1f} MB ({:.0f} %), same as in an earlier frame {:.1f} MB ({:.0f} %), "
                  "{} ranges remembered",
                  double(bytes_recorded_) / 1048576.0, double(bytes_repeated_frame_) / 1048576.0,
                  100.0 * double(bytes_repeated_frame_) / double(std::max<uint64_t>(1, bytes_recorded_)),
                  double(bytes_equal_previous_) / 1048576.0,
                  100.0 * double(bytes_equal_previous_) / double(std::max<uint64_t>(1, bytes_recorded_)),
                  vertices_seen_.size());
      bytes_recorded_ = bytes_repeated_frame_ = bytes_equal_previous_ = 0;
    }
    ns_hash_vertices_ += uint64_t(std::chrono::duration_cast<std::chrono::nanoseconds>(
                                      std::chrono::steady_clock::now() - before)
                                      .count());
  }

  void NotifyGraphicsExternalState() override {
    pipeline_bound_ = VK_NULL_HANDLE;
    eds_valid_ = false;
    bound_valid_key_ = false;
    sets_bound_ = false;
    ubo_bound_ = false;
    recorded_state_ = false;
    recorded_bindings_ = 0;
    stencil_recorded_valid_ = false;
    indices_type_recorded_ = VK_INDEX_TYPE_MAX_ENUM;
  }

  void RaiseUtilHeight(uint32_t pitch, uint32_t rows) override {
    if (!area_util_) return;
    const uint32_t rounded = (rows + 63u) & ~63u;
    uint32_t& current = UtilHeightFor(pitch);
    if (rounded > current) {
      current = rounded;
      FinishPass();
    }
  }

  void FinishPass() override {
    if (active_pass_) {
      if (pending_sky_) {
        EmitPostponedSky(pass_commands_, kSkyPerPassEnd);
      }
      const auto before_end = std::chrono::steady_clock::now();
      dfn_.vkCmdEndRenderPass(pass_commands_);
      if (stats_pass_ != UINT32_MAX) {
        context_->FinishStats(stats_pass_);
        stats_pass_ = UINT32_MAX;
      }
      ns_render_pass_ += uint64_t(std::chrono::duration_cast<std::chrono::nanoseconds>(
          std::chrono::steady_clock::now() - before_end).count());
      const uint32_t closed_category = category_pass_;
      active_pass_ = false;
      if (pending_sky_) {
        pending_sky_ = false;
        ++lost_sky_;
      }
      if (closed_category == kGpuShadows && !sent_after_shadows_ && context_ &&
          REXCVAR_GET(masseffect_native_send_after_shadows)) {
        sent_after_shadows_ = true;
        context_->SendAndWait();
      }
    }
  }

  void BeforeSend() override {
    WaitUploads();
    FinishPass();
    CollectBindings(true);
    if (used_upload_ && !coherent_upload_) {
      rex::ui::vulkan::util::FlushMappedMemoryRange(vulkan_device_, upload_memory_, upload_type_, 0,
                                                    upload_real_size_, used_upload_);
    }
    if (persist_dirty_hi_ > persist_dirty_lo_) {
      if (!persist_coherent_) {
        rex::ui::vulkan::util::FlushMappedMemoryRange(vulkan_device_, persist_memory_, persist_type_, persist_dirty_lo_,
                                                      persist_real_size_, persist_dirty_hi_ - persist_dirty_lo_);
      }
      persist_dirty_lo_ = UINT64_MAX;
      persist_dirty_hi_ = 0;
    }
    if (shared_separate_ && shared_used_ && !shared_coherent_) {
      rex::ui::vulkan::util::FlushMappedMemoryRange(vulkan_device_, shared_memory_, shared_type_, 0,
                                                    shared_real_size_, shared_used_);
    }
  }

  void UseSlot(uint32_t slot) override {
    WaitUploads();
    ReportCopies();
    ReportCacheFetch();
    CheckBindingsOnChangeOfBuffer();
    const BufferUpload& s = uploads_[slot % uploads_.size()];
    upload_ = s.buffer;
    upload_memory_ = s.memory;
    upload_real_size_ = s.real_size;
    upload_data_ = s.data;
    upload_address_ = s.address;
    slot_current_ = uint32_t(slot % uploads_.size());
    used_upload_ = 0;
    if (shared_separate_) {
      const BufferUpload& c = shared_bufs_[slot_current_];
      shared_data_ = c.data;
      shared_memory_ = c.memory;
      shared_real_size_ = c.real_size;
      shared_used_ = 0;
    }
    ++epoch_upload_;
    ++frame_;
    CloseFrameOfTheGuardOfTheSky();
    dedupe_.NewFrame(frame_);
    contain_.NewFrame(frame_);
    if (persist_ready_ && persist_.NewFrame(frame_)) {
      contain_arena_.Forget();
      REXLOG_INFO("[native] persistent vertices: the arena is full ({} MB); every block is given up and it starts over{}",
                  persist_.arena_bytes() >> 20,
                  persist_.stopped() ? ". It filled three times in a row: off for the session (raise "
                                       "banjo_ring_vertex_persistent_mb)" : "");
    }
    ReportContainment();
    ReportPersistent();
    sent_after_shadows_ = false;
    diag_vertices_repeated_ = REXCVAR_GET(masseffect_native_diag_vertices_repeated);
    dedupe_active_ = REXCVAR_GET(masseffect_native_dedupe_vertices);
    memexport_on_ = REXCVAR_GET(banjo_native_memexport);
    vertices_base_zero_ = REXCVAR_GET(masseffect_native_vertices_base_zero) && !vertices_base_off_zero_;
    base_zero_r0_ = banjo::EnhancementActive(banjo::EnhancementGroup::kCpu, REXCVAR_GET(banjo_vertices_base_zero_r0));
    if (!gpu_round_.read) {
      gpu_round_.read = true;
      const auto on = [](bool key) { return banjo::EnhancementActive(banjo::EnhancementGroup::kNonCpu, key); };
      gpu_round_.blend_skip = on(REXCVAR_GET(banjo_gpu_blend_skip));
      gpu_round_.structured_cf = on(REXCVAR_GET(banjo_gpu_structured_cf));
      gpu_round_.early_alpha = on(REXCVAR_GET(banjo_gpu_early_alpha));
      gpu_round_.texcoords_unswapped = on(REXCVAR_GET(banjo_gpu_texcoords_unswapped));
      gpu_round_.no_texture_signs = on(REXCVAR_GET(banjo_gpu_no_texture_signs));
      gpu_round_.signs_per_slot = on(REXCVAR_GET(banjo_gpu_texture_signs_per_slot));
      gpu_round_.vfetch_block = on(REXCVAR_GET(banjo_gpu_vfetch_block));
      gpu_round_.branchless_select = on(REXCVAR_GET(banjo_gpu_branchless_select));
      gpu_round_.pred_select = on(REXCVAR_GET(banjo_gpu_pred_select));
      gpu_round_.pred_select_ps = on(REXCVAR_GET(banjo_gpu_pred_select_ps));
      gpu_round_.clamp_cbuf = on(REXCVAR_GET(banjo_gpu_clamp_cbuf));
      gpu_round_.sign_mask_skip = on(REXCVAR_GET(banjo_gpu_sign_mask_skip));
      gpu_round_.outputs_unwritten = on(REXCVAR_GET(banjo_gpu_vs_outputs_unwritten));
      gpu_round_.bone_padding = on(REXCVAR_GET(banjo_gpu_bone_padding));
      gpu_round_.robustness_off = on(REXCVAR_GET(banjo_gpu_robustness_off));
      gpu_round_.literals_cbuf = on(REXCVAR_GET(banjo_gpu_literals_cbuf));
      gpu_round_.bool_spec = on(REXCVAR_GET(banjo_gpu_bool_spec));
      gpu_round_.bool_async = REXCVAR_GET(banjo_gpu_bool_spec_async);
      gpu_round_.bool_direct = on(REXCVAR_GET(banjo_gpu_bool_spec_direct));
      gpu_round_.identity_remap = on(REXCVAR_GET(banjo_gpu_identity_remap));
      gpu_round_.index_base_held = on(REXCVAR_GET(banjo_gpu_index_base_held));
      gpu_round_.verify = REXCVAR_GET(banjo_cpu_verify);
    }
    if (!push_once_read_) {
      tfetch_filters_ =
          banjo::EnhancementActive(banjo::EnhancementGroup::kNonCpu, REXCVAR_GET(banjo_native_tfetch_filters));
      push_once_read_ = true;
      push_once_ = banjo::EnhancementActive(banjo::EnhancementGroup::kNonCpu, REXCVAR_GET(banjo_gpu_push_once));
    }
    diag_stats_draw_ = REXCVAR_GET(masseffect_native_stats_per_draw_s) > 0;
    area_util_ = REXCVAR_GET(masseffect_native_pass_area_util);
    framing_cache_ = REXCVAR_GET(masseffect_native_framing_cache) && !framing_cache_off_;
    util_height_memo_active_ = REXCVAR_GET(masseffect_native_util_height_memo) && !util_height_memo_off_;
    key_fast_pass_ = REXCVAR_GET(masseffect_native_key_fast_pass) && !key_fast_off_pass_;
    cvars_per_frame_ = REXCVAR_GET(masseffect_native_cvars_per_frame);
    ps_alpha_only_frame_ = PsAlphaOnly();
    no_ps_no_color_frame_ = NoPsNoColor();
    no_vegetation_ = REXCVAR_GET(masseffect_shadows_no_vegetation);
    pipelines_direct_ = REXCVAR_GET(masseffect_native_pipelines_direct) && !pipelines_direct_off_;
    canonical_key_ = REXCVAR_GET(masseffect_native_canonical_key) && !canonical_off_key_;
    {
      const bool new_value = REXCVAR_GET(masseffect_native_pipeline_between_passes);
      if (new_value != pipeline_between_passes_ || !pipeline_between_recorded_passes_) {
        pipeline_between_passes_ = new_value;
        pipeline_between_recorded_passes_ = true;
        REXLOG_INFO("[native] C6 pipeline at pass start: {} (frame {})",
                    new_value ? "the binding is KEPT (dynamic state phase 0b)" : "rebound, as before",
                    frame_);
      }
    }
    {
      uint32_t mode = 0;
      if (eds12_available_ && !eds_off_ && REXCVAR_GET(masseffect_native_dynamic_state)) {
        mode |= kEds12;
      }
      if (eds3_available_ && !eds_off_ && REXCVAR_GET(masseffect_native_dynamic_state3)) {
        mode |= kEds3;
      }
      if (mode != eds_mode_ || !eds_recorded_mode_) {
        eds_recorded_mode_ = true;
        REXLOG_INFO("[native] C6 dynamic state: {} (frame {})", NameEdsMode(mode), frame_);
      }
      eds_mode_ = mode;
    }
    {
      const bool new_value = REXCVAR_GET(masseffect_native_pcf_cheap);
      if (new_value != pcf_cheap_) {
        pcf_cheap_ = new_value;
        REXLOG_INFO("[native] C2 shadow map sampling: {}",
                    new_value ? "single texel (cheap PCF)" : "3x3 half-texel pattern");
      }
    }
    {
      const int32_t pending = std::clamp(int32_t(REXCVAR_GET(masseffect_native_shadows_pending_bias)), 0, 100);
      if (pending != shadows_pending_bias_ || !shadows_recorded_bias_) {
        shadows_pending_bias_ = pending;
        shadows_recorded_bias_ = true;
        REXLOG_INFO("[native] C4 shadow map depth bias: slope {:.1f}{}",
                    double(pending) * 0.1, pending ? "" : " (off, as before)");
      }
    }
    {
      const bool new_value = true;
      if (new_value != inv_tex_size_) {
        inv_tex_size_ = new_value;
        REXLOG_INFO("[native] C2 texture size: {}",
                    new_value ? "by constant" : "asked from the texture");
      }
    }
    {
      const bool new_value = REXCVAR_GET(masseffect_native_z_early);
      if (new_value != z_early_ || !alternation_z_recorded_) {
        z_early_ = new_value;
        alternation_z_recorded_ = true;
        REXLOG_INFO("[native] C6 depth test: {} (frame {})",
                    new_value ? "BEFORE shading where Z is not written (early Z)"
                          : "after shading, as before",
                    frame_);
      }
    }
    skip_invisibles_ = REXCVAR_GET(masseffect_native_skip_invisibles);
    indices_cache_active_ = REXCVAR_GET(masseffect_native_indices_cache);
    {
      const bool new_value = REXCVAR_GET(masseffect_native_postponed_sky);
      if (new_value != postponed_sky_ || !recorded_sky_) {
        postponed_sky_ = new_value;
        recorded_sky_ = true;
        REXLOG_INFO("[native] C6 sky: {} (frame {})",
                    new_value ? "DEFERRED until after the pass's opaque draws"
                          : "in its original place (first, over the empty Z)",
                    frame_);
      }
    }
    ReportZEarly();
    ReportPipelinesDirect();
    ReportMinutiae();
    ReportBaseZero();
    ControlSet4();
    ReportSet4();
    ControlDrawNvk();
    ReportDrawNvk();
    ReportCanonicalKey();
    ReportPipelineBetweenPasses();
    ReportDynamicState();
    ReportBindings();
    ReportReuse();
    NoteGpuFree();
    EvictTexturesIfDoesMissing();
    pool_textures_.PerFrame(frame_);
    if (frame_ % 1800 == 900) NoteMemoryOfTheGpu();
    ++sends_;
    if (use_ubo_) {
      ++sends_ubo_;
    }
    if (const uint32_t compiled = prewarmed_compiled_.load(std::memory_order_relaxed);
        compiled != prewarmed_counted_) {
      pipelines_no_save_ += compiled - prewarmed_counted_;
      prewarmed_counted_ = compiled;
    }
    const auto since_save = std::chrono::steady_clock::now() - cache_saved_;
    if (pipelines_no_save_ &&
        ((pipelines_no_save_ >= 32 && since_save >= std::chrono::seconds(20)) ||
         since_save >= std::chrono::seconds(45))) {
      SaveCachePipelines();
    }
  }

  void InvalidateTextures() override { ++generation_textures_; }

  uint64_t generation_selective_ = 0;
  std::vector<uint16_t> fetch_live_;
  uint64_t live_seen_ = 0, live_generation_ = 1;
  void LiveSync() {
    if (live_seen_ == generation_textures_) return;
    live_seen_ = generation_textures_;
    ++live_generation_;
    fetch_live_.clear();
  }
  void LiveRebuild() {
    ++live_generation_;
    fetch_live_.clear();
    for (size_t i = 0; i < cache_fetch_.size(); ++i) {
      CacheSampler& e = cache_fetch_[i];
      if (e.frame == UINT64_MAX || e.generation != generation_textures_) continue;
      e.live = live_generation_;
      fetch_live_.push_back(uint16_t(i));
    }
  }
  uint64_t range_invalidations_ = 0, range_cleared_ = 0, range_checked_ = 0, range_differences_ = 0;
  bool range_failed_ = false;
  static bool FetchTouches(const uint32_t* f, uint64_t a0, uint64_t a1) {
    if ((f[0] & 0x3) != uint32_t(xenos::FetchConstantType::kTexture)) return false;
    const uint32_t dimension = (f[5] >> 9) & 0x3;
    uint64_t w, h, d;
    if (dimension == 0) {
      w = (f[2] & 0xFFFFFF) + 1, h = 1, d = 1;
    } else if (dimension == 1) {
      w = (f[2] & 0x1FFF) + 1, h = ((f[2] >> 13) & 0x1FFF) + 1, d = ((f[2] >> 26) & 0x3F) + 1;
    } else if (dimension == 2) {
      w = (f[2] & 0x7FF) + 1, h = ((f[2] >> 11) & 0x7FF) + 1, d = (((f[2] >> 22) & 0x3FF) + 4) & ~3ull;
    } else {
      w = (f[2] & 0x1FFF) + 1, h = ((f[2] >> 13) & 0x1FFF) + 1, d = 6;
    }
    const uint64_t pitch = uint64_t((f[0] >> 22) & 0x1FF) * 32;
    const uint64_t size = std::max<uint64_t>((w + 31) & ~31ull, pitch) * ((h + 31) & ~31ull) * d * 16;
    const uint64_t base = f[1] & 0x1FFFF000u, mip = f[5] & 0x1FFFF000u;
    return (base < a1 && a0 < base + size) || (mip && mip < a1 && a0 < mip + size);
  }
  void InvalidateTexturesAt(uint32_t address, uint64_t bytes) override {
    static const bool key =
        banjo::EnhancementActive(banjo::EnhancementGroup::kCpu, REXCVAR_GET(banjo_ring_texture_invalidate_range));
    if (!key || range_failed_ || !::me::native::AbOn(24)) {
      ++generation_textures_;
      return;
    }
    ++generation_selective_;
    ++range_invalidations_;
    const uint64_t a0 = address & 0x1FFFFFFFu, a1 = a0 + bytes;
    const auto clear = [&](CacheSampler& e) {
      if (e.frame == UINT64_MAX || e.generation != generation_textures_) return;
      if (FetchTouches(e.fetch.data(), a0, a1)) {
        e.generation = UINT64_MAX;
        ++range_cleared_;
      }
    };
    for (CacheSampler& e : cache_samplers_) clear(e);
    LiveSync();
    for (const uint16_t i : fetch_live_) clear(cache_fetch_[i]);
  }

  void InvalidateImages(VkImage a, VkImage b) override {
    std::array<std::pair<uint32_t, uint32_t>, 64> slots{};
    size_t n = 0;
    for (VkImage image : {a, b}) {
      if (image == VK_NULL_HANDLE || (image == b && a == b)) {
        continue;
      }
      const auto it = views_per_image_.find(image);
      if (it == views_per_image_.end()) {
        continue;
      }
      for (uint64_t key : it->second) {
        const auto v = views_.find(key);
        if (v != views_.end() && v->second.image == image && n < slots.size()) {
          slots[n++] = {v->second.heap, v->second.slot};
        }
      }
    }
    if (!n) {
      return;
    }
    const auto affected = [&](const CacheSampler& c) {
      for (size_t i = 0; i < n; ++i) {
        if (slots[i].first == c.heap && slots[i].second == c.slot) {
          return true;
        }
      }
      return false;
    };
    for (CacheSampler& c : cache_samplers_) {
      if (affected(c)) {
        c.frame = UINT64_MAX;
        c.valid_until = 0;
      }
    }
    for (CacheSampler& c : cache_fetch_) {
      if (affected(c)) {
        c.frame = UINT64_MAX;
        c.valid_until = 0;
      }
    }
  }

  uint64_t Drawn() const override { return drawn_; }

  static constexpr uint64_t kFramesNoUsageForDrop = 120;
  void NoteMemoryOfTheGpu() {
    const auto* instance = vulkan_device_->vulkan_instance();
    if (!instance) {
      return;
    }
    const auto& ifn = instance->functions();
    const VkPhysicalDevice physical = vulkan_device_->physical_device();
    const bool has_budget = vulkan_device_->extensions().ext_EXT_memory_budget &&
                                 ifn.vkGetPhysicalDeviceMemoryProperties2 != nullptr;
    VkPhysicalDeviceMemoryBudgetPropertiesEXT budget{};
    budget.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MEMORY_BUDGET_PROPERTIES_EXT;
    VkPhysicalDeviceMemoryProperties2 properties2{};
    properties2.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MEMORY_PROPERTIES_2;
    properties2.pNext = has_budget ? &budget : nullptr;
    if (has_budget) {
      ifn.vkGetPhysicalDeviceMemoryProperties2(physical, &properties2);
    } else {
      ifn.vkGetPhysicalDeviceMemoryProperties(physical, &properties2.memoryProperties);
    }
    const auto& mp = properties2.memoryProperties;
    std::string text;
    for (uint32_t i = 0; i < mp.memoryHeapCount; ++i) {
      if (!text.empty()) {
        text += " | ";
      }
      const bool local = (mp.memoryHeaps[i].flags & VK_MEMORY_HEAP_DEVICE_LOCAL_BIT) != 0;
      if (has_budget) {
        text += fmt::format("heap {}{}: {} MB used of {} MB budgeted (size {} MB)", i,
                             local ? " (GPU)" : "", budget.heapUsage[i] >> 20,
                             budget.heapBudget[i] >> 20, mp.memoryHeaps[i].size >> 20);
      } else {
        text += fmt::format("monton {}{}: {} MB", i, local ? " (GPU)" : "",
                             mp.memoryHeaps[i].size >> 20);
      }
    }
    REXLOG_INFO("[native] C3 GPU memory: {}{}; the texture cache holds {} MB of {} MB", text,
                has_budget ? "" : " (no VK_EXT_memory_budget: sizes only)", bytes_textures_ >> 20,
                textures_mb_max_);
    if (pool_textures_.Active()) {
      REXLOG_INFO("[native] C3 {}", pool_textures_.Summary());
    }
  }

  static constexpr uint32_t kDropPerFrame = 4;

  void NoteGpuFree() {
    static const int32_t reserve = REXCVAR_GET(banjo_native_textures_reserve_mb);
    if (reserve <= 0 || (frame_ & 31) != 0) return;
    const auto* instance = vulkan_device_->vulkan_instance();
    if (!instance || !vulkan_device_->extensions().ext_EXT_memory_budget ||
        instance->functions().vkGetPhysicalDeviceMemoryProperties2 == nullptr) {
      gpu_free_mb_ = -1;
      return;
    }
    VkPhysicalDeviceMemoryBudgetPropertiesEXT budget{};
    budget.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MEMORY_BUDGET_PROPERTIES_EXT;
    VkPhysicalDeviceMemoryProperties2 properties2{};
    properties2.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MEMORY_PROPERTIES_2;
    properties2.pNext = &budget;
    instance->functions().vkGetPhysicalDeviceMemoryProperties2(vulkan_device_->physical_device(), &properties2);
    int64_t least = -1;
    for (uint32_t i = 0; i < properties2.memoryProperties.memoryHeapCount; ++i) {
      if (!(properties2.memoryProperties.memoryHeaps[i].flags & VK_MEMORY_HEAP_DEVICE_LOCAL_BIT) ||
          budget.heapBudget[i] == 0) {
        continue;
      }
      const int64_t free_mb = budget.heapBudget[i] > budget.heapUsage[i]
                                  ? int64_t((budget.heapBudget[i] - budget.heapUsage[i]) >> 20) : 0;
      if (least < 0 || free_mb < least) least = free_mb;
    }
    gpu_free_mb_ = int32_t(std::min<int64_t>(least, INT32_MAX));
  }

  void EvictTexturesIfDoesMissing() {
    const uint64_t limit = uint64_t(std::max(textures_mb_max_, 0)) << 20;
    if (!limit) {
      return;
    }
    static const int32_t reserve = REXCVAR_GET(banjo_native_textures_reserve_mb);
    const bool short_of_memory = reserve > 0 && gpu_free_mb_ >= 0 && gpu_free_mb_ < reserve;
    if (short_of_memory && frame_ >= warning_reserve_ + 600) {
      warning_reserve_ = frame_;
      REXLOG_INFO("[native] C3: {} MB of the GPU memory budget left (banjo_native_textures_reserve_mb = {}): cold "
                  "textures are evicted; the texture cache holds {} MB of {} MB in {} textures",
                  gpu_free_mb_, reserve, bytes_textures_ >> 20, textures_mb_max_, textures_.size());
    }
    if (bytes_textures_ > limit / 4 * 3 || short_of_memory) {
      DropSomeColdFew();
    }
    if (short_of_memory && gpu_free_mb_ < reserve / 2 && frame_ >= attempt_eviction_ + 60) {
      attempt_eviction_ = frame_;
      const uint64_t missing = uint64_t(reserve - gpu_free_mb_) << 20;
      DropTextures(bytes_textures_ > missing ? bytes_textures_ - missing : 0, kFramesNoUsageForDrop,
                   "little GPU memory left");
    }
    if (bytes_textures_ > limit && frame_ >= attempt_eviction_ + 60) {
      attempt_eviction_ = frame_;
      DropTextures(limit / 4 * 3, kFramesNoUsageForDrop, "above the limit");
    }
  }

  void DropSomeColdFew() {
    std::array<std::pair<uint64_t, uint64_t>, kDropPerFrame> chosen{};
    uint32_t how_many = 0;
    for (const auto& [key, texture] : textures_) {
      if (texture.image.image == VK_NULL_HANDLE || texture.needs_upload || texture.in_flight ||
          texture.frame == UINT64_MAX ||
          texture.frame + kFramesNoUsageForDrop >= frame_) {
        continue;
      }
      if (how_many < kDropPerFrame) {
        chosen[how_many++] = {texture.frame, key};
        continue;
      }
      uint32_t worst = 0;
      for (uint32_t i = 1; i < how_many; ++i) {
        if (chosen[i].first > chosen[worst].first) {
          worst = i;
        }
      }
      if (texture.frame < chosen[worst].first) {
        chosen[worst] = {texture.frame, key};
      }
    }
    if (how_many == 0) {
      return;
    }
    std::unordered_set<VkImage> images;
    for (uint32_t i = 0; i < how_many; ++i) {
      auto it = textures_.find(chosen[i].second);
      if (it == textures_.end()) {
        continue;
      }
      images.insert(it->second.image.image);
      bytes_textures_ -= std::min(bytes_textures_, it->second.bytes);
    }
    DropImages(images);
    released_textures_ += images.size();
    released_little_to_little_ += images.size();
    if (frame_ >= warning_trickle_ + 600) {
      warning_trickle_ = frame_;
      REXLOG_INFO("[native] C3: texture cache near the limit: cold textures dripping out ({} in total); "
                  "{} textures and {} MB of {} MB remain",
                  released_little_to_little_, textures_.size(), bytes_textures_ >> 20, textures_mb_max_);
    }
  }

  bool DropTexturesPerMissingOfMemory() override {
    if (context_) context_->GpuMemoryIsShort();
    if (textures_.empty() || bytes_textures_ == 0 || releasing_per_missing_of_memory_) {
      return false;
    }
    releasing_per_missing_of_memory_ = true;
    bool something = false;
    if (context_ && context_->WaitGpuOfTheAll()) {
      something = DropTextures(bytes_textures_ / 2, 0, "OUT OF GPU MEMORY") > 0;
    }
    releasing_per_missing_of_memory_ = false;
    return something;
  }

  void DropImages(const std::unordered_set<VkImage>& images) {
    ++generation_textures_;
    for (auto it = views_.begin(); it != views_.end();) {
      if (!images.count(it->second.image)) {
        ++it;
        continue;
      }
      WriteImage(it->second.heap, it->second.slot, empty_[it->second.heap].view);
      heaps_[it->second.heap].free.push_back(it->second.slot);
      dfn_.vkDestroyImageView(device_, it->second.view, nullptr);
      views_per_image_.erase(it->second.image);
      it = views_.erase(it);
    }
    for (auto it = textures_.begin(); it != textures_.end();) {
      if (!images.count(it->second.image.image)) {
        ++it;
        continue;
      }
      RemoveContentTexture(it->second, it->first);
      DestroyImage(it->second.image);
      it = textures_.erase(it);
    }
  }

  uint64_t DropTextures(uint64_t goal, uint64_t age_min, const char* reason) {
    std::vector<std::pair<uint64_t, uint64_t>> candidate;
    for (const auto& [key, texture] : textures_) {
      if (texture.image.image != VK_NULL_HANDLE && !texture.needs_upload && !texture.in_flight &&
          texture.frame != UINT64_MAX &&
          texture.frame + age_min < frame_) {
        candidate.emplace_back(texture.frame, key);
      }
    }
    std::sort(candidate.begin(), candidate.end());
    const uint64_t before = bytes_textures_;
    std::unordered_set<VkImage> images;
    for (const auto& [last, key] : candidate) {
      if (bytes_textures_ <= goal) {
        break;
      }
      auto it = textures_.find(key);
      images.insert(it->second.image.image);
      bytes_textures_ -= std::min(bytes_textures_, it->second.bytes);
    }
    if (images.empty()) {
      return 0;
    }
    DropImages(images);
    released_textures_ += images.size();
    REXLOG_INFO("[native] C3: texture cache {} ({} MB): {} dropped, unused for more than {} frames "
                "({} MB); {} textures and {} MB remain ({} released in total)",
                reason, before >> 20, images.size(), age_min,
                (before - bytes_textures_) >> 20, textures_.size(), bytes_textures_ >> 20, released_textures_);
    return before - bytes_textures_;
  }

  bool ClearDepthInPass(VkCommandBuffer commands, const ImageNative& image,
                               float depth, uint32_t stencil,
                               const VkRect2D* area = nullptr) override {
    if (commands == VK_NULL_HANDLE || image.view == VK_NULL_HANDLE || !image.width ||
        !image.height || !me::native::IsSingleSample(uint32_t(image.sample_count))) {
      return false;
    }
    if (area && (!area->extent.width || !area->extent.height || area->offset.x < 0 ||
        area->offset.y < 0 || uint32_t(area->offset.x) + area->extent.width > image.width ||
        uint32_t(area->offset.y) + area->extent.height > image.height)) return false;
    FinishPass();
    uint32_t formats[5] = {0, 0, 0, 0, uint32_t(image.format)};
    const VkRenderPass pass = PassFor(formats, kLoadClear);
    if (pass == VK_NULL_HANDLE) {
      return false;
    }
    std::array<VkImageView, 5> views{};
    views[4] = image.view;
    const VkFramebuffer framebuffer = FramebufferFor(pass, views, image.width, image.height);
    if (framebuffer == VK_NULL_HANDLE) {
      return false;
    }
    VkClearValue clear{};
    clear.depthStencil = {depth, stencil};
    VkRenderPassBeginInfo start{};
    start.sType = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO;
    start.renderPass = pass;
    start.framebuffer = framebuffer;
    start.renderArea = area ? *area : VkRect2D{{0, 0}, {image.width, image.height}};
    start.clearValueCount = 1;
    start.pClearValues = &clear;
    dfn_.vkCmdBeginRenderPass(commands, &start, VK_SUBPASS_CONTENTS_INLINE);
    dfn_.vkCmdEndRenderPass(commands);
    return true;
  }

  bool ClearStencilInPass(VkCommandBuffer commands, const ImageNative& image,
                           uint32_t stencil, const VkRect2D& area) override {
    if (commands == VK_NULL_HANDLE || image.image == VK_NULL_HANDLE ||
        image.view == VK_NULL_HANDLE || !image.width || !image.height ||
        !area.extent.width || !area.extent.height || area.offset.x < 0 ||
        area.offset.y < 0 || stencil > 255u || !context_ ||
        !me::native::IsSingleSample(uint32_t(image.sample_count)) ||
        (image.format != VK_FORMAT_D16_UNORM_S8_UINT &&
         image.format != VK_FORMAT_D24_UNORM_S8_UINT &&
         image.format != VK_FORMAT_D32_SFLOAT_S8_UINT)) return false;
    const uint32_t x = uint32_t(area.offset.x), y = uint32_t(area.offset.y);
    if (x >= image.width || y >= image.height ||
        area.extent.width > image.width - x ||
        area.extent.height > image.height - y) return false;
    const uint64_t generation = context_->GenerationCommands();
    FinishPass();
    if (context_->GenerationCommands() != generation ||
        context_->CommandsWork() != commands) return false;
    const uint32_t formats[5] = {0, 0, 0, 0, uint32_t(image.format)};
    const VkRenderPass pass = PassFor(formats, kLoadRead);
    if (pass == VK_NULL_HANDLE) return false;
    std::array<VkImageView, 5> views{};
    views[4] = image.view;
    const VkFramebuffer framebuffer = FramebufferFor(pass, views, image.width, image.height);
    if (framebuffer == VK_NULL_HANDLE) return false;
    VkRenderPassBeginInfo start{VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO};
    start.renderPass = pass;
    start.framebuffer = framebuffer;
    start.renderArea = area;
    dfn_.vkCmdBeginRenderPass(commands, &start, VK_SUBPASS_CONTENTS_INLINE);
    VkClearAttachment clear{};
    clear.aspectMask = VK_IMAGE_ASPECT_STENCIL_BIT;
    clear.clearValue.depthStencil.stencil = stencil;
    const VkClearRect rect{area, 0, 1};
    dfn_.vkCmdClearAttachments(commands, 1, &clear, 1, &rect);
    dfn_.vkCmdEndRenderPass(commands);
    NotifyGraphicsExternalState();
    return true;
  }

  bool ClearOnlyDepthInPass(VkCommandBuffer commands, const ImageNative& image,
                                   float depth, const VkRect2D& area) override {
    if (commands == VK_NULL_HANDLE || image.image == VK_NULL_HANDLE ||
        image.view == VK_NULL_HANDLE || !image.width || !image.height ||
        !area.extent.width || !area.extent.height || area.offset.x < 0 ||
        area.offset.y < 0 || !(depth >= 0.0f && depth <= 1.0f) || !context_ ||
        !me::native::IsSingleSample(uint32_t(image.sample_count)) ||
        (image.format != VK_FORMAT_D16_UNORM_S8_UINT &&
         image.format != VK_FORMAT_D24_UNORM_S8_UINT &&
         image.format != VK_FORMAT_D32_SFLOAT_S8_UINT)) return false;
    const uint32_t x = uint32_t(area.offset.x), y = uint32_t(area.offset.y);
    if (x >= image.width || y >= image.height ||
        area.extent.width > image.width - x ||
        area.extent.height > image.height - y) return false;
    const uint64_t generation = context_->GenerationCommands();
    FinishPass();
    if (context_->GenerationCommands() != generation ||
        context_->CommandsWork() != commands) return false;
    const uint32_t formats[5] = {0, 0, 0, 0, uint32_t(image.format)};
    const VkRenderPass pass = PassFor(formats, kLoadRead);
    if (pass == VK_NULL_HANDLE) return false;
    std::array<VkImageView, 5> views{};
    views[4] = image.view;
    const VkFramebuffer framebuffer = FramebufferFor(pass, views, image.width, image.height);
    if (framebuffer == VK_NULL_HANDLE) return false;
    VkRenderPassBeginInfo start{VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO};
    start.renderPass = pass;
    start.framebuffer = framebuffer;
    start.renderArea = area;
    dfn_.vkCmdBeginRenderPass(commands, &start, VK_SUBPASS_CONTENTS_INLINE);
    VkClearAttachment clear{};
    clear.aspectMask = VK_IMAGE_ASPECT_DEPTH_BIT;
    clear.clearValue.depthStencil.depth = depth;
    const VkClearRect rect{area, 0, 1};
    dfn_.vkCmdClearAttachments(commands, 1, &clear, 1, &rect);
    dfn_.vkCmdEndRenderPass(commands);
    NotifyGraphicsExternalState();
    return true;
  }

  bool ClearRectsInPass(VkCommandBuffer commands, const ImageNative& image, VkImageAspectFlags aspects,
                        const VkClearValue& value, const VkRect2D* rects, uint32_t count) override {
    const bool color = (aspects & VK_IMAGE_ASPECT_COLOR_BIT) != 0;
    if (commands == VK_NULL_HANDLE || image.image == VK_NULL_HANDLE || image.view == VK_NULL_HANDLE ||
        !image.width || !image.height || !count || !rects || !context_ || !aspects ||
        !me::native::IsSingleSample(uint32_t(image.sample_count)) ||
        (color && aspects != VK_IMAGE_ASPECT_COLOR_BIT))
      return false;
    if (!color && (image.format != VK_FORMAT_D16_UNORM_S8_UINT && image.format != VK_FORMAT_D24_UNORM_S8_UINT &&
                   image.format != VK_FORMAT_D32_SFLOAT_S8_UINT))
      return false;
    uint32_t x0 = UINT32_MAX, y0 = UINT32_MAX, x1 = 0, y1 = 0;
    for (uint32_t i = 0; i < count; ++i) {
      const VkRect2D& r = rects[i];
      if (!r.extent.width || !r.extent.height || r.offset.x < 0 || r.offset.y < 0) return false;
      const uint32_t x = uint32_t(r.offset.x), y = uint32_t(r.offset.y);
      if (x >= image.width || y >= image.height || r.extent.width > image.width - x ||
          r.extent.height > image.height - y)
        return false;
      x0 = std::min(x0, x);
      y0 = std::min(y0, y);
      x1 = std::max(x1, x + r.extent.width);
      y1 = std::max(y1, y + r.extent.height);
    }
    const uint64_t generation = context_->GenerationCommands();
    FinishPass();
    if (context_->GenerationCommands() != generation || context_->CommandsWork() != commands) return false;
    uint32_t formats[5] = {0, 0, 0, 0, 0};
    formats[color ? 0 : 4] = uint32_t(image.format);
    const VkRenderPass pass = PassFor(formats, kLoadRead);
    if (pass == VK_NULL_HANDLE) return false;
    std::array<VkImageView, 5> views{};
    views[color ? 0 : 4] = image.view;
    const VkFramebuffer framebuffer = FramebufferFor(pass, views, image.width, image.height);
    if (framebuffer == VK_NULL_HANDLE) return false;
    clear_rects_.resize(count);
    for (uint32_t i = 0; i < count; ++i) clear_rects_[i] = {rects[i], 0, 1};
    VkRenderPassBeginInfo start{VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO};
    start.renderPass = pass;
    start.framebuffer = framebuffer;
    start.renderArea = {{int32_t(x0), int32_t(y0)}, {x1 - x0, y1 - y0}};
    dfn_.vkCmdBeginRenderPass(commands, &start, VK_SUBPASS_CONTENTS_INLINE);
    VkClearAttachment clear{};
    clear.aspectMask = aspects;
    clear.colorAttachment = 0;
    clear.clearValue = value;
    dfn_.vkCmdClearAttachments(commands, 1, &clear, count, clear_rects_.data());
    dfn_.vkCmdEndRenderPass(commands);
    NotifyGraphicsExternalState();
    return true;
  }
  std::vector<VkClearRect> clear_rects_;

  bool ClearColorInPass(VkCommandBuffer commands, const ImageNative& image, const VkClearColorValue& color,
                         const VkRect2D& area) override {
    if (commands == VK_NULL_HANDLE || image.view == VK_NULL_HANDLE || !area.extent.width || !area.extent.height ||
        !me::native::IsSingleSample(uint32_t(image.sample_count)) ||
        area.offset.x < 0 || area.offset.y < 0 || uint32_t(area.offset.x) + area.extent.width > image.width ||
        uint32_t(area.offset.y) + area.extent.height > image.height) {
      return false;
    }
    FinishPass();
    uint32_t formats[5] = {uint32_t(image.format), 0, 0, 0, 0};
    const VkRenderPass pass = PassFor(formats, kLoadClear);
    if (pass == VK_NULL_HANDLE) {
      return false;
    }
    std::array<VkImageView, 5> views{};
    views[0] = image.view;
    const VkFramebuffer framebuffer = FramebufferFor(pass, views, image.width, image.height);
    if (framebuffer == VK_NULL_HANDLE) {
      return false;
    }
    VkClearValue clear{};
    clear.color = color;
    VkRenderPassBeginInfo start{};
    start.sType = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO;
    start.renderPass = pass;
    start.framebuffer = framebuffer;
    start.renderArea = area;
    start.clearValueCount = 1;
    start.pClearValues = &clear;
    dfn_.vkCmdBeginRenderPass(commands, &start, VK_SUBPASS_CONTENTS_INLINE);
    dfn_.vkCmdEndRenderPass(commands);
    return true;
  }

  void ForgetView(VkImageView view) override {
    if (view == VK_NULL_HANDLE || !REXCVAR_GET(masseffect_native_framebuffers_forget_views)) {
      return;
    }
    const bool in_parallel = framebuffers_views_.size() == framebuffers_.size();
    if (!fb_retire_ && (active_pass_ || !in_parallel)) {
      fb_retire_ = true;
      ::me::native::VerifyDifference();
      REXLOG_ERROR("[native] C6 framebuffers: MISMATCH when destroying view {:016X}: {}. For the rest "
                   "of the session the affected framebuffers are retired without being destroyed (they are destroyed on shutdown)",
                   uint64_t(reinterpret_cast<uintptr_t>(view)),
                   active_pass_ ? "a pass is open (whoever destroys the view has not submitted the work)"
                                : "the cache and its view list are out of step (someone creates framebuffers by another "
                                  "path)");
    }
    uint32_t outside = 0;
    if (!in_parallel) {
      for (auto& [key, framebuffer] : framebuffers_) {
        fb_retired_.push_back(framebuffer);
      }
      outside = uint32_t(framebuffers_.size());
      framebuffers_.clear();
      framebuffers_views_.clear();
    } else {
      for (auto it = framebuffers_views_.begin(); it != framebuffers_views_.end();) {
        if (std::find(it->second.begin(), it->second.end(), view) == it->second.end()) {
          ++it;
          continue;
        }
        const auto fb = framebuffers_.find(it->first);
        if (fb != framebuffers_.end()) {
          if (fb_retire_) {
            fb_retired_.push_back(fb->second);
          } else {
            dfn_.vkDestroyFramebuffer(device_, fb->second, nullptr);
          }
          framebuffers_.erase(fb);
          ++outside;
        }
        it = framebuffers_views_.erase(it);
      }
    }
    ++fb_forgotten_views_;
    fb_forgotten_ += outside;
    if (fb_forgotten_views_ <= 16 || (fb_forgotten_views_ & 63) == 0) {
      MASSEFFECT_REPORT_RING("[native] C6 framebuffers: view {:016X} destroyed: {} framebuffers {} with "
                           "it; {} remain in the cache ({} views and {} framebuffers since start-up; {} "
                           "retired)",
                           uint64_t(reinterpret_cast<uintptr_t>(view)), outside,
                           fb_retire_ ? "retired (not destroyed)" : "destroyed", framebuffers_.size(),
                           fb_forgotten_views_, fb_forgotten_, fb_retired_.size());
    }
  }

  void ForgetImage(VkImage image) override {
    ++generation_textures_;
    const auto index = views_per_image_.find(image);
    if (index == views_per_image_.end()) {
      return;
    }
    for (uint64_t key : index->second) {
      const auto it = views_.find(key);
      if (it == views_.end() || it->second.image != image) {
        continue;
      }
      WriteImage(it->second.heap, it->second.slot, empty_[it->second.heap].view);
      heaps_[it->second.heap].free.push_back(it->second.slot);
      dfn_.vkDestroyImageView(device_, it->second.view, nullptr);
      views_.erase(it);
    }
    views_per_image_.erase(index);
  }

  StatsDraws Stats() const override {
    StatsDraws e;
    e.drawn = drawn_;
    e.rejected = rejected_;
    e.pipelines = pipelines_.size();
    e.textures = textures_.size();
    e.uploads_texture = uploads_texture_;
    e.uploaded_megabytes = megabytes_bytes_ >> 20;
    e.megabytes_textures = bytes_textures_ >> 20;
    e.ms_pipelines = ns_pipelines_ / 1000000;
    e.passes = started_passes_;
    e.full_sends = full_sends_;
    e.ns_full_sends = ns_full_sends_;
    e.bytes_vertices = bytes_vertices_;
    e.dedupe_hits = dedupe_.hits();
    e.dedupe_bytes = dedupe_.bytes_saved();
    e.dedupe_collisions = dedupe_.collisions();
    e.bytes_indices = bytes_indices_uploaded_;
    e.samplers = samplers_prepared_;
    e.samplers_cache = samplers_cache_ + samplers_cache_fetch_;
    e.ns_passes = ns_passes_;
    e.ns_vertices = ns_vertices_;
    e.computed_inputs = computed_inputs_;
    e.ns_inputs = ns_inputs_;
    e.reused_inputs = reused_inputs_ + inputs_cache_hits_;
    e.passes_per_generation = passes_per_generation_;
    e.passes_per_target = passes_per_target_;
    e.resumed_passes = resumed_passes_;
    e.ns_render_pass = ns_render_pass_;
    e.texels_passes = texels_passes_;
    e.texels_per_category = texels_per_category_;
    e.draws_per_category = draws_per_category_;
    e.draws_ps_useless = draws_ps_useless_;
    e.draws_ps_required = draws_ps_required_;
    e.shadows_active_alpha = shadows_active_alpha_;
    e.shadows_off_alpha = shadows_off_alpha_;
    e.triangles_per_category = triangles_per_category_;
    e.passes_per_category = passes_per_category_;
    e.sends = sends_;
    e.sends_ubo = sends_ubo_;
    e.shared_looked = shared_looked_;
    e.shared_changed = shared_changed_;
    e.bytes_repeated_frame = bytes_repeated_frame_;
    e.bytes_equal_previous = bytes_equal_previous_;
    e.ns_hash_vertices = ns_hash_vertices_;
    e.causes.assign(causes_.begin(), causes_.end());
    e.stages_ns = stages_ns_;
    e.scene_with_discard = scene_with_discard_;
    e.scene_no_discard = scene_no_discard_;
    e.drawn_timed = drawn_timed_;
    e.vegetation_soon = draws_vegetation_soon_;
    std::sort(e.causes.begin(), e.causes.end(),
              [](const auto& a, const auto& b) { return a.second > b.second; });
    return e;
  }

 private:
  bool Reject(uint32_t cause, const char* text) {
    ++rejected_;
    ++causes_[cause];
    last_cause_ = cause;
    ::g_banjo_last_reject_cause = cause;
    Warn(cause, text);
    return false;
  }

  void Warn(uint32_t cause, const char* text) {
    if (warned_.insert(cause).second) {
      REXLOG_WARN("[native] C6: {} (cause {})", text, cause);
    }
  }

  void DecideBindings() {
    const bool request = REXCVAR_GET(masseffect_native_textures_binding_thread);
    bindings_priority_ = std::clamp<int32_t>(REXCVAR_GET(masseffect_native_textures_binding_thread_priority), 0x2C, 0x3B);
    bindings_phase_ = request ? kBindingsLooking : kOffBindings;
    REXLOG_INFO("[native] C3: binding of new textures on a separate thread (masseffect_native_textures_binding_thread) = {}",
                request ? fmt::format("YES, priority {:#x}; LOOKING phase: the first {} wait for their binding immediately "
                                     "(pool textures only, which is {})",
                                     bindings_priority_, kBindingsToCheck,
                                     pool_textures_.Active() ? "on" : "OFF: it will not be used")
                       : std::string("no, on the ring thread as usual"));
  }

  void TurnOffBindings(const std::string& reason) {
    if (bindings_phase_ == kOffBindings) {
      return;
    }
    bindings_phase_ = kOffBindings;
    REXLOG_ERROR("[native] C3: texture-binding thread SWITCHED OFF for the rest of the session: {}. New textures "
                 "are created in full on the ring thread again ({} bound on the thread, {} failed, {} views and {} "
                 "deferred copies)",
                 reason, bindings_thread_total_, failed_bindings_, postponed_views_, postponed_copies_);
  }

  bool EnqueueBinding(VkImage image, VkDeviceMemory memory, VkDeviceSize offset, uint64_t& ticket) {
    if (!bindings_thread_.joinable()) {
      try {
        bindings_thread_ = std::thread([this] { LoopBindings(); });
      } catch (const std::system_error& error) {
        TurnOffBindings(fmt::format("MISMATCH: could not create the thread ({})", error.what()));
        return false;
      }
    }
    bool warn = false;
    {
      std::lock_guard<std::mutex> latch(bindings_mutex_);
      if (bindings_requests_ - collected_bindings_ >= kQueueBindings) {
        ++bindings_full_queue_;
        return false;
      }
      SubmissionBinding& submission = queue_bindings_[bindings_requests_ & (kQueueBindings - 1)];
      submission.image = image;
      submission.memory = memory;
      submission.offset = offset;
      submission.result = VK_NOT_READY;
      submission.ns = 0;
      ticket = bindings_requests_++;
      warn = bindings_sleeping_;
    }
    if (warn) {
      bindings_cv_.notify_one();
    }
    return true;
  }

  void LoopBindings() {
    rex::thread::set_current_thread_name("MASSEFFECT texture bindings");
    const bool priority_ok = RexSwitchSetCurrentThreadPriorityOk(int(bindings_priority_));
    std::unique_lock<std::mutex> latch(bindings_mutex_);
    bindings_priority_ok_ = priority_ok;
    for (;;) {
      if (done_bindings_ == bindings_requests_) {
        if (bindings_stop_) {
          return;
        }
        if (bindings_waiting_) {
          done_bindings_cv_.notify_one();
        }
        bindings_sleeping_ = true;
        bindings_cv_.wait(latch, [this] { return bindings_stop_ || done_bindings_ != bindings_requests_; });
        bindings_sleeping_ = false;
        continue;
      }
      SubmissionBinding& submission = queue_bindings_[done_bindings_ & (kQueueBindings - 1)];
      const VkImage image = submission.image;
      const VkDeviceMemory memory = submission.memory;
      const VkDeviceSize offset = submission.offset;
      latch.unlock();
      const auto before = std::chrono::steady_clock::now();
      const VkResult result = dfn_.vkBindImageMemory(device_, image, memory, offset);
      const uint64_t ns = uint64_t(std::chrono::duration_cast<std::chrono::nanoseconds>(
                                       std::chrono::steady_clock::now() - before)
                                       .count());
      latch.lock();
      submission.result = result;
      submission.ns = ns;
      ns_bindings_thread_ += ns;
      ns_binding_worst_ = std::max(ns_binding_worst_, ns);
      ++done_bindings_;
      if (bindings_waiting_) {
        done_bindings_cv_.notify_one();
      }
    }
  }

  void StopBindings() {
    if (!bindings_thread_.joinable()) {
      return;
    }
    {
      std::lock_guard<std::mutex> latch(bindings_mutex_);
      bindings_stop_ = true;
    }
    bindings_cv_.notify_one();
    bindings_thread_.join();
    REXLOG_INFO("[native] C3: texture-binding thread stopped ({} bound on the thread, {} failed, {} views and {} "
                "deferred copies, {} slots lost)",
                bindings_thread_total_, failed_bindings_, postponed_views_, postponed_copies_, lost_slots_);
  }

  void WaitBindings(uint64_t goal) {
    std::unique_lock<std::mutex> latch(bindings_mutex_);
    if (done_bindings_ >= goal) {
      return;
    }
    const auto before = std::chrono::steady_clock::now();
    bindings_waiting_ = true;
    if (bindings_sleeping_) {
      bindings_cv_.notify_one();
    }
    int seconds = 0;
    while (!done_bindings_cv_.wait_for(latch, std::chrono::seconds(2),
                                        [this, goal] { return done_bindings_ >= goal; })) {
      seconds += 2;
      stuck_bindings_ = true;
      REXLOG_ERROR("[native] C3: the ring thread has been waiting {} s for texture bindings: goal {}, done "
                   "{}, requested {}; the thread is {}",
                   seconds, goal, done_bindings_, bindings_requests_,
                   bindings_sleeping_ ? "ASLEEP (lost wake-up)" : "awake (an ioctl that does not return)");
    }
    bindings_waiting_ = false;
    latch.unlock();
    const uint64_t ns = uint64_t(std::chrono::duration_cast<std::chrono::nanoseconds>(
                                     std::chrono::steady_clock::now() - before)
                                     .count());
    ns_wait_bindings_total_ += ns;
    ns_wait_bindings_report_ += ns;
    ns_wait_bindings_worst_ = std::max(ns_wait_bindings_worst_, ns);
    ++waits_bindings_report_;
    masseffect::waits::g_ns_waiting_bindings.fetch_add(ns, std::memory_order_relaxed);
  }

  bool CreateTextureInThread(Texture& texture, VkFormat format, uint32_t width, uint32_t height, uint32_t layers,
                          uint32_t background, uint32_t levels) {
    if (bindings_phase_ == kBindingsNoDecide) {
      DecideBindings();
    }
    if (bindings_phase_ == kOffBindings || !pool_textures_.Active()) {
      return false;
    }
    const VkImageCreateInfo info = InfoImageTexture(format, width, height, layers, background, levels);
    VkImage image = VK_NULL_HANDLE;
    if (dfn_.vkCreateImage(device_, &info, nullptr, &image) != VK_SUCCESS) {
      return false;
    }
    VkMemoryRequirements req{};
    dfn_.vkGetImageMemoryRequirements(device_, image, &req);
    VkDeviceMemory block = VK_NULL_HANDLE;
    VkDeviceSize offset = 0;
    uint32_t id_block = 0xFFFFFFFFu;
    if (!pool_textures_.Reserve(req, block, offset, id_block)) {
      dfn_.vkDestroyImage(device_, image, nullptr);
      return false;
    }
    uint64_t ticket = 0;
    if (!EnqueueBinding(image, block, offset, ticket)) {
      dfn_.vkDestroyImage(device_, image, nullptr);
      pool_textures_.Release(id_block);
      return false;
    }
    texture.image.image = image;
    texture.image.memory = VK_NULL_HANDLE;
    texture.image.pool_block = id_block;
    texture.image.width = width;
    texture.image.height = height;
    texture.image.format = format;
    texture.image.prepared = false;
    TextureInFlight flight;
    flight.texture = &texture;
    flight.ticket = ticket;
    flight.image = image;
    flight.format = format;
    flight.width = width;
    flight.height = height;
    flight.layers = layers;
    flight.background = background;
    flight.levels = levels;
    in_flight_.push_back(flight);
    texture.in_flight = uint32_t(in_flight_.size());
    images_in_flight_.insert(image);
    if (bindings_phase_ == kBindingsLooking) {
      CollectBindings(true);
      if (texture.image.image == VK_NULL_HANDLE) {
        return false;
      }
      if (++checked_bindings_ >= kBindingsToCheck && bindings_phase_ == kBindingsLooking) {
        bindings_phase_ = kBindingsApplying;
        uint64_t ns_thread = 0;
        bool priority_ok = true;
        {
          std::lock_guard<std::mutex> latch(bindings_mutex_);
          ns_thread = ns_bindings_thread_;
          priority_ok = bindings_priority_ok_;
        }
        REXLOG_INFO("[native] C3: texture-binding thread: {} bindings with immediate wait and none failed ({:.0f} "
                    "us average inside vkBindImageMemory; the ring waited {:.0f} us on average per texture). Moves to the "
                    "APPLYING phase: the wait goes before each submission{}",
                    checked_bindings_, double(ns_thread) / 1e3 / double(checked_bindings_),
                    double(ns_wait_bindings_total_) / 1e3 / double(checked_bindings_),
                    priority_ok ? "" : " (the kernel did NOT accept the thread priority)");
      }
    }
    return true;
  }

  uint32_t SlotViewInFlight(uint64_t key, VkImage image, VkFormat format, uint32_t swizzle,
                              uint16_t swizzle_host, uint32_t heap) {
    View view;
    view.image = image;
    view.heap = heap;
    view.slot = ReserveSlot(heap);
    if (!view.slot) {
      Warn(35, "texture pool full");
      return 0;
    }
    views_.emplace(key, view);
    views_per_image_[image].push_back(key);
    ViewInFlight postponed;
    postponed.key = key;
    postponed.image = image;
    postponed.format = format;
    postponed.swizzle = swizzle;
    postponed.swizzle_host = swizzle_host;
    postponed.heap = heap;
    postponed.slot = view.slot;
    views_in_flight_.push_back(postponed);
    ++postponed_views_;
    ++postponed_views_report_;
    return view.slot;
  }

  bool PostponeCopy(Texture& texture, VkDeviceSize offset, VkCommandBuffer upload) {
    const size_t index = size_t(texture.in_flight) - 1;
    if (index >= in_flight_.size() || in_flight_[index].texture != &texture || in_flight_[index].copy) {
      TurnOffBindings(fmt::format("MISMATCH: inconsistent in-flight texture index ({} of {})", index,
                                in_flight_.size()));
      return false;
    }
    TextureInFlight& flight = in_flight_[index];
    flight.copy = true;
    flight.copy_offset = offset;
    flight.copy_epoch = epoch_upload_;
    flight.copy_commands = upload;
    ++postponed_copies_;
    ++postponed_copies_report_;
    return true;
  }

  void MoveViewsInFlight(VkImage old, VkImage new_entry) {
    if (old == new_entry) {
      return;
    }
    std::vector<uint64_t> keys;
    for (ViewInFlight& postponed : views_in_flight_) {
      if (postponed.image != old) {
        continue;
      }
      const auto it = views_.find(postponed.key);
      if (it == views_.end()) {
        continue;
      }
      View view = it->second;
      views_.erase(it);
      view.image = new_entry;
      postponed.image = new_entry;
      if (new_entry != VK_NULL_HANDLE) {
        postponed.key = ViewKey(new_entry, postponed.swizzle, postponed.swizzle_host, postponed.heap);
      }
      if (!views_.emplace(postponed.key, view).second) {
        postponed.key = 0;
        continue;
      }
      keys.push_back(postponed.key);
    }
    views_per_image_.erase(old);
    if (new_entry != VK_NULL_HANDLE && !keys.empty()) {
      auto& list = views_per_image_[new_entry];
      list.insert(list.end(), keys.begin(), keys.end());
    }
  }

  void CollectBindings(bool with_copies) {
    if (in_flight_.empty() || collecting_bindings_) {
      return;
    }
    collecting_bindings_ = true;
    const auto start = std::chrono::steady_clock::now();
    const uint64_t wait_before = ns_wait_bindings_total_;
    const uint64_t goal = in_flight_.back().ticket + 1;
    WaitBindings(goal);
    if (stuck_bindings_) {
      stuck_bindings_ = false;
      TurnOffBindings("MISMATCH: a wait of more than 2 s for the thread (see the lines above)");
    }
    {
      std::lock_guard<std::mutex> latch(bindings_mutex_);
      for (TextureInFlight& flight : in_flight_) {
        flight.result = queue_bindings_[flight.ticket & (kQueueBindings - 1)].result;
      }
      collected_bindings_ = goal;
    }
    for (TextureInFlight& flight : in_flight_) {
      Texture& texture = *flight.texture;
      images_in_flight_.erase(flight.image);
      texture.in_flight = 0;
      if (flight.result == VK_SUCCESS) {
        ++bindings_thread_total_;
        ++bindings_thread_report_;
        masseffect::waits::g_bound_textures_thread.fetch_add(1, std::memory_order_relaxed);
        continue;
      }
      ++failed_bindings_;
      TurnOffBindings(fmt::format("MISMATCH: vkBindImageMemory returned {} on the thread for a {}x{} texture ({} "
                                "levels, {} layers)",
                                int32_t(flight.result), flight.width, flight.height, flight.levels, flight.layers));
      dfn_.vkDestroyImage(device_, flight.image, nullptr);
      pool_textures_.Release(texture.image.pool_block);
      texture.image.image = VK_NULL_HANDLE;
      texture.image.pool_block = 0xFFFFFFFFu;
      if (!CreateTexture(texture.image, flight.format, flight.width, flight.height, flight.layers, flight.background,
                        flight.levels, false)) {
        texture.image = ImageNative{};
        bytes_textures_ -= std::min(bytes_textures_, texture.bytes);
        texture.bytes = 0;
      }
      MoveViewsInFlight(flight.image, texture.image.image);
    }
    for (const ViewInFlight& postponed : views_in_flight_) {
      const auto it = postponed.key ? views_.find(postponed.key) : views_.end();
      if (it != views_.end() && it->second.image != VK_NULL_HANDLE &&
          CreateViewTexture(it->second.image, postponed.format, postponed.swizzle, postponed.swizzle_host,
                            postponed.heap, it->second.view) == VK_SUCCESS) {
        WriteImage(postponed.heap, postponed.slot, it->second.view);
        continue;
      }
      WriteImage(postponed.heap, postponed.slot, empty_[postponed.heap].view);
      if (it != views_.end()) {
        views_.erase(it);
      }
      ++lost_slots_;
      Warn(34, "could not create a texture view");
    }
    views_in_flight_.clear();
    VkCommandBuffer upload = VK_NULL_HANDLE;
    for (const TextureInFlight& flight : in_flight_) {
      if (!flight.copy) {
        continue;
      }
      Texture& texture = *flight.texture;
      if (texture.image.image == VK_NULL_HANDLE) {
        continue;
      }
      if (with_copies && upload == VK_NULL_HANDLE) {
        upload = context_->CommandsUpload();
      }
      if (!with_copies || upload == VK_NULL_HANDLE || upload != flight.copy_commands ||
          flight.copy_epoch != epoch_upload_) {
        TurnOffBindings(fmt::format("MISMATCH: a deferred copy can no longer go into its upload buffer (epoch {} "
                                  "versus {}, {})",
                                  flight.copy_epoch, epoch_upload_,
                                  with_copies ? "another upload buffer" : "collected on buffer change"));
        texture.image.prepared = false;
        texture.next = 0;
        continue;
      }
      if (!texture.image.prepared) {
        Barrier(upload, texture.image.image, texture.layers);
        texture.image.prepared = true;
      }
      RecordCopyTexture(upload, texture, flight.copy_offset);
    }
    in_flight_.clear();
    collecting_bindings_ = false;
    if (!measuring_creation_) {
      const uint64_t ns = uint64_t(std::chrono::duration_cast<std::chrono::nanoseconds>(
                                       std::chrono::steady_clock::now() - start)
                                       .count());
      const uint64_t wait = ns_wait_bindings_total_ - wait_before;
      const uint64_t own = ns > wait ? ns - wait : 0;
      masseffect::waits::g_ns_create_textures.fetch_add(own, std::memory_order_relaxed);
      ns_create_report_ += own;
    }
  }

  void CheckBindingsOnChangeOfBuffer() {
    for (const TextureInFlight& flight : in_flight_) {
      if (flight.copy) {
        CollectBindings(false);
        return;
      }
    }
  }

  void ReportBindings() {
    if (bindings_phase_ == kBindingsNoDecide) {
      return;
    }
    const auto now = std::chrono::steady_clock::now();
    if (now - report_bindings_ < std::chrono::seconds(10)) {
      return;
    }
    report_bindings_ = now;
    uint64_t ns_thread = 0;
    uint64_t worst_thread = 0;
    uint64_t full_queue = 0;
    bool priority_ok = true;
    {
      std::lock_guard<std::mutex> latch(bindings_mutex_);
      ns_thread = ns_bindings_thread_ - ns_bindings_previous_thread_;
      ns_bindings_previous_thread_ = ns_bindings_thread_;
      worst_thread = ns_binding_worst_;
      ns_binding_worst_ = 0;
      full_queue = bindings_full_queue_ - full_previous_queue_;
      full_previous_queue_ = bindings_full_queue_;
      priority_ok = bindings_priority_ok_;
    }
    const uint64_t created = created_textures_ - created_previous_report_;
    created_previous_report_ = created_textures_;
    if (created || bindings_thread_report_ || waits_bindings_report_) {
      static constexpr const char* kPhases[] = {"off", "LOOKING", "APPLYING"};
      MASSEFFECT_REPORT_RING(
          "[native] C3 new textures, last 10 s: {} created, {} with the binding on the thread; the ring "
          "spent {:.1f} ms creating and waited for the thread {:.1f} ms in {} waits (worst {:.2f} ms); the thread, {:.1f} ms inside "
          "vkBindImageMemory (average {:.0f} us, worst {:.2f} ms); {} views and {} deferred copies; {} through the usual "
          "path with a full queue; phase {}{}",
          created, bindings_thread_report_, double(ns_create_report_) / 1e6, double(ns_wait_bindings_report_) / 1e6,
          waits_bindings_report_, double(ns_wait_bindings_worst_) / 1e6, double(ns_thread) / 1e6,
          bindings_thread_report_ ? double(ns_thread) / 1e3 / double(bindings_thread_report_) : 0.0,
          double(worst_thread) / 1e6, postponed_views_report_, postponed_copies_report_, full_queue,
          kPhases[std::clamp<int32_t>(bindings_phase_, 0, 2)], priority_ok ? "" : " (the kernel did NOT accept the priority)");
    }
    if (bindings_phase_ == kBindingsApplying && bindings_thread_report_ >= 16) {
      reports_no_compensate_ = ns_wait_bindings_report_ > ns_thread ? reports_no_compensate_ + 1 : 0;
      if (reports_no_compensate_ >= 3) {
        TurnOffBindings(fmt::format("not worth it: in 3 consecutive reports the ring waited for the thread longer than the thread "
                                  "took to bind (the last one, {:.1f} ms of waiting for {:.1f} ms of binds)",
                                  double(ns_wait_bindings_report_) / 1e6, double(ns_thread) / 1e6));
      }
    }
    bindings_thread_report_ = 0;
    waits_bindings_report_ = 0;
    ns_wait_bindings_report_ = 0;
    ns_wait_bindings_worst_ = 0;
    ns_create_report_ = 0;
    postponed_views_report_ = 0;
    postponed_copies_report_ = 0;
  }

  enum PhaseCopies : int32_t { kCopiesNoHelp = 0, kCopiesLooking = 1, kCopiesApplying = 2 };

  void WarnOtherThreadCopies(const char* where) {
    if (!copies_other_warned_thread_) {
      copies_other_warned_thread_ = true;
      REXLOG_ERROR("[native] C6: {} from a thread other than the one that enqueues vertex copies", where);
    }
  }

  bool EnqueueCopy(const WorkCopy& work) {
    if (copies_no_thread_) {
      ++copies_inf_.in_line;
      copies_inf_.bytes_in_line += uint64_t(work.words) * 4;
      return false;
    }
    if (!copies_thread_.joinable()) {
      copies_producer_ = std::this_thread::get_id();
      copies_phase_ = copies_requested_help_ ? kCopiesLooking : kCopiesNoHelp;
      const int ring_core = RexSwitchCurrentCore();
      try {
        copies_thread_ = std::thread([this, ring_core] {
          rex::thread::set_current_thread_name("MASSEFFECT vertex copies");
          const int32_t priority = REXCVAR_GET(masseffect_native_uploads_thread_priority);
          const bool priority_ok = RexSwitchSetCurrentThreadPriorityOk(int(priority));
          const int32_t request = REXCVAR_GET(masseffect_native_uploads_thread_core);
          const int core = request == -2 ? (ring_core == 2 ? 1 : 2) : int(request);
          const bool core_ok = core < 0 || RexSwitchSetCurrentThreadCore(core);
          REXLOG_INFO("[native] C6: vertex-copy thread at priority {:#x}{}; preferred core {}{} (the ring runs "
                      "on core {}), now on core {}",
                      priority, priority_ok ? "" : " (NOT accepted: keeps the one from its creation)", core,
                      core_ok ? "" : " (NOT accepted)", ring_core, RexSwitchCurrentCore());
          LoopCopies();
        });
      } catch (const std::system_error& error) {
        copies_no_thread_ = true;
        REXLOG_ERROR("[native] C6: could not create the vertex-copy thread ({}): copies go on the ring",
                     error.what());
        return false;
      }
      REXLOG_INFO("[native] C6: vertex copies on a separate thread (masseffect_native_uploads_thread); the ring copies them "
                  "itself when waiting for them (masseffect_native_uploads_help) = {}",
                  copies_requested_help_
                      ? fmt::format("YES, in chunks of {}; LOOKING phase during the first {} waits with pending "
                                    "copies",
                                    kCopiesPerChunk, kWaitsCopiesLooking)
                      : std::string("no, waits for the thread as before"));
    } else if (std::this_thread::get_id() != copies_producer_) {
      WarnOtherThreadCopies("EnqueueCopy");
    }
    const size_t written = written_copies_.load(std::memory_order_relaxed);
    if (written - done_copies_.load(std::memory_order_acquire) >= copies_.size()) {
      ++copies_in_line_;
      ++copies_inf_.in_line;
      copies_inf_.bytes_in_line += uint64_t(work.words) * 4;
      return false;
    }
    copies_[written & (copies_.size() - 1)] = work;
    written_copies_.store(written + 1);
    ++copies_inf_.queued;
    copies_inf_.bytes_queued += uint64_t(work.words) * 4;
    if (((written + 1) & (kCopiesPerWarning - 1)) == 0) {
      WakeCopies();
    }
    return true;
  }

  void WakeCopies() {
    bool warn;
    {
      std::lock_guard<std::mutex> latch(copies_mutex_);
      warn = copies_sleeping_;
    }
    if (warn) {
      copies_cv_.notify_one();
    }
  }

  size_t PendingCopies() const override {
    if (!copies_thread_.joinable()) {
      return 0;
    }
    const size_t written = written_copies_.load(std::memory_order_relaxed);
    const size_t done = done_copies_.load(std::memory_order_relaxed);
    return written > done ? written - done : 0;
  }

  void CheckContained(const uint8_t* guest, uint32_t bytes, xenos::Endian order, VkDeviceSize offset,
                      uint64_t address) {
    if (active_copies_) WaitUploads();
    ++contain_checked_;
    const uint8_t* copy = upload_data_ + offset;
    for (uint32_t i = 0; i + 4 <= bytes; i += 4) {
      uint32_t g, c;
      std::memcpy(&g, guest + i, 4);
      std::memcpy(&c, copy + i, 4);
      if (xenos::GpuSwap(g, order) != c) {
        ::me::native::VerifyDifference();
        contain_failed_ = true;
        REXLOG_ERROR("[native] DIFFERENCE: a reused vertex window ({:08X}, {} bytes, word {}) differs from guest "
                     "memory; banjo_ring_vertex_containment off for the session", address, bytes, i / 4);
        return;
      }
    }
  }

  static uint32_t RepackSignature(const VerticesEntry& entry, size_t binding) {
    uint64_t x = entry.bindings[binding].stride;
    for (const RepackVertices& rp : entry.repacks) {
      if (rp.binding != binding) continue;
      x = (x ^ (uint64_t(rp.offset) << 8 | rp.format << 1 | (rp.with_sign ? 1u : 0u))) * 0x9E3779B97F4A7C15ull;
      x ^= x >> 29;
    }
    return uint32_t(x) | 1u;
  }

  bool CheckPersistent(const uint8_t* guest, uint32_t bytes, xenos::Endian order, const VerticesEntry& entry,
                       size_t binding, bool repacked, VkDeviceSize offset, uint64_t address) {
    static const bool verify = REXCVAR_GET(banjo_cpu_verify);
    if (persist_.stopped()) return false;
    const uint64_t n = ++persist_uses_;
    if (!verify && n > 4096 && (n & 4095) != 0) return true;
    ++persist_checked_;
    ::me::native::g_verify_native_checks.fetch_add(1, std::memory_order_relaxed);
    std::vector<uint8_t>& scratch = persist_scratch_;
    if (scratch.size() < bytes) scratch.resize(bytes);
    CopyVertices({guest, scratch.data(), bytes / 4, order});
    if (repacked) {
      const uint32_t stride = entry.bindings[binding].stride;
      for (const RepackVertices& rp : entry.repacks) {
        if (rp.binding != binding || !stride) continue;
        for (uint64_t at = rp.offset; at + 4 <= bytes; at += stride)
          RepackWord1011(scratch.data() + at, rp.format, rp.with_sign);
      }
    }
    if (std::memcmp(scratch.data(), persist_data_ + offset, size_t(bytes / 4) * 4) == 0) return true;
    ::me::native::VerifyDifference();
    persist_.Stop();
    contain_arena_.Forget();
    REXLOG_ERROR("[native] DIFFERENCE: a persistent vertex block ({:08X}, {} bytes, arena offset {}) is not its guest "
                 "bytes; banjo_ring_vertex_persistent off for the session", address, bytes, offset);
    return false;
  }

  void NoteJudgedRange(uint64_t address, uint64_t bytes) {
    uint64_t lo = address, hi = address + bytes, covered = 0;
    auto& v = overlap_ranges_;
    auto it = std::lower_bound(v.begin(), v.end(), std::pair<uint64_t, uint64_t>{lo, 0},
                               [](const auto& a, const auto& b) { return a.second < b.first; });
    const auto first = it;
    while (it != v.end() && it->first < hi) {
      covered += std::min(hi, it->second) - std::max(address, it->first);
      lo = std::min(lo, it->first);
      hi = std::max(hi, it->second);
      ++it;
    }
    it = v.erase(first, it);
    v.insert(it, {lo, hi});
    overlap_judged_ += bytes;
    overlap_repeated_ += covered;
  }

  void ReportPersistent() {
    if (!persist_ready_) return;
    const auto now = std::chrono::steady_clock::now();
    if (now - persist_report_at_ < std::chrono::seconds(10)) return;
    persist_report_at_ = now;
    if (overlap_judged_) {
      REXLOG_INFO("[native] vertex overlap (banjo_diag_vertex_overlap), 10 s: {:.1f} MB fingerprinted whole, {:.1f} MB "
                  "of it ({:.0f} %) bytes of a window already fingerprinted in the same interval",
                  double(overlap_judged_) / 1048576.0, double(overlap_repeated_) / 1048576.0,
                  100.0 * double(overlap_repeated_) / double(overlap_judged_));
      overlap_judged_ = overlap_repeated_ = 0;
    }
    const uint64_t now_values[9] = {persist_.hits_proven(), persist_.hits_judged(), persist_.bytes_hit(),
                                    persist_.bytes_judged(), persist_.promoted(), persist_.bytes_promoted(),
                                    persist_.changed(), persist_.left_alone(), persist_.hits_submitted()};
    uint64_t d[9];
    for (int i = 0; i < 9; ++i) {
      d[i] = now_values[i] - persist_report_[i];
      persist_report_[i] = now_values[i];
    }
    const uint64_t copied = bytes_vertices_ - persist_report_copied_;
    persist_report_copied_ = bytes_vertices_;
    REXLOG_INFO("[native] persistent vertices (banjo_ring_vertex_persistent {}), 10 s: {} windows bound from the arena "
                "({} after reading their bytes, {} already proven in the interval, {} submitted before the bytes were "
                "last read), {:.1f} MB not copied; {:.1f} MB "
                "fingerprinted whole; {:.1f} MB copied ({:.1f} MB of it into {} new blocks); {} windows changed, {} left "
                "alone for a while | arena {:.1f} of {} MB used, {} blocks holding {:.1f} MB, {:.1f} MB given up, {} "
                "starts over; {} windows without a table entry; {} uses compared byte by byte; proven uses "
                "fingerprinted again (banjo_diag_vertex_persistent_check): {} by interval, {} by submission (cumulative)",
                persist_.stopped() ? "OFF" : "on", d[0] + d[1] + d[8], d[1], d[0], d[8], double(d[2]) / 1048576.0,
                double(d[3]) / 1048576.0, double(copied) / 1048576.0, double(d[5]) / 1048576.0, d[4], d[6], d[7],
                double(persist_.used()) / 1048576.0, persist_.arena_bytes() >> 20, persist_.resident(),
                double(persist_.resident_bytes()) / 1048576.0, double(persist_.given_up_bytes()) / 1048576.0,
                persist_.resets(), persist_.dropped(), persist_checked_, persist_rule_checked_[0],
                persist_rule_checked_[1]);
    if (banjo::pmull_fingerprint::kAvailable)
      REXLOG_INFO("[native] PMULL fingerprints (banjo_ring_pmull_fingerprint {}): {} calls, {} checked against the "
                  "bit-by-bit reference (cumulative)",
                  PmullOn() ? "on" : g_pmull_failed.load(std::memory_order_relaxed) ? "FAILED, off" : "off",
                  g_pmull_calls.load(std::memory_order_relaxed), g_pmull_checked.load(std::memory_order_relaxed));
    REXLOG_INFO("[native] persistent indices (banjo_ring_index_persistent), 10 s: {} draws took their indices from the "
                "arena ({:.1f} MB neither converted nor copied), {} ranges put into it, {} fingerprinted again; {} uses "
                "converted again and compared (cumulative)", idx_hits_, double(idx_bytes_saved_) / 1048576.0,
                idx_promoted_, idx_judged_, idx_checked_);
    idx_hits_ = idx_promoted_ = idx_judged_ = 0;
    idx_bytes_saved_ = 0;
    {
      uint64_t c[4];
      for (int i = 0; i < 4; ++i) {
        c[i] = lock_census_[i] - lock_census_report_[i];
        lock_census_report_[i] = lock_census_[i];
      }
      REXLOG_INFO("[native] Lock census (step 4), 10 s: of the persistent blocks judged again, {} untouched by any "
                  "Lock and unchanged, {} UNTOUCHED BUT CHANGED (written without a Lock: the rule would be wrong), {} "
                  "locked and unchanged, {} locked and changed | Locks so far {}, pages marked {} | "
                  "banjo_ring_vertex_lock_rule {}: {} judgements without reading ({:.1f} MB not fingerprinted), {} "
                  "checked by reading (cumulative)", c[0], c[1], c[2], c[3],
                  ::banjo::d3d::locks::g_locks.load(std::memory_order_relaxed),
                  ::banjo::d3d::locks::g_pages_marked.load(std::memory_order_relaxed),
                  lock_rule_failed_ ? "OFF after a difference" : "on", lock_rule_skipped_,
                  double(lock_rule_bytes_) / 1048576.0, lock_rule_checked_);
      lock_rule_skipped_ = 0;
      lock_rule_bytes_ = 0;
    }
  }

  bool CheckEpochCopy(const uint8_t* guest, uint32_t bytes, xenos::Endian order, VkDeviceSize offset,
                      uint64_t address) {
    static const bool verify = REXCVAR_GET(banjo_cpu_verify);
    if (vertex_epoch_checks_left_ <= 0 && !verify) return true;
    if (vertex_epoch_checks_left_ > 0) --vertex_epoch_checks_left_;
    if (active_copies_) WaitUploads();
    ++vertex_epoch_checked_;
    ::me::native::g_verify_native_checks.fetch_add(1, std::memory_order_relaxed);
    const uint8_t* copy = upload_data_ + offset;
    for (uint32_t i = 0; i + 4 <= bytes; i += 4) {
      uint32_t g, c;
      std::memcpy(&g, guest + i, 4);
      std::memcpy(&c, copy + i, 4);
      if (xenos::GpuSwap(g, order) == c) continue;
      ::me::native::VerifyDifference();
      vertex_epoch_failed_ = true;
      REXLOG_ERROR("[native] DIFFERENCE: a vertex window reused by address ({:08X}, {} bytes, word {}) differs from "
                   "guest memory; banjo_ring_vertex_epoch off for the session", address, bytes, i / 4);
      return false;
    }
    return true;
  }

  void ReportContainment() {
    const auto now = std::chrono::steady_clock::now();
    if (now - contain_report_at_ < std::chrono::seconds(10)) return;
    contain_report_at_ = now;
    if (vertex_epoch_reuses_ || vertex_epoch_failed_) {
      REXLOG_INFO("[native] vertex epoch (banjo_ring_vertex_epoch {}), 10 s: {} small windows reused by address "
                  "without a fingerprint; {} checked against guest memory (cumulative)",
                  vertex_epoch_failed_ ? "OFF after a difference" : "on", vertex_epoch_reuses_ - vertex_epoch_report_,
                  vertex_epoch_checked_);
      vertex_epoch_report_ = vertex_epoch_reuses_;
    }
    const uint64_t hits = contain_.hits() - contain_report_hits_, bytes = contain_.bytes_saved() - contain_report_bytes_;
    const uint64_t copied = bytes_vertices_ - contain_report_copied_;
    if (hits || contain_failed_)
      REXLOG_INFO("[native] vertex containment (banjo_ring_vertex_containment {}), 10 s: {} windows reused from a "
                  "larger copy, {:.1f} MB not copied; {:.1f} MB copied; {} checked against guest memory (cumulative)",
                  contain_failed_ ? "OFF after a difference" : "on", hits, double(bytes) / 1048576.0,
                  double(copied) / 1048576.0, contain_checked_);
    contain_report_hits_ = contain_.hits();
    contain_report_bytes_ = contain_.bytes_saved();
    contain_report_copied_ = bytes_vertices_;
  }

  std::map<uint64_t, uint64_t> union_ranges_;
  uint32_t union_epoch_ = UINT32_MAX;
  uint64_t union_bytes_ = 0, union_new_ = 0, union_epochs_ = 0, union_draws_ = 0, union_contained_ = 0;
  struct CopyRange {
    uint64_t lo, hi;
    uint32_t order;
  };
  std::unordered_map<uint64_t, std::vector<CopyRange>> union_copies_;
  std::chrono::steady_clock::time_point union_report_{};
  void NoteVertexUnion(uint64_t address, uint32_t bytes, uint64_t base, uint32_t order) {
    const uint32_t epoch = uint32_t(epoch_upload_);
    if (epoch != union_epoch_) {
      union_epoch_ = epoch;
      union_ranges_.clear();
      union_copies_.clear();
      ++union_epochs_;
    }
    {
      auto& copies = union_copies_[base];
      bool contained = false;
      for (const CopyRange& c : copies)
        if (c.order == order && c.lo <= address && address + bytes <= c.hi) contained = true;
      if (contained) {
        union_contained_ += bytes;
      } else if (copies.size() < 8) {
        copies.push_back({address, address + bytes, order});
      } else {
        copies[union_draws_ & 7] = {address, address + bytes, order};
      }
    }
    ++union_draws_;
    union_bytes_ += bytes;
    uint64_t lo = address, hi = address + bytes;
    uint64_t covered = 0;
    auto it = union_ranges_.upper_bound(lo);
    if (it != union_ranges_.begin()) --it;
    while (it != union_ranges_.end() && it->first < hi) {
      if (it->second <= lo) { ++it; continue; }
      covered += std::min(hi, it->second) - std::max(lo, it->first);
      lo = std::min(lo, it->first);
      hi = std::max(hi, it->second);
      it = union_ranges_.erase(it);
    }
    union_ranges_[lo] = hi;
    union_new_ += bytes - covered;
    const auto now = std::chrono::steady_clock::now();
    if (now - union_report_ >= std::chrono::seconds(10)) {
      if (union_report_ != std::chrono::steady_clock::time_point{})
        REXLOG_INFO("[native] vertex union (10 s): {:.1f} MB used by {} draw streams, {:.1f} MB of it not covered "
                    "earlier in its upload buffer ({:.0f} %), {:.1f} MB inside one earlier copy of the same buffer "
                    "({:.0f} %), {} upload buffers", double(union_bytes_) / 1048576.0,
                    union_draws_, double(union_new_) / 1048576.0,
                    100.0 * double(union_new_) / double(std::max<uint64_t>(1, union_bytes_)),
                    double(union_contained_) / 1048576.0,
                    100.0 * double(union_contained_) / double(std::max<uint64_t>(1, union_bytes_)), union_epochs_);
      union_report_ = now;
      union_bytes_ = union_new_ = union_epochs_ = union_draws_ = union_contained_ = 0;
    }
  }

  void WaitUploads() override {
    if (!copies_thread_.joinable()) {
      return;
    }
    const bool producer = std::this_thread::get_id() == copies_producer_;
    if (!producer) {
      WarnOtherThreadCopies("WaitUploads");
    }
    const size_t goal = written_copies_.load(std::memory_order_relaxed);
    if (done_copies_.load(std::memory_order_acquire) == goal) {
      if (producer) {
        CheckCopies(goal);
      }
      return;
    }
    const auto before = std::chrono::steady_clock::now();
    copies_inf_.no_take += goal - std::min(goal, taken_copies_.load(std::memory_order_acquire));
    uint64_t ns_helping = 0;
    uint64_t helped = 0;
    if (producer && copies_phase_ == kCopiesApplying) {
      uint64_t bytes = 0;
      while (TakeAndCopy(true, helped, bytes)) {
      }
      const auto after_help = std::chrono::steady_clock::now();
      ns_helping = uint64_t(std::chrono::duration_cast<std::chrono::nanoseconds>(after_help - before).count());
      helped_copies_ += helped;
      copies_bytes_helped_ += bytes;
      copies_ns_helping_ += ns_helping;
      copies_inf_.helped += helped;
      copies_inf_.bytes_helped += bytes;
      copies_inf_.ns_helping += ns_helping;
      if (helped) {
        ++copies_inf_.waits_with_help;
      }
      if (done_copies_.load(std::memory_order_acquire) != goal) {
        {
          std::lock_guard<std::mutex> chunk(copies_chunk_mutex_);
          if (done_copies_.load(std::memory_order_acquire) != goal) {
            RepairCopies(goal, "with the chunk lock the thread has nothing in hand and copies are still missing");
          }
        }
        const uint64_t ns_chunk = uint64_t(std::chrono::duration_cast<std::chrono::nanoseconds>(
                                               std::chrono::steady_clock::now() - after_help)
                                               .count());
        ++copies_inf_.waits_chunk;
        copies_inf_.ns_chunk += ns_chunk;
        copies_inf_.ns_chunk_worst = std::max(copies_inf_.ns_chunk_worst, ns_chunk);
      }
    } else {
      WaitCopiesAsAlways(goal);
    }
    if (producer) {
      CheckCopies(goal);
      if (copies_phase_ == kCopiesLooking && ++copies_waits_looking_ >= kWaitsCopiesLooking) {
        copies_phase_ = kCopiesApplying;
        REXLOG_INFO("[native] C6: vertex copies: {} waits with pending copies in the LOOKING phase and {} copies "
                    "checked, all with their mark and the counters matching. Moves to the APPLYING phase: the ring "
                    "copies what the thread has not taken and waits for the chunk in progress with its lock",
                    copies_waits_looking_, checked_copies_);
      }
    }
    ++waits_copies_;
    const uint64_t ns_total = uint64_t(std::chrono::duration_cast<std::chrono::nanoseconds>(
                                           std::chrono::steady_clock::now() - before)
                                           .count());
    const uint64_t ns_wait = ns_total > ns_helping ? ns_total - ns_helping : 0;
    ns_waiting_copies_ += ns_wait;
    ++copies_inf_.waits;
    copies_inf_.ns_wait += ns_wait;
    copies_inf_.ns_wait_worst = std::max(copies_inf_.ns_wait_worst, ns_wait);
    masseffect::waits::g_ns_waiting_copies.fetch_add(ns_wait, std::memory_order_relaxed);
    masseffect::waits::g_waits_copies.fetch_add(1, std::memory_order_relaxed);
    masseffect::waits::g_ns_helping_copies.fetch_add(ns_helping, std::memory_order_relaxed);
    masseffect::waits::g_helped_copies.fetch_add(helped, std::memory_order_relaxed);
  }

  void WaitCopiesAsAlways(size_t goal) {
    bool a_time = false;
    {
      std::unique_lock<std::mutex> latch(copies_mutex_);
      if (copies_sleeping_) {
        copies_cv_.notify_one();
      }
      copies_waiting_ = true;
      a_time = done_copies_cv_.wait_for(latch, std::chrono::seconds(2), [this, goal] {
        return done_copies_.load(std::memory_order_acquire) == goal;
      });
      copies_waiting_ = false;
    }
    ++copies_inf_.whole_waits;
    if (a_time) {
      return;
    }
    REXLOG_ERROR("[native] C6: the ring thread has been waiting 2 s for vertex copies: goal {}, done {}, "
                 "taken {}, written {}, copied by the thread {}",
                 goal, done_copies_.load(std::memory_order_acquire),
                 taken_copies_.load(std::memory_order_acquire), written_copies_.load(std::memory_order_acquire),
                 copies_progress_.load(std::memory_order_relaxed));
    std::lock_guard<std::mutex> chunk(copies_chunk_mutex_);
    if (done_copies_.load(std::memory_order_acquire) != goal) {
      RepairCopies(goal, "2 s waiting for the thread and, with the thread outside its loop, copies are still missing");
    }
  }

  bool TakeAndCopy(bool ring, uint64_t& copies, uint64_t& bytes) {
    const size_t written = written_copies_.load(std::memory_order_acquire);
    size_t taken = taken_copies_.load(std::memory_order_acquire);
    size_t n = 0;
    do {
      if (taken >= written) {
        return false;
      }
      n = std::min<size_t>(written - taken, kCopiesPerChunk);
    } while (!taken_copies_.compare_exchange_weak(taken, taken + n, std::memory_order_acq_rel,
                                                    std::memory_order_acquire));
    const size_t mask = copies_.size() - 1;
    for (size_t i = taken; i < taken + n; ++i) {
      const WorkCopy& work = copies_[i & mask];
      CopyVertices(work);
      bytes += uint64_t(work.words) * 4;
      copies_marks_[i & mask].store(uint32_t(i + 1), std::memory_order_relaxed);
      if (!ring) {
        copies_progress_.store(i + 1, std::memory_order_relaxed);
      }
    }
    copies += n;
    done_copies_.fetch_add(n, std::memory_order_acq_rel);
    return true;
  }

  bool HasCopiesNoTake() const {
    return taken_copies_.load(std::memory_order_acquire) != written_copies_.load(std::memory_order_acquire);
  }

  void CheckCopies(size_t goal) {
    if (goal == verified_copies_ || copies_no_thread_) {
      return;
    }
    const size_t mask = copies_.size() - 1;
    const size_t from =
        std::max(verified_copies_, goal > copies_.size() ? goal - copies_.size() : size_t(0));
    size_t no_mark = 0;
    size_t first = 0;
    for (size_t i = from; i < goal; ++i) {
      if (copies_marks_[i & mask].load(std::memory_order_relaxed) != uint32_t(i + 1)) {
        if (!no_mark) {
          first = i;
        }
        ++no_mark;
      }
    }
    checked_copies_ += goal - from;
    copies_inf_.checked += goal - from;
    const size_t taken = taken_copies_.load(std::memory_order_acquire);
    const size_t done = done_copies_.load(std::memory_order_acquire);
    if (!no_mark && taken == goal && done == goal) {
      verified_copies_ = goal;
      return;
    }
    const std::string reason = no_mark ? fmt::format("{} of {} copies without their mark (the first one, copy {})", no_mark,
                                                       goal - from, first)
                                         : std::string("all with their mark, but the counters do not match");
    std::lock_guard<std::mutex> chunk(copies_chunk_mutex_);
    if (copies_phase_ == kCopiesApplying && taken == goal && done == goal) {
      const size_t redone = RedoNoMark(goal);
      verified_copies_ = goal;
      ++copies_differences_;
      copies_phase_ = kCopiesNoHelp;
      ::me::native::VerifyDifference();
      REXLOG_ERROR("[native] C6: vertex copies: MISMATCH: {} ({} enqueued, counters matching; {} redone "
                   "on the ring before submitting). Ring help SWITCHED OFF for the rest of the session: waits for the thread "
                   "as before",
                   reason, goal, redone);
      return;
    }
    RepairCopies(goal, reason);
  }

  size_t RedoNoMark(size_t goal) {
    const size_t mask = copies_.size() - 1;
    const size_t from =
        std::max(verified_copies_, goal > copies_.size() ? goal - copies_.size() : size_t(0));
    size_t redone = 0;
    for (size_t i = from; i < goal; ++i) {
      if (copies_marks_[i & mask].load(std::memory_order_relaxed) != uint32_t(i + 1)) {
        CopyVertices(copies_[i & mask]);
        copies_marks_[i & mask].store(uint32_t(i + 1), std::memory_order_relaxed);
        ++redone;
      }
    }
    return redone;
  }

  void RepairCopies(size_t goal, const std::string& reason) {
    const size_t taken = taken_copies_.load(std::memory_order_acquire);
    const size_t done = done_copies_.load(std::memory_order_acquire);
    const size_t redone = RedoNoMark(goal);
    taken_copies_.store(goal, std::memory_order_release);
    done_copies_.store(goal, std::memory_order_release);
    verified_copies_ = goal;
    ++copies_differences_;
    copies_no_thread_ = true;
    ::me::native::VerifyDifference();
    REXLOG_ERROR("[native] C6: vertex copies: MISMATCH: {} (enqueued {}, taken {}, done {}; {} redone on "
                 "the ring before submitting). Copy thread SWITCHED OFF for the rest of the session: copies go on the "
                 "ring, as before",
                 reason, goal, taken, done, redone);
  }

  const char* PhaseNameCopies() const {
    if (copies_no_thread_) {
      return "NO THREAD (copies on the ring)";
    }
    return copies_phase_ == kCopiesApplying ? "APPLYING" : copies_phase_ == kCopiesLooking ? "LOOKING" : "NO HELP";
  }

  void ReportCopies() {
    if (!copies_thread_.joinable() && !copies_no_thread_) {
      return;
    }
    const auto now = std::chrono::steady_clock::now();
    if (now - copies_report_ < std::chrono::seconds(10)) {
      return;
    }
    copies_report_ = now;
    const uint64_t thread_n = copies_thread_n_.load(std::memory_order_relaxed);
    const uint64_t thread_bytes = copies_thread_bytes_.load(std::memory_order_relaxed);
    const uint64_t d_thread_n = thread_n - copies_thread_n_previous_;
    const uint64_t d_thread_bytes = thread_bytes - copies_thread_bytes_previous_;
    copies_thread_n_previous_ = thread_n;
    copies_thread_bytes_previous_ = thread_bytes;
    const ReportCopiesFigures& c = copies_inf_;
    if (c.queued || c.in_line || c.waits) {
      MASSEFFECT_REPORT_RING(
          "[native] C6 vertex copies, last 10 s: {} enqueued ({:.1f} MB) and {} on the ring without "
          "going through the queue ({:.1f} MB); the thread copied {} ({:.1f} MB) and the ring helped with {} ({:.1f} MB, {:.1f} ms) "
          "in {} of {} waits with pending copies ({} not taken on arrival); waited for the thread's chunk {} times "
          "({:.2f} ms, worst {:.2f} ms) and for all of it {} times; pure wait {:.1f} ms (worst {:.2f} ms); {} copies "
          "checked, {} mismatches; phase {}",
          c.queued, double(c.bytes_queued) / 1048576.0, c.in_line, double(c.bytes_in_line) / 1048576.0,
          d_thread_n, double(d_thread_bytes) / 1048576.0, c.helped, double(c.bytes_helped) / 1048576.0,
          double(c.ns_helping) / 1e6, c.waits_with_help, c.waits, c.no_take, c.waits_chunk,
          double(c.ns_chunk) / 1e6, double(c.ns_chunk_worst) / 1e6, c.whole_waits, double(c.ns_wait) / 1e6,
          double(c.ns_wait_worst) / 1e6, c.checked, copies_differences_, PhaseNameCopies());
    }
    copies_inf_ = ReportCopiesFigures{};
  }

  void ReportCacheFetch() {
    const auto now = std::chrono::steady_clock::now();
    if (now - fetch_report_ < std::chrono::seconds(10)) {
      return;
    }
    fetch_report_ = now;
    if (range_invalidations_ || range_checked_) {
      REXLOG_INFO("[native] sampler cache range invalidation (banjo_ring_texture_invalidate_range {}), last 10 s: {} "
                  "resolves cleared {} entries instead of the whole cache; verify mode: {} kept entries prepared again "
                  "and compared, {} differences (cumulative)", range_failed_ ? "OFF after a difference" : "on",
                  range_invalidations_, range_cleared_, range_checked_, range_differences_);
      range_invalidations_ = range_cleared_ = 0;
    }
    const std::array<uint64_t, 6> now_figures{samplers_cache_fetch_, fetch_failures_clash_, fetch_empty_failures_,
                                               fetch_failures_generation_, fetch_expired_failures_, samplers_cache_};
    std::array<uint64_t, 6> d{};
    for (size_t i = 0; i < d.size(); ++i) {
      d[i] = now_figures[i] - fetch_previous_report_[i];
    }
    fetch_previous_report_ = now_figures;
    const uint64_t failures = d[1] + d[2] + d[3] + d[4];
    if (d[0] + failures == 0) {
      return;
    }
    MASSEFFECT_REPORT_RING(
        "[native] C6 per-fetch sampler cache ({} slots), last 10 s: {} register hits, {} "
        "table lookups with {} hits and {} misses ({:.1f} %): {} collisions with another fetch in its slot, {} in "
        "an empty slot, {} by generation and {} expired (the texture must be rechecked)",
        cache_fetch_.size(), d[5], d[0] + failures, d[0], failures,
        100.0 * double(failures) / double(std::max<uint64_t>(d[0] + failures, 1)), d[1], d[2], d[3], d[4]);
  }

  void StopCopies() {
    if (!copies_thread_.joinable()) {
      return;
    }
    {
      std::lock_guard<std::mutex> latch(copies_mutex_);
      copies_stop_ = true;
    }
    copies_cv_.notify_one();
    copies_thread_.join();
    REXLOG_INFO("[native] C6: vertex-copy thread stopped ({} copies on the ring because of a full queue, {} "
                "ring waits, {:.1f} ms waiting; the ring copied {} while waiting ({:.1f} MB, "
                "{:.1f} ms), {} checked, {} mismatches, phase {})",
                copies_in_line_, waits_copies_, double(ns_waiting_copies_) / 1e6, helped_copies_,
                double(copies_bytes_helped_) / 1048576.0, double(copies_ns_helping_) / 1e6, checked_copies_,
                copies_differences_, PhaseNameCopies());
  }

  void LoopCopies() {
    for (;;) {
      if (HasCopiesNoTake()) {
        uint64_t copies = 0;
        uint64_t bytes = 0;
        {
          std::lock_guard<std::mutex> chunk(copies_chunk_mutex_);
          while (TakeAndCopy(false, copies, bytes)) {
          }
        }
        copies_thread_n_.fetch_add(copies, std::memory_order_relaxed);
        copies_thread_bytes_.fetch_add(bytes, std::memory_order_relaxed);
        continue;
      }
      std::unique_lock<std::mutex> latch(copies_mutex_);
      if (copies_waiting_) {
        done_copies_cv_.notify_one();
      }
      copies_sleeping_ = true;
      copies_cv_.wait(latch, [this] { return copies_stop_ || HasCopiesNoTake(); });
      copies_sleeping_ = false;
      if (copies_stop_ && !HasCopiesNoTake()) {
        return;
      }
    }
  }

  static bool ResolveFetchAuditEnabled() {
    static const bool enabled = [] {
      const char* value = std::getenv("MASSEFFECT_NATIVE_AUDIT_RESOLVE_FETCH");
      return value && std::strcmp(value, "1") == 0;
    }();
    return enabled;
  }

  void AuditFetchResolved(uint32_t base, const uint32_t* fetch, const ImageNative& image) {
    if (!ResolveFetchAuditEnabled()) return;
    if (me_resolve_fetch_contracts_.size() >= 256) {
      if (!me_resolve_fetch_cap_logged_) {
        me_resolve_fetch_cap_logged_ = true;
        REXLOG_INFO("[native] resolved fetch audit reached 256-contract cap at frame {}; "
                    "later absence of contracts is not evidence of matching layouts", frame_);
      }
      return;
    }
    const uint32_t guest_format = fetch[1] & 63u;
    const uint32_t width = (fetch[2] & 8191u) + 1;
    const uint32_t height = ((fetch[2] >> 13) & 8191u) + 1;
    const auto base_format = [](uint32_t value) {
      return uint32_t(rex::graphics::GetBaseFormat(rex::graphics::xenos::TextureFormat(value)));
    };
    const uint32_t contract[] = {base, guest_format, image.resolved_guest_format,
        uint32_t(image.format), width, height, image.width, image.height,
        me_resolve_fetch_vs_, uint32_t(me_resolve_fetch_ps_), me_resolve_fetch_sampler_,
        fetch[0], fetch[1], fetch[2], fetch[3], fetch[4], fetch[5]};
    if (!me_resolve_fetch_contracts_.insert(XXH3_64bits(contract, sizeof(contract))).second) return;
    REXLOG_INFO("[native] resolved fetch contract frame {} VS n{} PS n{} sampler {}: "
                "base {:08X}, fetch guest {} {}x{} pitch {}, latest resolve guest {} "
                "host {} {}x{}, exact guest-format match {}, SDK base-format match {}, "
                "logical extent match {}, swizzle {:03X}, endian {}; "
                "diagnostic only, no reinterpretation or correction",
                frame_, me_resolve_fetch_vs_, me_resolve_fetch_ps_, me_resolve_fetch_sampler_,
                base, guest_format, width, height, ((fetch[0] >> 22) & 511u) << 5,
                image.resolved_guest_format, uint32_t(image.format), image.width, image.height,
                guest_format == image.resolved_guest_format,
                image.resolved_guest_format < 64 && base_format(guest_format) == base_format(image.resolved_guest_format),
                width == image.width && height == image.height,
                (fetch[3] >> 1) & 4095u, (fetch[1] >> 6) & 3u);
  }

  static bool PayloadAuditEnabled() {
    static const bool enabled = [] {
      const char* value = std::getenv("MASSEFFECT_NATIVE_AUDIT_PAYLOAD_STABILITY");
      return value && std::strcmp(value, "1") == 0;
    }();
    return enabled;
  }

  bool StartPayloadAudit(uint32_t kind, uint64_t bytes) {
    if (!PayloadAuditEnabled() || !me_payload_hdr_ || !bytes) return false;
    constexpr uint64_t kByteCap = 128ull << 20;
    if (me_payload_checked_[kind] >= 256 || bytes > kByteCap - me_payload_bytes_[kind]) {
      if (++me_payload_skipped_[kind] == 1) ReportPayloadAudit("limit/oversized");
      return false;
    }
    ++me_payload_checked_[kind];
    me_payload_bytes_[kind] += bytes;
    return true;
  }

  void ReportPayloadAudit(const char* reason) {
    if (!PayloadAuditEnabled()) return;
    REXLOG_INFO("[native] payload stability {}: texture levels {} / {} bytes, source changes {}, "
                "staged disagreements {}, cap skips {}; vertex copies {} / {} bytes, source changes {}, "
                "staged disagreements {}, cap skips {}; independent caps 256/128MiB, afterHDR {}, "
                "full USED bytes only, invalid audit ranges {}; no coverage of async vertices, texture cache hits, "
                "cache fingerprint-to-level gaps, worker snapshots, 3D textures or LOAD_ALU; "
                "zero discrepancies is not proof of no data races",
                reason, me_payload_checked_[0], me_payload_bytes_[0], me_payload_changed_[0],
                me_payload_staged_[0], me_payload_skipped_[0], me_payload_checked_[1], me_payload_bytes_[1],
                me_payload_changed_[1], me_payload_staged_[1], me_payload_skipped_[1], me_payload_hdr_,
                me_payload_invalid_);
  }

  void FinalizePayloadAudit(uint32_t kind, uint64_t address, uint64_t bytes,
                             uint64_t before, uint64_t after, uint64_t staged) {
    if (before != after) ++me_payload_changed_[kind];
    if (staged != before || staged != after) ++me_payload_staged_[kind];
    if ((before != after || staged != before || staged != after) && ++me_payload_logged_[kind] <= 8) {
      REXLOG_WARN("[native] payload stability {} discrepancy: address {:08X}, {} full used bytes, "
                  "frame {} VS {} PS {}, before {:016X} staged {:016X} after {:016X}; measurement only",
                  kind ? "vertex" : "texture-level", address, bytes, frame_, me_payload_vs_,
                  me_payload_ps_, before, staged, after);
    }
    if (me_payload_checked_[kind] == 1 || me_payload_checked_[kind] % 32 == 0)
      ReportPayloadAudit("coverage");
  }

  bool DedupeStillUploaded(const uint8_t* uploaded, const uint8_t* current, uint32_t bytes, const char* what) {
    ++dedupe_checked_;
    if (std::memcmp(uploaded, current, bytes) == 0) return true;
    ::me::native::VerifyDifference();
    dedupe_failed_ = true;
    REXLOG_ERROR("[native] DIFFERENCE: deduplicated {} constants ({} bytes) differ from the block still bound; "
                 "banjo_ring_constants_dedupe off for the session", what, bytes);
    return false;
  }

  void AuditCacheConstants(bool vs, uint32_t shader, uint64_t generation,
                              const uint32_t* current, VkDeviceSize offset, uint32_t bytes) {
    static const bool enabled = [] {
      const char* value = std::getenv("MASSEFFECT_NATIVE_AUDIT_CONSTANT_CACHE");
      return value && std::strcmp(value, "1") == 0;
    }();
    constexpr uint64_t kLimit = 20000;
    if (!enabled || !me_constant_audit_hdr_ || !bytes ||
        me_constant_audit_checked_[0] + me_constant_audit_checked_[1] >= kLimit) return;
    const uint32_t bank = vs ? 0 : 1;
    if (offset > used_upload_ || bytes > used_upload_ - offset) {
      REXLOG_ERROR("[native] constant cache audit invalid {} offset {} bytes {} used {}",
                   vs ? "VS" : "PS", offset, bytes, used_upload_);
      return;
    }
    ++me_constant_audit_checked_[bank];
    me_constant_audit_bytes_[bank] += bytes;
    const uint8_t* uploaded = upload_data_ + offset;
    if (std::memcmp(uploaded, current, bytes) != 0) {
      if (++me_constant_audit_mismatches_[bank] <= 8) {
        uint32_t word = 0, previous = 0;
        for (; word < bytes / 4; ++word) {
          std::memcpy(&previous, uploaded + word * 4, 4);
          if (previous != current[word]) break;
        }
        REXLOG_WARN("[native] constant cache MISMATCH {} n{} generation {} epoch {} "
                    "c{}.{} uploaded {:08X} current {:08X} bytes {}",
                    vs ? "VS" : "PS", shader, generation, epoch_upload_, word / 4,
                    word % 4, previous, current[word], bytes);
      }
    }
    const uint64_t checked = me_constant_audit_checked_[0] + me_constant_audit_checked_[1];
    if (checked == 1 || (checked & 2047) == 0 || checked == kLimit) {
      REXLOG_INFO("[native] constant cache audit after HDR: VS {} comparisons / {} mismatches / {} bytes; "
                  "PS {} comparisons / {} mismatches / {} bytes; limit {}{}",
                  me_constant_audit_checked_[0], me_constant_audit_mismatches_[0], me_constant_audit_bytes_[0],
                  me_constant_audit_checked_[1], me_constant_audit_mismatches_[1], me_constant_audit_bytes_[1],
                  kLimit, checked == kLimit ? " reached" : "");
    }
  }

  bool Reserve(VkDeviceSize bytes, VkDeviceSize alignment, VkDeviceSize& offset) {
    const VkDeviceSize start = (used_upload_ + alignment - 1) & ~(alignment - 1);
    if (start + bytes > kUploadSize) {
      offset = 0;
      return false;
    }
    offset = start;
    used_upload_ = start + bytes;
    megabytes_bytes_ += bytes;
    return true;
  }

  bool ReserveMultiple(VkDeviceSize bytes, VkDeviceSize multiple, VkDeviceSize& offset) {
    const VkDeviceSize start = (used_upload_ + multiple - 1) / multiple * multiple;
    if (start + bytes > kUploadSize) {
      offset = 0;
      return false;
    }
    offset = start;
    used_upload_ = start + bytes;
    megabytes_bytes_ += bytes;
    return true;
  }

  static std::filesystem::path PathFilePipelines() {
    static const char* const diagnostic_path = std::getenv("MASSEFFECT_NATIVE_PIPELINE_CACHE_PATH");
    if (diagnostic_path && *diagnostic_path) return std::filesystem::path(diagnostic_path);
    if (REXCVAR_GET(masseffect_cold_startup))
      return rex::filesystem::GetExecutableFolder() / kFolderCache / "cold.bin";
    return rex::filesystem::GetExecutableFolder() / kFolderCache / kFilePipelines;
  }

  static void ReadWholeFile(const std::filesystem::path& path, std::vector<uint8_t>& data) {
    std::ifstream file(path, std::ios::binary | std::ios::ate);
    const std::streamoff bytes = file ? std::streamoff(file.tellg()) : 0;
    if (bytes > 0 && bytes < (std::streamoff(256) << 20)) {
      data.resize(size_t(bytes));
      file.seekg(0);
      if (!file.read(reinterpret_cast<char*>(data.data()), std::streamsize(bytes))) {
        data.clear();
      }
    }
  }

  static constexpr uint32_t kPipelineCacheEpoch = 3;
  static uint64_t TagPackageShaders() {
    const char* lib = std::getenv("MASSEFFECT_SHADER_LIBRARY");
    const std::filesystem::path path =
        lib && *lib ? std::filesystem::path(lib) : rex::filesystem::GetExecutableFolder() / "banjo_shaders.mesp";
    std::ifstream file(path, std::ios::binary | std::ios::ate);
    if (!file) return 0;
    uint8_t identity[36] = {};
    const uint64_t size = uint64_t(std::streamoff(file.tellg()));
    std::memcpy(identity, &size, sizeof(size));
    file.seekg(0);
    if (!file.read(reinterpret_cast<char*>(identity + 8), 24)) return 0;
    std::memcpy(identity + 32, &kPipelineCacheEpoch, sizeof(kPipelineCacheEpoch));
    const uint64_t tag = XXH3_64bits(identity, sizeof(identity));
    return tag ? tag : 1;
  }

  void ReadFilePipelines(std::vector<uint8_t>& cache, std::vector<uint8_t>& list) {
    package_tag_ = TagPackageShaders();
    std::ifstream file(PathFilePipelines(), std::ios::binary | std::ios::ate);
    const uint64_t size = file ? uint64_t(std::streamoff(file.tellg())) : 0;
    if (size) {
      uint8_t header[kHeaderFilePipelines] = {};
      uint32_t magic = 0;
      uint32_t version = 0;
      uint64_t bytes_list = 0;
      uint64_t bytes_cache = 0;
      uint64_t tag = 0;
      file.seekg(0);
      if (size >= kHeaderFilePipelinesV1 &&
          file.read(reinterpret_cast<char*>(header),
                    std::streamsize(size >= kHeaderFilePipelines ? kHeaderFilePipelines : kHeaderFilePipelinesV1))) {
        std::memcpy(&magic, header, 4);
        std::memcpy(&version, header + 4, 4);
        std::memcpy(&bytes_list, header + 8, 8);
        std::memcpy(&bytes_cache, header + 16, 8);
        if (version == kVersionFilePipelines) std::memcpy(&tag, header + 24, 8);
      }
      const uint64_t header_bytes = version == 1 ? kHeaderFilePipelinesV1 : kHeaderFilePipelines;
      if (magic != kMagicFilePipelines || (version != 1 && version != kVersionFilePipelines) ||
          bytes_list > size || bytes_cache > size || header_bytes + bytes_list + bytes_cache != size) {
        REXLOG_WARN("[native] C6: pipeline file from another version or damaged: starting from scratch");
        return;
      }
      if (bytes_list <= kHeaderList + kMaxRegistersList * sizeof(RegisterPipeline)) {
        list.resize(size_t(bytes_list));
        file.seekg(std::streamoff(header_bytes));
        if (!file.read(reinterpret_cast<char*>(list.data()), std::streamsize(bytes_list))) list.clear();
      }
      bytes_cache_file_ = bytes_cache;
      if (version != kVersionFilePipelines) retag_file_ = true;
      if (version == kVersionFilePipelines && tag && package_tag_ && tag != package_tag_) {
        cache_left_out_ = "it was built with another shader package or an older way of building pipelines";
      } else if (bytes_cache > (uint64_t(REXCVAR_GET(banjo_pipeline_cache_max_mb)) << 20)) {
        cache_left_out_ = "it is larger than banjo_pipeline_cache_max_mb";
      }
      if (cache_left_out_ || !bytes_cache) return;
      try {
        cache.resize(size_t(bytes_cache));
      } catch (const std::exception&) {
        cache_left_out_ = "there was no memory to read it";
        std::vector<uint8_t>().swap(cache);
        return;
      }
      file.seekg(std::streamoff(header_bytes + bytes_list));
      if (!file.read(reinterpret_cast<char*>(cache.data()), std::streamsize(bytes_cache))) {
        std::vector<uint8_t>().swap(cache);
        cache_left_out_ = "it could not be read";
      }
      return;
    }
    const char* const diagnostic_path = std::getenv("MASSEFFECT_NATIVE_PIPELINE_CACHE_PATH");
    if (diagnostic_path && *diagnostic_path) return;
    const std::filesystem::path folder = rex::filesystem::GetExecutableFolder();
    ReadWholeFile(folder / kFileCacheOld, cache);
    ReadWholeFile(folder / kFileOldList, list);
    old_files_ = !cache.empty() || !list.empty();
  }

  void LoadCachePipelines() {
    const auto& ifn = vulkan_device_->vulkan_instance()->functions();
    const auto create = reinterpret_cast<FnCreateCachePipelines>(
        deferred::Proc(ifn.vkGetDeviceProcAddr, device_, "vkCreatePipelineCache"));
    data_cache_ = reinterpret_cast<FnDataCachePipelines>(
        deferred::Proc(ifn.vkGetDeviceProcAddr, device_, "vkGetPipelineCacheData"));
    destroy_cache_ = reinterpret_cast<FnDestroyCachePipelines>(
        deferred::Proc(ifn.vkGetDeviceProcAddr, device_, "vkDestroyPipelineCache"));
    if (!create || !data_cache_ || !destroy_cache_) {
      REXLOG_WARN("[native] C6: no pipeline cache (the driver does not provide its functions)");
      return;
    }
    const std::filesystem::path path = PathFilePipelines();
    std::vector<uint8_t> data;
    ReadFilePipelines(data, read_list_);
    VkPipelineCacheCreateInfo info{};
    info.sType = VK_STRUCTURE_TYPE_PIPELINE_CACHE_CREATE_INFO;
    info.initialDataSize = data.size();
    info.pInitialData = data.empty() ? nullptr : data.data();
    cache_from_file_ = !data.empty();
    if (create(device_, &info, nullptr, &cache_pipelines_) != VK_SUCCESS) {
      cache_from_file_ = false;
      info.initialDataSize = 0;
      info.pInitialData = nullptr;
      data.clear();
      if (create(device_, &info, nullptr, &cache_pipelines_) != VK_SUCCESS) {
        cache_pipelines_ = VK_NULL_HANDLE;
      }
    }
    bytes_cache_saved_ = data.size();
    cache_saved_ = std::chrono::steady_clock::now();
    REXLOG_INFO("[native] C6: pipeline cache {} ({} KB read from {}{})",
                cache_pipelines_ != VK_NULL_HANDLE ? "active" : "not available",
                data.size() >> 10, path.string(), old_files_ ? ", from the two earlier files" : "");
    if (cache_left_out_) {
      REXLOG_WARN("[native] C6: the file's {} KB of pipeline cache were left out because {} (shader package tag "
                  "{:016X}, banjo_pipeline_cache_max_mb = {}): this session starts with an empty cache",
                  bytes_cache_file_ >> 10, cache_left_out_, package_tag_, REXCVAR_GET(banjo_pipeline_cache_max_mb));
    }
    if (cache_left_out_ || retag_file_) {
      pipelines_no_save_ = 1;
      list_no_save_ = 1;
    }
    if (old_files_) {
      bytes_cache_saved_ = 0;
      pipelines_no_save_ = 1;
      list_no_save_ = 1;
    }
    LoadPipelinesList();
  }

  void SaveCachePipelines() {
    cache_saved_ = std::chrono::steady_clock::now();
    std::vector<uint8_t> list;
    if (list_no_save_) {
      list_no_save_ = 0;
      list = SerializePipelinesList();
    }
    const bool cache_wanted = pipelines_no_save_ != 0 && cache_pipelines_ != VK_NULL_HANDLE;
    pipelines_no_save_ = 0;
    if (!cache_wanted && list.empty()) {
      return;
    }
    std::lock_guard<std::mutex> latch(writer_mutex_);
    if (!writer_cache_.joinable()) {
      writer_cache_ = std::thread([this] {
        rex::thread::set_current_thread_name("MASSEFFECT cache de pipelines");
        WriterCacheMain();
      });
    }
    if (cache_wanted) {
      writer_cache_wanted_ = true;
    }
    if (!list.empty()) {
      writer_list_ = std::move(list);
    }
    pending_writer_ = true;
    writer_warning_.notify_one();
  }

  void WriterCacheMain() {
    std::vector<uint8_t> data;
    std::vector<uint8_t> list;
    for (;;) {
      bool cache_wanted = false;
      {
        std::unique_lock<std::mutex> latch(writer_mutex_);
        writer_warning_.wait(latch, [this] { return pending_writer_ || writer_stop_; });
        if (!pending_writer_) {
          return;
        }
        cache_wanted = writer_cache_wanted_;
        writer_cache_wanted_ = false;
        list = std::move(writer_list_);
        writer_list_ = {};
        pending_writer_ = false;
      }
      std::vector<uint8_t>().swap(data);
      size_t bytes = 0;
      const bool has_cache = cache_pipelines_ != VK_NULL_HANDLE &&
                             data_cache_(device_, cache_pipelines_, &bytes, nullptr) == VK_SUCCESS && bytes;
      const bool cache_grew = cache_wanted && has_cache && bytes != bytes_cache_saved_;
      if (!cache_grew && list.empty()) {
        continue;
      }
      if (!list.empty()) {
        written_list_ = std::move(list);
      }
      if (has_cache) {
        try {
          data.resize(bytes);
        } catch (const std::exception&) {
          std::vector<uint8_t>().swap(data);
          REXLOG_WARN("[native] C6: no memory for the {} KB of the pipeline cache: not saved this time (the file "
                      "on disk stays as it is)", bytes >> 10);
          continue;
        }
        const VkResult result = data_cache_(device_, cache_pipelines_, &bytes, data.data());
        if ((result != VK_SUCCESS && result != VK_INCOMPLETE) || !bytes) {
          continue;
        }
        data.resize(bytes);
        bytes_cache_saved_ = bytes;
      }
      written_cache_ = std::move(data);
      WriteFilePipelines();
      std::vector<uint8_t>().swap(written_cache_);
    }
  }

  void WriteFilePipelines() {
    const auto before = std::chrono::steady_clock::now();
    const std::filesystem::path path = PathFilePipelines();
    std::error_code error;
    std::filesystem::create_directories(path.parent_path(), error);
    std::filesystem::path temporal = path;
    temporal += ".tmp";
    {
      const uint32_t magic = kMagicFilePipelines;
      const uint32_t version = kVersionFilePipelines;
      const uint64_t bytes_list = written_list_.size();
      const uint64_t bytes_cache = written_cache_.size();
      std::ofstream file(temporal, std::ios::binary | std::ios::trunc);
      if (!file || !file.write(reinterpret_cast<const char*>(&magic), 4) ||
          !file.write(reinterpret_cast<const char*>(&version), 4) ||
          !file.write(reinterpret_cast<const char*>(&bytes_list), 8) ||
          !file.write(reinterpret_cast<const char*>(&bytes_cache), 8) ||
          !file.write(reinterpret_cast<const char*>(&package_tag_), 8) ||
          !file.write(reinterpret_cast<const char*>(written_list_.data()), std::streamsize(bytes_list)) ||
          !file.write(reinterpret_cast<const char*>(written_cache_.data()), std::streamsize(bytes_cache))) {
        return;
      }
    }
    error.clear();
    std::filesystem::rename(temporal, path, error);
    if (error) {
      std::filesystem::remove(path, error);
      std::filesystem::rename(temporal, path, error);
    }
    if (!error && old_files_) {
      const std::filesystem::path folder = rex::filesystem::GetExecutableFolder();
      std::error_code no_importance;
      std::filesystem::remove(folder / kFileCacheOld, no_importance);
      std::filesystem::remove(folder / kFileOldList, no_importance);
      old_files_ = false;
    }
    if (saved_cache_++ < 8) {
      REXLOG_INFO("[native] C6: pipelines saved ({} KB of cache and {} in the prewarm list, in {} ms, from "
                  "its thread{})",
                  written_cache_.size() >> 10,
                  written_list_.size() >= kHeaderList
                      ? (written_list_.size() - kHeaderList) / sizeof(RegisterPipeline)
                      : 0,
                  std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - before)
                      .count(),
                  error ? ", could not rename" : "");
    }
  }

  void StopWriterCache() {
    {
      std::lock_guard<std::mutex> latch(writer_mutex_);
      writer_stop_ = true;
      writer_warning_.notify_one();
    }
    if (writer_cache_.joinable()) {
      writer_cache_.join();
    }
  }

  bool CreateUpload() {
    for (BufferUpload& s : uploads_) {
      const bool created = CreateBufferUpload();
      s = {upload_, upload_memory_, upload_real_size_, upload_data_, upload_address_};
      upload_ = VK_NULL_HANDLE;
      upload_memory_ = VK_NULL_HANDLE;
      upload_data_ = nullptr;
      if (!created) {
        return false;
      }
    }
    const auto& types = vulkan_device_->memory_types();
    REXLOG_INFO("[native] C6: upload buffer in memory type {} ({}, {}; masseffect_native_upload_memory = {})",
                upload_type_, ((types.host_cached >> upload_type_) & 1) ? "with CPU cache" : "without CPU cache",
                coherent_upload_ ? "coherent, no publishing needed" : "published before submitting",
                REXCVAR_GET(masseffect_native_upload_memory));
    MeasureMemoryUpload();
    CreateSharedSeparate();
    CreatePersistArena();
    UseSlot(0);
    return true;
  }

  void CreatePersistArena() {
    persist_ready_ = false;
    if (!banjo::EnhancementActive(banjo::EnhancementGroup::kCpu, REXCVAR_GET(banjo_ring_vertex_persistent)) ||
        !REXCVAR_GET(masseffect_native_dedupe_vertices) || active_copies_) {
      REXLOG_INFO("[native] persistent vertices (banjo_ring_vertex_persistent): off");
      return;
    }
    const VkDeviceSize size = VkDeviceSize(REXCVAR_GET(banjo_ring_vertex_persistent_mb)) << 20;
    VkBufferCreateInfo info{};
    info.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
    info.size = size;
    info.usage = VK_BUFFER_USAGE_VERTEX_BUFFER_BIT | VK_BUFFER_USAGE_INDEX_BUFFER_BIT;
    info.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    const auto fail = [this](const char* what) {
      if (persist_data_) dfn_.vkUnmapMemory(device_, persist_memory_);
      if (persist_buffer_ != VK_NULL_HANDLE) dfn_.vkDestroyBuffer(device_, persist_buffer_, nullptr);
      if (persist_memory_ != VK_NULL_HANDLE) dfn_.vkFreeMemory(device_, persist_memory_, nullptr);
      persist_data_ = nullptr;
      persist_buffer_ = VK_NULL_HANDLE;
      persist_memory_ = VK_NULL_HANDLE;
      REXLOG_WARN("[native] persistent vertices (banjo_ring_vertex_persistent): {}; vertices are copied as before", what);
    };
    if (dfn_.vkCreateBuffer(device_, &info, nullptr, &persist_buffer_) != VK_SUCCESS) return fail("no buffer");
    VkMemoryRequirements requirements;
    dfn_.vkGetBufferMemoryRequirements(device_, persist_buffer_, &requirements);
    const auto& types = vulkan_device_->memory_types();
    persist_type_ = UINT32_MAX;
    const int32_t preference = REXCVAR_GET(masseffect_native_upload_memory);
    if (preference == 1 || preference == 2) {
      const uint32_t visible = requirements.memoryTypeBits & types.host_visible;
      uint32_t type = 0;
      if (rex::bit_scan_forward(visible & (preference == 1 ? types.host_cached : ~types.host_cached), &type)) {
        persist_type_ = type;
      }
    }
    if (persist_type_ == UINT32_MAX) {
      persist_type_ = rex::ui::vulkan::util::ChooseMemoryType(types, requirements.memoryTypeBits,
                                                              rex::ui::vulkan::util::MemoryPurpose::kUpload);
    }
    if (persist_type_ == UINT32_MAX) return fail("no memory type");
    persist_coherent_ = (types.host_coherent >> persist_type_) & 0x1;
    VkMemoryAllocateInfo reserve{};
    reserve.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
    reserve.allocationSize = requirements.size;
    reserve.memoryTypeIndex = persist_type_;
    if (dfn_.vkAllocateMemory(device_, &reserve, nullptr, &persist_memory_) != VK_SUCCESS) return fail("no memory");
    persist_real_size_ = requirements.size;
    if (dfn_.vkBindBufferMemory(device_, persist_buffer_, persist_memory_, 0) != VK_SUCCESS) return fail("no bind");
    void* mapped = nullptr;
    if (dfn_.vkMapMemory(device_, persist_memory_, 0, VK_WHOLE_SIZE, 0, &mapped) != VK_SUCCESS) return fail("no map");
    persist_data_ = static_cast<uint8_t*>(mapped);
    persist_.Configure(size, uint32_t(kSlotsOfWork));
    persist_ready_ = true;
    persist_submitted_ = REXCVAR_GET(banjo_ring_vertex_persistent_submitted);
    REXLOG_INFO("[native] persistent vertices (banjo_ring_vertex_persistent): on, {} MB in memory type {} ({}, {})",
                size >> 20, persist_type_, ((types.host_cached >> persist_type_) & 1) ? "with CPU cache" : "without CPU cache",
                persist_coherent_ ? "coherent" : "published before submitting");
  }

  void CreateSharedSeparate() {
    shared_separate_ = false;
    if (!REXCVAR_GET(masseffect_shared_native_cache)) {
      REXLOG_INFO("[native] C6: shared constants in the upload buffer (masseffect_shared_native_cache = false)");
      return;
    }
    const auto& types = vulkan_device_->memory_types();
    for (BufferUpload& c : shared_bufs_) {
      VkBufferCreateInfo info{};
      info.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
      info.size = kSharedSize;
      info.usage = VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT;
      info.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
      if (dfn_.vkCreateBuffer(device_, &info, nullptr, &c.buffer) != VK_SUCCESS) {
        REXLOG_WARN("[native] C6: could not create the shared-constants buffer; they go in the upload buffer");
        return;
      }
      VkMemoryRequirements requirements;
      dfn_.vkGetBufferMemoryRequirements(device_, c.buffer, &requirements);
      uint32_t type = 0;
      if (!rex::bit_scan_forward(requirements.memoryTypeBits & types.host_visible & types.host_cached, &type)) {
        REXLOG_WARN("[native] C6: no visible memory with CPU cache; shared constants go in the upload buffer");
        return;
      }
      VkMemoryAllocateInfo reserve{};
      reserve.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
      reserve.allocationSize = requirements.size;
      reserve.memoryTypeIndex = type;
      if (dfn_.vkAllocateMemory(device_, &reserve, nullptr, &c.memory) != VK_SUCCESS ||
          dfn_.vkBindBufferMemory(device_, c.buffer, c.memory, 0) != VK_SUCCESS) {
        REXLOG_WARN("[native] C6: could not allocate the shared-constants buffer; they go in the upload buffer");
        return;
      }
      void* mapped = nullptr;
      if (dfn_.vkMapMemory(device_, c.memory, 0, VK_WHOLE_SIZE, 0, &mapped) != VK_SUCCESS) {
        REXLOG_WARN("[native] C6: could not map the shared-constants buffer; they go in the upload buffer");
        return;
      }
      c.data = static_cast<uint8_t*>(mapped);
      c.real_size = requirements.size;
      shared_type_ = type;
    }
    shared_coherent_ = (types.host_coherent >> shared_type_) & 0x1;
    shared_separate_ = true;
    REXLOG_INFO("[native] C6: shared constants separate, in memory type {} (with CPU cache, {}), {} MB "
                "per slot",
                shared_type_, shared_coherent_ ? "coherent" : "published before submitting",
                kSharedSize >> 20);
  }

  bool CreateBufferUpload() {
    VkBufferCreateInfo info{};
    info.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
    info.size = kUploadSize;
    info.usage = VK_BUFFER_USAGE_VERTEX_BUFFER_BIT | VK_BUFFER_USAGE_INDEX_BUFFER_BIT |
                 VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_SRC_BIT |
                 VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT | VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT;
    info.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    if (dfn_.vkCreateBuffer(device_, &info, nullptr, &upload_) != VK_SUCCESS) {
      return false;
    }
    VkMemoryRequirements requirements;
    dfn_.vkGetBufferMemoryRequirements(device_, upload_, &requirements);
    const auto& types = vulkan_device_->memory_types();
    upload_type_ = UINT32_MAX;
    const int32_t preference = REXCVAR_GET(masseffect_native_upload_memory);
    if (preference == 1 || preference == 2) {
      const uint32_t visible = requirements.memoryTypeBits & types.host_visible;
      uint32_t type = 0;
      if (rex::bit_scan_forward(visible & (preference == 1 ? types.host_cached : ~types.host_cached), &type)) {
        upload_type_ = type;
      }
    }
    if (upload_type_ == UINT32_MAX) {
      upload_type_ = rex::ui::vulkan::util::ChooseMemoryType(types, requirements.memoryTypeBits,
                                                             rex::ui::vulkan::util::MemoryPurpose::kUpload);
    }
    if (upload_type_ == UINT32_MAX) {
      return false;
    }
    coherent_upload_ = (vulkan_device_->memory_types().host_coherent >> upload_type_) & 0x1;
    VkMemoryAllocateFlagsInfo flags{};
    flags.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_FLAGS_INFO;
    flags.flags = VK_MEMORY_ALLOCATE_DEVICE_ADDRESS_BIT;
    VkMemoryAllocateInfo reserve{};
    reserve.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
    reserve.pNext = &flags;
    reserve.allocationSize = requirements.size;
    reserve.memoryTypeIndex = upload_type_;
    if (dfn_.vkAllocateMemory(device_, &reserve, nullptr, &upload_memory_) != VK_SUCCESS) {
      return false;
    }
    upload_real_size_ = requirements.size;
    if (dfn_.vkBindBufferMemory(device_, upload_, upload_memory_, 0) != VK_SUCCESS) {
      return false;
    }
    void* mapped = nullptr;
    if (dfn_.vkMapMemory(device_, upload_memory_, 0, VK_WHOLE_SIZE, 0, &mapped) != VK_SUCCESS) {
      return false;
    }
    upload_data_ = static_cast<uint8_t*>(mapped);
    VkBufferDeviceAddressInfo address{};
    address.sType = VK_STRUCTURE_TYPE_BUFFER_DEVICE_ADDRESS_INFO;
    address.buffer = upload_;
    upload_address_ = buffer_address_(device_, &address);
    return upload_address_ != 0;
  }

  void MeasureMemoryUpload() {
    if (!REXCVAR_GET(masseffect_native_diag_memory_upload)) {
      return;
    }
    constexpr VkDeviceSize kBytes = VkDeviceSize(8) << 20;
    std::vector<uint8_t> source(static_cast<size_t>(kBytes));
    for (size_t i = 0; i < source.size(); ++i) {
      source[i] = uint8_t((i * 131) ^ (i >> 11));
    }
    const auto& types = vulkan_device_->memory_types();
    std::string report;
    for (uint32_t type = 0; type < 32; ++type) {
      if (!((types.host_visible >> type) & 1)) {
        continue;
      }
      VkMemoryAllocateInfo reserve{};
      reserve.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
      reserve.allocationSize = kBytes;
      reserve.memoryTypeIndex = type;
      VkDeviceMemory memory = VK_NULL_HANDLE;
      if (dfn_.vkAllocateMemory(device_, &reserve, nullptr, &memory) != VK_SUCCESS) {
        continue;
      }
      void* mapped = nullptr;
      if (dfn_.vkMapMemory(device_, memory, 0, VK_WHOLE_SIZE, 0, &mapped) == VK_SUCCESS) {
        using Clock = std::chrono::steady_clock;
        std::memcpy(mapped, source.data(), size_t(kBytes));
        const auto before = Clock::now();
        std::memcpy(mapped, source.data(), size_t(kBytes));
        const auto copied = Clock::now();
        const bool coherent = (types.host_coherent >> type) & 1;
        if (!coherent) {
          VkMappedMemoryRange range{};
          range.sType = VK_STRUCTURE_TYPE_MAPPED_MEMORY_RANGE;
          range.memory = memory;
          range.size = VK_WHOLE_SIZE;
          dfn_.vkFlushMappedMemoryRanges(device_, 1, &range);
        }
        const auto published = Clock::now();
        const double seconds = std::chrono::duration<double>(copied - before).count();
        report += fmt::format(
            "{}type {} ({}{}): {:.0f} MB/s{}", report.empty() ? "" : "; ", type,
            ((types.host_cached >> type) & 1) ? "with CPU cache" : "without CPU cache", coherent ? ", coherent" : "",
            seconds > 0 ? 8.0 / seconds : 0.0,
            coherent ? std::string()
                      : fmt::format(", publish {:.2f} ms",
                                    std::chrono::duration<double, std::milli>(published - copied).count()));
        dfn_.vkUnmapMemory(device_, memory);
      }
      dfn_.vkFreeMemory(device_, memory, nullptr);
    }
    REXLOG_INFO("[native] C6: CPU write speed per memory type (8 MB): {}",
                report.empty() ? std::string("no measurable types") : report);
  }

  bool CreateDescriptors() {
    static constexpr VkDescriptorType kTypes[4] = {
        VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE,
        VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, VK_DESCRIPTOR_TYPE_SAMPLER};
    const VkDescriptorBindingFlags flags_binding =
        VK_DESCRIPTOR_BINDING_PARTIALLY_BOUND_BIT | VK_DESCRIPTOR_BINDING_UPDATE_AFTER_BIND_BIT |
        VK_DESCRIPTOR_BINDING_UPDATE_UNUSED_WHILE_PENDING_BIT;
    const auto get_layout_support = reinterpret_cast<PFN_vkGetDescriptorSetLayoutSupport>(
        deferred::Proc(vulkan_device_->vulkan_instance()->functions().vkGetDeviceProcAddr, device_, "vkGetDescriptorSetLayoutSupport"));
    if (!get_layout_support) return false;
    for (uint32_t i = 0; i < 4; ++i) {
      VkDescriptorSetLayoutBinding binding{};
      binding.binding = 0;
      binding.descriptorType = kTypes[i];
      binding.descriptorCount = kCapacityHeap[i];
      binding.stageFlags = VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT;
      VkDescriptorSetLayoutBindingFlagsCreateInfo flags{};
      flags.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_BINDING_FLAGS_CREATE_INFO;
      flags.bindingCount = 1;
      flags.pBindingFlags = &flags_binding;
      VkDescriptorSetLayoutCreateInfo info{};
      info.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO;
      info.pNext = &flags;
      info.flags = VK_DESCRIPTOR_SET_LAYOUT_CREATE_UPDATE_AFTER_BIND_POOL_BIT;
      info.bindingCount = 1;
      info.pBindings = &binding;
      VkDescriptorSetLayoutSupport support{};
      support.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_SUPPORT;
      for (;;) {
        get_layout_support(device_, &info, &support);
        if (support.supported) break;
        if (binding.descriptorCount <= 1) {
          REXLOG_ERROR("[native] descriptor heap {} is unsupported", i);
          return false;
        }
        binding.descriptorCount /= 2;
      }
      REXLOG_INFO("[native] descriptor heap {}: {} supported entries (requested {})",
                  i, binding.descriptorCount, kCapacityHeap[i]);
      if (dfn_.vkCreateDescriptorSetLayout(device_, &info, nullptr, &layouts_[i]) != VK_SUCCESS) {
        return false;
      }
      heaps_[i].capacity = binding.descriptorCount;
    }
    const VkDescriptorPoolSize sizes[2] = {
        {VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE,
         heaps_[0].capacity + heaps_[1].capacity + heaps_[2].capacity},
        {VK_DESCRIPTOR_TYPE_SAMPLER, heaps_[3].capacity}};
    VkDescriptorPoolCreateInfo info_pool{};
    info_pool.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO;
    info_pool.flags = VK_DESCRIPTOR_POOL_CREATE_UPDATE_AFTER_BIND_BIT;
    info_pool.maxSets = 4;
    info_pool.poolSizeCount = 2;
    info_pool.pPoolSizes = sizes;
    if (dfn_.vkCreateDescriptorPool(device_, &info_pool, nullptr, &pool_) != VK_SUCCESS) {
      return false;
    }
    VkDescriptorSetAllocateInfo reserve{};
    reserve.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
    reserve.descriptorPool = pool_;
    reserve.descriptorSetCount = 4;
    reserve.pSetLayouts = layouts_.data();
    if (dfn_.vkAllocateDescriptorSets(device_, &reserve, sets_.data()) != VK_SUCCESS) {
      return false;
    }
    use_ubo_ = REXCVAR_GET(masseffect_native_constants_ubo);
    if (!use_ubo_) {
      REXLOG_WARN("[native] C6: masseffect_native_constants_ubo = false ignored: the banjo-nx shader library "
                  "always reads its constants through the dynamic UBOs");
      use_ubo_ = true;
    }
    cache_between_frames_ = REXCVAR_GET(masseffect_native_cache_textures_between_frames);
    REXLOG_INFO("[native] C6: texture caches across frames (masseffect_native_cache_textures_between_frames) = {}",
                cache_between_frames_ ? "YES" : "no");
    mipmaps_ = REXCVAR_GET(masseffect_native_mipmaps);
    REXLOG_INFO("[native] C3: texture mip levels (masseffect_native_mipmaps) = {}", mipmaps_ ? "YES" : "no");
    textures_mb_max_ = REXCVAR_GET(masseffect_native_textures_mb_max);
    REXLOG_INFO("[native] C3: texture cache limit (masseffect_native_textures_mb_max) = {} MB{}", textures_mb_max_,
                textures_mb_max_ > 0 ? "" : " (no limit)");
    alignment_ubo_ = std::max<VkDeviceSize>(16, vulkan_device_->properties().minUniformBufferOffsetAlignment);
    REXLOG_INFO("[native] C6: constants through dynamic UBO (masseffect_native_constants_ubo) = {}; alignment {} bytes",
                use_ubo_ ? "YES" : "no", alignment_ubo_);
    std::array<VkDescriptorSetLayoutBinding, 3> bindings_ubo{};
    for (uint32_t b = 0; b < 3; ++b) {
      bindings_ubo[b].binding = b;
      bindings_ubo[b].descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC;
      bindings_ubo[b].descriptorCount = 1;
      bindings_ubo[b].stageFlags = VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT;
    }
    VkDescriptorSetLayoutCreateInfo info_ubo{};
    info_ubo.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO;
    info_ubo.bindingCount = 3;
    info_ubo.pBindings = bindings_ubo.data();
    if (dfn_.vkCreateDescriptorSetLayout(device_, &info_ubo, nullptr, &layout_ubo_) != VK_SUCCESS) {
      return false;
    }
    const VkDescriptorPoolSize ubo_size{VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC, 3 * uint32_t(sets_ubo_.size())};
    VkDescriptorPoolCreateInfo info_pool_ubo{};
    info_pool_ubo.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO;
    info_pool_ubo.maxSets = uint32_t(sets_ubo_.size());
    info_pool_ubo.poolSizeCount = 1;
    info_pool_ubo.pPoolSizes = &ubo_size;
    if (dfn_.vkCreateDescriptorPool(device_, &info_pool_ubo, nullptr, &pool_ubo_) != VK_SUCCESS) {
      return false;
    }
    std::array<VkDescriptorSetLayout, kSlotsOfWork> layouts_ubo;
    layouts_ubo.fill(layout_ubo_);
    VkDescriptorSetAllocateInfo reserve_ubo{};
    reserve_ubo.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
    reserve_ubo.descriptorPool = pool_ubo_;
    reserve_ubo.descriptorSetCount = uint32_t(sets_ubo_.size());
    reserve_ubo.pSetLayouts = layouts_ubo.data();
    if (dfn_.vkAllocateDescriptorSets(device_, &reserve_ubo, sets_ubo_.data()) != VK_SUCCESS) {
      return false;
    }
    for (size_t slot = 0; slot < sets_ubo_.size(); ++slot) {
      const VkDescriptorBufferInfo blocks[3] = {{uploads_[slot].buffer, 0, kUboBytesVs},
                                                 {uploads_[slot].buffer, 0, kUboBytesPs},
                                                 {shared_separate_ ? shared_bufs_[slot].buffer
                                                                      : uploads_[slot].buffer,
                                                  0, kUboBytesShared}};
      std::array<VkWriteDescriptorSet, 3> writes_ubo{};
      for (uint32_t b = 0; b < 3; ++b) {
        writes_ubo[b].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
        writes_ubo[b].dstSet = sets_ubo_[slot];
        writes_ubo[b].dstBinding = b;
        writes_ubo[b].descriptorCount = 1;
        writes_ubo[b].descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC;
        writes_ubo[b].pBufferInfo = &blocks[b];
      }
      dfn_.vkUpdateDescriptorSets(device_, 3, writes_ubo.data(), 0, nullptr);
    }
    const VkPushConstantRange range{VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0,
                                    24};
    VkPipelineLayoutCreateInfo info_layout{};
    info_layout.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
    const std::array<VkDescriptorSetLayout, 5> layouts_pipeline = {layouts_[0], layouts_[1], layouts_[2],
                                                                    layouts_[3], layout_ubo_};
    info_layout.setLayoutCount = 5;
    info_layout.pSetLayouts = layouts_pipeline.data();
    info_layout.pushConstantRangeCount = 1;
    info_layout.pPushConstantRanges = &range;
    return dfn_.vkCreatePipelineLayout(device_, &info_layout, nullptr, &layout_pipeline_) ==
           VK_SUCCESS;
  }

  bool CreateEmpty() {
    const std::array<std::pair<VkImageViewType, uint32_t>, 3> types = {
        {{VK_IMAGE_VIEW_TYPE_2D, 1}, {VK_IMAGE_VIEW_TYPE_3D, 1}, {VK_IMAGE_VIEW_TYPE_CUBE, 6}}};
    for (uint32_t i = 0; i < 3; ++i) {
      VkImageCreateInfo info{};
      info.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
      info.imageType = i == 1 ? VK_IMAGE_TYPE_3D : VK_IMAGE_TYPE_2D;
      info.flags = i == 2 ? VK_IMAGE_CREATE_CUBE_COMPATIBLE_BIT : 0;
      info.format = VK_FORMAT_R8G8B8A8_UNORM;
      info.extent = {1, 1, 1};
      info.mipLevels = 1;
      info.arrayLayers = types[i].second;
      info.samples = VK_SAMPLE_COUNT_1_BIT;
      info.tiling = VK_IMAGE_TILING_OPTIMAL;
      info.usage = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
      info.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
      info.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
      if (!rex::ui::vulkan::util::CreateDedicatedAllocationImage(
              vulkan_device_, info, rex::ui::vulkan::util::MemoryPurpose::kDeviceLocal,
              empty_[i].image, empty_[i].memory)) {
        return false;
      }
      VkImageViewCreateInfo view{};
      view.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
      view.image = empty_[i].image;
      view.viewType = types[i].first;
      view.format = VK_FORMAT_R8G8B8A8_UNORM;
      view.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, types[i].second};
      if (dfn_.vkCreateImageView(device_, &view, nullptr, &empty_[i].view) != VK_SUCCESS) {
        return false;
      }
      empty_[i].width = empty_[i].height = 1;
      empty_[i].format = VK_FORMAT_R8G8B8A8_UNORM;
      WriteImage(i, 0, empty_[i].view);
    }
    VkSamplerCreateInfo sampler{};
    sampler.sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO;
    sampler.addressModeU = sampler.addressModeV = sampler.addressModeW =
        VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    sampler.maxLod = VK_LOD_CLAMP_NONE;
    if (dfn_.vkCreateSampler(device_, &sampler, nullptr, &sampler_empty_) != VK_SUCCESS) {
      return false;
    }
    WriteSampler(0, sampler_empty_);
    return true;
  }

  bool PrepareEmpty() {
    if (empty_prepared_) {
      return true;
    }
    const VkCommandBuffer upload = context_->CommandsUpload();
    if (!upload) {
      return false;
    }
    for (uint32_t i = 0; i < 3; ++i) {
      const uint32_t layers = i == 2 ? 6 : 1;
      Barrier(upload, empty_[i].image, layers);
      VkClearColorValue zero{};
      const VkImageSubresourceRange range{VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, layers};
      dfn_.vkCmdClearColorImage(upload, empty_[i].image, VK_IMAGE_LAYOUT_GENERAL, &zero, 1,
                                &range);
      empty_[i].prepared = true;
    }
    empty_prepared_ = true;
    return true;
  }

  void Barrier(VkCommandBuffer cmd, VkImage image, uint32_t layers) {
    VkImageMemoryBarrier barrier{};
    barrier.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
    barrier.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    barrier.newLayout = VK_IMAGE_LAYOUT_GENERAL;
    barrier.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    barrier.image = image;
    barrier.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, VK_REMAINING_MIP_LEVELS, 0, layers};
    barrier.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    dfn_.vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,
                              VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, nullptr, 0, nullptr, 1,
                              &barrier);
  }

  void WriteImage(uint32_t heap, uint32_t slot, VkImageView view) {
    VkDescriptorImageInfo image{};
    image.imageView = view;
    image.imageLayout = VK_IMAGE_LAYOUT_GENERAL;
    VkWriteDescriptorSet write{};
    write.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
    write.dstSet = sets_[heap];
    write.dstBinding = 0;
    write.dstArrayElement = slot;
    write.descriptorCount = 1;
    write.descriptorType = VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE;
    write.pImageInfo = &image;
    dfn_.vkUpdateDescriptorSets(device_, 1, &write, 0, nullptr);
  }

  void WriteSampler(uint32_t slot, VkSampler sampler) {
    VkDescriptorImageInfo image{};
    image.sampler = sampler;
    VkWriteDescriptorSet write{};
    write.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
    write.dstSet = sets_[3];
    write.dstBinding = 0;
    write.dstArrayElement = slot;
    write.descriptorCount = 1;
    write.descriptorType = VK_DESCRIPTOR_TYPE_SAMPLER;
    write.pImageInfo = &image;
    dfn_.vkUpdateDescriptorSets(device_, 1, &write, 0, nullptr);
  }

  uint32_t ReserveSlot(uint32_t heap) {
    auto& m = heaps_[heap];
    if (!m.free.empty()) {
      const uint32_t slot = m.free.back();
      m.free.pop_back();
      return slot;
    }
    return m.next < m.capacity ? m.next++ : 0;
  }

  const VerticesEntry* EntryFor(const SubmissionDraw& p) {
    if (generation_entry_ == p.generation_vs && vs_entry_ == p.vs) {
      if (valid_entry_) {
        ++reused_inputs_;
        return entry_current_;
      }
      ++rejected_;
      ++causes_[cause_entry_];
      return nullptr;
    }
    generation_entry_ = p.generation_vs;
    vs_entry_ = p.vs;
    valid_entry_ = false;
    const uint64_t key_entry = KeyEntry(p);
    if (key_entry) {
      if (const auto it = inputs_cache_.find(key_entry); it != inputs_cache_.end()) {
        entry_current_ = &it->second;
        valid_entry_ = true;
        cause_entry_ = 0;
        ++inputs_cache_hits_;
        return entry_current_;
      }
    }
    entry_ = VerticesEntry{};
    const uint64_t rejected_before = rejected_;
    const auto before_entry = std::chrono::steady_clock::now();
    const VerticesEntry* entry = ComputeEntry(p);
    ns_inputs_ += uint64_t(std::chrono::duration_cast<std::chrono::nanoseconds>(
                                 std::chrono::steady_clock::now() - before_entry)
                                 .count());
    ++computed_inputs_;
    cause_entry_ = rejected_ != rejected_before ? last_cause_ : 0;
    entry_current_ = &entry_;
    if (entry && key_entry && inputs_cache_.size() < 4096) {
      inputs_cache_.emplace(key_entry, entry_);
    }
    return entry;
  }

  uint64_t KeyEntry(const SubmissionDraw& p) const {
    const ShaderEntry& vs = *p.vs;
    const auto& patched = p.vs_microcode;
    if (patched.size() != vs.microcode.size() || vs.elements.size() > 32) {
      return 0;
    }
    std::array<uint32_t, 32 * 6> words;
    size_t n = 0;
    for (const ElementVertex& element : vs.elements) {
      const size_t i = size_t(element.instruction) * 3;
      if (i + 2 >= patched.size()) {
        return 0;
      }
      words[n++] = (uint32_t(element.instruction) << 16) | (uint32_t(element.usage) << 8) |
                      element.usage_index;
      words[n++] = vs.microcode[i];
      words[n++] = vs.microcode[i + 1];
      words[n++] = patched[i];
      words[n++] = patched[i + 1];
      words[n++] = patched[i + 2];
    }
    static const bool hash_given =
        banjo::EnhancementActive(banjo::EnhancementGroup::kCpu, REXCVAR_GET(banjo_ring_vs_hash_given));
    uint64_t program_hash;
    if (hash_given && p.vs_program_hash && !vs_hash_failed_ && ::me::native::AbOn(44)) {
      program_hash = p.vs_program_hash;
      static const bool verify = REXCVAR_GET(banjo_cpu_verify);
      if (verify || vs_hash_checks_left_ > 0) {
        if (vs_hash_checks_left_ > 0) --vs_hash_checks_left_;
        ::me::native::g_verify_native_checks.fetch_add(1, std::memory_order_relaxed);
        const uint64_t own = XXH3_64bits(patched.data(), patched.size_bytes());
        if (own != program_hash) {
          ::me::native::VerifyDifference();
          REXLOG_ERROR("[native] DIFFERENCE: banjo_ring_vs_hash_given: the ring's hash of VS n{} ({:016X}, {} words) "
                       "is not the program's ({:016X}); off for the session", vs.number, program_hash, patched.size(),
                       own);
          const_cast<DrawsVulkanImpl*>(this)->vs_hash_failed_ = true;
          program_hash = own;
        }
      }
    } else {
      program_hash = XXH3_64bits(patched.data(), patched.size_bytes());
    }
    const uint64_t key = XXH3_64bits_withSeed(
        words.data(), n * sizeof(uint32_t), uint64_t(uintptr_t(p.vs)) ^ program_hash);
    return key ? key : 1;
  }

  const VerticesEntry* ComputeEntry(const SubmissionDraw& p) {
    const ShaderEntry& vs = *p.vs;
    entry_.remaps.fill(kRemapIdentity);
    const auto& patched = p.vs_microcode;
    if (patched.size() != vs.microcode.size()) {
      Reject(20, "the ring's VS does not have the container length");
      return nullptr;
    }
    const bool ordered_identity = me::native::VertexShaderIdentityMatches(
        {me::native::ShaderIdentityStage::Vertex, patched},
        {me::native::ShaderIdentityStage::Vertex, vs.microcode}, vs.elements,
        [](const ElementVertex& e) { return e.instruction; });
    uint32_t used_locations = 0;
    for (const ElementVertex& element : vs.elements) {
      const uint32_t register_value = (vs.microcode[size_t(element.instruction) * 3] >> 12) & 0x3F;
      const uint32_t original = vs.microcode[size_t(element.instruction) * 3 + 1] & 0xFFF;
      const auto selection = me::native::SelectVertexFetch(
          vs.microcode, patched, element.instruction, ordered_identity, vs.elements,
          [](const ElementVertex& e) { return e.instruction; });
      if (!selection) {
        if (selection.failure == me::native::VertexFetchSelectionFailure::Ambiguous) {
          const uint64_t program_hash = XXH3_64bits(patched.data(), patched.size_bytes());
          const uint64_t diagnostic_key = program_hash ^ uint64_t(uintptr_t(p.vs));
          if (me_fetch_ambig_diagnosed_.size() < 16 &&
              me_fetch_ambig_diagnosed_.insert(diagnostic_key).second) {
            REXLOG_WARN("[native] ME ambiguous fetch VS n{} {}{} instr {} temp r{} loaded_hash {:016X} "
                        "words {} (ordered identity false)", vs.number, UsageName(element.usage),
                        element.usage_index, element.instruction, register_value, program_hash, patched.size());
            for (const ElementVertex& e : vs.elements) {
              const size_t i = size_t(e.instruction) * 3;
              if (i + 3 > patched.size()) continue;
              REXLOG_WARN("[native] ME ambiguous VS n{} declared {}{} instr {} selected {:08X} {:08X} {:08X} "
                          "loaded {:08X} {:08X} {:08X}", vs.number, UsageName(e.usage), e.usage_index, e.instruction,
                          vs.microcode[i], vs.microcode[i + 1], vs.microcode[i + 2],
                          patched[i], patched[i + 1], patched[i + 2]);
            }
            uint32_t differences = 0;
            for (size_t i = 0; i < patched.size(); ++i) {
              bool fetch = false;
              for (const ElementVertex& e : vs.elements) {
                const size_t q_decl = size_t(e.instruction) * 3;
                if (i >= q_decl && i - q_decl < 3) { fetch = true; break; }
              }
              if (!fetch && patched[i] != vs.microcode[i] && differences++ < 16)
                REXLOG_WARN("[native] ME ambiguous VS n{} nonfetch word {} loaded {:08X} selected {:08X}",
                            vs.number, i, patched[i], vs.microcode[i]);
            }
            REXLOG_WARN("[native] ME ambiguous VS n{} nonfetch difference count {}", vs.number, differences);
          }
          Reject(21, "ambiguous vertex fetch without ordered VS identity proof");
          return nullptr;
        }
        if (warned_vs_.size() < 16 && warned_vs_.insert(vs.number).second) {
          std::string detail;
          for (const ElementVertex& other : vs.elements) {
            const size_t i = size_t(other.instruction) * 3;
            detail += fmt::format(" {}{}@{}: original r{} op{}, patched r{} op{} {:08X} {:08X} {:08X};",
                                   UsageName(other.usage), other.usage_index, other.instruction,
                                   (vs.microcode[i] >> 12) & 0x3F, vs.microcode[i] & 0x1F,
                                   (patched[i] >> 12) & 0x3F, patched[i] & 0x1F, patched[i],
                                   patched[i + 1], patched[i + 2]);
          }
          REXLOG_WARN("[native] C6 diag: VS n{} without fetch for {}{} (register r{}):{}", vs.number,
                      UsageName(element.usage), element.usage_index, register_value, detail);
        }
        Reject(21, "vertex fetch not found in the patched VS");
        return nullptr;
      }
      const size_t q = selection.word_offset;
      const uint32_t d1 = patched[q + 1], d2 = patched[q + 2];
      const bool mini = ((d1 >> 30) & 0x1) != 0;
      size_t q_base = q;
      if (mini) {
        q_base = SIZE_MAX;
        for (const ElementVertex& other : vs.elements) {
          const size_t i = size_t(other.instruction) * 3;
          if (i < q && (patched[i] & 0x1F) == 0 && !((patched[i + 1] >> 30) & 0x1) &&
              (q_base == SIZE_MAX || i > q_base)) {
            q_base = i;
          }
        }
        if (q_base == SIZE_MAX) {
          Reject(26, "complete base fetch of vfetch_mini not found");
          return nullptr;
        }
      }
      const uint32_t d0_base = patched[q_base], d2_base = patched[q_base + 2];
      const uint32_t slot = ((d0_base >> 20) & 0x1F) * 3 + ((d0_base >> 25) & 0x3);
      const uint32_t format = (d1 >> 16) & 0x3F;
      const uint32_t stride = (d2_base & 0xFF) * 4;
      const int32_t offset = (int32_t(d2 << 1) >> 9) * 4;
      const int32_t location = LocationOfUsage(element.usage, element.usage_index);
      if (location < 0 || ((used_locations >> location) & 0x1)) {
        Warn(22, "vertex element without a free location in the shader: skipped");
        continue;
      }
      const uint32_t code = RemapCode(original, d1 & 0xFFF);
      if (code != kRemapIdentity && warnings_swizzle_ < 24) {
        ++warnings_swizzle_;
        REXLOG_INFO("[native] C6: VS n{} {}{} (format {}): original swizzle {:03X}, patched {:03X}, "
                    "remap {:03X}",
                    vs.number, UsageName(element.usage), element.usage_index, format, original,
                    d1 & 0xFFF, code);
      }
      if (((d1 >> 24) & 0x3F) && banjo_exp_logs_ < 16) {
        ++banjo_exp_logs_;
        REXLOG_INFO("[native] vertex fetch with exp_adjust {}: VS n{} location {} format {} signed {} integer {}",
                    int32_t(((d1 >> 24) & 0x3F) << 26) >> 26, vs.number, location, format, (d1 >> 12) & 0x1,
                    (d1 >> 13) & 0x1);
      }
      if (((d1 >> 12) & 0x1) && !((d1 >> 13) & 0x1) && ((d1 >> 14) & 0x1) && rf_logged_.size() < 64 &&
          rf_logged_.insert((uint64_t(vs.number) << 16) | (uint64_t(element.usage) << 8) | element.usage_index).second)
        REXLOG_INFO("[native] vertex fetch in the no-zero signed mode (read as SNORM): VS n{} {}{} format {} swizzle "
                    "{:03X}", vs.number, UsageName(element.usage), element.usage_index, format, d1 & 0xFFF);
      bool r11g11b10 = false;
      VkFormat vk = AttributeFormat(format, WholeEntry(element.usage), (d1 >> 12) & 0x1,
                                    (d1 >> 13) & 0x1, false, r11g11b10);
      bool repack = false;
      if (vk == VK_FORMAT_UNDEFINED && (format == 16 || format == 17) && !WholeEntry(element.usage) &&
          !((d1 >> 13) & 0x1)) {
        vk = ((d1 >> 12) & 0x1) ? VK_FORMAT_A2B10G10R10_SNORM_PACK32 : VK_FORMAT_A2B10G10R10_UNORM_PACK32;
        repack = true;
      }
      if (vk == VK_FORMAT_UNDEFINED) {
        Reject(300 + format, "vertex format not supported yet");
        return nullptr;
      }
      if (r11g11b10) {
        entry_.specialization |= 0x1;
      }
      uint32_t binding = 0;
      while (binding < entry_.bindings.size() && entry_.bindings[binding].slot != slot) {
        ++binding;
      }
      if (binding == entry_.bindings.size()) {
        entry_.bindings.push_back({slot, stride});
      } else if (!entry_.bindings[binding].stride) {
        entry_.bindings[binding].stride = stride;
      }
      if (offset < 0) {
        Reject(24, "negative vertex offset");
        return nullptr;
      }
      entry_.attributes.push_back({uint32_t(location), binding, vk, uint32_t(offset)});
      if (repack) entry_.repacks.push_back({binding, uint32_t(offset), format, bool((d1 >> 12) & 0x1)});
      entry_.remaps[location] = REXCVAR_GET(masseffect_native_normalized_remap)
          ? NormalizeRemap(code, r11g11b10 ? 4u : ComponentsVertexFormat(vk)) : code;
      used_locations |= uint32_t(1) << location;
    }
    for (const BindingVertices& binding : entry_.bindings) {
      if (!binding.stride) {
        Reject(25, "vertex stream without stride");
        return nullptr;
      }
    }
    uint64_t fingerprint = XXH3_64bits(entry_.attributes.data(),
                                  entry_.attributes.size() * sizeof(AttributeVertices));
    fingerprint = XXH3_64bits_withSeed(entry_.bindings.data(),
                                  entry_.bindings.size() * sizeof(BindingVertices), fingerprint);
    if (gpu_round_.identity_remap &&
        std::all_of(entry_.remaps.begin(), entry_.remaps.end(), [](uint32_t c) { return c == kRemapIdentity; }))
      entry_.specialization |= kSpecIdentityRemap;
    entry_.fingerprint = fingerprint ^ entry_.specialization;
    valid_entry_ = true;
    return &entry_;
  }

  std::unordered_set<uint32_t> seen_signs_;
  std::unordered_set<uint64_t> rf_logged_;

  static uint32_t CapInterval(const Texture& t) {
    uint32_t cap = uint32_t(REXCVAR_GET(masseffect_native_texture_interval_max));
    if (t.late_changes && REXCVAR_GET(masseffect_native_adaptive_texture)) {
      cap = std::min<uint32_t>(cap, t.late_changes >= 3 ? 2u : 4u);
    }
    return cap;
  }

  void PrepareTexture(const uint32_t* f, uint32_t& slot, uint32_t& heap,
                       VkDeviceSize& bytes_upload, bool& punctual_sampling, uint64_t& valid_until,
                       uint32_t& host_width_out, uint32_t& host_height_out) {
    slot = 0;
    heap = 0;
    host_width_out = 0;
    host_height_out = 0;
    punctual_sampling = false;
    valid_until = frame_;
    if ((f[0] & 0x3) != uint32_t(xenos::FetchConstantType::kTexture)) {
      return;
    }
    const uint32_t dimension = (f[5] >> 9) & 0x3;
    const bool cube = dimension == uint32_t(xenos::DataDimension::kCube);
    const bool volume = dimension == uint32_t(xenos::DataDimension::k3D);
    if (dimension != uint32_t(xenos::DataDimension::k2DOrStacked) && !cube && !volume) {
      Warn(30, "1D textures not supported yet: an empty one is used");
      return;
    }
    const uint32_t stack = (!cube && !volume) ? ((f[2] >> 26) & 0x3F) + 1 : 1;
    const bool stacked = stack > 1;
    heap = cube ? 2 : (volume || stacked) ? 1 : 0;
    const uint32_t layers = cube ? 6 : 1;
    const uint32_t read_layers = stacked ? stack : layers;
    {
      const int32_t exp_adjust = int32_t(f[3] << 13) >> 26;
      if (exp_adjust && banjo_texture_exp_seen_.size() < 24 &&
          banjo_texture_exp_seen_.insert((f[1] & 0xFFFFF000u) | uint32_t(exp_adjust & 0x3F)).second)
        REXLOG_INFO("[native] texture with exp_adjust {}: base {:08X} format {} {}x{}", exp_adjust,
                    f[1] & 0x1FFFF000u, f[1] & 0x3F, (f[2] & 0x1FFF) + 1, ((f[2] >> 13) & 0x1FFF) + 1);
    }
    const uint8_t signs = RemappedSigns(f);
    bool signed_value = false;
    for (uint32_t i = 0; i < 4; ++i) {
      signed_value |= ((signs >> (i * 2)) & 0x3) == uint32_t(xenos::TextureSign::kSigned);
    }
    if (signed_value) {
      Warn(31, "signed textures not supported yet: read as unsigned");
      const uint32_t sign_key = (f[1] & 0x3F) | (uint32_t(signs) << 8);
      if (seen_signs_.size() < 48 && seen_signs_.insert(sign_key).second) {
        REXLOG_INFO("[native] C3 sign: format {} signs {:02X} (x{} y{} z{} w{}) swizzle {:03X} base {:08X} {}x{}",
                    f[1] & 0x3F, signs, signs & 3, (signs >> 2) & 3, (signs >> 4) & 3, (signs >> 6) & 3,
                    (f[3] >> 1) & 0xFFF, (f[1] >> 12) << 12, (f[2] & 0x1FFF) + 1, ((f[2] >> 13) & 0x1FFF) + 1);
      }
    }
    const uint32_t swizzle = (f[3] >> 1) & 0xFFF;
    uint32_t base = (f[1] >> 12) << 12;
    if (!cube && !volume && !stacked) {
      if (const ImageNative* resolved = context_->ResolvedTexture(base & 0x1FFFFFFF)) {
        AuditFetchResolved(base & 0x1FFFFFFF, f, *resolved);
        resolved = context_->ResolvedTextureForFetch(base & 0x1FFFFFFF, f, *resolved);
        if (!resolved) {
          me_resolved_fetch_failed_this_draw_ = true;
          Reject(109, "resolved logical-size fetch unsupported or GPU copy failed");
          return;
        }
        if (!me::native::IsSingleSample(uint32_t(resolved->sample_count))) {
          me_resolved_fetch_failed_this_draw_ = true;
          Reject(109, "ordinary resolved texture fetch cannot bind a multisample image");
          return;
        }
        host_width_out = resolved->width;
        host_height_out = resolved->height;
        if (warnings_inv_resolved_size_.insert(uint64_t(resolved->width) << 32 | resolved->height).second) {
          REXLOG_INFO("[native] C3: resolved texture {}x{}: 1/size = {:.6f}, {:.6f}",
                      resolved->width, resolved->height, 1.0f / float(resolved->width),
                      1.0f / float(resolved->height));
        }
        if (IsDepth(resolved->format) || resolved->resolved_depth_guestspace) {
          slot = SlotView(resolved->image, resolved->format, swizzle, kSwizzleRRRR);
          punctual_sampling = true;
          valid_until = frame_;
          return;
        }
        slot = SlotView(resolved->image, resolved->format, swizzle,
                             resolved->swap_rb ? kSwizzleBGRA : kSwizzleRGBA);
        valid_until = frame_;
        return;
      }
    }
    const uint32_t format = f[1] & 0x3F;
    TextureFormat tf;
    if (!TextureFormatFor(format, tf)) {
      Warn(400 + format, "texture format not supported yet: an empty one is used");
      return;
    }
    uint32_t width = volume ? (f[2] & 0x7FF) + 1 : (f[2] & 0x1FFF) + 1;
    uint32_t height = volume ? ((f[2] >> 11) & 0x7FF) + 1 : ((f[2] >> 13) & 0x1FFF) + 1;
    const uint32_t background = volume ? ((f[2] >> 22) & 0x3FF) + 1 : stacked ? stack : 0;
    if (volume && tf.block > 1) {
      Warn(38, "compressed 3D texture: an empty one is used");
      return;
    }
    const uint32_t guest_width = width, guest_height = height;
    uint32_t stacked_level = 0, stacked_pitch_blocks = 0;
    static const bool stacked_baseless =
        banjo::EnhancementActive(banjo::EnhancementGroup::kNonCpu, REXCVAR_GET(banjo_native_stacked_baseless));
    if (stacked && stacked_baseless) {
      const uint64_t mips_address = uint64_t((f[5] >> 12) & 0x1FFFF) << 12;
      const uint32_t size_max = Log2Floor(std::max(width, height));
      uint32_t level_min = std::min((f[4] >> 2) & 0xFu, size_max);
      const uint32_t level_last = std::max(std::min((f[4] >> 6) & 0xFu, size_max), level_min);
      if (mips_address != 0 && level_last != 0) {
        if ((uint64_t(base) & 0x1FFFFFFF) == 0) level_min = std::max(level_min, 1u);
        const uint32_t packed = ((f[5] >> 11) & 0x1) ? PackedLevel(width, height) : UINT32_MAX;
        if (level_min != 0 && level_min < packed) {
          const bool tiled = (f[0] >> 31) & 0x1;
          uint64_t displacement = 0;
          uint32_t pitch = 0;
          bool padded_rows = false;
          for (uint32_t s = 1; s <= level_min; ++s) {
            const uint32_t row_texels = std::max(std::bit_ceil(width) >> s, 1u);
            const uint32_t rows_texels = std::max(std::bit_ceil(height) >> s, 1u);
            pitch = ((row_texels + tf.block - 1) / tf.block + 31) & ~31u;
            uint64_t row_bytes = uint64_t(pitch) * tf.bytes;
            if (!tiled && (row_bytes & 255)) {
              row_bytes = (row_bytes + 255) & ~uint64_t(255);
              padded_rows = true;
            }
            const uint64_t rows_blocks = uint64_t(((rows_texels + tf.block - 1) / tf.block + 31) & ~31u);
            if (s < level_min) displacement += ((row_bytes * rows_blocks + 4095) & ~uint64_t(4095)) * stack;
          }
          if (!padded_rows && mips_address + displacement < kPhysicalMemory) {
            stacked_level = level_min;
            stacked_pitch_blocks = pitch;
            base = uint32_t(mips_address + displacement);
            width = std::max(width >> level_min, 1u);
            height = std::max(height >> level_min, 1u);
            if (stacked_baseless_logged_.size() < 32 && stacked_baseless_logged_.insert(base).second)
              REXLOG_INFO("[native] stacked texture without its first levels (banjo_native_stacked_baseless): {}x{} "
                          "with {} layers, format {}, built from level {} ({}x{}) at {:08X}", guest_width,
                          guest_height, stack, format, level_min, width, height, base);
          }
        }
      }
    }
    const uint32_t blocks_x = (width + tf.block - 1) / tf.block;
    const uint32_t blocks_y = (height + tf.block - 1) / tf.block;
    const uint32_t pitch_blocks =
        stacked_level ? stacked_pitch_blocks : std::max<uint32_t>((((f[0] >> 22) & 0x1FF) << 5) / tf.block, 1);
    const uint64_t stride_face =
        (uint64_t((pitch_blocks + 31) & ~uint32_t(31)) * tf.bytes *
             ((blocks_y + 31) & ~uint32_t(31)) +
         4095) &
        ~uint64_t(4095);
    const uint32_t keys[5] = {f[0] & 0xFFC003FC, f[1], f[2], (f[4] >> 2) & 0xFF, f[5] >> 9};
    const uint64_t key = XXH3_64bits(keys, sizeof(keys));

    const bool tile_texture = (f[0] >> 31) & 0x1;
    const uint64_t dir_base = uint64_t(base) & 0x1FFFFFFF;
    const uint64_t dir_mips = uint64_t((f[5] >> 12) & 0x1FFFF) << 12;
    const uint32_t packed_level =
        mipmaps_ && !volume && !stacked && ((f[5] >> 11) & 0x1) ? PackedLevel(width, height) : UINT32_MAX;
    uint32_t level_max = 0;
    bool read_base = true;
    if (mipmaps_ && !volume && !stacked && dir_mips != 0) {
      const uint32_t size_max = Log2Floor(std::max(width, height));
      uint32_t level_min = std::min((f[4] >> 2) & 0xFu, size_max);
      level_max = std::max(std::min((f[4] >> 6) & 0xFu, size_max), level_min);
      if (level_max != 0) {
        if (dir_base == 0) {
          level_min = std::max(level_min, 1u);
        }
        read_base = level_min == 0;
      }
    }
    struct RegionMip {
      uint64_t displacement = 0;
      uint64_t row_bytes = 0;
      uint64_t stride = 0;
      uint32_t pitch_blocks = 0;
    };
    std::array<RegionMip, 16> regions{};
    uint64_t extension_mips = 0;
    if (level_max != 0) {
      const uint32_t last = packed_level == 0 ? 0 : std::min(level_max, packed_level);
      for (uint32_t s = packed_level == 0 ? 0 : 1; s <= last; ++s) {
        RegionMip& region = regions[s];
        const uint32_t row_texels = std::max(std::bit_ceil(width) >> s, 1u);
        const uint32_t rows_texels = std::max(std::bit_ceil(height) >> s, 1u);
        region.pitch_blocks = ((row_texels + tf.block - 1) / tf.block + 31) & ~31u;
        region.row_bytes = uint64_t(region.pitch_blocks) * tf.bytes;
        if (!tile_texture) {
          region.row_bytes = (region.row_bytes + 255) & ~uint64_t(255);
        }
        const uint64_t rows_blocks = uint64_t(((rows_texels + tf.block - 1) / tf.block + 31) & ~31u);
        region.stride = (region.row_bytes * rows_blocks + 4095) & ~uint64_t(4095);
        region.displacement = extension_mips;
        extension_mips += region.stride * layers;
      }
      if (dir_mips + extension_mips > kPhysicalMemory) {
        level_max = 0;
        extension_mips = 0;
        read_base = true;
      }
    }
    uint32_t base_ox = 0;
    uint32_t base_oy = 0;
    if (packed_level == 0) {
      PackedDisplacement(width, height, tf.block, 0, base_ox, base_oy);
    }

    Texture& texture = textures_[key];
    if (texture.image.image == VK_NULL_HANDLE) {
      const uint32_t host_width = tf.block > 1 ? (width + 3) & ~uint32_t(3) : width;
      const uint32_t host_height = tf.block > 1 ? (height + 3) & ~uint32_t(3) : height;
      const uint32_t levels = std::min(level_max + 1, Log2Floor(std::max(host_width, host_height)) + 1);
      const auto before_create = std::chrono::steady_clock::now();
      const uint64_t wait_before_create = ns_wait_bindings_total_;
      measuring_creation_ = true;
      const bool created = CreateTextureInThread(texture, tf.format, host_width, host_height, layers, background, levels) ||
                          CreateTexture(texture.image, tf.format, host_width, host_height, layers, background, levels);
      measuring_creation_ = false;
      {
        const uint64_t ns = uint64_t(std::chrono::duration_cast<std::chrono::nanoseconds>(
                                         std::chrono::steady_clock::now() - before_create)
                                         .count());
        const uint64_t wait = ns_wait_bindings_total_ - wait_before_create;
        const uint64_t own = ns > wait ? ns - wait : 0;
        masseffect::waits::g_ns_create_textures.fetch_add(own, std::memory_order_relaxed);
        ns_create_report_ += own;
      }
      if (!created) {
        textures_.erase(key);
        Warn(32, "could not create a texture");
        return;
      }
      texture.layers = layers;
      texture.background = background;
      texture.levels = levels;
      if (DiagReuse()) {
        RemoveContentTexture(texture, key);
        const uint32_t shape[5] = {keys[0], f[1] & 0x7FF, keys[2], keys[3], (f[5] >> 9) & 0x7};
        texture.shape_content = XXH3_64bits(shape, sizeof(shape));
        texture.address = base;
        texture.content_per_measure = true;
      }
      for (uint32_t n = 0; n < levels; ++n) {
        texture.bytes += uint64_t((std::max(host_width >> n, 1u) + tf.block - 1) / tf.block) *
                         ((std::max(host_height >> n, 1u) + tf.block - 1) / tf.block) * tf.bytes * layers *
                         (background ? background : 1);
      }
      if (format == 60) texture.bytes *= 4;
      bytes_textures_ += texture.bytes;
      {
        ++created_textures_;
        masseffect::waits::g_created_textures.fetch_add(1, std::memory_order_relaxed);
        const uint64_t shape = XXH3_64bits_withSeed(&base, sizeof(base), (uint64_t(format) << 40) ^
                                                                              (uint64_t(width) << 20) ^ height);
        if (created_per_address_[base]++ > 0) {
          ++created_in_view_address_;
        }
        const auto [it_shape, new_shape] = key_per_shape_.try_emplace(shape, key);
        if (!new_shape && it_shape->second != key) {
          ++created_same_shape_other_key_;
          it_shape->second = key;
          const auto [it_words, new_entries] = words_per_shape_.try_emplace(shape);
          if (!new_entries && std::equal(std::begin(keys), std::end(keys), it_words->second.begin())) {
            const uint64_t times = ++incoherent_keys_;
            if (times == 1 || times == 10 || times == 100 || times == 1000 || times % 10000 == 0) {
              REXLOG_ERROR("[native] C3 INCONSISTENT texture key ({} times): {:08X} {}x{} format {} with the "
                           "same five words as the previous time and a different key; the key is not derived from its words",
                           times, base, width, height, format);
            }
          }
          if (!new_entries && warnings_other_key_ < 40) {
            ++warnings_other_key_;
            const auto& before = it_words->second;
            REXLOG_INFO("[native] C3 same texture with another key: {:08X} {}x{} format {} | before {:08X} {:08X} "
                        "{:08X} {:02X} {:06X} | now {:08X} {:08X} {:08X} {:02X} {:06X} | changed {:08X} {:08X} "
                        "{:08X} {:02X} {:06X}",
                        base, width, height, format, before[0], before[1], before[2], before[3], before[4], keys[0],
                        keys[1], keys[2], keys[3], keys[4], before[0] ^ keys[0], before[1] ^ keys[1],
                        before[2] ^ keys[2], before[3] ^ keys[3], before[4] ^ keys[4]);
          }
          std::copy(std::begin(keys), std::end(keys), it_words->second.begin());
        } else if (new_shape) {
          auto& words = words_per_shape_[shape];
          std::copy(std::begin(keys), std::end(keys), words.begin());
        }
        if (created_textures_ % 1024 == 0) {
          REXLOG_INFO("[native] C3 cache diag: {} textures created ({} in the cache, {} MB): {} at an address that already "
                      "had another texture; {} with the same address, format and size as another one but a different key",
                      created_textures_, textures_.size(), bytes_textures_ >> 20, created_in_view_address_,
                      created_same_shape_other_key_);
          NoteMemoryOfTheGpu();
        }
      }
      if (textures_.size() <= 48) {
        REXLOG_INFO("[native] C3: texture {:08X} {}x{} format {} {} order {} pitch {} "
                    "swizzle {:03X} signs {:02X}{}; levels {} (mips at {:08X}, packed from {})",
                    base, width, height, format, ((f[0] >> 31) & 0x1) ? "tiled" : "linear",
                    (f[1] >> 6) & 0x3, ((f[0] >> 22) & 0x1FF) << 5, swizzle, (f[0] >> 2) & 0xFF,
                    cube ? " (cube)" : volume ? " (3D)" : "", levels, dir_mips,
                    packed_level == UINT32_MAX ? std::string("none") : std::to_string(packed_level));
        if (format == 2 && !tile_texture && width >= 640 && height >= 360) {
          const uint8_t* flat = memory_->TranslatePhysical(base & 0x1FFFFFFF);
          uint8_t min = 255, max = 0;
          uint64_t sum = 0;
          for (uint32_t y = 0; y < height; ++y) {
            const uint8_t* row = flat + uint64_t(y) * pitch_blocks;
            for (uint32_t x = 0; x < width; ++x) {
              min = std::min(min, row[x]);
              max = std::max(max, row[x]);
              sum += row[x];
            }
          }
          REXLOG_INFO("[native] ME video plane {:08X}: min {} max {} mean {:.1f}, first "
                      "{:02X} {:02X} {:02X} {:02X} {:02X} {:02X} {:02X} {:02X}",
                      base, min, max, double(sum) / double(uint64_t(width) * height), flat[0], flat[1],
                      flat[2], flat[3], flat[4], flat[5], flat[6], flat[7]);
        }
      }
    }
    slot = SlotView(texture.image.image, tf.format, swizzle, tf.swizzle_host, heap);
    if ((volume || stacked) && volume_logs_ < 12) {
      ++volume_logs_;
      REXLOG_INFO("[native] 3D texture {:08X}: format {} {}x{}x{} tiled {} -> slot {} heap {} image {}x{} prepared {}",
                  base, format, width, height, background, (f[0] >> 31) & 1, slot, heap, texture.image.width,
                  texture.image.height, texture.image.prepared);
    }
    host_width_out = texture.image.width;
    host_height_out = texture.image.height;
    if (stacked_level) {
      host_width_out = guest_width;
      host_height_out = guest_height;
    }
    if (texture.frame == frame_) {
      valid_until = std::max<uint64_t>(frame_, texture.next ? texture.next - 1 : 0);
      return;
    }
    if (texture.image.prepared && frame_ < texture.next) {
      valid_until = texture.next - 1;
      return;
    }
    texture.frame = frame_;
    struct StopwatchTexture {
      std::chrono::steady_clock::time_point start = std::chrono::steady_clock::now();
      ~StopwatchTexture() {
        masseffect::waits::g_ns_textures.fetch_add(
            uint64_t(std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - start)
                         .count()),
            std::memory_order_relaxed);
      }
    } stopwatch_texture;
    if (!volume) {
      const uint32_t log2_block = tf.bytes >= 16 ? 4 : tf.bytes >= 8 ? 3 : tf.bytes >= 4 ? 2
                                                                : tf.bytes >= 2 ? 1 : 0;
      const uint32_t blocks_x_read = blocks_x + base_ox;
      const uint32_t blocks_and_read = blocks_y + base_oy;
      const uint64_t extension_layer =
          ((f[0] >> 31) & 0x1)
              ? uint64_t(std::max<int64_t>(
                    TileDisplacement2D(int32_t((blocks_x_read - 1) & ~31u),
                                            int32_t((blocks_and_read - 1) & ~31u), pitch_blocks,
                                            log2_block),
                    0)) +
                    (log2_block == 0   ? 0xA00u
                     : log2_block == 1 ? 0xC00u
                                        : (0x400u << log2_block))
              : uint64_t(std::max(pitch_blocks, blocks_x_read)) * tf.bytes * (blocks_and_read - 1) +
                    uint64_t(blocks_x_read) * tf.bytes;
      const uint64_t raw_start = uint64_t(base) & 0x1FFFFFFF;
      const uint64_t extension = (read_layers - 1) * stride_face + extension_layer;
      if (raw_start + extension <= kPhysicalMemory) {
        if (sampling_fingerprints_ < 0) {
          const int32_t each = REXCVAR_GET(masseffect_native_fingerprints_sampling);
          sampling_fingerprints_ = each >= 2 ? std::min<int32_t>(each, 64) : 0;
          REXLOG_INFO("[native] C3: sampled recheck of stable textures (masseffect_native_fingerprints_sampling) "
                      "= {}",
                      sampling_fingerprints_ ? fmt::format("YES, 1 in {} full; the first {} with both fingerprints",
                                                      sampling_fingerprints_, kSamplesToCheck)
                                        : std::string("no, always the full fingerprint"));
        }
        const uint64_t bytes_complete = extension + extension_mips;
        const uint64_t bytes_of_sample = BytesSample(extension) + BytesSample(extension_mips);
        const bool with_sample = sampling_fingerprints_ > 0 && texture.image.prepared && texture.interval >= 4 &&
                                 bytes_of_sample * 2 <= bytes_complete;
        const bool sample_util = with_sample && texture.interval >= 8 && texture.valid_sample;
        const bool sample_only = sample_util && checked_samples_ >= kSamplesToCheck &&
                                  texture.consecutive_samples + 1u < uint32_t(sampling_fingerprints_);
        const uint64_t bytes_sample = with_sample ? bytes_of_sample : 0;
        const uint64_t bytes_fingerprint = sample_only ? bytes_sample : bytes_complete + bytes_sample;
        if (frame_fingerprints_ != frame_) {
          frame_fingerprints_ = frame_;
          bytes_frame_fingerprint_ = 0;
        }
        if (budget_fingerprints_ < 0) {
          budget_fingerprints_ = std::max(REXCVAR_GET(masseffect_native_fingerprints_kb_frame), 0);
          REXLOG_INFO("[native] C3: texture recheck budget = {} KB per frame{}",
                      budget_fingerprints_, budget_fingerprints_ ? "" : " (no limit)");
        }
        if (budget_fingerprints_ && texture.image.prepared && texture.interval >= 8 &&
            texture.postponements < kPostponementMax && bytes_frame_fingerprint_ > 0 &&
            bytes_frame_fingerprint_ + bytes_fingerprint > uint64_t(budget_fingerprints_) * 1024) {
          ++texture.postponements;
          texture.next = frame_ + 1 + (key & 1);
          valid_until = texture.next - 1;
          masseffect::waits::g_postponed_fingerprints.fetch_add(1, std::memory_order_relaxed);
          return;
        }
        texture.postponements = 0;
        bytes_frame_fingerprint_ += bytes_fingerprint;
        masseffect::waits::g_bytes_fingerprint.fetch_add(bytes_fingerprint, std::memory_order_relaxed);
        const auto start_raw_fingerprint = std::chrono::steady_clock::now();
        const uint8_t* const raw_base = memory_->TranslatePhysical(uint32_t(raw_start));
        const uint8_t* const raw_mips = extension_mips ? memory_->TranslatePhysical(uint32_t(dir_mips)) : nullptr;
        uint64_t sample = 0;
        if (with_sample) {
          sample = SampleFingerprint(raw_base, extension, 0);
          if (extension_mips) {
            sample = SampleFingerprint(raw_mips, extension_mips, sample);
          }
          bytes_sample_ += bytes_sample;
          ReportSampling(start_raw_fingerprint);
        }
        const bool equal_sample = sample_util && sample == texture.sample_fingerprint;
        if (sample_only && equal_sample) {
          masseffect::waits::g_ns_raw_fingerprint.fetch_add(
              uint64_t(std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() -
                                                                            start_raw_fingerprint)
                           .count()),
              std::memory_order_relaxed);
          ++texture.consecutive_samples;
          ++samples_hits_;
          bytes_saved_sample_ += bytes_complete - bytes_sample;
          texture.interval = std::min<uint32_t>(texture.interval * 2, CapInterval(texture));
          texture.next = frame_ + texture.interval + (texture.interval >= 32 ? (key >> 7) & 7 : 0);
          valid_until = texture.next - 1;
          return;
        }
        if (sample_only) {
          ++distinct_samples_;
          bytes_frame_fingerprint_ += bytes_complete;
          masseffect::waits::g_bytes_fingerprint.fetch_add(bytes_complete, std::memory_order_relaxed);
        }
        uint64_t raw_fingerprint = PmullFingerprintOrXxh3(raw_base, size_t(extension), 0, false);
        if (extension_mips) {
          raw_fingerprint = PmullFingerprintOrXxh3(raw_mips, size_t(extension_mips), raw_fingerprint, true);
        }
        masseffect::waits::g_ns_raw_fingerprint.fetch_add(
            uint64_t(std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() -
                                                                          start_raw_fingerprint)
                         .count()),
            std::memory_order_relaxed);
        const bool complete_equal = texture.image.prepared && raw_fingerprint == texture.raw_fingerprint;
        if (sample_util && !sample_only) {
          ++checked_samples_;
          ++samples_with_the_two_;
          if (equal_sample && !complete_equal) {
            REXLOG_ERROR("[native] C3: the SAMPLE of texture {:08X} {}x{} format {} ({} KB base and {} KB of "
                         "mips) did not see a change that the full fingerprint did. Fingerprint sampling is SWITCHED OFF "
                         "(after {} rechecks with both).",
                         uint32_t(raw_start), width, height, format, extension >> 10, extension_mips >> 10,
                         checked_samples_);
            sampling_fingerprints_ = 0;
          } else if (checked_samples_ == kSamplesToCheck) {
            REXLOG_INFO("[native] C3: fingerprint sampling: {} rechecks with both fingerprints, no "
                        "disagreement. Sampling continues, with 1 in {} full.",
                        checked_samples_, sampling_fingerprints_);
          }
        }
        if (complete_equal) {
          if (with_sample && sampling_fingerprints_ > 0) {
            texture.sample_fingerprint = sample;
            texture.valid_sample = true;
          }
          texture.consecutive_samples = 0;
          texture.interval = std::min<uint32_t>(texture.interval * 2, CapInterval(texture));
          texture.next = frame_ + texture.interval + (texture.interval >= 32 ? (key >> 7) & 7 : 0);
          valid_until = texture.next - 1;
          return;
        }
        texture.valid_sample = false;
        if (texture.image.prepared && texture.interval >= 2 && texture.late_changes < 255) {
          ++texture.late_changes;
        }
        if (texture.image.prepared && texture.interval >= 4) {
          static uint32_t late_changes = 0;
          ++late_changes;
          if (late_changes <= 64 || (late_changes & 1023) == 0)
            REXLOG_INFO("[native] ME stable texture changed at {:08X} {}x{} format {} after interval {} (maximum "
                        "delay {} frames; late changes {}, sample {})",
                        uint32_t(raw_start), width, height, format, texture.interval, texture.interval,
                        late_changes, sample_only ? "sample only" : "full");
        }
        texture.consecutive_samples = 0;
        texture.raw_fingerprint = raw_fingerprint;
        NoteContentTexture(texture, key);
      }
    }
    const uint32_t blocks_x_host = (texture.image.width + tf.block - 1) / tf.block;
    const uint32_t blocks_y_host = (texture.image.height + tf.block - 1) / tf.block;
    const size_t bytes_layer = size_t(blocks_x_host) * blocks_y_host * tf.bytes;
    std::vector<uint8_t>& data = temporal_;
    std::array<size_t, 16> bytes_layer_level{};
    size_t bytes_data = 0;
    for (uint32_t n = 0; n < texture.levels; ++n) {
      const uint32_t bx_host = (std::max(texture.image.width >> n, 1u) + tf.block - 1) / tf.block;
      const uint32_t by_host = (std::max(texture.image.height >> n, 1u) + tf.block - 1) / tf.block;
      texture.level_displacement[n] = uint32_t(bytes_data);
      bytes_layer_level[n] = size_t(bx_host) * by_host * tf.bytes;
      bytes_data += bytes_layer_level[n] * layers * (background ? background : 1);
    }
    data.assign(bytes_data, 0);
    const bool tile = (f[0] >> 31) & 0x1;
    if (volume && !ReadVolume(f, tf, blocks_x, blocks_y, background, blocks_x_host,
                                blocks_y_host, pitch_blocks, tile, data)) {
      Warn(33, "texture outside memory");
      if (!texture.image.prepared) {
        slot = 0;
      }
      return;
    }
    for (uint32_t c = 0; c < (volume || !read_base ? 0u : read_layers); ++c) {
      const uint64_t address = dir_base + c * stride_face;
      if (!ReadLevel(address, tile, pitch_blocks, uint64_t(std::max(pitch_blocks, blocks_x)) * tf.bytes, tf,
                     base_ox, base_oy, blocks_x, blocks_y, blocks_x_host, data.data() + bytes_layer * c)) {
        Warn(33, "texture outside memory");
        if (!texture.image.prepared) {
          slot = 0;
        }
        return;
      }
    }
    for (uint32_t n = 1; n < texture.levels; ++n) {
      const uint32_t s = packed_level == 0 ? 0 : std::min(n, packed_level);
      uint32_t ox = 0;
      uint32_t oy = 0;
      if (n >= packed_level) {
        PackedDisplacement(width, height, tf.block, n, ox, oy);
      }
      const uint32_t bx_guest = (std::max(width >> n, 1u) + tf.block - 1) / tf.block;
      const uint32_t by_guest = (std::max(height >> n, 1u) + tf.block - 1) / tf.block;
      const uint32_t bx_host = (std::max(texture.image.width >> n, 1u) + tf.block - 1) / tf.block;
      const uint32_t by_host = (std::max(texture.image.height >> n, 1u) + tf.block - 1) / tf.block;
      for (uint32_t c = 0; c < layers; ++c) {
        const uint64_t address = dir_mips + regions[s].displacement + c * regions[s].stride;
        if (!ReadLevel(address, tile, regions[s].pitch_blocks, regions[s].row_bytes, tf, ox, oy,
                       std::min(bx_guest, bx_host), std::min(by_guest, by_host), bx_host,
                       data.data() + texture.level_displacement[n] + bytes_layer_level[n] * c)) {
          Warn(39, "mip level outside memory: left at zero");
          break;
        }
      }
    }
    const auto order = static_cast<xenos::Endian>((f[1] >> 6) & 0x3);
    if (tile_fast_ > 0 && order != xenos::Endian::kNone && (tf.unit_order == 2 || tf.unit_order == 4)) {
      ++seen_orders_;
      const bool check = seen_orders_ <= kLevelsToCheck || seen_orders_ % kCheckAOfEach == 0;
      if (check) {
        check_tile_ = data;
      }
      ChangeOrderBytes(data.data(), data.size(), tf.unit_order, uint32_t(order));
      if (check) {
        ++checked_orders_;
        OrderOfAlways(check_tile_, tf.unit_order, order);
        if (check_tile_ != data) {
          REXLOG_ERROR("[native] C3: the fast order change does NOT match (unit {}, order {}, {} bytes). The "
                       "fast order and untiling are SWITCHED OFF.",
                       tf.unit_order, uint32_t(order), data.size());
          data.swap(check_tile_);
          tile_fast_ = 0;
        } else if (checked_orders_ == kLevelsToCheck) {
          REXLOG_INFO("[native] C3: fast order change: {} textures checked against the regular path, all "
                      "equal.",
                      checked_orders_);
        }
      }
    } else {
      OrderOfAlways(data, tf.unit_order, order);
    }
    if (format == 60) ExpandCtx1(texture, data, bytes_layer_level, layers * (background ? background : 1));
    const auto start_data_fingerprint = std::chrono::steady_clock::now();
    const uint64_t fingerprint = texture.image.prepared ? XXH3_64bits(data.data(), data.size()) : 0;
    masseffect::waits::g_ns_data_fingerprint.fetch_add(
        uint64_t(std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() -
                                                                      start_data_fingerprint)
                     .count()),
        std::memory_order_relaxed);
    if (texture.image.prepared && fingerprint == texture.fingerprint) {
      texture.interval = std::min<uint32_t>(texture.interval * 2, CapInterval(texture));
      texture.next = frame_ + texture.interval;
      valid_until = texture.next - 1;
      return;
    }
    texture.interval = 1;
    texture.next = frame_ + 1;
    texture.fingerprint = fingerprint;
    texture.data.swap(data);
    texture.needs_upload = true;
    textures_to_upload_.push_back(&texture);
    masseffect::waits::g_textures_uploads.fetch_add(1, std::memory_order_relaxed);
    masseffect::waits::g_bytes_uploaded.fetch_add(texture.data.size(), std::memory_order_relaxed);
    bytes_upload += (texture.data.size() + 3) & ~size_t(3);
  }

  static constexpr uint32_t kReuseLookMax = 8;
  static constexpr uint32_t kReuseDetails = 8;

  bool DiagReuse() {
    if (diag_reuse_ < 0) {
      diag_reuse_ = REXCVAR_GET(masseffect_native_diag_reuse) ? 1 : 0;
      REXLOG_INFO("[native] C3: measurement of new textures with the content of another live one "
                  "(masseffect_native_diag_reuse) = {}",
                  diag_reuse_ ? "YES (counting only: changes nothing)" : "no");
    }
    return diag_reuse_ > 0;
  }

  static uint64_t ContentKey(const Texture& texture) {
    const uint64_t shape[4] = {texture.shape_content, (uint64_t(texture.image.format) << 32) | texture.levels,
                               (uint64_t(texture.image.width) << 32) | texture.image.height, texture.layers};
    return XXH3_64bits_withSeed(shape, sizeof(shape), texture.raw_fingerprint) | 1;
  }

  void RemoveContentTexture(Texture& texture, uint64_t key) {
    if (!texture.content_key) {
      return;
    }
    const auto [from, until] = live_per_content_.equal_range(texture.content_key);
    for (auto it = from; it != until; ++it) {
      if (it->second == key) {
        live_per_content_.erase(it);
        break;
      }
    }
    if (live_per_content_.find(texture.content_key) == live_per_content_.end() && distinct_contents_) {
      --distinct_contents_;
    }
    texture.content_key = 0;
  }

  void NoteContentTexture(Texture& texture, uint64_t key) {
    if (!DiagReuse()) {
      return;
    }
    RemoveContentTexture(texture, key);
    const uint64_t content = ContentKey(texture);
    if (texture.content_per_measure) {
      texture.content_per_measure = false;
      ++reuse_new_;
      reuse_bytes_new_ += texture.bytes;
      const Texture* equal = nullptr;
      const Texture* cold = nullptr;
      uint32_t looked = 0;
      const auto [from, until] = live_per_content_.equal_range(content);
      for (auto it = from; it != until; ++it) {
        if (looked++ >= kReuseLookMax) {
          ++reuse_no_look_;
          break;
        }
        const auto other = textures_.find(it->second);
        if (other == textures_.end() || &other->second == &texture) {
          continue;
        }
        const Texture& t = other->second;
        if (t.content_key != content || t.image.image == VK_NULL_HANDLE || !t.image.prepared) {
          continue;
        }
        equal = &t;
        if (t.frame != UINT64_MAX && t.frame + kFramesNoUsageForDrop < frame_) {
          cold = &t;
          break;
        }
      }
      if (equal) {
        ++reuse_match_;
        reuse_bytes_match_ += texture.bytes;
      }
      if (cold) {
        ++reuse_cold_;
        reuse_bytes_cold_ += texture.bytes;
      }
      if (equal && reuse_details_ < kReuseDetails) {
        ++reuse_details_;
        const Texture& t = cold ? *cold : *equal;
        MASSEFFECT_REPORT_RING("[native] C3 reuse by content (measurement only): new texture {:08X} "
                             "({}x{}, VkFormat {}, {} levels, {} layers, {} KB) has the same content and shape as "
                             "{:08X}, {}",
                             texture.address, texture.image.width, texture.image.height,
                             uint32_t(texture.image.format), texture.levels, texture.layers, texture.bytes >> 10,
                             t.address,
                             cold ? fmt::format("unchecked for {} frames", frame_ - t.frame)
                                  : std::string("still in use"));
      }
    }
    if (live_per_content_.find(content) == live_per_content_.end()) {
      ++distinct_contents_;
    }
    live_per_content_.emplace(content, key);
    texture.content_key = content;
  }

  void ReportReuse() {
    if (diag_reuse_ <= 0) {
      return;
    }
    const auto now = std::chrono::steady_clock::now();
    if (now - report_reuse_ < std::chrono::seconds(10)) {
      return;
    }
    report_reuse_ = now;
    if (reuse_new_) {
      const uint64_t pointed = uint64_t(live_per_content_.size());
      MASSEFFECT_REPORT_RING(
          "[native] C3 reuse by content (measurement only), last 10 s: {} new textures with fingerprint "
          "({:.1f} MB); {} with the same content and shape as another live one ({:.1f} MB), {} of them with one "
          "unchecked for more than {} frames ({:.1f} MB); {} with more than {} equal ones not fully inspected | in the "
          "cache: {} textures with fingerprint in {} distinct contents ({} repeated)",
          reuse_new_, double(reuse_bytes_new_) / 1048576.0, reuse_match_,
          double(reuse_bytes_match_) / 1048576.0, reuse_cold_, kFramesNoUsageForDrop,
          double(reuse_bytes_cold_) / 1048576.0, reuse_no_look_, kReuseLookMax, pointed,
          distinct_contents_, pointed - std::min(pointed, distinct_contents_));
    }
    reuse_new_ = 0;
    reuse_match_ = 0;
    reuse_cold_ = 0;
    reuse_no_look_ = 0;
    reuse_bytes_new_ = 0;
    reuse_bytes_match_ = 0;
    reuse_bytes_cold_ = 0;
  }

  void ReportSampling(std::chrono::steady_clock::time_point now) {
    if (now - report_sampling_ < std::chrono::seconds(30)) {
      return;
    }
    if (report_sampling_ != std::chrono::steady_clock::time_point{}) {
      MASSEFFECT_REPORT_RING("[native] C3 fingerprint sampling: {} rechecks resolved with the sample ({:.1f} MB read and "
                  "{:.1f} MB unread), {} with a changed sample and {} with both fingerprints since the previous line; "
                  "{} with both since the start",
                  samples_hits_, double(bytes_sample_) / 1048576.0,
                  double(bytes_saved_sample_) / 1048576.0, distinct_samples_, samples_with_the_two_,
                  checked_samples_);
    }
    report_sampling_ = now;
    samples_hits_ = 0;
    distinct_samples_ = 0;
    samples_with_the_two_ = 0;
    bytes_sample_ = 0;
    bytes_saved_sample_ = 0;
  }

  bool ReadLevel(uint64_t address, bool tile, uint32_t pitch_blocks, uint64_t row_bytes,
                 const TextureFormat& tf, uint32_t ox, uint32_t oy, uint32_t bx, uint32_t by, uint32_t bx_host,
                 uint8_t* target) {
    if (!bx || !by) {
      return true;
    }
    const uint32_t log2 = tf.bytes >= 16 ? 4 : tf.bytes >= 8 ? 3 : tf.bytes >= 4 ? 2 : tf.bytes >= 2 ? 1 : 0;
    const uint64_t end =
        tile ? uint64_t(std::max<int64_t>(TileDisplacement2D(int32_t((ox + bx + 31) & ~31u),
                                                                     int32_t((oy + by + 31) & ~31u),
                                                                     pitch_blocks, log2),
                                             0))
                : row_bytes * (oy + by - 1) + uint64_t(ox + bx) * tf.bytes;
    if (address + end > kPhysicalMemory) {
      return false;
    }
    const uint8_t* source = memory_->TranslatePhysical(uint32_t(address));
    const uint64_t audit_bytes = uint64_t(bx) * by * tf.bytes;
    bool audit_level = StartPayloadAudit(0, audit_bytes);
    std::vector<uint64_t> audit_offsets;
    std::vector<uint8_t> audit_raw;
    uint64_t audit_before = 0;
    if (audit_level) {
      audit_offsets.reserve(size_t(bx) * by);
      for (uint32_t y = 0; y < by && audit_level; ++y) {
        for (uint32_t x = 0; x < bx; ++x) {
          const int64_t offset = tile
              ? TileDisplacement2D(int32_t(ox + x), int32_t(oy + y), pitch_blocks, log2)
              : int64_t(row_bytes * (oy + y) + uint64_t(ox + x) * tf.bytes);
          if (offset < 0 || uint64_t(offset) > kPhysicalMemory ||
              address + uint64_t(offset) + tf.bytes > kPhysicalMemory) {
            audit_level = false;
            ++me_payload_invalid_;
            --me_payload_checked_[0];
            me_payload_bytes_[0] -= audit_bytes;
            break;
          }
          audit_offsets.push_back(uint64_t(offset));
        }
      }
      if (audit_level) {
        audit_raw.resize(size_t(audit_bytes));
        for (size_t i = 0; i < audit_offsets.size(); ++i)
          std::memcpy(audit_raw.data() + i * tf.bytes, source + audit_offsets[i], tf.bytes);
        audit_before = XXH3_64bits(audit_raw.data(), audit_raw.size());
      }
    }
    const auto finish_payload_level = [&] {
      if (!audit_level) return;
      for (uint32_t y = 0; y < by; ++y)
        std::memcpy(audit_raw.data() + size_t(y) * bx * tf.bytes,
                    target + size_t(y) * bx_host * tf.bytes, size_t(bx) * tf.bytes);
      const uint64_t staged = XXH3_64bits(audit_raw.data(), audit_raw.size());
      for (size_t i = 0; i < audit_offsets.size(); ++i)
        std::memcpy(audit_raw.data() + i * tf.bytes, source + audit_offsets[i], tf.bytes);
      FinalizePayloadAudit(0, address, audit_bytes, audit_before,
                            XXH3_64bits(audit_raw.data(), audit_raw.size()), staged);
    };
    if (!tile) {
      for (uint32_t y = 0; y < by; ++y) {
        std::memcpy(target + size_t(y) * bx_host * tf.bytes,
                    source + uint64_t(oy + y) * row_bytes + uint64_t(ox) * tf.bytes, size_t(bx) * tf.bytes);
      }
      finish_payload_level();
      return true;
    }
    if (tile_fast_ < 0) {
      tile_fast_ = REXCVAR_GET(masseffect_native_tile_fast) ? 1 : 0;
      REXLOG_INFO("[native] C3: fast untiling (masseffect_native_tile_fast) = {}",
                  tile_fast_ ? "YES, checking the first levels against the regular path" : "no");
    }
    if (tile_fast_ && tf.bytes == (1u << log2)) {
      switch (log2) {
        case 0: UntileLevel<0>(source, pitch_blocks, ox, oy, bx, by, bx_host, target); break;
        case 1: UntileLevel<1>(source, pitch_blocks, ox, oy, bx, by, bx_host, target); break;
        case 2: UntileLevel<2>(source, pitch_blocks, ox, oy, bx, by, bx_host, target); break;
        case 3: UntileLevel<3>(source, pitch_blocks, ox, oy, bx, by, bx_host, target); break;
        default: UntileLevel<4>(source, pitch_blocks, ox, oy, bx, by, bx_host, target); break;
      }
      ++seen_levels_;
      if (seen_levels_ <= kLevelsToCheck || seen_levels_ % kCheckAOfEach == 0) {
        ++checked_levels_;
        check_tile_.assign(size_t(by) * bx_host * tf.bytes, 0);
        for (uint32_t y = 0; y < by; ++y) {
          std::memcpy(check_tile_.data() + size_t(y) * bx_host * tf.bytes,
                      target + size_t(y) * bx_host * tf.bytes, size_t(bx) * tf.bytes);
        }
        ReadLevelTileOfAlways(source, pitch_blocks, log2, tf.bytes, ox, oy, bx, by, bx_host, target);
        bool equal = true;
        for (uint32_t y = 0; y < by && equal; ++y) {
          equal = std::memcmp(check_tile_.data() + size_t(y) * bx_host * tf.bytes,
                                target + size_t(y) * bx_host * tf.bytes, size_t(bx) * tf.bytes) == 0;
        }
        if (!equal) {
          REXLOG_ERROR("[native] C3: fast untiling does NOT match ({}x{} blocks of {} bytes, pitch {}, "
                       "from {},{}). It is SWITCHED OFF and the regular path is used.",
                       bx, by, tf.bytes, pitch_blocks, ox, oy);
          tile_fast_ = 0;
        } else if (checked_levels_ == kLevelsToCheck) {
          REXLOG_INFO("[native] C3: fast untiling: {} levels checked against the regular path, all "
                      "equal. The fast path continues.",
                      checked_levels_);
        }
      }
      finish_payload_level();
      return true;
    }
    ReadLevelTileOfAlways(source, pitch_blocks, log2, tf.bytes, ox, oy, bx, by, bx_host, target);
    finish_payload_level();
    return true;
  }

  static void OrderOfAlways(std::vector<uint8_t>& data, uint32_t unit, xenos::Endian order) {
    if (unit == 2 && order != xenos::Endian::kNone) {
      for (size_t i = 0; i + 1 < data.size(); i += 2) {
        uint16_t v;
        std::memcpy(&v, data.data() + i, 2);
        v = xenos::GpuSwap(v, order);
        std::memcpy(data.data() + i, &v, 2);
      }
    } else if (unit == 4 && order != xenos::Endian::kNone) {
      for (size_t i = 0; i + 3 < data.size(); i += 4) {
        uint32_t v;
        std::memcpy(&v, data.data() + i, 4);
        v = xenos::GpuSwap(v, order);
        std::memcpy(data.data() + i, &v, 4);
      }
    }
  }

  static void ReadLevelTileOfAlways(const uint8_t* source, uint32_t pitch_blocks, uint32_t log2, uint32_t bytes,
                                        uint32_t ox, uint32_t oy, uint32_t bx, uint32_t by, uint32_t bx_host,
                                        uint8_t* target) {
    for (uint32_t y = 0; y < by; ++y) {
      for (uint32_t x = 0; x < bx; ++x) {
        const int32_t displacement =
            TileDisplacement2D(int32_t(ox + x), int32_t(oy + y), pitch_blocks, log2);
        std::memcpy(target + (size_t(y) * bx_host + x) * bytes, source + displacement, bytes);
      }
    }
  }

  bool ReadVolume(const uint32_t* f, const TextureFormat& tf, uint32_t blocks_x,
                   uint32_t blocks_y, uint32_t background, uint32_t blocks_x_host,
                   uint32_t blocks_y_host, uint32_t pitch_blocks, bool tile,
                   std::vector<uint8_t>& data) {
    const uint64_t address = uint64_t((f[1] >> 12) << 12) & 0x1FFFFFFF;
    const uint32_t log2 = tf.bytes >= 16 ? 4 : tf.bytes >= 8 ? 3 : tf.bytes >= 4 ? 2
                                                             : tf.bytes >= 2 ? 1 : 0;
    const uint64_t row = uint64_t((pitch_blocks + 31) & ~uint32_t(31)) * tf.bytes;
    const uint64_t cut = row * ((blocks_y + 31) & ~uint32_t(31));
    const uint64_t end =
        tile ? uint64_t(std::max<int64_t>(
                      TileDisplacement3D(int32_t((blocks_x + 31) & ~31u),
                                              int32_t((blocks_y + 31) & ~31u),
                                              int32_t((background + 3) & ~3u), pitch_blocks,
                                              blocks_y, log2),
                      0))
                : cut * background;
    if (address + end > kPhysicalMemory) {
      return false;
    }
    const uint8_t* source = memory_->TranslatePhysical(uint32_t(address));
    const size_t bytes_cut = size_t(blocks_x_host) * blocks_y_host * tf.bytes;
    for (uint32_t z = 0; z < background; ++z) {
      for (uint32_t y = 0; y < blocks_y; ++y) {
        for (uint32_t x = 0; x < blocks_x; ++x) {
          const uint64_t displacement =
              tile ? uint64_t(TileDisplacement3D(int32_t(x), int32_t(y), int32_t(z),
                                                         pitch_blocks, blocks_y, log2))
                      : z * cut + y * row + uint64_t(x) * tf.bytes;
          std::memcpy(data.data() + bytes_cut * z + (size_t(y) * blocks_x_host + x) * tf.bytes,
                      source + displacement, tf.bytes);
        }
      }
    }
    return true;
  }

  static VkImageCreateInfo InfoImageTexture(VkFormat format, uint32_t width, uint32_t height, uint32_t layers,
                                             uint32_t background, uint32_t levels) {
    VkImageCreateInfo info{};
    info.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
    info.imageType = background ? VK_IMAGE_TYPE_3D : VK_IMAGE_TYPE_2D;
    info.flags = layers == 6 ? VK_IMAGE_CREATE_CUBE_COMPATIBLE_BIT : 0;
    info.format = format;
    info.extent = {width, height, background ? background : 1};
    info.mipLevels = std::max(levels, 1u);
    info.arrayLayers = layers;
    info.samples = VK_SAMPLE_COUNT_1_BIT;
    info.tiling = VK_IMAGE_TILING_OPTIMAL;
    info.usage = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
    info.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    info.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    return info;
  }

  bool CreateTexture(ImageNative& image, VkFormat format, uint32_t width, uint32_t height,
                    uint32_t layers = 1, uint32_t background = 0, uint32_t levels = 1, bool emergency = true) {
    const VkImageCreateInfo info = InfoImageTexture(format, width, height, layers, background, levels);
    bool reserved = false;
    if (pool_textures_.Active()) {
      VkImage image_pool = VK_NULL_HANDLE;
      if (dfn_.vkCreateImage(device_, &info, nullptr, &image_pool) == VK_SUCCESS) {
        VkMemoryRequirements req{};
        dfn_.vkGetImageMemoryRequirements(device_, image_pool, &req);
        VkDeviceMemory block = VK_NULL_HANDLE;
        VkDeviceSize offset = 0;
        uint32_t id_block = 0xFFFFFFFFu;
        if (pool_textures_.Reserve(req, block, offset, id_block) &&
            dfn_.vkBindImageMemory(device_, image_pool, block, offset) == VK_SUCCESS) {
          image.image = image_pool;
          image.memory = VK_NULL_HANDLE;
          image.pool_block = id_block;
          reserved = true;
        } else {
          if (id_block != 0xFFFFFFFFu) {
            pool_textures_.Release(id_block);
          }
          dfn_.vkDestroyImage(device_, image_pool, nullptr);
          pool_textures_.NoteDedicated();
        }
      }
    }
    if (!reserved) {
      image.pool_block = 0xFFFFFFFFu;
      reserved = rex::ui::vulkan::util::CreateDedicatedAllocationImage(
          vulkan_device_, info, rex::ui::vulkan::util::MemoryPurpose::kDeviceLocal, image.image,
          image.memory);
    }
    if (!reserved) {
      image.pool_block = 0xFFFFFFFFu;
      if (!emergency || !DropTexturesPerMissingOfMemory() ||
          !rex::ui::vulkan::util::CreateDedicatedAllocationImage(
              vulkan_device_, info, rex::ui::vulkan::util::MemoryPurpose::kDeviceLocal, image.image,
              image.memory)) {
        REXLOG_ERROR("[native] C3: out of GPU memory for a {}x{} texture ({} levels, {} layers) and "
                     "{}; {} textures and {} MB remain",
                     width, height, std::max(levels, 1u), layers,
                     emergency ? "releasing the cache was not enough"
                                : "without releasing the cache (from CollectBindings; it is recreated at its next check)",
                     textures_.size(), bytes_textures_ >> 20);
        return false;
      }
    }
    image.width = width;
    image.height = height;
    image.format = format;
    image.prepared = false;
    return true;
  }

  bool UploadTexture(Texture& texture) {
    const VkCommandBuffer upload = context_->CommandsUpload();
    if (!upload || !texture.needs_upload) {
      return upload != VK_NULL_HANDLE;
    }
    {
      auto& c = uploads_by_format_[texture.image.format];
      ++c.first;
      c.second += texture.data.size();
    }
    VkDeviceSize offset;
    Reserve(texture.data.size(), 16, offset);
    std::memcpy(upload_data_ + offset, texture.data.data(), texture.data.size());
    if (texture.in_flight && !PostponeCopy(texture, offset, upload)) {
      CollectBindings(true);
    }
    if (!texture.in_flight && texture.image.image != VK_NULL_HANDLE) {
      if (!texture.image.prepared) {
        Barrier(upload, texture.image.image, texture.layers);
        texture.image.prepared = true;
      }
      RecordCopyTexture(upload, texture, offset);
    }
    texture.needs_upload = false;
    if (texture.data.capacity() > temporal_.capacity()) {
      temporal_.swap(texture.data);
    }
    std::vector<uint8_t>().swap(texture.data);
    ++uploads_texture_;
    return true;
  }

  void ExpandCtx1(Texture& texture, std::vector<uint8_t>& data, const std::array<size_t, 16>& bytes_layer_level,
                  uint32_t slices) {
    std::array<uint32_t, 16> displacement{};
    size_t total = 0;
    for (uint32_t n = 0; n < texture.levels; ++n) {
      const size_t w = std::max(texture.image.width >> n, 1u), h = std::max(texture.image.height >> n, 1u);
      displacement[n] = uint32_t(total);
      total += w * h * 2 * slices;
    }
    ctx1_texels_.assign(total, 0);
    for (uint32_t n = 0; n < texture.levels; ++n) {
      const uint32_t w = std::max(texture.image.width >> n, 1u), h = std::max(texture.image.height >> n, 1u);
      const uint32_t bx = (w + 3) / 4, by = (h + 3) / 4;
      if (size_t(bx) * by * 8 > bytes_layer_level[n]) continue;
      for (uint32_t slice = 0; slice < slices; ++slice) {
        const uint8_t* const blocks = data.data() + texture.level_displacement[n] + bytes_layer_level[n] * slice;
        uint8_t* const texels = ctx1_texels_.data() + displacement[n] + size_t(w) * h * 2 * slice;
        for (uint32_t yb = 0; yb < by; ++yb) {
          for (uint32_t xb = 0; xb < bx; ++xb) {
            DecodeCtx1Block(blocks + (size_t(yb) * bx + xb) * 8, texels + (size_t(yb) * 4 * w + size_t(xb) * 4) * 2,
                            size_t(w) * 2, std::min(4u, w - xb * 4), std::min(4u, h - yb * 4));
          }
        }
      }
    }
    data.swap(ctx1_texels_);
    texture.level_displacement = displacement;
    ++ctx1_expanded_;
    ctx1_expanded_bytes_ += total;
  }

  void RecordCopyTexture(VkCommandBuffer upload, const Texture& texture, VkDeviceSize offset) {
    VkMemoryBarrier before{};
    before.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER;
    before.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    before.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    dfn_.vkCmdPipelineBarrier(upload, VK_PIPELINE_STAGE_TRANSFER_BIT,
                              VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 1, &before,
                              0, nullptr, 0, nullptr);
    std::array<VkBufferImageCopy, 16> copies{};
    for (uint32_t n = 0; n < texture.levels; ++n) {
      VkBufferImageCopy& copy = copies[n];
      copy.bufferOffset = offset + texture.level_displacement[n];
      copy.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, n, 0, texture.layers};
      copy.imageExtent = {std::max(texture.image.width >> n, 1u), std::max(texture.image.height >> n, 1u),
                           texture.background ? texture.background : 1};
    }
    dfn_.vkCmdCopyBufferToImage(upload, upload_, texture.image.image, VK_IMAGE_LAYOUT_GENERAL,
                                texture.levels, copies.data());
  }

  VkResult CreateViewTexture(VkImage image, VkFormat format, uint32_t swizzle, uint16_t swizzle_host, uint32_t heap,
                             VkImageView& view) {
    VkImageViewCreateInfo info{};
    info.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
    info.image = image;
    info.viewType = heap == 2   ? VK_IMAGE_VIEW_TYPE_CUBE
                    : heap == 1 ? VK_IMAGE_VIEW_TYPE_3D
                                  : VK_IMAGE_VIEW_TYPE_2D;
    info.format = format;
    info.components = MappingComponents(swizzle, swizzle_host);
    info.subresourceRange = {IsDepth(format)
                                 ? VkImageAspectFlags(VK_IMAGE_ASPECT_DEPTH_BIT)
                                 : VkImageAspectFlags(VK_IMAGE_ASPECT_COLOR_BIT),
                             0, VK_REMAINING_MIP_LEVELS, 0, heap == 2 ? 6u : 1u};
    return dfn_.vkCreateImageView(device_, &info, nullptr, &view);
  }

  static uint64_t ViewKey(VkImage image, uint32_t swizzle, uint16_t swizzle_host, uint32_t heap) {
    return XXH3_64bits_withSeed(&image, sizeof(image),
                                (uint64_t(heap) << 40) | (uint64_t(swizzle) << 16) | swizzle_host);
  }

  uint32_t SlotView(VkImage image, VkFormat format, uint32_t swizzle, uint16_t swizzle_host,
                       uint32_t heap = 0) {
    const uint64_t key = ViewKey(image, swizzle, swizzle_host, heap);
    if (const auto it = views_.find(key); it != views_.end()) {
      return it->second.slot;
    }
    if (!images_in_flight_.empty() && images_in_flight_.count(image)) {
      return SlotViewInFlight(key, image, format, swizzle, swizzle_host, heap);
    }
    View view;
    view.image = image;
    view.heap = heap;
    if (CreateViewTexture(image, format, swizzle, swizzle_host, heap, view.view) != VK_SUCCESS) {
      Warn(34, "could not create a texture view");
      return 0;
    }
    view.slot = ReserveSlot(heap);
    if (!view.slot) {
      dfn_.vkDestroyImageView(device_, view.view, nullptr);
      Warn(35, "texture pool full");
      return 0;
    }
    WriteImage(heap, view.slot, view.view);
    views_.emplace(key, view);
    views_per_image_[image].push_back(key);
    return view.slot;
  }

  uint32_t SlotSampler(const uint32_t* f, bool punctual = false) {
    {
      const uint32_t aniso = (f[3] >> 25) & 0x7;
      const int32_t bias = int32_t(f[4] << 10) >> 22;
      const uint32_t mip_max = (f[4] >> 6) & 0xF;
      const uint32_t bias_index = uint32_t(bias + 512);
      if (!((aniso_seen_ >> aniso) & 1u) || !seen_biases_[bias_index] || !((mip_max_seen_ >> mip_max) & 1u)) {
        aniso_seen_ |= 1u << aniso;
        seen_biases_[bias_index] = true;
        mip_max_seen_ |= 1u << mip_max;
        REXLOG_INFO("[native] C4 filters requested by the game (new value): anisotropic {}, mip bias {:.3f}, "
                    "max mip level {}, mag/min/mip filters {}/{}/{}{}",
                    aniso, float(bias) / 32.0f, mip_max, (f[3] >> 19) & 0x3, (f[3] >> 21) & 0x3,
                    (f[3] >> 23) & 0x3, punctual ? " (point sampling)" : "");
      }
    }
    const uint32_t field_filters = (f[3] >> 19) & 0xFFF;
    uint32_t field_mips = (f[4] >> 2) & 0xFF;
    static const bool mip_range =
        banjo::EnhancementActive(banjo::EnhancementGroup::kNonCpu, REXCVAR_GET(banjo_native_mip_range));
    if (mip_range) {
      const uint32_t dimension = (f[5] >> 9) & 0x3;
      uint32_t longest = 1;
      if (dimension == 2) {
        longest = std::max({f[2] & 0x7FFu, (f[2] >> 11) & 0x7FFu, (f[2] >> 22) & 0x3FFu}) + 1;
      } else if (dimension == 0) {
        longest = (f[2] & 0xFFFFFFu) + 1;
      } else {
        longest = std::max(f[2] & 0x1FFFu, (f[2] >> 13) & 0x1FFFu) + 1;
      }
      const uint32_t size_max = uint32_t(std::bit_width(longest)) - 1;
      const bool has_base = ((f[1] >> 12) & 0x1FFFFu) != 0, has_mips = ((f[5] >> 12) & 0x1FFFFu) != 0;
      uint32_t mip_min = 0, mip_max = 0;
      if (has_mips) {
        mip_min = std::min(field_mips & 0xFu, size_max);
        mip_max = std::max(std::min((field_mips >> 4) & 0xFu, size_max), mip_min);
        if (mip_max != 0 && !has_base && mip_min == 0) {
          mip_min = 1;
          ++samplers_baseless_;
        }
      }
      field_mips = mip_min | (mip_max << 4);
    }
    const uint32_t key = ((f[0] >> 10) & 0x1FF) | (field_filters << 9) |
                           (field_mips << 21) | ((f[5] & 0x3) << 29) |
                           (punctual ? 0x80000000u : 0u);
    if (const auto it = samplers_.find(key); it != samplers_.end()) {
      return it->second.second;
    }
    static constexpr VkSamplerAddressMode kModes[8] = {
        VK_SAMPLER_ADDRESS_MODE_REPEAT,          VK_SAMPLER_ADDRESS_MODE_MIRRORED_REPEAT,
        VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,   VK_SAMPLER_ADDRESS_MODE_MIRROR_CLAMP_TO_EDGE,
        VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,   VK_SAMPLER_ADDRESS_MODE_MIRROR_CLAMP_TO_EDGE,
        VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_BORDER, VK_SAMPLER_ADDRESS_MODE_MIRROR_CLAMP_TO_EDGE};
    const bool mirror = vulkan_device_->properties().samplerMirrorClampToEdge;
    const auto mode = [&](uint32_t value) {
      const VkSamplerAddressMode m = kModes[value & 0x7];
      return m == VK_SAMPLER_ADDRESS_MODE_MIRROR_CLAMP_TO_EDGE && !mirror
                 ? VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE
                 : m;
    };
    VkSamplerCreateInfo info{};
    info.sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO;
    info.magFilter =
        ((f[3] >> 19) & 0x3) == 1 && !punctual ? VK_FILTER_LINEAR : VK_FILTER_NEAREST;
    info.minFilter =
        ((f[3] >> 21) & 0x3) == 1 && !punctual ? VK_FILTER_LINEAR : VK_FILTER_NEAREST;
    const uint32_t mip = (field_filters >> 4) & 0x3;  
    info.mipmapMode =
        mip == 1 && !punctual ? VK_SAMPLER_MIPMAP_MODE_LINEAR : VK_SAMPLER_MIPMAP_MODE_NEAREST;
    info.addressModeU = mode(f[0] >> 10);
    info.addressModeV = mode(f[0] >> 13);
    info.addressModeW = mode(f[0] >> 16);
    info.minLod = float(field_mips & 0xF);
    info.maxLod = mip == 2 ? info.minLod + 0.25f : std::max(info.minLod, float((field_mips >> 4) & 0xF));
    if (REXCVAR_GET(banjo_diag_no_mips)) info.maxLod = info.minLod;
    info.borderColor = (f[5] & 0x3) == 1 ? VK_BORDER_COLOR_FLOAT_OPAQUE_WHITE
                                         : VK_BORDER_COLOR_FLOAT_TRANSPARENT_BLACK;
    {
      static const int32_t filter_aniso = REXCVAR_GET(masseffect_native_filter_aniso);
      const uint32_t aniso = (f[3] >> 25) & 0x7;
      if (filter_aniso > 0 && !punctual && aniso >= 1 && aniso <= 5 && info.maxLod > info.minLod) {
        info.magFilter = VK_FILTER_LINEAR;
        info.minFilter = VK_FILTER_LINEAR;
        info.mipmapMode = VK_SAMPLER_MIPMAP_MODE_LINEAR;
        const auto& properties = vulkan_device_->properties();
        if (filter_aniso > 1 && aniso > 1 && properties.samplerAnisotropy) {
          info.anisotropyEnable = VK_TRUE;
          info.maxAnisotropy = std::min(float(1u << (aniso - 1)), properties.maxSamplerAnisotropy);
        }
      }
    }
    {
      static const uint32_t aniso_request = uint32_t(std::max(0, int32_t(REXCVAR_GET(masseffect_anisotropic_native))));
      const auto& properties = vulkan_device_->properties();
      if (aniso_request > 1 && properties.samplerAnisotropy && info.minFilter == VK_FILTER_LINEAR &&
          info.mipmapMode == VK_SAMPLER_MIPMAP_MODE_LINEAR && info.maxLod > info.minLod) {
        info.anisotropyEnable = VK_TRUE;
        info.maxAnisotropy = std::max(1.0f, std::min(float(aniso_request), properties.maxSamplerAnisotropy));
        if (!aniso_recorded_) {
          aniso_recorded_ = true;
          REXLOG_INFO("[native] C4 anisotropic filtering {} on linear samplers with mips (requested {}, device "
                      "limit {}); single-level and point samplers unchanged",
                      info.maxAnisotropy, aniso_request, properties.maxSamplerAnisotropy);
        }
      }
    }
    VkSampler sampler;
    if (dfn_.vkCreateSampler(device_, &info, nullptr, &sampler) != VK_SUCCESS) {
      Warn(36, "could not create a sampler");
      return 0;
    }
    const uint32_t slot = ReserveSlot(3);
    if (!slot) {
      dfn_.vkDestroySampler(device_, sampler, nullptr);
      Warn(37, "sampler pool full");
      return 0;
    }
    WriteSampler(slot, sampler);
    samplers_.emplace(key, std::make_pair(sampler, slot));
    return slot;
  }

  bool PsAlphaOnly() { return REXCVAR_GET(masseffect_native_ps_alpha_only); }

  bool NoPsNoColor() { return REXCVAR_GET(masseffect_native_no_ps_no_color); }

  static uint32_t MemexportElementBytes(uint32_t format) {
    switch (format) {
      case 6: case 50: case 7: case 54: case 25: case 31: case 36:
        return 4;
      case 26: case 32: case 37:
        return 8;
      case 38:
        return 16;
      default:
        return 0;
    }
  }

  static void WriteVsTexture(uint32_t* slot, uint32_t heap, uint32_t texture, uint32_t sampler, uint32_t width,
                             uint32_t height) {
    if (heap < 3) slot[heap] = texture;
    slot[3] = sampler;
    const float inv[2] = {width ? 1.0f / float(width) : 0.0f, height ? 1.0f / float(height) : 0.0f};
    std::memcpy(slot + 4, inv, sizeof(inv));
  }

  static void WriteInvSize(uint32_t* shared, uint32_t register_value, uint32_t width, uint32_t height) {
    const float inv[2] = {width ? 1.0f / float(width) : 0.0f, height ? 1.0f / float(height) : 0.0f};
    std::memcpy(shared + kWordInvSize + register_value * 2, inv, sizeof(inv));
  }

  bool BeginPass(const uint32_t* r, const uint64_t keys[5], uint32_t pitch,
                   uint64_t pass_key) {
    pass_start_ = time_ ? std::chrono::steady_clock::now()
                                : std::chrono::steady_clock::time_point{};
    if (!PrepareEmpty()) {
      return false;
    }
    std::array<ImageNative*, 5> images{};
    for (uint32_t i = 0; i < 4; ++i) {
      if (keys[i]) {
        images[i] = context_->TargetColor(uint32_t(keys[i] >> 24) & 0xFFF,
                                              uint32_t(keys[i] >> 16) & 0xF, pitch);
        if (!images[i]) {
          return Reject(40, "no color target");
        }
      }
    }
    if (keys[4]) {
      images[4] = context_->TargetDepth(uint32_t(keys[4] >> 24) & 0xFFF,
                                                  uint32_t(keys[4] >> 16) & 0x1, pitch);
      if (!images[4]) {
        return Reject(41, "no depth target");
      }
    }
    (void)r;
    const auto after_targets = time_ ? std::chrono::steady_clock::now()
                                            : std::chrono::steady_clock::time_point{};
    if (time_) {
      stages_ns_[9] += uint64_t(std::chrono::duration_cast<std::chrono::nanoseconds>(
          after_targets - pass_start_).count());
    }
    uint32_t width = UINT32_MAX, height = UINT32_MAX;
    uint32_t raster_grid_x = UINT32_MAX;
    std::array<VkImageView, 5> views{};
    uint32_t formats[5] = {};
    std::array<uint32_t, 5> sample_counts{};
    for (uint32_t i = 0; i < 5; ++i) {
      if (images[i]) {
        const uint32_t grid = images[i]->raster_grid_x;
        if (grid > 1 || (grid && (images[i]->width & ((1u << grid) - 1))))
          return Reject(41, "target with unsupported raster grid X");
        if (raster_grid_x != UINT32_MAX && raster_grid_x != grid)
          return Reject(41, "targets with incompatible raster grids X");
        raster_grid_x = grid;
        width = std::min(width, images[i]->width);
        height = std::min(height, images[i]->height);
        views[i] = images[i]->view;
        formats[i] = uint32_t(images[i]->format);
        sample_counts[i] = uint32_t(images[i]->sample_count);
      }
    }
    if (raster_grid_x == UINT32_MAX || !width || !height)
      return Reject(41, "pass without a valid raster extent");
    const uint32_t sample_count = me::native::CommonHardwareSampleCount(sample_counts);
    if (!sample_count)
      return Reject(41, "attachment hardware sample counts are invalid or incompatible");
    if (!me::native::IsSingleSample(sample_count))
      return Reject(41, "real multisample draw pass is not enabled in this backend");
    const uint32_t logical_width = width >> raster_grid_x;
    const bool is_shadows = pitch >= 1600 && formats[4] && !formats[0] && !formats[1] &&
                            !formats[2] && !formats[3];
    category_pass_ = CategoryOfTarget(pitch, keys);
    context_->MarkGpu(category_pass_);
    context_->DescribeMarkGpu((uint64_t(width) << 48) | (uint64_t(height) << 32) | (uint64_t(formats[0] & 0xFFFF) << 16) |
                                 (formats[4] & 0xFFFF));
    label_pass_ = true;
    const bool shadows_no_load =
        is_shadows && REXCVAR_GET(masseffect_native_pass_shadows_no_load);
    const VkRenderPass pass = PassFor(formats, shadows_no_load ? kLoadIgnore : kLoadRead);
    if (pass == VK_NULL_HANDLE) {
      return Reject(42, "could not create the render pass");
    }
    const VkFramebuffer framebuffer = FramebufferFor(pass, views, width, height);
    if (framebuffer == VK_NULL_HANDLE) {
      return Reject(43, "could not create the framebuffer");
    }
    if (time_) {
      stages_ns_[10] += uint64_t(std::chrono::duration_cast<std::chrono::nanoseconds>(
          std::chrono::steady_clock::now() - after_targets).count());
    }
    const auto before_open = time_ ? std::chrono::steady_clock::now()
                                          : std::chrono::steady_clock::time_point{};
    const VkCommandBuffer cmd = context_->CommandsWork();
    if (!cmd) {
      return false;
    }
    if (memexport_barrier_now_) {
      VkMemoryBarrier barrier{};
      barrier.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER;
      barrier.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT;
      barrier.dstAccessMask =
          VK_ACCESS_VERTEX_ATTRIBUTE_READ_BIT | VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT;
      dfn_.vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_VERTEX_INPUT_BIT | VK_PIPELINE_STAGE_VERTEX_SHADER_BIT,
                                VK_PIPELINE_STAGE_VERTEX_INPUT_BIT | VK_PIPELINE_STAGE_VERTEX_SHADER_BIT, 0, 1,
                                &barrier, 0, nullptr, 0, nullptr);
      memexport_barrier_now_ = false;
      memexport_raw_pending_ = false;
      memexport_war_pending_ = false;
    }
    VkRenderPassBeginInfo start{};
    start.sType = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO;
    start.renderPass = pass;
    start.framebuffer = framebuffer;
    uint32_t pass_height = height;
    if (area_util_) {
      const auto it = util_height_.find(pitch);
      if (it != util_height_.end() && it->second < height) {
        pass_height = it->second;
      }
    }
    start.renderArea.extent = {width, pass_height};
    stats_pass_ = context_->BeginStats(category_pass_);
    const auto before_start = std::chrono::steady_clock::now();
    dfn_.vkCmdBeginRenderPass(cmd, &start, VK_SUBPASS_CONTENTS_INLINE);
    ns_render_pass_ += uint64_t(std::chrono::duration_cast<std::chrono::nanoseconds>(
        std::chrono::steady_clock::now() - before_start).count());
    if (time_) {
      stages_ns_[11] += uint64_t(std::chrono::duration_cast<std::chrono::nanoseconds>(
          std::chrono::steady_clock::now() - before_open).count());
    }
    active_pass_ = true;
    ++started_passes_;
    texels_passes_ += uint64_t(width) * pass_height;
    {
      const uint32_t category = CategoryOfTarget(pitch, keys);
      texels_per_category_[category] += uint64_t(width) * pass_height;
      ++passes_per_category_[category];
    }
    pass_commands_ = cmd;
    draws_in_pass_ = 0;
    pass_key_ = pass_key;
    std::memcpy(pass_keys_, keys, sizeof(pass_keys_));
    pass_valid_keys_ = true;
    ++pass_series_;
    pass_generation_ = context_->GenerationCommands();
    pass_width_ = width;
    pass_height_ = height;
    pass_raster_scale_x_ = float(1u << raster_grid_x);
    pass_scale_ = (is_shadows && pitch && logical_width && logical_width != pitch)
                       ? float(logical_width) / float(pitch)
                       : 1.0f;
    std::copy(std::begin(formats), std::end(formats), std::begin(pass_formats_));
    pass_depth_float24_half_ = images[4] && images[4]->depth_float24_half;
    pass_rp_ = pass;
    if (!pipeline_between_passes_) {
      pipeline_bound_ = VK_NULL_HANDLE;
    } else if (pipeline_bound_ != VK_NULL_HANDLE) {
      ++passes_with_pipeline_;
    }
    recorded_state_ = false;
    if (pipeline_bound_ == VK_NULL_HANDLE) {
      eds_valid_ = false;
    }
    return true;
  }

  enum : uint32_t { kLoadRead = 0, kLoadIgnore = 1, kLoadClear = 2 };

  bool HasStructuredCf(const ShaderEntry& entry) {
    if (entry.number >= structured_cf_by_number_.size()) structured_cf_by_number_.resize(size_t(entry.number) + 1, -1);
    int8_t& known = structured_cf_by_number_[entry.number];
    if (known < 0) known = entry.shader && SpirvTestsSpecBit(entry.shader->Spirv(), kSpecStructuredCf) ? 1 : 0;
    return known != 0;
  }
  std::vector<int8_t> structured_cf_by_number_;

  bool HasEarlyAlpha(const ShaderEntry& entry) {
    if (entry.number >= early_alpha_by_number_.size()) early_alpha_by_number_.resize(size_t(entry.number) + 1, -1);
    int8_t& known = early_alpha_by_number_[entry.number];
    if (known < 0) known = entry.shader && SpirvTestsSpecBit(entry.shader->Spirv(), kSpecEarlyAlpha) ? 1 : 0;
    return known != 0;
  }
  std::vector<int8_t> early_alpha_by_number_;

  bool VsIndexUnused(const ShaderEntry& entry) {
    if (entry.number >= index_unused_by_number_.size()) index_unused_by_number_.resize(size_t(entry.number) + 1, -1);
    int8_t& known = index_unused_by_number_[entry.number];
    if (known < 0)
      known = entry.shader && SpirvTestsSpecBit(entry.shader->Spirv(), kSpecVertexIndexUnused) ? 1 : 0;
    return known != 0;
  }
  std::vector<int8_t> index_unused_by_number_;

  struct GpuRound {
    bool read = false, blend_skip = false, structured_cf = false, texcoords_unswapped = false,
         no_texture_signs = false, identity_remap = false, index_base_held = false, early_alpha = false,
         signs_per_slot = false, vfetch_block = false, branchless_select = false, pred_select = false,
         pred_select_ps = false, bool_spec = false,
         bool_async = true, bool_direct = false, verify = false,
         clamp_cbuf = false, sign_mask_skip = false, outputs_unwritten = false, bone_padding = false,
         robustness_off = false, literals_cbuf = false;
  } gpu_round_;
  uint64_t gpu_round_uses_[13] = {};
  uint64_t round25_uses_[5] = {};
  uint64_t round25_unpadded_ = 0;
  uint64_t literals_uses_ = 0, literals_mismatch_ = 0;
  bool robustness_supported_ = false;

  VkRenderPass PassFor(const uint32_t formats[5], uint32_t load_mode = kLoadRead) {
    const uint64_t key =
        XXH3_64bits_withSeed(formats, sizeof(uint32_t) * 5, load_mode);
    if (const auto it = passes_.find(key); it != passes_.end()) {
      return it->second;
    }
    const VkRenderPass pass = CreatePass(formats, load_mode);
    if (pass == VK_NULL_HANDLE) {
      return VK_NULL_HANDLE;
    }
    passes_.emplace(key, pass);
    return pass;
  }

  static void IndicesFrom16Scale(const uint8_t* data, uint32_t count, uint16_t* output, bool rotate, uint32_t& min,
                                 uint32_t& max) {
    min = 0xFFFF;
    max = 0;
    if (rotate) {
      for (uint32_t i = 0; i < count; ++i) {
        uint16_t raw;
        std::memcpy(&raw, data + size_t(i) * 2, 2);
        const uint16_t v = std::byteswap(raw);
        output[i] = v;
        min = std::min<uint32_t>(min, v);
        max = std::max<uint32_t>(max, v);
      }
    } else {
      for (uint32_t i = 0; i < count; ++i) {
        uint16_t v;
        std::memcpy(&v, data + size_t(i) * 2, 2);
        output[i] = v;
        min = std::min<uint32_t>(min, v);
        max = std::max<uint32_t>(max, v);
      }
    }
  }

  static void IndicesFrom16Neon(const uint8_t* data, uint32_t count, uint16_t* output, bool rotate, uint32_t& min,
                              uint32_t& max) {
    uint32_t i = 0;
    uint32_t mn = 0xFFFF;
    uint32_t mx = 0;
    if (count >= 16) {
      uint16x8_t min_a = vdupq_n_u16(0xFFFF);
      uint16x8_t min_b = min_a;
      uint16x8_t max_a = vdupq_n_u16(0);
      uint16x8_t max_b = max_a;
      if (rotate) {
        for (; i + 16 <= count; i += 16) {
          const uint16x8_t a = vreinterpretq_u16_u8(vrev16q_u8(vld1q_u8(data + size_t(i) * 2)));
          const uint16x8_t b = vreinterpretq_u16_u8(vrev16q_u8(vld1q_u8(data + size_t(i) * 2 + 16)));
          vst1q_u16(output + i, a);
          vst1q_u16(output + i + 8, b);
          min_a = vminq_u16(min_a, a);
          min_b = vminq_u16(min_b, b);
          max_a = vmaxq_u16(max_a, a);
          max_b = vmaxq_u16(max_b, b);
        }
      } else {
        for (; i + 16 <= count; i += 16) {
          const uint16x8_t a = vreinterpretq_u16_u8(vld1q_u8(data + size_t(i) * 2));
          const uint16x8_t b = vreinterpretq_u16_u8(vld1q_u8(data + size_t(i) * 2 + 16));
          vst1q_u16(output + i, a);
          vst1q_u16(output + i + 8, b);
          min_a = vminq_u16(min_a, a);
          min_b = vminq_u16(min_b, b);
          max_a = vmaxq_u16(max_a, a);
          max_b = vmaxq_u16(max_b, b);
        }
      }
      mn = vminvq_u16(vminq_u16(min_a, min_b));
      mx = vmaxvq_u16(vmaxq_u16(max_a, max_b));
    }
    for (; i < count; ++i) {
      uint16_t v;
      std::memcpy(&v, data + size_t(i) * 2, 2);
      if (rotate) {
        v = std::byteswap(v);
      }
      output[i] = v;
      mn = std::min<uint32_t>(mn, v);
      mx = std::max<uint32_t>(mx, v);
    }
    min = mn;
    max = mx;
  }

  void IndicesFrom16(const uint8_t* data, uint32_t count, uint16_t* output, bool rotate, uint32_t& min,
                   uint32_t& max) {
    if (indices_neon_ < 0) {
      indices_neon_ = REXCVAR_GET(masseffect_native_indices_neon) ? 1 : 0;
      REXLOG_INFO("[native] C6 16-bit indices: {}",
                  indices_neon_ ? "with NEON; the first 20,000 draws are checked, then 1 in 4,096"
                                : "with the plain loop (masseffect_native_indices_neon = false)");
    }
    if (indices_neon_ == 0) {
      IndicesFrom16Scale(data, count, output, rotate, min, max);
      return;
    }
    IndicesFrom16Neon(data, count, output, rotate, min, max);
    const uint64_t n = ++indices_neon_draws_;
    if (n > 20000 && (n & 4095) != 0) {
      return;
    }
    indices_neon_test_.resize(count);
    uint32_t mn = 0;
    uint32_t mx = 0;
    IndicesFrom16Scale(data, count, indices_neon_test_.data(), rotate, mn, mx);
    ++indices_neon_checked_;
    if (mn != min || mx != max ||
        (count && std::memcmp(indices_neon_test_.data(), output, size_t(count) * 2) != 0)) {
      if (count) {
        std::memcpy(output, indices_neon_test_.data(), size_t(count) * 2);
      }
      min = mn;
      max = mx;
      indices_neon_ = 0;
      ::me::native::VerifyDifference();
      REXLOG_ERROR("[native] C6 16-bit indices: MISMATCH between NEON and the plain loop ({} indices, {}; min "
                   "{} vs {}, max {} vs {}). Switched off for the rest of the session: plain loop",
                   count, rotate ? "rotated" : "not rotated", min, mn, max, mx);
      return;
    }
    if (indices_neon_checked_ == 20000) {
      REXLOG_INFO("[native] C6 16-bit indices: 20,000 draws checked against the plain loop, 0 "
                  "mismatches; still checking 1 in 4,096");
    }
  }

  VkRenderPass CreatePass(const uint32_t formats[5], uint32_t load_mode) const {
    std::array<VkAttachmentDescription, 5> attached{};
    std::array<VkAttachmentReference, 4> colors{};
    VkAttachmentReference depth{};
    uint32_t n = 0, n_colors = 0;
    for (uint32_t i = 0; i < 5; ++i) {
      if (!formats[i]) {
        continue;
      }
      VkAttachmentDescription& a = attached[n];
      a.format = VkFormat(formats[i]);
      a.samples = VK_SAMPLE_COUNT_1_BIT;
      a.loadOp = load_mode == kLoadIgnore ? VK_ATTACHMENT_LOAD_OP_DONT_CARE
                 : load_mode == kLoadClear ? VK_ATTACHMENT_LOAD_OP_CLEAR
                                              : VK_ATTACHMENT_LOAD_OP_LOAD;
      a.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
      a.stencilLoadOp = i != 4                       ? VK_ATTACHMENT_LOAD_OP_DONT_CARE
                        : load_mode == kLoadClear ? VK_ATTACHMENT_LOAD_OP_CLEAR
                                                     : VK_ATTACHMENT_LOAD_OP_LOAD;
      a.stencilStoreOp = i == 4 ? VK_ATTACHMENT_STORE_OP_STORE : VK_ATTACHMENT_STORE_OP_DONT_CARE;
      a.initialLayout = VK_IMAGE_LAYOUT_GENERAL;
      a.finalLayout = VK_IMAGE_LAYOUT_GENERAL;
      if (i < 4) {
        colors[n_colors++] = {n, VK_IMAGE_LAYOUT_GENERAL};
      } else {
        depth = {n, VK_IMAGE_LAYOUT_GENERAL};
      }
      ++n;
    }
    VkSubpassDescription subpass{};
    subpass.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
    subpass.colorAttachmentCount = n_colors;
    subpass.pColorAttachments = colors.data();
    subpass.pDepthStencilAttachment = formats[4] ? &depth : nullptr;
    VkRenderPassCreateInfo info{};
    info.sType = VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO;
    info.attachmentCount = n;
    info.pAttachments = attached.data();
    info.subpassCount = 1;
    info.pSubpasses = &subpass;
    const VkPipelineStageFlags attachment_stages =
        VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT |
        VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT |
        VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT;
    const VkAccessFlags attachment_access =
        VK_ACCESS_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT |
        VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_READ_BIT |
        VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;
    std::array<VkSubpassDependency, 2> dependencies{};
    dependencies[0].srcSubpass = VK_SUBPASS_EXTERNAL;
    dependencies[0].dstSubpass = 0;
    dependencies[0].srcStageMask = VK_PIPELINE_STAGE_ALL_COMMANDS_BIT;
    dependencies[0].dstStageMask = attachment_stages;
    dependencies[0].srcAccessMask = REXCVAR_GET(masseffect_native_pass_narrow_dependency)
        ? VkAccessFlags(VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT | VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT |
                        VK_ACCESS_TRANSFER_WRITE_BIT)
        : VkAccessFlags(VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT);
    dependencies[0].dstAccessMask = attachment_access;
    dependencies[1].srcSubpass = 0;
    dependencies[1].dstSubpass = VK_SUBPASS_EXTERNAL;
    dependencies[1].srcStageMask = attachment_stages;
    dependencies[1].dstStageMask = VK_PIPELINE_STAGE_ALL_COMMANDS_BIT;
    dependencies[1].srcAccessMask = attachment_access;
    dependencies[1].dstAccessMask =
        banjo::EnhancementActive(banjo::EnhancementGroup::kNonCpu, REXCVAR_GET(banjo_gpu_pass_narrow_end))
            ? VkAccessFlags(VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT | VK_ACCESS_TRANSFER_READ_BIT |
                            VK_ACCESS_TRANSFER_WRITE_BIT | attachment_access)
            : VkAccessFlags(VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT);
    info.dependencyCount = uint32_t(dependencies.size());
    info.pDependencies = dependencies.data();
    VkRenderPass pass;
    if (dfn_.vkCreateRenderPass(device_, &info, nullptr, &pass) != VK_SUCCESS) {
      return VK_NULL_HANDLE;
    }
    return pass;
  }

  VkFramebuffer FramebufferFor(VkRenderPass pass, const std::array<VkImageView, 5>& views,
                              uint32_t width, uint32_t height) {
    struct Key {
      VkRenderPass pass;
      std::array<VkImageView, 5> views;
      uint32_t width, height;
    } key{pass, views, width, height};
    const uint64_t fingerprint = XXH3_64bits(&key, sizeof(key));
    if (const auto it = framebuffers_.find(fingerprint); it != framebuffers_.end()) {
      return it->second;
    }
    std::array<VkImageView, 5> attached{};
    uint32_t n = 0;
    for (VkImageView view : views) {
      if (view != VK_NULL_HANDLE) {
        attached[n++] = view;
      }
    }
    VkFramebufferCreateInfo info{};
    info.sType = VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO;
    info.renderPass = pass;
    info.attachmentCount = n;
    info.pAttachments = attached.data();
    info.width = width;
    info.height = height;
    info.layers = 1;
    VkFramebuffer framebuffer;
    if (dfn_.vkCreateFramebuffer(device_, &info, nullptr, &framebuffer) != VK_SUCCESS) {
      return VK_NULL_HANDLE;
    }
    framebuffers_.emplace(fingerprint, framebuffer);
    framebuffers_views_[fingerprint] = views;
    return framebuffer;
  }

  void ReportZEarly() {
    ++frames_z_;
    const auto now = std::chrono::steady_clock::now();
    if (std::chrono::duration_cast<std::chrono::seconds>(now - last_report_z_).count() < 10) {
      return;
    }
    last_report_z_ = now;
    const uint64_t seen = frames_z_ - frames_z_previous_;
    const double frames = double(seen ? seen : 1);
    std::array<uint64_t, kZCounts> d{};
    uint64_t total = 0;
    for (uint32_t i = 0; i < kZCounts; ++i) {
      d[i] = counts_z_[i] - counts_z_previous_[i];
      counts_z_previous_[i] = counts_z_[i];
      total += d[i];
    }
    frames_z_previous_ = frames_z_;
    ReportSky(frames);
    if (!total) {
      return;
    }
    const uint64_t late = d[kZSet] + d[kZWritesZ] + d[kZStencil];
    MASSEFFECT_REPORT_RING(
        "[native] C6 early Z per frame: {:.0f} draws benefit, {:.0f} CANNOT because "
        "they write depth (that is the size of a depth pre-pass), {:.0f} because of stencil; {:.0f} "
        "already tested depth first. Of those that forced shading "
        "first, {:.0f} % are fixed{}",
        double(d[kZSet]) / frames, double(d[kZWritesZ]) / frames,
        double(d[kZStencil]) / frames,
        double(d[kZAlreadyEarly]) / frames,
        late ? 100.0 * double(d[kZSet]) / double(late) : 0.0,
        z_early_no_module_ ? fmt::format(" ({} shaders without a patched module)", z_early_no_module_)
                               : std::string());
    if (d[kInvisibleBlend] || d[kInvisibleAlpha] || d[kInvisibleColorOnly]) {
      MASSEFFECT_REPORT_RING(
          "[native] C6 invisible draws per frame: {:.1f} with a blend that copies the destination, {:.1f} "
          "with alpha test set to NEVER; {:.1f} are left with depth only",
          double(d[kInvisibleBlend]) / frames, double(d[kInvisibleAlpha]) / frames,
          double(d[kInvisibleColorOnly]) / frames);
    }
  }

  void ReportSky(double frames) {
    const uint64_t postponed = postponed_sky_count_ - postponed_previous_sky_;
    const uint64_t seen = seen_sky_ - seen_previous_sky_;
    if (!seen) {
      return;
    }
    std::array<uint64_t, kSkyReasons> per_reason{};
    uint64_t emitted = 0;
    for (uint32_t i = 0; i < kSkyReasons; ++i) {
      per_reason[i] = emitted_sky_[i] - emitted_previous_sky_[i];
      emitted_previous_sky_[i] = emitted_sky_[i];
      emitted += per_reason[i];
    }
    const uint64_t position_sum = sky_position_sum_ - sky_position_previous_sum_;
    const uint64_t candidates = sky_candidates_ - sky_previous_candidates_;
    sky_previous_candidates_ = sky_candidates_;
    seen_previous_sky_ = seen_sky_;
    postponed_previous_sky_ = postponed_sky_count_;
    sky_position_previous_sum_ = sky_position_sum_;
    MASSEFFECT_REPORT_RING("[native] C6 sky: {:.2f} detected by fingerprint and {:.2f} with the dome geometry "
                "(480 indices and first in the pass) per frame. The second must be 1.00. "
                "GUARD: {} ({} frames with a dome examined, {} with exactly one, max {} in "
                "one frame)",
                double(seen) / frames, double(candidates) / frames,
                sky_guard_ == kSkyPostponing  ? "PASSED, deferring"
                : sky_guard_ == kDiscardedSky ? "DISCARDED, nothing is deferred"
                                                     : "still looking",
                sky_guard_frames_, sky_guard_with_one_, sky_guard_max_);
    MASSEFFECT_REPORT_RING(
        "[native] C6 deferred sky ({}): {:.2f} detected per frame, {:.2f} really deferred "
        "({} not deferrable in total, {} with another sky already pending); emitted {} when a draw "
        "with blending arrived, {} when an opaque draw that does not write Z arrived, {} at pass close, {} by another sky; "
        "LOST {}; average position {:.0f} draws ahead of it (max {})",
        postponed_sky_ ? "on" : "OFF", double(seen) / frames,
        double(postponed) / frames, sky_no_postponable_, sky_two_in_pass_,
        per_reason[kSkyPerBlend], per_reason[kSkyPerNoZ], per_reason[kSkyPerPassEnd],
        per_reason[kSkyPerOtherSky], lost_sky_,
        emitted ? double(position_sum) / double(emitted) : 0.0, sky_position_max_);
  }

  void CloseFrameOfTheGuardOfTheSky() {
    const uint32_t in_this = sky_guard_in_frame_;
    sky_guard_in_frame_ = 0;
    if (sky_guard_ != kSkyLooking) {
      return;
    }
    if (in_this == 0) {
      return;
    }
    sky_guard_max_ = std::max(sky_guard_max_, in_this);
    if (in_this == 1) {
      ++sky_guard_with_one_;
    }
    if (++sky_guard_frames_ < kSkyFramesTest) {
      return;
    }
    if (sky_guard_max_ == 1 && sky_guard_with_one_ >= kSkyFramesWithOne) {
      sky_guard_ = kSkyPostponing;
      REXLOG_INFO("[native] C6 sky: guard PASSED ({} of {} frames with exactly one dome, "
                  "never two). The sky is deferred from now on: that is 3.4-4.3 ms of GPU without "
                  "changing a pixel",
                  sky_guard_with_one_, sky_guard_frames_);
    } else {
      sky_guard_ = kDiscardedSky;
      REXLOG_WARN("[native] C6 sky: guard NOT passed (max {} domes in one frame, {} of {} "
                  "frames with exactly one; {} were needed). NOTHING is deferred: the image "
                  "stays exactly as it was",
                  sky_guard_max_, sky_guard_with_one_, sky_guard_frames_,
                  kSkyFramesWithOne);
    }
  }

  VkShaderModule ModuleRectangle(const ShaderEntry& entry) {
    if (const auto it = modules_rectangle_.find(&entry); it != modules_rectangle_.end()) return it->second;
    const auto it = shaders_rectangle_.find(&entry);
    if (it == shaders_rectangle_.end() || it->second.words.empty()) return VK_NULL_HANDLE;
    VkShaderModuleCreateInfo info{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
    info.codeSize = it->second.words.size()*sizeof(uint32_t); info.pCode = it->second.words.data();
    VkShaderModule module = VK_NULL_HANDLE;
    if (dfn_.vkCreateShaderModule(device_, &info, nullptr, &module) != VK_SUCCESS) module = VK_NULL_HANDLE;
    modules_rectangle_.emplace(&entry, module);
    return module;
  }

  void RegistrarModuleCode(VkShaderModule module, const std::vector<uint32_t>& code,
                              bool borrow = false) {
    if (!module) return;
    std::lock_guard<std::mutex> lock(modules_depth_mutex_);
    ModuleCodeDepth source;
    if (borrow) source.borrowed = &code;
    else source.owned = code;
    codes_modules_depth_.insert_or_assign(module, std::move(source));
  }

  struct SpecUse {
    bool known = false;
    bool has0 = false, has2 = false, has60 = false, has61 = false;
    uint32_t bits0 = 0;
    std::bitset<256> bools;
  };
  static SpecUse AnalyseSpecUse(std::span<const uint32_t> code) {
    SpecUse use;
    if (code.size() <= 5 || code[0] != 0x07230203u) return use;
    std::unordered_map<uint32_t, uint32_t> constants;
    uint32_t spec0 = 0;
    for (size_t i = 5; i < code.size();) {
      const uint32_t words = code[i] >> 16, op = code[i] & 0xFFFF;
      if (!words || i + words > code.size()) return use;
      if (op == 71  && words == 4 && code[i + 2] == 1 ) {
        const uint32_t id = code[i + 3];
        if (id == 0) {
          use.has0 = true;
          spec0 = code[i + 1];
        } else if (id == 2) {
          use.has2 = true;
        } else if (id == 60) {
          use.has60 = true;
        } else if (id == 61) {
          use.has61 = true;
        } else if (id >= kBoolSpecBase && id < kBoolSpecBase + 256) {
          use.bools.set(id - kBoolSpecBase);
        }
      } else if (op == 43  && words == 4) {
        constants[code[i + 2]] = code[i + 3];
      }
      i += words;
    }
    if (!use.has0) {
      use.known = true;
      return use;
    }
    std::unordered_map<uint32_t, uint32_t> tracked{{spec0, 0}};
    const auto is_tracked = [&](uint32_t id) { return tracked.count(id) != 0; };
    for (size_t i = 5; i < code.size();) {
      const uint32_t words = code[i] >> 16, op = code[i] & 0xFFFF;
      const uint32_t* w = &code[i];
      i += words;
      uint32_t inner = 0, first = 0;
      if (op == 52  && words >= 5) {
        inner = w[3];
        first = 4;
      } else if ((op == 199  || op == 194 ) && words >= 5) {
        inner = op;
        first = 3;
      }
      if (first) {
        int src = -1;
        for (uint32_t k = first; k < words; ++k)
          if (is_tracked(w[k])) src = int(k);
        if (src < 0) continue;
        if (inner == 199 && words == first + 2) {
          const uint32_t other = w[src == int(first) ? first + 1 : first];
          const auto c = constants.find(other);
          if (c == constants.end() || is_tracked(other)) return SpecUse{};
          const uint32_t shift = tracked[w[src]];
          if (shift < 32) use.bits0 |= c->second << shift;
          continue;
        }
        if (inner == 194 && words == first + 2 && src == int(first)) {
          const auto c = constants.find(w[first + 1]);
          if (c == constants.end()) return SpecUse{};
          tracked[w[2]] = tracked[w[first]] + c->second;
          continue;
        }
        return SpecUse{};
      }
      switch (op) {
        case 3: case 5: case 6: case 7: case 8: case 11: case 14: case 15: case 16: case 17: case 43: case 48:
        case 49: case 50: case 71: case 72: case 246: case 247: case 248: case 249:
          continue;
        default:
          break;
      }
      if (op >= 19 && op <= 39 && op != 28) continue;
      const auto check = [&](uint32_t k) { return k < words && is_tracked(w[k]); };
      bool found = false;
      if (op == 12 ) {
        found = check(3);
        for (uint32_t k = 5; k < words && !found; ++k) found = check(k);
      } else if (op == 59 ) {
        found = check(4);
      } else if (op == 79  || op == 82 ) {
        found = check(3) || check(4);
      } else if (op == 81  || op == 28 ) {
        found = check(3);
      } else if (op == 251 ) {
        found = check(1);
      } else {
        for (uint32_t k = 1; k < words && !found; ++k) found = check(k);
      }
      if (found) return SpecUse{};
    }
    use.known = true;
    return use;
  }
  SpecUse SpecUseVs(const PipelineKey& key) {
    if (key.specialization & kSpecRectangle) return SpecUse{};
    const ShadersNative* library = ActiveLibrary();
    const ShaderEntry* vs = library && key.vs ? library->PerNumber(key.vs - 1) : nullptr;
    if (!vs || !vs->shader) return SpecUse{};
    const std::span<const uint32_t> spirv = vs->shader->Spirv();
    std::lock_guard<std::mutex> lock(bools_mutex_);
    if (vs->number >= spec_use_vs_.size()) spec_use_vs_.resize(size_t(vs->number) + 1);
    std::optional<SpecUse>& slot = spec_use_vs_[vs->number];
    if (!slot) slot = AnalyseSpecUse(spirv);
    return *slot;
  }
  SpecUse SpecUsePs(VkShaderModule ps) {
    std::lock_guard<std::mutex> lock(modules_depth_mutex_);
    if (const auto it = spec_use_ps_.find(ps); it != spec_use_ps_.end()) return it->second;
    const auto source = codes_modules_depth_.find(ps);
    if (source == codes_modules_depth_.end()) return SpecUse{};
    const std::vector<uint32_t>& code = source->second.borrowed ? *source->second.borrowed : source->second.owned;
    return spec_use_ps_.emplace(ps, AnalyseSpecUse(code)).first->second;
  }
  std::unordered_map<VkShaderModule, SpecUse> spec_use_ps_;
  std::vector<std::optional<SpecUse>> spec_use_vs_;
  static bool SpecPerStage() {
    static const bool on =
        banjo::EnhancementActive(banjo::EnhancementGroup::kNonCpu, REXCVAR_GET(banjo_gpu_spec_per_stage));
    return on;
  }
  std::atomic<uint64_t> spec_stages_filtered_{0}, spec_stages_unknown_{0};

  uint32_t InputsMaskPS(VkShaderModule ps) {
    if (!ps || !VsPrunedOutputs()) return 0xFFFFFFFFu;
    std::lock_guard<std::mutex> lock(modules_depth_mutex_);
    if (const auto it = masks_inputs_ps_.find(ps); it != masks_inputs_ps_.end()) return it->second;
    const auto source = codes_modules_depth_.find(ps);
    if (source == codes_modules_depth_.end()) return 0xFFFFFFFFu;
    const std::vector<uint32_t>& code = source->second.borrowed ? *source->second.borrowed : source->second.owned;
    uint32_t mask = 0;
    bool valid = code.size() > 5 && code[0] == 0x07230203;
    std::unordered_map<uint32_t, uint32_t> locations;
    std::unordered_set<uint32_t> inputs, builtins;
    for (size_t i = 5; valid && i < code.size();) {
      const uint32_t words = code[i] >> 16, op = code[i] & 0xFFFF;
      if (!words || i + words > code.size()) { valid = false; break; }
      if (op == 71  && words >= 4 && code[i + 2] == 30 ) locations[code[i + 1]] = code[i + 3];
      if (op == 71 && words >= 3 && code[i + 2] == 11 ) builtins.insert(code[i + 1]);
      if (op == 59  && words >= 4 && code[i + 3] == 1 ) inputs.insert(code[i + 2]);
      i += words;
    }
    for (const uint32_t id : inputs) {
      if (builtins.count(id)) continue;
      const auto it = locations.find(id);
      if (it == locations.end() || it->second >= 32) { valid = false; break; }
      mask |= 1u << it->second;
    }
    if (!valid) mask = 0xFFFFFFFFu;
    masks_inputs_ps_.emplace(ps, mask);
    return mask;
  }
  std::unordered_map<VkShaderModule, uint32_t> masks_inputs_ps_;
  static bool VsPrunedOutputs() {
    static const bool on = banjo::EnhancementActive(banjo::EnhancementGroup::kNonCpu,
                                                    REXCVAR_GET(masseffect_native_vs_pruned_outputs));
    return on;
  }

  void ForgetModuleCode(VkShaderModule module) {
    std::lock_guard<std::mutex> lock(modules_depth_mutex_);
    codes_modules_depth_.erase(module);
    masks_inputs_ps_.erase(module);
    spec_use_ps_.erase(module);
  }

  VkShaderModule ModuleGuestFragCoordXY(VkShaderModule selected, const PipelineKey& key,
                                       const ShaderEntry* vs, const ShaderEntry* ps) {
    std::lock_guard<std::mutex> lock(modules_depth_mutex_);
    const auto source = codes_modules_depth_.find(selected);
    std::string reason;
    uint64_t code_hash = 0;
    size_t code_words = 0;
    const bool grid = bool(key.specialization & kSpecRasterGridX);
    const bool phase = bool(key.rasterization & me::native::kNativeMsaa2PhaseProbe);
    const bool phase2 = bool(key.rasterization & me::native::kNativeMsaa2PhaseMode2);
    const auto mode = grid ? me::native::GuestFragCoordXYMode::GridX2 :
                      phase2 ? me::native::GuestFragCoordXYMode::Phase2 :
                               me::native::GuestFragCoordXYMode::Phase1;
    if (grid == phase || (phase2 && !phase)) {
      reason = "unsupported combined or absent guest XY raster mode";
    } else if (source == codes_modules_depth_.end()) {
      reason = "final PS has no tracked CPU SPIR-V";
    } else {
      const auto& code = source->second.borrowed ? *source->second.borrowed : source->second.owned;
      code_words = code.size();
      code_hash = XXH3_64bits(code.data(), code.size() * sizeof(uint32_t));
      auto& bucket = modules_fragcoord_xy_[code_hash];
      for (const auto& entry : bucket) {
        if (entry.mode == mode && entry.original == code) return entry.module;
      }
      std::vector<uint32_t> mapped;
      VkShaderModule module = VK_NULL_HANDLE;
      if (me::native::TransformGuestFragCoordXY(code, mapped, reason, mode)) {
        if (mapped == code) return selected;
        VkShaderModuleCreateInfo info{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
        info.codeSize = mapped.size() * sizeof(uint32_t);
        info.pCode = mapped.data();
        if (dfn_.vkCreateShaderModule(device_, &info, nullptr, &module) != VK_SUCCESS) {
          reason = "vkCreateShaderModule failure";
          module = VK_NULL_HANDLE;
        }
      }
      bucket.push_back({code, mode, module});
      if (module) {
        ModuleCodeDepth tracked;
        tracked.owned = std::move(mapped);
        codes_modules_depth_.insert_or_assign(module, std::move(tracked));
        REXLOG_INFO("[native] final material FragCoord XY remapped mode={}: PS n{} container {:016X}, "
                    "source SPIR-V {:016X}/{} words", uint32_t(mode),
                    ps ? int(ps->number) : -1, ps ? ps->fingerprint : 0, code_hash, code_words);
        return module;
      }
    }
    const uint64_t n = ++raster_grid_ps_rejected_;
    if (n <= 16 || (n & 255) == 0)
      REXLOG_ERROR("[native] expanded raster grid rejected final PS (reject {}): {}; "
                   "VS n{} container {:016X}, PS n{} container {:016X}, final SPIR-V {:016X}/{} words, "
                   "gridX={} phase={} raster={:08X} specialization={:08X}",
                   n, reason, vs ? int(vs->number) : -1, vs ? vs->fingerprint : 0,
                   ps ? int(ps->number) : -1, ps ? ps->fingerprint : 0, code_hash, code_words,
                   bool(key.specialization & kSpecRasterGridX),
                   bool(key.rasterization & me::native::kNativeMsaa2PhaseProbe),
                   key.rasterization, key.specialization);
    return VK_NULL_HANDLE;
  }

  VkShaderModule ModuleDepthHalf(VkShaderModule selected) {
    if (!selected) return VK_NULL_HANDLE;
    std::lock_guard<std::mutex> lock(modules_depth_mutex_);
    const auto source = codes_modules_depth_.find(selected);
    if (source == codes_modules_depth_.end()) {
      REXLOG_ERROR("[native] depth half final PS has no tracked CPU code; rejecting, NOT using unhalved PS");
      return VK_NULL_HANDLE;
    }
    const auto& code = source->second.borrowed ? *source->second.borrowed : source->second.owned;
    const uint64_t hash = XXH3_64bits(code.data(), code.size() * sizeof(uint32_t));
    auto& bucket = modules_depth_half_[hash];
    for (const auto& entry : bucket) {
      if (entry.original == code) return entry.module;
    }
    std::vector<uint32_t> half;
    std::string reason;
    VkShaderModule module = VK_NULL_HANDLE;
    if (me::native::TransformDepthHalf(code, half, reason)) {
      VkShaderModuleCreateInfo info{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
      info.codeSize = half.size() * sizeof(uint32_t);
      info.pCode = half.data();
      if (dfn_.vkCreateShaderModule(device_, &info, nullptr, &module) != VK_SUCCESS) {
        module = VK_NULL_HANDLE;
        reason = "vkCreateShaderModule failure";
      }
    }
    if (!module)
      REXLOG_ERROR("[native] final PS depth half transform failed (hash {:016X}): {}; "
                   "rejecting, NOT using unhalved PS", hash, reason);
    else
      REXLOG_INFO("[native] final PS depth half composed: hash {:016X}, {} -> {} words", hash, code.size(), half.size());
    if (module) spec_use_ps_.insert_or_assign(module, AnalyseSpecUse(half));
    bucket.push_back({code, module});
    return module;
  }

  VkShaderModule ModuleDepthQuantize(VkShaderModule selected, bool round_float24,
                                     bool synthetic_depth_only = false) {
    std::lock_guard<std::mutex> lock(modules_depth_mutex_);
    if (!selected && !synthetic_depth_only) {
      REXLOG_ERROR("[native] FLOAT24 selected PS creation failed; rejecting, NOT substituting a depth-only PS");
      return VK_NULL_HANDLE;
    }
    std::vector<uint32_t> synthetic;
    const std::vector<uint32_t>* code = nullptr;
    if (selected) {
      const auto source = codes_modules_depth_.find(selected);
      if (source == codes_modules_depth_.end()) {
        REXLOG_ERROR("[native] FLOAT24 final PS has no tracked code; rejecting experiment");
        return VK_NULL_HANDLE;
      }
      code = source->second.borrowed ? source->second.borrowed : &source->second.owned;
    } else {
      synthetic = me::native::MakeDepthOnlyFragmentForQuantization();
      code = &synthetic;
    }
    const uint64_t hash = XXH3_64bits(code->data(), code->size() * sizeof(uint32_t));
    auto& bucket = modules_depth_quantize_[hash];
    for (const auto& entry : bucket)
      if (entry.rounded == round_float24 && entry.original == *code) return entry.module;
    std::vector<uint32_t> half, quantized;
    std::string reason;
    VkShaderModule module = VK_NULL_HANDLE;
    if (me::native::TransformDepthHalf(*code, half, reason) &&
        me::native::TransformDepthQuantizeIncoming(half, quantized, reason, round_float24)) {
      VkShaderModuleCreateInfo info{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
      info.codeSize = quantized.size() * sizeof(uint32_t);
      info.pCode = quantized.data();
      if (dfn_.vkCreateShaderModule(device_, &info, nullptr, &module) != VK_SUCCESS) {
        module = VK_NULL_HANDLE;
        reason = "vkCreateShaderModule failure";
      }
    }
    if (!module)
      REXLOG_ERROR("[native] FLOAT24 final PS transform failed hash={:016X} round={}: {}; "
                   "rejecting, NOT using an unquantized fallback", hash, round_float24, reason);
    else if (bucket.empty())
      REXLOG_INFO("[native] FLOAT24 final PS quantized: hash={:016X} round={} synthetic={} {} -> {} words",
                  hash, round_float24, !selected, code->size(), quantized.size());
    if (module) spec_use_ps_.insert_or_assign(module, AnalyseSpecUse(quantized));
    bucket.push_back({*code, round_float24, module});
    return module;
  }

  VkShaderModule ModuleFor(const ShaderEntry& entry) {
    if (const auto it = modules_.find(&entry); it != modules_.end()) {
      return it->second;
    }
    const auto& spirv = entry.shader->Spirv();
    const std::vector<uint32_t>& code = spirv;
    VkShaderModuleCreateInfo info{};
    info.sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO;
    info.codeSize = code.size() * sizeof(uint32_t);
    info.pCode = code.data();
    VkShaderModule shader_module = VK_NULL_HANDLE;
    if (dfn_.vkCreateShaderModule(device_, &info, nullptr, &shader_module) != VK_SUCCESS) {
      shader_module = VK_NULL_HANDLE;
    }
    modules_.emplace(&entry, shader_module);
    if (!entry.vertices) RegistrarModuleCode(shader_module, code, true);
    return shader_module;
  }

  VkShaderModule ModuleAlphaOnly(const ShaderEntry& entry) {
    if (const auto it = modules_alpha_only_.find(&entry); it != modules_alpha_only_.end()) {
      return it->second != VK_NULL_HANDLE ? it->second : ModuleFor(entry);
    }
    uint32_t removed = 0;
    const std::vector<uint32_t> pruned = PruneWritesOfColor(entry.shader->Spirv(), removed);
    VkShaderModule shader_module = VK_NULL_HANDLE;
    if (!pruned.empty()) {
      VkShaderModuleCreateInfo info{};
      info.sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO;
      info.codeSize = pruned.size() * sizeof(uint32_t);
      info.pCode = pruned.data();
      if (dfn_.vkCreateShaderModule(device_, &info, nullptr, &shader_module) != VK_SUCCESS) {
        shader_module = VK_NULL_HANDLE;
      }
    }
    REXLOG_INFO("[native] C5a: PS n{} without color writes: {} removed, {} words of {} ({})",
                entry.number, removed, pruned.size(), entry.shader->Spirv().size(),
                shader_module != VK_NULL_HANDLE ? "module created" : "the regular one is used");
    modules_alpha_only_.emplace(&entry, shader_module);
    RegistrarModuleCode(shader_module, pruned);
    return shader_module != VK_NULL_HANDLE ? shader_module : ModuleFor(entry);
  }

  VkShaderModule Module7e3(const ShaderEntry& entry, uint32_t outputs_mask) {
    const uint64_t key = (uint64_t(entry.number) << 32) | outputs_mask;
    if (const auto it = modules_7e3_.find(key); it != modules_7e3_.end()) {
      return it->second != VK_NULL_HANDLE ? it->second : ModuleFor(entry);
    }
    const std::vector<uint32_t> limited = LimitOutputs7e3(entry.shader->Spirv(), outputs_mask);
    VkShaderModule shader_module = VK_NULL_HANDLE;
    if (!limited.empty()) {
      VkShaderModuleCreateInfo info{};
      info.sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO;
      info.codeSize = limited.size() * sizeof(uint32_t);
      info.pCode = limited.data();
      if (dfn_.vkCreateShaderModule(device_, &info, nullptr, &shader_module) != VK_SUCCESS) {
        shader_module = VK_NULL_HANDLE;
      }
    }
    REXLOG_INFO("[native] C6: PS n{} 7e3 output mask {:X}: {}", entry.number,
                outputs_mask, shader_module != VK_NULL_HANDLE ? "limited" : "the regular module is used");
    modules_7e3_.emplace(key, shader_module);
    RegistrarModuleCode(shader_module, limited);
    return shader_module != VK_NULL_HANDLE ? shader_module : ModuleFor(entry);
  }

  VkShaderModule ModuleZEarly(const ShaderEntry& entry) {
    if (const auto it = modules_z_early_.find(&entry); it != modules_z_early_.end()) {
      return it->second != VK_NULL_HANDLE ? it->second : ModuleFor(entry);
    }
    const char* reason = "";
    const std::vector<uint32_t> patched = WithEarlyTests(entry.shader->Spirv(), reason);
    VkShaderModule shader_module = VK_NULL_HANDLE;
    if (!patched.empty()) {
      VkShaderModuleCreateInfo info{};
      info.sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO;
      info.codeSize = patched.size() * sizeof(uint32_t);
      info.pCode = patched.data();
      if (dfn_.vkCreateShaderModule(device_, &info, nullptr, &shader_module) != VK_SUCCESS) {
        shader_module = VK_NULL_HANDLE;
      }
    }
    REXLOG_INFO("[native] C6 early Z: PS n{} {} ({} kills, {} words)", entry.number,
                shader_module != VK_NULL_HANDLE
                    ? std::string("tests depth before shading")
                    : fmt::format("stays as it was: {}", reason),
                entry.kills, entry.shader->Spirv().size());
    modules_z_early_.emplace(&entry, shader_module);
    RegistrarModuleCode(shader_module, patched);
    if (shader_module == VK_NULL_HANDLE) {
      ++z_early_no_module_;
    }
    return shader_module != VK_NULL_HANDLE ? shader_module : ModuleFor(entry);
  }

  struct FixedPipelineState {
    VkPipelineInputAssemblyStateCreateInfo assembly{};
    VkPipelineViewportStateCreateInfo view{};
    VkPipelineRasterizationStateCreateInfo rasterization{};
    VkPipelineMultisampleStateCreateInfo sampling{};
    VkPipelineDepthStencilStateCreateInfo depth{};
    std::array<VkPipelineColorBlendAttachmentState, 4> blends{};
    uint32_t n_colors = 0;
    VkPipelineColorBlendStateCreateInfo blend{};
    FixedPipelineState() = default;
    FixedPipelineState(const FixedPipelineState&) = delete;
    FixedPipelineState& operator=(const FixedPipelineState&) = delete;
  };

  void FillFixedState(const PipelineKey& key, FixedPipelineState& fixed, bool warn = true) {
    VkPipelineInputAssemblyStateCreateInfo& assembly = fixed.assembly;
    assembly.sType = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO;
    assembly.topology = VkPrimitiveTopology(key.topology);
    assembly.primitiveRestartEnable = (key.rasterization & 0x8) ? VK_TRUE : VK_FALSE;

    VkPipelineViewportStateCreateInfo& view = fixed.view;
    view.sType = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO;
    view.viewportCount = 1;
    view.scissorCount = 1;

    VkPipelineRasterizationStateCreateInfo& rasterization = fixed.rasterization;
    rasterization.sType = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO;
    rasterization.polygonMode = VK_POLYGON_MODE_FILL;
    rasterization.cullMode = ((key.rasterization & 0x1) ? VK_CULL_MODE_FRONT_BIT : 0) |
                           ((key.rasterization & 0x2) ? VK_CULL_MODE_BACK_BIT : 0);
    rasterization.frontFace =
        (key.rasterization & 0x4) ? VK_FRONT_FACE_CLOCKWISE : VK_FRONT_FACE_COUNTER_CLOCKWISE;
    rasterization.lineWidth = 1.0f;
    rasterization.depthBiasEnable = (key.rasterization & 0x10) ? VK_TRUE : VK_FALSE;
    rasterization.depthClampEnable = (key.rasterization & me::native::kNativeDepthClamp) ? VK_TRUE : VK_FALSE;

    VkPipelineMultisampleStateCreateInfo& sampling = fixed.sampling;
    sampling.sType = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO;
    sampling.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;

    const uint32_t d = key.depth;
    VkPipelineDepthStencilStateCreateInfo& depth = fixed.depth;
    depth.sType = VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO;
    if (key.formats[4]) {
      depth.depthTestEnable = (d >> 1) & 0x1;
      depth.depthWriteEnable = ((d >> 1) & 0x1) && ((d >> 2) & 0x1);
      depth.depthCompareOp = VkCompareOp((d >> 4) & 0x7);
      depth.stencilTestEnable = d & 0x1;
      depth.front.failOp = VkStencilOp((d >> 11) & 0x7);
      depth.front.passOp = VkStencilOp((d >> 14) & 0x7);
      depth.front.depthFailOp = VkStencilOp((d >> 17) & 0x7);
      depth.front.compareOp = VkCompareOp((d >> 8) & 0x7);
      if ((d >> 7) & 0x1) {
        depth.back.compareOp = VkCompareOp((d >> 20) & 0x7);
        depth.back.failOp = VkStencilOp((d >> 23) & 0x7);
        depth.back.passOp = VkStencilOp((d >> 26) & 0x7);
        depth.back.depthFailOp = VkStencilOp((d >> 29) & 0x7);
      } else {
        depth.back = depth.front;
      }
    }

    static constexpr VkBlendFactor kFactors[32] = {
        VK_BLEND_FACTOR_ZERO,
        VK_BLEND_FACTOR_ONE,
        VK_BLEND_FACTOR_ZERO,
        VK_BLEND_FACTOR_ZERO,
        VK_BLEND_FACTOR_SRC_COLOR,
        VK_BLEND_FACTOR_ONE_MINUS_SRC_COLOR,
        VK_BLEND_FACTOR_SRC_ALPHA,
        VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA,
        VK_BLEND_FACTOR_DST_COLOR,
        VK_BLEND_FACTOR_ONE_MINUS_DST_COLOR,
        VK_BLEND_FACTOR_DST_ALPHA,
        VK_BLEND_FACTOR_ONE_MINUS_DST_ALPHA,
        VK_BLEND_FACTOR_CONSTANT_COLOR,
        VK_BLEND_FACTOR_ONE_MINUS_CONSTANT_COLOR,
        VK_BLEND_FACTOR_CONSTANT_ALPHA,
        VK_BLEND_FACTOR_ONE_MINUS_CONSTANT_ALPHA,
        VK_BLEND_FACTOR_SRC_ALPHA_SATURATE,
    };
    const auto operation = [&](uint32_t op) {
      switch (op) {
        case 1:
          return VK_BLEND_OP_SUBTRACT;
        case 2:
          return VK_BLEND_OP_MIN;
        case 3:
          return VK_BLEND_OP_MAX;
        case 4:
          return VK_BLEND_OP_REVERSE_SUBTRACT;
        default:
          return VK_BLEND_OP_ADD;
      }
    };
    std::array<VkPipelineColorBlendAttachmentState, 4>& blends = fixed.blends;
    uint32_t& n_colors = fixed.n_colors;
    for (uint32_t i = 0; i < 4; ++i) {
      if (!key.formats[i]) {
        continue;
      }
      const uint32_t m = key.blend[i];
      VkPipelineColorBlendAttachmentState& s = blends[n_colors++];
      s.colorWriteMask = (key.masks >> (i * 4)) & 0xF;
      const uint32_t src_data = m & 0x1F, op = (m >> 5) & 0x7, target = (m >> 8) & 0x1F;
      const uint32_t source_a = (m >> 16) & 0x1F, op_a = (m >> 21) & 0x7,
                     target_a = (m >> 24) & 0x1F;
      const bool writes_rgb = (s.colorWriteMask & 0x7) != 0;
      const bool writes_alpha = (s.colorWriteMask & 0x8) != 0;
      const bool color_direct = src_data == 1 && target == 0 && op == 0;
      const bool direct_alpha = source_a == 1 && target_a == 0 && op_a == 0;
      s.blendEnable = (writes_rgb && !color_direct) || (writes_alpha && !direct_alpha);
      s.srcColorBlendFactor = kFactors[src_data];
      s.dstColorBlendFactor = kFactors[target];
      s.colorBlendOp = operation(op);
      s.srcAlphaBlendFactor = kFactors[source_a];
      s.dstAlphaBlendFactor = kFactors[target_a];
      s.alphaBlendOp = operation(op_a);
    }
    VkPipelineColorBlendStateCreateInfo& blend = fixed.blend;
    blend.sType = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO;
    blend.attachmentCount = n_colors;
    blend.pAttachments = blends.data();
  }

  static bool SameFaceStencil(const VkStencilOpState& a, const VkStencilOpState& b) {
    return a.failOp == b.failOp && a.passOp == b.passOp && a.depthFailOp == b.depthFailOp && a.compareOp == b.compareOp;
  }

  static const char* EffectiveDifference(const FixedPipelineState& a, const FixedPipelineState& b) {
    if (a.assembly.topology != b.assembly.topology) {
      return "topology";
    }
    if (a.assembly.primitiveRestartEnable != b.assembly.primitiveRestartEnable) {
      return "primitiveRestartEnable";
    }
    if (a.view.viewportCount != b.view.viewportCount || a.view.scissorCount != b.view.scissorCount) {
      return "viewportCount or scissorCount";
    }
    const VkPipelineRasterizationStateCreateInfo& ra = a.rasterization;
    const VkPipelineRasterizationStateCreateInfo& rb = b.rasterization;
    if (ra.polygonMode != rb.polygonMode || ra.lineWidth != rb.lineWidth ||
        ra.rasterizerDiscardEnable != rb.rasterizerDiscardEnable || ra.depthClampEnable != rb.depthClampEnable) {
      return "polygonMode, lineWidth, rasterizerDiscardEnable or depthClampEnable";
    }
    if (ra.cullMode != rb.cullMode) {
      return "cullMode";
    }
    if (ra.frontFace != rb.frontFace) {
      return "frontFace";
    }
    if (ra.depthBiasEnable != rb.depthBiasEnable) {
      return "depthBiasEnable";
    }
    if (a.sampling.rasterizationSamples != b.sampling.rasterizationSamples) {
      return "rasterizationSamples";
    }
    const VkPipelineDepthStencilStateCreateInfo& pa = a.depth;
    const VkPipelineDepthStencilStateCreateInfo& pb = b.depth;
    if (pa.depthTestEnable != pb.depthTestEnable) {
      return "depthTestEnable";
    }
    if (pa.depthWriteEnable != pb.depthWriteEnable) {
      return "depthWriteEnable";
    }
    if (pa.depthTestEnable && pa.depthCompareOp != pb.depthCompareOp) {
      return "depthCompareOp";
    }
    if (pa.depthBoundsTestEnable != pb.depthBoundsTestEnable) {
      return "depthBoundsTestEnable";
    }
    if (pa.stencilTestEnable != pb.stencilTestEnable) {
      return "stencilTestEnable";
    }
    if (pa.stencilTestEnable && !SameFaceStencil(pa.front, pb.front)) {
      return "front (stencil)";
    }
    if (pa.stencilTestEnable && !SameFaceStencil(pa.back, pb.back)) {
      return "back (stencil)";
    }
    if (a.n_colors != b.n_colors || a.blend.attachmentCount != b.blend.attachmentCount ||
        a.blend.logicOpEnable != b.blend.logicOpEnable) {
      return "attachmentCount or logicOpEnable";
    }
    for (uint32_t i = 0; i < a.n_colors && i < 4; ++i) {
      const VkPipelineColorBlendAttachmentState& x = a.blends[i];
      const VkPipelineColorBlendAttachmentState& y = b.blends[i];
      if (x.colorWriteMask != y.colorWriteMask) {
        return "colorWriteMask";
      }
      if (x.blendEnable != y.blendEnable) {
        return "blendEnable";
      }
      if (x.blendEnable && (x.colorWriteMask & 0x7) &&
          (x.srcColorBlendFactor != y.srcColorBlendFactor || x.dstColorBlendFactor != y.dstColorBlendFactor ||
           x.colorBlendOp != y.colorBlendOp)) {
        return "color equation";
      }
      if (x.blendEnable && (x.colorWriteMask & 0x8) &&
          (x.srcAlphaBlendFactor != y.srcAlphaBlendFactor || x.dstAlphaBlendFactor != y.dstAlphaBlendFactor ||
           x.alphaBlendOp != y.alphaBlendOp)) {
        return "alpha equation";
      }
    }
    return nullptr;
  }

  static void Canonicalize(PipelineKey& c) {
    constexpr uint32_t kDirect = 0x00010001u;
    uint32_t masks = 0;
    for (uint32_t i = 0; i < 4; ++i) {
      if (!c.formats[i]) {
        c.blend[i] = 0;
        continue;
      }
      const uint32_t mask = (c.masks >> (i * 4)) & 0xF;
      masks |= mask << (i * 4);
      const uint32_t m = c.blend[i];
      const bool color_direct = (m & 0x1F) == 1 && ((m >> 8) & 0x1F) == 0 && ((m >> 5) & 0x7) == 0;
      const bool direct_alpha = ((m >> 16) & 0x1F) == 1 && ((m >> 24) & 0x1F) == 0 && ((m >> 21) & 0x7) == 0;
      const bool writes_rgb = (mask & 0x7) != 0;
      const bool writes_alpha = (mask & 0x8) != 0;
      if (!((writes_rgb && !color_direct) || (writes_alpha && !direct_alpha))) {
        c.blend[i] = kDirect;
        continue;
      }
      uint32_t canonical = m;
      if (!writes_rgb) {
        canonical = (canonical & 0xFFFF0000u) | 0x00000001u;
      }
      if (!writes_alpha) {
        canonical = (canonical & 0x0000FFFFu) | 0x00010000u;
      }
      c.blend[i] = canonical;
    }
    c.masks = masks;
    uint32_t d = c.formats[4] ? c.depth : 0;
    d &= ~0x8u;
    if (!((d >> 1) & 0x1)) {
      d &= ~0x74u;
    }
    if (!(d & 0x1)) {
      d &= 0x77u;
    } else if (!((d >> 7) & 0x1)) {
      d &= 0x000FFFF7u;
    }
    c.depth = d;
  }

  bool CheckCanonicalKey(const PipelineKey& raw, const PipelineKey& canonical, uint64_t n) {
    ++canonical_checked_;
    const char* field = nullptr;
    if (raw.vs != canonical.vs || raw.ps != canonical.ps || raw.entry != canonical.entry ||
        raw.topology != canonical.topology || raw.specialization != canonical.specialization ||
        raw.rasterization != canonical.rasterization || raw.no_signs != canonical.no_signs ||
        raw.fill2 != canonical.fill2 || raw.bools != canonical.bools || raw.spec2 != canonical.spec2 ||
        !Equal(raw.formats, canonical.formats, sizeof(raw.formats))) {
      field = "shaders, input, topology, specialization, rasterization or formats";
    } else {
      FixedPipelineState a;
      FixedPipelineState b;
      FillFixedState(raw, a);
      FillFixedState(canonical, b);
      field = EffectiveDifference(a, b);
    }
    if (field) {
      canonical_off_key_ = true;
      canonical_key_ = false;
      canonical_valid_ = false;
      ::me::native::VerifyDifference();
      REXLOG_ERROR("[native] C6 canonical key: MISMATCH in {} (check {}: VS {} PS {}, blend {:08X} -> "
                   "{:08X}, masks {:04X} -> {:04X}, depth {:08X} -> {:08X}). Switched off for the rest of the "
                   "session: lookup uses the usual key",
                   field, n, raw.vs, raw.ps, raw.blend[0], canonical.blend[0], raw.masks,
                   canonical.masks, raw.depth, canonical.depth);
      return false;
    }
    if (n == kCanonicalToCheck) {
      MASSEFFECT_REPORT_RING("[native] C6 canonical key: {} changed keys checked field by field against the "
                           "usual one, 0 mismatches; still checking 1 in 4096",
                           n);
    }
    return true;
  }

  PipelineKey SearchKey(const PipelineKey& key) {
    PipelineKey c = key;
    if (canonical_key_) {
      if (canonical_valid_ && Equal(&key, &canonical_raw_, sizeof(key))) {
        c = canonical_result_;
      } else {
        Canonicalize(c);
        if (!Equal(&c, &key, sizeof(c))) {
          const uint64_t n = ++canonical_changed_;
          if ((n <= kCanonicalToCheck || (n & 4095) == 0) && !CheckCanonicalKey(key, c, n)) {
            c = key;
          }
        }
        canonical_raw_ = key;
        canonical_result_ = c;
        canonical_valid_ = canonical_key_;
      }
    }
    const uint32_t eds_mode = eds_mode_;
    if (eds_mode & kEds12) {
      c.depth = 0;
      c.rasterization = me::native::StaticRasterKey(c.rasterization);
      c.topology = RepresentativeTopology(c.topology);
    }
    if (eds_mode & kEds3) {
      std::fill(std::begin(c.blend), std::end(c.blend), 0u);
      c.masks = 0;
    }
    c.fill2 = eds_mode;
    return c;
  }

  void ReportCanonicalKey() {
    const auto now = std::chrono::steady_clock::now();
    if (now - canonical_report_ < std::chrono::seconds(20)) {
      return;
    }
    const bool first = canonical_report_ == std::chrono::steady_clock::time_point{};
    canonical_report_ = now;
    const uint64_t changed = canonical_changed_ - canonical_changed_previous_;
    canonical_changed_previous_ = canonical_changed_;
    const uint64_t pipelines = pipelines_.size();
    const uint64_t new_values = pipelines - std::min<uint64_t>(pipelines, canonical_pipelines_previous_);
    canonical_pipelines_previous_ = pipelines;
    if (first || (!changed && !new_values)) {
      return;
    }
    MASSEFFECT_REPORT_RING("[native] C6 canonical key: {}; {} keys changed in 20 s ({} checked "
                         "since the start, {}); {} pipelines in the map, {} new in 20 s",
                         canonical_off_key_ ? "SWITCHED OFF by the guard"
                         : canonical_key_       ? "on"
                                                 : "off",
                         changed, canonical_checked_,
                         canonical_checked_ >= kCanonicalToCheck ? "guard passed" : "checking", pipelines,
                         new_values);
  }

  void ReportPipelineBetweenPasses() {
    const auto now = std::chrono::steady_clock::now();
    if (now - between_passes_report_ < std::chrono::seconds(20)) {
      return;
    }
    const bool first = between_passes_report_ == std::chrono::steady_clock::time_point{};
    between_passes_report_ = now;
    const uint64_t passes = started_passes_ - between_passes_previous_passes_;
    const uint64_t kept = passes_with_pipeline_ - between_kept_previous_passes_;
    between_passes_previous_passes_ = started_passes_;
    between_kept_previous_passes_ = passes_with_pipeline_;
    if (first || !passes) {
      return;
    }
    MASSEFFECT_REPORT_RING("[native] C6 pipeline between passes: {}; {} passes started in 20 s, {} with a "
                         "bound pipeline that is kept (its first draw does not bind again if the key is the "
                         "same)",
                         pipeline_between_passes_ ? "kept" : "forgotten, as before", passes, kept);
  }

  struct EdsState {
    uint32_t face = 0;
    uint32_t front = 0;
    uint32_t topology = 0;
    uint32_t reset = 0;
    uint32_t bias = 0;
    uint32_t test_z = 0;
    uint32_t writes_z = 0;
    uint32_t function_z = 0;
    uint32_t stencil = 0;
    uint32_t ahead[4] = {};
    uint32_t behind[4] = {};
    uint32_t n_colors = 0;
    VkBool32 active_blend[4] = {};
    VkColorBlendEquationEXT equation[4] = {};
    VkColorComponentFlags mask[4] = {};
  };

  static uint32_t RepresentativeTopology(uint32_t topology) {
    switch (ClassTopology(topology)) {
      case 1:
        return VK_PRIMITIVE_TOPOLOGY_LINE_LIST;
      case 2:
        return VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
      default:
        return topology;
    }
  }

  static const char* NameEdsMode(uint32_t mode) {
    switch (mode & (kEds12 | kEds3)) {
      case kEds12:
        return "EDS1/EDS2 (phase 1)";
      case kEds3:
        return "EDS3 (phase 2)";
      case kEds12 | kEds3:
        return "EDS1/EDS2 and EDS3 (phases 1 and 2)";
      default:
        return "off: all state in the pipeline, as before";
    }
  }

  void EdsStateFor(const PipelineKey& c, EdsState& e, uint32_t mode) {
    e = EdsState{};
    if (mode & kEds12) {
      e.face = ((c.rasterization & 0x1) ? uint32_t(VK_CULL_MODE_FRONT_BIT) : 0u) |
               ((c.rasterization & 0x2) ? uint32_t(VK_CULL_MODE_BACK_BIT) : 0u);
      e.front = (c.rasterization & 0x4) ? VK_FRONT_FACE_CLOCKWISE : VK_FRONT_FACE_COUNTER_CLOCKWISE;
      e.reset = (c.rasterization & 0x8) ? 1u : 0u;
      e.bias = (c.rasterization & 0x10) ? 1u : 0u;
      e.topology = c.topology;
      if (c.formats[4]) {
        const uint32_t d = c.depth;
        e.test_z = (d >> 1) & 0x1;
        e.writes_z = ((d >> 1) & 0x1) & ((d >> 2) & 0x1);
        e.function_z = (d >> 4) & 0x7;
        e.stencil = d & 0x1;
        e.ahead[0] = (d >> 11) & 0x7;
        e.ahead[1] = (d >> 14) & 0x7;
        e.ahead[2] = (d >> 17) & 0x7;
        e.ahead[3] = (d >> 8) & 0x7;
        if ((d >> 7) & 0x1) {
          e.behind[0] = (d >> 23) & 0x7;
          e.behind[1] = (d >> 26) & 0x7;
          e.behind[2] = (d >> 29) & 0x7;
          e.behind[3] = (d >> 20) & 0x7;
        } else {
          std::memcpy(e.behind, e.ahead, sizeof(e.behind));
        }
      }
    }
    if (mode & kEds3) {
      for (uint32_t i = 0; i < 4; ++i) {
        if (!c.formats[i]) {
          continue;
        }
        const uint32_t a = e.n_colors++;
        const uint32_t m = c.blend[i];
        const uint32_t mask = (c.masks >> (i * 4)) & 0xF;
        const uint32_t src_data = m & 0x1F, op = (m >> 5) & 0x7, target = (m >> 8) & 0x1F;
        const uint32_t source_a = (m >> 16) & 0x1F, op_a = (m >> 21) & 0x7, target_a = (m >> 24) & 0x1F;
        const bool color_direct = src_data == 1 && target == 0 && op == 0;
        const bool direct_alpha = source_a == 1 && target_a == 0 && op_a == 0;
        e.mask[a] = mask;
        e.active_blend[a] =
            (((mask & 0x7) != 0 && !color_direct) || ((mask & 0x8) != 0 && !direct_alpha)) ? VK_TRUE : VK_FALSE;
        VkColorBlendEquationEXT& q = e.equation[a];
        q.srcColorBlendFactor = kFactorsBlend[src_data];
        q.dstColorBlendFactor = kFactorsBlend[target];
        q.colorBlendOp = OperationBlend(op);
        q.srcAlphaBlendFactor = kFactorsBlend[source_a];
        q.dstAlphaBlendFactor = kFactorsBlend[target_a];
        q.alphaBlendOp = OperationBlend(op_a);
      }
    }
  }

  void EmitDynamicState(VkCommandBuffer cmd, const EdsState& d, bool all, uint32_t mode) {
    EdsState& g = eds_recorded_;
    eds_calls_[kEdsAll] += all ? 1 : 0;
    if (mode & kEds12) {
      if (all || d.face != g.face) {
        set_face_(cmd, VkCullModeFlags(d.face));
        g.face = d.face;
        ++eds_calls_[kEdsFace];
      }
      if (all || d.front != g.front) {
        set_front_(cmd, VkFrontFace(d.front));
        g.front = d.front;
        ++eds_calls_[kEdsFront];
      }
      if (all || d.topology != g.topology) {
        set_topology_(cmd, VkPrimitiveTopology(d.topology));
        g.topology = d.topology;
        ++eds_calls_[kEdsTopology];
      }
      if (all || d.reset != g.reset) {
        set_reset_(cmd, VkBool32(d.reset));
        g.reset = d.reset;
        ++eds_calls_[kEdsReset];
      }
      if (all || d.bias != g.bias) {
        set_bias_(cmd, VkBool32(d.bias));
        g.bias = d.bias;
        ++eds_calls_[kEdsBias];
      }
      if (all || d.test_z != g.test_z) {
        set_test_z_(cmd, VkBool32(d.test_z));
        g.test_z = d.test_z;
        ++eds_calls_[kEdsTestZ];
      }
      if (all || d.writes_z != g.writes_z) {
        set_writes_z_(cmd, VkBool32(d.writes_z));
        g.writes_z = d.writes_z;
        ++eds_calls_[kEdsWritesZ];
      }
      if (all || (d.test_z && d.function_z != g.function_z)) {
        set_function_z_(cmd, VkCompareOp(d.function_z));
        g.function_z = d.function_z;
        ++eds_calls_[kEdsFunctionZ];
      }
      if (all || d.stencil != g.stencil) {
        set_stencil_(cmd, VkBool32(d.stencil));
        g.stencil = d.stencil;
        ++eds_calls_[kEdsStencil];
      }
      const bool ahead = all || (d.stencil && !Equal(d.ahead, g.ahead, sizeof(d.ahead)));
      const bool behind = all || (d.stencil && !Equal(d.behind, g.behind, sizeof(d.behind)));
      if (ahead && behind && Equal(d.ahead, d.behind, sizeof(d.ahead))) {
        set_stencil_ops_(cmd, VK_STENCIL_FACE_FRONT_AND_BACK, VkStencilOp(d.ahead[0]), VkStencilOp(d.ahead[1]),
                          VkStencilOp(d.ahead[2]), VkCompareOp(d.ahead[3]));
        ++eds_calls_[kEdsStencilOps];
      } else {
        if (ahead) {
          set_stencil_ops_(cmd, VK_STENCIL_FACE_FRONT_BIT, VkStencilOp(d.ahead[0]), VkStencilOp(d.ahead[1]),
                            VkStencilOp(d.ahead[2]), VkCompareOp(d.ahead[3]));
          ++eds_calls_[kEdsStencilOps];
        }
        if (behind) {
          set_stencil_ops_(cmd, VK_STENCIL_FACE_BACK_BIT, VkStencilOp(d.behind[0]), VkStencilOp(d.behind[1]),
                            VkStencilOp(d.behind[2]), VkCompareOp(d.behind[3]));
          ++eds_calls_[kEdsStencilOps];
        }
      }
      if (ahead) {
        std::memcpy(g.ahead, d.ahead, sizeof(g.ahead));
      }
      if (behind) {
        std::memcpy(g.behind, d.behind, sizeof(g.behind));
      }
    }
    if (mode & kEds3) {
      const uint32_t n = d.n_colors;
      if (!n) {
        if (all) {
          g.n_colors = 0;
        }
      } else {
        const bool other_n = all || n != g.n_colors;
        bool active = other_n;
        bool equation = other_n;
        bool mask = other_n;
        for (uint32_t a = 0; a < n && a < 4; ++a) {
          active = active || d.active_blend[a] != g.active_blend[a];
          mask = mask || d.mask[a] != g.mask[a];
          if (!equation && d.active_blend[a]) {
            const VkColorBlendEquationEXT& x = d.equation[a];
            const VkColorBlendEquationEXT& y = g.equation[a];
            equation = ((d.mask[a] & 0x7) != 0 &&
                        (x.srcColorBlendFactor != y.srcColorBlendFactor ||
                         x.dstColorBlendFactor != y.dstColorBlendFactor || x.colorBlendOp != y.colorBlendOp)) ||
                       ((d.mask[a] & 0x8) != 0 &&
                        (x.srcAlphaBlendFactor != y.srcAlphaBlendFactor ||
                         x.dstAlphaBlendFactor != y.dstAlphaBlendFactor || x.alphaBlendOp != y.alphaBlendOp));
          }
        }
        if (active) {
          set_active_blend_(cmd, 0, n, d.active_blend);
          std::memcpy(g.active_blend, d.active_blend, sizeof(g.active_blend));
          ++eds_calls_[kEdsActiveBlend];
        }
        if (equation) {
          set_equation_(cmd, 0, n, d.equation);
          std::memcpy(g.equation, d.equation, sizeof(g.equation));
          ++eds_calls_[kEdsEquation];
        }
        if (mask) {
          set_mask_(cmd, 0, n, d.mask);
          std::memcpy(g.mask, d.mask, sizeof(g.mask));
          ++eds_calls_[kEdsMask];
        }
        g.n_colors = n;
      }
    }
  }

  bool CheckDynamicState(const PipelineKey& key, uint64_t n) {
    ++eds_checked_;
    FixedPipelineState fixed;
    FillFixedState(key, fixed);
    const EdsState& g = eds_recorded_;
    const char* field = nullptr;
    uint32_t pinned = 0;
    uint32_t expected = 0;
    const auto look = [&](const char* name, uint32_t a, uint32_t b) {
      if (!field && a != b) {
        field = name;
        pinned = a;
        expected = b;
      }
    };
    if (eds_mode_ & kEds12) {
      const VkPipelineRasterizationStateCreateInfo& r = fixed.rasterization;
      const VkPipelineDepthStencilStateCreateInfo& z = fixed.depth;
      look("cullMode", g.face, r.cullMode);
      look("frontFace", g.front, r.frontFace);
      look("topology", g.topology, fixed.assembly.topology);
      look("primitiveRestartEnable", g.reset, fixed.assembly.primitiveRestartEnable);
      look("depthBiasEnable", g.bias, r.depthBiasEnable);
      look("depthTestEnable", g.test_z, z.depthTestEnable);
      look("depthWriteEnable", g.writes_z, z.depthWriteEnable);
      if (z.depthTestEnable) {
        look("depthCompareOp", g.function_z, z.depthCompareOp);
      }
      look("stencilTestEnable", g.stencil, z.stencilTestEnable);
      if (z.stencilTestEnable) {
        look("front.failOp", g.ahead[0], z.front.failOp);
        look("front.passOp", g.ahead[1], z.front.passOp);
        look("front.depthFailOp", g.ahead[2], z.front.depthFailOp);
        look("front.compareOp", g.ahead[3], z.front.compareOp);
        look("back.failOp", g.behind[0], z.back.failOp);
        look("back.passOp", g.behind[1], z.back.passOp);
        look("back.depthFailOp", g.behind[2], z.back.depthFailOp);
        look("back.compareOp", g.behind[3], z.back.compareOp);
      }
    }
    if ((eds_mode_ & kEds3) && fixed.n_colors) {
      look("attachmentCount", g.n_colors, fixed.n_colors);
      for (uint32_t a = 0; a < fixed.n_colors && a < 4; ++a) {
        const VkPipelineColorBlendAttachmentState& s = fixed.blends[a];
        const VkColorBlendEquationEXT& q = g.equation[a];
        look("colorWriteMask", g.mask[a], s.colorWriteMask);
        look("blendEnable", g.active_blend[a], s.blendEnable);
        if (s.blendEnable && (s.colorWriteMask & 0x7)) {
          look("srcColorBlendFactor", q.srcColorBlendFactor, s.srcColorBlendFactor);
          look("dstColorBlendFactor", q.dstColorBlendFactor, s.dstColorBlendFactor);
          look("colorBlendOp", q.colorBlendOp, s.colorBlendOp);
        }
        if (s.blendEnable && (s.colorWriteMask & 0x8)) {
          look("srcAlphaBlendFactor", q.srcAlphaBlendFactor, s.srcAlphaBlendFactor);
          look("dstAlphaBlendFactor", q.dstAlphaBlendFactor, s.dstAlphaBlendFactor);
          look("alphaBlendOp", q.alphaBlendOp, s.alphaBlendOp);
        }
      }
    }
    if (field) {
      eds_off_ = true;
      eds_mode_ = 0;
      eds_valid_ = false;
      pipeline_bound_ = VK_NULL_HANDLE;
      ::me::native::VerifyDifference();
      REXLOG_ERROR("[native] C6 dynamic state: MISMATCH in {} (check {}: pinned {} and the usual pipeline "
                   "would have {}; VS {} PS {}, topology {}, depth {:08X}, rasterization {:02X}, masks {:04X}). "
                   "Switched off for the rest of the session: pipelines with all state fixed return",
                   field, n, pinned, expected, key.vs, key.ps, key.topology, key.depth,
                   key.rasterization, key.masks);
      return false;
    }
    if (n == kEdsToCheck) {
      MASSEFFECT_REPORT_RING("[native] C6 dynamic state: {} key changes checked against the state of their "
                           "usual pipeline, 0 mismatches; still checking 1 in 4096",
                           n);
    }
    return true;
  }

  bool PinDynamicState(VkCommandBuffer cmd, const PipelineKey& key) {
    ++eds_draws_;
    if (eds_valid_ && Equal(&key, &eds_key_, sizeof(key))) {
      ++eds_repeated_;
      return true;
    }
    EdsState d;
    EdsStateFor(key, d, eds_mode_);
    EmitDynamicState(cmd, d, !eds_valid_, eds_mode_);
    eds_key_ = key;
    eds_valid_ = true;
    const uint64_t n = ++eds_checkable_;
    if (n <= kEdsToCheck || (n & 4095) == 0) {
      return CheckDynamicState(key, n);
    }
    return true;
  }

  void LoadDynamicState() {
    const auto& ifn = vulkan_device_->vulkan_instance()->functions();
    const auto request = [&](const char* name) { return deferred::Proc(ifn.vkGetDeviceProcAddr, device_, name); };
    set_face_ = reinterpret_cast<PFN_vkCmdSetCullMode>(request("vkCmdSetCullMode"));
    set_front_ = reinterpret_cast<PFN_vkCmdSetFrontFace>(request("vkCmdSetFrontFace"));
    set_topology_ = reinterpret_cast<PFN_vkCmdSetPrimitiveTopology>(request("vkCmdSetPrimitiveTopology"));
    set_reset_ = reinterpret_cast<PFN_vkCmdSetPrimitiveRestartEnable>(request("vkCmdSetPrimitiveRestartEnable"));
    set_bias_ = reinterpret_cast<PFN_vkCmdSetDepthBiasEnable>(request("vkCmdSetDepthBiasEnable"));
    set_test_z_ = reinterpret_cast<PFN_vkCmdSetDepthTestEnable>(request("vkCmdSetDepthTestEnable"));
    set_writes_z_ = reinterpret_cast<PFN_vkCmdSetDepthWriteEnable>(request("vkCmdSetDepthWriteEnable"));
    set_function_z_ = reinterpret_cast<PFN_vkCmdSetDepthCompareOp>(request("vkCmdSetDepthCompareOp"));
    set_stencil_ = reinterpret_cast<PFN_vkCmdSetStencilTestEnable>(request("vkCmdSetStencilTestEnable"));
    set_stencil_ops_ = reinterpret_cast<PFN_vkCmdSetStencilOp>(request("vkCmdSetStencilOp"));
    const uint32_t api = vulkan_device_->properties().apiVersion;
    eds12_available_ = api >= VK_MAKE_API_VERSION(0, 1, 3, 0) && set_face_ && set_front_ && set_topology_ &&
                        set_reset_ && set_bias_ && set_test_z_ && set_writes_z_ && set_function_z_ &&
                        set_stencil_ && set_stencil_ops_;
    REXLOG_INFO("[native] C6 dynamic state: EDS1/EDS2 {} (device API {}.{}.{})",
                eds12_available_ ? "available (core 1.3)" : "NOT available: phase 1 is not used",
                VK_API_VERSION_MAJOR(api), VK_API_VERSION_MINOR(api), VK_API_VERSION_PATCH(api));
    set_active_blend_ = reinterpret_cast<PFN_vkCmdSetColorBlendEnableEXT>(request("vkCmdSetColorBlendEnableEXT"));
    set_equation_ = reinterpret_cast<PFN_vkCmdSetColorBlendEquationEXT>(request("vkCmdSetColorBlendEquationEXT"));
    set_mask_ = reinterpret_cast<PFN_vkCmdSetColorWriteMaskEXT>(request("vkCmdSetColorWriteMaskEXT"));
    const auto& p3 = vulkan_device_->properties();
#ifdef REX_UI_VULKAN_PIPELINE_ROBUSTNESS
    robustness_supported_ = vulkan_device_->extensions().ext_EXT_pipeline_robustness && p3.pipelineRobustness;
#endif
    REXLOG_INFO("[native] VK_EXT_pipeline_robustness (banjo_gpu_robustness_off): {}",
                robustness_supported_ ? "available" : "NOT available: the pipelines keep the device's robustness");
    eds3_available_ = vulkan_device_->extensions().ext_EXT_extended_dynamic_state3 &&
                       p3.extendedDynamicState3ColorBlendEnable && p3.extendedDynamicState3ColorBlendEquation &&
                       p3.extendedDynamicState3ColorWriteMask && set_active_blend_ && set_equation_ && set_mask_;
    REXLOG_INFO("[native] C6 dynamic state: EDS3 (blend, equation and color mask) {}",
                eds3_available_ ? "available"
                                 : "NOT available (the device does not provide it or it is not enabled): phase 2 is not used");
  }

  void ReportDynamicState() {
    const auto now = std::chrono::steady_clock::now();
    if (now - eds_report_ < std::chrono::seconds(20)) {
      return;
    }
    const bool first = eds_report_ == std::chrono::steady_clock::time_point{};
    eds_report_ = now;
    const std::array<uint64_t, kEdsN> n = eds_calls_;
    eds_calls_.fill(0);
    const uint64_t draws = eds_draws_ - eds_previous_draws_;
    const uint64_t repeated = eds_repeated_ - eds_repeated_previous_;
    const uint64_t frames = frame_ - eds_previous_frames_;
    eds_previous_draws_ = eds_draws_;
    eds_repeated_previous_ = eds_repeated_;
    eds_previous_frames_ = frame_;
    if (first || !draws) {
      return;
    }
    uint64_t calls = 0;
    for (size_t k = 0; k < kEdsN; ++k) {
      calls += k == kEdsAll ? 0 : n[k];
    }
    MASSEFFECT_REPORT_RING(
        "[native] C6 dynamic state: {}; {} draws in 20 s ({:.0f} per frame; {} repeat the previous key) "
        "and {} vkCmdSet* ({:.3f} per draw; {} times everything: new buffer, sky or pass that forgets the "
        "pipeline) | face {}, front {}, topology {}, restart {}, bias {}, Z test {}, Z write {}, Z function "
        "{}, stencil {}, stencil operations {} | blend {}, equation {}, masks {} | pipelines created: {} "
        "regular, {} EDS1/EDS2, {} EDS3, {} with both | guard: {} checked ({})",
        eds_off_ ? "SWITCHED OFF by the guard" : NameEdsMode(eds_mode_), draws,
        frames ? double(draws) / double(frames) : 0.0, repeated, calls,
        double(calls) / double(draws), n[kEdsAll], n[kEdsFace], n[kEdsFront], n[kEdsTopology],
        n[kEdsReset], n[kEdsBias], n[kEdsTestZ], n[kEdsWritesZ], n[kEdsFunctionZ], n[kEdsStencil],
        n[kEdsStencilOps], n[kEdsActiveBlend], n[kEdsEquation], n[kEdsMask], pipelines_per_mode_[0],
        pipelines_per_mode_[kEds12], pipelines_per_mode_[kEds3], pipelines_per_mode_[kEds12 | kEds3],
        eds_checked_, eds_checked_ >= kEdsToCheck ? "guard passed" : "checking");
  }

  VkBlendOp OperationBlend(uint32_t op) {
    switch (op) {
      case 1:
        return VK_BLEND_OP_SUBTRACT;
      case 2:
        return VK_BLEND_OP_MIN;
      case 3:
        return VK_BLEND_OP_MAX;
      case 4:
        return VK_BLEND_OP_REVERSE_SUBTRACT;
      default:
        return VK_BLEND_OP_ADD;
    }
  }

  VkPipeline PipelineFor(const PipelineKey& key, const VerticesEntry& entry, const SubmissionDraw& p) {
    if (bool_done_pending_.load(std::memory_order_acquire)) [[unlikely]] DrainBoolUpgrades();
    if (!(key.bools & kBoolsSpecialized) || !gpu_round_.bool_async) return PipelineForKey(key, entry, p);
    bool missing = false;
    const VkPipeline found = PipelineForKey(key, entry, p, &missing);
    if (!missing) return found;
    PipelineKey generic = key;
    generic.bools = 0;
    if (gpu_round_.bool_direct) {
      bool generic_missing = false;
      const VkPipeline generic_found = PipelineForKey(generic, entry, p, &generic_missing);
      const bool own_cached = LikelyCached(key);
      if (own_cached || (generic_missing && !LikelyCached(generic))) {
        ++(own_cached ? bool_direct_cached_ : bool_direct_compiled_);
        return PipelineForKey(key, entry, p);
      }
      EnqueueBoolUpgrade(key, entry, p);
      ++bool_fallback_draws_;
      return generic_missing ? PipelineForKey(generic, entry, p) : generic_found;
    }
    EnqueueBoolUpgrade(key, entry, p);
    ++bool_fallback_draws_;
    return PipelineForKey(generic, entry, p);
  }

  bool LikelyCached(const PipelineKey& key) const {
    const auto it = index_list_.find(XXH3_64bits(&key, sizeof(key)));
    if (it == index_list_.end()) return false;
    const size_t j = it->second;
    if (j >= file_list_.size()) return true;
    if (j < prewarmed_until_.load(std::memory_order_acquire)) return state_list_[j] == kPrewarmedList;
    return cache_from_file_;
  }

  bool ModulesForKey(const PipelineKey& key, const SubmissionDraw& p, VkShaderModule& vs_out, VkShaderModule& ps_out) {
    VkShaderModule vs = (key.specialization & kSpecRectangle) ? ModuleRectangle(*p.vs) : ModuleFor(*p.vs);
    VkShaderModule ps = VK_NULL_HANDLE;
    if (key.ps && (key.specialization & kSpecTarget7e3)) {
      const uint32_t mask_7e3 =
          (key.specialization & kSpecMask7e3) >> kSpecMask7e3Displacement;
      ps = Module7e3(*p.ps, mask_7e3);
    } else if (key.ps && (key.specialization & kSpecAlphaOnly)) {
      ps = ModuleAlphaOnly(*p.ps);
    } else if (key.ps && (key.specialization & kSpecZEarly)) {
      ps = ModuleZEarly(*p.ps);
    } else if (key.ps) {
      ps = ModuleFor(*p.ps);
    }
    if (key.ps && ((key.specialization & kSpecRasterGridX) ||
                    (key.rasterization & me::native::kNativeMsaa2PhaseProbe))) {
      ps = ModuleGuestFragCoordXY(ps, key, p.vs, p.ps);
      if (!ps) {
        Reject(51, "PS not supported by guest FragCoord XY remapping");
        return false;
      }
    }
    if (key.specialization & kSpecDepthFloat24Quantize)
      ps = ModuleDepthQuantize(ps, bool(key.specialization & kSpecDepthFloat24Round), !key.ps);
    else if (key.ps && (key.specialization & kSpecDepthFloat24Half)) ps = ModuleDepthHalf(ps);
    if (vs == VK_NULL_HANDLE || ((key.ps || (key.specialization & kSpecDepthFloat24Quantize)) && ps == VK_NULL_HANDLE)) {
      Reject(51, "could not create a shader module");
      return false;
    }
    vs_out = vs;
    ps_out = ps;
    return true;
  }

  VkPipeline PipelineForKey(const PipelineKey& key, const VerticesEntry& entry,
                        const SubmissionDraw& p, bool* missing = nullptr) {
    if (last_valid_key_ && Equal(&last_key_, &key, sizeof(key))) {
      return last_pipeline_;
    }
    const uint64_t fingerprint = XXH3_64bits(&key, sizeof(key));
    CellPipeline& cell = cells_pipeline_[fingerprint & (kCellsPipeline - 1)];
    if (pipelines_direct_ && cell.pipeline != VK_NULL_HANDLE &&
        Equal(&cell.key, &key, sizeof(key))) {
      const uint64_t n = ++pipelines_direct_hits_;
      if (!(n <= kPipelinesToCheck || (n & 4095) == 0) ||
          CheckCellPipeline(fingerprint, key, cell.pipeline, n)) {
        last_key_ = key;
        last_pipeline_ = cell.pipeline;
        last_valid_key_ = true;
        return cell.pipeline;
      }
    }
    if (pipelines_direct_) {
      ++pipelines_direct_failures_;
    }
    if (const auto it = pipelines_.find(fingerprint); it != pipelines_.end()) {
      if (Equal(&it->second.first, &key, sizeof(key))) {
        last_key_ = key;
        last_pipeline_ = it->second.second;
        last_valid_key_ = true;
        if (pipelines_direct_) {
          cell.key = key;
          cell.pipeline = it->second.second;
        }
        return it->second.second;
      }
      Warn(50, "pipeline fingerprint collision");
      return VK_NULL_HANDLE;
    }
    if (missing) {
      *missing = true;
      return VK_NULL_HANDLE;
    }
    VkShaderModule vs = VK_NULL_HANDLE, ps = VK_NULL_HANDLE;
    if (!ModulesForKey(key, p, vs, ps)) return VK_NULL_HANDLE;
    uint32_t n_colors = 0;
    VkPipeline pipeline = VK_NULL_HANDLE;
    const auto creation_start = std::chrono::steady_clock::now();
    if (CreatePipelineVulkan(key, entry, vs, ps, pass_rp_, true, pipeline, n_colors) != VK_SUCCESS) {
      Reject(53, "could not create a pipeline");
      pipeline = VK_NULL_HANDLE;
    } else {
      ++pipelines_no_save_;
      ReportShaderStats(key, entry, vs, ps, p.vs, p.ps);
    }
    const uint64_t ns_creation = uint64_t(std::chrono::duration_cast<std::chrono::nanoseconds>(
                                              std::chrono::steady_clock::now() - creation_start)
                                              .count());
    ns_pipelines_ += ns_creation;
    NotePipelineCreated(key, entry, p.vs, p.ps, pipeline != VK_NULL_HANDLE, ns_creation);
    pipelines_.emplace(fingerprint, std::make_pair(key, pipeline));
    ++pipelines_per_mode_[key.fill2 & 3];
    if (pipelines_direct_ && pipeline != VK_NULL_HANDLE) {
      cell.key = key;
      cell.pipeline = pipeline;
    }
    if (pipelines_.size() <= 64) {
      REXLOG_INFO("[native] C6: pipeline {} (VS n{} fingerprint {:016X} PS n{} fingerprint {:016X}, topology {}, {} colors, "
                  "depth {:08X}, blend {:08X}, specialization {})",
                  pipelines_.size(), p.vs->number, p.vs->fingerprint, key.ps ? int(p.ps->number) : -1,
                  key.ps ? p.ps->fingerprint : 0, key.topology, n_colors,
                  key.depth, key.blend[0], key.specialization);
    }
    return pipeline;
  }

  VkResult CreatePipelineVulkan(const PipelineKey& key, const VerticesEntry& entry, VkShaderModule vs,
                               VkShaderModule ps, VkRenderPass pass, bool warn, VkPipeline& pipeline,
                               uint32_t& n_colors_output, VkPipelineCreateFlags extra_flags = 0) {
    SpecUse use_vs, use_ps;
    if (SpecPerStage()) {
      use_vs = SpecUseVs(key);
      if (ps != VK_NULL_HANDLE) use_ps = SpecUsePs(ps);
      spec_stages_filtered_.fetch_add(uint64_t(use_vs.known) + uint64_t(use_ps.known), std::memory_order_relaxed);
      spec_stages_unknown_.fetch_add(uint64_t(!use_vs.known) + uint64_t(ps != VK_NULL_HANDLE && !use_ps.known),
                                     std::memory_order_relaxed);
    }
    uint32_t data_ps[3 + kBoolsMax];
    VkSpecializationMapEntry map_ps[3 + kBoolsMax];
    uint32_t n_ps = 0;
    uint32_t data_vs[4 + kBoolsMax];
    VkSpecializationMapEntry map_vs[4 + kBoolsMax];
    uint32_t n_vs = 0;
    const auto add = [](uint32_t* data, VkSpecializationMapEntry* map, uint32_t& n, uint32_t id, uint32_t value) {
      data[n] = value;
      map[n] = {id, n * uint32_t(sizeof(uint32_t)), sizeof(uint32_t)};
      ++n;
    };
    if (!use_ps.known || use_ps.has0)
      add(data_ps, map_ps, n_ps, 0, use_ps.known ? key.specialization & use_ps.bits0 : key.specialization);
    if (!use_ps.known || use_ps.has61) add(data_ps, map_ps, n_ps, 61, ~key.no_signs);
    if (!use_ps.known || use_ps.has2) add(data_ps, map_ps, n_ps, 2, key.spec2 & kSpec2ShaderBits);
    if (!use_vs.known || use_vs.has0)
      add(data_vs, map_vs, n_vs, 0, use_vs.known ? key.specialization & use_vs.bits0 : key.specialization);
    if (!use_vs.known || use_vs.has60)
      add(data_vs, map_vs, n_vs, 60, ps == VK_NULL_HANDLE && VsPrunedOutputs() ? 0u : InputsMaskPS(ps));
    if (!use_vs.known || use_vs.has61) add(data_vs, map_vs, n_vs, 61, ~key.no_signs);
    if (!use_vs.known || use_vs.has2) add(data_vs, map_vs, n_vs, 2, key.spec2 & kSpec2ShaderBits);
    if (key.bools & kBoolsSpecialized) {
      const BoolsPair bp = BoolsForKey(key);
      if (bp.n == 0 || bp.n > kBoolsMax) return VK_ERROR_INITIALIZATION_FAILED;
      for (uint32_t i = 0; i < bp.n; ++i) {
        const uint32_t value = (key.bools >> i) & 1u;
        if (!use_ps.known || use_ps.bools[bp.list[i]]) add(data_ps, map_ps, n_ps, kBoolSpecBase + bp.list[i], value);
        if (!use_vs.known || use_vs.bools[bp.list[i]]) add(data_vs, map_vs, n_vs, kBoolSpecBase + bp.list[i], value);
      }
    }
    const VkSpecializationInfo specialization{n_ps, map_ps, n_ps * sizeof(uint32_t), data_ps};
    const VkSpecializationInfo specialization_vs{n_vs, map_vs, n_vs * sizeof(uint32_t), data_vs};
    VkPipelineShaderStageCreateInfo stages[2]{};
    for (auto& stage : stages) {
      stage.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
      stage.pName = "main";
      stage.pSpecializationInfo = &specialization;
    }
    stages[0].pSpecializationInfo = &specialization_vs;
    stages[0].stage = VK_SHADER_STAGE_VERTEX_BIT;
    stages[0].module = vs;
    stages[1].stage = VK_SHADER_STAGE_FRAGMENT_BIT;
    stages[1].module = ps;

    std::vector<VkVertexInputBindingDescription> bindings;
    for (uint32_t i = 0; i < entry.bindings.size(); ++i) {
      bindings.push_back({i, entry.bindings[i].stride, VK_VERTEX_INPUT_RATE_VERTEX});
    }
    std::vector<VkVertexInputAttributeDescription> attributes;
    for (const AttributeVertices& a : entry.attributes) {
      attributes.push_back({a.location, a.binding, a.format, a.offset});
    }
    VkPipelineVertexInputStateCreateInfo vertices{};
    vertices.sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO;
    vertices.vertexBindingDescriptionCount = uint32_t(bindings.size());
    vertices.pVertexBindingDescriptions = bindings.data();
    vertices.vertexAttributeDescriptionCount = uint32_t(attributes.size());
    vertices.pVertexAttributeDescriptions = attributes.data();

    FixedPipelineState fixed;
    FillFixedState(key, fixed, warn);
    const VkPipelineInputAssemblyStateCreateInfo& assembly = fixed.assembly;
    const VkPipelineViewportStateCreateInfo& view = fixed.view;
    const VkPipelineRasterizationStateCreateInfo& rasterization = fixed.rasterization;
    const VkPipelineMultisampleStateCreateInfo& sampling = fixed.sampling;
    const VkPipelineDepthStencilStateCreateInfo& depth = fixed.depth;
    const VkPipelineColorBlendStateCreateInfo& blend = fixed.blend;
    const uint32_t n_colors = fixed.n_colors;

    VkDynamicState dynamic_offsets[24] = {
        VK_DYNAMIC_STATE_VIEWPORT,          VK_DYNAMIC_STATE_SCISSOR,
        VK_DYNAMIC_STATE_BLEND_CONSTANTS,   VK_DYNAMIC_STATE_STENCIL_COMPARE_MASK,
        VK_DYNAMIC_STATE_STENCIL_WRITE_MASK, VK_DYNAMIC_STATE_STENCIL_REFERENCE,
        VK_DYNAMIC_STATE_DEPTH_BIAS};
    uint32_t n_dynamic = 7;
    if (key.fill2 & kEds12) {
      for (const VkDynamicState state : kDynamicEds12) {
        dynamic_offsets[n_dynamic++] = state;
      }
    }
    if (key.fill2 & kEds3) {
      for (const VkDynamicState state : kDynamicEds3) {
        dynamic_offsets[n_dynamic++] = state;
      }
    }
    VkPipelineDynamicStateCreateInfo dynamic{};
    dynamic.sType = VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO;
    dynamic.dynamicStateCount = n_dynamic;
    dynamic.pDynamicStates = dynamic_offsets;

    VkGraphicsPipelineCreateInfo info{};
    info.sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO;
    info.stageCount = (key.ps || (key.specialization & kSpecDepthFloat24Quantize)) ? 2 : 1;
    info.pStages = stages;
    info.pVertexInputState = &vertices;
    info.pInputAssemblyState = &assembly;
    info.pViewportState = &view;
    info.pRasterizationState = &rasterization;
    info.pMultisampleState = &sampling;
    info.pDepthStencilState = &depth;
    info.pColorBlendState = &blend;
    info.pDynamicState = &dynamic;
    info.layout = layout_pipeline_;
    info.renderPass = pass;
    info.basePipelineIndex = -1;
    info.flags = extra_flags;
    VkPipelineRobustnessCreateInfoEXT robustness{VK_STRUCTURE_TYPE_PIPELINE_ROBUSTNESS_CREATE_INFO_EXT};
    if (robustness_supported_ && !(key.spec2 & kSpec2Robust)) {
      robustness.storageBuffers = VK_PIPELINE_ROBUSTNESS_BUFFER_BEHAVIOR_DISABLED_EXT;
      robustness.uniformBuffers = VK_PIPELINE_ROBUSTNESS_BUFFER_BEHAVIOR_DISABLED_EXT;
      robustness.vertexInputs = VK_PIPELINE_ROBUSTNESS_BUFFER_BEHAVIOR_DEVICE_DEFAULT_EXT;
      robustness.images = VK_PIPELINE_ROBUSTNESS_IMAGE_BEHAVIOR_DISABLED_EXT;
      info.pNext = &robustness;
    }
    n_colors_output = n_colors;
    pipeline = VK_NULL_HANDLE;
    return dfn_.vkCreateGraphicsPipelines(device_, extra_flags ? VK_NULL_HANDLE : cache_pipelines_, 1, &info,
                                          nullptr, &pipeline);
  }

  void ReportShaderStats(const PipelineKey& key, const VerticesEntry& entry, VkShaderModule vs, VkShaderModule ps,
                         const ShaderEntry* vs_entry, const ShaderEntry* ps_entry) {
    if (stats_shaders_state_ == 2) return;
    if (stats_shaders_state_ == 0) {
      const std::string list = REXCVAR_GET(banjo_diag_shader_stats);
      const std::string list_asm = REXCVAR_GET(banjo_diag_shader_asm);
      stats_shaders_state_ = 2;
      if (list.empty() && list_asm.empty()) return;
      if (!vulkan_device_->properties().pipelineExecutableInfo) {
        REXLOG_WARN("[native] shader statistics (banjo_diag_shader_stats): the device has no "
                    "VK_KHR_pipeline_executable_properties (set vulkan_pipeline_executable_info = true)");
        return;
      }
      const auto& ifn = vulkan_device_->vulkan_instance()->functions();
      get_executables_ = reinterpret_cast<PFN_vkGetPipelineExecutablePropertiesKHR>(
          ifn.vkGetDeviceProcAddr(device_, "vkGetPipelineExecutablePropertiesKHR"));
      get_statistics_ = reinterpret_cast<PFN_vkGetPipelineExecutableStatisticsKHR>(
          ifn.vkGetDeviceProcAddr(device_, "vkGetPipelineExecutableStatisticsKHR"));
      if (!get_executables_ || !get_statistics_) {
        REXLOG_WARN("[native] shader statistics (banjo_diag_shader_stats): the driver does not export the functions");
        return;
      }
      get_representations_ = reinterpret_cast<PFN_vkGetPipelineExecutableInternalRepresentationsKHR>(
          ifn.vkGetDeviceProcAddr(device_, "vkGetPipelineExecutableInternalRepresentationsKHR"));
      const auto parse = [](const std::string& text, std::unordered_set<uint32_t>& into) {
        size_t at = 0;
        while (at < text.size()) {
          const size_t comma = text.find(',', at);
          std::string item = text.substr(at, comma == std::string::npos ? std::string::npos : comma - at);
          while (!item.empty() && item.front() == ' ') item.erase(item.begin());
          const bool vertex = !item.empty() && (item.front() == 'v' || item.front() == 'V');
          if (vertex) item.erase(item.begin());
          if (!item.empty())
            into.insert((vertex ? 0x80000000u : 0u) | uint32_t(std::strtoul(item.c_str(), nullptr, 10)));
          if (comma == std::string::npos) break;
          at = comma + 1;
        }
      };
      stats_shaders_all_ = list == "all";
      if (!stats_shaders_all_) parse(list, stats_shaders_wanted_);
      stats_asm_all_ = list_asm == "all";
      if (!stats_asm_all_) parse(list_asm, stats_asm_wanted_);
      if (!list_asm.empty() && !get_representations_) {
        REXLOG_WARN("[native] shader statistics (banjo_diag_shader_asm): the driver does not export "
                    "vkGetPipelineExecutableInternalRepresentationsKHR; statistics only");
        stats_asm_all_ = false;
        stats_asm_wanted_.clear();
      }
      stats_shaders_state_ = 1;
      REXLOG_INFO("[native] shader statistics (banjo_diag_shader_stats): on for {}{}",
                  stats_shaders_all_ ? std::string("every shader") : (list.empty() ? std::string("none") : list),
                  list_asm.empty() ? std::string()
                                   : fmt::format("; internal representations (banjo_diag_shader_asm) for {}, "
                                                 "written to shader_asm/", list_asm));
    }
    const bool has_ps = key.ps && ps_entry;
    const uint32_t number = has_ps ? ps_entry->number : vs_entry->number;
    const uint32_t which = has_ps ? number : (0x80000000u | number);
    const uint32_t id = which | ((key.bools & kBoolsSpecialized) ? 0x40000000u : 0u);
    const bool capture_asm = stats_asm_all_ || stats_asm_wanted_.count(which);
    if (!capture_asm && !stats_shaders_all_ && (!has_ps || !stats_shaders_wanted_.count(which))) return;
    if (!stats_shaders_done_.insert(id).second) return;
    StatsJob job;
    job.key = key;
    job.entry = entry;
    job.vs = vs;
    job.ps = ps;
    job.pass = pass_rp_;
    job.has_ps = has_ps;
    job.number = number;
    job.vs_number = has_ps ? int(vs_entry->number) : -1;
    job.capture_asm = capture_asm;
    {
      std::lock_guard<std::mutex> lock(stats_mutex_);
      if (stats_jobs_.size() >= 1024) return;
      if (capture_asm)
        stats_jobs_.push_front(std::move(job));
      else
        stats_jobs_.push_back(std::move(job));
    }
    if (!stats_thread_.joinable()) stats_thread_ = std::thread([this] { StatsLoop(); });
    stats_cv_.notify_one();
  }
  struct StatsJob {
    PipelineKey key;
    VerticesEntry entry;
    VkShaderModule vs = VK_NULL_HANDLE, ps = VK_NULL_HANDLE;
    VkRenderPass pass = VK_NULL_HANDLE;
    bool has_ps = false;
    bool capture_asm = false;
    uint32_t number = 0;
    int vs_number = -1;
  };
  void StatsLoop() {
    BackgroundCompileThread("MASSEFFECT shader statistics");
    for (;;) {
      StatsJob job;
      {
        std::unique_lock<std::mutex> lock(stats_mutex_);
        stats_cv_.wait(lock, [this] { return stats_stop_ || !stats_jobs_.empty(); });
        if (stats_stop_) return;
        while (prewarm_busy_.load(std::memory_order_acquire) && !stats_stop_)
          stats_cv_.wait_for(lock, std::chrono::milliseconds(500));
        if (stats_stop_) return;
        job = std::move(stats_jobs_.front());
        stats_jobs_.pop_front();
      }
      const auto t0 = std::chrono::steady_clock::now();
      RunShaderStats(job);
      const auto spent = std::chrono::steady_clock::now() - t0;
      std::unique_lock<std::mutex> lock(stats_mutex_);
      stats_cv_.wait_for(lock, spent * 3, [this] { return stats_stop_; });
    }
  }
  static void BackgroundCompileThread(const char* name, bool set_priority = true) {
    rex::thread::set_current_thread_name(name);
    if (set_priority)
      for (const int32_t candidate : {0x3F, 0x3E, 0x3D, 0x3C, 0x3B})
        if (RexSwitchSetCurrentThreadPriorityOk(int(candidate))) break;
    static const int32_t core = REXCVAR_GET(banjo_background_compile_core);
    if (core >= 0) (void)RexSwitchPinCurrentThreadToCore(int(core));
  }
  std::atomic<bool> prewarm_busy_{false};
  void StopStats() {
    {
      std::lock_guard<std::mutex> lock(stats_mutex_);
      stats_stop_ = true;
    }
    stats_cv_.notify_all();
    if (stats_thread_.joinable()) stats_thread_.join();
  }
  std::mutex stats_mutex_;
  std::condition_variable stats_cv_;
  std::deque<StatsJob> stats_jobs_;
  bool stats_stop_ = false;
  std::thread stats_thread_;
  void RunShaderStats(const StatsJob& job) {
    const PipelineKey& key = job.key;
    const bool has_ps = job.has_ps;
    const uint32_t number = job.number;
    const auto t0 = std::chrono::steady_clock::now();
    VkPipeline copy = VK_NULL_HANDLE;
    uint32_t n_colors = 0;
    VkPipelineCreateFlags flags = VK_PIPELINE_CREATE_CAPTURE_STATISTICS_BIT_KHR;
    if (job.capture_asm) flags |= VK_PIPELINE_CREATE_CAPTURE_INTERNAL_REPRESENTATIONS_BIT_KHR;
    if (CreatePipelineVulkan(key, job.entry, job.vs, job.ps, job.pass, false, copy, n_colors, flags) != VK_SUCCESS ||
        copy == VK_NULL_HANDLE) {
      REXLOG_WARN("[native] shader statistics: could not compile the statistics copy of {} n{}",
                  has_ps ? "PS" : "VS", number);
      return;
    }
    const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
    VkPipelineInfoKHR info{VK_STRUCTURE_TYPE_PIPELINE_INFO_KHR};
    info.pipeline = copy;
    uint32_t n = 0;
    get_executables_(device_, &info, &n, nullptr);
    std::vector<VkPipelineExecutablePropertiesKHR> executables(n);
    for (auto& e : executables) e.sType = VK_STRUCTURE_TYPE_PIPELINE_EXECUTABLE_PROPERTIES_KHR;
    if (n) get_executables_(device_, &info, &n, executables.data());
    std::string text;
    for (uint32_t i = 0; i < n; ++i) {
      VkPipelineExecutableInfoKHR which{VK_STRUCTURE_TYPE_PIPELINE_EXECUTABLE_INFO_KHR};
      which.pipeline = copy;
      which.executableIndex = i;
      uint32_t n_stats = 0;
      get_statistics_(device_, &which, &n_stats, nullptr);
      std::vector<VkPipelineExecutableStatisticKHR> stats(n_stats);
      for (auto& st : stats) st.sType = VK_STRUCTURE_TYPE_PIPELINE_EXECUTABLE_STATISTIC_KHR;
      if (n_stats) get_statistics_(device_, &which, &n_stats, stats.data());
      text += fmt::format(" | {}:", executables[i].name);
      for (const VkPipelineExecutableStatisticKHR& st : stats) {
        switch (st.format) {
          case VK_PIPELINE_EXECUTABLE_STATISTIC_FORMAT_BOOL32_KHR:
            text += fmt::format(" {} {},", st.name, st.value.b32 ? "yes" : "no");
            break;
          case VK_PIPELINE_EXECUTABLE_STATISTIC_FORMAT_INT64_KHR:
            text += fmt::format(" {} {},", st.name, st.value.i64);
            break;
          case VK_PIPELINE_EXECUTABLE_STATISTIC_FORMAT_UINT64_KHR:
            text += fmt::format(" {} {},", st.name, st.value.u64);
            break;
          case VK_PIPELINE_EXECUTABLE_STATISTIC_FORMAT_FLOAT64_KHR:
            text += fmt::format(" {} {:.2f},", st.name, st.value.f64);
            break;
          default:
            break;
        }
      }
      if (!text.empty() && text.back() == ',') text.pop_back();
    }
    std::string written;
    if (job.capture_asm && n) written = WriteShaderAsm(job, copy, executables, text);
    dfn_.vkDestroyPipeline(device_, copy, nullptr);
    REXLOG_INFO("[native] shader statistics (banjo_diag_shader_stats) {} n{} with {} n{} (specialization {:08X}, "
                "fetch constants with sign code {:08X}, bools {:08X}, statistics copy compiled in {:.1f} ms){}{}",
                has_ps ? "PS" : "VS", number, has_ps ? "VS" : "no PS,", job.vs_number,
                key.specialization, ~key.no_signs, key.bools, ms, text, written);
  }
  std::string WriteShaderAsm(const StatsJob& job, VkPipeline copy,
                             const std::vector<VkPipelineExecutablePropertiesKHR>& executables,
                             const std::string& statistics) {
    std::string body = fmt::format("{} n{} with VS n{}, specialization {:08X}, fetch constants with sign code {:08X}, "
                                   "bools {:08X}\nstatistics:{}\n",
                                   job.has_ps ? "PS" : "VS", job.number, job.vs_number, job.key.specialization,
                                   ~job.key.no_signs, job.key.bools, statistics);
    size_t parts = 0;
    for (uint32_t i = 0; i < uint32_t(executables.size()); ++i) {
      VkPipelineExecutableInfoKHR which{VK_STRUCTURE_TYPE_PIPELINE_EXECUTABLE_INFO_KHR};
      which.pipeline = copy;
      which.executableIndex = i;
      uint32_t n_reps = 0;
      if (get_representations_(device_, &which, &n_reps, nullptr) != VK_SUCCESS || !n_reps) continue;
      std::vector<VkPipelineExecutableInternalRepresentationKHR> reps(n_reps);
      for (auto& r : reps) r.sType = VK_STRUCTURE_TYPE_PIPELINE_EXECUTABLE_INTERNAL_REPRESENTATION_KHR;
      if (get_representations_(device_, &which, &n_reps, reps.data()) < VK_SUCCESS) continue;
      std::vector<std::vector<char>> data(n_reps);
      for (uint32_t r = 0; r < n_reps; ++r) {
        data[r].resize(reps[r].dataSize + 1, 0);
        reps[r].pData = reps[r].dataSize ? data[r].data() : nullptr;
      }
      if (get_representations_(device_, &which, &n_reps, reps.data()) < VK_SUCCESS) continue;
      for (uint32_t r = 0; r < n_reps; ++r) {
        body += fmt::format("\n===== {} / {} ({}) =====\n", executables[i].name, reps[r].name, reps[r].description);
        if (reps[r].isText && reps[r].dataSize)
          body.append(data[r].data(), strnlen(data[r].data(), reps[r].dataSize));
        else
          body += fmt::format("({} bytes of binary data)\n", reps[r].dataSize);
        ++parts;
      }
    }
    if (!parts) return "; no internal representations from the driver";
    std::error_code error;
    const std::filesystem::path folder = rex::filesystem::GetExecutableFolder() / "shader_asm";
    std::filesystem::create_directories(folder, error);
    const std::string name = fmt::format("{}{}_vs{}_s{:08X}_b{:08X}.txt", job.has_ps ? "ps" : "vs", job.number,
                                         job.vs_number, job.key.specialization, job.key.bools);
    std::ofstream file(folder / name, std::ios::binary | std::ios::trunc);
    if (!file || !file.write(body.data(), std::streamsize(body.size())))
      return fmt::format("; could not write shader_asm/{}", name);
    return fmt::format("; {} internal representations ({} KB) in shader_asm/{}", parts, (body.size() + 1023) / 1024,
                       name);
  }
  uint8_t stats_shaders_state_ = 0;
  bool stats_shaders_all_ = false, stats_asm_all_ = false;
  std::unordered_set<uint32_t> stats_shaders_wanted_, stats_asm_wanted_, stats_shaders_done_;
  PFN_vkGetPipelineExecutablePropertiesKHR get_executables_ = nullptr;
  PFN_vkGetPipelineExecutableStatisticsKHR get_statistics_ = nullptr;
  PFN_vkGetPipelineExecutableInternalRepresentationsKHR get_representations_ = nullptr;

  enum : uint8_t { kPendingList = 0, kPrewarmedList = 1, kListNoShader = 2, kFailedList = 3,
                   kOtherListMode = 4, kTwinList = 5 };
  static constexpr uint64_t kNsCompiled = 5000000;
  static constexpr uint64_t kNsSlow = 20000000;

  void LoadPipelinesList() {
    const std::filesystem::path path = PathFilePipelines();
    std::vector<uint8_t> data = std::move(read_list_);
    read_list_ = {};
    if (data.size() < kHeaderList ||
        data.size() > kHeaderList + kMaxRegistersList * sizeof(RegisterPipeline)) {
      data.clear();
    }
    const char* reason = nullptr;
    uint32_t header[4] = {};
    bool list_v2 = false;
    if (data.empty()) {
      reason = "no list: starting fresh in this session";
    } else {
      std::memcpy(header, data.data(), sizeof(header));
      list_v2 = header[0] == kMagicPipelinesList && header[1] == 2 && header[2] == kRecordListV2 &&
                data.size() == kHeaderList + size_t(header[3]) * kRecordListV2;
      if (!list_v2 && (header[0] != kMagicPipelinesList || header[1] != kVersionPipelinesList ||
                       header[2] != sizeof(RegisterPipeline) ||
                       data.size() != kHeaderList + size_t(header[3]) * sizeof(RegisterPipeline))) {
        reason = "list from another version or damaged: starting from scratch";
      }
    }
    if (!reason) {
      file_list_.reserve(header[3]);
      const size_t record = list_v2 ? kRecordListV2 : sizeof(RegisterPipeline);
      for (uint32_t i = 0; i < header[3]; ++i) {
        RegisterPipeline r;
        const uint8_t* const source = data.data() + kHeaderList + size_t(i) * record;
        if (list_v2) {
          std::memcpy(&r, source, kKeyListV2);
          std::memcpy(reinterpret_cast<uint8_t*>(&r) + sizeof(PipelineKey), source + kKeyListV2,
                      kRecordListV2 - kKeyListV2);
        } else {
          std::memcpy(&r, source, sizeof(r));
        }
        if (r.n_attributes > RegisterPipeline::kMaxAttributes || r.n_bindings > RegisterPipeline::kMaxBindings) {
          continue;
        }
        if (index_list_.emplace(XXH3_64bits(&r.key, sizeof(r.key)), file_list_.size()).second) {
          file_list_.push_back(r);
        }
      }
      written_list_ = std::move(data);
    }
    state_list_.assign(file_list_.size(), kPendingList);
    REXLOG_INFO("[native] C6 prewarm: {} pipelines in the list from {}{}{}", file_list_.size(),
                path.string(), reason ? ": " : "", reason ? reason : "");
  }

  std::vector<uint8_t> SerializePipelinesList() const {
    const size_t until = prewarmed_until_.load(std::memory_order_acquire);
    std::vector<const RegisterPipeline*> registers;
    registers.reserve(file_list_.size() + session_list_.size());
    for (size_t i = 0; i < file_list_.size(); ++i) {
      if (i < until && state_list_[i] == kListNoShader) {
        continue;
      }
      registers.push_back(&file_list_[i]);
    }
    for (const RegisterPipeline& r : session_list_) {
      registers.push_back(&r);
    }
    if (registers.size() > kMaxRegistersList) {
      registers.erase(registers.begin(), registers.begin() + std::ptrdiff_t(registers.size() - kMaxRegistersList));
    }
    std::vector<uint8_t> data(kHeaderList + registers.size() * sizeof(RegisterPipeline));
    const uint32_t header[4] = {kMagicPipelinesList, kVersionPipelinesList, uint32_t(sizeof(RegisterPipeline)),
                                  uint32_t(registers.size())};
    std::memcpy(data.data(), header, sizeof(header));
    for (size_t i = 0; i < registers.size(); ++i) {
      std::memcpy(data.data() + kHeaderList + i * sizeof(RegisterPipeline), registers[i], sizeof(RegisterPipeline));
    }
    return data;
  }

  void NotePipelineCreated(const PipelineKey& key, const VerticesEntry& entry, const ShaderEntry* vs_entry,
                           const ShaderEntry* ps_entry, bool created, uint64_t ns) {
    const uint64_t fingerprint = XXH3_64bits(&key, sizeof(key));
    if (const auto it = index_list_.find(fingerprint); it != index_list_.end()) {
      const size_t j = it->second;
      if (j < file_list_.size() && j < prewarmed_until_.load(std::memory_order_acquire) &&
          state_list_[j] == kPrewarmedList) {
        ++prewarmed_ring_;
        ns_prewarmed_ring_ += ns;
        if (ns >= kNsSlow) {
          ++prewarmed_slow_ring_;
        }
      } else {
        ++ring_of_list_;
        ns_ring_of_list_ += ns;
      }
      return;
    }
    ++new_ring_;
    ns_new_ring_ += ns;
    if (!created || !vs_entry || !vs_entry->shader || (key.ps && (!ps_entry || !ps_entry->shader)) ||
        entry.attributes.size() > RegisterPipeline::kMaxAttributes ||
        entry.bindings.size() > RegisterPipeline::kMaxBindings ||
        file_list_.size() + session_list_.size() >= kMaxRegistersList) {
      return;
    }
    RegisterPipeline r;
    r.key = key;
    r.vs_fingerprint = vs_entry->shader->fingerprint;
    r.ps_fingerprint = key.ps ? ps_entry->shader->fingerprint : 0;
    r.n_attributes = uint32_t(entry.attributes.size());
    for (uint32_t k = 0; k < r.n_attributes; ++k) {
      const AttributeVertices& a = entry.attributes[k];
      r.attributes[k] = {a.location, a.binding, uint32_t(a.format), a.offset};
    }
    r.n_bindings = uint32_t(entry.bindings.size());
    for (uint32_t k = 0; k < r.n_bindings; ++k) {
      r.strides[k] = entry.bindings[k].stride;
    }
    index_list_.emplace(fingerprint, SIZE_MAX);
    session_list_.push_back(r);
    ++list_no_save_;
    ++ring_to_list_;
  }

  void TryPreloadShaders() {
    if (decided_preload_) {
      return;
    }
    if (!REXCVAR_GET(masseffect_shaders_preload)) {
      decided_preload_ = true;
      return;
    }
    const ShadersNative* library = ActiveLibrary();
    if (!library || !library->loaded()) {
      return;
    }
    decided_preload_ = true;
    if (!library->is_indexed() || file_list_.empty()) {
      return;
    }
    std::vector<uint64_t> fingerprints;
    fingerprints.reserve(file_list_.size() * 2);
    for (const RegisterPipeline& r : file_list_) {
      for (const auto [fingerprint, number] : {std::pair{r.vs_fingerprint, r.key.vs}, std::pair{r.ps_fingerprint, r.key.ps}}) {
        if (fingerprint) {
          fingerprints.push_back(fingerprint);
        } else if (number) {
          if (const ShaderEntry* e = library->PerNumber(number - 1); e && e->shader) {
            fingerprints.push_back(e->shader->fingerprint);
          }
        }
      }
    }
    std::sort(fingerprints.begin(), fingerprints.end());
    fingerprints.erase(std::unique(fingerprints.begin(), fingerprints.end()), fingerprints.end());
    try {
      preload_thread_ = std::thread([this, library, fingerprints = std::move(fingerprints)] {
        BackgroundCompileThread("ME shader preload", false);
        for (const int32_t candidate : {0x3F, 0x3E, 0x3D, 0x3C, 0x3B}) {
          if (RexSwitchSetCurrentThreadPriorityOk(int(candidate))) {
            break;
          }
        }
        const auto start = std::chrono::steady_clock::now();
        const masseffect::native::StatsPreload r = library->PreloadSpirv(fingerprints, &preload_stop_);
        REXLOG_INFO("[native] U1 shader preload: {} entries read ({:.1f} MB of SPIR-V) and {} already resident out of "
                    "{} fingerprints from the pipeline list, in {} ms{}{}",
                    r.inputs, double(r.bytes) / (1024.0 * 1024.0), r.already_resident, fingerprints.size(),
                    std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - start)
                        .count(),
                    r.error ? "; read or verification ERROR, stopped" : "",
                    preload_stop_.load(std::memory_order_relaxed) ? "; stopped" : "");
      });
    } catch (const std::system_error& error) {
      REXLOG_WARN("[native] U1 shader preload: could not create the thread ({})", error.what());
    }
  }

  void StopPreloadShaders() {
    preload_stop_.store(true, std::memory_order_relaxed);
    if (preload_thread_.joinable()) {
      preload_thread_.join();
    }
  }

  void TryPrewarm() {
    TryPreloadShaders();
    if (prewarmed_decided_) {
      return;
    }
    if (file_list_.empty() || cache_pipelines_ == VK_NULL_HANDLE ||
        !banjo::EnhancementActive(banjo::EnhancementGroup::kNonCpu,
                                  REXCVAR_GET(masseffect_native_pipelines_prewarm))) {
      prewarmed_decided_ = true;
      if (!file_list_.empty()) {
        REXLOG_INFO("[native] C6 prewarm: not prewarming ({})",
                    cache_pipelines_ == VK_NULL_HANDLE ? "no pipeline cache"
                                                       : "masseffect_native_pipelines_prewarm or banjo_noncpu_enhancements off");
      }
      return;
    }
    const ShadersNative* library = ActiveLibrary();
    if (!library || !library->loaded() || layout_pipeline_ == VK_NULL_HANDLE) {
      return;
    }
    prewarmed_decided_ = true;
    prewarmed_library_ = library;
    prewarmed_eds_ = eds_mode_;
    prewarmed_start_ = std::chrono::steady_clock::now();
    const int threads = std::clamp(
        std::max(int(REXCVAR_GET(banjo_prewarm_threads)),
                 cache_from_file_ ? 1 : int(REXCVAR_GET(banjo_prewarm_threads_rebuild))), 1, 3);
    prewarmed_done_flags_.assign(file_list_.size(), 0);
    prewarmed_twin_.assign(file_list_.size(), 0);
    const auto non_cpu = [](bool key) { return banjo::EnhancementActive(banjo::EnhancementGroup::kNonCpu, key); };
    const bool ab_running = REXCVAR_GET(banjo_direct_state_ab_s) > 0;
    prewarm_bools_off_ = !non_cpu(REXCVAR_GET(banjo_gpu_bool_spec)) &&
                         !(ab_running && REXCVAR_GET(banjo_ab_target) == 31);
    prewarm_signs_off_ = !non_cpu(REXCVAR_GET(banjo_gpu_texture_signs_per_slot)) &&
                         !(ab_running && REXCVAR_GET(banjo_ab_target) == 27);
    if (non_cpu(REXCVAR_GET(banjo_gpu_bool_spec)) && non_cpu(REXCVAR_GET(banjo_gpu_bool_spec_direct)) &&
        !(REXCVAR_GET(banjo_direct_state_ab_s) > 0 && REXCVAR_GET(banjo_ab_target) == 31)) {
      std::unordered_set<uint64_t> generics;
      for (const RegisterPipeline& r : file_list_) {
        if (!(r.key.bools & kBoolsSpecialized)) continue;
        PipelineKey generic = r.key;
        generic.bools = 0;
        generics.insert(XXH3_64bits(&generic, sizeof(generic)));
      }
      for (size_t i = 0; i < file_list_.size(); ++i)
        if (!(file_list_[i].key.bools & kBoolsSpecialized) &&
            generics.count(XXH3_64bits(&file_list_[i].key, sizeof(PipelineKey))))
          prewarmed_twin_[i] = 1;
    }
    prewarmed_active_.store(threads, std::memory_order_relaxed);
    for (int t = 0; t < threads; ++t) {
      try {
        prewarmed_threads_.emplace_back([this, t] { PrewarmedLoop(t); });
      } catch (const std::system_error& error) {
        REXLOG_WARN("[native] C6 prewarm: could not create thread {} ({})", t, error.what());
        if (prewarmed_active_.fetch_sub(1, std::memory_order_acq_rel) == 1) {
          prewarmed_finished_.store(true, std::memory_order_release);
          prewarm_busy_.store(false, std::memory_order_release);
        }
      }
    }
    prewarm_busy_.store(!prewarmed_threads_.empty(), std::memory_order_release);
    REXLOG_INFO("[native] C6 prewarm: {} thread(s) created for {} pipelines from the list", prewarmed_threads_.size(),
                file_list_.size());
  }

  void PrewarmedLoop(int thread_index) {
    BackgroundCompileThread(thread_index ? "MASSEFFECT pipeline prewarm 2" : "MASSEFFECT pipeline prewarm", false);
    int32_t priority = -1;
    for (const int32_t candidate : {0x3F, 0x3E, 0x3D, 0x3C, 0x3B}) {
      if (RexSwitchSetCurrentThreadPriorityOk(int(candidate))) {
        priority = candidate;
        break;
      }
    }
    if (priority < 0) {
      REXLOG_WARN("[native] C6 prewarm: the system accepts no priority from 0x3B to 0x3F: not "
                  "prewarming");
      if (prewarmed_active_.fetch_sub(1, std::memory_order_acq_rel) == 1) {
        prewarmed_finished_.store(true, std::memory_order_release);
        prewarm_busy_.store(false, std::memory_order_release);
      }
      return;
    }
    prewarmed_priority_.store(priority, std::memory_order_relaxed);
    const ShadersNative& library = *prewarmed_library_;
    std::unordered_map<uint64_t, VkShaderModule> modules;
    std::unordered_map<uint64_t, VkRenderPass> passes;
    const auto create = [&](const uint32_t* spirv, size_t bytes, bool track = true) {
      VkShaderModuleCreateInfo info{};
      info.sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO;
      info.codeSize = bytes;
      info.pCode = spirv;
      VkShaderModule shader_module = VK_NULL_HANDLE;
      if (dfn_.vkCreateShaderModule(device_, &info, nullptr, &shader_module) != VK_SUCCESS) {
        shader_module = VK_NULL_HANDLE;
      }
      if (track) RegistrarModuleCode(shader_module, std::vector<uint32_t>(spirv, spirv + bytes / 4));
      return shader_module;
    };
    const auto normal = [&](const ShaderEntry& e) {
      auto it = modules.find(e.number);
      if (it == modules.end()) {
        it = modules.emplace(e.number, create(e.shader->Spirv().data(), e.shader->Spirv().size() * sizeof(uint32_t), false)).first;
        if (!e.vertices) RegistrarModuleCode(it->second, e.shader->Spirv(), true);
      }
      return it->second;
    };
    const auto pixel_no_half = [&](const PipelineKey& key, const ShaderEntry& e) {
      const uint32_t spec = key.specialization;
      const uint32_t variant = (spec & kSpecTarget7e3)      ? 5
                                : (spec & kSpecAlphaOnly)        ? 3
                                : (spec & kSpecZEarly)       ? 4
                                                                : 0;
      if (variant == 0) {
        return normal(e);
      }
      const uint32_t mask_7e3 =
          (spec & kSpecMask7e3) >> kSpecMask7e3Displacement;
      const uint32_t label_variant = variant | (variant == 5 ? mask_7e3 << 8 : 0);
      const uint64_t shader_module_key =
          (uint64_t(label_variant) << 32) | uint64_t(e.number);
      auto it = modules.find(shader_module_key);
      if (it == modules.end()) {
        VkShaderModule shader_module = VK_NULL_HANDLE;
        if (variant == 3) {
          uint32_t removed = 0;
          const std::vector<uint32_t> pruned = PruneWritesOfColor(e.shader->Spirv(), removed);
          if (!pruned.empty()) {
            shader_module = create(pruned.data(), pruned.size() * sizeof(uint32_t));
          }
        } else if (variant == 5) {
          const std::vector<uint32_t> limited = LimitOutputs7e3(e.shader->Spirv(), mask_7e3);
          if (!limited.empty()) {
            shader_module = create(limited.data(), limited.size() * sizeof(uint32_t));
          }
        } else {
          const char* reason = "";
          const std::vector<uint32_t> patched = WithEarlyTests(e.shader->Spirv(), reason);
          if (!patched.empty()) {
            shader_module = create(patched.data(), patched.size() * sizeof(uint32_t));
          }
        }
        it = modules.emplace(shader_module_key, shader_module).first;
      }
      if (it->second != VK_NULL_HANDLE) {
        return it->second;
      }
      return normal(e);
    };
    const auto pixel = [&](const PipelineKey& key, const ShaderEntry& e) {
      auto selected = pixel_no_half(key, e);
      if ((key.specialization & kSpecRasterGridX) ||
          (key.rasterization & me::native::kNativeMsaa2PhaseProbe)) {
        selected = ModuleGuestFragCoordXY(selected, key, nullptr, &e);
        if (!selected) return VkShaderModule(VK_NULL_HANDLE);
      }
      if (key.specialization & kSpecDepthFloat24Quantize)
        return ModuleDepthQuantize(selected, bool(key.specialization & kSpecDepthFloat24Round));
      return (key.specialization & kSpecDepthFloat24Half) ? ModuleDepthHalf(selected) : selected;
    };
    const size_t n = file_list_.size();
    const bool early_alpha_on =
        banjo::EnhancementActive(banjo::EnhancementGroup::kNonCpu, REXCVAR_GET(banjo_gpu_early_alpha));
    std::unordered_map<uint32_t, bool> early_alpha_ps;
    const bool vfetch_block_on =
        banjo::EnhancementActive(banjo::EnhancementGroup::kNonCpu, REXCVAR_GET(banjo_gpu_vfetch_block));
    const bool branchless_on =
        banjo::EnhancementActive(banjo::EnhancementGroup::kNonCpu, REXCVAR_GET(banjo_gpu_branchless_select));
    const bool pred_select_on =
        banjo::EnhancementActive(banjo::EnhancementGroup::kNonCpu, REXCVAR_GET(banjo_gpu_pred_select));
    const bool pred_select_ps_on =
        banjo::EnhancementActive(banjo::EnhancementGroup::kNonCpu, REXCVAR_GET(banjo_gpu_pred_select_ps));
    const auto on25 = [](bool key) { return banjo::EnhancementActive(banjo::EnhancementGroup::kNonCpu, key); };
    const bool round25_on[5] = {on25(REXCVAR_GET(banjo_gpu_clamp_cbuf)), on25(REXCVAR_GET(banjo_gpu_sign_mask_skip)),
                                on25(REXCVAR_GET(banjo_gpu_vs_outputs_unwritten)),
                                on25(REXCVAR_GET(banjo_gpu_bone_padding)), on25(REXCVAR_GET(banjo_gpu_robustness_off))};
    for (;;) {
      if (prewarmed_stop_.load(std::memory_order_relaxed)) {
        break;
      }
      const size_t i = prewarmed_next_.fetch_add(1, std::memory_order_relaxed);
      if (i >= n) {
        break;
      }
      const RegisterPipeline& r = file_list_[i];
      uint8_t state = kFailedList;
      const ShaderEntry* vs = r.vs_fingerprint ? library.PerFingerprint(r.vs_fingerprint)
                                            : (r.key.vs ? library.PerNumber(r.key.vs - 1) : nullptr);
      const ShaderEntry* ps = r.ps_fingerprint ? library.PerFingerprint(r.ps_fingerprint)
                                            : (r.key.ps ? library.PerNumber(r.key.ps - 1) : nullptr);
      if (!vs || !vs->vertices || !vs->shader || vs->shader->fingerprint != r.vs_fingerprint ||
          (r.key.ps && (!ps || ps->vertices || !ps->shader || ps->shader->fingerprint != r.ps_fingerprint))) {
        state = kListNoShader;
        prewarmed_no_shader_.fetch_add(1, std::memory_order_relaxed);
      } else if (r.key.fill2 != prewarmed_eds_) {
        state = kOtherListMode;
        prewarmed_other_mode_.fetch_add(1, std::memory_order_relaxed);
      } else if (prewarmed_twin_[i]) {
        state = kTwinList;
        prewarmed_twins_.fetch_add(1, std::memory_order_relaxed);
      } else {
        PipelineKey key = r.key;
        key.vs = vs->number + 1;
        key.ps = r.key.ps ? ps->number + 1 : 0;
        key.specialization &= ~(kSpecVfetchWordwise | kSpecShortCircuit | kSpecPredBranches | kSpecPredBranchesPs);
        if (prewarm_bools_off_) key.bools = 0;
        if (prewarm_signs_off_) key.no_signs = 0;
        if (!vfetch_block_on && !vs->indexed_constants.empty()) key.specialization |= kSpecVfetchWordwise;
        if (!branchless_on) key.specialization |= kSpecShortCircuit;
        if (!pred_select_on) key.specialization |= kSpecPredBranches;
        if (!pred_select_ps_on) key.specialization |= kSpecPredBranchesPs;
        key.spec2 = 0;
        if (!round25_on[0]) key.spec2 |= kSpec2ClampImmediate;
        if (!round25_on[1]) key.spec2 |= kSpec2SignMaskAlways;
        if (!round25_on[2]) key.spec2 |= kSpec2OutputsWriteZero;
        if (!round25_on[3] && !vs->indexed_constants.empty()) key.spec2 |= kSpec2BonesSelect;
        if (!(round25_on[4] && robustness_supported_)) key.spec2 |= kSpec2Robust;
        if (!REXCVAR_GET(banjo_gpu_literals_cbuf)) key.spec2 |= kSpec2LiteralsImmediate;
        if (key.ps) {
          const uint32_t function = (key.specialization >> kSpecFunctionAlphaDisplacement) & 0x7;
          auto it_ea = early_alpha_ps.find(ps->number);
          if (it_ea == early_alpha_ps.end())
            it_ea = early_alpha_ps.emplace(ps->number, SpirvTestsSpecBit(ps->shader->Spirv(), kSpecEarlyAlpha)).first;
          if (early_alpha_on && (key.specialization & 0x2) && function != 5 && function != 7 && it_ea->second)
            key.specialization |= kSpecEarlyAlpha;
          else
            key.specialization &= ~kSpecEarlyAlpha;
        }
        bool seen_key = false;
        if (prewarm_bools_off_ || prewarm_signs_off_) {
          std::lock_guard<std::mutex> lock(prewarmed_publish_mutex_);
          seen_key = !prewarmed_keys_.insert(XXH3_64bits(&key, sizeof(key))).second;
        }
        if (seen_key) {
          state = kTwinList;
          prewarmed_twins_.fetch_add(1, std::memory_order_relaxed);
        } else {
        VkShaderModule module_vs = VK_NULL_HANDLE;
        if (key.specialization & kSpecRectangle) {
          const uint64_t module_key = (uint64_t(6) << 32) | vs->number;
          auto it = modules.find(module_key);
          if (it == modules.end()) {
            const auto rectangle = me::native::ExpandRectangleShader(vs->shader->Spirv());
            const auto module = rectangle.words.empty() ? VK_NULL_HANDLE
                : create(rectangle.words.data(), rectangle.words.size()*sizeof(uint32_t), false);
            it = modules.emplace(module_key, module).first;
          }
          module_vs = it->second;
        } else module_vs = normal(*vs);
        const VkShaderModule module_ps = key.ps ? pixel(key, *ps) :
            (key.specialization & kSpecDepthFloat24Quantize) ?
                ModuleDepthQuantize(VK_NULL_HANDLE, bool(key.specialization & kSpecDepthFloat24Round), true) : VK_NULL_HANDLE;
        const uint64_t pass_key = XXH3_64bits(key.formats, sizeof(key.formats));
        auto it_pass = passes.find(pass_key);
        if (it_pass == passes.end()) {
          it_pass = passes.emplace(pass_key, CreatePass(key.formats, kLoadRead)).first;
        }
        VerticesEntry entry;
        for (uint32_t k = 0; k < r.n_attributes; ++k) {
          const AttributeRegister& a = r.attributes[k];
          entry.attributes.push_back({a.location, a.binding, VkFormat(a.format), a.offset});
        }
        for (uint32_t k = 0; k < r.n_bindings; ++k) {
          entry.bindings.push_back({0, r.strides[k]});
        }
        if (module_vs != VK_NULL_HANDLE &&
            (!(key.ps || (key.specialization & kSpecDepthFloat24Quantize)) || module_ps != VK_NULL_HANDLE) &&
            it_pass->second != VK_NULL_HANDLE) {
          VkPipeline pipeline = VK_NULL_HANDLE;
          uint32_t n_colors = 0;
          const auto t0 = std::chrono::steady_clock::now();
          const VkResult result =
              CreatePipelineVulkan(key, entry, module_vs, module_ps, it_pass->second, false, pipeline, n_colors);
          const uint64_t ns = uint64_t(
              std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - t0).count());
          if (result == VK_SUCCESS && pipeline != VK_NULL_HANDLE) {
            dfn_.vkDestroyPipeline(device_, pipeline, nullptr);
            state = kPrewarmedList;
            prewarmed_done_.fetch_add(1, std::memory_order_relaxed);
            if (ns >= kNsCompiled) {
              prewarmed_compiled_.fetch_add(1, std::memory_order_relaxed);
              prewarmed_ns_compiled_.fetch_add(ns, std::memory_order_relaxed);
            }
          } else {
            prewarmed_failed_.fetch_add(1, std::memory_order_relaxed);
          }
        } else {
          prewarmed_failed_.fetch_add(1, std::memory_order_relaxed);
        }
        }
      }
      state_list_[i] = state;
      {
        std::lock_guard<std::mutex> lock(prewarmed_publish_mutex_);
        prewarmed_done_flags_[i] = 1;
        size_t until = prewarmed_until_.load(std::memory_order_relaxed);
        while (until < n && prewarmed_done_flags_[until]) {
          ++until;
        }
        prewarmed_until_.store(until, std::memory_order_release);
      }
    }
    for (const auto& [key, shader_module] : modules) {
      if (shader_module != VK_NULL_HANDLE) {
        ForgetModuleCode(shader_module);
        dfn_.vkDestroyShaderModule(device_, shader_module, nullptr);
      }
    }
    for (const auto& [key, pass] : passes) {
      if (pass != VK_NULL_HANDLE) {
        dfn_.vkDestroyRenderPass(device_, pass, nullptr);
      }
    }
    if (prewarmed_active_.fetch_sub(1, std::memory_order_acq_rel) != 1) {
      return;
    }
    const uint32_t done = prewarmed_done_.load(std::memory_order_relaxed);
    const uint32_t compiled = prewarmed_compiled_.load(std::memory_order_relaxed);
    const uint64_t ns_compiled = prewarmed_ns_compiled_.load(std::memory_order_relaxed);
    const uint32_t no_shader = prewarmed_no_shader_.load(std::memory_order_relaxed);
    const uint32_t other_mode = prewarmed_other_mode_.load(std::memory_order_relaxed);
    const uint32_t twins = prewarmed_twins_.load(std::memory_order_relaxed);
    const uint32_t failed = prewarmed_failed_.load(std::memory_order_relaxed);
    const double seconds =
        std::chrono::duration<double>(std::chrono::steady_clock::now() - prewarmed_start_).count();
    REXLOG_INFO("[native] C6 prewarm: {} in {:.1f} s, priority {:#x}: {} of {} pipelines "
                "prewarmed, {} really compiled ({:.0f} ms, {:.1f} ms each; the rest was already in the cache), "
                "{} skipped because the library no longer has their shaders, {} from another dynamic-state mode, {} "
                "skipped as unused (generic twins with banjo_gpu_bool_spec_direct, or records that became a key "
                "already prewarmed with banjo_gpu_bool_spec / banjo_gpu_texture_signs_per_slot off) and {} failed; "
                "stages given only "
                "their own constants (banjo_gpu_spec_per_stage) {}, given every constant {}",
                prewarmed_stop_.load(std::memory_order_relaxed) ? "stopped" : "finished", seconds, priority,
                done, n, compiled, double(ns_compiled) / 1e6,
                compiled ? double(ns_compiled) / 1e6 / double(compiled) : 0.0, no_shader, other_mode, twins, failed,
                spec_stages_filtered_.load(std::memory_order_relaxed),
                spec_stages_unknown_.load(std::memory_order_relaxed));
    prewarmed_finished_.store(true, std::memory_order_release);
    prewarm_busy_.store(false, std::memory_order_release);
  }

  void PrewarmedReport(std::chrono::steady_clock::time_point now) {
    if (now - prewarmed_report_ < std::chrono::seconds(10)) {
      return;
    }
    prewarmed_report_ = now;
    if (!prewarmed_difference_ && prewarmed_ring_ >= 8 &&
        prewarmed_slow_ring_ * 2 >= prewarmed_ring_) {
      prewarmed_difference_ = true;
      prewarmed_stop_.store(true, std::memory_order_relaxed);
      REXLOG_ERROR("[native] C6 prewarm: MISMATCH: of {} pipelines the ring requested that were already "
                   "prewarmed, {} took as long as a compiled one (20 ms or more): what the thread prewarms is not what "
                   "the ring requests. The thread is stopped; nothing else changes",
                   prewarmed_ring_, prewarmed_slow_ring_);
    }
    const size_t until = prewarmed_until_.load(std::memory_order_acquire);
    const bool finished = prewarmed_finished_.load(std::memory_order_acquire);
    const uint64_t changes = uint64_t(until) + prewarmed_ring_ + ring_of_list_ + new_ring_ +
                             (finished ? 1 : 0) + (prewarmed_decided_ ? 1 : 0);
    if (changes == prewarmed_previous_changes_) {
      return;
    }
    prewarmed_previous_changes_ = changes;
    const auto media = [](uint64_t ns, uint64_t k) { return k ? double(ns) / double(k) / 1e6 : 0.0; };
    const uint32_t compiled = prewarmed_compiled_.load(std::memory_order_relaxed);
    MASSEFFECT_REPORT_RING(
        "[native] C6 pipeline prewarm: list of {}; thread {} (priority {:#x}): {} visited, {} "
        "prewarmed, {} really compiled ({:.0f} ms), {} without their shaders, {} of another mode, {} failed | the "
        "ring created {} from the list already prewarmed ({:.1f} ms average, {} slow), {} from the list not prewarmed "
        "({:.1f} ms average) and {} new ({:.1f} ms average; {} added to the list)",
        file_list_.size(),
        prewarmed_threads_.empty() ? (prewarmed_decided_ ? "not launched" : "waiting for the library")
        : finished                    ? (prewarmed_stop_.load(std::memory_order_relaxed) ? "stopped" : "finished")
                                       : "running",
        uint32_t(prewarmed_priority_.load(std::memory_order_relaxed)), until,
        prewarmed_done_.load(std::memory_order_relaxed), compiled,
        double(prewarmed_ns_compiled_.load(std::memory_order_relaxed)) / 1e6,
        prewarmed_no_shader_.load(std::memory_order_relaxed), prewarmed_other_mode_.load(std::memory_order_relaxed),
        prewarmed_failed_.load(std::memory_order_relaxed), prewarmed_ring_,
        media(ns_prewarmed_ring_, prewarmed_ring_), prewarmed_slow_ring_, ring_of_list_,
        media(ns_ring_of_list_, ring_of_list_), new_ring_, media(ns_new_ring_, new_ring_),
        ring_to_list_);
  }

  void StopPrewarmed() {
    prewarmed_stop_.store(true, std::memory_order_relaxed);
    for (std::thread& thread : prewarmed_threads_) {
      if (thread.joinable()) {
        thread.join();
      }
    }
  }

  void DestroyImage(ImageNative& image) {
    if (image.view != VK_NULL_HANDLE) dfn_.vkDestroyImageView(device_, image.view, nullptr);
    if (image.image != VK_NULL_HANDLE) dfn_.vkDestroyImage(device_, image.image, nullptr);
    if (image.pool_block != 0xFFFFFFFFu) pool_textures_.Release(image.pool_block);
    if (image.memory != VK_NULL_HANDLE) dfn_.vkFreeMemory(device_, image.memory, nullptr);
    image = ImageNative{};
  }

  struct Heap {
    uint32_t capacity = 0;
    uint32_t next = 1;
    std::vector<uint32_t> free;
  };

  const VulkanDevice* vulkan_device_;
  const VulkanDevice::Functions& dfn_;
  VkDevice device_;
  rex::memory::Memory* memory_;
  ContextTargets* context_;
  FnBufferAddress buffer_address_ = nullptr;
  PFN_vkCmdInsertDebugUtilsLabelEXT label_gpu_ = nullptr;

  VkBuffer upload_ = VK_NULL_HANDLE;
  VkDeviceMemory upload_memory_ = VK_NULL_HANDLE;
  uint32_t upload_type_ = UINT32_MAX;
  VkDeviceSize upload_real_size_ = 0;
  uint8_t* upload_data_ = nullptr;
  VkDeviceAddress upload_address_ = 0;
  VkDeviceSize used_upload_ = 0;
  bool coherent_upload_ = false;
  uint64_t epoch_upload_ = 0;
  uint64_t frame_ = 0;
  static constexpr uint32_t kLevelsToCheck = 200;
  static constexpr uint32_t kCheckAOfEach = 64;
  uint64_t seen_levels_ = 0;
  uint64_t seen_orders_ = 0;
  int tile_fast_ = -1;
  uint32_t checked_levels_ = 0;
  uint32_t checked_orders_ = 0;
  std::vector<uint8_t> check_tile_;
  static constexpr uint32_t kPostponementMax = 8;
  int32_t budget_fingerprints_ = -1;
  uint64_t frame_fingerprints_ = UINT64_MAX;
  uint64_t bytes_frame_fingerprint_ = 0;
  static constexpr uint64_t kSamplesToCheck = 3000;
  int32_t sampling_fingerprints_ = -1;
  uint64_t checked_samples_ = 0;
  uint64_t samples_with_the_two_ = 0;
  uint64_t samples_hits_ = 0;
  uint64_t distinct_samples_ = 0;
  uint64_t bytes_sample_ = 0;
  uint64_t bytes_saved_sample_ = 0;
  std::chrono::steady_clock::time_point report_sampling_{};
  const bool active_copies_ = REXCVAR_GET(masseffect_native_uploads_thread);
  std::array<WorkCopy, 8192> copies_{};
  std::atomic<size_t> written_copies_{0};
  std::atomic<size_t> done_copies_{0};
  bool copies_sleeping_ = false;
  bool copies_waiting_ = false;
  std::mutex copies_mutex_;
  std::condition_variable copies_cv_;
  std::condition_variable done_copies_cv_;
  bool copies_stop_ = false;
  std::thread copies_thread_;
  uint64_t copies_in_line_ = 0;
  uint64_t waits_copies_ = 0;
  uint64_t ns_waiting_copies_ = 0;
  std::atomic<size_t> copies_progress_{0};
  std::thread::id copies_producer_;
  bool copies_other_warned_thread_ = false;
  const bool copies_requested_help_ = REXCVAR_GET(masseffect_native_uploads_help);
  int32_t copies_phase_ = 0;
  bool copies_no_thread_ = false;
  std::atomic<size_t> taken_copies_{0};
  std::mutex copies_chunk_mutex_;
  std::array<std::atomic<uint32_t>, 8192> copies_marks_{};
  std::atomic<uint64_t> copies_thread_n_{0};
  std::atomic<uint64_t> copies_thread_bytes_{0};
  size_t verified_copies_ = 0;
  uint64_t checked_copies_ = 0;
  uint64_t copies_waits_looking_ = 0;
  uint64_t helped_copies_ = 0;
  uint64_t copies_bytes_helped_ = 0;
  uint64_t copies_ns_helping_ = 0;
  uint64_t copies_differences_ = 0;
  struct ReportCopiesFigures {
    uint64_t queued = 0, bytes_queued = 0, in_line = 0, bytes_in_line = 0;
    uint64_t helped = 0, bytes_helped = 0, ns_helping = 0, waits_with_help = 0;
    uint64_t waits = 0, no_take = 0, waits_chunk = 0, ns_chunk = 0, ns_chunk_worst = 0;
    uint64_t whole_waits = 0, ns_wait = 0, ns_wait_worst = 0, checked = 0;
  };
  ReportCopiesFigures copies_inf_{};
  std::chrono::steady_clock::time_point copies_report_{};
  uint64_t copies_thread_n_previous_ = 0;
  uint64_t copies_thread_bytes_previous_ = 0;
  struct BufferUpload {
    VkBuffer buffer = VK_NULL_HANDLE;
    VkDeviceMemory memory = VK_NULL_HANDLE;
    VkDeviceSize real_size = 0;
    uint8_t* data = nullptr;
    VkDeviceAddress address = 0;
  };
  std::array<BufferUpload, kSlotsOfWork> uploads_{};
  std::array<BufferUpload, kSlotsOfWork> shared_bufs_{};
  bool shared_separate_ = false;
  bool shared_coherent_ = true;
  uint32_t shared_type_ = 0;
  uint8_t* shared_data_ = nullptr;
  VkDeviceMemory shared_memory_ = VK_NULL_HANDLE;
  VkDeviceSize shared_real_size_ = 0;
  VkDeviceSize shared_used_ = 0;

  std::array<VkDescriptorSetLayout, 4> layouts_{};
  VkDescriptorPool pool_ = VK_NULL_HANDLE;
  std::array<VkDescriptorSet, 4> sets_{};
  VkPipelineLayout layout_pipeline_ = VK_NULL_HANDLE;
  bool use_ubo_ = false;
  VkDeviceSize alignment_ubo_ = 256;
  VkDescriptorSetLayout layout_ubo_ = VK_NULL_HANDLE;
  VkDescriptorPool pool_ubo_ = VK_NULL_HANDLE;
  std::array<VkDescriptorSet, kSlotsOfWork> sets_ubo_{};
  uint32_t slot_current_ = 0;
  bool ubo_bound_ = false;
  uint32_t slot_ubo_bound_ = UINT32_MAX;
  std::array<uint32_t, 3> offsets_ubo_bound_{};
  std::array<uint64_t, 8> set4_changes_{};
  uint64_t set4_first_ = 0;
  uint64_t set4_draws_ = 0;
  std::vector<uint8_t> repack_scratch_;
  std::array<uint8_t, kRegistersConstants * 4> shadow_constants_vs_{}, shadow_constants_ps_{};
  std::array<uint64_t, 2> deduped_constants_{};
  uint64_t dedupe_checked_ = 0;
  bool dedupe_failed_ = false;
  std::array<uint64_t, 3> reuploaded_vs_{};
  std::array<uint64_t, 3> reuploaded_ps_{};
  std::chrono::steady_clock::time_point set4_report_{};
  bool set4_request_ = true;
  bool set4_recorded_request_ = false;
  bool set4_warned_difference_ = false;
  uint64_t set4_nvk_previous_[9] = {};
  bool nvk_preload_app_ = false;
  bool nvk_recorded_draw_ = false;
  bool nvk_off_warned_[5] = {};
  std::chrono::steady_clock::time_point nvk_report_{};
  uint64_t nvk_previous_parts_[16][2] = {};
  uint64_t nvk_previous_counts_[13] = {};
  uint64_t nvk_previous_improvements_[5][4] = {};
  uint64_t sends_ = 0;
  uint64_t sends_ubo_ = 0;
  std::array<Heap, 4> heaps_{};
  std::array<ImageNative, 3> empty_{};
  VkSampler sampler_empty_ = VK_NULL_HANDLE;
  bool empty_prepared_ = false;

  std::unordered_map<const ShaderEntry*, VkShaderModule> modules_;
  struct ModuleCodeDepth {
    const std::vector<uint32_t>* borrowed = nullptr;
    std::vector<uint32_t> owned;
  };
  struct ModuleDepthHalfEntry {
    std::vector<uint32_t> original;
    VkShaderModule module = VK_NULL_HANDLE;
  };
  struct ModuleDepthQuantizeEntry {
    std::vector<uint32_t> original;
    bool rounded = false;
    VkShaderModule module = VK_NULL_HANDLE;
  };
  struct ModuleFragCoordXYEntry {
    std::vector<uint32_t> original;
    me::native::GuestFragCoordXYMode mode;
    VkShaderModule module = VK_NULL_HANDLE;
  };
  std::mutex modules_depth_mutex_;
  std::unordered_map<VkShaderModule, ModuleCodeDepth> codes_modules_depth_;
  std::unordered_map<uint64_t, std::vector<ModuleDepthHalfEntry>> modules_depth_half_;
  std::unordered_map<uint64_t, std::vector<ModuleDepthQuantizeEntry>> modules_depth_quantize_;
  std::unordered_map<uint64_t, std::vector<ModuleFragCoordXYEntry>> modules_fragcoord_xy_;
  std::unordered_map<const ShaderEntry*, me::native::RectangleShader> shaders_rectangle_;
  std::unordered_map<const ShaderEntry*, VkShaderModule> modules_rectangle_;
  std::unordered_set<uint32_t> recorded_rectangles_;
  std::unordered_set<uint32_t> rectangles_recorded_constants_;
  uint64_t me_bound_collisions_ = 0;
  uint32_t me_depth_rectangle_audits_ = 0;
  std::unordered_map<uint64_t, std::pair<PipelineKey, VkPipeline>> pipelines_;
  PipelineKey last_key_{};
  VkPipeline last_pipeline_ = VK_NULL_HANDLE;
  bool last_valid_key_ = false;
  struct CellPipeline {
    PipelineKey key{};
    VkPipeline pipeline = VK_NULL_HANDLE;
  };
  static constexpr size_t kCellsPipeline = 256;
  std::array<CellPipeline, kCellsPipeline> cells_pipeline_{};
  bool pipelines_direct_ = true;
  bool pipelines_direct_off_ = false;
  uint64_t pipelines_direct_hits_ = 0;
  uint64_t pipelines_direct_failures_ = 0;
  uint64_t pipelines_direct_checked_ = 0;
  uint64_t pipelines_direct_previous_hits_ = 0;
  uint64_t pipelines_direct_previous_failures_ = 0;
  std::chrono::steady_clock::time_point pipelines_direct_report_{};
  static constexpr uint64_t kPipelinesToCheck = 200000;
  enum : uint32_t {
    kChangeBindings = 0,
    kChangeAfterPass,
    kFirstChange,
    kIdenticalChange,
    kChangeShaders,
    kChangeEntry,
    kChangeFormats,
    kChangeSpecAlpha,
    kChangeSpecZEarly,
    kChangeSpecOther,
    kChangeNoEffect,
    kChangeNoEffectAfterPass,
    kChangeOnlyState,
    kChangeAfterStatePass,
    kChangeEds12,
    kChangeEds12AfterPass,
    kFieldTopology,
    kFieldClassTopology,
    kFieldBlend,
    kFieldMasks,
    kFieldZ,
    kFieldStencil,
    kFieldFace,
    kFieldReset,
    kFieldBias,
    kChangesN
  };
  std::array<uint64_t, kChangesN> changes_pipeline_{};
  PipelineKey bound_key_{};
  bool bound_valid_key_ = false;
  bool count_changes_pipeline_ = true;
  uint64_t changes_previous_draws_ = 0;
  uint64_t changes_previous_frames_ = 0;
  std::chrono::steady_clock::time_point changes_report_{};
  static constexpr uint64_t kCanonicalToCheck = 200000;
  bool canonical_key_ = true;
  bool canonical_off_key_ = false;
  bool canonical_valid_ = false;
  PipelineKey canonical_raw_{};
  PipelineKey canonical_result_{};
  uint64_t canonical_changed_ = 0;
  uint64_t canonical_checked_ = 0;
  uint64_t canonical_changed_previous_ = 0;
  uint64_t canonical_pipelines_previous_ = 0;
  std::chrono::steady_clock::time_point canonical_report_{};
  bool pipeline_between_passes_ = true;
  bool pipeline_between_recorded_passes_ = false;
  uint64_t passes_with_pipeline_ = 0;
  uint64_t between_passes_previous_passes_ = 0;
  uint64_t between_kept_previous_passes_ = 0;
  std::chrono::steady_clock::time_point between_passes_report_{};
  enum : uint32_t { kEds12 = 1, kEds3 = 2 };
  static constexpr VkDynamicState kDynamicEds12[10] = {
      VK_DYNAMIC_STATE_CULL_MODE,           VK_DYNAMIC_STATE_FRONT_FACE,
      VK_DYNAMIC_STATE_PRIMITIVE_TOPOLOGY,  VK_DYNAMIC_STATE_PRIMITIVE_RESTART_ENABLE,
      VK_DYNAMIC_STATE_DEPTH_BIAS_ENABLE,   VK_DYNAMIC_STATE_DEPTH_TEST_ENABLE,
      VK_DYNAMIC_STATE_DEPTH_WRITE_ENABLE,  VK_DYNAMIC_STATE_DEPTH_COMPARE_OP,
      VK_DYNAMIC_STATE_STENCIL_TEST_ENABLE, VK_DYNAMIC_STATE_STENCIL_OP};
  static constexpr uint64_t kEdsToCheck = 200000;
  enum : uint32_t {
    kEdsFace = 0,
    kEdsFront,
    kEdsTopology,
    kEdsReset,
    kEdsBias,
    kEdsTestZ,
    kEdsWritesZ,
    kEdsFunctionZ,
    kEdsStencil,
    kEdsStencilOps,
    kEdsActiveBlend,
    kEdsEquation,
    kEdsMask,
    kEdsAll,
    kEdsN
  };
  PFN_vkCmdSetCullMode set_face_ = nullptr;
  PFN_vkCmdSetFrontFace set_front_ = nullptr;
  PFN_vkCmdSetPrimitiveTopology set_topology_ = nullptr;
  PFN_vkCmdSetPrimitiveRestartEnable set_reset_ = nullptr;
  PFN_vkCmdSetDepthBiasEnable set_bias_ = nullptr;
  PFN_vkCmdSetDepthTestEnable set_test_z_ = nullptr;
  PFN_vkCmdSetDepthWriteEnable set_writes_z_ = nullptr;
  PFN_vkCmdSetDepthCompareOp set_function_z_ = nullptr;
  PFN_vkCmdSetStencilTestEnable set_stencil_ = nullptr;
  PFN_vkCmdSetStencilOp set_stencil_ops_ = nullptr;
  bool eds12_available_ = false;
  bool eds_off_ = false;
  bool eds_recorded_mode_ = false;
  uint32_t eds_mode_ = 0;
  bool eds_valid_ = false;
  EdsState eds_recorded_{};
  PipelineKey eds_key_{};
  uint64_t eds_draws_ = 0;
  uint64_t eds_repeated_ = 0;
  uint64_t eds_checkable_ = 0;
  uint64_t eds_checked_ = 0;
  uint64_t eds_previous_draws_ = 0;
  uint64_t eds_repeated_previous_ = 0;
  uint64_t eds_previous_frames_ = 0;
  std::array<uint64_t, kEdsN> eds_calls_{};
  std::array<uint64_t, 4> pipelines_per_mode_{};
  std::chrono::steady_clock::time_point eds_report_{};
  static constexpr VkDynamicState kDynamicEds3[3] = {VK_DYNAMIC_STATE_COLOR_BLEND_ENABLE_EXT,
                                                       VK_DYNAMIC_STATE_COLOR_BLEND_EQUATION_EXT,
                                                       VK_DYNAMIC_STATE_COLOR_WRITE_MASK_EXT};
  static constexpr VkBlendFactor kFactorsBlend[32] = {
      VK_BLEND_FACTOR_ZERO,
      VK_BLEND_FACTOR_ONE,
      VK_BLEND_FACTOR_ZERO,
      VK_BLEND_FACTOR_ZERO,
      VK_BLEND_FACTOR_SRC_COLOR,
      VK_BLEND_FACTOR_ONE_MINUS_SRC_COLOR,
      VK_BLEND_FACTOR_SRC_ALPHA,
      VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA,
      VK_BLEND_FACTOR_DST_COLOR,
      VK_BLEND_FACTOR_ONE_MINUS_DST_COLOR,
      VK_BLEND_FACTOR_DST_ALPHA,
      VK_BLEND_FACTOR_ONE_MINUS_DST_ALPHA,
      VK_BLEND_FACTOR_CONSTANT_COLOR,
      VK_BLEND_FACTOR_ONE_MINUS_CONSTANT_COLOR,
      VK_BLEND_FACTOR_CONSTANT_ALPHA,
      VK_BLEND_FACTOR_ONE_MINUS_CONSTANT_ALPHA,
      VK_BLEND_FACTOR_SRC_ALPHA_SATURATE,
  };
  PFN_vkCmdSetColorBlendEnableEXT set_active_blend_ = nullptr;
  PFN_vkCmdSetColorBlendEquationEXT set_equation_ = nullptr;
  PFN_vkCmdSetColorWriteMaskEXT set_mask_ = nullptr;
  bool eds3_available_ = false;
  std::unordered_map<uint64_t, VkRenderPass> passes_;
  std::unordered_map<uint64_t, VkFramebuffer> framebuffers_;
  std::unordered_map<uint64_t, std::array<VkImageView, 5>> framebuffers_views_;
  std::vector<VkFramebuffer> fb_retired_;
  bool fb_retire_ = false;
  uint64_t fb_forgotten_views_ = 0;
  uint64_t fb_forgotten_ = 0;
  std::unordered_map<uint64_t, Texture> textures_;
  std::unordered_multimap<uint64_t, uint64_t> live_per_content_;
  uint64_t distinct_contents_ = 0;
  int32_t diag_reuse_ = -1;
  uint64_t reuse_new_ = 0;
  uint64_t reuse_match_ = 0;
  uint64_t reuse_cold_ = 0;
  uint64_t reuse_no_look_ = 0;
  uint64_t reuse_bytes_new_ = 0;
  uint64_t reuse_bytes_match_ = 0;
  uint64_t reuse_bytes_cold_ = 0;
  uint32_t reuse_details_ = 0;
  std::chrono::steady_clock::time_point report_reuse_{};
  std::unordered_map<uint64_t, View> views_;
  std::unordered_map<VkImage, std::vector<uint64_t>> views_per_image_;
  std::unordered_map<uint32_t, std::pair<VkSampler, uint32_t>> samplers_;
  uint32_t aniso_seen_ = 0;
  bool aniso_recorded_ = false;
  int32_t shadows_pending_bias_ = 0;
  bool shadows_recorded_bias_ = false;
  uint32_t mip_max_seen_ = 0;
  std::array<bool, 1024> seen_biases_{};
  std::vector<Texture*> textures_to_upload_;
  uint64_t me_ordered_updates_ = 0;
  std::vector<uint8_t> temporal_;
  std::vector<uint8_t> ctx1_texels_;
  uint64_t ctx1_expanded_ = 0, ctx1_expanded_bytes_ = 0;
  std::unordered_map<VkFormat, std::pair<uint64_t, uint64_t>> uploads_by_format_;
  std::vector<uint32_t, NoInitialize<uint32_t>> indices_;
  std::vector<uint32_t, NoInitialize<uint32_t>> converted_;
  std::vector<uint16_t, NoInitialize<uint16_t>> indices16_;
  struct IndicesEntryCache {
    uint64_t key = 0, offset = 0, fingerprint = 0, frame = UINT64_MAX;
    uint64_t real_fingerprint = 0;
    uint32_t count = 0, vmin = 0, vmax = 0, generation = 0;
  };
  bool index_epoch_failed_ = false;
  int32_t index_epoch_checks_left_ = 4096;
  uint64_t index_epoch_checked_ = 0;
  std::array<IndicesEntryCache, 4096> indices_cache_{};
  bool indices_cache_active_ = false;
  uint32_t indices_cache_generation_ = 0, indices_cache_sinc_view_ = 0;
  uint64_t indices_cache_hits_ = 0, indices_cache_bytes_saved_ = 0, indices_cache_lost_ = 0;
  int32_t indices_neon_ = -1;
  uint64_t indices_neon_draws_ = 0;
  uint64_t indices_neon_checked_ = 0;
  std::vector<uint16_t, NoInitialize<uint16_t>> indices_neon_test_;
  bool recorded_state_ = false;
  uint64_t push_recorded_[3] = {};
  bool push_once_ = false;
  bool tfetch_filters_ = false;
  uint64_t tfetch_filter_uses_ = 0;
  uint64_t samplers_baseless_ = 0;
  std::unordered_set<uint32_t> stacked_baseless_logged_;
  std::unordered_set<uint64_t> tfetch_filter_logged_;
  std::unordered_set<uint64_t> tfetch_lod_logged_;
  bool push_once_read_ = false;
  uint64_t push_once_skipped_ = 0;
  VkViewport viewport_recorded_{};
  VkRect2D recorded_scissor_{};
  float recorded_blend_[4] = {};
  float recorded_bias_[2] = {};
  float warned_bias_[2] = {};
  uint32_t warnings_bias_ = 0;
  bool label_pass_ = false;
  uint32_t diag_group_label_ = 0;
  std::unordered_set<uint64_t> me_fetch_ambig_diagnosed_;
  uint32_t stencil_recorded_[2] = {};
  bool stencil_recorded_valid_ = false;
  VkIndexType indices_type_recorded_ = VK_INDEX_TYPE_MAX_ENUM;
  uint32_t shared_previous_[kSharedWords] = {};
  uint64_t indexed_fetch_uploads_ = 0;
  uint32_t banjo_vertex_range_logs_ = 0;
  struct MemexportRange {
    uint32_t base;
    uint32_t bytes;
    uint64_t frame;
    uint32_t vs;
  };
  std::vector<MemexportRange> memexport_ranges_;
  struct MemexportMirror {
    VkDeviceSize offset;
    uint32_t bytes;
    uint32_t capacity;
    uint32_t endian;
    uint64_t last_frame;
  };
  struct MemexportBlock {
    VkDeviceSize offset;
    VkDeviceSize bytes;
    uint64_t free_after;
  };
  static constexpr VkDeviceSize kMemexportMirrorSize = VkDeviceSize(32) << 20;
  static constexpr uint64_t kMemexportIdleFrames = 16;
  std::unordered_map<uint32_t, MemexportMirror> memexport_mirrors_;
  std::vector<MemexportBlock> memexport_free_;
  std::vector<MemexportBlock> memexport_retired_;
  VkBuffer memexport_buffer_ = VK_NULL_HANDLE;
  VkDeviceMemory memexport_memory_ = VK_NULL_HANDLE;
  VkDeviceSize memexport_real_size_ = 0;
  uint32_t memexport_memory_type_ = UINT32_MAX;
  bool memexport_coherent_ = true;
  bool memexport_failed_ = false;
  uint8_t* memexport_data_ = nullptr;
  VkDeviceAddress memexport_address_ = 0;
  uint64_t memexport_lo_ = UINT64_MAX, memexport_hi_ = 0;
  bool vertices_foreign_bound_ = false;
  bool memexport_raw_pending_ = false;
  bool memexport_war_pending_ = false;
  bool memexport_barrier_now_ = false;
  uint32_t memexport_mismatch_logs_ = 0;
  uint32_t volume_logs_ = 0;
  uint32_t tess_logs_ = 0;
  std::unordered_map<uint64_t, std::vector<uint16_t>> tess_grid_lists_;
  uint64_t tess_grid_draws_ = 0, tess_grid_invocations_saved_ = 0;
  const std::vector<uint16_t>& TessGridIndices(uint32_t patches, uint32_t n, bool flip) {
    const uint64_t key = (uint64_t(patches) << 32) | (uint64_t(n) << 1) | (flip ? 1u : 0u);
    auto it = tess_grid_lists_.find(key);
    if (it != tess_grid_lists_.end()) return it->second;
    std::vector<uint16_t> list;
    const uint32_t per_patch = 3 * n * n, points = (n + 1) * (n + 2) / 2;
    list.reserve(size_t(patches) * per_patch);
    for (uint32_t patch = 0; patch < patches; ++patch) {
      for (uint32_t local = 0; local < per_patch; ++local) {
        const uint32_t t = local / 3;
        uint32_t corner = local - t * 3;
        if (flip && corner != 0) corner = 3 - corner;
        uint32_t row = 0;
        while ((row + 1) * (row + 1) <= t) ++row;
        const uint32_t j = t - row * row, k = j >> 1;
        uint32_t a = row, b = k;
        if ((j & 1) == 0) {
          if (corner == 1) { a = row + 1; b = k; }
          else if (corner == 2) { a = row + 1; b = k + 1; }
        } else {
          if (corner == 1) { a = row + 1; b = k + 1; }
          else if (corner == 2) { a = row; b = k + 1; }
        }
        list.push_back(uint16_t(patch * points + a * (a + 1) / 2 + b));
      }
    }
    if (tess_grid_lists_.size() >= 64) tess_grid_lists_.clear();
    REXLOG_INFO("[native] tessellated patches as a grid (banjo_gpu_tess_grid): {} patches, {} segments{}: {} "
                "invocations a draw instead of {}", patches, n, flip ? ", flipped" : "", patches * points,
                patches * per_patch);
    return tess_grid_lists_.emplace(key, std::move(list)).first->second;
  }
  uint32_t memexport_content_logs_ = 0;
  uint32_t memexport_raw_logs_ = 0;
  uint32_t memexport_reserved_logs_ = 0;
  uint64_t memexport_redirects_ = 0;

  bool CreateMemexportMirror() {
    VkBufferCreateInfo info{};
    info.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
    info.size = kMemexportMirrorSize;
    info.usage = VK_BUFFER_USAGE_VERTEX_BUFFER_BIT | VK_BUFFER_USAGE_STORAGE_BUFFER_BIT |
                 VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT;
    info.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    if (dfn_.vkCreateBuffer(device_, &info, nullptr, &memexport_buffer_) != VK_SUCCESS) return false;
    VkMemoryRequirements requirements;
    dfn_.vkGetBufferMemoryRequirements(device_, memexport_buffer_, &requirements);
    const auto& types = vulkan_device_->memory_types();
    memexport_memory_type_ = rex::ui::vulkan::util::ChooseMemoryType(
        types, requirements.memoryTypeBits, rex::ui::vulkan::util::MemoryPurpose::kUpload);
    if (memexport_memory_type_ == UINT32_MAX) return false;
    memexport_coherent_ = (types.host_coherent >> memexport_memory_type_) & 0x1;
    VkMemoryAllocateFlagsInfo flags{};
    flags.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_FLAGS_INFO;
    flags.flags = VK_MEMORY_ALLOCATE_DEVICE_ADDRESS_BIT;
    VkMemoryAllocateInfo allocate{};
    allocate.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
    allocate.pNext = &flags;
    allocate.allocationSize = requirements.size;
    allocate.memoryTypeIndex = memexport_memory_type_;
    if (dfn_.vkAllocateMemory(device_, &allocate, nullptr, &memexport_memory_) != VK_SUCCESS) return false;
    memexport_real_size_ = requirements.size;
    if (dfn_.vkBindBufferMemory(device_, memexport_buffer_, memexport_memory_, 0) != VK_SUCCESS) return false;
    void* mapped = nullptr;
    if (dfn_.vkMapMemory(device_, memexport_memory_, 0, VK_WHOLE_SIZE, 0, &mapped) != VK_SUCCESS) return false;
    memexport_data_ = static_cast<uint8_t*>(mapped);
    VkBufferDeviceAddressInfo address{};
    address.sType = VK_STRUCTURE_TYPE_BUFFER_DEVICE_ADDRESS_INFO;
    address.buffer = memexport_buffer_;
    memexport_address_ = buffer_address_(device_, &address);
    memexport_free_.push_back({0, kMemexportMirrorSize, 0});
    REXLOG_INFO("[native] memexport mirror: {} MB in memory type {} ({})", kMemexportMirrorSize >> 20,
                memexport_memory_type_, memexport_coherent_ ? "coherent" : "flushed");
    return memexport_address_ != 0;
  }

  void FreeMemexportBlock(VkDeviceSize offset, VkDeviceSize bytes) {
    auto at = std::lower_bound(memexport_free_.begin(), memexport_free_.end(), offset,
                               [](const MemexportBlock& b, VkDeviceSize o) { return b.offset < o; });
    at = memexport_free_.insert(at, {offset, bytes, 0});
    if (at + 1 != memexport_free_.end() && at->offset + at->bytes == (at + 1)->offset) {
      at->bytes += (at + 1)->bytes;
      memexport_free_.erase(at + 1);
    }
    if (at != memexport_free_.begin() && (at - 1)->offset + (at - 1)->bytes == at->offset) {
      (at - 1)->bytes += at->bytes;
      memexport_free_.erase(at);
    }
  }

  bool AllocateMemexportBlock(VkDeviceSize bytes, VkDeviceSize& offset) {
    for (int attempt = 0; attempt < 2; ++attempt) {
      for (size_t i = 0; i < memexport_free_.size(); ++i) {
        MemexportBlock& f = memexport_free_[i];
        if (f.bytes < bytes) continue;
        offset = f.offset;
        f.offset += bytes;
        f.bytes -= bytes;
        if (!f.bytes) memexport_free_.erase(memexport_free_.begin() + i);
        return true;
      }
      for (size_t i = 0; i < memexport_retired_.size();) {
        if (memexport_retired_[i].free_after < frame_) {
          FreeMemexportBlock(memexport_retired_[i].offset, memexport_retired_[i].bytes);
          memexport_retired_.erase(memexport_retired_.begin() + i);
        } else {
          ++i;
        }
      }
      for (auto it = memexport_mirrors_.begin(); it != memexport_mirrors_.end();) {
        if (it->second.last_frame + kMemexportIdleFrames < frame_) {
          FreeMemexportBlock(it->second.offset, it->second.capacity);
          it = memexport_mirrors_.erase(it);
        } else {
          ++it;
        }
      }
      RecomputeMemexportBounds();
    }
    return false;
  }

  std::map<uint32_t, uint32_t> memexport_index_;
  uint64_t memexport_index_max_ = 0;
  uint64_t memexport_index_checked_ = 0;
  void RecomputeMemexportBounds() {
    memexport_index_.clear();
    memexport_index_max_ = 0;
    for (const auto& [base, m] : memexport_mirrors_) {
      memexport_index_[base] = m.bytes;
      memexport_index_max_ = std::max<uint64_t>(memexport_index_max_, m.bytes);
    }
  }

  const MemexportMirror* MirrorFor(uint32_t base, uint32_t bytes, uint32_t endian, uint32_t vs) {
    if (memexport_failed_) return nullptr;
    if (!memexport_buffer_ && !CreateMemexportMirror()) {
      memexport_failed_ = true;
      REXLOG_ERROR("[native] memexport mirror could not be created: memexport draws write nothing");
      return nullptr;
    }
    auto it = memexport_mirrors_.find(base);
    if (it != memexport_mirrors_.end() && (it->second.capacity < bytes || it->second.endian != endian)) {
      memexport_retired_.push_back({it->second.offset, it->second.capacity, frame_ + kMemexportIdleFrames});
      memexport_mirrors_.erase(it);
      it = memexport_mirrors_.end();
      RecomputeMemexportBounds();
    }
    if (it == memexport_mirrors_.end()) {
      const VkDeviceSize capacity = (VkDeviceSize(bytes) + 255) & ~VkDeviceSize(255);
      VkDeviceSize offset = 0;
      if (!AllocateMemexportBlock(capacity, offset)) {
        if (memexport_reserved_logs_ < 60) {
          ++memexport_reserved_logs_;
          REXLOG_WARN("[native] memexport mirror full: stream {:08X}+{} of VS n{} not written", base, bytes, vs);
        }
        return nullptr;
      }
      CopyVertices(WorkCopy{memory_->TranslatePhysical(base), memexport_data_ + offset, bytes / 4,
                            static_cast<xenos::Endian>(endian)});
      if (!memexport_coherent_)
        rex::ui::vulkan::util::FlushMappedMemoryRange(vulkan_device_, memexport_memory_, memexport_memory_type_,
                                                      offset, memexport_real_size_, capacity);
      it = memexport_mirrors_.emplace(base, MemexportMirror{offset, bytes, uint32_t(capacity), endian, frame_}).first;
      memexport_lo_ = std::min<uint64_t>(memexport_lo_, base);
      memexport_hi_ = std::max<uint64_t>(memexport_hi_, uint64_t(base) + bytes);
      RecomputeMemexportBounds();
      static const bool log_streams = REXCVAR_GET(banjo_native_memexport_log);
      if (log_streams && memexport_reserved_logs_ < 60) {
        ++memexport_reserved_logs_;
        REXLOG_INFO("[native] memexport: VS n{} stream {:08X}+{} endian {} mirrored at {}", vs, base, bytes, endian,
                    offset);
      }
    }
    it->second.last_frame = frame_;
    return &it->second;
  }

  bool MemexportRedirect(uint64_t address, uint64_t bytes, uint32_t endian, VkDeviceSize& offset) {
    if (address >= memexport_hi_ || address + bytes <= memexport_lo_) return false;
    static const bool indexed =
        banjo::EnhancementActive(banjo::EnhancementGroup::kCpu, REXCVAR_GET(banjo_ring_memexport_bounds));
    if (indexed) {
      const uint64_t from = address > memexport_index_max_ ? address - memexport_index_max_ : 0;
      bool overlap = false;
      for (auto it = from ? memexport_index_.upper_bound(uint32_t(from)) : memexport_index_.begin();
           it != memexport_index_.end() && it->first < address + bytes; ++it) {
        if (uint64_t(it->first) + it->second > address) {
          overlap = true;
          break;
        }
      }
      static const bool check_all = REXCVAR_GET(banjo_cpu_verify);
      if (!overlap && !check_all) return false;
      if (!overlap) {
        ++memexport_index_checked_;
        for (const auto& [base, m] : memexport_mirrors_) {
          if (address < uint64_t(base) + m.bytes && address + bytes > base) {
            ::me::native::VerifyDifference();
            REXLOG_ERROR("[native] DIFFERENCE: memexport index missed mirror {:08X}+{} for stream {:08X}+{}", base,
                         m.bytes, uint32_t(address), bytes);
            break;
          }
        }
        return false;
      }
    }
    for (auto& [base, m] : memexport_mirrors_) {
      const bool overlaps = address < uint64_t(base) + m.bytes && address + bytes > base;
      if (!overlaps) continue;
      const bool inside = address >= base && address + bytes <= uint64_t(base) + m.bytes;
      if (!inside || m.endian != endian) {
        if (memexport_mismatch_logs_ < 16) {
          ++memexport_mismatch_logs_;
          REXLOG_INFO("[native] memexport: read {:08X}+{} endian {} not taken from stream {:08X}+{} endian {}",
                      uint32_t(address), bytes, endian, base, m.bytes, m.endian);
        }
        continue;
      }
      offset = m.offset + (address - base);
      m.last_frame = frame_;
      memexport_war_pending_ = true;
      static const bool log_reads = REXCVAR_GET(banjo_native_memexport_log);
      if (log_reads && memexport_content_logs_ < 40 && (frame_ % 64) == 0) {
        ++memexport_content_logs_;
        const uint32_t* guest = reinterpret_cast<const uint32_t*>(memory_->TranslatePhysical(uint32_t(address)));
        const uint32_t* mirror = reinterpret_cast<const uint32_t*>(memexport_data_ + offset);
        uint64_t guest_nonzero = 0, mirror_nonzero = 0;
        for (uint64_t i = 0; i < bytes / 4; ++i) {
          guest_nonzero += guest[i] != 0;
          mirror_nonzero += mirror[i] != 0;
        }
        REXLOG_INFO("[native] memexport read frame {}: {:08X}+{} of stream {:08X}: guest {}/{} words non-zero, "
                    "mirror {}/{} (mirror created as a copy of guest memory)", frame_, uint32_t(address), bytes,
                    base, guest_nonzero, bytes / 4, mirror_nonzero, bytes / 4);
      }
      return true;
    }
    return false;
  }
  bool memexport_on_ = true;
  uint64_t memexport_refused_ = 0;
  uint32_t memexport_logged_writes_ = 0;
  std::unordered_set<uint64_t> memexport_logged_;
  uint32_t banjo_exp_logs_ = 0;
  std::unordered_set<uint32_t> banjo_index_layouts_;
  std::unordered_set<uint32_t> banjo_texture_exp_seen_;
  uint64_t shared_looked_ = 0;
  uint64_t shared_changed_ = 0;
  VkDeviceSize shared_offset_ = 0;
  uint64_t shared_epoch_ = UINT64_MAX;

  VerticesEntry entry_;
  const VerticesEntry* entry_current_ = &entry_;
  std::unordered_map<uint64_t, VerticesEntry> inputs_cache_;
  uint64_t inputs_cache_hits_ = 0;
  const ShaderEntry* vs_entry_ = nullptr;
  uint64_t generation_entry_ = UINT64_MAX;
  bool valid_entry_ = false;

  uint64_t constants_vs_generation_ = UINT64_MAX;
  bool me_constant_audit_hdr_ = false;
  bool me_payload_hdr_ = false;
  uint32_t me_payload_vs_ = 0;
  uint32_t me_resolve_fetch_vs_ = 0, me_resolve_fetch_sampler_ = 0;
  int me_resolve_fetch_ps_ = -1;
  std::unordered_set<uint64_t> me_resolve_fetch_contracts_;
  bool me_resolve_fetch_cap_logged_ = false;
  bool me_resolved_fetch_failed_this_draw_ = false;
  int me_payload_ps_ = -1;
  uint64_t me_payload_checked_[2] = {}, me_payload_bytes_[2] = {};
  uint64_t me_payload_changed_[2] = {}, me_payload_staged_[2] = {};
  uint64_t me_payload_skipped_[2] = {}, me_payload_logged_[2] = {};
  uint64_t me_payload_invalid_ = 0;
  uint64_t me_constant_audit_checked_[2] = {};
  uint64_t me_constant_audit_mismatches_[2] = {};
  uint64_t me_constant_audit_bytes_[2] = {};
  uint64_t constants_vs_epoch_ = UINT64_MAX;
  VkDeviceSize constants_vs_offset_ = 0;
  uint64_t constants_ps_generation_ = UINT64_MAX;
  uint64_t constants_ps_epoch_ = UINT64_MAX;
  uint8_t constants_ps_mode_ = UINT8_MAX;
  uint32_t constants_ps_tonemap_scale_bits_ = UINT32_MAX;
  VkDeviceSize constants_ps_offset_ = 0;
  uint32_t constants_vs_bytes_ = 0;
  uint32_t constants_ps_bytes_ = 0;

  bool active_pass_ = false;
  uint32_t category_pass_ = kGpuOther;
  bool sent_after_shadows_ = false;
  bool diag_vertices_repeated_ = false;
  bool diag_stats_draw_ = false;
  std::array<VkBuffer, 16> buffers_vertices_{};
  std::unordered_map<uint32_t, uint32_t> util_height_;
  bool area_util_ = true;
  bool framing_cache_ = true;
  bool framing_cache_off_ = false;
  bool valid_framing_ = false;
  bool framing_depth_half_ = false;
  uint32_t framing_phase_probe_ = 0;
  uint64_t framing_generation_ = 0;
  uint64_t framing_pass_series_ = 0;
  uint64_t pass_series_ = 0;
  VkViewport framing_viewport_{};
  VkRect2D framing_scissor_{};
  float framing_ndc_[4] = {};
  uint32_t empty_framing_ = 0;
  uint64_t framing_hits_ = 0;
  uint64_t checked_framing_ = 0;
  uint64_t framing_hits_report_ = 0;
  uint64_t framing_computations_report_ = 0;
  static constexpr uint64_t kFramingsToCheck = 200000;
  bool util_height_memo_active_ = true;
  bool util_height_memo_off_ = false;
  uint32_t* util_height_memo_ = nullptr;
  uint32_t util_height_memo_pitch_ = 0;
  uint64_t util_height_memo_hits_ = 0;
  uint64_t util_height_memo_previous_hits_ = 0;
  static constexpr uint64_t kUtilHeightToCheck = 200000;
  bool key_fast_pass_ = true;
  bool key_fast_off_pass_ = false;
  uint64_t pass_keys_[5] = {};
  bool pass_valid_keys_ = false;
  uint64_t keys_fast_pass_ = 0;
  uint64_t keys_fast_previous_pass_ = 0;
  static constexpr uint64_t kKeysPassToCheck = 200000;
  bool cvars_per_frame_ = true;
  bool ps_alpha_only_frame_ = true;
  bool no_ps_no_color_frame_ = true;
  std::chrono::steady_clock::time_point minutiae_report_{};
  bool no_vegetation_ = false;
  uint64_t draws_vegetation_soon_ = 0;
  enum : uint32_t {
    kSkyPerBlend = 0,
    kSkyPerNoZ,
    kSkyPerPassEnd,
    kSkyPerOtherSky,
    kSkyReasons
  };
  struct PostponedSky {
    VkPipeline pipeline = VK_NULL_HANDLE;
    VkBuffer buffer = VK_NULL_HANDLE;
    bool usa_ubo = false;
    uint64_t push[3] = {};
    std::array<uint32_t, 3> offsets_ubo{};
    uint32_t slot_ubo = 0;
    VkViewport viewport{};
    VkRect2D scissor{};
    float blend[4] = {};
    float bias[2] = {};
    bool with_stencil = false;
    uint32_t stencil[2] = {};
    uint32_t n_bindings = 0;
    std::array<VkDeviceSize, 16> offsets_vertices{};
    bool with_indices = false;
    bool indices_from_16 = false;
    uint32_t indices = 0;
    uint32_t first_index = 0;
    uint32_t vmin = 0;
    uint32_t count = 0;
    uint32_t ps_more_one = 0;
    uint32_t vs_more_one = 0;
    uint32_t category = 0;
    uint64_t draws_on_postpone = 0;
    uint32_t eds_mode = 0;
    EdsState eds{};
  };
  PostponedSky sky_{};
  bool pending_sky_ = false;
  bool postponed_sky_ = true;
  bool recorded_sky_ = false;
  uint64_t draws_in_pass_ = 0;
  uint64_t seen_sky_ = 0;
  uint64_t seen_previous_sky_ = 0;
  uint64_t sky_candidates_ = 0;
  uint64_t sky_previous_candidates_ = 0;
  enum : uint32_t { kSkyLooking = 0, kSkyPostponing = 1, kDiscardedSky = 2 };
  uint32_t sky_guard_ = kSkyLooking;
  uint32_t sky_guard_frames_ = 0;
  uint32_t sky_guard_with_one_ = 0;
  uint32_t sky_guard_in_frame_ = 0;
  uint32_t sky_guard_max_ = 0;
  uint64_t postponed_sky_count_ = 0;
  uint64_t postponed_previous_sky_ = 0;
  uint64_t sky_no_postponable_ = 0;
  uint64_t sky_two_in_pass_ = 0;
  uint64_t lost_sky_ = 0;
  std::array<uint64_t, kSkyReasons> emitted_sky_{};
  std::array<uint64_t, kSkyReasons> emitted_previous_sky_{};
  uint64_t sky_position_sum_ = 0;
  uint64_t sky_position_previous_sum_ = 0;
  uint64_t sky_position_max_ = 0;
  std::array<VkDeviceSize, 16> offsets_recorded_{};
  uint32_t recorded_bindings_ = 0;
  bool vertices_base_zero_ = true;
  bool vertices_base_off_zero_ = false;
  uint64_t base_checked_zero_ = 0;
  uint64_t base_zero_draws_ = 0;
  uint64_t base_zero_total_ = 0;
  uint64_t base_zero_several_bindings_ = 0;
  bool base_zero_r0_ = false;
  me::native::EdramBoundRequest bound_memo_request_{};
  me::native::EdramBoundPlan bound_memo_plan_{};
  bool bound_memo_valid_ = false;
  uint64_t bound_memo_hits_ = 0;
  uint64_t base_zero_r0_draws_ = 0;
  uint64_t base_misaligned_zero_ = 0;
  uint64_t base_zero_recorded_bindings_ = 0;
  std::chrono::steady_clock::time_point base_zero_report_{};
  static constexpr uint64_t kBaseZeroToCheck = 200000;
  std::array<uint64_t, 19> sub_ns_{};
  std::array<uint64_t, 19> sub_n_{};
  uint64_t sub_samples_ = 0;
  std::chrono::steady_clock::time_point sub_next_{};
  uint32_t stats_pass_ = UINT32_MAX;
  VkCommandBuffer pass_commands_ = VK_NULL_HANDLE;
  uint64_t pass_key_ = 0;
  uint64_t pass_generation_ = UINT64_MAX;
  uint32_t pass_width_ = 0;
  uint32_t pass_height_ = 0;
  float pass_scale_ = 1.0f;
  float pass_raster_scale_x_ = 1.0f;
  std::atomic<uint64_t> raster_grid_ps_rejected_{0};
  std::chrono::steady_clock::time_point pass_start_{};
  uint32_t pass_formats_[5] = {};
  bool pass_depth_float24_half_ = false;
  VkRenderPass pass_rp_ = VK_NULL_HANDLE;
  uint64_t recording_generation_ = UINT64_MAX;
  VkPipeline pipeline_bound_ = VK_NULL_HANDLE;
  bool sets_bound_ = false;

  std::unordered_set<uint32_t> warned_vs_;
  uint32_t warnings_indices_ = 0;
  uint32_t warnings_swizzle_ = 0;
  uint64_t drawn_ = 0;
  uint64_t drawn_timed_ = 0;
  uint32_t stopwatch_counter_ = 0;
  bool time_ = false;
  uint64_t rejected_ = 0;
  std::array<uint64_t, kStagesDraw> stages_ns_{};
  std::unordered_map<uint32_t, uint64_t> causes_;
  uint32_t last_cause_ = 0;
  uint32_t cause_entry_ = 0;
  uint64_t uploads_texture_ = 0;
  uint64_t megabytes_bytes_ = 0;
  uint64_t bytes_textures_ = 0;
  int32_t textures_mb_max_ = 0;
  PoolTextures pool_textures_;
  struct SubmissionBinding {
    VkImage image = VK_NULL_HANDLE;
    VkDeviceMemory memory = VK_NULL_HANDLE;
    VkDeviceSize offset = 0;
    VkResult result = VK_NOT_READY;
    uint64_t ns = 0;
  };
  struct TextureInFlight {
    Texture* texture = nullptr;
    uint64_t ticket = 0;
    VkImage image = VK_NULL_HANDLE;
    VkResult result = VK_NOT_READY;
    VkFormat format = VK_FORMAT_UNDEFINED;
    uint32_t width = 0;
    uint32_t height = 0;
    uint32_t layers = 1;
    uint32_t background = 0;
    uint32_t levels = 1;
    bool copy = false;
    VkDeviceSize copy_offset = 0;
    uint64_t copy_epoch = 0;
    VkCommandBuffer copy_commands = VK_NULL_HANDLE;
  };
  struct ViewInFlight {
    uint64_t key = 0;
    VkImage image = VK_NULL_HANDLE;
    VkFormat format = VK_FORMAT_UNDEFINED;
    uint32_t swizzle = 0;
    uint16_t swizzle_host = 0;
    uint32_t heap = 0;
    uint32_t slot = 0;
  };
  static constexpr uint64_t kQueueBindings = 256;
  static constexpr uint64_t kBindingsToCheck = 64;
  static constexpr int32_t kBindingsNoDecide = -1;
  static constexpr int32_t kOffBindings = 0;
  static constexpr int32_t kBindingsLooking = 1;
  static constexpr int32_t kBindingsApplying = 2;
  std::array<SubmissionBinding, kQueueBindings> queue_bindings_{};
  std::mutex bindings_mutex_;
  std::condition_variable bindings_cv_;
  std::condition_variable done_bindings_cv_;
  uint64_t bindings_requests_ = 0;
  uint64_t done_bindings_ = 0;
  uint64_t collected_bindings_ = 0;
  bool bindings_sleeping_ = false;
  bool bindings_waiting_ = false;
  bool bindings_stop_ = false;
  bool bindings_priority_ok_ = true;
  uint64_t ns_bindings_thread_ = 0;
  uint64_t ns_binding_worst_ = 0;
  uint64_t bindings_full_queue_ = 0;
  std::thread bindings_thread_;
  int32_t bindings_priority_ = 0x2D;
  int32_t bindings_phase_ = kBindingsNoDecide;
  bool stuck_bindings_ = false;
  bool measuring_creation_ = false;
  bool collecting_bindings_ = false;
  std::vector<TextureInFlight> in_flight_;
  std::vector<ViewInFlight> views_in_flight_;
  std::unordered_set<VkImage> images_in_flight_;
  uint64_t checked_bindings_ = 0;
  uint64_t bindings_thread_total_ = 0;
  uint64_t failed_bindings_ = 0;
  uint64_t postponed_views_ = 0;
  uint64_t postponed_copies_ = 0;
  uint64_t lost_slots_ = 0;
  uint64_t ns_wait_bindings_total_ = 0;
  std::chrono::steady_clock::time_point report_bindings_{};
  uint64_t bindings_thread_report_ = 0;
  uint64_t waits_bindings_report_ = 0;
  uint64_t ns_wait_bindings_report_ = 0;
  uint64_t ns_wait_bindings_worst_ = 0;
  uint64_t ns_create_report_ = 0;
  uint64_t created_previous_report_ = 0;
  uint64_t postponed_views_report_ = 0;
  uint64_t postponed_copies_report_ = 0;
  uint64_t ns_bindings_previous_thread_ = 0;
  uint64_t full_previous_queue_ = 0;
  uint32_t reports_no_compensate_ = 0;
  bool releasing_per_missing_of_memory_ = false;
  uint64_t released_little_to_little_ = 0;
  uint64_t warning_trickle_ = 0;
  uint64_t warning_reserve_ = 0;
  int32_t gpu_free_mb_ = -1;
  uint64_t attempt_eviction_ = 0;
  uint64_t released_textures_ = 0;
  uint64_t created_textures_ = 0;
  uint64_t created_in_view_address_ = 0;
  uint64_t created_same_shape_other_key_ = 0;
  std::unordered_map<uint32_t, uint32_t> created_per_address_;
  std::unordered_map<uint64_t, uint64_t> key_per_shape_;
  std::unordered_map<uint64_t, std::array<uint32_t, 5>> words_per_shape_;
  uint64_t incoherent_keys_ = 0;
  uint32_t warnings_other_key_ = 0;
  uint64_t started_passes_ = 0;
  uint64_t full_sends_ = 0;
  uint64_t ns_full_sends_ = 0;
  uint64_t bytes_vertices_ = 0;
  uint64_t bytes_indices_uploaded_ = 0;
  uint64_t samplers_prepared_ = 0;
  uint64_t samplers_cache_ = 0;
  uint64_t ns_passes_ = 0;
  uint64_t ns_vertices_ = 0;
  uint64_t computed_inputs_ = 0;
  uint64_t ns_inputs_ = 0;
  uint64_t reused_inputs_ = 0;
  uint64_t passes_per_generation_ = 0;
  uint64_t passes_per_target_ = 0;
  uint64_t resumed_passes_ = 0;
  uint64_t texels_passes_ = 0;
  std::array<uint64_t, kGpuCategories> texels_per_category_{};
  std::array<uint64_t, kGpuCategories> draws_per_category_{};
  bool inv_tex_size_ = true;
  bool pcf_cheap_ = false;
  DedupeVertices dedupe_;
  ContainVertices contain_;
  bool vertex_epoch_failed_ = false;
  int32_t vertex_epoch_checks_left_ = 4096;
  uint64_t vertex_epoch_reuses_ = 0, vertex_epoch_report_ = 0, vertex_epoch_checked_ = 0;
  uint32_t adaptive_tries_[2] = {}, adaptive_hits_[2] = {}, adaptive_pause_[2] = {};
  bool shadow_current_[2] = {};
  uint64_t adaptive_pauses_ = 0;
  static constexpr uint32_t kPersistMinBytes = 256;
  PersistVertices persist_;
  ContainVertices contain_arena_;
  bool persist_ready_ = false, persist_coherent_ = false;
  VkBuffer persist_buffer_ = VK_NULL_HANDLE;
  VkDeviceMemory persist_memory_ = VK_NULL_HANDLE;
  VkDeviceSize persist_real_size_ = 0;
  uint8_t* persist_data_ = nullptr;
  uint32_t persist_type_ = UINT32_MAX;
  uint64_t persist_dirty_lo_ = UINT64_MAX, persist_dirty_hi_ = 0;
  uint64_t persist_uses_ = 0, persist_checked_ = 0, persist_report_[9] = {}, persist_report_copied_ = 0;
  bool persist_submitted_ = false;
  uint64_t persist_rule_checked_[2] = {};
  std::vector<uint32_t> lock_seq_ = std::vector<uint32_t>(PersistVertices::kSlots, 0u);
  static constexpr uint32_t kIndexSignature = 0x1D300000u;
  struct IndexBlock {
    uint64_t key = 0;
    uint32_t bytes = 0, offset = 0, vmin = 0, vmax = 0;
  };
  std::vector<IndexBlock> index_blocks_ = std::vector<IndexBlock>(PersistVertices::kSlots);
  PersistVertices::Entry* idx_entry_ = nullptr;
  bool idx_from_arena_ = false, idx_promote_ = false;
  uint64_t idx_offset_ = 0, idx_through_ = 0;
  uint64_t idx_hits_ = 0, idx_promoted_ = 0, idx_judged_ = 0, idx_checked_ = 0, idx_uses_ = 0, idx_bytes_saved_ = 0;
  VkBuffer indices_buffer_recorded_ = VK_NULL_HANDLE;
  bool IndexPersistLookup(const uint8_t* data, uint32_t address, uint32_t count, xenos::Endian order, uint32_t& vmin,
                          uint32_t& vmax) {
    static const bool key =
        banjo::EnhancementActive(banjo::EnhancementGroup::kCpu, REXCVAR_GET(banjo_ring_index_persistent));
    const uint32_t bytes = count * 2;
    if (!key || !persist_ready_ || !dedupe_active_ || !persist_.active() || persist_.stopped() ||
        !::me::native::AbOn(25) || bytes < kPersistMinBytes || InCommandBufferPages(address, bytes))
      return false;
    PersistSync();
    PersistVertices::Entry* const e = persist_.Open(address, bytes, uint32_t(order), kIndexSignature);
    if (!e) return false;
    const uint64_t position = persist_submitted_ ? g_ring_progress.position : 0;
    const int proven = persist_.Proven(*e, 0, position);
    bool hit = proven != 0;
    if (!proven && !persist_.LeftAlone(*e)) {
      idx_through_ = persist_submitted_ ? RingSubmitted() : 0;
      ++idx_judged_;
      const uint64_t fingerprint = RangeFingerprint(data, bytes);
      const auto outcome = persist_.Judge(*e, fingerprint, 0, idx_through_);
      hit = outcome == PersistVertices::Outcome::kHit;
      idx_promote_ = outcome == PersistVertices::Outcome::kPromote;
    }
    idx_entry_ = e;
    if (!hit) return false;
    const IndexBlock& block = index_blocks_[persist_.SlotOf(*e)];
    if (block.key != e->key || block.bytes != bytes || block.offset != e->offset) return false;
    vmin = block.vmin;
    vmax = block.vmax;
    idx_offset_ = e->offset;
    idx_from_arena_ = true;
    return true;
  }
  bool vs_hash_failed_ = false;
  mutable int32_t vs_hash_checks_left_ = 4096;
  bool IndexCheckDue() {
    static const bool verify = REXCVAR_GET(banjo_cpu_verify);
    const uint64_t n = ++idx_uses_;
    return verify || n <= 4096 || (n & 4095) == 0;
  }
  void IndexCheck(const uint16_t* converted, uint32_t count, uint32_t mn, uint32_t mx, uint32_t vmin, uint32_t vmax) {
    ++idx_checked_;
    ::me::native::g_verify_native_checks.fetch_add(1, std::memory_order_relaxed);
    if (mn == vmin && mx == vmax && std::memcmp(converted, persist_data_ + idx_offset_, size_t(count) * 2) == 0) return;
    ::me::native::VerifyDifference();
    REXLOG_ERROR("[native] DIFFERENCE: a persistent index block (arena offset {}, {} indices, range {}..{} kept, {}..{} "
                 "now) is not its guest indices; banjo_ring_vertex_persistent off for the session", idx_offset_, count,
                 vmin, vmax, mn, mx);
    persist_.Stop();
    contain_arena_.Forget();
    idx_from_arena_ = false;
  }
  uint64_t lock_census_[4] = {}, lock_census_report_[4] = {};
  uint32_t lock_census_logged_ = 0;
  bool lock_rule_failed_ = false;
  uint64_t lock_rule_uses_ = 0, lock_rule_skipped_ = 0, lock_rule_checked_ = 0, lock_rule_bytes_ = 0;
  uint64_t persist_proven_first_ = 0;
  std::vector<std::pair<uint64_t, uint64_t>> overlap_ranges_;
  uint64_t overlap_judged_ = 0, overlap_repeated_ = 0;
  std::chrono::steady_clock::time_point persist_report_at_{};
  std::vector<uint8_t> persist_scratch_;
  bool contain_failed_ = false;
  int32_t contain_checks_left_ = 4096;
  uint64_t contain_checked_ = 0, contain_report_hits_ = 0, contain_report_bytes_ = 0, contain_report_copied_ = 0;
  std::chrono::steady_clock::time_point contain_report_at_{};
  bool dedupe_active_ = true;
  uint32_t dedupe_sinc_view_ = 0;
  void PersistSync() {
    const uint32_t sinc = g_synchronizations_ring.load(std::memory_order_relaxed);
    if (sinc != dedupe_sinc_view_) {
      dedupe_sinc_view_ = sinc;
      dedupe_.Forget();
      contain_.Forget();
      persist_.Forget();
      contain_arena_.Forget();
      overlap_ranges_.clear();
    }
  }
  std::set<uint64_t> warnings_inv_resolved_size_;
  std::unordered_map<const ShaderEntry*, VkShaderModule> modules_alpha_only_;
  std::unordered_map<const ShaderEntry*, VkShaderModule> modules_z_early_;
  std::unordered_map<uint64_t, VkShaderModule> modules_7e3_;
  std::unordered_set<uint32_t> biases_color_recorded_;
  uint64_t draws_ps_useless_ = 0;
  uint64_t draws_ps_required_ = 0;
  uint64_t shadows_active_alpha_ = 0;
  uint64_t scene_with_discard_ = 0;
  uint64_t scene_no_discard_ = 0;
  enum : uint32_t {
    kZSet = 0,
    kZWritesZ,
    kZStencil,
    kZAlreadyEarly,
    kInvisibleBlend,
    kInvisibleAlpha,
    kInvisibleColorOnly,
    kZCounts
  };
  std::array<uint64_t, kZCounts> counts_z_{};
  std::array<uint64_t, kZCounts> counts_z_previous_{};
  uint64_t z_early_no_module_ = 0;
  uint64_t frames_z_ = 0;
  uint64_t frames_z_previous_ = 0;
  std::chrono::steady_clock::time_point last_report_z_ = std::chrono::steady_clock::now();
  bool z_early_ = true;
  bool alternation_z_recorded_ = false;
  bool skip_invisibles_ = true;
  uint64_t shadows_off_alpha_ = 0;
  std::array<uint64_t, kGpuCategories> triangles_per_category_{};
  std::array<uint64_t, kGpuCategories> passes_per_category_{};
  uint64_t ns_render_pass_ = 0;
  struct VerticesSeen {
    uint64_t frame = UINT64_MAX;
    uint64_t fingerprint = 0;
  };
  std::unordered_map<uint64_t, VerticesSeen> vertices_seen_;
  uint64_t bytes_repeated_frame_ = 0;
  uint64_t bytes_recorded_ = 0;
  std::chrono::steady_clock::time_point repeated_report_ = std::chrono::steady_clock::now();
  uint64_t bytes_equal_previous_ = 0;
  uint64_t ns_hash_vertices_ = 0;
  struct CacheSampler {
    std::array<uint32_t, 6> fetch{};
    uint64_t frame = UINT64_MAX;
    uint64_t selective = 0;
    uint64_t live = 0;
    uint64_t generation = 0;
    uint32_t slot = 0;
    uint32_t heap = 0;
    uint32_t sampler = 0;
    uint64_t valid_until = 0;
    uint32_t width = 0;
    uint32_t height = 0;
    float inv[2] = {};
  };
  bool cache_between_frames_ = true;
  bool mipmaps_ = true;
  std::array<CacheSampler, 32> cache_samplers_{};
  std::array<CacheSampler, 4096> cache_fetch_{};
  bool RangeCheckDue(const CacheSampler& e) const {
    static const bool verify = REXCVAR_GET(banjo_cpu_verify);
    return verify && !range_failed_ && e.selective != generation_selective_;
  }
  void RangeCompare(const CacheSampler& kept, uint32_t slot, uint32_t heap, uint32_t sampler, uint32_t width,
                    uint32_t height) {
    ++range_checked_;
    if (kept.slot == slot && kept.heap == heap && kept.sampler == sampler && kept.width == width &&
        kept.height == height) return;
    ++range_differences_;
    range_failed_ = true;
    ++generation_textures_;
    ::me::native::VerifyDifference();
    REXLOG_ERROR("[native] DIFFERENCE: a sampler cache entry a range invalidation kept is not what the texture prepares "
                 "now (fetch base {:08X}, slot {:08X} -> {:08X}, sampler {} -> {}); "
                 "banjo_ring_texture_invalidate_range off for the session", kept.fetch[1] & 0x1FFFF000u, kept.slot,
                 slot, kept.sampler, sampler);
  }
  uint64_t samplers_cache_fetch_ = 0;
  uint64_t fetch_failures_clash_ = 0;
  uint64_t fetch_empty_failures_ = 0;
  uint64_t fetch_failures_generation_ = 0;
  uint64_t fetch_expired_failures_ = 0;
  std::array<uint64_t, 6> fetch_previous_report_{};
  std::chrono::steady_clock::time_point fetch_report_{};
  uint64_t generation_textures_ = 0;
  using FnCreateCachePipelines = VkResult(VKAPI_PTR*)(VkDevice, const VkPipelineCacheCreateInfo*,
                                                     const VkAllocationCallbacks*,
                                                     VkPipelineCache*);
  using FnDataCachePipelines = VkResult(VKAPI_PTR*)(VkDevice, VkPipelineCache, size_t*, void*);
  using FnDestroyCachePipelines = void(VKAPI_PTR*)(VkDevice, VkPipelineCache,
                                                    const VkAllocationCallbacks*);
  FnDataCachePipelines data_cache_ = nullptr;
  FnDestroyCachePipelines destroy_cache_ = nullptr;
  VkPipelineCache cache_pipelines_ = VK_NULL_HANDLE;
  uint32_t pipelines_no_save_ = 0;
  uint32_t saved_cache_ = 0;
  size_t bytes_cache_saved_ = 0;
  std::chrono::steady_clock::time_point cache_saved_{};
  std::thread writer_cache_;
  std::mutex writer_mutex_;
  std::condition_variable writer_warning_;
  bool writer_cache_wanted_ = false;
  bool pending_writer_ = false;
  bool writer_stop_ = false;
  std::vector<uint8_t> written_cache_;
  std::vector<uint8_t> written_list_;
  std::vector<uint8_t> read_list_;
  bool old_files_ = false;
  uint64_t package_tag_ = 0;
  const char* cache_left_out_ = nullptr;
  uint64_t bytes_cache_file_ = 0;
  bool retag_file_ = false;
  bool cache_from_file_ = false;
  uint64_t ns_pipelines_ = 0;
  std::unordered_set<uint32_t> warned_;
  std::vector<RegisterPipeline> file_list_;
  std::vector<uint8_t> state_list_;
  std::unordered_map<uint64_t, size_t> index_list_;
  std::vector<RegisterPipeline> session_list_;
  uint32_t list_no_save_ = 0;
  std::vector<uint8_t> writer_list_;
  std::vector<std::thread> prewarmed_threads_;

  std::vector<uint8_t> BoolsOf(const ShaderEntry& e) {
    std::lock_guard<std::mutex> lock(bools_mutex_);
    if (e.number < bools_by_number_.size() && bools_known_[e.number]) return bools_by_number_[e.number];
    if (e.number >= bools_by_number_.size()) {
      bools_by_number_.resize(size_t(e.number) + 1);
      bools_known_.resize(size_t(e.number) + 1, 0);
    }
    std::vector<uint8_t>& list = bools_by_number_[e.number];
    if (e.shader) {
      const std::span<const uint32_t> spirv = e.shader->Spirv();
      if (spirv.size() > 5 && spirv[0] == 0x07230203u) {
        for (size_t i = 5; i < spirv.size();) {
          const uint32_t words = spirv[i] >> 16, op = spirv[i] & 0xFFFF;
          if (!words || i + words > spirv.size()) break;
          if (op == 71  && words == 4 && spirv[i + 2] == 1  &&
              spirv[i + 3] >= kBoolSpecBase && spirv[i + 3] < kBoolSpecBase + 256)
            list.push_back(uint8_t(spirv[i + 3] - kBoolSpecBase));
          i += words;
        }
      }
      std::sort(list.begin(), list.end());
      list.erase(std::unique(list.begin(), list.end()), list.end());
    }
    bools_known_[e.number] = 1;
    return list;
  }
  struct BoolsPair {
    uint32_t n = 0;
    uint8_t list[kBoolsMax] = {};
  };
  static BoolsPair MergeBools(const std::vector<uint8_t>& a, const std::vector<uint8_t>* b) {
    BoolsPair out;
    size_t i = 0, j = 0, n = 0;
    const size_t nb = b ? b->size() : 0;
    while (i < a.size() || j < nb) {
      uint8_t v;
      if (j >= nb || (i < a.size() && a[i] < (*b)[j])) v = a[i++];
      else if (i >= a.size() || (*b)[j] < a[i]) v = (*b)[j++];
      else { v = a[i++]; ++j; }
      if (n < kBoolsMax) out.list[n] = v;
      ++n;
    }
    out.n = uint32_t(n);
    return out;
  }
  const BoolsPair& BoolsFor(const ShaderEntry* vs, const ShaderEntry* ps) {
    const uint64_t pair = (uint64_t(vs->number) << 32) | (ps ? ps->number : 0xFFFFFFFFu);
    BoolsCell& cell = bools_cells_[(vs->number * 31u + (ps ? ps->number : 0u)) & (kBoolsCells - 1)];
    if (cell.pairs == pair && cell.bools) return *cell.bools;
    auto it = bools_pairs_.find(pair);
    if (it == bools_pairs_.end()) {
      const std::vector<uint8_t> a = BoolsOf(*vs);
      std::vector<uint8_t> b;
      if (ps) b = BoolsOf(*ps);
      it = bools_pairs_.emplace(pair, MergeBools(a, ps ? &b : nullptr)).first;
    }
    cell.pairs = pair;
    cell.bools = &it->second;
    return it->second;
  }
  BoolsPair BoolsForKey(const PipelineKey& key) {
    const ShadersNative* library = ActiveLibrary();
    const ShaderEntry* vs = library && key.vs ? library->PerNumber(key.vs - 1) : nullptr;
    const ShaderEntry* ps = library && key.ps ? library->PerNumber(key.ps - 1) : nullptr;
    if (!vs) return BoolsPair{};
    const std::vector<uint8_t> a = BoolsOf(*vs);
    std::vector<uint8_t> b;
    if (ps) b = BoolsOf(*ps);
    return MergeBools(a, ps ? &b : nullptr);
  }
  std::mutex bools_mutex_;
  std::vector<std::vector<uint8_t>> bools_by_number_;
  std::vector<uint8_t> bools_known_;
  std::unordered_map<uint64_t, BoolsPair> bools_pairs_;
  struct BoolsCell {
    uint64_t pairs = 0;
    const BoolsPair* bools = nullptr;
  };
  static constexpr uint32_t kBoolsCells = 256;
  std::array<BoolsCell, kBoolsCells> bools_cells_{};

  struct BoolJob {
    PipelineKey key;
    VerticesEntry entry;
    VkShaderModule vs = VK_NULL_HANDLE, ps = VK_NULL_HANDLE;
    VkRenderPass pass = VK_NULL_HANDLE;
    const ShaderEntry* vs_entry = nullptr;
    const ShaderEntry* ps_entry = nullptr;
    VkPipeline pipeline = VK_NULL_HANDLE;
    uint64_t ns = 0;
  };
  void EnqueueBoolUpgrade(const PipelineKey& key, const VerticesEntry& entry, const SubmissionDraw& p) {
    const uint64_t fingerprint = XXH3_64bits(&key, sizeof(key));
    if (!bool_queued_.insert(fingerprint).second) return;
    BoolJob job;
    job.key = key;
    job.entry = entry;
    job.pass = pass_rp_;
    job.vs_entry = p.vs;
    job.ps_entry = key.ps ? p.ps : nullptr;
    if (!ModulesForKey(key, p, job.vs, job.ps) || job.pass == VK_NULL_HANDLE) {
      ++bool_not_queued_;
      return;
    }
    {
      std::lock_guard<std::mutex> lock(bool_mutex_);
      if (bool_jobs_.size() >= 512) {
        bool_queued_.erase(fingerprint);
        ++bool_not_queued_;
        return;
      }
      bool_jobs_.push_back(std::move(job));
    }
    ++bool_queued_count_;
    if (!bool_thread_.joinable()) bool_thread_ = std::thread([this] { BoolUpgradeLoop(); });
    bool_cv_.notify_one();
  }
  void BoolUpgradeLoop() {
    BackgroundCompileThread("MASSEFFECT bool specialization");
    for (;;) {
      BoolJob job;
      {
        std::unique_lock<std::mutex> lock(bool_mutex_);
        bool_cv_.wait(lock, [this] { return bool_stop_ || !bool_jobs_.empty(); });
        if (bool_stop_) return;
        job = std::move(bool_jobs_.front());
        bool_jobs_.pop_front();
      }
      uint32_t n_colors = 0;
      const auto t0 = std::chrono::steady_clock::now();
      if (CreatePipelineVulkan(job.key, job.entry, job.vs, job.ps, job.pass, false, job.pipeline, n_colors) !=
          VK_SUCCESS)
        job.pipeline = VK_NULL_HANDLE;
      job.ns = uint64_t(std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - t0)
                            .count());
      {
        std::lock_guard<std::mutex> lock(bool_mutex_);
        bool_done_.push_back(std::move(job));
      }
      bool_done_pending_.store(true, std::memory_order_release);
    }
  }
  void DrainBoolUpgrades() {
    std::deque<BoolJob> done;
    {
      std::lock_guard<std::mutex> lock(bool_mutex_);
      done.swap(bool_done_);
      bool_done_pending_.store(false, std::memory_order_relaxed);
    }
    for (BoolJob& job : done) {
      ++bool_compiled_;
      bool_ns_compiled_ += job.ns;
      if (job.pipeline == VK_NULL_HANDLE) {
        ++bool_failed_;
        continue;
      }
      const uint64_t fingerprint = XXH3_64bits(&job.key, sizeof(job.key));
      if (!pipelines_.emplace(fingerprint, std::make_pair(job.key, job.pipeline)).second) {
        dfn_.vkDestroyPipeline(device_, job.pipeline, nullptr);
        continue;
      }
      ++pipelines_no_save_;
      ++pipelines_per_mode_[job.key.fill2 & 3];
      NotePipelineCreated(job.key, job.entry, job.vs_entry, job.ps_entry, true, job.ns);
      ReportShaderStats(job.key, job.entry, job.vs, job.ps, job.vs_entry, job.ps_entry);
    }
  }
  void StopBoolUpgrades() {
    {
      std::lock_guard<std::mutex> lock(bool_mutex_);
      bool_stop_ = true;
    }
    bool_cv_.notify_all();
    if (bool_thread_.joinable()) bool_thread_.join();
    for (BoolJob& job : bool_done_)
      if (job.pipeline != VK_NULL_HANDLE) dfn_.vkDestroyPipeline(device_, job.pipeline, nullptr);
    bool_done_.clear();
  }
  std::mutex bool_mutex_;
  std::condition_variable bool_cv_;
  std::deque<BoolJob> bool_jobs_, bool_done_;
  bool bool_stop_ = false;
  std::atomic<bool> bool_done_pending_{false};
  std::thread bool_thread_;
  std::unordered_set<uint64_t> bool_queued_;
  uint64_t bool_queued_count_ = 0, bool_not_queued_ = 0, bool_compiled_ = 0, bool_failed_ = 0, bool_ns_compiled_ = 0;
  uint64_t bool_fallback_draws_ = 0, bool_spec_too_many_ = 0;
  uint64_t bool_direct_cached_ = 0, bool_direct_compiled_ = 0;
  uint64_t vfetch_unaligned_draws_ = 0;
  std::atomic<size_t> prewarmed_next_{0};
  std::atomic<int> prewarmed_active_{0};
  std::mutex prewarmed_publish_mutex_;
  std::vector<uint8_t> prewarmed_done_flags_;
  std::thread preload_thread_;
  std::atomic<bool> preload_stop_{false};
  bool decided_preload_ = false;
  const ShadersNative* prewarmed_library_ = nullptr;
  uint32_t prewarmed_eds_ = 0;
  bool prewarmed_decided_ = false;
  bool prewarmed_difference_ = false;
  std::chrono::steady_clock::time_point prewarmed_start_{};
  std::chrono::steady_clock::time_point prewarmed_report_{};
  uint64_t prewarmed_previous_changes_ = 0;
  std::atomic<bool> prewarmed_stop_{false};
  std::atomic<bool> prewarmed_finished_{false};
  std::atomic<size_t> prewarmed_until_{0};
  std::atomic<uint32_t> prewarmed_done_{0};
  std::atomic<uint32_t> prewarmed_compiled_{0};
  std::atomic<uint64_t> prewarmed_ns_compiled_{0};
  std::atomic<uint32_t> prewarmed_no_shader_{0};
  std::atomic<uint32_t> prewarmed_other_mode_{0};
  std::atomic<uint32_t> prewarmed_twins_{0};
  std::vector<uint8_t> prewarmed_twin_;
  bool prewarm_bools_off_ = false, prewarm_signs_off_ = false;
  std::unordered_set<uint64_t> prewarmed_keys_;
  std::atomic<uint32_t> prewarmed_failed_{0};
  std::atomic<int32_t> prewarmed_priority_{-1};
  uint32_t prewarmed_counted_ = 0;
  uint64_t prewarmed_ring_ = 0, prewarmed_slow_ring_ = 0, ns_prewarmed_ring_ = 0;
  uint64_t ring_of_list_ = 0, ns_ring_of_list_ = 0;
  uint64_t new_ring_ = 0, ns_new_ring_ = 0, ring_to_list_ = 0;
};

}

std::unique_ptr<DrawsVulkan> DrawsVulkan::Create(const VulkanDevice* vulkan_device,
                                                    rex::memory::Memory* memory,
                                                    ContextTargets* context) {
  if (!vulkan_device || !memory || !context) {
    return nullptr;
  }
  auto draws = std::make_unique<DrawsVulkanImpl>(vulkan_device, memory, context);
  if (!draws->Initialize()) {
    REXLOG_ERROR("[native] C6: could not prepare the native draws");
    return nullptr;
  }
  REXLOG_INFO("[native] C6: native draws prepared");
  return draws;
}

}
