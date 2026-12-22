#include "me_native_system.h"
#include "me_verify.h"
#include "cpu/banjo_enhancements.h"
#include "me_shader_identity.h"
#include "me_shader_candidate_policy.h"
#include "me_native_draw_extent_estimator.h"
#include "me_pm4_runs.h"
#include "me_object_table.h"
#include "me_record_table.h"
#include "me_native_ps_no_kill.h"
#include "me_platform_compat.h"
#include "banjo_ring_split.h"
#include "banjo_records.h"

#include <algorithm>
#include <array>
#include <bitset>
#include <atomic>
#include <thread>
#include <bit>
#include <chrono>
#include <condition_variable>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <deque>
#include <map>
#include <mutex>
#include <new>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include <rex/graphics/xenos.h>
#include <rex/kernel/xboxkrnl/video.h>
#include <rex/logging.h>
#include <rex/memory/utils.h>
#include <rex/system/function_dispatcher.h>
#include <rex/system/kernel_state.h>
#include <rex/system/xmemory.h>
#include <rex/system/xthread.h>
#include <rex/system/xvideo.h>
#include <rex/thread.h>
#include <rex/ui/presenter.h>
#include <rex/ui/vulkan/provider.h>
#include <rex/ui/windowed_app_context.h>
#include <rex/cvar.h>
#if defined(__ARM_NEON)
#include "me_platform_compat.h"
#endif
#include <rex/sys_counters.h>
#define XXH_INLINE_ALL
#include <xxhash.h>
#include <rex/filesystem.h>
#include <rex/graphics/registers.h>

#include "masseffect/masseffect_deferred_recording.h"
#include "masseffect/masseffect_native_targets.h"
#include "masseffect/me_edram_layout.h"
#include "masseffect/masseffect_native_draws.h"
#include "masseffect/masseffect_native_shaders.h"
#include "masseffect/masseffect_shader_library.h"

namespace masseffect::native {
extern const ShadersNative* g_active_library;
}
namespace banjo::renderdoc {
bool Start(const char* path_template);
bool End();
}
extern "C" uint32_t g_banjo_last_reject_cause;
extern "C" bool g_banjo_trace_edram;

REXCVAR_DEFINE_BOOL(banjo_gpu_proof_tess_leftover, true, "Banjo",
                    "Native renderer (non-CPU enhancement): the overwrite proof of a Direct3D Clear treats "
                    "VGT_OUTPUT_PATH_CNTL as the reference renderer does, in force only in the explicit major mode. "
                    "The game leaves it on the tessellator after its water, and every clear after that was drawn as "
                    "an ordinary draw (EDRAM contents carried into it and out of it again)")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_BOOL(banjo_gpu_tiles_once, true, "Banjo",
                    "Native renderer (non-CPU enhancement): the scene's two predicated tile passes are drawn once. "
                    "The first pass draws every draw for both tiles (into the first tile's rows and the rows below "
                    "them in the same host images), copies both at each resolve, and the second pass's draws and "
                    "copies are dropped after being checked against what the first pass made for them. See "
                    "TilesOnce in me_native_system.cpp for the conditions and the one visible difference (effects "
                    "that sample the scene across the tile boundary)")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_BOOL(banjo_gpu_proof_triangle, true, "Banjo",
                    "Native renderer (non-CPU enhancement): one auto-indexed triangle that covers its whole viewport "
                    "or scissor (the game's post-processing and composite passes) is proven to overwrite what it "
                    "writes in full, like a rectangle: the tiles under it are not brought in from their previous "
                    "owner first")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_BOOL(banjo_ring_estimator_reason, true, "Banjo",
                    "Ring thread (CPU enhancement, sa2-nx): the draw-extent estimator keeps its reject reason as a "
                    "pointer to the literal instead of a std::string")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_BOOL(masseffect_vblank_sleep_exact, true, "Mass Effect",
                    "Native renderer: the vblank thread sleeps until the exact next vblank instead of 1 ms steps")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);

REXCVAR_DEFINE_BOOL(banjo_mesa_disk_cache_off, true, "Banjo/Enhancements",
                    "Switch (non-CPU enhancement): turn off Mesa's own on-disk shader cache (sdmc:/.mesa). The "
                    "renderer's pipeline cache file (cache/masseffect_native_pipelines.bin) already keeps the compiled "
                    "pipelines, and Mesa's SD-card writes held a lock the ring thread waited on during compiles")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_BOOL(banjo_gpu_zcull_greater, false, "Banjo/Enhancements",
                    "Switch (non-CPU enhancement, console trial): ask the driver for ZCULL in the GREATER direction "
                    "(NVK_ZCULL=greater), the one Banjo's reversed-depth scene can use. Culling is conservative, so "
                    "the picture should be the same; false = the driver's default direction (less)")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_STRING(banjo_shader_misses, "", "Nuts&Bolts/Graphics",
                      "Folder where the native renderer writes each shader it cannot identify (raw microcode, once), "
                      "to add them to banjo_shaders.mesp later; empty = off (MASSEFFECT_SHADER_DISCOVERY overrides)");
REXCVAR_DEFINE_INT32(banjo_renderdoc_capture_s, 0, "Nuts&Bolts/Graphics",
                     "Diagnostic: this many seconds after the renderer starts, ask RenderDoc (when its layer is loaded) "
                     "to capture one frame into capturas/rdc next to the exe (0 = off)");
REXCVAR_DEFINE_BOOL(banjo_gpu_dead_raster, true, "Banjo",
                    "Native renderer (non-CPU enhancement): a small point-list draw outside the tile passes whose "
                    "site has always been overwritten whole by the next draw that touches a render target runs with "
                    "its target writes off (its vertex shader's memory writes stay): Banjo's particle simulation "
                    "draws before the scene imported 832 EDRAM tiles a frame for nothing. Checked on every use")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_BOOL(banjo_gpu_proof_depth_only, true, "Banjo",
                    "Native renderer (non-CPU enhancement): in the depth-only EDRAM mode a draw's alpha test and "
                    "alpha-to-coverage bits do not stop the overwrite proof (no pixel shader runs there; the "
                    "renderer draws it without a fragment stage). Banjo's loading screen clears depth that way with "
                    "the alpha test left on: the whole depth buffer changed representation twice a frame")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_BOOL(banjo_gpu_rect_split, true, "Banjo",
                    "Native renderer (non-CPU enhancement): an auto-indexed rectangle list of 2 to 8 rectangles (what "
                    "D3D's Clear draws for the part of its area outside whole EDRAM tiles) is drawn as one draw per "
                    "rectangle, so the tiles pulled into the drawn view are those under each rectangle and not all "
                    "of the box around them")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_INT32(banjo_diag_ring_slow_us, 0, "Nuts&Bolts/Graphics",
                     "Diagnostic: the ring thread spins this many microseconds before every draw, so a PC run has the "
                     "console's balance (the ring behind, the game a frame ahead and waiting). 0 = off")
    .range(0, 1000);
REXCVAR_DEFINE_BOOL(banjo_trace_frame_all, false, "Nuts&Bolts/Graphics",
                    "banjo_trace_frame_s lists every draw of the traced frame (with its depth control, colour mask and "
                    "what the overwrite proof made of it), not only the ones into 1280-wide targets or sampling a "
                    "resolve destination.");
REXCVAR_DEFINE_BOOL(banjo_trace_frame_pm4, false, "Nuts&Bolts/Graphics",
                    "banjo_trace_frame_s also lists the structure of the traced frame's command stream: every indirect "
                    "buffer run (address, length, a hash of its words, what it holds) and the ring's own writes of "
                    "the registers a tile pass sets (window offset, scissors, targets, bin select).");
REXCVAR_DEFINE_INT32(banjo_trace_frame_s, 0, "Nuts&Bolts/Graphics",
                     "Diagnostic: this many seconds after the renderer starts, log one whole frame: every resolve, "
                     "every render-target change and every draw that samples a resolve destination (0 = off)");

REXCVAR_DEFINE_STRING(masseffect_coalesced_sha1, "", "Mass Effect",
                      "Local testing: SHA-1 (40 hex digits) of a modified Coalesced.ini (tools/coalesced.py, e.g. "
                      "no-startup-movies) accepted instead of the disc's; the same as MASSEFFECT_COALESCED_SHA1")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_BOOL(masseffect_shaders_index, true, "Mass Effect",
                    "If masseffect_shaders.mesp.idx matches the package, load only that index (entry table and "
                    "original containers) and read each shader's SPIR-V from the package on first use; otherwise, or "
                    "with false, load the whole package as before")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_BOOL(masseffect_native_repeated_identity, true, "Mass Effect",
                    "Native renderer: a shader IM_LOAD identical (same address and microcode) to the stage's current "
                    "program keeps its identification instead of hashing and matching again. false = always")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_BOOL(masseffect_native_edram4_several_rect, true, "Mass Effect",
                    "Native renderer: auto-index rect lists of 2..8 rectangles (D3D Clear of several regions) are "
                    "proven per rectangle, so mode 4 skips the transfers they overwrite. false = only single rects")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_BOOL(masseffect_renderer_native, false,   "Mass Effect",
                    "Switch: use the native renderer (true) or ReXGlue's Xenos emulation (false, needs "
                    "gpu_plugin = \"xenos\")")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_BOOL(masseffect_native_edram4_stencil_inert, true, "Mass Effect",
                    "EDRAM mode 4: a draw whose stencil test is ALWAYS and writes nothing counts as stencil-off "
                    "(full depth overwrite proof; lazy stencil kept where it is)");
REXCVAR_DEFINE_BOOL(masseffect_native_edram4_center_ogl, true, "Mass Effect",
                    "EDRAM mode 4 proofs: honor OpenGL pixel centers (PA_SU_VTX_CNTL.pix_center) instead of always "
                    "assuming D3D centers (which lost the first column/row of full-screen passes)");
REXCVAR_DEFINE_BOOL(masseffect_native_edram4_ps_no_kill, true, "Mass Effect",
                    "EDRAM mode 4 proofs: a pixel shader with no KILL anywhere (fetches and branches allowed) cannot "
                    "discard, not only straight-line ALU shaders");
REXCVAR_DEFINE_BOOL(masseffect_native_edram4_vs_alu, true, "Mass Effect",
                    "EDRAM mode 4 proofs: the rectangle estimator admits vertex shaders that compute the position "
                    "with ALU math and (non-relative) constants, run on the live constant bank");
REXCVAR_DEFINE_BOOL(masseffect_native_edram4_quad_triangles, true, "Mass Effect",
                    "EDRAM mode 4 proofs: a full-screen quad drawn as two triangles (6-vertex list / 4-vertex strip) "
                    "that are exactly an axis-aligned rectangle split on a diagonal is proven like a rectangle");
REXCVAR_DEFINE_BOOL(masseffect_native_edram4_clip_inside, true, "Mass Effect",
                    "EDRAM mode 4 proofs: a rectangle drawn with clipping on (no user planes) and every vertex inside "
                    "the clip volume, with an XY viewport transform, is proven like an unclipped screen-space one");
REXCVAR_DEFINE_BOOL(masseffect_native_registers_table, true, "Mass Effect",
                    "Draw records (game thread -> ring) in a fixed bucket table instead of a std::map: no "
                    "allocation per draw under the shared lock")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_BOOL(masseffect_native_fast_registers, true, "Mass Effect",
                    "Ring: runs of register writes into the constant/fetch range skip the per-word special-register "
                    "checks and bump their generation once per run (exact)");
REXCVAR_DEFINE_BOOL(masseffect_native_identity_memo, true, "Mass Effect",
                    "Shader identification memo by microcode content (type, XXH3, size): a program loaded again "
                    "after others skips the library matching; the draw-time identity guard is unchanged");
REXCVAR_DEFINE_BOOL(masseffect_native_edram4_exact_edges, true, "Mass Effect",
                    "EDRAM mode 4: a proven rectangle whose edges lie exactly on pixel boundaries (D3D pixel "
                    "centers, no window offset, w = 1) bounds the draw by itself, without the 1-pixel pad; the pad "
                    "made syncs transfer whole tile rows/columns the draw never touches");
REXCVAR_DEFINE_BOOL(masseffect_native_edram4_overwrite, true, "Mass Effect",
                    "EDRAM mode 4: skip the ownership transfer of tiles that a proven full-screen rectangle "
                    "overwrites completely (depth ALWAYS without stencil, or opaque full-mask color)");
REXCVAR_DEFINE_BOOL(masseffect_native_flat_identity, false, "Mass Effect",
                    "Ring: shader identity checks (VS fetch-patch match, PS microcode match) memoized in small "
                    "direct-mapped tables keyed by (library entry, load generation) instead of an unordered_map and a "
                    "word-by-word compare per use; exact (pure function of the loaded microcode and the entry)")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_BOOL(masseffect_native_fast_pair, false, "Mass Effect",
                    "Ring: draw/record pairing without the cold cache lines and locks: record start addresses in a "
                    "compact array (the best record of a packet is found in two 32-byte rows), object -> library entry "
                    "through a lock-free table, no draw-queue mutex per unpaired draw, prefetch while draining")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_BOOL(masseffect_native_raw_microcode, false, "Mass Effect",
                    "Ring: IM_LOAD of the same address and size as the last load of that stage compares the guest "
                    "words against a raw copy of the last load (one memcmp) instead of byte-swapping them first; "
                    "exact (the swap is a bijection)")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_BOOL(masseffect_native_pm4_fast, false, "Mass Effect",
                    "Ring: runs of constant/fetch register writes (type 0, SET_CONSTANT2/SET_SHADER_CONSTANTS, "
                    "LOAD_ALU_CONSTANT) are byte-swapped, compared and stored four words at a time with NEON "
                    "straight from the guest words; same register contents and generation bumps")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DECLARE(bool, banjo_cpu_verify);
REXCVAR_DEFINE_BOOL(banjo_vblank_from_display, false, "GPU",
                    "The guest's vblanks follow the display's refreshes (its vsync event), the 60 Hz timer only while "
                    "none comes for 1.5 periods: on the timer the guest's vblank drifted against the display, and 30 fps "
                    "frames came out uneven (fnxf_xiii). Needs a title that follows the display (banjo_display_sync). "
                    "false: the timer, as before")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
namespace rex::graphics {
uint64_t (*g_display_refresh_wait)(uint64_t seen, uint64_t timeout_ns) = nullptr;
}
REXCVAR_DECLARE(bool, masseffect_native_deferred_recording);
REXCVAR_DECLARE(bool, banjo_d3d_api_clear);
REXCVAR_DECLARE(bool, banjo_d3d_api_resolve);
REXCVAR_DEFINE_INT32(banjo_diag_ps_alpha, -1, "Banjo",
                     "Diagnostic (heavy scene shaders, 2026-10-15): for the draws of this pixel shader number, the alpha "
                     "test (RB_COLORCONTROL function and enable, RB_ALPHA_REF) and the pixel constants c12 and c50, "
                     "counted by kind every 10 s. -1 = off")
    .range(-1, 65535);
REXCVAR_DEFINE_INT32(banjo_diag_clear_padding, 0, "Banjo",
                     "Diagnostic for banjo_d3d_api_clear: 1 = the pitch padding and the rest of the last tile row that "
                     "a widened Clear takes are filled with magenta or a depth of 0.37 in the view's image right after "
                     "the clear: anything that read them would show (the picture has to be the same as with the key "
                     "off; compare the halves of banjo_ab_target = 20). 0 = off")
    .range(0, 1);
REXCVAR_DEFINE_BOOL(banjo_ring_registers_in_place, true, "Banjo",
                    "Native renderer (CPU enhancement): a proven rectangle list changes the two registers the proof "
                    "needs in the ring's register file and puts them back, instead of copying the whole register file "
                    "for every rectangle list. Same proof")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_BOOL(banjo_direct_state, false, "Banjo",
                    "Native renderer (CPU enhancement): Direct3D's per-draw state packets become a host record the "
                    "ring applies with the same register functions at the same place in the stream (one NOP packet "
                    "instead of ~14 to parse; tile replays reuse the record; self-checked). Off until measured on the "
                    "console")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_BOOL(banjo_d3d_records, true, "Banjo",
                    "Native renderer (CPU enhancement): every Direct3D call that writes into a command buffer (the draw "
                    "functions, Swap, Resolve, Clear, the tile functions, fences: hooks of tools/d3d/d3d_record_hooks.py) "
                    "has all its packets made into host records the decoder applies; only indirect buffers and "
                    "WAIT_REG_MEM stay PM4 unless banjo_d3d_records_barriers carries them too. Self-checked at the call and by the "
                    "decoder. "
                    "Replaces banjo_direct_state's draw-state records when both are on")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_BOOL(banjo_records_zero_ahead, true, "Banjo",
                    "Native renderer (CPU enhancement, with banjo_d3d_records; from sa2-nx's sa2_api_ring_zero_ahead): "
                    "the ring of records' free space just past its head is made into cache lines of zeros (DC ZVA on "
                    "the Switch: no DRAM read before the records' stores, which the 8 MB ring, four times the L2, "
                    "otherwise costs on every line; a memset on the PC, so the PC tests cover which words are zeroed)")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_BOOL(banjo_d3d_records_barriers, true, "Banjo",
                    "Native renderer (CPU enhancement, with banjo_d3d_records; step 6b): the records carry the indirect "
                    "buffers and WAIT_REG_MEM too, and the decoder applies them from the records, so no PM4 is left in "
                    "Direct3D's segments")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_BOOL(banjo_d3d_records_static, true, "Banjo",
                    "Native renderer (CPU enhancement, with banjo_d3d_records): a buffer without records (Direct3D's "
                    "fixed buffers: per-tile set-up and clears, run before every recorded buffer) that runs twice with "
                    "the same words becomes a record of its own: later runs compare its words with the kept copy and "
                    "apply the operations instead of parsing it")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_BOOL(banjo_d3d_records_native, true, "Banjo",
                    "Native renderer (CPU enhancement, with banjo_d3d_records): the native Direct3D draw path writes "
                    "its records' operations itself as it writes its packets (no decoding of them on the drawing "
                    "threads); what Direct3D's own helpers write in between is decoded. Self-checked against the packets")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_BOOL(banjo_d3d_host_submit, true, "Banjo",
                    "Native renderer (CPU enhancement): Direct3D's kick hands the segments it submits to the decoder "
                    "through a host queue (address, length, ring position): the decoder no longer parses the primary "
                    "ring (only what the kick did not write, as before). Self-checked against the ring's words")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_BOOL(banjo_diag_records_check_all, false, "Banjo",
                    "Diagnostic (PC tests of banjo_d3d_records): every record is checked against its packets at the "
                    "call and again by the decoder, without banjo_cpu_verify (which runs every native draw on a device "
                    "copy, so the native draw path's own records are not made there)")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_INT32(banjo_direct_state_ab_s, 0, "Banjo",
                     "Measurement: the enhancement banjo_ab_target names turns itself off and on every N seconds (at a "
                     "Swap) and the ring timer reports the two halves separately ('ring thread A/B'), so one run gives "
                     "both under the same load and scenes. 0 = no A/B (play)")
    .range(0, 3600)
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_INT32(banjo_ab_target, 1, "Banjo",
                     "banjo_direct_state_ab_s: which enhancement the A/B switches (1 = banjo_direct_state, 2 = "
                     "banjo_ring_edram_memo, 3 = banjo_ring_constants_dedupe, 4 = banjo_gpu_proof_tess_leftover, 5 = "
                     "banjo_gpu_edram4_color_consumer, 6 = banjo_gpu_edram4_alias_by_shape, 7 = "
                     "banjo_gpu_proof_triangle, 8 = banjo_gpu_edram4_copy_batch, 9 = banjo_gpu_tiles_once, 10 = all of "
                     "4 to 9, 11 = banjo_ring_vertex_persistent, 12 = banjo_ring_shader_load_memo, 13 = "
                     "banjo_ring_vertex_epoch, 14 = banjo_gpu_dead_raster, 15 = banjo_gpu_rect_split, 16 = "
                     "masseffect_native_deferred_recording, which has to be on, 17 = banjo_gpu_proof_depth_only, 18 = "
                     "banjo_gpu_edram4_split_tiles, 19 = the native Direct3D draw path, banjo_d3d_native_draw_*, 20 = the "
                     "ring's use of the Clear markers of banjo_d3d_api_clear, 21 = the Resolve markers of banjo_d3d_api_resolve, "
                     "22 = banjo_gpu_skip_dead_draws, 23 = banjo_ring_vertex_lock_rule, 24 = banjo_ring_texture_invalidate_range, 25 = banjo_ring_index_persistent, "
                     "26 = banjo_gpu_early_alpha, 27 = banjo_gpu_texture_signs_per_slot, 28 = banjo_gpu_edram4_clear_merge, 29 = banjo_gpu_vfetch_block, 30 = banjo_gpu_branchless_select, 31 = banjo_gpu_bool_spec, "
                     "32 = banjo_gpu_stencil_fetch_3d, 33 = banjo_gpu_edram4_lean_barriers, 36 = banjo_gpu_resolve_clear_merge, "
                     "37 = banjo_gpu_pred_select, 38 = banjo_gpu_pred_select_ps, 39 = banjo_gpu_tess_grid, 40 = 29 and 37 "
                     "to 39 together, 41 = banjo_ring_core's pin, 42 = (removed: the ring prover), 43 = banjo_ring_decoder, 44 = "
                     "banjo_ring_vs_hash_given, 45 = banjo_d3d_records, 46 = banjo_d3d_records_native, 47 = "
                     "banjo_d3d_host_submit, 48 = (removed: banjo_ring_prover_fine), 49 = banjo_gpu_clamp_cbuf, 50 = "
                     "banjo_gpu_sign_mask_skip, 51 = banjo_gpu_vs_outputs_unwritten, 52 = banjo_gpu_bone_padding, 53 = "
                     "banjo_gpu_robustness_off, 54 = banjo_gpu_edram_checks_cpu, 55 = 49-54 together, "
                     "56 = banjo_gpu_literals_cbuf, "
                     "57 = banjo_gpu_stencil_clear_partial, "
                     "70 = package 26's round together (56-69))")
    .range(1, 70)
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_BOOL(banjo_ring_decoder, true, "Banjo",
                    "Native renderer (CPU enhancement): a decoder thread decodes the game's PM4 (packets, register writes, "
                    "shader identification, the tile passes' bookkeeping) and hands the ring thread, now the executor, "
                    "the draws in stream order with the register pages written since the item before; fences, memory "
                    "writes, interrupts and the read pointer stay the executor's, in stream order. Every 1024th draw "
                    "(every 16th with banjo_cpu_verify) the executor's register file is compared with the decoder's. "
                    "In-run A/B target 43 (the off half: the decoder waits for each item, as one thread did)")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_INT32(banjo_ring_decoder_core, 2, "Banjo",
                     "banjo_ring_decoder: the core the decoder thread is pinned to (-1: the process's whole mask). The "
                     "executor stays on banjo_ring_core's")
    .range(-1, 2)
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_INT32(banjo_ring_core, 1, "Banjo",
                     "Native renderer: the ring thread is pinned to this core (its affinity mask reduced to it). -1 = "
                     "the process's whole mask, as before. In-run A/B target 41 switches between the pin and the "
                     "whole mask")
    .range(-1, 2)
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_BOOL(banjo_ring_wait_vblank, true, "Banjo",
                    "Native renderer (CPU enhancement): a long WAIT_REG_MEM sleeps until the next vblank interrupt or "
                    "submission (or 250 us) instead of polling every 50 us. Same results, fewer wake-ups")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_BOOL(banjo_ring_sync_fences, true, "Banjo",
                    "Native renderer (correctness of the same-frame reuse): fence writes, memory writes and interrupts in "
                    "the stream end the reuse of vertex and index copies made before them")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_BOOL(banjo_ring_shader_load_memo, true, "Banjo",
                    "Native renderer (CPU enhancement): a shader program loaded again from the same address with the "
                    "same words takes its identification from a memo by address (one compare) instead of being copied "
                    "three times and hashed. The first 4096 uses, all in verify mode, are checked against the content "
                    "memo")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_BOOL(banjo_ring_identity_once, true, "Banjo",
                    "Native renderer (CPU enhancement): a draw asks once whether its vertex shader entry matches the "
                    "loaded program (four lookups before). Same answers")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_BOOL(banjo_note_shader_fast, true, "Banjo",
                    "Native renderer (CPU enhancement, sa2-nx): the draw threads' shader-object bookkeeping remembers "
                    "finished objects in one shared table (no thread-local lookup, 8x the slots, fewer mutex takes). "
                    "Same outcome")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_INT32(banjo_direct_state_keep_swaps, 3, "Banjo",
                     "banjo_direct_state: Swaps a record stays in the ring after the ring indexed it (then the side "
                     "store keeps its head while its marker is in the command buffer). 0 = test the side store")
    .range(0, 16)
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_BOOL(banjo_no_draw_pairing, true, "Banjo",
                    "Native renderer (CPU enhancement): skip the Draw* record pairing, which never pairs a draw in "
                    "Banjo (the ring identifies the shaders by itself): no record per draw on the game thread, no "
                    "search per draw on the ring. Same shaders")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_INT32(masseffect_native_verify_n, 2048, "Mass Effect",
                     "Self-check of the switches above: the old and the new path are both evaluated for the first N "
                     "uses and compared; any difference logs DIFFERENCE and turns that switch off. 0 = no check")
    .range(0, 2147483647)
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);

REXCVAR_DEFINE_INT32(masseffect_native_vs_identity_tolerance, 0, "Mass Effect",
                     "Experimental: a vertex shader the ring loaded may differ from its library candidate (same size, "
                     "fetches still checked) in up to N ALU/CF words and still be drawn with that candidate. 0 = "
                     "exact identity (the draw is dropped when no candidate matches, as before). Try 4-16 when the "
                     "log shows 'unresolved draw shader pairs' (e.g. VS CD057930742AFE84, 120 words, one draw per "
                     "frame in the pause menu); see the '[native] VS word diff' lines")
    .range(0, 64)
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);

namespace me::native {
namespace {

namespace xenos = rex::graphics::xenos;
using rex::X_STATUS;
using Clock = std::chrono::steady_clock;

constexpr uint32_t kMmioBase = 0x7FC80000;
constexpr uint32_t kMmioMask = 0xFFFF0000;
constexpr uint32_t kMmioSize = 0x0000FFFF;
constexpr uint32_t kRegisterCount = 0x5003;
constexpr uint32_t kRegCpRbWptr = 0x01C5;
constexpr uint32_t kRegScratchUmsk = 0x01DC;
constexpr uint32_t kRegScratchAddr = 0x01DD;
constexpr uint32_t kRegScratch0 = 0x0578;
constexpr uint32_t kRegScratch7 = 0x057F;
constexpr uint32_t kRegCoherStatusHost = 0x0A31;
constexpr uint32_t kRegRbEdramTiming = 0x0F00;
constexpr uint32_t kRegRbBcControl = 0x0F01;
constexpr uint32_t kRegGammaFirst = 0x1921;
constexpr uint32_t kRegGammaIndex = 0x1922;
constexpr uint32_t kRegGammaSequential = 0x1923;
constexpr uint32_t kRegGamma30 = 0x1925;
constexpr uint32_t kRegGammaMask = 0x1927;
constexpr uint32_t kRegGammaLast = 0x1927;
constexpr uint32_t kRegD1ModeVCounter = 0x194C;
constexpr uint32_t kRegD1ModeVblankVlineStatus = 0x1951;
constexpr uint32_t kRegD1ModeViewportSize = 0x1961;
constexpr uint32_t kRegVgtEventInitiator = 0x21F9;
constexpr uint32_t kRegVgtDmaBase = 0x21FA;
constexpr uint32_t kRegVgtDmaSize = 0x21FB;
constexpr uint32_t kRegVgtDrawInitiator = 0x21FC;
constexpr uint32_t kRegRbModeControl = 0x2208;
constexpr uint32_t kRegRbSampleCountAddr = 0x2325;
constexpr int kMaxIndirectDepth = 4;
constexpr auto kWaitRegMemMax = std::chrono::milliseconds(200);
constexpr uint16_t kExtentMax = 2048 >> 3;
constexpr uint32_t kRegViewportFirst = 0x2080;
constexpr uint32_t kRegViewportLast = 0x2302;
constexpr uint32_t kRegFetchFirst = 0x4800;
constexpr uint32_t kRegFetchLast = 0x48BF;
inline bool IsViewportRegister(uint32_t i) {
  if (i - kRegViewportFirst > kRegViewportLast - kRegViewportFirst) return false;
  return i <= 0x2082 || (i >= 0x210F && i <= 0x2114) || (i >= 0x2204 && i <= 0x2206) || i == 0x2302;
}

thread_local bool t_decoder = false;

struct Reader {
  const uint8_t* base = nullptr;
  uint32_t physical = 0;
  uint32_t mask = 0;
  uint32_t pos = 0;
  uint32_t end = 0;
  uint32_t Pending() const { return mask ? ((end - pos) & mask) : (end - pos); }
  uint32_t Peek() const { return rex::memory::load_and_swap<uint32_t>(base + size_t(pos) * 4); }
  uint32_t Read() {
    const uint32_t v = Peek();
    Advance(1);
    return v;
  }
  void Advance(uint32_t words) { pos = mask ? ((pos + words) & mask) : (pos + words); }
};

bool Compare(uint32_t info, uint32_t value, uint32_t ref) {
  switch (info & 0x7) {
    case 0x0: return false;
    case 0x1: return value < ref;
    case 0x2: return value <= ref;
    case 0x3: return value == ref;
    case 0x4: return value != ref;
    case 0x5: return value >= ref;
    case 0x6: return value > ref;
    default: return true;
  }
}

std::mutex g_by_address_mutex;
std::unordered_map<uint32_t, const masseffect::native::ShaderEntry*> g_by_address;
std::unordered_set<uint32_t> g_objects_seen;
std::unordered_map<uint64_t, const masseffect::native::ShaderEntry*> g_by_code;
std::unordered_set<uint32_t> g_code_mapped;
std::unordered_map<uint32_t, const masseffect::native::ShaderEntry*> g_entry_of_object;
uint64_t g_code_conflicts = 0;

ObjectEntryTable<const masseffect::native::ShaderEntry*> g_objects;
inline void PublishObject(uint32_t object, const masseffect::native::ShaderEntry* entry) { g_objects.Publish(object, entry); }
inline bool LookupObject(uint32_t object, const masseffect::native::ShaderEntry*& entry) { return g_objects.Lookup(object, entry); }

struct DrawRecord {
  uint32_t type, r5, r6, r7, vs, ps;
  uint32_t start = 0;
};

uint32_t CountForPrimitives(uint32_t type, uint32_t prims) {
  switch (type) {
    case 1: return prims;
    case 2: return prims * 2;
    case 3: return prims + 1;
    case 4: return prims * 3;
    case 5: case 6: return prims + 2;
    case 8: return prims * 3;
    case 13: return prims * 4;
    default: return prims;
  }
}
std::mutex g_draw_mutex;
std::deque<DrawRecord> g_draw_queue;
std::map<uint32_t, DrawRecord> g_draw_by_address;
DrawRecordTable<DrawRecord> g_records;
using DrawRecordSlot = DrawRecordTable<DrawRecord>::Slot;
bool RecordTable() {
  static const bool table = REXCVAR_GET(masseffect_native_registers_table);
  return table;
}
struct QueuedRecord {
  std::atomic<uint64_t> sequence{0};
  DrawRecord record;
  uint32_t start = 0;
};
constexpr uint64_t kRecordQueueSize = 16384;
std::vector<QueuedRecord> g_record_queue(kRecordQueueSize);
std::atomic<uint64_t> g_record_queue_tail{0};
uint64_t g_record_queue_head = 0;
bool g_record_queue_ready = [] {
  for (uint64_t i = 0; i < kRecordQueueSize; ++i) g_record_queue[i].sequence.store(i, std::memory_order_relaxed);
  return true;
}();

bool g_record_fast = false;

void InsertRecordInTable(DrawRecord&& record, uint32_t start) {
  g_records.Insert(std::move(record), start, g_record_fast);
}

void PushRecord(DrawRecord&& record, uint32_t start) {
  uint64_t pos = g_record_queue_tail.load(std::memory_order_relaxed);
  for (;;) {
    QueuedRecord& q = g_record_queue[pos & (kRecordQueueSize - 1)];
    const uint64_t seq = q.sequence.load(std::memory_order_acquire);
    if (seq == pos) {
      if (g_record_queue_tail.compare_exchange_weak(pos, pos + 1, std::memory_order_relaxed)) {
        q.record = std::move(record);
        q.start = start;
        q.sequence.store(pos + 1, std::memory_order_release);
        return;
      }
    } else if (seq < pos) {
      std::this_thread::yield();
      pos = g_record_queue_tail.load(std::memory_order_relaxed);
    } else {
      pos = g_record_queue_tail.load(std::memory_order_relaxed);
    }
  }
}

void DrainRecords() {
  for (;;) {
    QueuedRecord& q = g_record_queue[g_record_queue_head & (kRecordQueueSize - 1)];
    if (q.sequence.load(std::memory_order_acquire) != g_record_queue_head + 1) return;
    if (g_record_fast) {
      __builtin_prefetch(&g_record_queue[(g_record_queue_head + 1) & (kRecordQueueSize - 1)]);
      __builtin_prefetch(&g_record_queue[(g_record_queue_head + 2) & (kRecordQueueSize - 1)]);
    }
    InsertRecordInTable(std::move(q.record), q.start);
    q.sequence.store(g_record_queue_head + kRecordQueueSize, std::memory_order_release);
    ++g_record_queue_head;
  }
}
std::atomic<bool> g_native_active{false};
std::atomic<uint64_t> g_draw_records{0};
bool g_no_pairing = false;
bool g_no_pairing_check = false;

namespace direct {
using namespace banjo::records;
uint64_t g_keep_swaps = 3;
constexpr uint32_t kRingWords = 1u << 21;
constexpr size_t kKeptMax = size_t(1) << 20;
std::atomic<bool> g_on{false};
bool g_verify_all = false;
std::atomic<uint64_t> g_wptr_writes{0};
std::atomic<bool> g_marking{false};
alignas(64) std::atomic_flag g_producing = ATOMIC_FLAG_INIT;
alignas(64) std::atomic<uint64_t> g_head{0};
alignas(64) std::atomic<uint64_t> g_tail{0};
alignas(64) uint32_t g_seq = 0;
struct AlignedFree {
  void operator()(uint32_t* p) const { ::operator delete[](p, std::align_val_t(4096)); }
};
std::unique_ptr<uint32_t[], AlignedFree> g_ring;
std::atomic<bool> g_kept_full{false};
std::atomic<int32_t> g_checks_left{4096};
std::atomic<bool> g_failed{false};
std::atomic<uint64_t> g_converted{0}, g_words_covered{0}, g_skip_submitted{0}, g_skip_unknown{0}, g_skip_small{0},
    g_skip_nop_head{0}, g_skip_no_draw{0}, g_skip_segment{0}, g_skip_full{0}, g_skip_busy{0}, g_checked{0},
    g_kick_waits{0};
std::atomic<uint32_t> g_unknown_opcode{0};
struct Span {
  std::atomic<uint32_t> lo{0xFFFFFFFFu}, hi{0};
  void Note(uint32_t a) {
    if (a < lo.load(std::memory_order_relaxed)) lo.store(a, std::memory_order_relaxed);
    if (a > hi.load(std::memory_order_relaxed)) hi.store(a, std::memory_order_relaxed);
  }
};
Span g_span_converted, g_span_ib[3];
std::atomic<uint32_t> g_devices[4] = {};
std::atomic<uint64_t> g_device_draws[4] = {};
inline void Bump(std::atomic<uint64_t>& c, uint64_t n) { c.store(c.load(std::memory_order_relaxed) + n, std::memory_order_relaxed); }

inline uint8_t* Guest(uint8_t* base, uint32_t address) {
#if defined(_WIN32)
  return base + address + (address >= 0xE0000000u ? 0x1000u : 0u);
#else
  return base + address;
#endif
}

inline uint32_t Physical(uint32_t address) {
  return (address & 0x1FFFFFFFu) + (address >= 0xE0000000u ? 0x1000u : 0u);
}

inline bool Carried(uint32_t opcode) {
  switch (opcode) {
    case xenos::PM4_NOP:
    case xenos::PM4_IM_LOAD:
    case xenos::PM4_IM_LOAD_IMMEDIATE:
    case xenos::PM4_SET_CONSTANT:
    case xenos::PM4_SET_CONSTANT2:
    case xenos::PM4_SET_SHADER_CONSTANTS:
    case xenos::PM4_LOAD_ALU_CONSTANT:
    case xenos::PM4_INVALIDATE_STATE:
    case xenos::PM4_WAIT_REG_MEM:
    case xenos::PM4_REG_RMW:
    case xenos::PM4_EVENT_WRITE:
      return true;
    default:
      return ByReference(opcode);
  }
}
inline bool IsDraw(uint32_t opcode) {
  return opcode == xenos::PM4_DRAW_INDX || opcode == xenos::PM4_DRAW_INDX_2 || opcode == xenos::PM4_DRAW_INDX_BIN ||
         opcode == xenos::PM4_DRAW_INDX_2_BIN;
}

enum class Decode { kOk, kUnknown, kNopHead, kPartial };
inline Decode DecodeRegion(const uint8_t* src, uint32_t physical, uint32_t words, uint32_t* out, uint32_t& ops,
                           uint32_t& region, bool& draw) {
  uint32_t* const out_start = out;
  draw = false;
  uint32_t i = 0;
  while (i < words) {
    const uint8_t* const hp = src + size_t(i) * 4;
    const uint32_t h = rex::memory::load_and_swap<uint32_t>(hp);
    const uint32_t type = h >> 30;
    if (type == 0) {
      if (!h) { ++i; continue; }
      const uint32_t count = ((h >> 16) & 0x3FFF) + 1;
      if (i + 1 + count > words) return Decode::kPartial;
      *out++ = ((h >> 15) & 1 ? kRunSingle : kRun) | (count << 8);
      *out++ = h & 0x7FFF;
      SwapWords(out, hp + 4, count);
      out += count;
      i += 1 + count;
    } else if (type == 1) {
      if (i + 3 > words) return Decode::kPartial;
      *out++ = kType1;
      *out++ = h;
      SwapWords(out, hp + 4, 2);
      out += 2;
      i += 3;
    } else if (type == 2) {
      ++i;
    } else {
      const uint32_t opcode = (h >> 8) & 0x7F, count = ((h >> 16) & 0x3FFF) + 1;
      if (IsDraw(opcode)) {
        draw = true;
        break;
      }
      if ((h & 1) || !Carried(opcode)) {
        g_unknown_opcode.store(opcode, std::memory_order_relaxed);
        return Decode::kUnknown;
      }
      if (i + 1 + count > words) return Decode::kPartial;
      if (opcode == xenos::PM4_NOP) {
        if (i < 3) return Decode::kNopHead;
        i += 1 + count;
        continue;
      }
      if (ByReference(opcode)) {
        if (i < 3) return Decode::kNopHead;
        *out++ = kType3Ref | (count << 8);
        *out++ = h;
        *out++ = physical + i * 4;
        i += 1 + count;
        continue;
      }
      *out++ = kType3 | (count << 8);
      *out++ = h;
      *out++ = (physical + i * 4) & 0x1FFFFFFFu;
      std::memcpy(out, hp + 4, size_t(count) * 4);
      out += count;
      i += 1 + count;
    }
  }
  ops = uint32_t(out - out_start);
  region = i;
  return Decode::kOk;
}

constexpr uint32_t kMaxPieces = 64;
std::atomic<bool> g_whole{false};
std::atomic<uint32_t> g_main_device{0};
std::atomic<uint64_t> g_calls_converted{0}, g_pieces{0}, g_words_barrier{0}, g_words_head{0}, g_words_small{0},
    g_words_partial{0}, g_calls_nested{0}, g_calls_empty{0}, g_words_capped{0}, g_calls_switched{0},
    g_calls_overlapped{0}, g_parts_converted{0};
constexpr uint32_t kDiagSlots = 1u << 16;
std::vector<uint32_t> g_diag_writer;
std::vector<std::array<uint32_t, 48>> g_diag_words;
uint32_t g_big_logged = 0;
std::atomic<bool> g_native_ops{false};
bool g_zero_ahead = false;
uint64_t g_ready = 0;
constexpr uint32_t kReadyAheadWords = 2048;
inline uint32_t ZeroBlockWords() {
#if defined(__aarch64__)
  static const uint32_t words = [] {
    uint64_t id;
    asm volatile("mrs %0, dczid_el0" : "=r"(id));
    return (id & 16) ? 0u : (1u << (id & 15));
  }();
  return words;
#else
  return 16;
#endif
}
inline void ZeroBlock(uint32_t* p, uint32_t words) {
#if defined(__aarch64__)
  (void)words;
  asm volatile("dc zva, %0" : : "r"(p) : "memory");
#else
  const uintptr_t block = uintptr_t(words) * 4;
  std::memset(reinterpret_cast<void*>(reinterpret_cast<uintptr_t>(p) & ~(block - 1)), 0, block);
#endif
}
inline void ReadyAhead(uint64_t head) {
  const uint32_t block = ZeroBlockWords();
  if (!block) return;
  if (reinterpret_cast<uintptr_t>(g_ring.get()) & (uintptr_t(block) * 4 - 1)) [[unlikely]] {
    g_zero_ahead = false;
    REXLOG_ERROR("[native] banjo_records_zero_ahead: the ring of records is not {}-byte aligned; off", block * 4);
    return;
  }
  constexpr uint64_t mask = kRingWords - 1;
  const uint64_t limit = std::min(head + kReadyAheadWords, g_tail.load(std::memory_order_acquire) + kRingWords);
  uint64_t from = std::max(g_ready, (head + block - 1) & ~uint64_t(block - 1));
  if (g_verify_all && from < head) [[unlikely]] {
    ::me::native::VerifyDifference();
    REXLOG_ERROR("[native] DIFFERENCE: banjo_records_zero_ahead would zero word {} below the head {}", from, head);
    g_zero_ahead = false;
    return;
  }
  for (; from + block <= limit; from += block) ZeroBlock(&g_ring[from & mask], block);
  g_ready = std::max(g_ready, from);
}
std::atomic<bool> g_native_failed{false};
std::unique_ptr<uint32_t[]> g_staging[8];
std::atomic<uint64_t> g_native_records{0}, g_native_fallbacks{0}, g_native_checked{0};

}

namespace submit {
struct Entry {
  uint32_t at, after;
  uint32_t address, length;
  uint32_t kind;
};
constexpr uint32_t kOps = 1u << 16;
uint32_t g_ops[kOps];
uint64_t g_ops_head = 0;
alignas(64) std::atomic<uint64_t> g_ops_tail{0};
constexpr uint32_t kQueue = 4096;
constexpr uint32_t kPending = 256;
std::atomic<bool> g_on{false}, g_failed{false};
Entry g_queue[kQueue];
alignas(64) std::atomic<uint64_t> g_head{0};
alignas(64) std::atomic<uint64_t> g_tail{0};
struct Pending {
  bool on = false;
  uint32_t wptr = 0, count = 0;
  Entry entries[kPending];
};
thread_local Pending* t_pending = nullptr;
alignas(64) std::atomic_flag g_producer = ATOMIC_FLAG_INIT;
struct ProducerLock {
  ProducerLock() {
    while (g_producer.test_and_set(std::memory_order_acquire)) rex::thread::MaybeYield();
  }
  ~ProducerLock() { g_producer.clear(std::memory_order_release); }
};
std::atomic<uint64_t> g_kicks{0}, g_queued{0}, g_unpredicted{0}, g_full{0}, g_other_path{0}, g_words_queued{0},
    g_words_left{0};
}

uint64_t CodeHash(const uint8_t* big_endian, uint32_t words) {
  std::vector<uint32_t> host(words);
  for (uint32_t i = 0; i < words; ++i) host[i] = rex::memory::load_and_swap<uint32_t>(big_endian + i * 4);
  return XXH3_64bits(host.data(), host.size() * sizeof(uint32_t));
}

std::unordered_map<uint64_t, const masseffect::native::ShaderEntry*> g_library_by_code;

bool OriginalMicrocode(const masseffect::native::ShaderEntry& entry, uint32_t& virtual_size,
                       uint32_t& offset, uint32_t& bytes, std::vector<uint32_t>* words = nullptr) {
  if (!entry.shader || entry.shader->original.size() < 28) return false;
  const auto& o = entry.shader->original;
  virtual_size = rex::memory::load_and_swap<uint32_t>(o.data() + 4);
  const uint32_t shader_header = rex::memory::load_and_swap<uint32_t>(o.data() + 24);
  if (virtual_size > o.size() || shader_header + 8 > virtual_size) return false;
  offset = rex::memory::load_and_swap<uint32_t>(o.data() + shader_header);
  bytes = rex::memory::load_and_swap<uint32_t>(o.data() + shader_header + 4);
  if (!bytes || (bytes & 3) || size_t(virtual_size) + offset + bytes > o.size()) return false;
  if (words) {
    words->resize(bytes / 4);
    for (size_t i = 0; i < words->size(); ++i) {
      (*words)[i] = rex::memory::load_and_swap<uint32_t>(o.data() + virtual_size + offset + i * 4);
    }
  }
  return true;
}

void DumpMissingImmediate(const masseffect::native::ShadersNative& library, bool vertex,
                          const std::vector<uint32_t>& microcode) {
  const char* folder = std::getenv("MASSEFFECT_SHADER_MISSING");
  if (!folder || !*folder || microcode.empty()) return;
  const uint64_t code_hash = XXH3_64bits(microcode.data(), microcode.size() * sizeof(uint32_t)) ^
                             (vertex ? 1ull : 0ull);
  static std::mutex mutex;
  static std::unordered_set<uint64_t> dumped;
  std::lock_guard<std::mutex> lock(mutex);
  if (!dumped.insert(code_hash).second) return;

  const masseffect::native::ShaderEntry* best = nullptr;
  uint64_t best_score = UINT64_MAX;
  uint32_t best_vsize = 0, best_offset = 0, best_bytes = 0, best_different = 0;
  for (uint32_t n = 0;; ++n) {
    const auto* candidate = library.PerNumber(n);
    if (!candidate) break;
    if (candidate->vertices != vertex || !candidate->binding_per_register) continue;
    uint32_t vsize = 0, offset = 0, bytes = 0;
    std::vector<uint32_t> original;
    if (!OriginalMicrocode(*candidate, vsize, offset, bytes, &original) ||
        original.size() != microcode.size()) {
      continue;
    }
    uint32_t different = 0;
    uint64_t bits = 0;
    for (size_t i = 0; i < original.size(); ++i) {
      const uint32_t delta = original[i] ^ microcode[i];
      different += delta != 0;
      bits += std::popcount(delta);
    }
    const uint64_t score = uint64_t(different) * 1000 + bits;
    if (score < best_score) {
      best = candidate;
      best_score = score;
      best_vsize = vsize;
      best_offset = offset;
      best_bytes = bytes;
      best_different = different;
    }
  }
  if (!best || !best->shader) {
    REXLOG_WARN("[native] no internal {} template for an immediate shader of {} words",
                vertex ? "VS" : "PS", microcode.size());
    return;
  }
  std::vector<uint8_t> container = best->shader->original;
  for (size_t i = 0; i < microcode.size(); ++i) {
    rex::memory::store_and_swap<uint32_t>(container.data() + best_vsize + best_offset + i * 4,
                                          microcode[i]);
  }
  std::error_code ec;
  std::filesystem::create_directories(folder, ec);
  const uint64_t h = XXH3_64bits(container.data(), container.size());
  const auto path = std::filesystem::path(folder) /
                    fmt::format("{}_{:016x}.bin", vertex ? "vs" : "ps", h);
  if (std::FILE* f = std::fopen(path.string().c_str(), "wb")) {
    std::fwrite(container.data(), 1, container.size(), f);
    std::fclose(f);
    REXLOG_INFO("[native] immediate {} variant kept: {} (template n{}, {} of {} words changed)",
                vertex ? "VS" : "PS", path.string(), best->number, best_different,
                best_bytes / 4);
  }
}

void DumpRawMicrocode(bool vertex, uint32_t address, const std::vector<uint32_t>& microcode) {
  static const std::string folder_value = [] {
    const char* env = std::getenv("MASSEFFECT_SHADER_DISCOVERY");
    return std::string(env && *env ? env : REXCVAR_GET(banjo_shader_misses).c_str());
  }();
  const char* const folder = folder_value.c_str();
  if (!*folder || microcode.empty()) return;
  const uint64_t hash = XXH3_64bits(microcode.data(), microcode.size() * sizeof(uint32_t));
  const uint64_t key = hash ^ (vertex ? 1ull : 0ull);
  static std::mutex mutex;
  static std::unordered_set<uint64_t> dumped;
  std::lock_guard<std::mutex> lock(mutex);
  if (!dumped.insert(key).second) return;

  std::error_code ec;
  std::filesystem::create_directories(folder, ec);
  const std::string stem = fmt::format("{}_{:016x}", vertex ? "vs" : "ps", hash);
  const auto raw_path = std::filesystem::path(folder) / (stem + ".ucode");
  if (std::FILE* f = std::fopen(raw_path.string().c_str(), "wb")) {
    for (uint32_t word : microcode) {
      uint8_t bytes[4] = {uint8_t(word >> 24), uint8_t(word >> 16), uint8_t(word >> 8),
                          uint8_t(word)};
      std::fwrite(bytes, 1, sizeof(bytes), f);
    }
    std::fclose(f);
  }
  const auto text_path = std::filesystem::path(folder) / (stem + ".txt");
  if (std::FILE* f = std::fopen(text_path.string().c_str(), "w")) {
    std::fprintf(f, "stage=%s\naddress=%08X\nwords=%zu\nhash=%016llX\n", vertex ? "vs" : "ps",
                 address, microcode.size(), static_cast<unsigned long long>(hash));
    for (size_t i = 0; i < microcode.size(); ++i) std::fprintf(f, "%04zu %08X\n", i, microcode[i]);
    std::fclose(f);
  }
  REXLOG_INFO("[native] raw unidentified {} kept: {} ({} words)", vertex ? "VS" : "PS",
              raw_path.string(), microcode.size());
}

void BuildLibraryCodeIndex(const masseffect::native::ShadersNative& library) {
  std::unordered_set<uint64_t> shared;
  auto register_link_score = [](const masseffect::native::ShaderEntry* e) {
    if (!e || !e->binding_per_register || !e->shader) return uint32_t(0);
    if (!e->vertices && e->shader->original.size() >= 28) {
      const auto& o = e->shader->original;
      const uint32_t vsize = rex::memory::load_and_swap<uint32_t>(o.data() + 4);
      const uint32_t sh = rex::memory::load_and_swap<uint32_t>(o.data() + 24);
      if (sh <= vsize && vsize - sh >= 32 + 16 * 4) return uint32_t(3);
    }
    return uint32_t(2);
  };
  for (uint32_t n = 0;; ++n) {
    const masseffect::native::ShaderEntry* e = library.PerNumber(n);
    if (!e) break;
    if (!e->shader) continue;
    const auto& o = e->shader->original;
    if (o.size() < 28) continue;
    const uint32_t vsize = rex::memory::load_and_swap<uint32_t>(o.data() + 4);
    const uint32_t sh = rex::memory::load_and_swap<uint32_t>(o.data() + 24);
    if (sh + 8 > vsize || vsize > o.size()) continue;
    const uint32_t off = rex::memory::load_and_swap<uint32_t>(o.data() + sh);
    const uint32_t bytes = rex::memory::load_and_swap<uint32_t>(o.data() + sh + 4);
    if (size_t(vsize) + off + bytes > o.size() || !bytes) continue;
    const uint64_t h = CodeHash(o.data() + vsize + off, bytes / 4) ^ (e->vertices ? 1 : 0);
    auto [slot, inserted] = g_library_by_code.emplace(h, e);
    if (!inserted) {
      shared.insert(h);
      if (register_link_score(e) > register_link_score(slot->second)) slot->second = e;
    }
  }
  REXLOG_INFO("[native] library microcode index: {} entries, {} shared by more than one container",
              g_library_by_code.size(), shared.size());
}

const masseffect::native::ShaderEntry* ByCode(const std::vector<uint32_t>& microcode, bool vertex,
    const masseffect::native::ShaderEntry** observed = nullptr) {
  const uint64_t h = XXH3_64bits(microcode.data(), microcode.size() * sizeof(uint32_t));
  const masseffect::native::ShaderEntry* entry = nullptr;
  {
    std::lock_guard<std::mutex> lock(g_by_address_mutex);
    auto it = g_by_code.find(h);
    if (it != g_by_code.end()) entry = it->second;
  }
  if (!entry) {
    auto it = g_library_by_code.find(h ^ (vertex ? 1 : 0));
    if (it != g_library_by_code.end()) entry = it->second;
  }
  if (observed) *observed = entry;
  if (!entry) return nullptr;
  if (vertex) return entry->vertices ? entry : nullptr;
  if (!PixelShaderIdentityMatches(
      {ShaderIdentityStage::Pixel, microcode},
      {entry->vertices ? ShaderIdentityStage::Vertex : ShaderIdentityStage::Pixel,
       entry->microcode})) return nullptr;
  return entry;
}
std::atomic<const masseffect::native::ShadersNative*> g_library{nullptr};
std::unordered_map<uint64_t, const masseffect::native::ShaderEntry*> g_vs_by_virtual;
bool g_vs_by_virtual_built = false;

void BuildVirtualIndex(const masseffect::native::ShadersNative* library) {
  std::unordered_set<uint64_t> shared;
  for (uint32_t n = 0;; ++n) {
    const masseffect::native::ShaderEntry* e = library->PerNumber(n);
    if (!e) break;
    if (!e->vertices || !e->shader || e->shader->original.size() < 8) continue;
    const auto& o = e->shader->original;
    const uint32_t vsize = rex::memory::load_and_swap<uint32_t>(o.data() + 4);
    if (vsize > o.size()) continue;
    const uint64_t h = XXH3_64bits(o.data(), vsize);
    if (!g_vs_by_virtual.emplace(h, e).second) shared.insert(h);
  }
  for (uint64_t h : shared) g_vs_by_virtual.erase(h);
  g_vs_by_virtual_built = true;
}

const masseffect::native::ShaderEntry* ByAddress(uint32_t physical) {
  std::lock_guard<std::mutex> lock(g_by_address_mutex);
  auto it = g_by_address.find(physical);
  return it == g_by_address.end() ? nullptr : it->second;
}

class NativeGraphicsSystem final : public rex::system::IGraphicsSystem {
 public:
  NativeGraphicsSystem() : registers_(kRegisterCount, 0) {}
  ~NativeGraphicsSystem() override { Shutdown(); }

  X_STATUS SetupPresentation(rex::ui::WindowedAppContext* app_context) override {
    if (presenter_) return X_STATUS_SUCCESS;
    app_context_ = app_context;
    if (!provider_) {
      rex::cvar::SetFlagByName("vulkan_native_shader_features", "true");
      provider_ = rex::ui::vulkan::VulkanProvider::Create(true, true);
      if (!provider_) {
        REXLOG_ERROR("[native] could not create the Vulkan device");
        return X_STATUS_UNSUCCESSFUL;
      }
    }
    auto create = [this]() { presenter_ = provider_->CreatePresenter(); };
    if (app_context_) {
      app_context_->CallInUIThreadSynchronous(create);
    } else {
      create();
    }
    if (!presenter_) {
      REXLOG_ERROR("[native] could not create the presenter");
      return X_STATUS_UNSUCCESSFUL;
    }
    REXLOG_INFO("[native] native graphics system: no Xenos emulation");
    return X_STATUS_SUCCESS;
  }

  X_STATUS SetupGuestGpu(rex::runtime::FunctionDispatcher* dispatcher,
                         rex::system::KernelState* kernel_state) override {
    dispatcher_ = dispatcher;
    kernel_state_ = kernel_state;
    memory_ = dispatcher->memory();
    if (!mmio_registered_) {
      mmio_registered_ = memory_->AddVirtualMappedRange(kMmioBase, kMmioMask, kMmioSize, this,
                                                        &MmioRead, &MmioWrite);
      if (!mmio_registered_) {
        REXLOG_ERROR("[native] could not register the GPU MMIO range");
        return X_STATUS_UNSUCCESSFUL;
      }
    }
    if (active_.exchange(true)) return X_STATUS_SUCCESS;
    g_vs_identity_alu_tolerance.store(uint32_t(REXCVAR_GET(masseffect_native_vs_identity_tolerance)),
                                      std::memory_order_relaxed);
    identity_flat_ = REXCVAR_GET(masseffect_native_flat_identity);
    g_record_fast = pairing_fast_ = REXCVAR_GET(masseffect_native_fast_pair);
    raw_microcode_ = REXCVAR_GET(masseffect_native_raw_microcode);
    pm4_fast_ = REXCVAR_GET(masseffect_native_pm4_fast);
    check_identity_ = check_pairing_ = check_raw_ = check_pm4_ = check_objects_ =
        uint32_t(std::max<int32_t>(0, REXCVAR_GET(masseffect_native_verify_n)));
    verify_initial_ = check_identity_;
    ab_seconds_ = REXCVAR_GET(banjo_direct_state_ab_s);
    ab_target_ = REXCVAR_GET(banjo_ab_target);
    const bool records_whole = banjo::EnhancementActive(banjo::EnhancementGroup::kCpu, REXCVAR_GET(banjo_d3d_records));
    const bool records_draw_state =
        !records_whole && banjo::EnhancementActive(banjo::EnhancementGroup::kCpu, REXCVAR_GET(banjo_direct_state));
    dead_.key = banjo::EnhancementActive(banjo::EnhancementGroup::kNonCpu, REXCVAR_GET(banjo_gpu_dead_raster)) &&
                !records_draw_state;
    if (raw_microcode_ && REXCVAR_GET(masseffect_native_identity_memo) &&
        REXCVAR_GET(masseffect_native_repeated_identity) &&
        banjo::EnhancementActive(banjo::EnhancementGroup::kCpu, REXCVAR_GET(banjo_ring_shader_load_memo))) {
      load_memo_.resize(kLoadMemoSlots);
    }
    tiles_.key = banjo::EnhancementActive(banjo::EnhancementGroup::kNonCpu, REXCVAR_GET(banjo_gpu_tiles_once)) &&
                 !records_draw_state;
    ab_switched_ = Clock::now();
    g_no_pairing = banjo::EnhancementActive(banjo::EnhancementGroup::kCpu, REXCVAR_GET(banjo_no_draw_pairing));
    wait_vblank_ = banjo::EnhancementActive(banjo::EnhancementGroup::kCpu, REXCVAR_GET(banjo_ring_wait_vblank));
    sync_fences_ = REXCVAR_GET(banjo_ring_sync_fences);
    g_no_pairing_check = g_no_pairing && REXCVAR_GET(banjo_cpu_verify);
    direct::g_verify_all = REXCVAR_GET(banjo_cpu_verify) || REXCVAR_GET(banjo_diag_records_check_all);
    direct_check_ = int32_t(check_identity_);
    if (banjo::EnhancementActive(banjo::EnhancementGroup::kCpu, REXCVAR_GET(banjo_d3d_host_submit))) {
      host_submit_ = true;
      submit_verify_ = REXCVAR_GET(banjo_cpu_verify) || REXCVAR_GET(banjo_diag_records_check_all);
      submit::g_on.store(true, std::memory_order_release);
    }
    if (records_whole || records_draw_state) {
      direct::g_ring.reset(new (std::align_val_t(4096)) uint32_t[direct::kRingWords]());
      direct::g_whole.store(records_whole, std::memory_order_relaxed);
      static_on_ = records_whole &&
                   banjo::EnhancementActive(banjo::EnhancementGroup::kCpu, REXCVAR_GET(banjo_d3d_records_static));
      banjo::records::g_barriers_in_records.store(
          records_whole && banjo::EnhancementActive(banjo::EnhancementGroup::kCpu, REXCVAR_GET(banjo_d3d_records_barriers)),
          std::memory_order_relaxed);
      if (direct::g_verify_all) {
        direct::g_diag_writer.assign(direct::kDiagSlots, 0);
        direct::g_diag_words.resize(direct::kDiagSlots);
      }
      records_report_ = records_whole;
      direct::g_zero_ahead =
          records_whole && banjo::EnhancementActive(banjo::EnhancementGroup::kCpu, REXCVAR_GET(banjo_records_zero_ahead));
      if (records_whole &&
          banjo::EnhancementActive(banjo::EnhancementGroup::kCpu, REXCVAR_GET(banjo_d3d_records_native))) {
        for (auto& area : direct::g_staging) area = std::make_unique<uint32_t[]>(banjo::records::kStagingWords);
        direct::g_native_ops.store(true, std::memory_order_relaxed);
      }
      direct::g_on.store(true, std::memory_order_release);
      direct::g_keep_swaps = uint64_t(REXCVAR_GET(banjo_direct_state_keep_swaps));
    }
    REXLOG_INFO("[native] banjo_direct_state {}, banjo_d3d_records {}, banjo_no_draw_pairing {}{}",
                records_draw_state ? "on" : "off", records_whole ? "on (records of whole calls)" : "off",
                g_no_pairing ? "on" : "off", REXCVAR_GET(banjo_cpu_verify) ? " (verify: every record and draw checked)" : "");
    if (identity_flat_ || pairing_fast_ || raw_microcode_ || pm4_fast_)
      REXLOG_INFO("[native] ring CPU switches: flat identity {}, fast pairing {}, raw microcode compare {}, fast PM4 "
                  "runs {}; self-check of the first {} uses of each", identity_flat_, pairing_fast_, raw_microcode_,
                  pm4_fast_, check_identity_);
    g_native_active.store(true, std::memory_order_release);
    const char* lib = std::getenv("MASSEFFECT_SHADER_LIBRARY");
    const auto lib_path = lib && *lib ? std::filesystem::path(lib)
                                      : rex::filesystem::GetExecutableFolder() / "banjo_shaders.mesp";
    if (shaders_.Load(lib_path, REXCVAR_GET(masseffect_shaders_index))) {
      masseffect::native::g_active_library = &shaders_;
      BuildLibraryCodeIndex(shaders_);
      g_library.store(&shaders_, std::memory_order_release);
      REXLOG_INFO("[native] shader library {}", lib_path.string());
    } else {
      REXLOG_WARN("[native] no shader library at {}: nothing will be drawn", lib_path.string());
    }
    start_ = last_report_ = Clock::now();
    vblank_thread_ = rex::system::object_ref<rex::system::XHostThread>(new rex::system::XHostThread(
        kernel_state_, 128 * 1024, 0, [this]() { return VblankLoop(); }));
    vblank_thread_->set_name("GPU VSync native");
    vblank_thread_->Create();
    ring_thread_ = rex::system::object_ref<rex::system::XHostThread>(new rex::system::XHostThread(
        kernel_state_, 128 * 1024, 0, [this]() { return RingLoop(); }));
    ring_thread_->set_name("GPU ring native");
    ring_thread_->Create();
    return X_STATUS_SUCCESS;
  }

  bool has_presentation() const override { return presenter_ != nullptr; }
  rex::ui::GraphicsProvider* provider() const override { return provider_.get(); }
  rex::ui::Presenter* presenter() const override { return presenter_.get(); }

  void SetInterruptCallback(uint32_t callback, uint32_t user_data) override {
    callback_data_.store(user_data, std::memory_order_release);
    callback_.store(callback, std::memory_order_release);
    REXLOG_INFO("[native] interrupt callback {:08X} ({:08X})", callback, user_data);
  }

  void InitializeRingBuffer(uint32_t ptr, uint32_t size_log2) override {
    ring_words_.store(uint32_t(1) << (size_log2 + 1), std::memory_order_release);
    ring_base_.store(ptr, std::memory_order_release);
    masseffect::native::NoteCommandBufferPages(ptr & 0x1FFFFFFFu, (uint32_t(1) << (size_log2 + 1)) * 4);
    ring_generation_.fetch_add(1, std::memory_order_acq_rel);
    REXLOG_INFO("[native] ring at {:08X}, {} words", ptr, uint32_t(1) << (size_log2 + 1));
  }

  void EnableReadPointerWriteBack(uint32_t ptr, uint32_t block_size_log2) override {
    (void)block_size_log2;
    read_writeback_.store(ptr, std::memory_order_release);
  }

  void Shutdown() override {
    g_native_active.store(false, std::memory_order_release);
    if (active_.exchange(false)) {
      { std::lock_guard<std::mutex> lock(ring_mutex_); }
      ring_cv_.notify_all();
      if (ring_thread_) {
        ring_thread_->Wait(0, 0, 0, nullptr);
        ring_thread_.reset();
      }
      if (vblank_thread_) {
        vblank_thread_->Wait(0, 0, 0, nullptr);
        vblank_thread_.reset();
      }
      Report(true);
    }
    draw_extent_estimator_.reset();
    extent_diagnostics_.clear();
    targets_.reset();
    if (presenter_) {
      if (app_context_) app_context_->CallInUIThreadSynchronous([this]() { presenter_.reset(); });
      presenter_.reset();
    }
    provider_.reset();
  }

 private:
  static uint32_t MmioRead(void*, void* ctx, uint32_t address) {
    return static_cast<NativeGraphicsSystem*>(ctx)->ReadMmio(address);
  }
  static void MmioWrite(void*, void* ctx, uint32_t address, uint32_t value) {
    static_cast<NativeGraphicsSystem*>(ctx)->WriteMmio(address, value);
  }

  uint32_t ReadMmio(uint32_t address) {
    const uint32_t r = (address & 0xFFFF) / 4;
    switch (r) {
      case kRegRbEdramTiming: return 0x08100748;
      case kRegRbBcControl: return 0x0000200E;
      case kRegD1ModeVCounter: {
        rex::system::X_VIDEO_MODE mode;
        rex::kernel::xboxkrnl::VdQueryVideoMode(&mode);
        return std::min(uint32_t(mode.display_height), uint32_t(0x0FFF));
      }
      case kRegD1ModeVblankVlineStatus: return 1;
      case kRegD1ModeViewportSize: {
        rex::system::X_VIDEO_MODE mode;
        rex::kernel::xboxkrnl::VdQueryVideoMode(&mode);
        return (std::min(uint32_t(mode.display_width), uint32_t(0x0FFF)) << 16) |
               std::min(uint32_t(mode.display_height), uint32_t(0x0FFF));
      }
      default: break;
    }
    if (r >= kRegisterCount) return 0;
    return split_on_ ? exec_regs_[r] : registers_[r];
  }

  void WriteMmio(uint32_t address, uint32_t value) {
    const uint32_t r = (address & 0xFFFF) / 4;
    if (r == kRegCpRbWptr) {
      if (submit::Pending* pending = submit::g_on.load(std::memory_order_relaxed) ? submit::t_pending : nullptr;
          pending && pending->on) {
        if (value == pending->wptr) {
          submit::ProducerLock lock;
          const uint64_t head = submit::g_head.load(std::memory_order_relaxed);
          if (head + pending->count - submit::g_tail.load(std::memory_order_acquire) <= submit::kQueue) {
            for (uint32_t k = 0; k < pending->count; ++k)
              submit::g_queue[(head + k) & (submit::kQueue - 1)] = pending->entries[k];
            submit::g_head.store(head + pending->count, std::memory_order_release);
            submit::g_queued.fetch_add(pending->count, std::memory_order_relaxed);
          } else {
            submit::g_full.fetch_add(1, std::memory_order_relaxed);
          }
        } else {
          submit::g_unpredicted.fetch_add(1, std::memory_order_relaxed);
        }
        pending->on = false;
      }
      direct::g_wptr_writes.fetch_add(1, std::memory_order_seq_cst);
      if (direct::g_marking.load(std::memory_order_seq_cst)) [[unlikely]] {
        direct::g_kick_waits.fetch_add(1, std::memory_order_relaxed);
        for (uint32_t spin = 0; direct::g_marking.load(std::memory_order_seq_cst); ++spin) {
          if (spin > 64) rex::thread::MaybeYield();
        }
      }
      write_pointer_.store(value, std::memory_order_seq_cst);
      if (ring_waiting_.load(std::memory_order_seq_cst)) {
        { std::lock_guard<std::mutex> lock(ring_mutex_); }
        ring_cv_.notify_one();
      }
      WakeRingWait();
    }
    if (r < kRegisterCount) {
      registers_[r] = value;
      if (split_on_) {
        exec_regs_[r] = value;
        split_mmio_[r >> 6].fetch_or(uint64_t(1) << (r & 63), std::memory_order_relaxed);
      }
    }
  }

  void NoteGuestSync() {
    if (!sync_fences_) return;
    if (t_decoder) {
      SplitPutRaw(kSplitGuestSync, {0, 0});
      return;
    }
    masseffect::native::g_synchronizations_ring.fetch_add(1, std::memory_order_relaxed);
    ++guest_syncs_;
  }
  bool sync_fences_ = false;
  uint64_t guest_syncs_ = 0, report_guest_syncs_ = 0;

  void WakeRingWait() {
    wait_wake_.fetch_add(1, std::memory_order_seq_cst);
    if (ring_in_wait_.load(std::memory_order_seq_cst)) {
      { std::lock_guard<std::mutex> lock(wait_mutex_); }
      wait_cv_.notify_one();
    }
  }

  void NoteGammaRampWrite(uint32_t index, uint32_t value) {
    ++gamma_writes_;
    if (index == kRegGammaIndex) {
      gamma_component_ = 0;
    } else if (index == kRegGammaMask) {
      gamma_mask_ = value & 0b111;
    } else if (index == kRegGammaSequential) {
      const uint32_t i = registers_[kRegGammaIndex] & 0xFF;
      if (gamma_mask_ & (UINT32_C(1) << (2 - gamma_component_))) {
        gamma_ramp_[i][gamma_component_] = uint16_t((value >> 6) & 0x3FF);
        ++gamma_version_;
      }
      if (++gamma_component_ >= 3) {
        gamma_component_ = 0;
        registers_[kRegGammaIndex] =
            (registers_[kRegGammaIndex] & ~UINT32_C(0xFF)) | ((i + 1) & 0xFF);
        if (t_decoder) dirty_.Mark(kRegGammaIndex);
      }
    } else if (index == kRegGamma30) {
      const uint32_t i = registers_[kRegGammaIndex] & 0xFF;
      if (gamma_mask_ & 0b001) gamma_ramp_[i][2] = uint16_t(value & 0x3FF);
      if (gamma_mask_ & 0b010) gamma_ramp_[i][1] = uint16_t((value >> 10) & 0x3FF);
      if (gamma_mask_ & 0b100) gamma_ramp_[i][0] = uint16_t((value >> 20) & 0x3FF);
      if (gamma_mask_) ++gamma_version_;
      gamma_component_ = 0;
      registers_[kRegGammaIndex] =
          (registers_[kRegGammaIndex] & ~UINT32_C(0xFF)) | ((i + 1) & 0xFF);
      if (t_decoder) dirty_.Mark(kRegGammaIndex);
    }
  }

  void WriteRegister(uint32_t index, uint32_t value) {
    if (index >= kRegisterCount) return;
    if (index == kRegCoherStatusHost) value |= 0x80000000u;
    if (index - 0x2080u < 3u && tiles_.pass == 1) [[unlikely]] TilesWindowWritten(index - 0x2080u, value);
    if (registers_[index] != value) {
      if (index >= 0x4000 && index < 0x4800) {
        ++(index < 0x4400 ? gen_constants_vs_ : gen_constants_ps_);
      } else if (index >= kRegFetchFirst && index <= kRegFetchLast) {
        ++gen_fetch_;
      } else if (IsViewportRegister(index)) {
        ++gen_viewport_;
      }
    }
    if (index >= kRegGammaFirst && index <= kRegGammaLast) {
      NoteGammaRampWrite(index, value);
    }
    registers_[index] = value;
    if (split_on_) dirty_.Mark(index);
    if (index >= kRegScratch0 && index <= kRegScratch7) {
      const uint32_t n = index - kRegScratch0;
      if ((1u << n) & registers_[kRegScratchUmsk]) {
        if (t_decoder) {
          SplitPutRaw(kSplitMemRaw, {registers_[kRegScratchAddr] + n * 4, value});
        } else {
          rex::memory::store_and_swap<uint32_t>(
              memory_->TranslatePhysical(registers_[kRegScratchAddr] + n * 4), value);
        }
      }
    }
  }

  template <typename Next>
  void WriteConstantRun(uint32_t index, uint32_t count, Next next) {
    if (!REXCVAR_GET(masseffect_native_fast_registers) || index < 0x4000 ||
        uint64_t(index) + count > uint64_t(kRegFetchLast) + 1) {
      for (uint32_t i = 0; i < count; ++i) WriteRegister(index + i, next());
      return;
    }
    bool vs = false, ps = false, fetch = false;
    uint32_t* regs = registers_.data();
    if (split_on_) dirty_.MarkRange(index, count);
    for (uint32_t i = 0; i < count; ++i) {
      const uint32_t r = index + i, v = next();
      if (regs[r] != v) {
        regs[r] = v;
        if (r < 0x4400) vs = true;
        else if (r < 0x4800) ps = true;
        else fetch = true;
      }
    }
    if (vs) ++gen_constants_vs_;
    if (ps) ++gen_constants_ps_;
    if (fetch) ++gen_fetch_;
  }

  static const uint32_t* ContiguousWords(const Reader& data, uint32_t count) {
    if (data.mask && uint64_t(data.pos) + count > uint64_t(data.mask) + 1) return nullptr;
    return reinterpret_cast<const uint32_t*>(data.base + size_t(data.pos) * 4);
  }

  void WriteConstantRunRaw(uint32_t index, uint32_t count, const uint32_t* guest) {
    if (!REXCVAR_GET(masseffect_native_fast_registers) || index < 0x4000 ||
        uint64_t(index) + count > uint64_t(kRegFetchLast) + 1) {
      for (uint32_t i = 0; i < count; ++i) WriteRegister(index + i, __builtin_bswap32(guest[i]));
      return;
    }
    uint32_t* regs = registers_.data();
    std::vector<uint32_t> before;
    const bool check = check_pm4_ > 0;
    if (check) {
      --check_pm4_;
      before.assign(regs + index, regs + index + count);
    }
    __builtin_prefetch(guest + count);
    __builtin_prefetch(guest + count + 16);
    if (split_on_) dirty_.MarkRange(index, count);
    const RunChange change = ApplyRunRaw(regs, index, count, guest);
    if (change.vs) ++gen_constants_vs_;
    if (change.ps) ++gen_constants_ps_;
    if (change.fetch) ++gen_fetch_;
    if (check) {
      std::vector<uint32_t> expected(before);
      uint32_t i = 0;
      const RunChange want = ApplyRunReference(expected.data(), index, count,
                                               [&] { return __builtin_bswap32(guest[i++]); });
      if (!(want == change) || !std::equal(expected.begin(), expected.end(), regs + index)) {
        ::me::native::VerifyDifference();
        REXLOG_ERROR("[native] DIFFERENCE: fast PM4 register run (index {:04X} count {}): generations vs {}/{} ps {}/{} "
                     "fetch {}/{} or values differ; the old path from now on", index, count, change.vs, want.vs, change.ps,
                     want.ps, change.fetch, want.fetch);
        pm4_fast_ = false;
        for (uint32_t k = 0; k < count; ++k) regs[index + k] = __builtin_bswap32(guest[k]);
      }
    }
  }

  void WriteConstantRunHost(uint32_t index, uint32_t count, const uint32_t* v) {
    if (!REXCVAR_GET(masseffect_native_fast_registers) || index < 0x4000 ||
        uint64_t(index) + count > uint64_t(kRegFetchLast) + 1) {
      for (uint32_t i = 0; i < count; ++i) WriteRegister(index + i, v[i]);
      return;
    }
    uint32_t* regs = registers_.data();
    if (split_on_) dirty_.MarkRange(index, count);
    while (count) {
      const uint32_t part_end = index < 0x4400 ? 0x4400u : index < 0x4800 ? 0x4800u : kRegFetchLast + 1;
      const uint32_t n = std::min(count, part_end - index);
      if (std::memcmp(regs + index, v, size_t(n) * 4) != 0) {
        std::memcpy(regs + index, v, size_t(n) * 4);
        ++(index < 0x4400 ? gen_constants_vs_ : index < 0x4800 ? gen_constants_ps_ : gen_fetch_);
      }
      index += n;
      v += n;
      count -= n;
    }
  }

  uint32_t ReadMemory(uint32_t address) const {
    uint32_t v;
    std::memcpy(&v, memory_->TranslatePhysical(address & ~3u), 4);
    return xenos::GpuSwap(v, static_cast<xenos::Endian>(address & 0x3));
  }

  void WriteExtents(uint32_t address) {
    const uint16_t extent[] = {0, kExtentMax, 0, kExtentMax, 0, 1};
    uint8_t* dest = memory_->TranslatePhysical(address & ~3u);
    for (size_t i = 0; i < std::size(extent); ++i) {
      rex::memory::store_and_swap<uint16_t>(dest + i * 2, extent[i]);
    }
  }

  void OcclusionQuery(uint32_t address) {
    if (address) {
      auto* counts =
          memory_->TranslatePhysical<xenos::xe_gpu_depth_sample_counts*>(address);
      const uint32_t finished = rex::byte_swap(uint32_t(0xFFFFFEED));
      const bool end = counts->ZPass_A == finished || counts->ZPass_B == finished ||
                       counts->ZFail_A == finished || counts->ZFail_B == finished;
      std::memset(counts, 0, sizeof(*counts));
      if (end) counts->Total_A = counts->ZPass_A = 1000;
      static uint32_t query_reports = 0;
      if (query_reports++ < 30) {
        REXLOG_INFO("[native] ZPD {} at {:08X}: {} samples", end ? "end" : "begin", address,
                    uint32_t(counts->ZPass_A));
      }
    }
  }

  void WriteMemory(uint32_t address, uint32_t value) {
    if (t_decoder) {
      SplitPutRaw(kSplitMem, {address, value});
      return;
    }
    const uint32_t v = xenos::GpuSwap(value, static_cast<xenos::Endian>(address & 0x3));
    std::memcpy(memory_->TranslatePhysical(address & ~3u), &v, 4);
  }

  void Interrupt(uint32_t source, uint32_t cpu) {
    const uint32_t callback = callback_.load(std::memory_order_acquire);
    if (!callback || !dispatcher_) return;
    auto* thread = rex::system::XThread::GetCurrentThread();
    if (!thread) return;
    thread->SetActiveCpu(uint8_t(cpu));
    uint64_t args[] = {source, callback_data_.load(std::memory_order_acquire)};
    dispatcher_->ExecuteInterrupt(thread->thread_state(), callback, args, 2);
    interrupts_.fetch_add(1, std::memory_order_relaxed);
  }

  int VblankLoop() {
    rex::system::X_VIDEO_MODE mode;
    rex::kernel::xboxkrnl::VdQueryVideoMode(&mode);
    const double hz = std::max(1.0, double(float(mode.refresh_rate)));
    const auto interval =
        std::chrono::duration_cast<Clock::duration>(std::chrono::duration<double>(1.0 / hz));
    auto next = Clock::now() + interval;
    static const bool follow_display = REXCVAR_GET(banjo_vblank_from_display);
    while (active_.load(std::memory_order_acquire)) {
      if (follow_display && rex::graphics::g_display_refresh_wait) {
        const uint64_t period_ns = uint64_t(1e9 / hz);
        uint64_t seen = rex::graphics::g_display_refresh_wait(UINT64_MAX, 0);
        auto last = Clock::now();
        while (active_.load(std::memory_order_acquire)) {
          const uint64_t count = rex::graphics::g_display_refresh_wait(seen, period_ns * 3 / 2);
          const auto now = Clock::now();
          if (count == seen && now - last < interval)
            continue;
          seen = count;
          last = now;
          counter_.fetch_add(1, std::memory_order_relaxed);
          Interrupt(0, 2);
          WakeRingWait();
          REX_SYS_COUNT(rex::syscount::kVblankTick, 1);
        }
        return 0;
      }
      const auto now = Clock::now();
      if (now - next > std::chrono::milliseconds(250)) next = now;
      while (now >= next) {
        counter_.fetch_add(1, std::memory_order_relaxed);
        Interrupt(0, 2);
        next += interval;
        WakeRingWait();
      }
      if (REXCVAR_GET(masseffect_vblank_sleep_exact)) {
        const auto wait = std::chrono::duration_cast<std::chrono::microseconds>(next - Clock::now());
        rex::thread::Sleep(std::clamp(wait, std::chrono::microseconds(200), std::chrono::microseconds(50000)));
      } else {
        rex::thread::Sleep(std::chrono::milliseconds(1));
      }
      REX_SYS_COUNT(rex::syscount::kVblankTick, 1);
    }
    return 0;
  }

  enum SplitKind : uint32_t {
    kSplitPages = 1, kSplitDraw, kSplitMem, kSplitMemRaw, kSplitMemCounter, kSplitMemNotify, kSplitExtents,
    kSplitInterrupt, kSplitGuestSync, kSplitBatch, kSplitCall, kSplitCheck
  };
  struct SplitWord {
    uint32_t a, b;
  };
  struct SplitDrawItem {
    uint64_t position;
    uint32_t pos, mask;
    uint32_t second, second_window[3];
    masseffect::native::SubmissionDraw request;
  };
  static_assert(alignof(SplitDrawItem) <= 8, "queue items are 8-byte aligned");
  void SplitPages() {
    if (!dirty_.any) return;
    uint32_t n = 0;
    for (uint32_t w = 0; w < dirty_.kWords; ++w) n += uint32_t(std::popcount(dirty_.bits[w]));
    const uint32_t bytes = 4 + n * (4 + 4 * ::me::native::split::kPageRegisters);
    uint8_t* p = split_queue_->Begin(kSplitPages, bytes);
    std::memcpy(p, &n, 4);
    p += 4;
    for (uint32_t w = 0; w < dirty_.kWords; ++w) {
      for (uint64_t bits = dirty_.bits[w]; bits; bits &= bits - 1) {
        const uint32_t page = w * 64 + uint32_t(std::countr_zero(bits));
        const uint32_t first = page << ::me::native::split::kPageShift;
        const uint32_t count = std::min<uint32_t>(::me::native::split::kPageRegisters, kRegisterCount - first);
        std::memcpy(p, &page, 4);
        std::memcpy(p + 4, registers_.data() + first, size_t(count) * 4);
        p += 4 + 4 * ::me::native::split::kPageRegisters;
      }
    }
    split_queue_->End(bytes);
    split_pages_ += n;
    dirty_.Clear();
  }
  void SplitPutRaw(uint32_t kind, SplitWord w) {
    SplitPages();
    std::memcpy(split_queue_->Begin(kind, sizeof(w)), &w, sizeof(w));
    split_queue_->End(sizeof(w));
    ++split_items_;
  }
  void SplitCall(std::function<void()> f) {
    SplitPages();
    split_fn_ = std::move(f);
    split_fn_done_.store(false, std::memory_order_release);
    split_queue_->Begin(kSplitCall, 0);
    split_queue_->End(0);
    ++split_calls_;
    const auto t0 = Clock::now();
    for (uint32_t laps = 0; laps < 256 && !split_fn_done_.load(std::memory_order_acquire); ++laps)
      std::this_thread::yield();
    while (!split_fn_done_.load(std::memory_order_acquire) && active_.load(std::memory_order_acquire)) {
      std::unique_lock<std::mutex> lock(split_call_mutex_);
      split_call_waiting_.store(true, std::memory_order_seq_cst);
      if (!split_fn_done_.load(std::memory_order_seq_cst))
        split_call_cv_.wait_for(lock, std::chrono::milliseconds(2));
      split_call_waiting_.store(false, std::memory_order_relaxed);
    }
    split_call_wait_ns_ += uint64_t(std::chrono::duration_cast<std::chrono::nanoseconds>(Clock::now() - t0).count());
  }
  template <typename F>
  void SplitOrRun(F&& f) {
    if (t_decoder) SplitCall(std::function<void()>(std::forward<F>(f)));
    else f();
  }
  void SplitDraw(masseffect::native::SubmissionDraw& request) {
    if (!request.vs_microcode.empty()) {
      const uint64_t key = current_vs_hash_ ^ (uint64_t(request.vs_microcode.size()) << 48);
      if (key == split_last_key_ && split_last_program_ && (split_draws_ & 1023) != 0) {
        static const bool verify_last = REXCVAR_GET(banjo_cpu_verify);
        if (!verify_last) {
          request.vs_microcode = std::span<const uint32_t>(split_last_program_->data(), split_last_program_->size());
          goto program_kept;
        }
      }
      auto it = split_microcode_.find(key);
      if (it == split_microcode_.end()) {
        it = split_microcode_
                 .emplace(key, std::make_unique<std::vector<uint32_t>>(request.vs_microcode.begin(),
                                                                       request.vs_microcode.end()))
                 .first;
      } else {
        static const bool verify = REXCVAR_GET(banjo_cpu_verify);
        if ((verify || (split_draws_ & 1023) == 0) &&
            (it->second->size() != request.vs_microcode.size() ||
             std::memcmp(it->second->data(), request.vs_microcode.data(), request.vs_microcode.size_bytes()) != 0)) {
          ::me::native::VerifyDifference();
          REXLOG_ERROR("[native] DIFFERENCE: banjo_ring_decoder: the kept copy of a vertex program (hash {:016X}, {} "
                       "words) is not the program; copied again", current_vs_hash_, request.vs_microcode.size());
          it->second->assign(request.vs_microcode.begin(), request.vs_microcode.end());
        }
      }
      request.vs_microcode = std::span<const uint32_t>(it->second->data(), it->second->size());
      split_last_key_ = key;
      split_last_program_ = it->second.get();
    }
  program_kept:
    request.ps_microcode = {};
    request.edram_proof_note = nullptr;
    SplitPages();
    static const bool verify = REXCVAR_GET(banjo_cpu_verify);
    if (split_full_ || (split_draws_ & (verify ? 15 : 1023)) == 0) {
      const uint32_t bytes = kRegisterCount * 4;
      std::memcpy(split_queue_->Begin(kSplitCheck, bytes), registers_.data(), bytes);
      split_queue_->End(bytes);
    }
    SplitDrawItem* item = new (split_queue_->Begin(kSplitDraw, sizeof(SplitDrawItem))) SplitDrawItem{
        decoder_progress_.position, decoder_progress_.pos, decoder_progress_.mask, 0, {0, 0, 0}, request};
    if (tiles_.second_pending) {
      tiles_.second_pending = false;
      item->second = 1;
      std::copy(tiles_.second_window, tiles_.second_window + 3, item->second_window);
      ++tiles_.draws_other;
    }
    split_queue_->End(sizeof(SplitDrawItem));
    ++split_draws_;
    ++split_items_;
    if (!::me::native::AbOn(43)) split_queue_->WaitDrained();
  }

  void ExecutorLoop() {
    masseffect::native::RingProgress& progress = masseffect::native::g_ring_progress;
    uint32_t ring_core_tick = 0;
    while (active_.load(std::memory_order_acquire)) {
      if (ring_core_ >= 0) {
        if (::me::native::AbOn(41) != ring_pinned_) RingCorePin(!ring_pinned_);
        if ((++ring_core_tick & 63) == 0) {
          const int now = RexSwitchCurrentCore();
          if (now != ring_core_last_) ++ring_core_moves_;
          ring_core_last_ = now;
        }
      }
      const ::me::native::split::Header* h = split_queue_->Next(std::chrono::microseconds(2000));
      if (!h) continue;
      exec_sample_ ^= exec_sample_ << 13;
      exec_sample_ ^= exec_sample_ >> 7;
      exec_sample_ ^= exec_sample_ << 17;
      const bool timed = (exec_sample_ & 7) == 0;
      const auto t0 = timed ? Clock::now() : Clock::time_point{};
      const uint8_t* p = reinterpret_cast<const uint8_t*>(h + 1);
      SplitWord w{};
      if (h->bytes == sizeof(SplitWord)) std::memcpy(&w, p, sizeof(w));
      switch (h->kind) {
        case kSplitPages: {
          uint32_t n;
          std::memcpy(&n, p, 4);
          p += 4;
          for (uint32_t i = 0; i < n; ++i) {
            uint32_t page;
            std::memcpy(&page, p, 4);
            const uint32_t first = page << ::me::native::split::kPageShift;
            const uint32_t count = std::min<uint32_t>(::me::native::split::kPageRegisters, kRegisterCount - first);
            std::memcpy(exec_regs_.data() + first, p + 4, size_t(count) * 4);
            p += 4 + 4 * ::me::native::split::kPageRegisters;
          }
          break;
        }
        case kSplitCheck: {
          ++split_checks_;
          if (std::memcmp(exec_regs_.data(), p, size_t(kRegisterCount) * 4) != 0) {
            std::string first;
            uint32_t differing = 0;
            for (uint32_t r = 0; r < kRegisterCount; ++r) {
              uint32_t v;
              std::memcpy(&v, p + size_t(r) * 4, 4);
              if (v == exec_regs_[r]) continue;
              if ((split_mmio_[r >> 6].load(std::memory_order_relaxed) >> (r & 63)) & 1u) continue;
              if (++differing <= 8) first += fmt::format(" {:04X}: {:08X} (decoder {:08X})", r, exec_regs_[r], v);
            }
            if (differing && ++split_check_differences_ <= 8) {
              ::me::native::VerifyDifference();
              REXLOG_ERROR("[native] DIFFERENCE: banjo_ring_decoder: the executor's register file differs from the "
                           "decoder's in {} registers:{}; every draw carries the whole file from now on", differing,
                           first);
            }
            if (differing) {
              std::memcpy(exec_regs_.data(), p, size_t(kRegisterCount) * 4);
              split_full_ = true;
            }
          }
          break;
        }
        case kSplitDraw: {
          auto* item = const_cast<SplitDrawItem*>(reinterpret_cast<const SplitDrawItem*>(p));
          progress.position = item->position;
          progress.pos = item->pos;
          progress.mask = item->mask;
          progress.write_pointer = &write_pointer_;
          item->request.registers = exec_regs_.data();
          g_banjo_last_reject_cause = 0;
          const bool drawn = targets_ && targets_->Draw(item->request);
          if (item->second && targets_) {
            item->request.tiles_once = 2;
            std::copy(item->second_window, item->second_window + 3, item->request.tiles_window);
            targets_->Draw(item->request);
          }
          if (!drawn && ++native_draw_failures_ <= 8)
            REXLOG_WARN("[native] draw rejected before completion; visual conformance is not established");
          item->~SplitDrawItem();
          break;
        }
        case kSplitMem: WriteMemory(w.a, w.b); break;
        case kSplitMemRaw: rex::memory::store_and_swap<uint32_t>(memory_->TranslatePhysical(w.a), w.b); break;
        case kSplitMemCounter:
          WriteMemory(w.a, counter_.load(std::memory_order_relaxed));
          NotifyRingProgress();
          break;
        case kSplitMemNotify:
          WriteMemory(w.a, w.b);
          NotifyRingProgress();
          break;
        case kSplitExtents: WriteExtents(w.a); break;
        case kSplitInterrupt:
          for (uint32_t cpu = 0; cpu < 6; ++cpu) {
            if (w.a & (1u << cpu)) Interrupt(1, cpu);
          }
          break;
        case kSplitGuestSync: NoteGuestSync(); break;
        case kSplitBatch: {
          const uint32_t writeback = read_writeback_.load(std::memory_order_acquire);
          if (writeback) rex::memory::store_and_swap<uint32_t>(memory_->TranslatePhysical(writeback), w.a);
          NotifyRingProgress();
          masseffect::native::deferred::Flush();
          break;
        }
        case kSplitCall:
          if (split_fn_) split_fn_();
          split_fn_ = nullptr;
          split_fn_done_.store(true, std::memory_order_seq_cst);
          if (split_call_waiting_.load(std::memory_order_seq_cst)) {
            { std::lock_guard<std::mutex> lock(split_call_mutex_); }
            split_call_cv_.notify_one();
          }
          break;
        default: break;
      }
      split_queue_->Pop(h);
      if (timed)
        exec_busy_ns_ += 8 * uint64_t(std::chrono::duration_cast<std::chrono::nanoseconds>(Clock::now() - t0).count());
    }
    split_fn_done_.store(true, std::memory_order_release);
  }

  void RingCorePin(bool pin) {
    const bool ok = pin ? RexSwitchPinCurrentThreadToCore(int(ring_core_)) : RexSwitchUnpinCurrentThread(-1);
    ring_pinned_ = pin;
    ++ring_core_switches_;
    if (ring_core_logs_ < 4) {
      ++ring_core_logs_;
      REXLOG_INFO("[native] ring thread {} ({}), now on core {}",
                  pin ? fmt::format("pinned to core {}", ring_core_) : std::string("on the process's whole core mask"),
                  ok ? "accepted" : "NOT accepted by the kernel", RexSwitchCurrentCore());
    }
  }

  int RingLoop() {
    ring_core_ = REXCVAR_GET(banjo_ring_core);
    if (ring_core_ >= 0) RingCorePin(::me::native::AbOn(41));
    split_ = banjo::EnhancementActive(banjo::EnhancementGroup::kCpu, REXCVAR_GET(banjo_ring_decoder)) &&
             REXCVAR_GET(banjo_trace_frame_s) <= 0;
    if (split_) {
      split_queue_ = std::make_unique<::me::native::split::Queue>(size_t(8) << 20, &active_);
      exec_regs_ = registers_;
      split_on_ = true;
      const int ring_core = RexSwitchCurrentCore();
      decoder_done_.store(false, std::memory_order_release);
      decoder_thread_ = rex::system::object_ref<rex::system::XHostThread>(new rex::system::XHostThread(
          kernel_state_, 512 * 1024, 0, [this, ring_core]() {
            const bool priority_ok = RexSwitchSetCurrentThreadPriorityOk(0x2C);
            const int32_t core = REXCVAR_GET(banjo_ring_decoder_core);
            const bool core_ok = core < 0 || RexSwitchPinCurrentThreadToCore(int(core));
            REXLOG_INFO("[native] ring split (banjo_ring_decoder): decoder thread at priority 0x2C{}, {}; the executor "
                        "(the ring thread) on core {}, now on core {}", priority_ok ? "" : " (NOT accepted)",
                        core < 0 ? std::string("not pinned")
                                 : fmt::format("pinned to core {}{}", core, core_ok ? "" : " (NOT accepted)"),
                        ring_core, RexSwitchCurrentCore());
            t_decoder = true;
            ParseLoop();
            t_decoder = false;
            decoder_done_.store(true, std::memory_order_release);
            return 0;
          }));
      decoder_thread_->set_name("GPU ring decoder");
      decoder_thread_->Create();
      ExecutorLoop();
      for (int i = 0; i < 2000 && !decoder_done_.load(std::memory_order_acquire); ++i)
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
      return 0;
    }
    return ParseLoop();
  }

  int ParseLoop() {
    uint32_t read = 0;
    uint32_t generation = ring_generation_.load(std::memory_order_acquire);
    uint32_t ring_core_tick = 0;
    while (active_.load(std::memory_order_acquire)) {
      if (ring_core_ >= 0 && !t_decoder) {
        if (::me::native::AbOn(41) != ring_pinned_) RingCorePin(!ring_pinned_);
        if ((++ring_core_tick & 63) == 0) {
          const int now = RexSwitchCurrentCore();
          if (now != ring_core_last_) ++ring_core_moves_;
          ring_core_last_ = now;
        }
      }
      {
        std::unique_lock<std::mutex> lock(ring_mutex_);
        ring_waiting_.store(true, std::memory_order_seq_cst);
        ring_cv_.wait_for(lock, std::chrono::milliseconds(5), [&] {
          const uint32_t words = ring_words_.load(std::memory_order_acquire);
          return !active_.load(std::memory_order_acquire) ||
                 (words && (write_pointer_.load(std::memory_order_seq_cst) & (words - 1)) != read);
        });
        ring_waiting_.store(false, std::memory_order_relaxed);
      }
      if (!active_.load(std::memory_order_acquire)) break;
      if (!t_decoder) {
        Report(false);
      } else if (Clock::now() - last_report_ >= std::chrono::seconds(10)) {
        SplitCall([this] { Report(false); });
      }
      const uint32_t gen = ring_generation_.load(std::memory_order_acquire);
      if (gen != generation) {
        generation = gen;
        read = 0;
        if (host_submit_) {
          while (submit_tail_ != submit::g_head.load(std::memory_order_acquire)) {
            const submit::Entry& e = submit::g_queue[submit_tail_ & (submit::kQueue - 1)];
            if (e.kind == 1)
              submit::g_ops_tail.store(submit::g_ops_tail.load(std::memory_order_relaxed) + e.length,
                                       std::memory_order_release);
            ++submit_tail_;
          }
          submit::g_tail.store(submit_tail_, std::memory_order_release);
        }
      }
      const uint32_t base = ring_base_.load(std::memory_order_acquire);
      const uint32_t words = ring_words_.load(std::memory_order_acquire);
      if (!base || !words) continue;
      const uint32_t written = write_pointer_.load(std::memory_order_acquire) & (words - 1);
      if (written == read) continue;
      Reader reader;
      reader.base = memory_->TranslatePhysical(base);
      reader.physical = base;
      reader.mask = words - 1;
      reader.pos = read;
      reader.end = written;
      const auto work_start = Clock::now();
      masseffect::native::RingProgress& progress =
          t_decoder ? decoder_progress_ : masseffect::native::g_ring_progress;
      if (progress.write_pointer != &write_pointer_ || progress.mask != reader.mask || ring_progress_generation_ != gen) {
        ring_progress_generation_ = gen;
        ring_progress_total_ += uint64_t(1) << 32;
        progress.write_pointer = &write_pointer_;
        progress.mask = reader.mask;
      }
      while (reader.Pending()) {
        if (host_submit_ && SubmittedSegment(reader, read, base, progress)) continue;
        const uint32_t header = reader.Peek();
        const uint32_t length = (header >> 30) == 0   ? (header ? ((header >> 16) & 0x3FFF) + 1 : 0)
                                : (header >> 30) == 1 ? 2
                                : (header >> 30) == 2 ? 0
                                                      : ((header >> 16) & 0x3FFF) + 1;
        progress.pos = (reader.pos + length + 1) & reader.mask;
        progress.position = ring_progress_total_ + ((reader.pos - read) & reader.mask) + length + 1;
        if (!Packet(reader, 0)) break;
      }
      if (host_submit_) SubmittedPassed(read, reader.pos, reader.mask);
      ring_progress_total_ += (reader.pos - read) & reader.mask;
      ring_busy_ns_ += uint64_t(std::chrono::duration_cast<std::chrono::nanoseconds>(Clock::now() - work_start).count());
      read = reader.pos;
      if (t_decoder) {
        SplitPutRaw(kSplitBatch, {read, 0});
        continue;
      }
      const uint32_t writeback = read_writeback_.load(std::memory_order_acquire);
      if (writeback) {
        rex::memory::store_and_swap<uint32_t>(memory_->TranslatePhysical(writeback), read);
      }
      NotifyRingProgress();
      masseffect::native::deferred::Flush();
    }
    return 0;
  }

  bool SubmittedSegment(Reader& reader, uint32_t read, uint32_t base, masseffect::native::RingProgress& progress) {
    {
      if (submit_tail_ == submit::g_head.load(std::memory_order_acquire)) return false;
      const submit::Entry e = submit::g_queue[submit_tail_ & (submit::kQueue - 1)];
      if (e.at == reader.pos && e.kind == 1) {
        const uint32_t words = (e.after - e.at) & reader.mask;
        if (reader.Pending() < words) return false;
        ++submit_tail_;
        submit::g_tail.store(submit_tail_, std::memory_order_release);
        progress.pos = e.after;
        progress.position = ring_progress_total_ + ((reader.pos - read) & reader.mask) + words;
        reader.Advance(words);
        ++submitted_words_entries_;
        uint32_t ops[2 * 64 + 4];
        for (uint32_t k = 0; k < e.length; ++k) ops[k] = submit::g_ops[(e.address + k) & (submit::kOps - 1)];
        submit::g_ops_tail.store(submit::g_ops_tail.load(std::memory_order_relaxed) + e.length,
                                 std::memory_order_release);
        ApplyOps(ops, ops + e.length, 0);
        return true;
      }
      if (e.at == reader.pos) {
        if (reader.Pending() < 3) return false;
        if (submit_checks_ > 0 || submit_verify_) {
          if (submit_checks_ > 0) --submit_checks_;
          ++submit_checked_;
          Reader r = reader;
          const uint32_t h = r.Read(), a = r.Read(), l = r.Read();
          if (h != 0xC0013F00u || a != e.address || l != e.length) {
            ::me::native::VerifyDifference();
            submit::g_failed.store(true, std::memory_order_relaxed);
            host_submit_ = false;
            REXLOG_ERROR("[native] DIFFERENCE: the kick's queued segment (banjo_d3d_host_submit) at ring position {} is "
                         "{:08X} {:08X} {:08X} in the ring, the queue says {:08X} {:08X}; the ring is parsed from now on",
                         e.at, h, a, l, e.address, e.length);
            return false;
          }
        }
        ++submit_tail_;
        submit::g_tail.store(submit_tail_, std::memory_order_release);
        progress.pos = (reader.pos + 3) & reader.mask;
        progress.position = ring_progress_total_ + ((reader.pos - read) & reader.mask) + 3;
        packet_address_ = reader.physical + reader.pos * 4;
        tiles_.packet_predicated = false;
        reader.Advance(3);
        ++packets_;
        ++submitted_segments_;
        const uint32_t words[2] = {__builtin_bswap32(e.address), __builtin_bswap32(e.length)};
        Reader r;
        r.base = reinterpret_cast<const uint8_t*>(words);
        r.physical = packet_address_ + 4;
        r.mask = 0;
        r.pos = 0;
        r.end = 2;
        Type3(r, 0xC0013F00u, 2, 0);
        return true;
      }
      return false;
    }
  }
  void SubmittedPassed(uint32_t read, uint32_t end, uint32_t mask) {
    while (submit_tail_ != submit::g_head.load(std::memory_order_acquire)) {
      const submit::Entry& e = submit::g_queue[submit_tail_ & (submit::kQueue - 1)];
      if (((e.at - read) & mask) >= ((end - read) & mask)) break;
      if (e.kind == 1)
        submit::g_ops_tail.store(submit::g_ops_tail.load(std::memory_order_relaxed) + e.length,
                                 std::memory_order_release);
      ++submit_tail_;
      ++submit_dropped_;
    }
    submit::g_tail.store(submit_tail_, std::memory_order_release);
  }
  bool host_submit_ = false, submit_verify_ = false;
  uint64_t submit_tail_ = 0, submit_checked_ = 0, submit_dropped_ = 0, submitted_segments_ = 0,
           submitted_words_entries_ = 0;
  int32_t submit_checks_ = 4096;

  bool Packet(Reader& reader, int depth) {
    const uint32_t packet = reader.Peek();
    uint32_t count = 0;
    switch (packet >> 30) {
      case 0: count = packet ? ((packet >> 16) & 0x3FFF) + 1 : 0; break;
      case 1: count = 2; break;
      case 2: count = 0; break;
      default: count = ((packet >> 16) & 0x3FFF) + 1; break;
    }
    if (reader.Pending() < count + 1) return false;
    if (pm4_fast_) {
      const uint32_t ahead = reader.pos + count + 1 + 48;
      __builtin_prefetch(reader.base + size_t(reader.mask ? (ahead & reader.mask) : ahead) * 4);
    }
    packet_address_ = reader.physical + reader.pos * 4;
    tiles_.packet_predicated = (packet >> 30) == 3 && (packet & 0x1);
    reader.Advance(1);
    Reader data = reader;
    reader.Advance(count);
    ++packets_;
    ++pm4_packets_;
    pm4_words_ += count + 1;
    if (records_report_) [[unlikely]] {
      const uint32_t kind = (packet >> 30) == 3 ? (packet >> 8) & 0x7F : (packet >> 30) == 0 ? 128u : 129u;
      const uint32_t bucket = packet_address_ - 0x1FB00000u < 0x2000u ? 3u : uint32_t(std::min(depth, 2));
      ++pm4_parsed_[bucket][kind];
      pm4_parsed_words_[bucket][kind] += count + 1;
    }
    if (!packet) return true;
    if (trace_pm4_) [[unlikely]] TracePacket(packet, data, count, depth);
    switch (packet >> 30) {
      case 0: {
        const uint32_t index = packet & 0x7FFF;
        const bool single = (packet >> 15) & 0x1;
        ++type0_packets_;
        type0_words_ += count;
        type0_single_ += single;
        if (single) {
          for (uint32_t i = 0; i < count; ++i) WriteRegister(index, data.Read());
        } else if (const uint32_t* words = pm4_fast_ ? ContiguousWords(data, count) : nullptr) {
          WriteConstantRunRaw(index, count, words);
        } else {
          WriteConstantRun(index, count, [&] { return data.Read(); });
        }
        break;
      }
      case 1: {
        const uint32_t v1 = data.Read(), v2 = data.Read();
        WriteRegister(packet & 0x7FF, v1);
        WriteRegister((packet >> 11) & 0x7FF, v2);
        break;
      }
      case 2: break;
      default: Type3(data, packet, count, depth); break;
    }
    return true;
  }

  static uint32_t ConstantBase(uint32_t type) {
    switch (type) {
      case 0: return 0x4000;
      case 1: return 0x4800;
      case 2: return 0x4900;
      case 3: return 0x4908;
      case 4: return 0x2000;
      default: return UINT32_MAX;
    }
  }

  void Type3(Reader& data, uint32_t packet, uint32_t words, int depth) {
    const uint32_t opcode = (packet >> 8) & 0x7F;
    ++opcodes_[opcode];
    opcode_words_[opcode] += words;
    if ((packet & 0x1) && (!(bin_select_ & bin_mask_) || opcode == xenos::PM4_XE_SWAP)) {
      if ((opcode == xenos::PM4_DRAW_INDX || opcode == xenos::PM4_DRAW_INDX_2) &&
          words >= (opcode == xenos::PM4_DRAW_INDX ? 2u : 1u)) {
        if (opcode == xenos::PM4_DRAW_INDX) data.Read();
        const uint32_t initiator = data.Read();
        const uint32_t saved = registers_[kRegVgtDrawInitiator];
        registers_[kRegVgtDrawInitiator] = initiator;
        if (t_decoder) dirty_.Mark(kRegVgtDrawInitiator);
        PairDraw();
        if (tiles_.pass == 1 && !tiles_.other_context && !tiles_.first_context && !tiles_.failed &&
            opcode != xenos::PM4_XE_SWAP)
          TilesOtherDraw(data, initiator, words - (opcode == xenos::PM4_DRAW_INDX ? 2u : 1u));
        registers_[kRegVgtDrawInitiator] = saved;
        if (t_decoder) dirty_.Mark(kRegVgtDrawInitiator);
        ++draws_predicated_;
      } else if (tiles_.pass == 1 && !tiles_.other_context && !tiles_.first_context && !tiles_.failed &&
                 opcode != xenos::PM4_XE_SWAP && TilesOtherPacket(data, opcode, words, depth)) {
        return;
      }
      return;
    }
    if (tiles_.other_context) [[unlikely]] {
      switch (opcode) {
        case xenos::PM4_NOP: case xenos::PM4_SET_CONSTANT: case xenos::PM4_SET_CONSTANT2:
        case xenos::PM4_SET_SHADER_CONSTANTS: case xenos::PM4_LOAD_ALU_CONSTANT: case xenos::PM4_IM_LOAD:
        case xenos::PM4_IM_LOAD_IMMEDIATE: case xenos::PM4_INVALIDATE_STATE: case xenos::PM4_SET_BIN_MASK:
        case xenos::PM4_SET_BIN_MASK_LO: case xenos::PM4_SET_BIN_MASK_HI: case xenos::PM4_DRAW_INDX:
        case xenos::PM4_DRAW_INDX_2: case xenos::PM4_INDIRECT_BUFFER: case xenos::PM4_INDIRECT_BUFFER_PFD:
        case xenos::PM4_REG_RMW:
          break;
        case xenos::PM4_EVENT_WRITE: case xenos::PM4_EVENT_WRITE_SHD: case xenos::PM4_EVENT_WRITE_CFL:
        case xenos::PM4_EVENT_WRITE_EXT: case xenos::PM4_EVENT_WRITE_ZPD: case xenos::PM4_INTERRUPT:
        case xenos::PM4_WAIT_REG_MEM: case xenos::PM4_REG_TO_MEM: case xenos::PM4_MEM_WRITE:
          return;
        default:
          TilesBack("a packet in a buffer of the second tile that is neither state, a draw nor an event");
          return;
      }
    }
    switch (opcode) {
      case xenos::PM4_INTERRUPT: {
        NoteGuestSync();
        if (words < 1) break;
        const uint32_t cpus = data.Read();
        if (t_decoder) {
          SplitPutRaw(kSplitInterrupt, {cpus, 0});
          break;
        }
        for (uint32_t cpu = 0; cpu < 6; ++cpu) {
          if (cpus & (1u << cpu)) Interrupt(1, cpu);
        }
        break;
      }
      case xenos::PM4_XE_SWAP:
        DeadUndecided("a Swap");
        NoteGuestSync();
        if (words >= 4) {
          data.Read();
          data.Read();
          swap_width_ = data.Read();
          swap_height_ = data.Read();
        }
        SplitOrRun([this] {
          ++swaps_;
          counter_.fetch_add(1, std::memory_order_relaxed);
          TilesPassTime(0);
          tiles_.pass = 0;
          tiles_.wide = tiles_.skip = false;
          TraceSwap();
          Present();
          DirectStateAb();
        });
        ReleaseDirectRecords();
        break;
      case xenos::PM4_INDIRECT_BUFFER:
      case xenos::PM4_INDIRECT_BUFFER_PFD: {
        if (words < 2) break;
        const uint32_t address = data.Read() & 0x1FFFFFFF;
        const uint32_t length = data.Read() & 0xFFFFF;
        masseffect::native::NoteCommandBufferPages(address, length * 4);
        direct::g_span_ib[std::min(depth, 2)].Note(address);
        ++indirect_runs_;
        if (!indirect_seen_.insert((uint64_t(address) << 20) | length).second) {
          ++indirect_repeats_;
          indirect_repeat_words_ += length;
        }
        const bool first_alone = tiles_.pass == 1 && !tiles_.other_context && (packet & 0x1) &&
                                 tiles_.select_next_known && !(bin_mask_ & tiles_.select_next);
        struct FirstContext {
          int* depth;
          ~FirstContext() { if (depth) --*depth; }
        } first_context{first_alone ? &tiles_.first_context : nullptr};
        if (first_alone) ++tiles_.first_context;
        if (depth < kMaxIndirectDepth) {
          Reader r;
          r.base = memory_->TranslatePhysical(address);
          r.physical = address;
          r.end = length;
          if (trace_pm4_) [[unlikely]]
            trace_ibs_.push_back({address, length, XXH3_64bits(r.base, size_t(length) * 4), draws_, copies_});
          if (!static_on_ || trace_pm4_ || !StaticBuffer(r.base, address, length, depth + 1)) {
            while (r.Pending()) {
              if (!Packet(r, depth + 1)) break;
            }
          }
          if (trace_pm4_ && !trace_ibs_.empty()) [[unlikely]] {
            const TraceIb ib = trace_ibs_.back();
            trace_ibs_.pop_back();
            REXLOG_INFO("[trace] {:{}}IB {:08X} len {} hash {:016X}: {} draws, {} resolves, {} predicated out, {} state "
                        "words, {} constant words{}{}", "", depth * 2, ib.address, ib.length, ib.hash,
                        draws_ - ib.draws, copies_ - ib.copies, ib.predicated, ib.state_words, ib.constant_words,
                        ib.notable.empty() ? "" : " |", ib.notable);
          }
        }
        break;
      }
      case xenos::PM4_WAIT_REG_MEM: {
        if (words < 5) break;
        const uint32_t info = data.Read(), poll = data.Read(), ref = data.Read(), mask = data.Read();
        const auto wait_start = Clock::now();
        auto limit = wait_start + kWaitRegMemMax;
        struct WaitTime {
          uint64_t& total;
          Clock::time_point start;
          WaitStat* stat;
          bool waited = false;
          uint32_t polls = 0;
          ~WaitTime() {
            if (!waited) return;
            const uint64_t ns =
                uint64_t(std::chrono::duration_cast<std::chrono::nanoseconds>(Clock::now() - start).count());
            total += ns;
            if (stat) {
              ++stat->waits;
              stat->ns += ns;
              stat->polls += polls;
            }
          }
        } wait_time{ring_wait_ns_, wait_start,
                    &wait_stats_[(uint64_t((info & 0x10) != 0) << 63) | (uint64_t(poll) << 32) | ref]};
        for (;;) {
          if (!(info & 0x10) && poll == kRegCoherStatusHost && (registers_[poll] & 0x80000000u)) {
            registers_[poll] = 0;
            if (t_decoder) dirty_.Mark(poll);
          }
          const uint32_t value = (info & 0x10) ? ReadMemory(poll) : Register(poll);
          if (Compare(info, value & mask, ref)) break;
          wait_time.waited = true;
          ++wait_time.polls;
          if (t_decoder && !split_queue_->Drained()) limit = Clock::now() + kWaitRegMemMax;
          if (Clock::now() >= limit || !active_.load(std::memory_order_acquire)) {
            if (waits_timed_out_++ == 0) {
              REXLOG_WARN("[native] WAIT_REG_MEM not met ({} {:08X} ref {:08X} mask {:08X})",
                          (info & 0x10) ? "memory" : "register", poll, ref, mask);
            }
            break;
          }
          if (!wait_vblank_ || wait_time.polls < 16) {
            rex::thread::Sleep(std::chrono::microseconds(50));
          } else {
            std::unique_lock<std::mutex> lock(wait_mutex_);
            const uint64_t seen = wait_wake_.load(std::memory_order_seq_cst);
            ring_in_wait_.store(true, std::memory_order_seq_cst);
            const bool woken = wait_cv_.wait_for(lock, std::chrono::microseconds(250), [&] {
              return wait_wake_.load(std::memory_order_seq_cst) != seen || !active_.load(std::memory_order_acquire);
            });
            ring_in_wait_.store(false, std::memory_order_relaxed);
            if (wait_time.stat) ++(woken ? wait_time.stat->woken : wait_time.stat->timeouts);
          }
        }
        break;
      }
      case xenos::PM4_REG_RMW: {
        if (words < 3) break;
        const uint32_t info = data.Read(), and_v = data.Read(), or_v = data.Read();
        uint32_t v = Register(info & 0x1FFF);
        v &= ((info >> 31) & 0x1) ? Register(and_v & 0x1FFF) : and_v;
        v |= ((info >> 30) & 0x1) ? Register(or_v & 0x1FFF) : or_v;
        WriteRegister(info & 0x1FFF, v);
        break;
      }
      case xenos::PM4_REG_TO_MEM: {
        NoteGuestSync();
        if (words < 2) break;
        const uint32_t reg = data.Read(), address = data.Read();
        WriteMemory(address, Register(reg));
        break;
      }
      case xenos::PM4_MEM_WRITE: {
        NoteGuestSync();
        if (words < 1) break;
        uint32_t address = data.Read();
        for (uint32_t i = 1; i < words; ++i, address += 4) WriteMemory(address, data.Read());
        break;
      }
      case xenos::PM4_COND_WRITE: {
        if (words < 6) break;
        const uint32_t info = data.Read(), poll = data.Read(), ref = data.Read(), mask = data.Read();
        const uint32_t dest = data.Read(), value = data.Read();
        bool memory_write = false;
        SplitOrRun([&] {
          const uint32_t v = (info & 0x10) ? ReadMemory(poll) : Register(poll);
          if (!Compare(info, v & mask, ref)) return;
          if (info & 0x100) {
            WriteMemory(dest, value);
            memory_write = true;
          } else {
            WriteRegister(dest, value);
            if (split_on_ && dest < kRegisterCount) exec_regs_[dest] = registers_[dest];
          }
        });
        if (memory_write) NoteGuestSync();
        break;
      }
      case xenos::PM4_EVENT_WRITE:
        if (words < 1) break;
        WriteRegister(kRegVgtEventInitiator, data.Read() & 0x3F);
        break;
      case xenos::PM4_EVENT_WRITE_SHD: {
        NoteGuestSync();
        if (words < 3) break;
        const uint32_t initiator = data.Read(), address = data.Read(), value = data.Read();
        WriteRegister(kRegVgtEventInitiator, initiator & 0x3F);
        if (t_decoder) {
          SplitPutRaw((initiator >> 31) & 0x1 ? kSplitMemCounter : kSplitMemNotify, {address, value});
          break;
        }
        WriteMemory(address, ((initiator >> 31) & 0x1) ? counter_.load(std::memory_order_relaxed)
                                                       : value);
        NotifyRingProgress();
        break;
      }
      case xenos::PM4_EVENT_WRITE_EXT: {
        if (words < 2) break;
        const uint32_t initiator = data.Read(), address = data.Read();
        WriteRegister(kRegVgtEventInitiator, initiator & 0x3F);
        if (t_decoder) {
          SplitPutRaw(kSplitExtents, {address, 0});
          break;
        }
        WriteExtents(address);
        break;
      }
      case xenos::PM4_EVENT_WRITE_ZPD: {
        NoteGuestSync();
        if (words < 1) break;
        WriteRegister(kRegVgtEventInitiator, data.Read() & 0x3F);
        {
          const uint32_t zpd_address = Register(kRegRbSampleCountAddr);
          SplitOrRun([this, zpd_address] { OcclusionQuery(zpd_address); });
        }
        break;
      }
      case xenos::PM4_SET_CONSTANT: {
        if (words < 1) break;
        const uint32_t type_index = data.Read();
        const uint32_t base = ConstantBase((type_index >> 16) & 0xFF);
        if (base != UINT32_MAX) {
          const uint32_t index = base + (type_index & 0x7FF);
          for (uint32_t i = 1; i < words; ++i) WriteRegister(index + i - 1, data.Read());
        }
        break;
      }
      case xenos::PM4_SET_CONSTANT2:
      case xenos::PM4_SET_SHADER_CONSTANTS: {
        if (words < 1) break;
        const uint32_t index = data.Read() & 0xFFFF;
        if (const uint32_t* raw = pm4_fast_ ? ContiguousWords(data, words - 1) : nullptr) {
          WriteConstantRunRaw(index, words - 1, raw);
        } else {
          WriteConstantRun(index, words - 1, [&] { return data.Read(); });
        }
        break;
      }
      case xenos::PM4_LOAD_ALU_CONSTANT: {
        if (words < 3) break;
        const uint32_t address = data.Read() & 0x3FFFFFFF;
        const uint32_t type_index = data.Read();
        const uint32_t n = data.Read() & 0xFFF;
        const uint32_t base = ConstantBase((type_index >> 16) & 0xFF);
        if (base != UINT32_MAX) {
          const uint8_t* src = memory_->TranslatePhysical(address);
          const uint32_t index = base + (type_index & 0x7FF);
          uint32_t i = 0;
          if (pm4_fast_) {
            WriteConstantRunRaw(index, n, reinterpret_cast<const uint32_t*>(src));
          } else {
            WriteConstantRun(index, n, [&] { return rex::memory::load_and_swap<uint32_t>(src + size_t(i++) * 4); });
          }
        }
        break;
      }
      case xenos::PM4_SET_BIN_MASK_LO:
        if (words >= 1) bin_mask_ = (bin_mask_ & 0xFFFFFFFF00000000ull) | data.Read();
        break;
      case xenos::PM4_SET_BIN_MASK_HI:
        if (words >= 1) bin_mask_ = (bin_mask_ & 0xFFFFFFFFull) | (uint64_t(data.Read()) << 32);
        break;
      case xenos::PM4_SET_BIN_SELECT_LO:
        if (words >= 1) bin_select_ = (bin_select_ & 0xFFFFFFFF00000000ull) | data.Read();
        TilesSelectChanged();
        break;
      case xenos::PM4_SET_BIN_SELECT_HI:
        if (words >= 1) bin_select_ = (bin_select_ & 0xFFFFFFFFull) | (uint64_t(data.Read()) << 32);
        TilesSelectChanged();
        break;
      case xenos::PM4_SET_BIN_MASK:
        if (words >= 2) {
          const uint64_t hi = data.Read(), lo = data.Read();
          bin_mask_ = (hi << 32) | lo;
        }
        break;
      case xenos::PM4_SET_BIN_SELECT:
        if (words >= 2) {
          const uint64_t hi = data.Read(), lo = data.Read();
          bin_select_ = (hi << 32) | lo;
        }
        TilesSelectChanged();
        break;
      case xenos::PM4_DRAW_INDX:
      case xenos::PM4_DRAW_INDX_2: {
        const uint32_t skip = opcode == xenos::PM4_DRAW_INDX ? 1 : 0;
        if (words < skip + 1) break;
        if (skip) data.Read();
        const uint32_t initiator = data.Read();
        WriteRegister(kRegVgtDrawInitiator, initiator);
        if (((initiator >> 6) & 0x3) == uint32_t(xenos::SourceSelect::kDMA) && words >= skip + 3) {
          WriteRegister(kRegVgtDmaBase, data.Read());
          WriteRegister(kRegVgtDmaSize, data.Read());
        }
        if ((Register(kRegRbModeControl) & 0x7) == uint32_t(xenos::EdramMode::kCopy)) {
          ++copies_;
          resolve_destinations_.insert(Register(rex::graphics::XE_GPU_REG_RB_COPY_DEST_BASE) & 0x1FFFF000u);
          if (trace_phase_ == 1) TraceCopy();
          const auto copy_start = Clock::now();
          Copy();
          submit_ns_ += uint64_t(std::chrono::duration_cast<std::chrono::nanoseconds>(Clock::now() - copy_start).count());
        } else {
          ++draws_;
          if (depth > 0) ++draws_indirect_;
          PairDraw();
          trace_result_ = -1;
          tiles_.draw_predicated = (packet & 0x1) != 0;
          if (draw_vs_ && (draw_ps_ || (Register(kRegRbModeControl) & 0x7) == 5)) {
            const auto draw_start = Clock::now();
            Draw();
            submit_ns_ += uint64_t(std::chrono::duration_cast<std::chrono::nanoseconds>(Clock::now() - draw_start).count());
          } else {
            ++draws_unidentified_;
            ++missing_draw_pairs_[{draw_vs_ ? 0 : current_vs_hash_, draw_ps_ ? 0 : current_ps_hash_}];
          }
          if (trace_phase_ == 1) TraceDraw();
        }
        break;
      }
      case xenos::PM4_IM_LOAD: {
        if (words < 2) break;
        const uint32_t address_type = data.Read();
        const uint32_t size = data.Read() & 0xFFFF;
        im_load_address_ = address_type & 0x1FFFFFFCu;
        const uint8_t* src = memory_->TranslatePhysical(address_type & ~3u);
        const uint32_t load_type = address_type & 0x3;
        if (raw_microcode_ && load_type <= 1 && ReloadsSameMicrocode(load_type, src, size)) break;
        if (raw_microcode_ && load_type <= 1 && LoadMemoHit(load_type, src, size)) break;
        microcode_.resize(size);
        for (uint32_t i = 0; i < size; ++i) {
          microcode_[i] = rex::memory::load_and_swap<uint32_t>(src + size_t(i) * 4);
        }
        IdentifyShader(load_type);
        if (raw_microcode_ && load_type <= 1) {
          auto& raw = load_type == 1 ? raw_ps_ : raw_vs_;
          raw.assign(reinterpret_cast<const uint32_t*>(src), reinterpret_cast<const uint32_t*>(src) + size);
          (load_type == 1 ? raw_ps_valid_ : raw_vs_valid_) = true;
          LoadMemoStore(load_type);
        }
        break;
      }
      case xenos::PM4_IM_LOAD_IMMEDIATE: {
        if (words < 2) break;
        const uint32_t type = data.Read();
        const uint32_t size = data.Read() & 0xFFFF;
        if (size > words - 2) break;
        im_load_address_ = 0;
        microcode_.resize(size);
        for (uint32_t i = 0; i < size; ++i) microcode_[i] = data.Read();
        IdentifyShader(type & 0x3);
        if ((type & 0x3) == 0) raw_vs_valid_ = false;
        else if ((type & 0x3) == 1) raw_ps_valid_ = false;
        break;
      }
      case xenos::PM4_NOP:
        if (words >= 2 && data.Peek() == direct::kMagic) {
          ++markers_reached_;
          pm4_words_ -= words + 1;
          data.Advance(1);
          const uint32_t seq = data.Read();
          ApplyDirectRecord(seq, data, words + 1, depth);
        } else if (words >= 8 && data.Peek() == kApiClearBegin) {
          data.Advance(1);
          if (api_clear_.armed) ++api_clear_.left_open;
          api_clear_.armed = true;
          for (int32_t& v : api_clear_.rect) v = int32_t(data.Read());
          api_clear_.rt0_size = data.Read();
          api_clear_.depth_size = data.Read();
          data.Advance(1);
          ++api_clear_.markers;
        } else if (words >= 1 && data.Peek() == kApiClearEnd) {
          api_clear_.armed = false;
        } else if (words >= 2 && data.Peek() == kApiResolveBegin) {
          data.Advance(1);
          api_resolve_.armed = true;
          api_resolve_.whole_size = data.Read();
          ++api_resolve_.markers;
        } else if (words >= 1 && data.Peek() == kApiResolveEnd) {
          api_resolve_.armed = false;
        }
        break;
      default: break;
    }
  }

  struct DirectEntry {
    uint32_t seq;
    uint64_t pos;
    uint64_t swap;
    bool reached;
  };

  void ApplyDirectRecord(uint32_t seq, Reader rest, uint32_t region, int depth) {
    using namespace direct;
    const uint32_t marker = packet_address_;
    const uint32_t* rec = nullptr;
    auto* entry = FindEntry(seq);
    if (!entry) {
      IndexDirectRecords();
      entry = FindEntry(seq);
    }
    if (entry) {
      auto it = entry;
      if (it->reached) ++direct_replayed_;
      it->reached = true;
      rec = g_ring.get() + (it->pos & (kRingWords - 1));
    } else if (auto* kept = FindKept(seq)) {
      ++direct_kept_hits_;
      const std::array<uint32_t, kRecordHeader> head = *kept;
      (*kept)[1] = 0;
      --direct_kept_live_;
      ParseRegionAgain(head.data(), rest, region, marker, depth);
      std::memcpy(memory_->TranslatePhysical(marker), head.data() + 3, 12);
      ++direct_restored_;
      return;
    } else {
      if (direct_lost_++ < 8)
        REXLOG_ERROR("[native] direct-state record {} at {:08X} not found (ring {} to {}, {} kept): its draw state is "
                     "missing; no more records", seq, marker,
                     direct_entries_.empty() ? 0 : direct_entries_.front().seq,
                     direct_entries_.empty() ? 0 : direct_entries_.back().seq, direct_kept_live_);
      g_failed.store(true, std::memory_order_relaxed);
      return;
    }
    const uint32_t total = rec[1];
    if (direct_check_ > 0 || g_verify_all) {
      if (direct_check_ > 0) --direct_check_;
      ++direct_ring_checked_;
      if (!RecordMatchesRegion(rec, rest, region, marker)) {
        ::me::native::VerifyDifference();
        g_failed.store(true, std::memory_order_relaxed);
        if (direct_ring_differences_++ < 8) {
          REXLOG_ERROR("[native] DIFFERENCE: direct-state record {} differs from the packets the command buffer holds "
                       "at {:08X} ({} words) when the ring reaches them; those packets are used, and no more records",
                       seq, marker, region);
          RegionWords(rec, rest, region);
          uint32_t n = 0, decoded_region = 0;
          bool draw = false;
          direct_decoded_.resize(size_t(region) * 2 + 4);
          if (g_whole.load(std::memory_order_relaxed)) {
            uint32_t* out = direct_decoded_.data();
            decoded_region = DecodePiece(reinterpret_cast<const uint8_t*>(direct_scratch_.data()), marker, region, 0, out);
            n = uint32_t(out - direct_decoded_.data());
            REXLOG_ERROR("[native] the region decodes now to {} words of {} ({} operation words)", decoded_region,
                         region, n);
            if (!g_diag_writer.empty()) {
              const auto& then = g_diag_words[seq & (kDiagSlots - 1)];
              std::string was, is;
              for (uint32_t k = 0; k < then[47]; ++k) was += fmt::format(" {:08X}", __builtin_bswap32(then[k]));
              for (uint32_t k = 0; k < std::min<uint32_t>(region, 47); ++k)
                is += fmt::format(" {:08X}", __builtin_bswap32(direct_scratch_[k]));
              REXLOG_ERROR("[native] record {} was made by sub_{:08X}; its region then:{}", seq,
                           g_diag_writer[seq & (kDiagSlots - 1)], was);
              REXLOG_ERROR("[native] and now:{}", is);
            }
          } else {
            DecodeRegion(reinterpret_cast<const uint8_t*>(direct_scratch_.data()), marker, region,
                         direct_decoded_.data(), n, decoded_region, draw);
          }
          const uint32_t size = total - kRecordHeader;
          for (uint32_t i = 0; i < std::min(n, size); ++i) {
            if (rec[kRecordHeader + i] != direct_decoded_[i]) {
              uint32_t o = 0, at = 0;
              while (o < size) {
                const uint32_t tag = rec[kRecordHeader + o], kind = tag & 0xFF, count = tag >> 8;
                const uint32_t len = kind == kType1 ? 4 : kind == kType3Ref ? 3 : kind == kType3 ? 3 + count : 2 + count;
                if (o + len > i) break;
                o += len;
                ++at;
              }
              const uint32_t tag = o < size ? rec[kRecordHeader + o] : 0;
              REXLOG_ERROR("[native] first difference at operation word {} of {} (decoded now {}): record {:08X}, "
                           "command buffer {:08X}; in operation {} (kind {}, count {}, header or register {:08X}, "
                           "packet {:08X}, word {} of it)", i, size, n, rec[kRecordHeader + i], direct_decoded_[i], at,
                           tag & 0xFF, tag >> 8, o + 1 < size ? rec[kRecordHeader + o + 1] : 0,
                           o + 2 < size ? rec[kRecordHeader + o + 2] : 0, i - o);
              break;
            }
          }
        }
        ParseRegionAgain(rec, rest, region, marker, depth);
        return;
      }
    }
    ApplyOps(rec + kRecordHeader, rec + total, depth);
    ++direct_applied_;
  }

  static constexpr uint32_t kStaticWords = 4096, kStaticEntries = 1024, kStaticRewrites = 3;
  struct StaticEntry {
    uint32_t length = 0;
    uint32_t rewrites = 0;
    bool decoded = false;
    std::vector<uint32_t> words;
    std::vector<uint32_t> ops;
  };
  bool StaticBuffer(const uint8_t* src, uint32_t address, uint32_t length, int depth) {
    using namespace banjo::records;
    if (length < 3 || length > kStaticWords) return false;
    {
      uint32_t size = 0;
      if (Classify(src, 0, length, size) == Kind::kOurs) return false;
    }
    auto it = static_buffers_.find(address);
    if (it == static_buffers_.end()) {
      if (static_buffers_.size() >= kStaticEntries) return false;
      StaticEntry e;
      e.length = length;
      e.words.assign(reinterpret_cast<const uint32_t*>(src), reinterpret_cast<const uint32_t*>(src) + length);
      static_buffers_.emplace(address, std::move(e));
      return false;
    }
    StaticEntry& e = it->second;
    if (e.rewrites >= kStaticRewrites) return false;
    if (e.length != length || std::memcmp(e.words.data(), src, size_t(length) * 4) != 0) {
      e.length = length;
      e.decoded = false;
      if (++e.rewrites >= kStaticRewrites) {
        e.words = {};
        e.ops = {};
      } else {
        e.words.assign(reinterpret_cast<const uint32_t*>(src), reinterpret_cast<const uint32_t*>(src) + length);
      }
      ++static_changed_;
      return false;
    }
    if (!e.decoded) {
      e.ops.resize(size_t(length) * 2 + 4);
      uint32_t* out = e.ops.data();
      for (uint32_t i = 0; i < length;) {
        uint32_t size = 0;
        Kind kind = Classify(src, i, length, size);
        if (kind == Kind::kPartial || kind == Kind::kOurs) {
          e.length = 0;
          return false;
        }
        if (kind == Kind::kBarrier) kind = Kind::kCopy;
        out = Emit(src, address, i, size, kind, out);
        i += size;
      }
      e.ops.resize(size_t(out - e.ops.data()));
      e.decoded = true;
      ++static_decoded_;
    }
    ++static_runs_;
    static_words_ += length;
    ApplyOps(e.ops.data(), e.ops.data() + e.ops.size(), depth);
    return true;
  }
  bool static_on_ = false;
  std::unordered_map<uint32_t, StaticEntry> static_buffers_;
  uint64_t static_runs_ = 0, static_words_ = 0, static_decoded_ = 0, static_changed_ = 0;

  void ApplyOps(const uint32_t* op, const uint32_t* const end, int depth) {
    using namespace direct;
    while (op < end) {
      const uint32_t tag = *op++;
      const uint32_t count = tag >> 8;
      switch (tag & 0xFF) {
        case kRun: {
          const uint32_t index = *op++;
          WriteConstantRunHost(index, count, op);
          op += count;
          break;
        }
        case kRunSingle: {
          const uint32_t index = *op++;
          for (uint32_t i = 0; i < count; ++i) WriteRegister(index, op[i]);
          op += count;
          break;
        }
        case kType1: {
          const uint32_t h = op[0];
          WriteRegister(h & 0x7FF, op[1]);
          WriteRegister((h >> 11) & 0x7FF, op[2]);
          op += 3;
          break;
        }
        case kType3: {
          const uint32_t h = op[0];
          packet_address_ = op[1];
          tiles_.packet_predicated = h & 0x1;
          ++packets_;
          ++record_type3_ops_;
          Reader r;
          r.base = reinterpret_cast<const uint8_t*>(op + 2);
          r.physical = op[1] + 4;
          r.mask = 0;
          r.pos = 0;
          r.end = count;
          Type3(r, h, count, depth);
          op += 2 + count;
          break;
        }
        case kType3Ref: {
          const uint32_t h = op[0];
          packet_address_ = op[1];
          tiles_.packet_predicated = h & 0x1;
          ++packets_;
          ++record_type3_ops_;
          Reader r;
          r.base = memory_->TranslatePhysical(op[1] + 4);
          r.physical = op[1] + 4;
          r.mask = 0;
          r.pos = 0;
          r.end = count;
          Type3(r, h, count, depth);
          op += 2;
          break;
        }
        default:
          op = end;
          break;
      }
    }
  }

  DirectEntry* FindEntry(uint32_t seq) {
    DirectEntry* const none = nullptr;
    if (direct_entries_.empty()) return none;
    const uint32_t offset = seq - direct_entries_.front().seq;
    if (offset < direct_entries_.size() && direct_entries_[offset].seq == seq) return &direct_entries_[offset];
    if (int32_t(seq - direct_entries_.front().seq) < 0 || int32_t(seq - direct_entries_.back().seq) > 0) return none;
    auto it = std::lower_bound(direct_entries_.begin(), direct_entries_.end(), seq,
                               [](const DirectEntry& e, uint32_t v) { return int32_t(e.seq - v) < 0; });
    return it != direct_entries_.end() && it->seq == seq ? &*it : none;
  }

  void IndexDirectRecords() {
    using namespace direct;
    const uint32_t* ring = g_ring.get();
    if (!ring) return;
    constexpr uint64_t mask = kRingWords - 1;
    const uint64_t head = g_head.load(std::memory_order_acquire);
    while (direct_scanned_ < head) {
      const uint32_t s = ring[direct_scanned_ & mask];
      if (s == kPad) {
        direct_scanned_ = (direct_scanned_ | mask) + 1;
        continue;
      }
      direct_entries_.push_back({s, direct_scanned_, swaps_, false});
      direct_scanned_ += ring[(direct_scanned_ & mask) + 1];
    }
  }

  void RegionWords(const uint32_t* rec, Reader rest, uint32_t region) {
    direct_scratch_.resize(std::max<uint32_t>(region, 3));
    for (uint32_t i = 0; i < 3; ++i) direct_scratch_[i] = rec[3 + i];
    for (uint32_t i = 3; i < region; ++i) direct_scratch_[i] = __builtin_bswap32(rest.Read());
  }

  void ParseRegionAgain(const uint32_t* rec, Reader rest, uint32_t region, uint32_t marker, int depth) {
    RegionWords(rec, rest, region);
    std::vector<uint32_t> words;
    words.swap(direct_scratch_);
    Reader r;
    r.base = reinterpret_cast<const uint8_t*>(words.data());
    r.physical = marker;
    r.mask = 0;
    r.pos = 0;
    r.end = region;
    while (r.Pending()) {
      if (!Packet(r, depth)) break;
    }
    words.swap(direct_scratch_);
  }

  bool RecordMatchesRegion(const uint32_t* rec, Reader rest, uint32_t region, uint32_t marker) {
    using namespace direct;
    if (rec[2] != marker) return false;
    RegionWords(rec, rest, region);
    const uint32_t size = rec[1] - kRecordHeader;
    direct_decoded_.resize(size_t(region) * 2 + 4);
    if (g_whole.load(std::memory_order_relaxed)) {
      const uint8_t* src = reinterpret_cast<const uint8_t*>(direct_scratch_.data());
      uint32_t* out = direct_decoded_.data();
      if (DecodePiece(src, marker, region, 0, out) != region || uint32_t(out - direct_decoded_.data()) != size)
        return false;
      return std::memcmp(direct_decoded_.data(), rec + kRecordHeader, size_t(size) * 4) == 0;
    }
    uint32_t n = 0, decoded_region = 0;
    bool draw = false;
    if (DecodeRegion(reinterpret_cast<const uint8_t*>(direct_scratch_.data()), marker, region, direct_decoded_.data(),
                     n, decoded_region, draw) != Decode::kOk ||
        draw || decoded_region != region || n != size)
      return false;
    return std::memcmp(direct_decoded_.data(), rec + kRecordHeader, size_t(size) * 4) == 0;
  }

  bool MarkerStillThere(const uint32_t* rec) const {
    const uint8_t* m = memory_->TranslatePhysical(rec[2]);
    const uint32_t h = rex::memory::load_and_swap<uint32_t>(m);
    return (h >> 30) == 3 && ((h >> 8) & 0x7F) == xenos::PM4_NOP &&
           rex::memory::load_and_swap<uint32_t>(m + 4) == direct::kMagic &&
           rex::memory::load_and_swap<uint32_t>(m + 8) == rec[0];
  }

  void DirectStateAb() {
    if (ab_seconds_ <= 0) return;
    const bool off = ::me::native::g_ab_off_target.load(std::memory_order_relaxed) != 0;
    AbHalf& h = ab_[off ? 1 : 0];
    if (split_on_) {
      h.busy_ns += exec_busy_ns_ - ab_exec_busy_ns_;
      ab_exec_busy_ns_ = exec_busy_ns_;
      const uint64_t decoder = ring_busy_ns_ - ring_wait_ns_ - split_call_wait_ns_;
      h.decoder_ns += decoder - ab_decoder_ns_;
      ab_decoder_ns_ = decoder;
    } else {
      h.busy_ns += ring_busy_ns_ - ab_busy_ns_;
      h.wait_ns += ring_wait_ns_ - ab_wait_ns_;
    }
    h.submit_ns += submit_ns_ - ab_submit_ns_;
    ab_submit_ns_ = submit_ns_;
    h.draws += draws_ - ab_draws_;
    ++h.swaps;
    ab_busy_ns_ = ring_busy_ns_;
    ab_wait_ns_ = ring_wait_ns_;
    ab_draws_ = draws_;
    const auto now = Clock::now();
    if (now - ab_switched_ >= std::chrono::seconds(ab_seconds_)) {
      ab_switched_ = now;
      ::me::native::g_ab_off_target.store(off ? 0u : uint32_t(ab_target_), std::memory_order_relaxed);
      static const bool tess_key =
          banjo::EnhancementActive(banjo::EnhancementGroup::kNonCpu, REXCVAR_GET(banjo_gpu_proof_tess_leftover));
      if (draw_extent_estimator_) draw_extent_estimator_->TessellationOnlyExplicit(tess_key && ::me::native::AbOn(4));
      if (ab_target_ == 16) masseffect::native::deferred::SetDirect(!::me::native::AbOn(16));
      REXLOG_INFO("[native] A/B: target {} now {} (swap {})", ab_target_, off ? "on" : "OFF", swaps_);
    }
  }

  void ReleaseDirectRecords() {
    using namespace direct;
    indirect_seen_.clear();
    if (!g_ring) return;
    const auto release_start = Clock::now();
    IndexDirectRecords();
    constexpr uint64_t mask = kRingWords - 1;
    if (direct_kept_live_) {
      for (uint32_t n = 0; n < 256 && !direct_kept_.empty(); ++n) {
        auto& head = direct_kept_[direct_prune_at_++ % direct_kept_.size()];
        if (head[1] && !MarkerStillThere(head.data())) {
          head[1] = 0;
          --direct_kept_live_;
        }
      }
    }
    if (direct_kept_.size() > 2 * direct_kept_live_ + 1024) {
      direct_kept_.erase(std::remove_if(direct_kept_.begin(), direct_kept_.end(),
                                        [](const std::array<uint32_t, kRecordHeader>& h) { return h[1] == 0; }),
                         direct_kept_.end());
      direct_prune_at_ = 0;
    }
    size_t n = 0;
    while (n < direct_entries_.size() && direct_entries_[n].swap + g_keep_swaps <= swaps_) {
      const uint32_t* rec = g_ring.get() + (direct_entries_[n].pos & mask);
      __builtin_prefetch(rec);
      if (n >= 8) __builtin_prefetch(memory_->TranslatePhysical(g_ring[(direct_entries_[n - 8].pos & mask) + 2]));
      ++n;
    }
    for (size_t i = n >= 8 ? n - 8 : 0; i < n; ++i)
      __builtin_prefetch(memory_->TranslatePhysical(g_ring[(direct_entries_[i].pos & mask) + 2]));
    for (size_t i = 0; i < n; ++i) {
      const DirectEntry& e = direct_entries_[i];
      const uint32_t* rec = g_ring.get() + (e.pos & mask);
      if (!e.reached) ++direct_released_unreached_;
      if (MarkerStillThere(rec)) {
        std::array<uint32_t, kRecordHeader> head;
        std::copy(rec, rec + kRecordHeader, head.begin());
        direct_kept_.push_back(head);
        ++direct_kept_live_;
        ++direct_kept_total_;
      }
    }
    direct_entries_.erase(direct_entries_.begin(), direct_entries_.begin() + std::ptrdiff_t(n));
    direct_kept_peak_ = std::max<uint64_t>(direct_kept_peak_, direct_kept_live_);
    g_kept_full.store(direct_kept_live_ > kKeptMax, std::memory_order_relaxed);
    g_tail.store(direct_entries_.empty() ? direct_scanned_ : direct_entries_.front().pos, std::memory_order_release);
    direct_release_ns_ += uint64_t(std::chrono::duration_cast<std::chrono::nanoseconds>(Clock::now() - release_start).count());
  }

  std::array<uint32_t, direct::kRecordHeader>* FindKept(uint32_t seq) {
    auto it = std::lower_bound(direct_kept_.begin(), direct_kept_.end(), seq,
                               [](const std::array<uint32_t, direct::kRecordHeader>& h, uint32_t v) {
                                 return int32_t(h[0] - v) < 0;
                               });
    return it != direct_kept_.end() && (*it)[0] == seq && (*it)[1] ? &*it : nullptr;
  }

  uint32_t Register(uint32_t index) const { return index < kRegisterCount ? registers_[index] : 0; }

  bool EnsureTargets() {
    if (!targets_ && !targets_failed_ && t_decoder) {
      SplitCall([this] { EnsureTargets(); });
      return targets_ != nullptr;
    }
    if (!targets_ && !targets_failed_) {
      targets_ = masseffect::native::TargetsNative::Create(provider_ ? provider_->vulkan_device() : nullptr,
                                                        memory_);
      if (!targets_) {
        targets_failed_ = true;
        REXLOG_ERROR("[native] could not create the native render targets");
      }
    }
    return targets_ != nullptr;
  }

  bool ComputeVertexIdentity(const masseffect::native::ShaderEntry* candidate) const {
    return VertexShaderIdentityMatches(
        {ShaderIdentityStage::Vertex, vs_microcode_},
        {candidate->vertices ? ShaderIdentityStage::Vertex : ShaderIdentityStage::Pixel, candidate->microcode},
        candidate->elements, [](const auto& element) { return element.instruction; });
  }
  bool ComputePixelIdentity(const masseffect::native::ShaderEntry* candidate) const {
    return PixelShaderIdentityMatches(
        {ShaderIdentityStage::Pixel, ps_microcode_},
        {candidate->vertices ? ShaderIdentityStage::Vertex : ShaderIdentityStage::Pixel, candidate->microcode});
  }
  struct IdentityCell {
    const masseffect::native::ShaderEntry* candidate = nullptr;
    uint64_t generation = 0;
    bool result = false;
  };
  static constexpr size_t kIdentityCells = 1024;
  static size_t IdentityCellOf(const void* entry) {
    uintptr_t x = uintptr_t(entry) >> 4;
    x ^= x >> 10;
    return size_t(x) & (kIdentityCells - 1);
  }
  bool FetchCoherent(const masseffect::native::ShaderEntry* entry) {
    if (!identity_flat_) return masseffect::native::FetchCoherent(*entry, vs_microcode_);
    IdentityCell& cell = fc_cells_[IdentityCellOf(entry)];
    if (cell.candidate != entry || cell.generation != vs_identity_generation_) {
      cell = {entry, vs_identity_generation_, masseffect::native::FetchCoherent(*entry, vs_microcode_)};
    } else if (check_identity_ > 0) {
      --check_identity_;
      if (cell.result != masseffect::native::FetchCoherent(*entry, vs_microcode_)) {
        ::me::native::VerifyDifference();
        REXLOG_ERROR("[native] DIFFERENCE: flat fetch-coherence memo disagrees with the direct check (entry n{}); the old "
                     "path from now on", entry->number);
        identity_flat_ = false;
        return masseffect::native::FetchCoherent(*entry, vs_microcode_);
      }
    }
    return cell.result;
  }
  bool MatchesPixelShaderIdentity(const masseffect::native::ShaderEntry* candidate) {
    if (!candidate) return false;
    if (!identity_flat_) return ComputePixelIdentity(candidate);
    IdentityCell& cell = ps_cells_[IdentityCellOf(candidate)];
    if (cell.candidate != candidate || cell.generation != ps_identity_generation_) {
      cell = {candidate, ps_identity_generation_, ComputePixelIdentity(candidate)};
    } else if (check_identity_ > 0) {
      --check_identity_;
      if (cell.result != ComputePixelIdentity(candidate)) {
        ::me::native::VerifyDifference();
        REXLOG_ERROR("[native] DIFFERENCE: flat PS identity memo disagrees with the direct compare (entry n{}); the "
                     "old path from now on", candidate->number);
        identity_flat_ = false;
        return ComputePixelIdentity(candidate);
      }
    }
    return cell.result;
  }

  bool MatchesVertexShaderIdentity(const masseffect::native::ShaderEntry* candidate) {
    if (!candidate) return false;
    if (identity_flat_) {
      IdentityCell& cell = vs_cells_[IdentityCellOf(candidate)];
      if (cell.candidate != candidate || cell.generation != vs_identity_generation_) {
        cell = {candidate, vs_identity_generation_, ComputeVertexIdentity(candidate)};
      } else if (check_identity_ > 0) {
        --check_identity_;
        if (cell.result != ComputeVertexIdentity(candidate)) {
          ::me::native::VerifyDifference();
          REXLOG_ERROR("[native] DIFFERENCE: flat VS identity memo disagrees with the direct compare (entry n{}); the "
                       "old path from now on", candidate->number);
          identity_flat_ = false;
          return ComputeVertexIdentity(candidate);
        }
      }
      return cell.result;
    }
    auto& cached = vs_identity_cache_[candidate];
    if (cached.first != vs_identity_generation_) {
      cached.first = vs_identity_generation_;
      cached.second = VertexShaderIdentityMatches(
          {ShaderIdentityStage::Vertex, vs_microcode_},
          {candidate->vertices ? ShaderIdentityStage::Vertex : ShaderIdentityStage::Pixel,
           candidate->microcode}, candidate->elements,
          [](const auto& element) { return element.instruction; });
    }
    return cached.second;
  }

  void LogVertexWordDiff(const masseffect::native::ShaderEntry& candidate) {
    if (!candidate.vertices || vs_microcode_.empty() || vs_microcode_.size() != candidate.microcode.size() ||
        vs_diff_logged_.size() >= 40) return;
    const uint64_t key = current_vs_hash_ ^ (uint64_t(candidate.number) * 0x9E3779B97F4A7C15ull);
    if (!vs_diff_logged_.insert(key).second) return;
    std::string diffs;
    size_t count = 0;
    for (size_t w = 0; w < vs_microcode_.size(); ++w) {
      if (vs_microcode_[w] == candidate.microcode[w]) continue;
      if (++count <= 24)
        diffs += fmt::format(" [w{} i{}.{} {:08X}>{:08X}]", w, w / 3, w % 3, vs_microcode_[w], candidate.microcode[w]);
    }
    std::string declared;
    for (const auto& element : candidate.elements) declared += fmt::format(" {}", element.instruction);
    REXLOG_WARN("[native] VS word diff loaded_hash={:016X} words={} candidate n{} differing_words={} "
                "(loaded>library, first 24) declared_fetch_instr:{} diffs:{}",
                current_vs_hash_, vs_microcode_.size(), candidate.number, count, declared, diffs);
  }
  std::unordered_set<uint64_t> vs_diff_logged_;

  bool AcceptVertexShaderIdentity(const masseffect::native::ShaderEntry* candidate,
                                  const char* provenance) {
    if (!candidate) return false;
    if (MatchesVertexShaderIdentity(candidate)) return true;
    DumpLoadedVertexVariant(*candidate);
    LogVertexWordDiff(*candidate);
    const uint64_t mismatch = ++vs_identity_mismatches_;
    if (mismatch <= 32) {
      constexpr uint32_t masks[3]{0x0007FFFFu, 0x80000FFFu, 0x80000000u};
      const char* reason = "unknown";
      size_t failed_word = SIZE_MAX;
      uint32_t failed_mask = UINT32_MAX;
      if (!candidate->vertices) reason = "wrong-stage";
      else if (vs_microcode_.empty()) reason = "empty-loaded";
      else if (vs_microcode_.size() != candidate->microcode.size()) reason = "word-count";
      else {
        bool failed = false;
        for (const auto& element : candidate->elements) {
          const size_t start = size_t(element.instruction) * 3;
          if (start + 3 > candidate->microcode.size()) {
            reason = "declared-fetch-out-of-bounds";
            failed_word = start;
            failed = true;
            break;
          }
          if ((candidate->microcode[start] & 0x1Fu) != 0u) {
            reason = "declared-fetch-opcode";
            failed_word = start;
            failed = true;
            break;
          }
          for (size_t lane = 0; lane < 3; ++lane) {
            if ((candidate->microcode[start + lane] & masks[lane]) !=
                candidate->microcode[start + lane]) {
              reason = "candidate-not-normalized";
              failed_word = start + lane;
              failed_mask = masks[lane];
              failed = true;
              break;
            }
          }
          if (failed) break;
          if (!VertexFetchSwizzleRepresentable(candidate->microcode[start + 1] & 0xFFFu,
                                               vs_microcode_[start + 1] & 0xFFFu)) {
            reason = "unrepresentable-fetch-swizzle";
            failed_word = start + 1;
            failed_mask = 0xFFFu;
            failed = true;
            break;
          }
        }
        if (!failed) {
          for (size_t word = 0; word < vs_microcode_.size(); ++word) {
            uint32_t mask = UINT32_MAX;
            for (const auto& element : candidate->elements) {
              const size_t start = size_t(element.instruction) * 3;
              if (word >= start && word - start < 3) {
                mask = word - start == 1 ? 0x80000000u : masks[word - start];
                break;
              }
            }
            if ((vs_microcode_[word] & mask) != (candidate->microcode[word] & mask)) {
              reason = mask == UINT32_MAX ? "non-fetch-word" : "masked-fetch-word";
              failed_word = word;
              failed_mask = mask;
              break;
            }
          }
        }
      }
      const uint32_t raw = failed_word < vs_microcode_.size() ? vs_microcode_[failed_word] : 0;
      const uint32_t selected = failed_word < candidate->microcode.size()
                                    ? candidate->microcode[failed_word] : 0;
      std::string declared;
      for (const auto& element : candidate->elements)
        declared += fmt::format(" {}", element.instruction);
      REXLOG_WARN("[native] VS identity detail mismatch={} reason={} word={} instruction={} lane={} "
                  "loaded={:08X} selected={:08X} mask={:08X} masked_loaded={:08X} declared_triples={}",
                  mismatch, reason, failed_word, failed_word / 3, failed_word % 3,
                  raw, selected, failed_mask, raw & failed_mask, declared);
    }
    if (mismatch <= 32 || (mismatch & 255) == 0) {
      const uint64_t selected_hash = XXH3_64bits(candidate->microcode.data(),
                                                candidate->microcode.size() * sizeof(uint32_t));
      REXLOG_WARN("[native] VS identity mismatch {} draw={} packet={:08X} "
                  "provenance={} loaded_host_hash={:016X} loaded_words={} selected_n={} "
                  "selected_stage={} selected_normalized_host_hash={:016X} selected_words={} "
                  "selected_container={:016X}",
                  mismatch, draws_, packet_address_, provenance,
                  current_vs_hash_, vs_microcode_.size(), candidate->number,
                  candidate->vertices ? "VS" : "PS", selected_hash, candidate->microcode.size(),
                  candidate->shader ? candidate->shader->fingerprint : 0);
    }
    return false;
  }

  const masseffect::native::ShaderEntry* PreferVertexShaderCandidate(
      const masseffect::native::ShaderEntry* current,
      const masseffect::native::ShaderEntry* candidate, const char* provenance) {
    if (!candidate || !AcceptVertexShaderIdentity(candidate, provenance)) return current;
    return ShouldReplaceVertexCandidate(current != nullptr, MatchesVertexShaderIdentity(current),
                                        true, MatchesVertexShaderIdentity(candidate),
                                        false)
               ? candidate : current;
  }

  bool AcceptPixelShaderIdentity(const masseffect::native::ShaderEntry* candidate,
                                  const char* provenance) {
    if (!candidate) return false;
    const bool matches = MatchesPixelShaderIdentity(candidate);
    if (matches) return true;
    const uint64_t mismatch = ++ps_identity_mismatches_;
    if (mismatch <= 32 || (mismatch & 255) == 0) {
      const uint64_t selected_hash = XXH3_64bits(candidate->microcode.data(),
                                                candidate->microcode.size() * sizeof(uint32_t));
      REXLOG_WARN("[native] PS identity mismatch {} draw={} packet={:08X} "
                  "provenance={} loaded_host_hash={:016X} loaded_words={} selected_n={} "
                  "selected_stage={} selected_host_hash={:016X} selected_words={} "
                  "selected_container={:016X}",
                  mismatch, draws_, packet_address_, provenance,
                  current_ps_hash_, ps_microcode_.size(), candidate->number,
                  candidate->vertices ? "VS" : "PS", selected_hash, candidate->microcode.size(),
                  candidate->shader ? candidate->shader->fingerprint : 0);
    }
    return false;
  }

  bool ReloadsSameMicrocode(uint32_t type, const uint8_t* src, uint32_t size) {
    if (!REXCVAR_GET(masseffect_native_repeated_identity)) return false;
    const auto& raw = type == 1 ? raw_ps_ : raw_vs_;
    const auto* previous_entry = type == 1 ? ps_ : vs_;
    if (!previous_entry || !(type == 1 ? raw_ps_valid_ : raw_vs_valid_) || raw.size() != size ||
        (type == 1 ? last_ps_load_address_ : last_vs_load_address_) != im_load_address_ ||
        !SameProgram(raw.data(), src, size)) {
      return false;
    }
    if (check_raw_ > 0) {
      --check_raw_;
      const auto& swapped = type == 1 ? ps_microcode_ : vs_microcode_;
      bool equal = swapped.size() == size;
      for (uint32_t i = 0; equal && i < size; ++i)
        equal = swapped[i] == rex::memory::load_and_swap<uint32_t>(src + size_t(i) * 4);
      if (!equal) {
        ::me::native::VerifyDifference();
        REXLOG_ERROR("[native] DIFFERENCE: raw microcode compare said 'same program' ({} words, type {}, address "
                     "{:08X}) but the swapped words differ; the old path from now on", size, type, im_load_address_);
        raw_microcode_ = false;
        return false;
      }
    }
    ++shader_loads_reused_;
    return true;
  }

  struct LoadMemo {
    uint32_t address = 0;
    uint32_t type = 0;
    std::vector<uint32_t> raw;
    std::vector<uint32_t> swapped;
    uint64_t hash = 0;
    uint64_t identity_generation = 0;
    const masseffect::native::ShaderEntry* entry = nullptr;
    bool lent = false;
  };
  static constexpr size_t kLoadMemoSlots = 4096;
  static size_t LoadMemoSlot(uint32_t address, uint32_t type) {
    return (size_t(((address >> 2) * 0x9E3779B1u) >> 20) ^ (type * 0x555u)) & (kLoadMemoSlots - 1);
  }

  static bool SameProgram(const uint32_t* held, const uint8_t* src, uint32_t size) {
    return std::memcmp(held, src, size_t(size) * 4) == 0;
  }

  void LoadMemoReturn(uint32_t type) {
    int32_t& lent = load_memo_lent_[type];
    if (lent < 0) return;
    LoadMemo& m = load_memo_[size_t(lent)];
    (type == 1 ? ps_microcode_ : vs_microcode_).swap(m.swapped);
    (type == 1 ? raw_ps_ : raw_vs_).swap(m.raw);
    m.lent = false;
    lent = -1;
    (type == 1 ? raw_ps_valid_ : raw_vs_valid_) = false;
    (type == 1 ? last_ps_load_address_ : last_vs_load_address_) = 0xFFFFFFFFu;
  }

  void LoadMemoClear() {
    if (load_memo_.empty()) return;
    LoadMemoReturn(0);
    LoadMemoReturn(1);
    for (LoadMemo& m : load_memo_) m.address = 0;
  }

  bool LoadMemoHit(uint32_t type, const uint8_t* src, uint32_t size) {
    if (load_memo_.empty() || load_memo_failed_ || !im_load_address_ || !::me::native::AbOn(12)) return false;
    const size_t index = LoadMemoSlot(im_load_address_, type);
    LoadMemo& m = load_memo_[index];
    if (m.address != im_load_address_ || m.type != type || m.lent || m.raw.size() != size ||
        !SameProgram(m.raw.data(), src, size)) {
      return false;
    }
    static const bool verify = REXCVAR_GET(banjo_cpu_verify);
    if (load_memo_checks_ > 0 || verify) {
      if (load_memo_checks_ > 0) --load_memo_checks_;
      ++load_memo_checked_;
      ::me::native::g_verify_native_checks.fetch_add(1, std::memory_order_relaxed);
      bool same = m.swapped.size() == size;
      for (uint32_t i = 0; same && i < size; ++i)
        same = m.swapped[i] == rex::memory::load_and_swap<uint32_t>(src + size_t(i) * 4);
      const uint64_t hash = same ? XXH3_64bits(m.swapped.data(), m.swapped.size() * sizeof(uint32_t)) : 0;
      const auto it = identity_memo_.find(hash ^ (uint64_t(type) << 63) ^ (uint64_t(size) << 40));
      if (!same || hash != m.hash || it == identity_memo_.end() || it->second != m.entry) {
        ::me::native::VerifyDifference();
        load_memo_failed_ = true;
        REXLOG_ERROR("[native] DIFFERENCE: shader load memo (banjo_ring_shader_load_memo): the program at {:08X} "
                     "({} words, type {}) is not what the content memo gives ({}); the old path from now on",
                     im_load_address_, size, type, !same ? "words" : hash != m.hash ? "hash" : "entry");
        LoadMemoClear();
        return false;
      }
    }
    LoadMemoReturn(type);
    (type == 1 ? ps_microcode_ : vs_microcode_).swap(m.swapped);
    (type == 1 ? raw_ps_ : raw_vs_).swap(m.raw);
    m.lent = true;
    load_memo_lent_[type] = int32_t(index);
    (type == 1 ? raw_ps_valid_ : raw_vs_valid_) = true;
    (type == 1 ? last_ps_load_address_ : last_vs_load_address_) = im_load_address_;
    if (type == 1) {
      ps_identity_generation_ = m.identity_generation;
      current_ps_hash_ = m.hash;
      ps_ = m.entry;
    } else {
      vs_identity_generation_ = m.identity_generation;
      current_vs_hash_ = m.hash;
      vs_ = m.entry;
      gen_vs_ = ++gen_microcode_;
    }
    ++shaders_identified_;
    ++identity_memo_hits_;
    ++load_memo_hits_;
    return true;
  }

  void LoadMemoStore(uint32_t type) {
    if (load_memo_.empty() || load_memo_failed_ || !im_load_address_) return;
    const masseffect::native::ShaderEntry* const entry = type == 1 ? ps_ : vs_;
    if (!entry || !REXCVAR_GET(masseffect_native_identity_memo)) return;
    LoadMemo& m = load_memo_[LoadMemoSlot(im_load_address_, type)];
    if (m.lent) return;
    m.address = im_load_address_;
    m.type = type;
    m.raw = type == 1 ? raw_ps_ : raw_vs_;
    m.swapped = type == 1 ? ps_microcode_ : vs_microcode_;
    m.hash = type == 1 ? current_ps_hash_ : current_vs_hash_;
    m.identity_generation = type == 1 ? ps_identity_generation_ : vs_identity_generation_;
    m.entry = entry;
    ++load_memo_stores_;
  }

  void IdentifyShader(uint32_t type) {
    if (type > 1) return;
    LoadMemoReturn(type);
    if (REXCVAR_GET(masseffect_native_repeated_identity)) {
      const auto& previous = type == 1 ? ps_microcode_ : vs_microcode_;
      const auto* previous_entry = type == 1 ? ps_ : vs_;
      if (previous_entry && previous.size() == microcode_.size() &&
          (type == 1 ? last_ps_load_address_ : last_vs_load_address_) == im_load_address_ &&
          std::memcmp(previous.data(), microcode_.data(), microcode_.size() * sizeof(uint32_t)) == 0) {
        ++shader_loads_reused_;
        return;
      }
    }
    (type == 1 ? last_ps_load_address_ : last_vs_load_address_) = im_load_address_;
    const uint64_t memo_hash = XXH3_64bits(microcode_.data(), microcode_.size() * sizeof(uint32_t));
    const uint64_t memo_key = memo_hash ^ (uint64_t(type) << 63) ^ (uint64_t(microcode_.size()) << 40);
    if (REXCVAR_GET(masseffect_native_identity_memo)) {
      const auto it = identity_memo_.find(memo_key);
      if (it != identity_memo_.end()) {
        if (type == 1) {
          ps_microcode_ = microcode_;
          ps_identity_generation_ = ++identity_generations_;
          current_ps_hash_ = memo_hash;
          ps_ = it->second;
        } else {
          vs_microcode_ = microcode_;
          current_vs_hash_ = memo_hash;
          vs_identity_generation_ = ++identity_generations_;
          vs_ = it->second;
          gen_vs_ = ++gen_microcode_;
        }
        ++shaders_identified_;
        ++identity_memo_hits_;
        return;
      }
    }
    if (type == 1) {
      ps_microcode_ = microcode_;
      ps_identity_generation_ = ++identity_generations_;
      current_ps_hash_ = memo_hash;
    } else {
      vs_microcode_ = microcode_;
      current_vs_hash_ = memo_hash;
      vs_identity_generation_ = ++identity_generations_;
    }
    const masseffect::native::ShaderEntry* by_address =
        im_load_address_ ? ByAddress(im_load_address_) : nullptr;
    const masseffect::native::ShaderEntry* entry = nullptr;
    if (type == 0) {
      const masseffect::native::ShaderEntry* observed = nullptr;
      entry = ByCode(microcode_, true, &observed);
      if (observed && !AcceptVertexShaderIdentity(observed, "identify-code")) entry = nullptr;
      if (entry && (entry->microcode.size() != microcode_.size() ||
                    !masseffect::native::FetchCoherent(*entry, microcode_))) {
        entry = nullptr;
      }
      if (!MatchesVertexShaderIdentity(entry) && shaders_.loaded()) {
        const auto* matched = shaders_.Identify(true, microcode_);
        entry = PreferVertexShaderCandidate(entry, matched, "identify-library");
      }
      if (by_address && (!entry || (!MatchesVertexShaderIdentity(entry) &&
                                   MatchesVertexShaderIdentity(by_address))) &&
          by_address->microcode.size() == microcode_.size() &&
          masseffect::native::FetchCoherent(*by_address, microcode_)) {
        entry = PreferVertexShaderCandidate(entry, by_address, "identify-address");
      }
      if (entry == by_address && entry) ++shaders_by_address_;
      else if (entry) ++shaders_by_code_;
    } else {
      if (by_address &&
          AcceptPixelShaderIdentity(by_address, "identify-address")) {
        entry = by_address;
        ++shaders_by_address_;
      }
      if (!entry) {
        const masseffect::native::ShaderEntry* observed = nullptr;
        const auto* code_entry = ByCode(microcode_, false, &observed);
        const bool accepted = observed && AcceptPixelShaderIdentity(observed, "identify-code");
        if (code_entry && accepted) {
          entry = code_entry;
          ++shaders_by_code_;
        }
      }
      if (!entry && shaders_.loaded()) {
        const auto* matched = shaders_.Identify(false, microcode_);
        if (matched && AcceptPixelShaderIdentity(matched, "identify-library")) entry = matched;
      }
    }
    (type == 0 ? vs_ : ps_) = entry;
    (type == 0 ? current_vs_hash_ : current_ps_hash_) = memo_hash;
    if (entry && REXCVAR_GET(masseffect_native_identity_memo)) {
      if (identity_memo_.size() > 8192) {
        identity_memo_.clear();
        LoadMemoClear();
      }
      identity_memo_.emplace(memo_key, entry);
    }
    if (type == 0) {
      gen_vs_ = ++gen_microcode_;
    }
    ++(entry ? shaders_identified_ : shaders_unidentified_);
    if (!entry) {
      ++(im_load_address_ ? (type == 0 ? miss_vs_addr_ : miss_ps_addr_) : miss_immediate_);
      DumpRawMicrocode(type == 0, im_load_address_, microcode_);
      if (!im_load_address_ && shaders_.loaded()) {
        DumpMissingImmediate(shaders_, type == 0, microcode_);
      }
    }
    if (!entry && logged_misses_ < 12) {
      ++logged_misses_;
      std::string keys;
      {
        std::lock_guard<std::mutex> lock(g_by_address_mutex);
        for (const auto& [k, v] : g_by_address) {
          if ((k >> 12) == (im_load_address_ >> 12)) keys += fmt::format(" {:08X}", k);
        }
      }
      REXLOG_INFO("[native] unidentified {} IM_LOAD at {:08X} (keys in page:{}): {} words, {:08X} {:08X} {:08X} {:08X}",
                  type == 0 ? "VS" : "PS", im_load_address_, keys, microcode_.size(), microcode_.size() > 0 ? microcode_[0] : 0,
                  microcode_.size() > 1 ? microcode_[1] : 0, microcode_.size() > 2 ? microcode_[2] : 0,
                  microcode_.size() > 3 ? microcode_[3] : 0);
    }
  }

  void DumpLoadedVertexVariant(const masseffect::native::ShaderEntry& candidate) {
    static const char* const folder = std::getenv("MASSEFFECT_VERTEX_VARIANTS");
    if (!folder || !*folder || !candidate.vertices || !candidate.shader || vs_microcode_.empty() ||
        vs_microcode_.size() != candidate.microcode.size() || dumped_vertex_variants_.size() >= 64) return;
    const auto& original = candidate.shader->original;
    if (original.size() < 28 || original.size() > 8u * 1024 * 1024) return;
    const uint32_t flags = rex::memory::load_and_swap<uint32_t>(original.data());
    const uint32_t virtual_bytes = rex::memory::load_and_swap<uint32_t>(original.data() + 4);
    const uint32_t physical_bytes = rex::memory::load_and_swap<uint32_t>(original.data() + 8);
    const uint32_t header = rex::memory::load_and_swap<uint32_t>(original.data() + 24);
    if ((flags & 0xFFFFFF00u) != 0x102A1100u || !(flags & 1u) || virtual_bytes > original.size() ||
        physical_bytes > original.size() - virtual_bytes || header > virtual_bytes ||
        virtual_bytes - header < 8) return;
    const uint32_t code_offset = rex::memory::load_and_swap<uint32_t>(original.data() + header);
    const uint32_t code_bytes = rex::memory::load_and_swap<uint32_t>(original.data() + header + 4);
    if (code_bytes != vs_microcode_.size() * 4 || code_offset > physical_bytes ||
        code_bytes > physical_bytes - code_offset) return;
    const uint64_t loaded_hash = XXH3_64bits(vs_microcode_.data(), vs_microcode_.size() * 4);
    const uint64_t key = XXH3_64bits_withSeed(original.data(), original.size(), loaded_hash);
    if (!dumped_vertex_variants_.insert(key).second) return;
    std::vector<uint8_t> container(original);
    for (size_t i = 0; i < vs_microcode_.size(); ++i)
      rex::memory::store_and_swap<uint32_t>(container.data() + virtual_bytes + code_offset + i * 4,
                                          vs_microcode_[i]);
    std::error_code ec;
    std::filesystem::create_directories(folder, ec);
    if (ec) { REXLOG_WARN("[native] vertex variant discovery directory failed: {}", ec.message()); return; }
    const auto path = std::filesystem::path(folder) / fmt::format("vs_from_n{}_{:016x}.bin", candidate.number, key);
    const auto pending_path = std::filesystem::path(path.string() + ".pending");
    bool good = false;
    if (auto* file = std::fopen(pending_path.string().c_str(), "wbx")) {
      good = std::fwrite(container.data(), 1, container.size(), file) == container.size();
      if (std::fclose(file) != 0) good = false;
    }
    if (good) {
      std::filesystem::create_hard_link(pending_path, path, ec);
      good = !ec;
    }
    REXLOG_INFO("[native] vertex variant discovery written={} template_n={} loaded_host_hash={:016X} "
                "words={} (complete template retained, NOT verified compatible): {}",
                good, candidate.number, loaded_hash, vs_microcode_.size(), path.string());
  }

  void DumpRewrittenVertexShader(const masseffect::native::ShaderEntry& object_entry) {
    static const char* const folder = std::getenv("MASSEFFECT_SHADER_MISSING");
    if (!folder || !*folder || !object_entry.shader || vs_microcode_.empty()) return;
    const uint64_t code = XXH3_64bits(vs_microcode_.data(), vs_microcode_.size() * sizeof(uint32_t));
    if (!dumped_rewritten_.insert(code).second) return;
    const auto& o = object_entry.shader->original;
    if (o.size() < 28) return;
    const uint32_t vsize = rex::memory::load_and_swap<uint32_t>(o.data() + 4);
    const uint32_t sh = rex::memory::load_and_swap<uint32_t>(o.data() + 24);
    if (vsize > o.size() || sh + 8 > vsize) return;
    const uint32_t bytes = uint32_t(vs_microcode_.size() * 4);
    std::vector<uint8_t> container(o.begin(), o.begin() + vsize);
    rex::memory::store_and_swap<uint32_t>(container.data() + 8, bytes);
    rex::memory::store_and_swap<uint32_t>(container.data() + sh, 0);
    rex::memory::store_and_swap<uint32_t>(container.data() + sh + 4, bytes);
    container.resize(size_t(vsize) + bytes);
    for (size_t i = 0; i < vs_microcode_.size(); ++i) {
      rex::memory::store_and_swap<uint32_t>(container.data() + vsize + i * 4, vs_microcode_[i]);
    }
    std::error_code ec;
    std::filesystem::create_directories(folder, ec);
    const auto path = std::filesystem::path(folder) /
                      fmt::format("vs_{:016x}.bin", XXH3_64bits(container.data(), container.size()));
    if (std::FILE* f = std::fopen(path.string().c_str(), "wb")) {
      std::fwrite(container.data(), 1, container.size(), f);
      std::fclose(f);
      REXLOG_INFO("[native] rewritten Direct3D vertex shader kept: {}", path.string());
    }
  }

  void LookupObjectEntries(uint32_t object_vs, uint32_t object_ps, const masseffect::native::ShaderEntry*& vs,
                           const masseffect::native::ShaderEntry*& ps) {
    vs = ps = nullptr;
    if (pairing_fast_ && LookupObject(object_vs, vs) && LookupObject(object_ps, ps)) {
      if (check_objects_ > 0) {
        --check_objects_;
        const masseffect::native::ShaderEntry* want_vs = nullptr;
        const masseffect::native::ShaderEntry* want_ps = nullptr;
        {
          std::lock_guard<std::mutex> lock(g_by_address_mutex);
          auto a = g_entry_of_object.find(object_vs);
          auto b = g_entry_of_object.find(object_ps);
          if (a != g_entry_of_object.end()) want_vs = a->second;
          if (b != g_entry_of_object.end()) want_ps = b->second;
        }
        if (want_vs != vs || want_ps != ps) {
          const masseffect::native::ShaderEntry* again_vs = nullptr;
          const masseffect::native::ShaderEntry* again_ps = nullptr;
          LookupObject(object_vs, again_vs);
          LookupObject(object_ps, again_ps);
          if (again_vs != want_vs || again_ps != want_ps) {
            ::me::native::VerifyDifference();
            REXLOG_ERROR("[native] DIFFERENCE: lock-free object table: VS {:08X} {} / {}, PS {:08X} {} / {} (table / "
                         "map); the old path from now on", object_vs, static_cast<const void*>(again_vs),
                         static_cast<const void*>(want_vs), object_ps, static_cast<const void*>(again_ps),
                         static_cast<const void*>(want_ps));
            pairing_fast_ = false;
          }
          vs = want_vs;
          ps = want_ps;
        }
      }
      return;
    }
    vs = ps = nullptr;
    std::lock_guard<std::mutex> lock(g_by_address_mutex);
    auto a = g_entry_of_object.find(object_vs);
    auto b = g_entry_of_object.find(object_ps);
    if (a != g_entry_of_object.end()) vs = a->second;
    if (b != g_entry_of_object.end()) ps = b->second;
  }

  bool PairByAddress(uint32_t type) {
    DrawRecord r;
    if (RecordTable()) {
      DrainRecords();
      DrawRecordSlot* best = nullptr;
      if (pairing_fast_) {
        best = g_records.FindDense(packet_address_);
        if (check_pairing_ > 0) {
          --check_pairing_;
          DrawRecordSlot* old = g_records.FindScan(packet_address_);
          if (old != best) {
            ::me::native::VerifyDifference();
            REXLOG_ERROR("[native] DIFFERENCE: fast record lookup for packet {:08X} chose slot {} but the scan chose {}; "
                         "the old path from now on", packet_address_, best ? int64_t(g_records.IndexOf(best)) : -1,
                         old ? int64_t(g_records.IndexOf(old)) : -1);
            pairing_fast_ = false;
            g_record_fast = false;
            best = old;
          }
        }
      } else {
        best = g_records.FindScan(packet_address_);
      }
      if (!best || packet_address_ - best->start > 0x2000 || best->record.type != type) return false;
      r = std::move(best->record);
      g_records.Consume(best);
    } else {
      std::lock_guard<std::mutex> lock(g_draw_mutex);
      auto it = g_draw_by_address.upper_bound(packet_address_);
      if (it == g_draw_by_address.begin()) return false;
      --it;
      if (packet_address_ - it->first > 0x2000 || it->second.type != type) return false;
      r = it->second;
      g_draw_by_address.erase(it);
    }
    const masseffect::native::ShaderEntry* vs = nullptr;
    const masseffect::native::ShaderEntry* ps = nullptr;
    LookupObjectEntries(r.vs, r.ps, vs, ps);
    if (vs && !AcceptVertexShaderIdentity(vs, "pair-address-object")) vs = nullptr;
    if (vs && vs->binding_per_register) {
      if (vs_ && vs_->binding_per_register) {
        vs = vs_;
      } else {
        DumpRewrittenVertexShader(*vs);
      }
    }
    if (ps && !AcceptPixelShaderIdentity(ps, "pair-address-object")) ps = nullptr;
    if (ps && ps->binding_per_register) {
      ps = ps_ && ps_->binding_per_register ? ps_ : nullptr;
    }
    if (vs && AcceptVertexShaderIdentity(vs, "pair-address-selected") &&
        vs->microcode.size() == vs_microcode_.size() &&
        FetchCoherent(vs)) {
      draw_vs_ = PreferVertexShaderCandidate(draw_vs_, vs, "pair-address-preference");
    }
    if (ps && AcceptPixelShaderIdentity(ps, "pair-address-selected")) draw_ps_ = ps;
    ++draws_paired_by_address_;
    if (!vs) {
      ++paired_no_vs_;
      if (missing_objects_.size() < 32 || missing_objects_.count(r.vs)) ++missing_objects_[r.vs];
    }
    if (!ps) {
      ++paired_no_ps_;
      if (missing_objects_.size() < 32 || missing_objects_.count(r.ps)) ++missing_objects_[r.ps];
    }
    return true;
  }

  void PairDraw() {
    draw_vs_ = vs_ && AcceptVertexShaderIdentity(vs_, "pair-initial-ring") ? vs_ : nullptr;
    draw_ps_ = ps_;
    if (g_no_pairing) {
      if (!g_no_pairing_check) {
        ++draws_unpaired_;
        return;
      }
      const auto* vs = draw_vs_;
      const auto* ps = draw_ps_;
      PairDrawRecords();
      ++no_pairing_checks_;
      if (draw_vs_ != vs || draw_ps_ != ps) {
        ::me::native::VerifyDifference();
        if (no_pairing_differences_++ < 8)
          REXLOG_ERROR("[native] DIFFERENCE: the Draw* pairing chose other shaders than the ring's own identification "
                       "(packet {:08X}); the pairing's are used", packet_address_);
      }
      return;
    }
    PairDrawRecords();
  }

  void PairDrawRecords() {
    if (PairByAddress(Register(kRegVgtDrawInitiator) & 0x3F)) return;
    if (auto it = paired_packets_.find(packet_address_);
        it != paired_packets_.end() && it->second.frame == swaps_) {
      draw_vs_ = PreferVertexShaderCandidate(draw_vs_, it->second.vs, "pair-replay");
      if (it->second.ps && AcceptPixelShaderIdentity(it->second.ps, "pair-replay"))
        draw_ps_ = it->second.ps;
      ++draws_replayed_;
      return;
    }
    if (!pairing_fast_) {
      std::lock_guard<std::mutex> lock(g_draw_mutex);
      while (pending_.size() < 4096 && !g_draw_queue.empty()) {
        pending_.push_back(g_draw_queue.front());
        g_draw_queue.pop_front();
      }
    }
    const uint32_t initiator = Register(kRegVgtDrawInitiator);
    const uint32_t type = initiator & 0x3F, count = initiator >> 16;
    const size_t n = std::min<size_t>(pending_.size(), 64);
    for (size_t i = 0; i < n; ++i) {
      const DrawRecord& r = pending_[i];
      if (r.type != type) continue;
      if (r.r5 != count && r.r6 != count && r.r7 != count && CountForPrimitives(type, r.r7) != count &&
          CountForPrimitives(type, r.r6) != count) {
        continue;
      }
      const masseffect::native::ShaderEntry* vs = nullptr;
      const masseffect::native::ShaderEntry* ps = nullptr;
      LookupObjectEntries(r.vs, r.ps, vs, ps);
      pending_.erase(pending_.begin(), pending_.begin() + std::ptrdiff_t(i + 1));
      ++draws_paired_;
      draw_vs_ = PreferVertexShaderCandidate(draw_vs_, vs, "pair-queue");
      if (ps && AcceptPixelShaderIdentity(ps, "pair-queue")) draw_ps_ = ps;
      paired_packets_[packet_address_] = {swaps_, draw_vs_, ps};
      return;
    }
    ++draws_unpaired_;
    if (logged_unpaired_ < 30 && draws_ > 60000 && type != 1) {
      ++logged_unpaired_;
      std::string p;
      for (size_t i = 0; i < pending_.size() && i < 4; ++i) {
        p += fmt::format(" [t{} {} {} {}]", pending_[i].type, pending_[i].r5, pending_[i].r6, pending_[i].r7);
      }
      REXLOG_INFO("[native] unpaired ring draw: type {} count {} source {}; pending {}:{}", type, count,
                  (initiator >> 6) & 3, pending_.size(), p);
    }
  }

  void ProveRectangleList(masseffect::native::SubmissionDraw& request, uint32_t rects) {
    if (!request.ps) return;
    static const bool in_place =
        banjo::EnhancementActive(banjo::EnhancementGroup::kCpu, REXCVAR_GET(banjo_ring_registers_in_place));
    std::vector<uint32_t> copy;
    if (!in_place) copy = registers_;
    std::vector<uint32_t>& regs = in_place ? registers_ : copy;
    const uint32_t initiator = regs[kRegVgtDrawInitiator];
    const uint32_t offset = regs[rex::graphics::XE_GPU_REG_VGT_INDX_OFFSET];
    struct Restore {
      std::vector<uint32_t>& regs;
      uint32_t initiator, offset;
      ~Restore() {
        regs[kRegVgtDrawInitiator] = initiator;
        regs[rex::graphics::XE_GPU_REG_VGT_INDX_OFFSET] = offset;
      }
    } restore{regs, initiator, offset};
    regs[kRegVgtDrawInitiator] = (initiator & 0xFFFFu) | (3u << 16);
    std::optional<std::array<int32_t, 4>> best, bounds;
    int64_t best_area = -1;
    uint32_t slots = 0;
    uint32_t max_y = 0;
    for (uint32_t k = 0; k < rects; ++k) {
      regs[rex::graphics::XE_GPU_REG_VGT_INDX_OFFSET] = offset + 3u * k;
      NativeDrawExtentEstimator::Diagnostics diagnostic;
      const auto estimate = draw_extent_estimator_->Estimate(regs, vs_microcode_, &diagnostic);
      if (!estimate) { ++multi_rect_rejects_[0]; return; }
      max_y = std::max(max_y, *estimate);
      StencilClearOwnershipInput proof;
      proof.depth_control = Register(rex::graphics::XE_GPU_REG_RB_DEPTHCONTROL);
      proof.stencil_front = Register(rex::graphics::XE_GPU_REG_RB_STENCILREFMASK);
      proof.stencil_back = Register(rex::graphics::XE_GPU_REG_RB_STENCILREFMASK_BF);
      proof.color_control = Register(rex::graphics::XE_GPU_REG_RB_COLORCONTROL);
      proof.su_sc_mode = Register(rex::graphics::XE_GPU_REG_PA_SU_SC_MODE_CNTL);
      proof.vte_cntl = Register(rex::graphics::XE_GPU_REG_PA_CL_VTE_CNTL);
      const uint32_t tl = Register(rex::graphics::XE_GPU_REG_PA_SC_WINDOW_SCISSOR_TL);
      const uint32_t br = Register(rex::graphics::XE_GPU_REG_PA_SC_WINDOW_SCISSOR_BR);
      const uint32_t window_offset = Register(rex::graphics::XE_GPU_REG_PA_SC_WINDOW_OFFSET);
      const auto sign15 = [](uint32_t v) { return int32_t(v & 0x7FFF) - int32_t((v & 0x4000) << 1); };
      const int32_t wx = (tl >> 31) ? 0 : sign15(window_offset);
      const int32_t wy = (tl >> 31) ? 0 : sign15(window_offset >> 16);
      const uint32_t screen_tl = Register(rex::graphics::XE_GPU_REG_PA_SC_SCREEN_SCISSOR_TL);
      const uint32_t screen_br = Register(rex::graphics::XE_GPU_REG_PA_SC_SCREEN_SCISSOR_BR);
      proof.scissor_x0 = uint32_t(std::max({0, int32_t(tl & 0x3FFF) + wx, sign15(screen_tl)}));
      proof.scissor_y0 = uint32_t(std::max({0, int32_t((tl >> 16) & 0x3FFF) + wy, sign15(screen_tl >> 16)}));
      proof.scissor_x1 = uint32_t(std::max(0, std::min(int32_t(br & 0x3FFF) + wx, sign15(screen_br))));
      proof.scissor_y1 = uint32_t(std::max(0, std::min(int32_t((br >> 16) & 0x3FFF) + wy, sign15(screen_br >> 16))));
      proof.post_vs_position = diagnostic.position;
      proof.xy_raster = diagnostic.xy_raster;
      proof.ps_no_discard = ProveStraightLinePixelNoKill(ps_microcode_) ||
          (REXCVAR_GET(masseffect_native_edram4_ps_no_kill) && ProvePixelNoKillAnywhere(ps_microcode_));
      proof.ps_no_depth_export = !(request.ps->outputs & 0x10);
      proof.sample_coverage_proven_full = (Register(rex::graphics::XE_GPU_REG_PA_SC_AA_MASK) & 0xFFFFu) == 0xFFFFu;
      masseffect::native::SubmissionDraw one = request;
      one.edram_overwrite_rect.reset();
      ProveFullOverwrite(one, proof);
      if (!one.edram_overwrite_rect) { ++multi_rect_rejects_[1]; return; }
      if (k && one.edram_overwrite_slots != slots) { ++multi_rect_rejects_[2]; return; }
      request.edram_overwrite_rects[k] = *one.edram_overwrite_rect;
      slots = one.edram_overwrite_slots;
      const auto& r = *one.edram_overwrite_rect;
      const int64_t area = int64_t(r[2] - r[0]) * (r[3] - r[1]);
      if (area > best_area) { best_area = area; best = r; }
      const auto& b = one.edram_bounds_rect ? *one.edram_bounds_rect : r;
      if (!bounds) bounds = b;
      else bounds = std::array<int32_t, 4>{std::min((*bounds)[0], b[0]), std::min((*bounds)[1], b[1]),
                                           std::max((*bounds)[2], b[2]), std::max((*bounds)[3], b[3])};
    }
    request.edram_used_height_estimate = max_y;
    request.edram_overwrite_rect = best;
    request.edram_overwrite_slots = slots;
    request.edram_bounds_rect = bounds;
    request.edram_overwrite_rect_count = rects;
    ++multi_rect_proven_;
  }
  uint64_t multi_rect_proven_ = 0;
  bool rect_split_inside_ = false;
  uint64_t rect_splits_ = 0, rect_split_draws_ = 0;
  std::unordered_map<uint64_t, const masseffect::native::ShaderEntry*> identity_memo_;
  uint64_t identity_memo_hits_ = 0;
  uint64_t exact_edges_ = 0;
  uint32_t edges_traces_ = 0, alias_traces_ = 0, traces_depth_ = 0;
  std::array<uint64_t, 3> multi_rect_rejects_{};

  static constexpr uint32_t kApiClearBegin = 0x424A434Cu;
  static constexpr uint32_t kApiClearEnd = 0x424A4345u;
  static constexpr uint32_t kApiResolveBegin = 0x424A5253u;
  static constexpr uint32_t kApiResolveEnd = 0x424A5245u;
  struct ApiResolve {
    bool armed = false;
    uint32_t whole_size = 0;
    uint64_t markers = 0, given = 0, ab_off = 0;
  } api_resolve_;
  struct ApiClear {
    bool armed = false;
    std::array<int32_t, 4> rect{};
    uint32_t rt0_size = 0, depth_size = 0;
    uint64_t markers = 0, widened = 0, left_open = 0, dropped = 0, ab_off = 0, poisoned = 0;
    std::array<uint64_t, 7> declined{};
    std::unordered_set<uint64_t> traced;
  } api_clear_;

  void WidenApiClear(masseffect::native::SubmissionDraw& request, const std::array<int32_t, 4>& rect, uint32_t slots) {
    static const bool key =
        banjo::EnhancementActive(banjo::EnhancementGroup::kNonCpu, REXCVAR_GET(banjo_d3d_api_clear));
    if (!key) return;
    if (!::me::native::AbOn(20)) { ++api_clear_.ab_off; return; }
    namespace g = rex::graphics;
    const auto& c = api_clear_.rect;
    const uint32_t info = Register(g::XE_GPU_REG_RB_SURFACE_INFO);
    const int32_t pitch = int32_t(info & 0x3FFFu);
    const auto trace = [&](int reason) {
      if (api_clear_.traced.size() >= 64) return;
      const uint64_t kind = (uint64_t(uint32_t(reason + 1)) << 56) ^ (uint64_t(api_clear_.rt0_size) << 24) ^
                            (uint64_t(api_clear_.depth_size) << 8) ^ (uint64_t(uint32_t(c[2])) << 40) ^
                            (uint64_t(uint32_t(c[3])) << 20) ^ uint64_t(info) ^ (uint64_t(slots) << 60) ^
                            (uint64_t(rect[2] == c[2]) << 62);
      if (!api_clear_.traced.insert(kind).second) return;
      REXLOG_INFO("[native] Clear marker {}: clear {},{}-{},{} colour target 0 {}x{} depth {}x{} rect {},{}-{},{} "
                  "slots {:X} pitch {} msaa {}", reason < 0 ? std::string("taken") : fmt::format("declined ({})", reason),
                  c[0], c[1], c[2], c[3], api_clear_.rt0_size & 0xFFFF, api_clear_.rt0_size >> 16,
                  api_clear_.depth_size & 0xFFFF, api_clear_.depth_size >> 16, rect[0], rect[1], rect[2], rect[3],
                  slots, pitch, (info >> 16) & 3);
    };
    const auto no = [&](uint32_t reason) {
      ++api_clear_.declined[reason];
      trace(int(reason));
    };
    if ((Register(kRegVgtDrawInitiator) & 63u) != uint32_t(xenos::PrimitiveType::kRectangleList)) return no(0);
    if (Register(g::XE_GPU_REG_PA_SC_WINDOW_OFFSET) != 0) return no(1);
    if (slots & ~3u) return no(5);
    int32_t sw = 0, sh = 0;
    for (const uint32_t size : {(slots & 1u) ? api_clear_.depth_size : 0u, (slots & 2u) ? api_clear_.rt0_size : 0u}) {
      if (!size) continue;
      const int32_t w = int32_t(size & 0xFFFFu), h = int32_t(size >> 16);
      if (c[0] > 0 || c[1] > 0 || c[2] < w || c[3] < h) return no(2);
      if (sw && (sw != w || sh != h)) return no(4);
      sw = w;
      sh = h;
    }
    if (!sw) return no(4);
    if (rect[0] < 0 || rect[1] < 0 || rect[2] > sw || rect[3] > sh) return no(3);
    const int32_t tile_rows = ((info >> 16) & 3u) ? 8 : 16;
    if (sw > pitch) return no(6);
    std::array<int32_t, 4> w = rect;
    if (rect[2] == sw) w[2] = pitch;
    const int32_t rows = (sh + tile_rows - 1) / tile_rows * tile_rows;
    if (rect[3] == sh) w[3] = rows;
    if (w == rect) return;
    if (request.edram_stencil_replace_rect && *request.edram_stencil_replace_rect == rect)
      request.edram_stencil_replace_rect = w;
    request.edram_overwrite_rect = w;
    request.banjo_clear_own_surface = true;
    ++api_clear_.widened;
    trace(-1);
    if (REXCVAR_GET(banjo_diag_clear_padding) == 1) {
      request.banjo_padding_count = 0;
      if (w[2] > rect[2])
        request.banjo_padding_rects[request.banjo_padding_count++] = {rect[2], rect[1], w[2], w[3]};
      if (w[3] > rect[3])
        request.banjo_padding_rects[request.banjo_padding_count++] = {rect[0], rect[3], rect[2], w[3]};
      api_clear_.poisoned += request.banjo_padding_count;
    }
  }

  std::map<std::string, uint64_t> diag_ps_alpha_;
  void DiagPsAlpha() {
    namespace g = rex::graphics;
    const uint32_t cc = Register(g::XE_GPU_REG_RB_COLORCONTROL);
    float ref, c12[4], c50[4];
    const uint32_t ref_bits = Register(g::XE_GPU_REG_RB_ALPHA_REF);
    std::memcpy(&ref, &ref_bits, 4);
    for (uint32_t i = 0; i < 4; ++i) {
      const uint32_t a = registers_[0x4400 + 12 * 4 + i], b = registers_[0x4400 + 50 * 4 + i];
      std::memcpy(&c12[i], &a, 4);
      std::memcpy(&c50[i], &b, 4);
    }
    const std::string kind = fmt::format("alpha test {} func {} ref {:.3f} | c12 {:.3f} {:.3f} {:.3f} {:.3f} | c50.x {:.3f}",
                                         (cc >> 3) & 1, cc & 7, ref, c12[0], c12[1], c12[2], c12[3], c50[0]);
    if (++diag_ps_alpha_[kind] == 1 && diag_ps_alpha_.size() <= 48)
      REXLOG_INFO("[native] banjo_diag_ps_alpha: new kind: {}", kind);
  }

  void ProveFullOverwrite(masseffect::native::SubmissionDraw& request, const StencilClearOwnershipInput& proof) {
    if (!REXCVAR_GET(masseffect_native_edram4_overwrite) || !request.ps) return;
    if (!proof.ps_no_discard) { ++overwrite_rejects_[0]; return; }
    if (!proof.sample_coverage_proven_full) { ++overwrite_rejects_[1]; return; }
    const auto& pos = proof.post_vs_position;
    float x0 = pos[0][0], x1 = pos[0][0], y0 = pos[0][1], y1 = pos[0][1];
    for (const auto& v : pos) {
      x0 = std::min(x0, v[0]); x1 = std::max(x1, v[0]);
      y0 = std::min(y0, v[1]); y1 = std::max(y1, v[1]);
    }
    if (REXCVAR_GET(masseffect_native_edram4_center_ogl) &&
        (Register(rex::graphics::XE_GPU_REG_PA_SU_VTX_CNTL) & 1)) {
      x0 -= 0.5f; x1 -= 0.5f; y0 -= 0.5f; y1 -= 0.5f;
    }
    constexpr float kEps = 1.0f / 64.0f;
    std::array<int32_t, 4> rect{int32_t(std::ceil(x0 + 0.5f - kEps)), int32_t(std::ceil(y0 + 0.5f - kEps)),
                                int32_t(std::floor(x1 + 0.5f + kEps)), int32_t(std::floor(y1 + 0.5f + kEps))};
    rect[0] = std::max<int32_t>(rect[0], int32_t(proof.scissor_x0));
    rect[1] = std::max<int32_t>(rect[1], int32_t(proof.scissor_y0));
    rect[2] = std::min<int32_t>(rect[2], int32_t(proof.scissor_x1));
    rect[3] = std::min<int32_t>(rect[3], int32_t(proof.scissor_y1));
    if (rect[2] <= rect[0] || rect[3] <= rect[1]) { ++overwrite_rejects_[2]; return; }
    uint32_t slots = 0;
    const uint32_t dc = proof.depth_control;
    const bool z_enable = dc & 2, z_write = dc & 4, stencil = dc & 1;
    const auto stencil_replaced = [&](uint32_t func, uint32_t zpass, uint32_t refmask) {
      return func == 7 && (zpass == 2 || zpass == 1) && ((refmask >> 16) & 0xFFu) == 0xFFu;
    };
    const auto inert = [&](uint32_t func, uint32_t ops, uint32_t refmask) {
      return func == 7 && (ops == 0 || ((refmask >> 16) & 0xFFu) == 0);
    };
    const bool stencil_inert = stencil && REXCVAR_GET(masseffect_native_edram4_stencil_inert) &&
        inert((dc >> 8) & 7, (dc >> 11) & 0x1FF, proof.stencil_front) &&
        (!(dc & 0x80) || inert((dc >> 20) & 7, (dc >> 23) & 0x1FF, proof.stencil_back));
    bool stencil_ok = !stencil || stencil_inert;
    if (stencil && !stencil_inert) {
      stencil_ok = stencil_replaced((dc >> 8) & 7, (dc >> 14) & 7, proof.stencil_front) &&
                   (!(dc & 0x80) || stencil_replaced((dc >> 20) & 7, (dc >> 26) & 7, proof.stencil_back));
    }
    static const bool depth_only_key =
        banjo::EnhancementActive(banjo::EnhancementGroup::kNonCpu, REXCVAR_GET(banjo_gpu_proof_depth_only));
    const bool depth_only_mode = depth_only_key && ::me::native::AbOn(17) &&
                                 (Register(rex::graphics::XE_GPU_REG_RB_MODECONTROL) & 7) == 5;
    const bool alpha_bits = ((proof.color_control >> 3) & 1) || ((proof.color_control >> 4) & 1);
    const bool killable = !depth_only_mode && alpha_bits;
    if (depth_only_mode && alpha_bits) ++depth_only_proofs_;
    if (!killable && stencil && stencil_ok && !stencil_inert && (!z_enable || ((dc >> 4) & 7) == 7))
      request.edram_stencil_replace_rect = rect;
    if (!killable && z_enable && z_write && ((dc >> 4) & 7) == 7 && stencil_ok) slots |= 1;
    else if ((dc & 6) == 6) ++overwrite_rejects_[3];
    const uint32_t edram_mode = Register(rex::graphics::XE_GPU_REG_RB_MODECONTROL) & 7;
    const bool alpha_test = (proof.color_control >> 3) & 1;
    if (edram_mode == uint32_t(xenos::EdramMode::kColorDepth) && !alpha_test) {
      const uint32_t mask = Register(rex::graphics::XE_GPU_REG_RB_COLOR_MASK);
      static constexpr uint32_t kBlend[4] = {rex::graphics::XE_GPU_REG_RB_BLENDCONTROL0,
                                             rex::graphics::XE_GPU_REG_RB_BLENDCONTROL1,
                                             rex::graphics::XE_GPU_REG_RB_BLENDCONTROL2,
                                             rex::graphics::XE_GPU_REG_RB_BLENDCONTROL3};
      for (uint32_t i = 0; i < 4; ++i) {
        if (!(request.ps->outputs & (1u << i))) continue;
        if (((mask >> (i * 4)) & 15u) == 15u && (Register(kBlend[i]) & 0x1FFF1FFFu) == 0x00010001u)
          slots |= 2u << i;
      }
    }
    {
      const uint32_t di = Register(rex::graphics::XE_GPU_REG_RB_DEPTH_INFO), ci = Register(rex::graphics::XE_GPU_REG_RB_COLOR_INFO);
      if ((di & 0xFFF) == (ci & 0xFFF) && alias_traces_ < 12) {
        ++alias_traces_;
        REXLOG_INFO("[native] aliased depth/color clear proof: slots {:X} mode {} dc {:08X} colorctl {:08X} mask {:08X} "
                    "blend0 {:08X} ps outputs {:X} depthinfo {:08X} colorinfo {:08X} rect {},{}-{},{} killable {}",
                    slots, edram_mode, dc, proof.color_control, Register(rex::graphics::XE_GPU_REG_RB_COLOR_MASK),
                    Register(rex::graphics::XE_GPU_REG_RB_BLENDCONTROL0), request.ps->outputs, di, ci,
                    rect[0], rect[1], rect[2], rect[3], killable);
      }
    }
    if (!slots) { ++overwrite_rejects_[4]; return; }
    ++overwrite_rejects_[5];
    const auto in_edge = [](float v) {
      const float b = v + 0.5f;
      return std::abs(b - std::round(b)) < 1.0f / 1024.0f;
    };
    const uint32_t vte_xy = proof.vte_cntl;
    const bool w_one = proof.xy_raster || (vte_xy & 0x100) ||
                       (pos[0][3] == 1.0f && pos[1][3] == 1.0f && pos[2][3] == 1.0f);
    const bool exact = REXCVAR_GET(masseffect_native_edram4_exact_edges) && w_one &&
        (!(Register(rex::graphics::XE_GPU_REG_PA_SU_VTX_CNTL) & 1) || REXCVAR_GET(masseffect_native_edram4_center_ogl)) &&
        (!(proof.su_sc_mode & (1u << 16)) || !Register(rex::graphics::XE_GPU_REG_PA_SC_WINDOW_OFFSET)) &&
        in_edge(x0) && in_edge(x1) && in_edge(y0) && in_edge(y1);
    if (exact) ++exact_edges_;
    else if (REXCVAR_GET(masseffect_native_edram4_exact_edges) && edges_traces_ < 24) {
      ++edges_traces_;
      REXLOG_INFO("[native] edges not exact: x {}..{} y {}..{} w {} {} {} vte {:08X} vtx_cntl {:08X} su_sc {:08X} "
                  "rect {},{}-{},{} scissor {},{}-{},{}", x0, x1, y0, y1, pos[0][3], pos[1][3], pos[2][3], vte_xy,
                  Register(rex::graphics::XE_GPU_REG_PA_SU_VTX_CNTL), proof.su_sc_mode, rect[0], rect[1], rect[2],
                  rect[3], proof.scissor_x0, proof.scissor_y0, proof.scissor_x1, proof.scissor_y1);
    }
    request.edram_bounds_rect = exact ? rect : std::array<int32_t, 4>{
        std::max<int32_t>(int32_t(std::floor(x0 + 0.5f)) - 1, int32_t(proof.scissor_x0)),
        std::max<int32_t>(int32_t(std::floor(y0 + 0.5f)) - 1, int32_t(proof.scissor_y0)),
        std::min<int32_t>(int32_t(std::ceil(x1 + 0.5f)) + 1, int32_t(proof.scissor_x1)),
        std::min<int32_t>(int32_t(std::ceil(y1 + 0.5f)) + 1, int32_t(proof.scissor_y1))};
    request.edram_overwrite_rect = rect;
    request.edram_overwrite_slots = slots;
    if (api_clear_.armed) WidenApiClear(request, rect, slots);
    if ((slots & 2) && request.ps->outputs == 1 && proof.ps_color0_is_r0 && proof.interpolator0_valid &&
        std::memcmp(&proof.post_vs_interpolator0[0], &proof.post_vs_interpolator0[1], sizeof(float) * 4) == 0 &&
        std::memcmp(&proof.post_vs_interpolator0[0], &proof.post_vs_interpolator0[2], sizeof(float) * 4) == 0)
      request.edram_overwrite_color0 = proof.post_vs_interpolator0[0];
    if ((slots & 1) && proof.ps_no_depth_export && !(proof.su_sc_mode & 0x3800u)) {
      const uint32_t vte = proof.vte_cntl;
      const float zs = (vte & 0x10) ? std::bit_cast<float>(Register(rex::graphics::XE_GPU_REG_PA_CL_VPORT_ZSCALE))
                                    : 1.0f;
      const float zo = (vte & 0x20) ? std::bit_cast<float>(Register(rex::graphics::XE_GPU_REG_PA_CL_VPORT_ZOFFSET))
                                    : 0.0f;
      std::optional<float> z;
      bool constant = true;
      for (const auto& v : pos) {
        float zf = v[2];
        if (!(vte & 0x200)) zf = (vte & 0x400) ? zf / v[3] : zf * v[3];
        zf = zf * zs + zo;
        if (zf < 0.0f && zf > -1.0e-6f) zf = 0.0f;
        if (!std::isfinite(zf) || zf < 0.0f || zf > 1.0f || (z && *z != zf)) { constant = false; break; }
        z = zf;
      }
      if (constant && z) request.edram_overwrite_depth = z;
    }
    if ((slots & 1) && !request.edram_overwrite_depth && traces_depth_ < 16) {
      ++traces_depth_;
      REXLOG_INFO("[native] constant depth not proven: depthinfo {:08X} ps_no_depth_export {} su_sc {:08X} vte {:08X} "
                  "z {} {} {} w {} {} {} zscale {} zoffset {}", Register(rex::graphics::XE_GPU_REG_RB_DEPTH_INFO),
                  proof.ps_no_depth_export, proof.su_sc_mode, proof.vte_cntl, pos[0][2], pos[1][2], pos[2][2],
                  pos[0][3], pos[1][3], pos[2][3],
                  std::bit_cast<float>(Register(rex::graphics::XE_GPU_REG_PA_CL_VPORT_ZSCALE)),
                  std::bit_cast<float>(Register(rex::graphics::XE_GPU_REG_PA_CL_VPORT_ZOFFSET)));
    }
  }

  std::array<uint64_t, 6> overwrite_rejects_{};
  uint64_t depth_only_proofs_ = 0;
  std::string trace_proof_text_;
  void TraceSwap() {
#if !REX_PLATFORM_SWITCH && !REX_PLATFORM_MAC
    const int32_t capture_at = REXCVAR_GET(banjo_renderdoc_capture_s);
    if (renderdoc_capturing_) {
      renderdoc_capturing_ = false;
      REXLOG_INFO("[native] RenderDoc capture of swap {} ended: {}", swaps_, banjo::renderdoc::End() ? "ok" : "FAILED");
    }
    if (capture_at > 0 && !renderdoc_triggered_ && Clock::now() - start_ >= std::chrono::seconds(capture_at)) {
      renderdoc_triggered_ = true;
      const auto folder = rex::filesystem::GetExecutableFolder() / "capturas" / "rdc";
      std::error_code ec;
      std::filesystem::create_directories(folder, ec);
      if (banjo::renderdoc::Start((folder / "banjo").string().c_str())) {
        renderdoc_capturing_ = true;
        REXLOG_INFO("[native] RenderDoc capture started at swap {} ({})", swaps_, folder.string());
      } else {
        REXLOG_WARN("[native] RenderDoc capture requested but RenderDoc is not loaded");
      }
    }
#endif
    const int32_t at = REXCVAR_GET(banjo_trace_frame_s);
    if (trace_phase_ == 0 && at > 0 && Clock::now() - start_ >= std::chrono::seconds(at)) {
      trace_phase_ = 1;
      g_banjo_trace_edram = true;
      trace_pm4_ = REXCVAR_GET(banjo_trace_frame_pm4);
      REXLOG_INFO("[trace] ---- frame after swap {} ----", swaps_);
    } else if (trace_phase_ == 1) {
      trace_phase_ = 2;
      g_banjo_trace_edram = false;
      trace_pm4_ = false;
      REXLOG_INFO("[trace] ---- end at swap {}: {} draws ({} without resolve sampling not listed) ----", swaps_,
                  trace_draws_, trace_quiet_draws_);
    }
  }

  void TraceCopy() {
    namespace g = rex::graphics;
    const uint32_t surface = Register(g::XE_GPU_REG_RB_SURFACE_INFO), color = Register(g::XE_GPU_REG_RB_COLOR_INFO);
    const uint32_t depth = Register(g::XE_GPU_REG_RB_DEPTH_INFO), control = Register(g::XE_GPU_REG_RB_COPY_CONTROL);
    const uint32_t pitch = Register(g::XE_GPU_REG_RB_COPY_DEST_PITCH), info = Register(g::XE_GPU_REG_RB_COPY_DEST_INFO);
    const uint32_t tl = Register(g::XE_GPU_REG_PA_SC_WINDOW_SCISSOR_TL), br = Register(g::XE_GPU_REG_PA_SC_WINDOW_SCISSOR_BR);
    REXLOG_INFO("[trace] #{} RESOLVE src {} (color base {} fmt {} / depth base {}) pitch {} msaa {} -> {:08X} {}x{} "
                "fmt {} | control {:08X} (clear c{} d{}) clear {:08X} | window {},{}-{},{} offset {:08X}",
                draws_, (control & 7) == 4 ? "depth" : "color", color & 0xFFF, (color >> 16) & 0xF, depth & 0xFFF,
                surface & 0x3FFF, (surface >> 16) & 3, Register(g::XE_GPU_REG_RB_COPY_DEST_BASE), pitch & 0x3FFF,
                (pitch >> 16) & 0x3FFF, (info >> 7) & 0x3F, control, (control >> 8) & 1, (control >> 9) & 1,
                Register(g::XE_GPU_REG_RB_COLOR_CLEAR), tl & 0x3FFF, (tl >> 16) & 0x3FFF, br & 0x3FFF,
                (br >> 16) & 0x3FFF, Register(g::XE_GPU_REG_PA_SC_WINDOW_OFFSET));
  }

  void TraceDraw() {
    namespace g = rex::graphics;
    ++trace_draws_;
    const uint32_t target[4] = {Register(g::XE_GPU_REG_RB_SURFACE_INFO), Register(g::XE_GPU_REG_RB_COLOR_INFO),
                                Register(g::XE_GPU_REG_RB_DEPTH_INFO), Register(kRegRbModeControl)};
    if (std::memcmp(target, trace_target_, sizeof(target))) {
      std::memcpy(trace_target_, target, sizeof(target));
      REXLOG_INFO("[trace] #{} TARGET pitch {} msaa {} color base {} fmt {} depth base {} fmt {} mode {}", draws_,
                  target[0] & 0x3FFF, (target[0] >> 16) & 3, target[1] & 0xFFF, (target[1] >> 16) & 0xF,
                  target[2] & 0xFFF, (target[2] >> 16) & 1, target[3] & 7);
    }
    std::string textures;
    uint32_t used = 0;
    if (draw_ps_)
      for (const auto& sampler : draw_ps_->samplers) used |= 1u << (sampler.register_value & 31);
    else
      used = ~0u;
    bool any_resolved = false;
    for (uint32_t slot = 0; slot < 32; ++slot) {
      if (!(used >> slot & 1)) continue;
      const uint32_t* f = &registers_[g::XE_GPU_REG_SHADER_CONSTANT_FETCH_00_0 + slot * 6];
      if ((f[0] & 3) != 2) continue;
      const uint32_t base = f[1] & 0x1FFFF000u;
      any_resolved |= resolve_destinations_.count(base) != 0;
      textures += fmt::format(" t{}={:08X} {}x{} fmt {} pitch {} tiled {}", slot, base, (f[2] & 0x1FFF) + 1,
                              ((f[2] >> 13) & 0x1FFF) + 1, f[1] & 0x3F, ((f[0] >> 22) & 0x1FF) << 5,
                              (f[0] >> 31) & 1);
      static const bool all_draws = REXCVAR_GET(banjo_trace_frame_all);
      if (all_draws && memory_) {
        const uint32_t mips = f[5] & 0x1FFFF000u;
        const auto zero = [&](uint32_t address) {
          if (!address || address + 1024 > 0x20000000u) return 2;
          const uint8_t* bytes = memory_->TranslatePhysical(address);
          for (uint32_t i = 0; i < 1024; ++i)
            if (bytes[i]) return 0;
          return 1;
        };
        static const char* const kZero[3] = {"", " ZERO", " none"};
        textures += fmt::format(" [mips {:08X}{} base{} levels {}-{} bias {} filters {}/{}/{}]", mips, kZero[zero(mips)],
                                kZero[zero(base)], (f[4] >> 2) & 0xF, (f[4] >> 6) & 0xF,
                                (int32_t(f[4] << 10) >> 22) / 32.0f, (f[3] >> 19) & 0x3, (f[3] >> 21) & 0x3,
                                (f[3] >> 23) & 0x3);
      }
    }
    const uint32_t tl = Register(g::XE_GPU_REG_PA_SC_WINDOW_SCISSOR_TL), br = Register(g::XE_GPU_REG_PA_SC_WINDOW_SCISSOR_BR);
    static const bool all = REXCVAR_GET(banjo_trace_frame_all);
    if (all) {
      REXLOG_INFO("[trace] #{} DRAW {} VS n{} PS n{} prim {} count {} src {} scissor {},{}-{},{} offset {:08X} dc {:08X} "
                  "mask {:08X} blend0 {:08X} colorctl {:08X} clip {:08X} bin {:08X}/{:08X} | {}{}", draws_,
                  trace_result_ == 1 ? "ok" : trace_result_ == 0 ? fmt::format("REJ{}", g_banjo_last_reject_cause)
                                                                  : std::string("SKIP"),
                  draw_vs_ ? int64_t(draw_vs_->number) : -1, draw_ps_ ? int64_t(draw_ps_->number) : -1,
                  Register(kRegVgtDrawInitiator) & 63, Register(kRegVgtDrawInitiator) >> 16,
                  (Register(kRegVgtDrawInitiator) >> 6) & 3, tl & 0x3FFF, (tl >> 16) & 0x3FFF, br & 0x3FFF,
                  (br >> 16) & 0x3FFF, Register(g::XE_GPU_REG_PA_SC_WINDOW_OFFSET),
                  Register(g::XE_GPU_REG_RB_DEPTHCONTROL), Register(g::XE_GPU_REG_RB_COLOR_MASK),
                  Register(g::XE_GPU_REG_RB_BLENDCONTROL0), Register(g::XE_GPU_REG_RB_COLORCONTROL),
                  Register(g::XE_GPU_REG_PA_CL_CLIP_CNTL), uint32_t(bin_select_), uint32_t(bin_mask_),
                  trace_proof_text_, textures);
      return;
    }
    if (!any_resolved && (target[0] & 0x3FFF) != 1280) {
      ++trace_quiet_draws_;
      return;
    }
    REXLOG_INFO("[trace] #{} DRAW {} VS n{} PS n{} prim {} count {} scissor {},{}-{},{}:{}", draws_,
                trace_result_ == 1 ? "ok" : trace_result_ == 0 ? fmt::format("REJ{}", g_banjo_last_reject_cause)
                                                                : std::string("SKIP"),
                draw_vs_ ? int64_t(draw_vs_->number) : -1, draw_ps_ ? int64_t(draw_ps_->number) : -1,
                Register(kRegVgtDrawInitiator) & 63, Register(kRegVgtDrawInitiator) >> 16, tl & 0x3FFF,
                (tl >> 16) & 0x3FFF, br & 0x3FFF, (br >> 16) & 0x3FFF, textures);
  }

  void Draw() {
    if (api_clear_.armed && !rect_split_inside_ &&
        (registers_[kRegVgtDrawInitiator] & 63u) != uint32_t(xenos::PrimitiveType::kRectangleList)) {
      api_clear_.armed = false;
      ++api_clear_.dropped;
    }
    static const bool rect_split_key =
        banjo::EnhancementActive(banjo::EnhancementGroup::kNonCpu, REXCVAR_GET(banjo_gpu_rect_split));
    if (rect_split_key && !rect_split_inside_ && !dead_.inside) {
      const uint32_t initiator = registers_[kRegVgtDrawInitiator];
      const uint32_t vertices = initiator >> 16;
      if ((initiator & 63u) == uint32_t(xenos::PrimitiveType::kRectangleList) &&
          ((initiator >> 6) & 3u) == uint32_t(xenos::SourceSelect::kAutoIndex) && vertices > 3u &&
          vertices % 3u == 0 && vertices <= 24u && ::me::native::AbOn(15)) {
        const uint32_t offset = registers_[rex::graphics::XE_GPU_REG_VGT_INDX_OFFSET];
        rect_split_inside_ = true;
        registers_[kRegVgtDrawInitiator] = (initiator & 0xFFFFu) | (3u << 16);
        if (t_decoder) dirty_.Mark(kRegVgtDrawInitiator);
        for (uint32_t k = 0; k < vertices / 3u; ++k) {
          registers_[rex::graphics::XE_GPU_REG_VGT_INDX_OFFSET] = offset + 3u * k;
          if (t_decoder) dirty_.Mark(rex::graphics::XE_GPU_REG_VGT_INDX_OFFSET);
          Draw();
        }
        rect_split_inside_ = false;
        registers_[kRegVgtDrawInitiator] = initiator;
        registers_[rex::graphics::XE_GPU_REG_VGT_INDX_OFFSET] = offset;
        if (t_decoder) {
          dirty_.Mark(kRegVgtDrawInitiator);
          dirty_.Mark(rex::graphics::XE_GPU_REG_VGT_INDX_OFFSET);
        }
        ++rect_splits_;
        rect_split_draws_ += vertices / 3u;
        return;
      }
    }
    bool dead_candidate = false;
    if (dead_.key && !dead_.inside) {
      const int kind = DeadCandidate();
      if (kind == 2) {
        namespace g = rex::graphics;
        const uint32_t mask = registers_[g::XE_GPU_REG_RB_COLOR_MASK], dc = registers_[g::XE_GPU_REG_RB_DEPTHCONTROL];
        registers_[g::XE_GPU_REG_RB_COLOR_MASK] = 0;
        registers_[g::XE_GPU_REG_RB_DEPTHCONTROL] = dc & ~0x6u;
        if (t_decoder) {
          dirty_.Mark(g::XE_GPU_REG_RB_COLOR_MASK);
          dirty_.Mark(g::XE_GPU_REG_RB_DEPTHCONTROL);
        }
        dead_.inside = true;
        Draw();
        dead_.inside = false;
        registers_[g::XE_GPU_REG_RB_COLOR_MASK] = mask;
        registers_[g::XE_GPU_REG_RB_DEPTHCONTROL] = dc;
        if (t_decoder) {
          dirty_.Mark(g::XE_GPU_REG_RB_COLOR_MASK);
          dirty_.Mark(g::XE_GPU_REG_RB_DEPTHCONTROL);
        }
        return;
      }
      dead_candidate = kind == 1;
    }
    static const bool identity_once =
        banjo::EnhancementActive(banjo::EnhancementGroup::kCpu, REXCVAR_GET(banjo_ring_identity_once));
    bool vs_proven = identity_once && MatchesVertexShaderIdentity(draw_vs_);
    if (!vs_proven) {
      if (!MatchesVertexShaderIdentity(draw_vs_) && MatchesVertexShaderIdentity(vs_))
        draw_vs_ = PreferVertexShaderCandidate(draw_vs_, vs_, "draw-final-ring-preference");
      if (draw_vs_ && !AcceptVertexShaderIdentity(draw_vs_, "draw-final")) {
        draw_vs_ = vs_ && AcceptVertexShaderIdentity(vs_, "draw-final-ring") ? vs_ : nullptr;
        if (!draw_vs_) { ++draws_unidentified_; return; }
      }
      vs_proven = MatchesVertexShaderIdentity(draw_vs_);
    }
    if (!EnsureTargets()) return;
    if (!draw_vs_) {
      ++vs_final_missing_;
    } else if (vs_proven) {
      ++vs_final_proven_;
    } else {
      const uint64_t unproven = ++vs_final_unproven_;
      if (unproven <= 8 || (unproven & 255) == 0) {
        REXLOG_WARN("[native] FINAL VS unproven {} draw={} loaded_host_hash={:016X} "
                    "loaded_words={} selected_n={} selected_container={:016X}",
                    unproven, draws_, current_vs_hash_, vs_microcode_.size(),
                    draw_vs_->number, draw_vs_->shader ? draw_vs_->shader->fingerprint : 0);
      }
    }
    masseffect::native::SubmissionDraw request;
    request.registers = registers_.data();
    request.vs = draw_vs_;
    request.ps = draw_ps_;
    {
      static const int32_t diag_ps = REXCVAR_GET(banjo_diag_ps_alpha);
      if (diag_ps >= 0 && draw_ps_ && int32_t(draw_ps_->number) == diag_ps) DiagPsAlpha();
    }
    request.vs_microcode = vs_microcode_;
    request.vs_program_hash = current_vs_hash_;
    request.ps_microcode = ps_microcode_;
    request.generation_vs = gen_vs_;
    request.generation_constants_vs = gen_constants_vs_;
    request.generation_constants_ps = gen_constants_ps_;
    request.generation_fetch = gen_fetch_;
    request.generation_framing = gen_viewport_;
    const bool trace_proof = g_banjo_trace_edram;
    const std::array<uint64_t, 6> trace_rejects = overwrite_rejects_;
    const std::array<uint64_t, 3> trace_multi = multi_rect_rejects_;
    if (trace_proof) [[unlikely]] {
      trace_proof_text_ = !memory_ ? "no memory"
          : !((Register(rex::graphics::XE_GPU_REG_PA_CL_CLIP_CNTL) & 0x10000u) ||
              REXCVAR_GET(masseffect_native_edram4_clip_inside)) ? "clipping on"
          : !vs_proven ? "VS identity not proven" : "primitive not a candidate";
    }
    if (memory_ &&
        ((Register(rex::graphics::XE_GPU_REG_PA_CL_CLIP_CNTL) & 0x10000u) ||
         REXCVAR_GET(masseffect_native_edram4_clip_inside)) &&
        vs_proven) {
      const uint32_t initiator = Register(kRegVgtDrawInitiator);
      static const bool triangle_key =
          banjo::EnhancementActive(banjo::EnhancementGroup::kNonCpu, REXCVAR_GET(banjo_gpu_proof_triangle));
      const bool triangle_proof = triangle_key && ::me::native::AbOn(7);
      const uint32_t rect_vertices = initiator >> 16;
      if ((initiator & 63u) == uint32_t(xenos::PrimitiveType::kRectangleList) &&
          ((initiator >> 6) & 3u) == uint32_t(xenos::SourceSelect::kAutoIndex) &&
          rect_vertices > 3u && rect_vertices % 3u == 0 && rect_vertices <= 24u &&
          REXCVAR_GET(masseffect_native_edram4_several_rect)) {
        if (!draw_extent_estimator_) { draw_extent_estimator_ = std::make_unique<NativeDrawExtentEstimator>(*memory_); draw_extent_estimator_->AllowClipInside(REXCVAR_GET(masseffect_native_edram4_clip_inside)); draw_extent_estimator_->AllowQuadTriangles(REXCVAR_GET(masseffect_native_edram4_quad_triangles)); draw_extent_estimator_->AllowAlu(REXCVAR_GET(masseffect_native_edram4_vs_alu)); draw_extent_estimator_->ReasonAsPointer(banjo::EnhancementActive(banjo::EnhancementGroup::kCpu, REXCVAR_GET(banjo_ring_estimator_reason))); draw_extent_estimator_->TessellationOnlyExplicit(banjo::EnhancementActive(banjo::EnhancementGroup::kNonCpu, REXCVAR_GET(banjo_gpu_proof_tess_leftover))); draw_extent_estimator_->AllowTriangle(banjo::EnhancementActive(banjo::EnhancementGroup::kNonCpu, REXCVAR_GET(banjo_gpu_proof_triangle))); }
        ProveRectangleList(request, rect_vertices / 3u);
        if (trace_proof) [[unlikely]] trace_proof_text_ = "rectangle list of several";
      } else if ((((initiator >> 6) & 3u) == uint32_t(xenos::SourceSelect::kAutoIndex) ||
                  (((initiator >> 6) & 3u) == uint32_t(xenos::SourceSelect::kDMA) &&
                   (initiator & 63u) != uint32_t(xenos::PrimitiveType::kRectangleList))) &&
          (((initiator & 63u) == uint32_t(xenos::PrimitiveType::kRectangleList) && (initiator >> 16) == 3u) ||
           (triangle_proof && (initiator & 63u) == uint32_t(xenos::PrimitiveType::kTriangleList) &&
            (initiator >> 16) == 3u && ((initiator >> 6) & 3u) == uint32_t(xenos::SourceSelect::kAutoIndex)) ||
           (REXCVAR_GET(masseffect_native_edram4_quad_triangles) &&
            (((initiator & 63u) == uint32_t(xenos::PrimitiveType::kTriangleList) && (initiator >> 16) == 6u) ||
             ((initiator & 63u) == uint32_t(xenos::PrimitiveType::kTriangleStrip) && (initiator >> 16) == 4u))))) {
        if (!draw_extent_estimator_) { draw_extent_estimator_ = std::make_unique<NativeDrawExtentEstimator>(*memory_); draw_extent_estimator_->AllowClipInside(REXCVAR_GET(masseffect_native_edram4_clip_inside)); draw_extent_estimator_->AllowQuadTriangles(REXCVAR_GET(masseffect_native_edram4_quad_triangles)); draw_extent_estimator_->AllowAlu(REXCVAR_GET(masseffect_native_edram4_vs_alu)); draw_extent_estimator_->ReasonAsPointer(banjo::EnhancementActive(banjo::EnhancementGroup::kCpu, REXCVAR_GET(banjo_ring_estimator_reason))); draw_extent_estimator_->TessellationOnlyExplicit(banjo::EnhancementActive(banjo::EnhancementGroup::kNonCpu, REXCVAR_GET(banjo_gpu_proof_tess_leftover))); draw_extent_estimator_->AllowTriangle(banjo::EnhancementActive(banjo::EnhancementGroup::kNonCpu, REXCVAR_GET(banjo_gpu_proof_triangle))); }
        NativeDrawExtentEstimator::Diagnostics diagnostic;
        request.edram_used_height_estimate = draw_extent_estimator_->Estimate(registers_, vs_microcode_, &diagnostic);
        if (trace_proof) [[unlikely]]
          trace_proof_text_ = request.edram_used_height_estimate
              ? "extent proven" : fmt::format("extent not proven: {}", diagnostic.Reason());
        if (request.edram_used_height_estimate && request.ps) {
          StencilClearOwnershipInput proof;
          proof.depth_control = Register(rex::graphics::XE_GPU_REG_RB_DEPTHCONTROL);
          proof.stencil_front = Register(rex::graphics::XE_GPU_REG_RB_STENCILREFMASK);
          proof.stencil_back = Register(rex::graphics::XE_GPU_REG_RB_STENCILREFMASK_BF);
          proof.color_control = Register(rex::graphics::XE_GPU_REG_RB_COLORCONTROL);
          proof.su_sc_mode = Register(rex::graphics::XE_GPU_REG_PA_SU_SC_MODE_CNTL);
          proof.vtx_cntl = Register(rex::graphics::XE_GPU_REG_PA_SU_VTX_CNTL);
          proof.vte_cntl = Register(rex::graphics::XE_GPU_REG_PA_CL_VTE_CNTL);
          proof.window_offset = Register(rex::graphics::XE_GPU_REG_PA_SC_WINDOW_OFFSET);
          proof.clip_cntl = Register(rex::graphics::XE_GPU_REG_PA_CL_CLIP_CNTL);
          const uint32_t surface = Register(rex::graphics::XE_GPU_REG_RB_SURFACE_INFO);
          proof.msaa_enum = (surface >> 16) & 3;
          proof.physical_pitch_tiles = (((surface & 0x3FFF) << uint32_t(proof.msaa_enum == 2)) + 79) / 80;
          const uint32_t tl = Register(rex::graphics::XE_GPU_REG_PA_SC_WINDOW_SCISSOR_TL);
          const uint32_t br = Register(rex::graphics::XE_GPU_REG_PA_SC_WINDOW_SCISSOR_BR);
          const auto sign15 = [](uint32_t v) { return int32_t(v & 0x7FFF) - int32_t((v & 0x4000) << 1); };
          const int32_t wx = (tl >> 31) ? 0 : sign15(proof.window_offset);
          const int32_t wy = (tl >> 31) ? 0 : sign15(proof.window_offset >> 16);
          const uint32_t screen_tl = Register(rex::graphics::XE_GPU_REG_PA_SC_SCREEN_SCISSOR_TL);
          const uint32_t screen_br = Register(rex::graphics::XE_GPU_REG_PA_SC_SCREEN_SCISSOR_BR);
          proof.scissor_x0 = uint32_t(std::max({0, int32_t(tl & 0x3FFF) + wx, sign15(screen_tl)}));
          proof.scissor_y0 = uint32_t(std::max({0, int32_t((tl >> 16) & 0x3FFF) + wy, sign15(screen_tl >> 16)}));
          proof.scissor_x1 = uint32_t(std::max(0, std::min(int32_t(br & 0x3FFF) + wx, sign15(screen_br))));
          proof.scissor_y1 = uint32_t(std::max(0, std::min(int32_t((br >> 16) & 0x3FFF) + wy, sign15(screen_br >> 16))));
          proof.post_vs_position = diagnostic.position;
      proof.xy_raster = diagnostic.xy_raster;
          proof.post_vs_interpolator0 = diagnostic.interpolator0;
          proof.interpolator0_valid = diagnostic.interpolator0_valid;
          proof.ps_color0_is_r0 = ProvePixelColor0IsR0(ps_microcode_);
          proof.rectangle_proven = true;
          proof.ps_identity_proven = MatchesPixelShaderIdentity(request.ps);
          proof.ps_no_discard = ProveStraightLinePixelNoKill(ps_microcode_) ||
          (REXCVAR_GET(masseffect_native_edram4_ps_no_kill) && ProvePixelNoKillAnywhere(ps_microcode_));
          proof.ps_no_depth_export = !(request.ps->outputs & 0x10);
          proof.sample_coverage_proven_full = (Register(rex::graphics::XE_GPU_REG_PA_SC_AA_MASK) & 0xFFFFu) == 0xFFFFu;
          request.edram_stencil_clear = ProveStencilClearOwnership(proof);
          ProveFullOverwrite(request, proof);
          if ((proof.depth_control & 7) == 1 && stencil_clear_diagnostics_++ < 16)
            REXLOG_INFO("[native] canonical stencil clear candidate: VS={} PS={} eligible={} reason={} "
                        "aaMask={:08X} physical={}x{} tiles={} ref={}",
                        request.vs->number, request.ps->number, request.edram_stencil_clear.eligible,
                        request.edram_stencil_clear.reason, Register(rex::graphics::XE_GPU_REG_PA_SC_AA_MASK),
                        request.edram_stencil_clear.physical_width, request.edram_stencil_clear.physical_height,
                        request.edram_stencil_clear.length_tiles, request.edram_stencil_clear.stencil_reference);
        }
        if (extent_diagnostics_.size() < 32) {
          const uint64_t fields[4] = {current_vs_hash_, Register(rex::graphics::XE_GPU_REG_RB_DEPTH_INFO),
                                      Register(rex::graphics::XE_GPU_REG_RB_SURFACE_INFO),
                                      request.edram_used_height_estimate.value_or(UINT32_MAX)};
          const std::string_view why = diagnostic.Reason();
          const uint64_t key = XXH3_64bits_withSeed(why.data(), why.size(), XXH3_64bits(fields, sizeof(fields)));
          if (extent_diagnostics_.insert(key).second)
            REXLOG_INFO("[native] bounded draw extent: code={:016X} VS={} depth={:08X} surface={:08X} "
                        "accepted={} maxY={} reason={} postVS=[{},{},{},{}; {},{},{},{}; {},{},{},{}]",
                        current_vs_hash_, request.vs->number,
                        Register(rex::graphics::XE_GPU_REG_RB_DEPTH_INFO),
                        Register(rex::graphics::XE_GPU_REG_RB_SURFACE_INFO),
                        bool(request.edram_used_height_estimate),
                        request.edram_used_height_estimate.value_or(UINT32_MAX), diagnostic.Reason(),
                        diagnostic.position[0][0], diagnostic.position[0][1], diagnostic.position[0][2], diagnostic.position[0][3],
                        diagnostic.position[1][0], diagnostic.position[1][1], diagnostic.position[1][2], diagnostic.position[1][3],
                        diagnostic.position[2][0], diagnostic.position[2][1], diagnostic.position[2][2], diagnostic.position[2][3]);
        }
      }
    }
    if (trace_proof) [[unlikely]] {
      static const char* const kRejects[6] = {"the pixel shader may discard", "sample mask not full", "empty rectangle",
                                              "depth written but not ALWAYS / stencil not replaced",
                                              "writes neither all of depth nor all of a colour", "proven"};
      for (size_t i = 0; i < 6; ++i)
        if (overwrite_rejects_[i] != trace_rejects[i]) trace_proof_text_ += fmt::format("; overwrite: {}", kRejects[i]);
      static const char* const kMulti[3] = {"a rectangle's extent not proven", "a rectangle not an overwrite",
                                            "rectangles write different views"};
      for (size_t i = 0; i < 3; ++i)
        if (multi_rect_rejects_[i] != trace_multi[i]) trace_proof_text_ += fmt::format("; {}", kMulti[i]);
      if (request.edram_overwrite_rect)
        trace_proof_text_ += fmt::format("; rect {},{}-{},{} slots {:X}{}{}{}", (*request.edram_overwrite_rect)[0],
                                         (*request.edram_overwrite_rect)[1], (*request.edram_overwrite_rect)[2],
                                         (*request.edram_overwrite_rect)[3], request.edram_overwrite_slots,
                                         request.edram_overwrite_depth
                                             ? fmt::format(" depth {}", *request.edram_overwrite_depth) : std::string(),
                                         request.edram_overwrite_color0 ? " colour constant" : "",
                                         request.edram_stencil_replace_rect ? " stencil replaced" : "");
      for (uint32_t k = 0; k < request.edram_overwrite_rect_count && k < request.edram_overwrite_rects.size(); ++k)
        trace_proof_text_ += fmt::format(" [{},{}-{},{}]", request.edram_overwrite_rects[k][0],
                                         request.edram_overwrite_rects[k][1], request.edram_overwrite_rects[k][2],
                                         request.edram_overwrite_rects[k][3]);
      if (request.edram_bounds_rect)
        trace_proof_text_ += fmt::format(" bounds {},{}-{},{}", (*request.edram_bounds_rect)[0],
                                         (*request.edram_bounds_rect)[1], (*request.edram_bounds_rect)[2],
                                         (*request.edram_bounds_rect)[3]);
      request.edram_proof_note = trace_proof_text_.c_str();
    }
    if (!dead_.sites.empty() && !dead_.inside && !dead_candidate) DeadDecide(request);
    if (tiles_.pass && !tiles_.failed && !TilesPrepareDraw(request)) return;
    static const int32_t slow_us = REXCVAR_GET(banjo_diag_ring_slow_us);
    if (slow_us) [[unlikely]] {
      const auto until = Clock::now() + std::chrono::microseconds(slow_us);
      while (Clock::now() < until) {
      }
    }
    ++native_draw_attempts_;
    if (t_decoder) {
      SplitDraw(request);
      return;
    }
    g_banjo_last_reject_cause = 0;
    const bool drawn = targets_->Draw(request);
    if (tiles_.second_pending) [[unlikely]] {
      tiles_.second_pending = false;
      request.tiles_once = 2;
      std::copy(tiles_.second_window, tiles_.second_window + 3, request.tiles_window);
      targets_->Draw(request);
      ++tiles_.draws_other;
    }
    trace_result_ = drawn ? 1 : 0;
    if (!drawn) {
      if (++native_draw_failures_ <= 8)
        REXLOG_WARN("[native] draw rejected before completion; visual conformance is not established");
    }
  }

  struct DeadRaster {
    bool key = false, inside = false, failed = false;
    std::vector<uint64_t> sites;
    std::bitset<2048> tiles;
    std::bitset<2048> tiles_depth;
    uint32_t without = 0;
    std::unordered_map<uint64_t, uint8_t> confidence;
    uint64_t noted = 0, spared = 0, confirmed = 0, tiles_spared = 0, undecided = 0;
    uint64_t report[3] = {};
  } dead_;
  static constexpr uint8_t kDeadConfidence = 4;

  static void DeadTiles(std::bitset<2048>& out, uint32_t surface, uint32_t base, uint32_t bottom) {
    const me::native::EdramLayout layout((surface >> 16) & 0x3, false);
    const uint32_t pitch = layout.pitch_tiles(surface & 0x3FFF);
    const uint32_t rows = (bottom + layout.tile_height() - 1) / layout.tile_height();
    for (uint32_t i = 0; i < pitch * rows && i < 2048; ++i) out.set((base + i) & 2047u);
  }

  int DeadCandidate() {
    namespace g = rex::graphics;
    DeadRaster& d = dead_;
    if (d.failed || tiles_.pass || uint32_t(bin_select_) != 0xFFFFFFFFu) return 0;
    const uint32_t initiator = Register(kRegVgtDrawInitiator);
    if ((initiator & 63u) != uint32_t(xenos::PrimitiveType::kPointList) ||
        ((initiator >> 6) & 3u) != uint32_t(xenos::SourceSelect::kAutoIndex)) {
      return 0;
    }
    const uint32_t dc = Register(g::XE_GPU_REG_RB_DEPTHCONTROL);
    const uint32_t surface = Register(g::XE_GPU_REG_RB_SURFACE_INFO);
    const uint32_t color = Register(g::XE_GPU_REG_RB_COLOR_INFO);
    const uint32_t depth = Register(g::XE_GPU_REG_RB_DEPTH_INFO);
    const uint32_t mask = Register(g::XE_GPU_REG_RB_COLOR_MASK);
    if ((Register(kRegRbModeControl) & 0x7) != uint32_t(xenos::EdramMode::kColorDepth) || (dc & 0x1) ||
        !TilesDrawWrites() || (mask & 0xFFF0u) || !draw_vs_ || ((color >> 16) & 0xF) > 1 ||
        (Register(g::XE_GPU_REG_PA_SC_WINDOW_OFFSET) & 0x7FFF7FFFu)) {
      return 0;
    }
    const uint32_t bottom = std::min<uint32_t>((Register(g::XE_GPU_REG_PA_SC_WINDOW_SCISSOR_BR) >> 16) & 0x3FFF, 2048);
    if (!bottom) return 0;
    const uint64_t fields[6] = {(uint64_t(draw_vs_->number) << 32) | (draw_ps_ ? draw_ps_->number : 0xFFFFFFFFu),
                                surface, color, depth, dc, mask};
    const uint64_t site = XXH3_64bits(fields, sizeof(fields));
    if ((dc & 0x6) == 0x6) DeadTiles(d.tiles_depth, surface, depth & 0xFFF, bottom);
    if (mask & 0xFu) DeadTiles(d.tiles, surface, color & 0xFFF, bottom);
    d.sites.push_back(site);
    ++d.noted;
    const auto it = d.confidence.find(site);
    if (it == d.confidence.end() || it->second < kDeadConfidence || !::me::native::AbOn(14)) return 1;
    ++d.without;
    ++d.spared;
    return 2;
  }

  void DeadUndecided(const char* what) {
    DeadRaster& d = dead_;
    if (d.sites.empty()) return;
    for (const uint64_t site : d.sites) d.confidence[site] = 0;
    if (d.without && !d.failed) {
      ::me::native::VerifyDifference();
      d.failed = true;
      REXLOG_ERROR("[native] DIFFERENCE: dead raster (banjo_gpu_dead_raster): {} point draws ran with their target "
                   "writes off and were followed by {} instead of an overwrite of all their tiles (swap {}, draw {}). "
                   "Off for the rest of the session; this frame lacks those points in the target", d.without, what,
                   swaps_, draws_);
    }
    ++d.undecided;
    d.sites.clear();
    d.tiles.reset();
    d.tiles_depth.reset();
    d.without = 0;
  }

  void DeadDecide(const masseffect::native::SubmissionDraw& request) {
    namespace g = rex::graphics;
    DeadRaster& d = dead_;
    const uint32_t dc = Register(g::XE_GPU_REG_RB_DEPTHCONTROL);
    const uint32_t mode = Register(kRegRbModeControl) & 0x7;
    const bool target_mode = mode == uint32_t(xenos::EdramMode::kColorDepth) || mode == 5;
    if (!TilesDrawWrites() && !(dc & 0x2) && target_mode) return;
    const uint32_t surface = Register(g::XE_GPU_REG_RB_SURFACE_INFO);
    const uint32_t color = Register(g::XE_GPU_REG_RB_COLOR_INFO);
    std::bitset<2048> written, written_depth;
    if (request.edram_overwrite_rect && target_mode) {
      const auto& o = *request.edram_overwrite_rect;
      const me::native::EdramLayout layout((surface >> 16) & 0x3, false);
      const uint32_t pitch = layout.pitch_tiles(surface & 0x3FFF), tw = layout.tile_width(), th = layout.tile_height();
      const bool depth_bits = (request.edram_overwrite_slots & 1) != 0;
      const bool depth_word = depth_bits && request.edram_stencil_replace_rect &&
                              *request.edram_stencil_replace_rect == o;
      const bool color_word = (request.edram_overwrite_slots & 2) && mode == uint32_t(xenos::EdramMode::kColorDepth) &&
                              (Register(g::XE_GPU_REG_RB_COLOR_MASK) & 0xFu) == 0xFu && ((color >> 16) & 0xF) <= 1;
      if (o[0] >= 0 && o[1] >= 0 && o[2] > o[0] && o[3] > o[1]) {
        for (uint32_t ty = (uint32_t(o[1]) + th - 1) / th; ty < uint32_t(o[3]) / th; ++ty) {
          for (uint32_t tx = (uint32_t(o[0]) + tw - 1) / tw; tx < uint32_t(o[2]) / tw && tx < pitch; ++tx) {
            const uint32_t local = ty * pitch + tx;
            if (local >= 2048) break;
            const uint32_t depth_tile = ((Register(g::XE_GPU_REG_RB_DEPTH_INFO) & 0xFFF) + local) & 2047u;
            if (depth_word) written.set(depth_tile);
            if (depth_bits) written_depth.set(depth_tile);
            if (color_word) written.set(((color & 0xFFF) + local) & 2047u);
          }
        }
      }
    }
    const size_t left = (d.tiles & ~written).count(), left_depth = (d.tiles_depth & ~(written | written_depth)).count();
    if (left || left_depth || (d.tiles.none() && d.tiles_depth.none())) {
      if (d.without && !d.failed)
        REXLOG_INFO("[native] dead raster: the draw that followed: VS n{} PS n{} initiator {:08X} surface {:08X} color "
                    "{:08X} depth {:08X} dc {:08X} mask {:08X} mode {}; proven rect {} slots {:X} stencil replaced {}; "
                    "{} color tiles and {} depth tiles of the candidates not overwritten (of {} and {})",
                    draw_vs_ ? int(draw_vs_->number) : -1, draw_ps_ ? int(draw_ps_->number) : -1,
                    Register(kRegVgtDrawInitiator), surface, color, Register(g::XE_GPU_REG_RB_DEPTH_INFO), dc,
                    Register(g::XE_GPU_REG_RB_COLOR_MASK), mode,
                    request.edram_overwrite_rect
                        ? fmt::format("{},{}-{},{}", (*request.edram_overwrite_rect)[0], (*request.edram_overwrite_rect)[1],
                                      (*request.edram_overwrite_rect)[2], (*request.edram_overwrite_rect)[3])
                        : std::string("none"),
                    request.edram_overwrite_slots, bool(request.edram_stencil_replace_rect), left, left_depth,
                    d.tiles.count(), d.tiles_depth.count());
      DeadUndecided("a draw that does not overwrite all their tiles");
      return;
    }
    for (const uint64_t site : d.sites) {
      uint8_t& c = d.confidence[site];
      if (c < 255) ++c;
    }
    if (d.without) {
      d.confirmed += d.without;
      d.tiles_spared += d.tiles.count() + d.tiles_depth.count();
    }
    d.sites.clear();
    d.tiles.reset();
    d.tiles_depth.reset();
    d.without = 0;
  }

  void Copy() {
    if (t_decoder) {
      SplitCall([this] { Copy(); });
      return;
    }
    DeadUndecided("a resolve");
    if (!EnsureTargets()) return;
    namespace g = rex::graphics;
    masseffect::native::RegistersCopy r;
    r.rb_surface_info = Register(g::XE_GPU_REG_RB_SURFACE_INFO);
    r.rb_color_info[0] = Register(g::XE_GPU_REG_RB_COLOR_INFO);
    r.rb_color_info[1] = Register(g::XE_GPU_REG_RB_COLOR1_INFO);
    r.rb_color_info[2] = Register(g::XE_GPU_REG_RB_COLOR2_INFO);
    r.rb_color_info[3] = Register(g::XE_GPU_REG_RB_COLOR3_INFO);
    r.rb_depth_info = Register(g::XE_GPU_REG_RB_DEPTH_INFO);
    r.rb_copy_control = Register(g::XE_GPU_REG_RB_COPY_CONTROL);
    r.rb_copy_dest_base = Register(g::XE_GPU_REG_RB_COPY_DEST_BASE);
    r.rb_copy_dest_pitch = Register(g::XE_GPU_REG_RB_COPY_DEST_PITCH);
    r.rb_copy_dest_info = Register(g::XE_GPU_REG_RB_COPY_DEST_INFO);
    r.rb_color_clear = Register(g::XE_GPU_REG_RB_COLOR_CLEAR);
    r.rb_color_clear_lo = Register(g::XE_GPU_REG_RB_COLOR_CLEAR_LO);
    r.rb_depth_clear = Register(g::XE_GPU_REG_RB_DEPTH_CLEAR);
    r.pa_sc_window_offset = Register(g::XE_GPU_REG_PA_SC_WINDOW_OFFSET);
    r.pa_sc_window_scissor_tl = Register(g::XE_GPU_REG_PA_SC_WINDOW_SCISSOR_TL);
    r.pa_sc_window_scissor_br = Register(g::XE_GPU_REG_PA_SC_WINDOW_SCISSOR_BR);
    r.pa_su_sc_mode_cntl = Register(g::XE_GPU_REG_PA_SU_SC_MODE_CNTL);
    r.pa_su_vtx_cntl = Register(g::XE_GPU_REG_PA_SU_VTX_CNTL);
    r.fetch_vertices[0] = Register(g::XE_GPU_REG_SHADER_CONSTANT_FETCH_00_0);
    r.fetch_vertices[1] = Register(g::XE_GPU_REG_SHADER_CONSTANT_FETCH_00_1);
    if (api_resolve_.armed && api_resolve_.whole_size) {
      static const bool key =
          banjo::EnhancementActive(banjo::EnhancementGroup::kNonCpu, REXCVAR_GET(banjo_d3d_api_resolve));
      if (key && ::me::native::AbOn(21)) {
        r.banjo_surface_size = api_resolve_.whole_size;
        ++api_resolve_.given;
      } else if (key) {
        ++api_resolve_.ab_off;
      }
    }
    TilesOnce& t = tiles_;
    if (t.pass == 1 && t.other_context) {
      TilesBack("a resolve in a buffer of the second tile alone");
      t.ready = false;
      return;
    }
    if (t.pass == 2 && t.skip) {
      const uint32_t base = r.rb_copy_dest_base & 0x1FFFFFFFu;
      if (t.resolves_compared >= t.resolved.size() || t.resolved[t.resolves_compared] != base)
        TilesFail(fmt::format("resolve {} of the second pass goes to {:08X}, not where the first pass copied for it "
                              "({} copies made: {:08X}; the second tile's destination as last set under its mask "
                              "{:08X})",
                              t.resolves_compared, base, t.resolved.size(),
                              t.resolves_compared < t.resolved.size() ? t.resolved[t.resolves_compared] : 0u,
                              t.other_dest));
      else
        ++t.resolves_compared;
      if (!(r.rb_copy_control & 0x300u)) return;
      r.rb_copy_control |= 3u << 20;
    }
    ++native_copy_attempts_;
    if (!targets_->Copy(r)) {
      if (++native_copy_failures_ <= 8)
        REXLOG_WARN("[native] copy/clear rejected before completion; visual conformance is not established");
    }
    if (t.pass == 1 && t.key && !t.failed) TilesDecide();
    if (t.pass == 1 && t.key && !t.failed && t.other_valid) {
      const int32_t rect[4] = {int32_t(t.other_window[1] & 0x3FFF), int32_t((t.other_window[1] >> 16) & 0x3FFF),
                               int32_t(t.other_window[2] & 0x3FFF), int32_t((t.other_window[2] >> 16) & 0x3FFF)};
      const int32_t width = int32_t(r.pa_sc_window_scissor_br & 0x3FFF);
      const int32_t height = int32_t((r.pa_sc_window_scissor_br >> 16) & 0x3FFF);
      const int32_t spare[4] = {0, height, width, 2 * height};
      if (t.wide) {
        uint32_t base = 0;
        if (!targets_->CopyTilesOnce(r, rect, &base))
          TilesBack("a resolve with no counterpart for the second tile's rows");
        else if (t.other_dest && (t.other_dest & 0x1FFFFFFFu) != base) {
          if (t.backs < 12)
            REXLOG_INFO("[native] tiles once: the copy went to {:08X}; the second tile's RB_COPY_DEST_BASE is {:08X}, "
                        "the first's {:08X}; rows {}..{}, control {:08X}", base, t.other_dest, r.rb_copy_dest_base,
                        rect[1], rect[3], r.rb_copy_control);
          TilesBack("the copy for the second tile's rows did not go where its resolve is told to");
        } else {
          t.resolved.push_back(base);
        }
      }
      if ((r.rb_copy_control & 0x300u) == 0x300u && (r.rb_copy_control & 0x7) == 0) {
        const int cleared = targets_->ClearTilesOnce(r, spare);
        if (t.wide && cleared != 2) TilesBack("the clear after the first pass is not the last scene's");
        t.spare_cleared = cleared != 0;
        t.clean_end = cleared != 0;
        t.spare_top = cleared ? spare[1] : 0;
        t.spare_bottom = cleared ? spare[3] : 0;
      } else if (r.rb_copy_control & 0x300u) {
        TilesBack("a clear in the first pass that the second tile's rows cannot mirror");
        t.clean_end = false;
      }
    }
  }

  void Present() {
    if (!presenter_ || !EnsureTargets()) return;
    if (gamma_sent_version_ != gamma_version_) {
      gamma_sent_version_ = gamma_version_;
      targets_->RampGamma(gamma_ramp_);
      if (!gamma_logged_) {
        gamma_logged_ = true;
        REXLOG_INFO("[native] game gamma ramp: {} writes, [0]={}/{}/{}, [64]={}/{}/{}, "
                    "[128]={}/{}/{}, [255]={}/{}/{}",
                    gamma_writes_, gamma_ramp_[0][0], gamma_ramp_[0][1], gamma_ramp_[0][2],
                    gamma_ramp_[64][0], gamma_ramp_[64][1], gamma_ramp_[64][2],
                    gamma_ramp_[128][0], gamma_ramp_[128][1], gamma_ramp_[128][2],
                    gamma_ramp_[255][0], gamma_ramp_[255][1], gamma_ramp_[255][2]);
      }
    }
    masseffect::native::TextureSwap texture;
    for (uint32_t i = 0; i < 6; ++i) {
      texture.dword[i] = Register(rex::graphics::XE_GPU_REG_SHADER_CONSTANT_FETCH_00_0 + i);
    }
    if (targets_->Present(presenter_.get(), texture, swap_width_, swap_height_)) {
      ++presented_;
    }
  }

  void Report(bool force) {
    const auto now = Clock::now();
    if (!force && now - last_report_ < std::chrono::seconds(10)) return;
    const double secs = std::chrono::duration<double>(now - last_report_).count();
    last_report_ = now;
    if (targets_) {
      std::array<uint64_t, masseffect::native::kGpuCategories> gpu{}, frag{}, vert{}, prim{};
      targets_->TimeGpuPerCategory(gpu);
      targets_->StatsPipeline(frag, vert, prim);
      constexpr double kScale = 1.627;
      const uint64_t swaps = swaps_ - report_gpu_swaps_;
      if (swaps) {
        static constexpr const char* kNames[masseffect::native::kGpuCategories] = {
            "other",  "shadows",    "scene",        "640",         "320",         "smaller",     "copies",
            "clears", "scene_no_z", "gap",         "edram_import", "edram_export", "edram_alias", "edram_import9"};
        std::string t;
        double total = 0;
        for (uint32_t i = 0; i < masseffect::native::kGpuCategories; ++i) {
          const double ms = double(gpu[i] - report_gpu_ns_[i]) * kScale / 1e6 / double(swaps);
          total += ms;
          t += fmt::format(" {} {:.1f} ms ({:.2f} Mfrag)", kNames[i], ms,
                           double(frag[i] - report_gpu_frag_[i]) / 1e6 / double(swaps));
        }
        REXLOG_INFO("[native] GPU per Swap ({} Swaps): total {:.1f} ms;{}", swaps, total, t);
        masseffect::native::deferred::ReportCalls(swaps);
        REXLOG_INFO("[native] overwrite proof: discard {} samplemask {} emptyrect {} depthstencil {} noslot {} ok {}; "
                    "depth-only mode with alpha bits set (banjo_gpu_proof_depth_only) {}",
                    overwrite_rejects_[0], overwrite_rejects_[1], overwrite_rejects_[2], overwrite_rejects_[3],
                    overwrite_rejects_[4], overwrite_rejects_[5], depth_only_proofs_);
        overwrite_rejects_ = {};
        depth_only_proofs_ = 0;
      }
      report_gpu_ns_ = gpu;
      report_gpu_frag_ = frag;
      report_gpu_swaps_ = swaps_;
    }
    if (dead_.key && (dead_.noted || dead_.failed)) {
      REXLOG_INFO("[native] dead raster (banjo_gpu_dead_raster {}), since the last report: {} candidate point draws, {} "
                  "run with their target writes off, {} of those confirmed by the overwrite that followed ({} tiles "
                  "not needed); {} groups followed by something else",
                  dead_.failed ? "OFF after a difference" : "on", dead_.noted - dead_.report[0],
                  dead_.spared - dead_.report[1], dead_.confirmed - dead_.report[2], dead_.tiles_spared,
                  dead_.undecided);
      dead_.report[0] = dead_.noted;
      dead_.report[1] = dead_.spared;
      dead_.report[2] = dead_.confirmed;
      dead_.tiles_spared = 0;
      dead_.undecided = 0;
    }
    if (!load_memo_.empty() || load_memo_failed_) {
      REXLOG_INFO("[native] shader load memo (banjo_ring_shader_load_memo {}), since the last report: {} loads taken "
                  "from the memo by address, {} stored after going the whole way; {} checked against the content memo "
                  "(cumulative)", load_memo_failed_ ? "OFF after a difference" : "on",
                  load_memo_hits_ - load_memo_report_[0], load_memo_stores_ - load_memo_report_[1], load_memo_checked_);
      load_memo_report_[0] = load_memo_hits_;
      load_memo_report_[1] = load_memo_stores_;
    }
    if (!diag_ps_alpha_.empty()) {
      std::string t;
      for (const auto& [k, n] : diag_ps_alpha_) t += fmt::format(" [{}x {}]", n, k);
      REXLOG_INFO("[native] banjo_diag_ps_alpha (cumulative):{}", t.substr(0, 3000));
    }
    if (api_resolve_.markers) {
      REXLOG_INFO("[native] Direct3D Resolve markers (banjo_d3d_api_resolve), since the last report: {} markers, {} "
                  "copies given their whole surface's size, {} in A/B off halves; resolve clears widened over their "
                  "edge tiles' padding (cumulative): {}", api_resolve_.markers, api_resolve_.given, api_resolve_.ab_off,
                  targets_ ? targets_->ResolveClearsWidened() : 0);
      api_resolve_.markers = api_resolve_.given = api_resolve_.ab_off = 0;
    }
    if (api_clear_.markers) {
      const auto& d = api_clear_.declined;
      REXLOG_INFO("[native] Direct3D Clear markers (banjo_d3d_api_clear), since the last report: {} markers, {} "
                  "rectangles widened over their edge tiles' padding; declined: {} not a rectangle list, {} window "
                  "offset, {} a view's surface not cleared whole, {} outside the surface, {} depth and colour of "
                  "different sizes (or no size), {} colour targets 1-3, {} surface wider than the pitch; {} in A/B off halves; {} markers left open, {} dropped "
                  "at a draw of another kind{}", api_clear_.markers, api_clear_.widened, d[0], d[1], d[2], d[3], d[4],
                  d[5], d[6], api_clear_.ab_off, api_clear_.left_open, api_clear_.dropped,
                  api_clear_.poisoned ? fmt::format("; DIAGNOSTIC: {} padding rectangles filled", api_clear_.poisoned)
                                      : std::string());
      api_clear_.markers = api_clear_.widened = api_clear_.ab_off = api_clear_.left_open = api_clear_.dropped =
          api_clear_.poisoned = 0;
      api_clear_.declined = {};
    }
    if (rect_splits_) {
      REXLOG_INFO("[native] rectangle lists drawn rectangle by rectangle (banjo_gpu_rect_split), since the last "
                  "report: {} lists as {} draws", rect_splits_, rect_split_draws_);
      rect_splits_ = rect_split_draws_ = 0;
    }
    if (tiles_.key && (tiles_.scenes_once || tiles_.scenes_twice)) {
      TilesOnce& t = tiles_;
      REXLOG_INFO("[native] tiles once (banjo_gpu_tiles_once{}), since the last report: {} scenes drawn once, {} in "
                  "one pass per tile{}{}; draws made for both tiles {}, for the second alone {}; second-pass draws "
                  "dropped {} (each matched to the one the first pass made for it); ring thread time in the first "
                  "passes {:.1f} ms, in the later ones {:.1f} ms",
                  t.failed ? ", OFF after a failed check or 32 scenes back" : "", t.scenes_once, t.scenes_twice,
                  t.last_back[0] ? ", last reason: " : "", t.last_back, t.draws_both, t.draws_other,
                  t.draws_dropped, double(tiles_ns_[0]) / 1e6, double(tiles_ns_[1]) / 1e6);
      tiles_ns_ = {};
      t.scenes_once = t.scenes_twice = t.draws_both = t.draws_other = t.draws_dropped = 0;
    }
    {
      std::array<std::pair<uint64_t, uint32_t>, 128> order;
      for (uint32_t i = 0; i < 128; ++i) order[i] = {opcodes_[i], i};
      std::partial_sort(order.begin(), order.begin() + 8, order.end(), std::greater<>());
      std::string mix;
      for (uint32_t i = 0; i < 8 && order[i].first; ++i)
        mix += fmt::format(" {:02X}:{}pk/{}w", order[i].second, order[i].first, opcode_words_[order[i].second]);
      REXLOG_INFO("[native] PM4 mix (cumulative): {} packets, type 0: {} ({} words, {} single-register); type 3 opcodes "
                  "(packets/words):{}", packets_, type0_packets_, type0_words_, type0_single_, mix);
    }
    REXLOG_INFO("[native] shader loads reused (identical reload): {}; multi-rect draws proven: {} (rejected: "
                "estimator {}, overwrite proof {}, slot mismatch {}); pixel-exact bounds: {}; identity memo hits {}",
                shader_loads_reused_,
                multi_rect_proven_, multi_rect_rejects_[0], multi_rect_rejects_[1], multi_rect_rejects_[2],
                exact_edges_, identity_memo_hits_);
    identity_memo_hits_ = 0;
    multi_rect_proven_ = 0;
    exact_edges_ = 0;
    multi_rect_rejects_ = {};
    shader_loads_reused_ = 0;
    REXLOG_INFO("[native] PS identity audit: {} mismatching candidate checks "
                "(all selection paths, cumulative; not distinct draws)", ps_identity_mismatches_);
    REXLOG_INFO("[native] VS identity audit: {} mismatching candidate checks "
                "(declared fetch patches only; all ALU/CF words compared; cumulative)", vs_identity_mismatches_);
    REXLOG_INFO("[native] FINAL VS selection audit: {} proven, {} unproven, {} missing "
                "(cumulative attempted draws; not GPU/DEF/ABI equivalence proof)",
                vs_final_proven_, vs_final_unproven_, vs_final_missing_);
    uint64_t copies = 0, clears = 0, presented = 0, rejected = 0;
    if (targets_) targets_->Stats(copies, clears, presented, rejected);
    const auto st = targets_ ? targets_->StatsOfDraws() : masseffect::native::StatsDraws{};
    REXLOG_INFO("[native] completion coverage: draw failures {}/{}; copy/clear failures {}/{} "
                "(includes target preparation; successful returns alone do not certify rendering)",
                native_draw_failures_, native_draw_attempts_, native_copy_failures_, native_copy_attempts_);
    REXLOG_INFO("[native] {:.1f} s: {} Swaps, {} draws ({} without shaders), {} copies, {} packets, "
                "{} interrupts, {} WAIT_REG_MEM timeouts; shaders {} identified ({} by address) / {} not; native: "
                "{} drawn, {} rejected, {} pipelines, {} textures, {} presented",
                secs, swaps_ - reported_swaps_, draws_ - reported_draws_, draws_unidentified_,
                copies_ - reported_copies_, packets_ - reported_packets_,
                interrupts_.load() - reported_interrupts_, waits_timed_out_, shaders_identified_,
                shaders_by_address_, shaders_unidentified_, st.drawn, st.rejected, st.pipelines, st.textures,
                presented);
    std::string causes;
    for (size_t i = 0; i < st.causes.size() && i < 6; ++i) {
      causes += fmt::format(" {}x{}", st.causes[i].first, st.causes[i].second);
    }
    if (!causes.empty()) REXLOG_INFO("[native] rejection causes (code x count):{}", causes);
    if (!missing_draw_pairs_.empty()) {
      std::vector<std::pair<std::pair<uint64_t, uint64_t>, uint64_t>> ranked(
          missing_draw_pairs_.begin(), missing_draw_pairs_.end());
      std::sort(ranked.begin(), ranked.end(), [](const auto& a, const auto& b) {
        return a.second > b.second;
      });
      std::string missing;
      for (size_t i = 0; i < ranked.size() && i < 12; ++i) {
        missing += fmt::format(" {}x(VS={:016X},PS={:016X})", ranked[i].second,
                               ranked[i].first.first, ranked[i].first.second);
      }
      REXLOG_INFO("[native] unresolved draw shader pairs (cumulative, 0 means identified):{}", missing);
    }
    {
      std::lock_guard<std::mutex> lock(g_by_address_mutex);
      REXLOG_INFO("[native] tile replays reusing a pairing {}, draws dropped by predicate {}",
                  draws_replayed_, draws_predicated_);
      std::string miss;
      for (auto& [o, n] : missing_objects_) miss += fmt::format(" {:08X}x{}", o, n);
      REXLOG_INFO("[native] draws paired by command-buffer address {} (no VS entry {}, no PS entry {});"
                  " objects without an entry:{}", draws_paired_by_address_, paired_no_vs_, paired_no_ps_, miss);
      REXLOG_INFO("[native] draws paired with a Draw* record {}, unpaired {}; "
                  "draws inside indirect buffers {} of {}; Draw* records {}",
                  draws_paired_, draws_unpaired_, draws_indirect_, draws_,
                  g_draw_records.load());
      REXLOG_INFO("[native] identified by code {}; unidentified loads: VS by address {}, PS by address "
                  "{}, immediate {}; {} objects seen, {} addresses and {} codes mapped, {} code conflicts",
                  shaders_by_code_, miss_vs_addr_, miss_ps_addr_, miss_immediate_, g_objects_seen.size(),
                  g_by_address.size(), g_by_code.size(), g_code_conflicts);
    }
    {
      const uint64_t swaps = swaps_ - report_ring_swaps_, draws = draws_ - report_ring_draws_;
      const double busy = double(ring_busy_ns_ - report_ring_busy_ns_) / 1e6;
      const double wait = double(ring_wait_ns_ - report_ring_wait_ns_) / 1e6;
      const double submit = double(submit_ns_ - report_submit_ns_) / 1e6;
      report_submit_ns_ = submit_ns_;
      if (swaps)
        REXLOG_INFO("[native] ring thread: {:.2f} ms of work per Swap ({:.2f} us per draw, {} draws per Swap; Draw/Copy "
                    "{:.2f} us per draw, the rest {:.2f} us per draw), {:.2f} ms per Swap waiting for the game "
                    "(WAIT_REG_MEM){}",
                    (busy - wait) / double(swaps), draws ? (busy - wait) * 1000.0 / double(draws) : 0.0,
                    draws / swaps, draws ? submit * 1000.0 / double(draws) : 0.0,
                    draws ? (busy - wait - submit) * 1000.0 / double(draws) : 0.0, wait / double(swaps),
                    ring_core_ < 0 ? std::string()
                                   : fmt::format("; banjo_ring_core: {} now, on core {}, {} core changes seen (sampled)",
                                                 ring_pinned_ ? "pinned" : "whole mask", ring_core_last_,
                                                 ring_core_moves_));
      if (split_on_ && swaps) {
        const double exec = double(exec_busy_ns_ - report_exec_busy_ns_) / 1e6;
        const double calls = double(split_call_wait_ns_ - report_split_call_wait_ns_) / 1e6;
        const uint64_t now_split[5] = {split_draws_, split_items_, split_pages_, split_calls_, split_checks_};
        uint64_t d[5];
        for (int i = 0; i < 5; ++i) {
          d[i] = now_split[i] - report_split_[i];
          report_split_[i] = now_split[i];
        }
        REXLOG_INFO("[native] ring split (banjo_ring_decoder {}): the executor (ring thread) {:.2f} ms of work per Swap "
                    "({:.2f} us per draw); the decoder {:.2f} ms per Swap (the line above), of it {:.2f} waiting for "
                    "the executor's answers; per Swap {} draws, {} other items, {} register pages, {} calls; {} file "
                    "checks, {} differences (cumulative){}; queue full {} times",
                    ::me::native::AbOn(43) ? "on" : "on, A/B off half: one item at a time", exec / double(swaps),
                    draws ? exec * 1000.0 / double(draws) : 0.0, (busy - wait) / double(swaps), calls / double(swaps),
                    d[0] / swaps, d[1] / swaps, d[2] / swaps, d[3] / swaps, d[4], split_check_differences_,
                    split_full_ ? " (whole file per draw since)" : "", split_queue_->full_waits_);
        report_exec_busy_ns_ = exec_busy_ns_;
        report_split_call_wait_ns_ = split_call_wait_ns_;
        if (ab_seconds_ > 0 && ab_[0].swaps && ab_[1].swaps) {
          const auto per = [](uint64_t ns, uint64_t n) { return n ? double(ns) / 1e6 / double(n) : 0.0; };
          REXLOG_INFO("[native] ring split A/B (cumulative, banjo_ab_target {}{}): ON executor {:.2f} ms, decoder "
                      "{:.2f} ms per Swap | OFF executor {:.2f} ms, decoder {:.2f} ms per Swap", ab_target_,
                      ab_target_ == 43 ? ": OFF is one item at a time, their sum one thread's" : "",
                      per(ab_[0].busy_ns, ab_[0].swaps), per(ab_[0].decoder_ns, ab_[0].swaps),
                      per(ab_[1].busy_ns, ab_[1].swaps), per(ab_[1].decoder_ns, ab_[1].swaps));
        }
      }
      ring_core_moves_ = 0;
      report_ring_swaps_ = swaps_;
      report_ring_draws_ = draws_;
      report_ring_busy_ns_ = ring_busy_ns_;
      report_ring_wait_ns_ = ring_wait_ns_;
    }
    if (ab_seconds_ > 0 && (ab_[0].swaps || ab_[1].swaps)) {
      auto half = [](const AbHalf& h) {
        const double work = double(h.busy_ns - std::min(h.busy_ns, h.wait_ns)) / 1e6;
        const double submit = double(h.submit_ns) / 1e6, rest = work - submit;
        return fmt::format("{:.2f} ms of work per Swap ({:.2f} us per draw, {} draws per Swap) over {} Swaps; of it "
                           "Draw/Copy {:.2f} us per draw, the rest (PM4, records, identification) {:.2f} us per draw",
                           h.swaps ? work / double(h.swaps) : 0.0, h.draws ? work * 1000.0 / double(h.draws) : 0.0,
                           h.swaps ? h.draws / h.swaps : 0, h.swaps, h.draws ? submit * 1000.0 / double(h.draws) : 0.0,
                           h.draws ? rest * 1000.0 / double(h.draws) : 0.0);
      };
      REXLOG_INFO("[native] ring thread A/B (cumulative, {} every {} s): ON {} | OFF {}",
                  ab_target_ == 3 ? std::string("banjo_ring_constants_dedupe")
                  : ab_target_ == 2 ? std::string("banjo_ring_edram_memo")
                  : ab_target_ == 1 ? std::string("banjo_direct_state")
                  : ab_target_ == 16 ? std::string("masseffect_native_deferred_recording")
                  : ab_target_ == 19 ? std::string("banjo_d3d_native_draw_*")
                  : ab_target_ == 20 ? std::string("banjo_d3d_api_clear")
                  : ab_target_ == 21 ? std::string("banjo_d3d_api_resolve")
                  : ab_target_ == 22 ? std::string("banjo_gpu_skip_dead_draws")
                  : ab_target_ == 23 ? std::string("banjo_ring_vertex_lock_rule")
                  : ab_target_ == 24 ? std::string("banjo_ring_texture_invalidate_range")
                  : ab_target_ == 25 ? std::string("banjo_ring_index_persistent")
                  : ab_target_ == 26 ? std::string("banjo_gpu_early_alpha")
                  : ab_target_ == 27 ? std::string("banjo_gpu_texture_signs_per_slot")
                  : ab_target_ == 28 ? std::string("banjo_gpu_edram4_clear_merge")
                  : ab_target_ == 29 ? std::string("banjo_gpu_vfetch_block")
                  : ab_target_ == 30 ? std::string("banjo_gpu_branchless_select")
                  : ab_target_ == 31 ? std::string("banjo_gpu_bool_spec")
                  : ab_target_ == 32 ? std::string("banjo_gpu_stencil_fetch_3d")
                  : ab_target_ == 33 ? std::string("banjo_gpu_edram4_lean_barriers")
                  : ab_target_ == 36 ? std::string("banjo_gpu_resolve_clear_merge")
                  : ab_target_ == 37 ? std::string("banjo_gpu_pred_select")
                  : ab_target_ == 38 ? std::string("banjo_gpu_pred_select_ps")
                  : ab_target_ == 39 ? std::string("banjo_gpu_tess_grid")
                  : ab_target_ == 40 ? std::string("the shader round of 2026-10-16 (29, 37-39)")
                  : ab_target_ == 41 ? std::string("banjo_ring_core (the ring thread pinned)")
                  : ab_target_ == 43 ? std::string("banjo_ring_decoder (the ring split in decoder and executor)")
                  : ab_target_ == 44 ? std::string("banjo_ring_vs_hash_given (the program hash from the load)")
                  : ab_target_ == 45 ? std::string("banjo_d3d_records (records of every Direct3D call's packets)")
                  : ab_target_ == 46 ? std::string("banjo_d3d_records_native (the draw path writes its records)")
                  : ab_target_ == 47 ? std::string("banjo_d3d_host_submit (the kicks through a host queue)")
                  : ab_target_ == 49 ? std::string("banjo_gpu_clamp_cbuf (clamp bounds from constants)")
                  : ab_target_ == 50 ? std::string("banjo_gpu_sign_mask_skip (no sign mask without signs)")
                  : ab_target_ == 51 ? std::string("banjo_gpu_vs_outputs_unwritten (unread outputs not written)")
                  : ab_target_ == 52 ? std::string("banjo_gpu_bone_padding (indexed fetches without selects)")
                  : ab_target_ == 53 ? std::string("banjo_gpu_robustness_off (no descriptor index clamps)")
                  : ab_target_ == 54 ? std::string("banjo_gpu_edram_checks_cpu (import image checks on the CPU)")
                  : ab_target_ == 55 ? std::string("the shader round of package 25 (49-54)")
                  : ab_target_ == 56 ? std::string("banjo_gpu_literals_cbuf (literal constants from the constant registers)")
                  : ab_target_ == 57 ? std::string("banjo_gpu_stencil_clear_partial (stencil-replacing draws fetch only partly covered tiles)")
                  : ab_target_ == 70 ? std::string("the shader round of package 26 (56-69)")
                                     : fmt::format("banjo_ab_target {}", ab_target_),
                  ab_seconds_, half(ab_[0]), half(ab_[1]));
      if (targets_) {
        std::array<uint64_t, masseffect::native::kGpuCategories> on{}, off{};
        targets_->TimeGpuAb(on, off);
        auto gpu = [](const std::array<uint64_t, masseffect::native::kGpuCategories>& ns, uint64_t swaps) {
          if (!swaps) return std::string("no Swaps");
          constexpr double kScale = 1.627;
          auto ms = [&](uint32_t c) { return double(ns[c]) * kScale / 1e6 / double(swaps); };
          double total = 0;
          for (uint32_t c = 0; c < masseffect::native::kGpuCategories; ++c) total += ms(c);
          return fmt::format("total {:.1f} ms per Swap (scene {:.1f}, smaller {:.1f}, gap {:.1f}, edram import {:.1f}, "
                             "import9 {:.1f}, export {:.1f}, alias {:.1f})",
                             total, ms(2), ms(5), ms(9), ms(10), ms(13), ms(11), ms(12));
        };
        REXLOG_INFO("[native] GPU A/B (cumulative, same halves): ON {} | OFF {}", gpu(on, ab_[0].swaps),
                    gpu(off, ab_[1].swaps));
      }
    }
    if (!wait_stats_.empty()) {
      std::vector<std::pair<uint64_t, WaitStat>> waits(wait_stats_.begin(), wait_stats_.end());
      std::sort(waits.begin(), waits.end(), [](const auto& a, const auto& b) { return a.second.ns > b.second.ns; });
      std::string text;
      for (size_t i = 0; i < waits.size() && i < 6; ++i) {
        const uint64_t k = waits[i].first;
        text += fmt::format(" | {} {:08X} ref {:08X}: {} waits, {:.1f} ms, {} polls, {} wakes, {} timeouts",
                            (k >> 63) ? "memory" : "register", uint32_t(k >> 32) & 0x7FFFFFFFu, uint32_t(k),
                            waits[i].second.waits, double(waits[i].second.ns) / 1e6, waits[i].second.polls,
                            waits[i].second.woken, waits[i].second.timeouts);
      }
      REXLOG_INFO("[native] WAIT_REG_MEM waits (last interval){}", text);
      wait_stats_.clear();
    }
    if (swaps_ != report_ring_swaps_ || guest_syncs_ != report_guest_syncs_) {
      REXLOG_INFO("[native] guest synchronization points (banjo_ring_sync_fences {}): {} this interval",
                  sync_fences_ ? "on" : "off", guest_syncs_ - report_guest_syncs_);
      report_guest_syncs_ = guest_syncs_;
    }
    REXLOG_INFO("[native] indirect buffers run (cumulative): {}, of them a range already run in the same frame (tile "
                "passes) {} ({} words)", indirect_runs_, indirect_repeats_, indirect_repeat_words_);
    if (direct::g_on.load(std::memory_order_relaxed)) {
      using namespace direct;
      REXLOG_INFO("[native] direct state (cumulative): {} draws converted ({} words of PM4 not parsed), {} records "
                  "applied, {} of them again (tile passes), {} parsed from the side store ({} there now, peak {}, {} moved "
                  "there, {} markers restored), {} released unreached, {} lost{}; release work {:.1f} ms; "
                  "left as PM4: submitted {}, segment {}, "
                  "unknown packet {} (last opcode {:02X}), NOP head {}, small {}, no draw {}, ring or store full {}; "
                  "lock waits {}; records checked at the draw {}, by the ring {} ({} differences); submissions that "
                  "waited for a marker {}",
                  g_converted.load(), g_words_covered.load(), direct_applied_, direct_replayed_, direct_kept_hits_,
                  direct_kept_live_, direct_kept_peak_, direct_kept_total_, direct_restored_,
                  direct_released_unreached_, direct_lost_, g_failed.load() ? " (STOPPED)" : "",
                  double(direct_release_ns_) / 1e6,
                  g_skip_submitted.load(), g_skip_segment.load(), g_skip_unknown.load(), g_unknown_opcode.load(),
                  g_skip_nop_head.load(), g_skip_small.load(), g_skip_no_draw.load(), g_skip_full.load(),
                  g_skip_busy.load(), g_checked.load(), direct_ring_checked_, direct_ring_differences_,
                  g_kick_waits.load());
      if (g_whole.load(std::memory_order_relaxed))
        REXLOG_INFO("[native] Direct3D records (banjo_d3d_records, cumulative): {} calls made into {} records ({} words "
                    "not parsed), {} calls inside another (theirs), {} wrote nothing; left as PM4 (words): barriers {} "
                    "(indirect buffers, WAIT_REG_MEM), unmarkable heads {}, too short {}, partial {}, over the limits {}; "
                    "{} calls changed segment (their new segment's part made into records; {} parts in the segments "
                    "they left too), {} overlapped another call on their device (left as PM4); "
                    "PM4 the decoder parsed outside records: {} packets ({} words; {} with the markers) | {} type-3 "
                    "operations applied from records | native draw records (banjo_d3d_records_native {}): {} written "
                    "by the draw path, {} decoded instead, {} checked against their packets",
                    g_calls_converted.load(), g_pieces.load(), g_words_covered.load(), g_calls_nested.load(),
                    g_calls_empty.load(), g_words_barrier.load(), g_words_head.load(), g_words_small.load(),
                    g_words_partial.load(), g_words_capped.load(), g_calls_switched.load(), g_parts_converted.load(),
                    g_calls_overlapped.load(),
                    pm4_packets_ - markers_reached_, pm4_words_,
                    pm4_packets_, record_type3_ops_,
                    g_native_failed.load() ? "STOPPED" : g_native_ops.load() ? "on" : "off", g_native_records.load(),
                    g_native_fallbacks.load(), g_native_checked.load());
      if (submit::g_on.load(std::memory_order_relaxed))
        REXLOG_INFO("[native] host submissions (banjo_d3d_host_submit {}, cumulative): {} kicks, {} segments queued, "
                    "{} run from the queue, {} dropped; write pointers not predicted {}, queue full {}, kicks of another "
                    "path {}; {} checked against the ring; Direct3D's own ring words: {} queued as operations ({} "
                    "entries run), {} left in the ring",
                    submit::g_failed.load() ? "STOPPED" : host_submit_ ? "on" : "off", submit::g_kicks.load(),
                    submit::g_queued.load(), submitted_segments_, submit_dropped_, submit::g_unpredicted.load(),
                    submit::g_full.load(), submit::g_other_path.load(), submit_checked_,
                    submit::g_words_queued.load(), submitted_words_entries_, submit::g_words_left.load());
      if (static_on_)
        REXLOG_INFO("[native] buffers kept as records (banjo_d3d_records_static, cumulative): {} runs applied ({} words "
                    "not parsed), {} buffers decoded, {} rewritten by the game since (decoded again), {} buffers known",
                    static_runs_, static_words_, static_decoded_, static_changed_, static_buffers_.size());
      if (records_report_) {
        static const char* const kWhere[4] = {"primary ring", "buffers it runs", "deeper buffers", "fixed buffers 1FB0xxxx"};
        for (uint32_t b = 0; b < 4; ++b) {
          std::vector<std::pair<uint64_t, uint32_t>> order;
          for (uint32_t k = 0; k < 130; ++k)
            if (pm4_parsed_words_[b][k]) order.push_back({pm4_parsed_words_[b][k], k});
          if (order.empty()) continue;
          std::sort(order.rbegin(), order.rend());
          std::string mix;
          for (size_t i = 0; i < order.size() && i < 12; ++i) {
            const uint32_t k = order[i].second;
            mix += k == 128 ? fmt::format(" type0:{}pk/{}w", pm4_parsed_[b][k], order[i].first)
                   : k == 129 ? fmt::format(" type1/2:{}pk/{}w", pm4_parsed_[b][k], order[i].first)
                              : fmt::format(" {:02X}:{}pk/{}w", k, pm4_parsed_[b][k], order[i].first);
          }
          REXLOG_INFO("[native] PM4 parsed outside records, {} (cumulative; NOP 10 includes the markers, whose words are "
                      "not parsed):{}", kWhere[b], mix);
        }
      }
      REXLOG_INFO("[native] direct state spans: converted {:08X}-{:08X}; indirect buffers at depth 0 {:08X}-{:08X}, 1 "
                  "{:08X}-{:08X}, 2+ {:08X}-{:08X}; devices {:08X}x{} {:08X}x{} {:08X}x{} {:08X}x{}",
                  g_span_converted.lo.load(), g_span_converted.hi.load(), g_span_ib[0].lo.load(),
                  g_span_ib[0].hi.load(), g_span_ib[1].lo.load(), g_span_ib[1].hi.load(), g_span_ib[2].lo.load(),
                  g_span_ib[2].hi.load(), g_devices[0].load(), g_device_draws[0].load(), g_devices[1].load(),
                  g_device_draws[1].load(), g_devices[2].load(), g_device_draws[2].load(), g_devices[3].load(),
                  g_device_draws[3].load());
    }
    banjo::CodegenChecksReport(static_cast<int>(secs + 0.5));
    if (REXCVAR_GET(banjo_cpu_verify)) {
      const uint64_t differences = ::me::native::g_verify_differences.load(std::memory_order_relaxed);
      REXLOG_INFO("[verify] checks done: identity memo {}, record pairing {}, raw microcode {}, PM4 runs {}, object "
                  "table {}, native game functions {}, direct-state records {} at the draw and {} at the ring, draws "
                  "without pairing {} | differences: {}{}",
                  verify_initial_ - check_identity_, verify_initial_ - check_pairing_, verify_initial_ - check_raw_,
                  verify_initial_ - check_pm4_, verify_initial_ - check_objects_,
                  ::me::native::g_verify_native_checks.load(std::memory_order_relaxed), direct::g_checked.load(),
                  direct_ring_checked_, no_pairing_checks_, differences,
                  differences == 0 ? " (every fast path gave the same result as the original)"
                                   : " (see the DIFFERENCE / MISMATCH lines above; that path turned itself off)");
    }
    reported_swaps_ = swaps_;
    reported_draws_ = draws_;
    reported_copies_ = copies_;
    reported_packets_ = packets_;
    reported_interrupts_ = interrupts_.load();
  }

  masseffect::native::ShadersNative shaders_;
  std::unique_ptr<masseffect::native::TargetsNative> targets_;
  bool targets_failed_ = false;
  const masseffect::native::ShaderEntry* vs_ = nullptr;
  const masseffect::native::ShaderEntry* ps_ = nullptr;
  std::vector<uint32_t> microcode_, vs_microcode_, ps_microcode_;
  uint64_t gen_vs_ = 0, gen_microcode_ = 0, gen_constants_vs_ = 0, gen_constants_ps_ = 0,
           gen_fetch_ = 0, gen_viewport_ = 0;
  uint32_t swap_width_ = 1280, swap_height_ = 720;
  uint32_t logged_misses_ = 0;
  uint32_t im_load_address_ = 0;
  uint64_t shaders_by_code_ = 0, draws_paired_ = 0, draws_unpaired_ = 0;
  uint64_t native_draw_attempts_ = 0, native_draw_failures_ = 0;
  std::unique_ptr<NativeDrawExtentEstimator> draw_extent_estimator_;
  std::unordered_set<uint64_t> extent_diagnostics_;
  uint32_t stencil_clear_diagnostics_ = 0;
  uint64_t native_copy_attempts_ = 0, native_copy_failures_ = 0;
  uint32_t logged_unpaired_ = 0;
  uint64_t draws_paired_by_address_ = 0, paired_no_vs_ = 0, paired_no_ps_ = 0;
  std::unordered_map<uint32_t, uint64_t> missing_objects_;
  std::unordered_set<uint64_t> dumped_rewritten_;
  std::array<uint64_t, masseffect::native::kGpuCategories> report_gpu_ns_{}, report_gpu_frag_{};
  uint64_t report_gpu_swaps_ = 0;
  std::unordered_set<uint64_t> dumped_vertex_variants_;
  uint64_t draws_indirect_ = 0, draws_replayed_ = 0, draws_predicated_ = 0;
  std::deque<DirectEntry> direct_entries_;
  uint64_t direct_scanned_ = 0;
  std::vector<uint32_t> direct_scratch_, direct_decoded_;
  int32_t direct_check_ = 0;
  std::vector<std::array<uint32_t, direct::kRecordHeader>> direct_kept_;
  size_t direct_kept_live_ = 0, direct_prune_at_ = 0;
  uint64_t direct_restored_ = 0, direct_release_ns_ = 0;
  uint64_t direct_applied_ = 0, direct_replayed_ = 0, direct_released_unreached_ = 0, direct_kept_hits_ = 0,
           direct_kept_total_ = 0, direct_kept_peak_ = 0, direct_lost_ = 0, direct_ring_checked_ = 0,
           direct_ring_differences_ = 0;
  std::unordered_set<uint64_t> indirect_seen_;
  uint64_t indirect_runs_ = 0, indirect_repeats_ = 0, indirect_repeat_words_ = 0;
  uint64_t no_pairing_checks_ = 0, no_pairing_differences_ = 0;
  struct AbHalf {
    uint64_t busy_ns = 0, wait_ns = 0, submit_ns = 0, draws = 0, swaps = 0;
    uint64_t decoder_ns = 0;
  };
  std::array<AbHalf, 2> ab_{};
  int32_t ab_seconds_ = 0, ab_target_ = 1;
  uint64_t ab_busy_ns_ = 0, ab_wait_ns_ = 0, ab_draws_ = 0, ab_submit_ns_ = 0;
  uint64_t submit_ns_ = 0, report_submit_ns_ = 0;
  Clock::time_point ab_switched_{};
  struct WaitStat {
    uint64_t waits = 0, ns = 0, polls = 0, woken = 0, timeouts = 0;
  };
  bool wait_vblank_ = false;
  bool split_ = false;
  bool split_on_ = false;
  bool split_full_ = false;
  std::unique_ptr<::me::native::split::Queue> split_queue_;
  ::me::native::split::DirtyPages<kRegisterCount> dirty_;
  std::vector<uint32_t> exec_regs_;
  std::array<std::atomic<uint64_t>, (kRegisterCount + 63) / 64> split_mmio_{};
  rex::system::object_ref<rex::system::XHostThread> decoder_thread_;
  std::atomic<bool> decoder_done_{true};
  std::function<void()> split_fn_;
  std::atomic<bool> split_fn_done_{false};
  std::mutex split_call_mutex_;
  std::condition_variable split_call_cv_;
  std::atomic<bool> split_call_waiting_{false};
  masseffect::native::RingProgress decoder_progress_;
  std::unordered_map<uint64_t, std::unique_ptr<std::vector<uint32_t>>> split_microcode_;
  uint64_t split_last_key_ = 0;
  const std::vector<uint32_t>* split_last_program_ = nullptr;
  uint64_t split_draws_ = 0, split_items_ = 0, split_pages_ = 0, split_calls_ = 0, split_checks_ = 0;
  uint64_t split_check_differences_ = 0, exec_busy_ns_ = 0, report_exec_busy_ns_ = 0, ab_exec_busy_ns_ = 0;
  uint64_t split_call_wait_ns_ = 0, report_split_call_wait_ns_ = 0, ab_decoder_ns_ = 0;
  uint64_t exec_sample_ = 0x9E3779B97F4A7C15ull;
  uint64_t report_split_[5] = {};
  int32_t ring_core_ = -1;
  bool ring_pinned_ = false;
  int ring_core_last_ = -1;
  uint32_t ring_core_logs_ = 0;
  uint64_t ring_core_switches_ = 0, ring_core_moves_ = 0;
  std::mutex wait_mutex_;
  std::condition_variable wait_cv_;
  std::atomic<uint64_t> wait_wake_{0};
  std::atomic<bool> ring_in_wait_{false};
  std::unordered_map<uint64_t, WaitStat> wait_stats_;
  uint64_t ring_busy_ns_ = 0, ring_wait_ns_ = 0;
  uint64_t report_ring_busy_ns_ = 0, report_ring_wait_ns_ = 0, report_ring_swaps_ = 0, report_ring_draws_ = 0;
  uint32_t packet_address_ = 0;
  uint64_t pm4_packets_ = 0, pm4_words_ = 0, markers_reached_ = 0, record_type3_ops_ = 0;
  bool records_report_ = false;
  std::array<std::array<uint64_t, 130>, 4> pm4_parsed_{}, pm4_parsed_words_{};
  struct PairedPacket {
    uint64_t frame;
    const masseffect::native::ShaderEntry* vs;
    const masseffect::native::ShaderEntry* ps;
  };
  std::unordered_map<uint32_t, PairedPacket> paired_packets_;
  std::deque<DrawRecord> pending_;
  const masseffect::native::ShaderEntry* draw_vs_ = nullptr;
  const masseffect::native::ShaderEntry* draw_ps_ = nullptr;
  uint64_t shaders_by_address_ = 0, miss_vs_addr_ = 0, miss_ps_addr_ = 0, miss_immediate_ = 0;
  uint64_t draws_unidentified_ = 0, shaders_identified_ = 0, shaders_unidentified_ = 0, presented_ = 0;
  uint64_t current_vs_hash_ = 0, current_ps_hash_ = 0;
  uint32_t last_vs_load_address_ = UINT32_MAX, last_ps_load_address_ = UINT32_MAX;
  uint64_t shader_loads_reused_ = 0;
  uint64_t ps_identity_mismatches_ = 0;
  uint64_t vs_identity_mismatches_ = 0;
  uint64_t vs_final_proven_ = 0, vs_final_unproven_ = 0, vs_final_missing_ = 0;
  uint64_t vs_identity_generation_ = 1;
  uint64_t ps_identity_generation_ = 1;
  uint64_t identity_generations_ = 1;
  std::vector<LoadMemo> load_memo_;
  int32_t load_memo_lent_[2] = {-1, -1};
  bool load_memo_failed_ = false;
  int32_t load_memo_checks_ = 4096;
  uint64_t load_memo_hits_ = 0, load_memo_stores_ = 0, load_memo_checked_ = 0, load_memo_report_[2] = {};
  std::unordered_map<const masseffect::native::ShaderEntry*, std::pair<uint64_t, bool>> vs_identity_cache_;
  std::array<IdentityCell, kIdentityCells> vs_cells_{}, ps_cells_{}, fc_cells_{};
  bool identity_flat_ = false, pairing_fast_ = false, raw_microcode_ = false, pm4_fast_ = false;
  uint32_t check_identity_ = 0, check_pairing_ = 0, check_raw_ = 0, check_pm4_ = 0, check_objects_ = 0;
  uint32_t verify_initial_ = 0;
  std::vector<uint32_t> raw_vs_, raw_ps_;
  bool raw_vs_valid_ = false, raw_ps_valid_ = false;
  std::map<std::pair<uint64_t, uint64_t>, uint64_t> missing_draw_pairs_;
  rex::ui::WindowedAppContext* app_context_ = nullptr;
  std::unique_ptr<rex::ui::vulkan::VulkanProvider> provider_;
  std::unique_ptr<rex::ui::Presenter> presenter_;
  rex::runtime::FunctionDispatcher* dispatcher_ = nullptr;
  rex::system::KernelState* kernel_state_ = nullptr;
  rex::memory::Memory* memory_ = nullptr;
  bool mmio_registered_ = false;
  std::atomic<bool> active_{false};
  std::vector<uint32_t> registers_;
  std::array<std::array<uint16_t, 3>, 256> gamma_ramp_ = [] {
    std::array<std::array<uint16_t, 3>, 256> ramp{};
    for (uint32_t i = 0; i < 256; ++i) ramp[i].fill(uint16_t(i * 0x3FF / 0xFF));
    return ramp;
  }();
  uint32_t gamma_component_ = 0;
  uint32_t gamma_mask_ = 0b111;
  uint64_t gamma_version_ = 0, gamma_sent_version_ = 0, gamma_writes_ = 0;
  bool gamma_logged_ = false;
  std::atomic<uint32_t> callback_{0}, callback_data_{0};
  std::atomic<uint32_t> ring_base_{0}, ring_words_{0}, ring_generation_{0};
  std::atomic<uint32_t> write_pointer_{0}, read_writeback_{0};
  uint64_t ring_progress_total_ = 0;
  uint32_t ring_progress_generation_ = 0;
  std::atomic<uint32_t> counter_{0};
  std::mutex ring_mutex_;
  std::atomic<bool> ring_waiting_{false};
  std::condition_variable ring_cv_;
  rex::system::object_ref<rex::system::XHostThread> ring_thread_, vblank_thread_;
  uint64_t bin_mask_ = ~0ull, bin_select_ = ~0ull;

  struct TilesOnce {
    bool key = false, failed = false;
    int pass = 0;
    uint64_t select = 0;
    uint64_t select_next = 0;
    bool select_next_known = false;
    bool decided = false;
    bool wide = false;
    bool skip = false;
    bool ready = false;
    bool clean_end = false;
    bool spare_cleared = false;
    bool other_valid = false;
    uint64_t other_mask = 0;
    uint32_t other_window[3] = {};
    uint32_t other_seen = 0;
    uint32_t tile_offset = 0;
    bool tile_offset_known = false;
    int32_t spare_top = 0, spare_bottom = 0;
    bool packet_predicated = false;
    int first_context = 0;
    bool quiet = false;
    bool second_pending = false;
    uint32_t second_window[3] = {};
    uint32_t other_dest = 0;
    int other_context = 0;
    bool draw_predicated = false;
    bool draw_other = false;
    std::vector<std::array<uint64_t, 11>> drawn;
    size_t compared = 0;
    std::vector<uint32_t> resolved;
    size_t resolves_compared = 0;
    size_t other_resolves = 0;
    uint32_t back_streak = 0;
    uint64_t scenes_once = 0, scenes_twice = 0, draws_both = 0, draws_other = 0, draws_dropped = 0, backs = 0;
    const char* last_back = "";
  } tiles_;

  void TilesWindowWritten(uint32_t which, uint32_t value) {
    TilesOnce& t = tiles_;
    if (t.quiet || t.other_context || t.first_context) return;
    if (t.packet_predicated && t.select_next_known && !(bin_mask_ & t.select_next)) return;
    t.other_window[which] = value;
    t.other_seen |= 1u << which;
    t.other_valid = (t.other_seen & 7) == 7;
  }
  void TilesSetWindowQuietly(const uint32_t window[3]) {
    namespace g = rex::graphics;
    tiles_.quiet = true;
    WriteRegister(g::XE_GPU_REG_PA_SC_WINDOW_OFFSET, window[0]);
    WriteRegister(g::XE_GPU_REG_PA_SC_WINDOW_SCISSOR_TL, window[1]);
    WriteRegister(g::XE_GPU_REG_PA_SC_WINDOW_SCISSOR_BR, window[2]);
    tiles_.quiet = false;
  }

  bool TilesDrawWrites() const {
    namespace g = rex::graphics;
    const uint32_t mode = Register(kRegRbModeControl) & 0x7;
    if (mode != uint32_t(xenos::EdramMode::kColorDepth) && mode != 5) return false;
    const uint32_t dc = Register(g::XE_GPU_REG_RB_DEPTHCONTROL);
    if ((dc & 0x1) || (dc & 0x6) == 0x6) return true;
    if (mode != uint32_t(xenos::EdramMode::kColorDepth) || !draw_ps_) return false;
    const uint32_t mask = Register(g::XE_GPU_REG_RB_COLOR_MASK);
    for (uint32_t i = 0; i < 4; ++i)
      if (((mask >> (i * 4)) & 0xF) && (draw_ps_->outputs & (1u << i))) return true;
    return false;
  }

  void TilesBack(const char* reason) {
    TilesOnce& t = tiles_;
    if (!t.wide) return;
    t.wide = false;
    t.ready = false;
    t.last_back = reason;
    if (++t.backs <= 12)
      REXLOG_INFO("[native] tiles once: this scene goes back to one pass per tile at draw {} (swap {}, bin select "
                  "{:X}, mask {:X}, the second tile's mask {:X}): {}", draws_, swaps_, bin_select_, bin_mask_,
                  t.other_mask, reason);
  }

  void TilesFail(const std::string& what) {
    TilesOnce& t = tiles_;
    if (t.failed) return;
    t.failed = true;
    t.wide = t.skip = false;
    ::me::native::VerifyDifference();
    REXLOG_ERROR("[native] DIFFERENCE: tiles once (banjo_gpu_tiles_once): {} (swap {}, draw {}). Off for the rest of "
                 "the session; this frame's lower tile may be wrong", what, swaps_, draws_);
  }

  using TilesDraw = std::array<uint64_t, 11>;
  TilesDraw TilesSignature(uint32_t offset, uint32_t tl, uint32_t br) const {
    namespace g = rex::graphics;
    return {Register(kRegVgtDrawInitiator), offset, tl, br,
            draw_vs_ ? uint64_t(draw_vs_->number) : ~0ull, draw_ps_ ? uint64_t(draw_ps_->number) : ~0ull,
            ((Register(kRegVgtDrawInitiator) >> 6) & 0x3) == uint32_t(xenos::SourceSelect::kDMA)
                ? (uint64_t(Register(kRegVgtDmaBase)) << 32) | Register(kRegVgtDmaSize) : 0ull,
            (uint64_t(Register(kRegRbModeControl)) << 32) | Register(g::XE_GPU_REG_RB_SURFACE_INFO),
            (uint64_t(Register(g::XE_GPU_REG_RB_COLOR_INFO)) << 32) | Register(g::XE_GPU_REG_RB_DEPTH_INFO),
            (uint64_t(Register(g::XE_GPU_REG_RB_COLOR_MASK)) << 32) | Register(g::XE_GPU_REG_RB_DEPTHCONTROL),
            (uint64_t(Register(g::XE_GPU_REG_VGT_INDX_OFFSET)) << 32) | Register(g::XE_GPU_REG_PA_SU_SC_MODE_CNTL)};
  }

  void TilesDecide() {
    namespace g = rex::graphics;
    TilesOnce& t = tiles_;
    if (t.decided) return;
    t.decided = true;
    t.wide = t.ready && t.select_next_known && t.other_valid && ::me::native::AbOn(9) && targets_ &&
             t.spare_bottom > 0;
    if (t.wide) {
      bool check = false;
      SplitOrRun([&] {
        check = targets_->TilesOnceCheck(Register(g::XE_GPU_REG_RB_SURFACE_INFO),
                                         Register(g::XE_GPU_REG_RB_COLOR_INFO), Register(g::XE_GPU_REG_RB_DEPTH_INFO),
                                         uint32_t(t.spare_bottom));
      });
      t.wide = check;
    }
  }

  void TilesSelectChanged() {
    TilesOnce& t = tiles_;
    if (!t.key || t.failed || t.other_context) return;
    if (uint32_t(bin_select_) == 0xFFFFFFFFu) {
      if (t.pass == 2) {
        if (t.skip && (t.compared != t.drawn.size() || t.resolves_compared != t.resolved.size()))
          TilesFail(fmt::format("the second pass ended after {} of the {} draws and {} of the {} resolves the first "
                                "pass made for it", t.compared, t.drawn.size(), t.resolves_compared,
                                t.resolved.size()));
        if (t.skip) {
          ++t.scenes_once;
          t.back_streak = 0;
        } else {
          ++t.scenes_twice;
          if (t.last_back[0] && ++t.back_streak == 32) {
            t.failed = true;
            REXLOG_INFO("[native] tiles once (banjo_gpu_tiles_once): 32 scenes in a row went back to one pass per "
                        "tile ({}): off for the rest of the session", t.last_back);
          }
        }
      }
      TilesPassTime(0);
      t.pass = 0;
      t.wide = t.skip = false;
      return;
    }
    if (t.pass == 0) {
      TilesPassTime(1);
      t.pass = 1;
      t.select = bin_select_;
      t.decided = t.wide = t.skip = t.clean_end = t.spare_cleared = t.other_valid = false;
      t.other_mask = 0;
      t.other_seen = t.other_dest = 0;
      t.tile_offset_known = false;
      t.first_context = 0;
      t.second_pending = false;
      t.drawn.clear();
      t.resolved.clear();
      t.compared = t.resolves_compared = t.other_resolves = 0;
      t.last_back = "";
      return;
    }
    if (bin_select_ == t.select) return;
    if (t.pass == 1) {
      if (t.wide && !t.clean_end) TilesBack("the first pass did not end with the resolve that clears its targets");
      if (t.wide && bin_select_ != t.select_next) TilesBack("the second pass selects other bins than last scene's");
      t.skip = t.wide;
      t.wide = false;
      t.ready = t.clean_end && t.spare_cleared;
      t.select_next = bin_select_;
      t.select_next_known = true;
    } else if (t.skip) {
      TilesFail("a third tile pass");
    }
    TilesPassTime(2);
    t.pass = 2;
    t.select = bin_select_;
  }
  void TilesPassTime(int pass_now) {
    const auto now = Clock::now();
    if (tiles_time_pass_ == 1 || tiles_time_pass_ == 2)
      tiles_ns_[tiles_time_pass_ - 1] +=
          uint64_t(std::chrono::duration_cast<std::chrono::nanoseconds>(now - tiles_time_mark_).count());
    tiles_time_pass_ = pass_now;
    tiles_time_mark_ = now;
  }
  int tiles_time_pass_ = 0;
  Clock::time_point tiles_time_mark_{};
  std::array<uint64_t, 2> tiles_ns_{};

  bool TilesOtherPacket(Reader data, uint32_t opcode, uint32_t words, int depth) {
    TilesOnce& t = tiles_;
    if (!(bin_mask_ & ~t.select)) return false;
    if (opcode == xenos::PM4_SET_CONSTANT) {
      const uint32_t type_index = words >= 1 ? data.Read() : 0;
      const uint32_t first = 0x2000 + (type_index & 0x7FF);
      bool known = words >= 2 && ((type_index >> 16) & 0xFF) == 4;
      for (uint32_t i = 0; known && i + 1 < words; ++i)
        known = (first + i >= 0x2080 && first + i <= 0x2082) || first + i == 0x2319;
      if (!known) {
        if (t.wide && t.backs < 12)
          REXLOG_INFO("[native] tiles once: SET_CONSTANT under mask {:X}: {} words, first {:08X}", bin_mask_, words,
                      type_index);
        TilesBack("state set for the second tile alone that is not its window or its resolve destination");
        t.ready = false;
        return false;
      }
      if (t.other_mask && bin_mask_ != t.other_mask) {
        TilesBack("more than one other tile");
        t.ready = false;
      }
      t.other_mask = bin_mask_;
      for (uint32_t i = 0; i + 1 < words; ++i) {
        const uint32_t value = data.Read();
        if (first + i == 0x2319) {
          t.other_dest = value;
          continue;
        }
        const uint32_t which = first + i - 0x2080;
        if (which == 0) {
          if (t.tile_offset_known && value != t.tile_offset) {
            TilesBack("the second tile's window offset changes");
            t.ready = false;
          }
          t.tile_offset = value;
          t.tile_offset_known = true;
        }
        t.other_window[which] = value;
        t.other_seen |= 1u << which;
      }
      t.other_valid = (t.other_seen & 7) == 7;
      return false;
    }
    if (opcode == xenos::PM4_DRAW_INDX || opcode == xenos::PM4_DRAW_INDX_2) return false;
    if (opcode == xenos::PM4_INDIRECT_BUFFER || opcode == xenos::PM4_INDIRECT_BUFFER_PFD) {
      if (words < 2) return false;
      TilesDecide();
      if (!t.wide) return false;
      if (!t.other_valid || !(bin_mask_ & t.other_mask) || depth >= kMaxIndirectDepth) {
        TilesBack("a buffer under a mask that is not the second tile's");
        return false;
      }
      namespace g = rex::graphics;
      const uint32_t address = data.Read() & 0x1FFFFFFF;
      const uint32_t length = data.Read() & 0xFFFFF;
      const uint64_t select = bin_select_, mask = bin_mask_;
      const uint32_t window[3] = {Register(g::XE_GPU_REG_PA_SC_WINDOW_OFFSET),
                                  Register(g::XE_GPU_REG_PA_SC_WINDOW_SCISSOR_TL),
                                  Register(g::XE_GPU_REG_PA_SC_WINDOW_SCISSOR_BR)};
      masseffect::native::NoteCommandBufferPages(address, length * 4);
      bin_select_ = t.select_next;
      TilesSetWindowQuietly(t.other_window);
      ++t.other_context;
      Reader r;
      r.base = memory_->TranslatePhysical(address);
      r.physical = address;
      r.end = length;
      while (r.Pending()) {
        if (!Packet(r, depth + 1)) break;
      }
      --t.other_context;
      bin_select_ = select;
      bin_mask_ = mask;
      t.other_window[0] = Register(g::XE_GPU_REG_PA_SC_WINDOW_OFFSET);
      t.other_window[1] = Register(g::XE_GPU_REG_PA_SC_WINDOW_SCISSOR_TL);
      t.other_window[2] = Register(g::XE_GPU_REG_PA_SC_WINDOW_SCISSOR_BR);
      TilesSetWindowQuietly(window);
      return true;
    }
    if (bin_mask_ & t.other_mask) {
      TilesBack("a packet for the second tile alone that is not its window, a draw or a buffer");
      t.ready = false;
    }
    return false;
  }

  void TilesOtherDraw(Reader data, uint32_t initiator, uint32_t words_left) {
    TilesOnce& t = tiles_;
    if (!(bin_mask_ & ~t.select)) return;
    if ((Register(kRegRbModeControl) & 0x7) == uint32_t(xenos::EdramMode::kCopy)) {
      if (t.wide && ++t.other_resolves > t.resolved.size())
        TilesBack("a resolve for the second tile with no resolve of the first before it");
      return;
    }
    if (!TilesDrawWrites()) return;
    TilesDecide();
    if (!t.wide) return;
    if (!t.other_valid || !(bin_mask_ & t.other_mask)) {
      TilesBack("a draw under a mask that is not the second tile's");
      return;
    }
    const uint32_t saved[2] = {registers_[kRegVgtDmaBase], registers_[kRegVgtDmaSize]};
    if (((initiator >> 6) & 0x3) == uint32_t(xenos::SourceSelect::kDMA) && words_left >= 2) {
      registers_[kRegVgtDmaBase] = data.Read();
      registers_[kRegVgtDmaSize] = data.Read();
      if (t_decoder) {
        dirty_.Mark(kRegVgtDmaBase);
        dirty_.Mark(kRegVgtDmaSize);
      }
    }
    if (draw_vs_ && (draw_ps_ || (Register(kRegRbModeControl) & 0x7) == 5)) {
      t.draw_other = true;
      Draw();
      t.draw_other = false;
    }
    registers_[kRegVgtDmaBase] = saved[0];
    registers_[kRegVgtDmaSize] = saved[1];
    if (t_decoder) {
      dirty_.Mark(kRegVgtDmaBase);
      dirty_.Mark(kRegVgtDmaSize);
    }
  }

  bool TilesPrepareDraw(masseffect::native::SubmissionDraw& request) {
    namespace g = rex::graphics;
    TilesOnce& t = tiles_;
    const bool writes = TilesDrawWrites();
    const uint32_t offset = Register(g::XE_GPU_REG_PA_SC_WINDOW_OFFSET);
    const uint32_t tl = Register(g::XE_GPU_REG_PA_SC_WINDOW_SCISSOR_TL);
    const uint32_t br = Register(g::XE_GPU_REG_PA_SC_WINDOW_SCISSOR_BR);
    const auto empty = [](uint32_t a, uint32_t b) {
      return (b & 0x3FFF) <= (a & 0x3FFF) || ((b >> 16) & 0x3FFF) <= ((a >> 16) & 0x3FFF);
    };
    const auto offset_x = [](uint32_t o) { return int32_t((o & 0x7FFF) << 17) >> 17; };
    const auto offset_y = [](uint32_t o) { return int32_t(((o >> 16) & 0x7FFF) << 17) >> 17; };
    const auto row = [](uint32_t word) { return int32_t((word >> 16) & 0x3FFF); };
    const auto with_row = [](uint32_t word, int32_t y) { return (word & 0x8000FFFFu) | (uint32_t(y) << 16); };
    if (t.pass == 1) {
      const int32_t split = t.tile_offset_known && offset_x(t.tile_offset) == 0 ? -offset_y(t.tile_offset) : -1;
      const bool follows = (Register(g::XE_GPU_REG_PA_SU_SC_MODE_CNTL) >> 16) & 0x1;
      const auto second_window = [&](uint32_t offset2, uint32_t tl2, uint32_t br2, uint32_t out[3], const char*& why) {
        why = nullptr;
        if (empty(tl2, br2)) return 1;
        if (split <= 0 || t.spare_top != split || t.spare_bottom <= split)
          why = "the second tile's window offset is not a move up of its rows by the first tile's height";
        else if ((tl2 >> 31) || !follows)
          why = "a second-tile draw whose scissor or viewport ignores the window offset";
        else if (offset_x(offset2) != 0 || offset_y(offset2) + split < 0)
          why = "a second-tile draw with a window offset outside its surface";
        if (why) return 2;
        const int32_t first_row = std::max(row(tl2) + offset_y(offset2), 0);
        const int32_t last_row = std::min(row(br2) + offset_y(offset2), t.spare_bottom - split);
        if (last_row <= first_row) return 1;
        out[0] = (uint32_t(offset_y(offset2) + split) & 0x7FFF) << 16;
        out[1] = with_row(tl2, first_row - offset_y(offset2));
        out[2] = with_row(br2, last_row - offset_y(offset2));
        return 0;
      };
      if (t.other_context || t.draw_other) {
        if (writes) TilesDecide();
        if (!writes || !t.wide) return false;
        t.clean_end = false;
        const uint32_t offset2 = t.other_context ? offset : t.other_window[0];
        const uint32_t tl2 = t.other_context ? tl : t.other_window[1];
        const uint32_t br2 = t.other_context ? br : t.other_window[2];
        t.drawn.push_back(TilesSignature(offset2, tl2, br2));
        const char* why = nullptr;
        const int result = second_window(offset2, tl2, br2, request.tiles_window, why);
        if (result == 2) {
          t.drawn.pop_back();
          TilesBack(why);
        }
        if (result != 0) return false;
        request.tiles_once = 2;
        ++t.draws_other;
        return true;
      }
      if (!writes) return true;
      t.clean_end = false;
      TilesDecide();
      if (!t.wide) return true;
      const int32_t down1 = (tl >> 31) ? 0 : offset_y(offset);
      if (split > 0 && row(br) + down1 > split) {
        request.tiles_once = 4;
        request.tiles_window[0] = offset;
        request.tiles_window[1] = tl;
        request.tiles_window[2] = with_row(br, std::max(split - down1, 0));
      }
      const bool both = !t.first_context && (!t.draw_predicated || (bin_mask_ & t.select_next) != 0);
      if (!both) return true;
      if (!t.other_valid) {
        TilesBack("a draw for both tiles before the second tile's window is set");
        return true;
      }
      const uint32_t offset2 = t.other_window[0], tl2 = t.other_window[1], br2 = t.other_window[2];
      t.drawn.push_back(TilesSignature(offset2, tl2, br2));
      const char* why = nullptr;
      const int result = second_window(offset2, tl2, br2, t.second_window, why);
      if (result == 2) {
        t.drawn.pop_back();
        TilesBack(why);
      }
      if (result != 0) return true;
      if (offset2 == t.tile_offset && !(offset & 0x7FFF7FFFu) && !(tl >> 31) && !empty(tl, br) &&
          (tl & 0x3FFF) == (tl2 & 0x3FFF) && (br & 0x3FFF) == (br2 & 0x3FFF) && row(br) == split &&
          row(t.second_window[1]) == split) {
        request.tiles_once = 1;
        request.tiles_window[0] = offset;
        request.tiles_window[1] = tl;
        request.tiles_window[2] = with_row(br, row(t.second_window[2]));
        ++t.draws_both;
        return true;
      }
      t.second_pending = true;
      return true;
    }
    if (t.pass == 2 && t.skip && writes) {
      if (t.compared >= t.drawn.size()) {
        TilesFail("the second pass has a draw the first pass did not make for it");
        return true;
      }
      const TilesDraw now = TilesSignature(offset, tl, br);
      if (t.drawn[t.compared] != now) {
        static const char* const kFields[11] = {"initiator", "window offset", "scissor tl", "scissor br", "VS", "PS",
                                                "index buffer", "mode / surface", "color / depth info",
                                                "color mask / depth control", "index offset / raster mode"};
        std::string differing;
        for (size_t i = 0; i < now.size(); ++i)
          if (t.drawn[t.compared][i] != now[i])
            differing += fmt::format(" {}: {:X} then, {:X} now;", kFields[i], t.drawn[t.compared][i], now[i]);
        TilesFail(fmt::format("draw {} of the second pass is not the one the first pass made for it ({})", t.compared,
                              differing));
        return true;
      }
      ++t.compared;
      ++t.draws_dropped;
      return false;
    }
    return true;
  }
  uint64_t packets_ = 0, draws_ = 0, copies_ = 0, swaps_ = 0, waits_timed_out_ = 0;
  uint64_t opcodes_[128] = {};
  uint64_t opcode_words_[128] = {}, type0_packets_ = 0, type0_words_ = 0, type0_single_ = 0;
  std::atomic<uint64_t> interrupts_{0};
  uint64_t reported_swaps_ = 0, reported_draws_ = 0, reported_copies_ = 0, reported_packets_ = 0,
           reported_interrupts_ = 0;
  Clock::time_point start_, last_report_;
  int trace_phase_ = 0;
  struct TraceIb {
    uint32_t address = 0, length = 0;
    uint64_t hash = 0;
    uint64_t draws = 0, copies = 0;
    uint32_t predicated = 0, state_words = 0, constant_words = 0;
    std::string notable;
  };
  std::vector<TraceIb> trace_ibs_;
  bool trace_pm4_ = false;

  static const char* TraceRegisterName(uint32_t index) {
    namespace g = rex::graphics;
    switch (index) {
      case g::XE_GPU_REG_PA_SC_WINDOW_OFFSET: return "window_offset";
      case g::XE_GPU_REG_PA_SC_WINDOW_SCISSOR_TL: return "scissor_tl";
      case g::XE_GPU_REG_PA_SC_WINDOW_SCISSOR_BR: return "scissor_br";
      case g::XE_GPU_REG_PA_SC_SCREEN_SCISSOR_TL: return "screen_tl";
      case g::XE_GPU_REG_PA_SC_SCREEN_SCISSOR_BR: return "screen_br";
      case g::XE_GPU_REG_RB_SURFACE_INFO: return "surface";
      case g::XE_GPU_REG_RB_COLOR_INFO: return "color0";
      case g::XE_GPU_REG_RB_DEPTH_INFO: return "depth";
      case g::XE_GPU_REG_RB_COPY_CONTROL: return "copy_control";
      case g::XE_GPU_REG_RB_COPY_DEST_BASE: return "copy_dest";
      case g::XE_GPU_REG_RB_COPY_DEST_PITCH: return "copy_pitch";
      case g::XE_GPU_REG_PA_CL_VPORT_YSCALE: return "vp_yscale";
      case g::XE_GPU_REG_PA_CL_VPORT_YOFFSET: return "vp_yoffset";
      default: return index == kRegRbModeControl ? "mode" : nullptr;
    }
  }
  void TraceNote(int depth, const std::string& text) {
    if (depth > 0 && !trace_ibs_.empty()) {
      if (trace_ibs_.back().notable.size() < 2400) trace_ibs_.back().notable += text;
    } else {
      REXLOG_INFO("[trace] ring:{}", text);
    }
  }
  void TracePacket(uint32_t packet, Reader data, uint32_t count, int depth) {
    TraceIb* const ib = depth > 0 && !trace_ibs_.empty() ? &trace_ibs_.back() : nullptr;
    const auto write = [&](uint32_t index, uint32_t value) {
      if (const char* name = TraceRegisterName(index)) TraceNote(depth, fmt::format(" {}={:08X}", name, value));
    };
    switch (packet >> 30) {
      case 0: {
        const uint32_t index = packet & 0x7FFF;
        const bool single = (packet >> 15) & 0x1;
        if (ib) (index >= 0x4000 ? ib->constant_words : ib->state_words) += count;
        if (index < 0x4000)
          for (uint32_t i = 0; i < count; ++i) write(single ? index : index + i, data.Read());
        break;
      }
      case 1: {
        if (ib) ib->state_words += 2;
        const uint32_t v1 = data.Read(), v2 = data.Read();
        write(packet & 0x7FF, v1);
        write((packet >> 11) & 0x7FF, v2);
        break;
      }
      case 3: {
        const uint32_t opcode = (packet >> 8) & 0x7F;
        const bool predicated_out = (packet & 0x1) && !(bin_select_ & bin_mask_);
        if (opcode == xenos::PM4_DRAW_INDX || opcode == xenos::PM4_DRAW_INDX_2) {
          if (predicated_out && ib) ++ib->predicated;
          if (depth == 0) TraceNote(0, predicated_out ? " draw (predicated out)" : " draw");
          if ((packet & 0x1) && (predicated_out || uint32_t(bin_mask_) != 0xFFFFFFFFu) && depth > 0)
            TraceNote(depth, fmt::format(" [draw mask {:08X}{} mode {} colormask {:X} dc {:X}]", uint32_t(bin_mask_),
                                         predicated_out ? " OUT" : "", Register(kRegRbModeControl) & 7,
                                         Register(rex::graphics::XE_GPU_REG_RB_COLOR_MASK) & 0xFFFF,
                                         Register(rex::graphics::XE_GPU_REG_RB_DEPTHCONTROL) & 0x7));
          break;
        }
        if ((opcode == xenos::PM4_INDIRECT_BUFFER || opcode == xenos::PM4_INDIRECT_BUFFER_PFD) && (packet & 0x1) &&
            uint32_t(bin_mask_) != 0xFFFFFFFFu && count >= 2) {
          Reader peek = data;
          const uint32_t address = peek.Read() & 0x1FFFFFFF, length = peek.Read() & 0xFFFFF;
          TraceNote(depth, fmt::format(" [buffer {:08X} len {} under mask {:08X}{}]", address, length,
                                       uint32_t(bin_mask_), predicated_out ? " OUT" : ""));
        }
        if (opcode == xenos::PM4_INDIRECT_BUFFER || opcode == xenos::PM4_INDIRECT_BUFFER_PFD ||
            opcode == xenos::PM4_NOP) break;
        if (opcode == xenos::PM4_SET_CONSTANT || opcode == xenos::PM4_SET_CONSTANT2 ||
            opcode == xenos::PM4_SET_SHADER_CONSTANTS) {
          if (count < 1) break;
          const uint32_t first = data.Read();
          const uint32_t base = opcode == xenos::PM4_SET_CONSTANT ? ConstantBase((first >> 16) & 0xFF) : 0u;
          if (base == UINT32_MAX) break;
          const uint32_t index = base + (opcode == xenos::PM4_SET_CONSTANT ? (first & 0x7FF) : (first & 0xFFFF));
          if ((packet & 0x1) && uint32_t(bin_mask_) != 0xFFFFFFFFu) {
            std::string values;
            Reader peek = data;
            for (uint32_t i = 1; i < count && i <= 4; ++i) values += fmt::format(" {:08X}", peek.Read());
            TraceNote(depth, fmt::format(" [mask {:08X}{}: reg {:04X} x{}{}]", uint32_t(bin_mask_),
                                         predicated_out ? " OUT" : "", index, count - 1, values));
          }
          if (predicated_out) break;
          if (ib) (index >= 0x4000 ? ib->constant_words : ib->state_words) += count - 1;
          if (index < 0x4000)
            for (uint32_t i = 1; i < count; ++i) write(index + i - 1, data.Read());
          break;
        }
        if (opcode == xenos::PM4_LOAD_ALU_CONSTANT || opcode == xenos::PM4_IM_LOAD ||
            opcode == xenos::PM4_IM_LOAD_IMMEDIATE) {
          if (ib) ib->constant_words += count;
          break;
        }
        std::string words;
        for (uint32_t i = 0; i < count && i < 3; ++i) words += fmt::format(" {:08X}", data.Read());
        TraceNote(depth, fmt::format(" op{:02X}{}({}{})", opcode, predicated_out ? "/out" : "", count, words));
        break;
      }
      default: break;
    }
  }
  bool renderdoc_triggered_ = false;
  bool renderdoc_capturing_ = false;
  int trace_result_ = -1;
  uint64_t trace_draws_ = 0, trace_quiet_draws_ = 0;
  uint32_t trace_target_[4] = {~0u, ~0u, ~0u, ~0u};
  std::unordered_set<uint32_t> resolve_destinations_;
};

}

bool HasEntry(uint32_t object) {
  std::lock_guard<std::mutex> lock(g_by_address_mutex);
  return g_entry_of_object.count(object) != 0;
}

static const uint8_t* GuestPhysicalView(const uint8_t* base, uint32_t address) {
#if defined(_WIN32)
  return rex::system::kernel_state()->memory()->TranslateVirtual(address);
#else
  return base + address;
#endif
}

[[gnu::noinline]] static uint32_t& FinishedThreadSlot(uint32_t object) {
  thread_local std::array<uint32_t, 512> finished_cache{};
  return finished_cache[(object >> 4) & 511];
}

void NoteShaderObject(const uint8_t* base, uint32_t object, bool vertex) {
  const masseffect::native::ShadersNative* library = g_library.load(std::memory_order_acquire);
  if (!library || object < 0x40000000 || object >= 0x7F000000) return;
  auto load32 = [base](uint32_t a) { return rex::memory::load_and_swap<uint32_t>(base + a); };
  if ((load32(object) & 0xFF) != (vertex ? 6u : 7u)) return;
  static const bool fast =
      banjo::EnhancementActive(banjo::EnhancementGroup::kCpu, REXCVAR_GET(banjo_note_shader_fast));
  static std::array<std::atomic<uint32_t>, 4096> finished_shared{};
  std::atomic<uint32_t>* const finished_slot = fast ? &finished_shared[(object * 0x9E3779B1u) >> 20] : nullptr;
  uint32_t local_unused = 0;
  uint32_t& finished_local = fast ? local_unused : FinishedThreadSlot(object);
  if (fast ? finished_slot->load(std::memory_order_relaxed) == object : finished_local == object) return;
  struct Finished {
    std::atomic<uint32_t>* slot;
    uint32_t& local;
    Finished& operator=(uint32_t v) {
      if (slot) slot->store(v, std::memory_order_relaxed);
      else local = v;
      return *this;
    }
  } finished{finished_slot, finished_local};
  {
    std::lock_guard<std::mutex> lock(g_by_address_mutex);
    if (!g_objects_seen.insert(object).second) {
      auto it = g_entry_of_object.find(object);
      if (it != g_entry_of_object.end() && g_code_mapped.count(object)) finished = object;
      if (it == g_entry_of_object.end()) finished = object;
      if (it == g_entry_of_object.end() || g_code_mapped.count(object)) return;
      const uint32_t mc = load32(object + (vertex ? 0x20 : 0x18));
      const uint32_t header = object + (vertex ? 0x368 : 0x28);
      const uint32_t sh = header + load32(header + 24);
      const uint32_t mc_offset = load32(sh), mc_bytes = load32(sh + 4);
      if (mc < 0xA0000000u || !mc_bytes || mc_bytes > 0x40000) return;
      const uint64_t h = CodeHash(GuestPhysicalView(base, mc) + mc_offset, mc_bytes / 4);
      auto [slot, inserted] = g_by_code.emplace(h, it->second);
      if (!inserted && slot->second != it->second) ++g_code_conflicts;
      g_code_mapped.insert(object);
      finished = object;
      return;
    }
  }
  const uint32_t header = object + (vertex ? 0x368 : 0x28);
  const uint32_t virtual_size = load32(header + 4);
  const uint32_t physical_size = load32(header + 8);
  const uint32_t microcode = load32(object + (vertex ? 0x20 : 0x18));
  if ((load32(header) & 0xFFFFFF00u) != 0x102A1100u || virtual_size < 28 || virtual_size > 0x40000 ||
      !physical_size || physical_size > 0x40000 || microcode < 0xA0000000u) {
    return;
  }
  std::vector<uint8_t> container(virtual_size + physical_size);
  std::memcpy(container.data(), base + header, virtual_size);
  std::memcpy(container.data() + virtual_size, GuestPhysicalView(base, microcode), physical_size);
  const masseffect::native::ShaderEntry* entry = library->IdentifyContainer(container);
  if (!entry && vertex) {
    std::lock_guard<std::mutex> lock(g_by_address_mutex);
    if (!g_vs_by_virtual_built) BuildVirtualIndex(library);
    auto it = g_vs_by_virtual.find(XXH3_64bits(container.data(), virtual_size));
    if (it != g_vs_by_virtual.end()) entry = it->second;
  }
  if (!entry) {
    const uint32_t shader_header = virtual_size >= 28 ? load32(header + 24) : 0;
    const uint32_t physical_offset =
        shader_header + 8 <= virtual_size ? load32(header + shader_header) : 0;
    const uint32_t shader_bytes =
        shader_header + 8 <= virtual_size ? load32(header + shader_header + 4) : 0;
    if (shader_bytes && !(shader_bytes & 3) &&
        uint64_t(physical_offset) + shader_bytes <= physical_size) {
      const uint64_t code = CodeHash(container.data() + virtual_size + physical_offset,
                                     shader_bytes / 4) ^ (vertex ? 1ull : 0ull);
      if (auto it = g_library_by_code.find(code); it != g_library_by_code.end()) {
        entry = it->second;
        REXLOG_INFO("[native] shader object {:08X} matched register-linked {} n{} by microcode",
                    object, vertex ? "VS" : "PS", entry->number);
      }
    }
  }
  if (!entry) {
    const uint32_t shader_header = virtual_size >= 28 ? load32(header + 24) : 0;
    const uint32_t physical_offset = shader_header + 8 <= virtual_size ? load32(header + shader_header) : 0;
    const uint32_t shader_bytes = shader_header + 8 <= virtual_size ? load32(header + shader_header + 4) : 0;
    REXLOG_INFO("[native] shader object {:08X} not in the library: {}_{:016x}; mc {:08X}, "
                "virtual {} physical {}, shader header +{:X}, code +{:X}/{} -> ring {:08X}",
                object, vertex ? "vs" : "ps", XXH3_64bits(container.data(), container.size()),
                microcode, virtual_size, physical_size, shader_header, physical_offset, shader_bytes,
                (microcode & 0x1FFFFFFFu) + physical_offset);
    if (const char* folder = std::getenv("MASSEFFECT_SHADER_MISSING"); folder && *folder) {
      std::error_code ec;
      std::filesystem::create_directories(folder, ec);
      const uint64_t h = XXH3_64bits(container.data(), container.size());
      const auto path = std::filesystem::path(folder) /
                        fmt::format("{}_{:016x}.bin", vertex ? "vs" : "ps", h);
      if (std::FILE* f = std::fopen(path.string().c_str(), "wb")) {
        std::fwrite(container.data(), 1, container.size(), f);
        std::fclose(f);
      }
    }
    return;
  }
  const uint32_t shader_header = rex::memory::load_and_swap<uint32_t>(container.data() + 24);
  const uint32_t physical_offset =
      shader_header + 4 <= virtual_size
          ? rex::memory::load_and_swap<uint32_t>(container.data() + shader_header)
          : 0;
  const uint32_t mc_bytes = shader_header + 8 <= virtual_size
                                ? rex::memory::load_and_swap<uint32_t>(container.data() + shader_header + 4)
                                : 0;
  std::lock_guard<std::mutex> lock(g_by_address_mutex);
  g_by_address[(microcode & 0x1FFFFFFFu) + physical_offset] = entry;
  g_entry_of_object[object] = entry;
  PublishObject(object, entry);
  if (!vertex) {
    if (mc_bytes && virtual_size + physical_offset + mc_bytes <= container.size()) {
      const uint64_t h = CodeHash(container.data() + virtual_size + physical_offset, mc_bytes / 4);
      auto [slot, inserted] = g_by_code.emplace(h, entry);
      if (!inserted && slot->second != entry) ++g_code_conflicts;
      g_code_mapped.insert(object);
    }
  }
}

void NoteDrawCall(const uint8_t* base, uint32_t type, uint32_t r5, uint32_t r6, uint32_t r7) {
  if (!g_native_active.load(std::memory_order_acquire)) return;
  if (g_no_pairing && !g_no_pairing_check) {
    g_draw_records.fetch_add(1, std::memory_order_relaxed);
    return;
  }
  constexpr uint32_t kDevice = 0x4004B000;
  const uint32_t vs = rex::memory::load_and_swap<uint32_t>(base + kDevice + 12416);
  const uint32_t ps = rex::memory::load_and_swap<uint32_t>(base + kDevice + 12412);
  if (g_no_pairing_check) {
    auto fresh = [base](uint32_t object, bool vertex) {
      if (object < 0x40000000 || object >= 0x7F000000) return false;
      if ((rex::memory::load_and_swap<uint32_t>(base + object) & 0xFF) != (vertex ? 6u : 7u)) return false;
      std::lock_guard<std::mutex> lock(g_by_address_mutex);
      return g_objects_seen.count(object) == 0;
    };
    if (fresh(vs, true) || fresh(ps, false)) {
      ::me::native::VerifyDifference();
      static std::atomic<int> logged{0};
      if (logged.fetch_add(1) < 8)
        REXLOG_ERROR("[native] DIFFERENCE: NoteDrawCall would note a shader object first (VS {:08X} PS {:08X})", vs, ps);
    }
  }
  NoteShaderObject(base, vs, true);
  NoteShaderObject(base, ps, false);
  g_draw_records.fetch_add(1, std::memory_order_relaxed);
  const uint32_t start = rex::memory::load_and_swap<uint32_t>(base + kDevice + 48) & 0x1FFFFFFFu;
  DrawRecord record{type, r5, r6, r7, vs, ps, start};
  if (RecordTable()) {
    PushRecord(std::move(record), start);
    return;
  }
  std::lock_guard<std::mutex> lock(g_draw_mutex);
  g_draw_by_address[start] = std::move(record);
  if (g_draw_by_address.size() > 65536) g_draw_by_address.erase(g_draw_by_address.begin());
}

namespace {
std::atomic<uint32_t> g_known_devices[8] = {};
struct alignas(64) DeviceCalls {
  std::atomic<uint64_t> v{0};
};
DeviceCalls g_device_calls[8];
inline int DeviceSlot(uint32_t device) {
  for (int i = 0; i < 8; ++i) {
    const uint32_t v = g_known_devices[i].load(std::memory_order_relaxed);
    if (v == device) return i;
    if (!v) return -1;
  }
  return -1;
}
inline bool KnownDevice(uint32_t device) {
  for (const auto& k : g_known_devices) {
    const uint32_t v = k.load(std::memory_order_relaxed);
    if (v == device) return true;
    if (!v) return false;
  }
  return false;
}
inline void NoteDevice(uint32_t device) {
  if (KnownDevice(device)) return;
  for (auto& k : g_known_devices) {
    uint32_t expected = 0;
    if (k.compare_exchange_strong(expected, device, std::memory_order_relaxed) || expected == device) return;
  }
}

struct SegmentScope {
  uint32_t device, start, limit, soft;
  uint64_t submissions;
  uint32_t switches;
  static constexpr uint32_t kParts = 4;
  struct Part {
    uint32_t start, end, limit, soft;
  } parts[kParts];
  uint32_t part_count;
  bool parts_lost;
  uint64_t begin_submissions;
};
thread_local SegmentScope t_segment;

DrawDirect BeginDirect(const uint8_t* base, uint32_t device, uint32_t& depth) {
  DrawDirect d;
  if (!direct::g_on.load(std::memory_order_relaxed)) return d;
  d.counted = true;
  if (depth++ != 0) {
    direct::Bump(direct::g_calls_nested, 1);
    return d;
  }
  const uint32_t target = direct::g_whole.load(std::memory_order_relaxed) ? 45u : 1u;
  if (direct::g_failed.load(std::memory_order_relaxed) || direct::g_kept_full.load(std::memory_order_relaxed) ||
      ::me::native::g_ab_off_target.load(std::memory_order_relaxed) == target ||
      !g_native_active.load(std::memory_order_acquire) || device < 0x40000000 || device >= 0x7F000000)
    return d;
  if (direct::g_whole.load(std::memory_order_relaxed)) {
    const int slot = DeviceSlot(device);
    if (slot < 0) return d;
    const uint64_t before = g_device_calls[slot].v.fetch_add(1 + (uint64_t(1) << 32), std::memory_order_acq_rel);
    d.slot = uint32_t(slot) + 1;
    d.epoch = uint32_t(before >> 32) + 1;
    d.alone = uint32_t(before) == 0;
  }
  d.device = device;
  d.start = rex::memory::load_and_swap<uint32_t>(base + device + 48);
  d.limit = rex::memory::load_and_swap<uint32_t>(base + device + 52);
  d.soft_limit = rex::memory::load_and_swap<uint32_t>(base + device + 56);
  d.submissions = direct::g_wptr_writes.load(std::memory_order_relaxed);
  d.recording = direct::g_whole.load(std::memory_order_relaxed) && (base[device + 10940] & 0x80) != 0;
  if (direct::g_whole.load(std::memory_order_relaxed)) {
    SegmentScope& t = t_segment;
    d.scope = &t;
    t.device = device;
    t.start = d.start;
    t.limit = d.limit;
    t.soft = d.soft_limit;
    t.submissions = t.begin_submissions = d.submissions;
    t.switches = 0;
    t.part_count = 0;
    t.parts_lost = false;
  }
  return d;
}
}

void NoteSegmentSwitch(const uint8_t* base, uint32_t device, uint32_t depth, uint32_t old_end) {
  if (!depth || !direct::g_whole.load(std::memory_order_relaxed)) return;
  SegmentScope& t = t_segment;
  if (t.device != device || device < 0x40000000 || device >= 0x7F000000) return;
  if (old_end > t.start) {
    if (t.part_count < SegmentScope::kParts) t.parts[t.part_count++] = {t.start, old_end, t.limit, t.soft};
    else t.parts_lost = true;
  }
  t.start = rex::memory::load_and_swap<uint32_t>(base + device + 48);
  t.limit = rex::memory::load_and_swap<uint32_t>(base + device + 52);
  t.soft = rex::memory::load_and_swap<uint32_t>(base + device + 56);
  t.submissions = direct::g_wptr_writes.load(std::memory_order_seq_cst);
  ++t.switches;
}

DrawDirect BeginDrawDirect(const uint8_t* base, uint32_t device, uint32_t& depth, uint32_t writer) {
  if (!direct::g_on.load(std::memory_order_relaxed)) return DrawDirect{};
  if (device >= 0x40000000 && device < 0x7F000000) NoteDevice(device);
  DrawDirect d = BeginDirect(base, device, depth);
  d.writer = writer;
  if (d.device && d.alone && direct::g_native_ops.load(std::memory_order_relaxed) &&
      !direct::g_native_failed.load(std::memory_order_relaxed) &&
      ::me::native::g_ab_off_target.load(std::memory_order_relaxed) != 46u) {
    for (uint32_t i = 0; i < 8; ++i) {
      if (g_known_devices[i].load(std::memory_order_relaxed) != device) continue;
      d.ops.begin = direct::g_staging[i].get();
      d.ops.end = d.ops.begin + banjo::records::kStagingWords;
      break;
    }
  }
  return d;
}

DrawDirect BeginWriterDirect(const uint8_t* base, uint32_t r3, uint32_t& depth, uint32_t writer) {
  if (!direct::g_whole.load(std::memory_order_relaxed)) return DrawDirect{};
  DrawDirect d = BeginDirect(base, KnownDevice(r3) ? r3 : direct::g_main_device.load(std::memory_order_relaxed), depth);
  d.writer = writer;
  return d;
}

bool KickBegin(const uint8_t* base, uint32_t device, uint32_t list, uint32_t count) {
  if (!submit::g_on.load(std::memory_order_relaxed) || submit::g_failed.load(std::memory_order_relaxed)) return false;
  submit::g_kicks.fetch_add(1, std::memory_order_relaxed);
  if (::me::native::g_ab_off_target.load(std::memory_order_relaxed) == 47u) return false;
  if (!count || count > submit::kPending || device < 0x40000000 || device >= 0x7F000000 || list < 0x10000 ||
      list >= 0xE0000000u - 8 * submit::kPending || (base[device + 10941] & 2)) {
    submit::g_other_path.fetch_add(1, std::memory_order_relaxed);
    return false;
  }
  const uint32_t at = rex::memory::load_and_swap<uint32_t>(base + device + 10952);
  const uint32_t mask = rex::memory::load_and_swap<uint32_t>(base + device + 14900);
  if (!submit::t_pending) submit::t_pending = new submit::Pending();
  submit::Pending& pending = *submit::t_pending;
  for (uint32_t k = 0; k < count; ++k) {
    submit::Entry& e = pending.entries[k];
    e.at = (at + 3 * k) & mask;
    e.after = (at + 3 * k + 3) & mask;
    e.length = rex::memory::load_and_swap<uint32_t>(base + list + 8 * k) & 0x00FFFFFFu;
    e.address = rex::memory::load_and_swap<uint32_t>(base + list + 8 * k + 4);
    e.kind = 0;
  }
  pending.count = count;
  pending.wptr = (at + 3 * count) & mask;
  pending.on = true;
  return true;
}

void KickEnd() {
  if (submit::t_pending) submit::t_pending->on = false;
}

void RingWords(const uint8_t* base, uint32_t device, uint32_t words, uint32_t count) {
  using namespace banjo::records;
  if (!submit::g_on.load(std::memory_order_relaxed) || submit::g_failed.load(std::memory_order_relaxed) ||
      ::me::native::g_ab_off_target.load(std::memory_order_relaxed) == 47u)
    return;
  if (!count || count > 64 || device < 0x40000000 || device >= 0x7F000000 || words < 0x10000 ||
      words >= 0xE0000000u - 4 * 64) {
    submit::g_words_left.fetch_add(count, std::memory_order_relaxed);
    return;
  }
  const uint8_t* const src = base + words;
  uint32_t ops[2 * 64 + 4];
  uint32_t* out = ops;
  const uint32_t at = rex::memory::load_and_swap<uint32_t>(base + device + 10952);
  const uint32_t mask = rex::memory::load_and_swap<uint32_t>(base + device + 14900);
  const uint32_t ring = rex::memory::load_and_swap<uint32_t>(base + device + 14896);
  for (uint32_t i = 0; i < count;) {
    uint32_t size = 0;
    Kind kind = Classify(src, i, count, size);
    if (kind == Kind::kPartial || kind == Kind::kOurs || kind == Kind::kBarrier) {
      submit::g_words_left.fetch_add(count, std::memory_order_relaxed);
      return;
    }
    if (kind == Kind::kRef) kind = Kind::kCopy;
    out = Emit(src, direct::Physical(ring) + ((at + i) & mask) * 4 - i * 4, i, size, kind, out);
    i += size;
  }
  const uint32_t n = uint32_t(out - ops);
  submit::ProducerLock lock;
  const uint64_t head = submit::g_head.load(std::memory_order_relaxed);
  if (head + 1 - submit::g_tail.load(std::memory_order_acquire) > submit::kQueue ||
      submit::g_ops_head + n - submit::g_ops_tail.load(std::memory_order_acquire) > submit::kOps ||
      ((at + count) & mask) < at) {
    submit::g_words_left.fetch_add(count, std::memory_order_relaxed);
    return;
  }
  const uint32_t place = uint32_t(submit::g_ops_head & (submit::kOps - 1));
  for (uint32_t k = 0; k < n; ++k) submit::g_ops[(place + k) & (submit::kOps - 1)] = ops[k];
  submit::g_ops_head += n;
  submit::g_queue[head & (submit::kQueue - 1)] = {at & mask, (at + count) & mask, place, n, 1};
  submit::g_head.store(head + 1, std::memory_order_release);
  submit::g_words_queued.fetch_add(count, std::memory_order_relaxed);
}

void NoteMainDevice(uint32_t device) {
  if (device >= 0x40000000 && device < 0x7F000000 &&
      direct::g_main_device.load(std::memory_order_relaxed) != device) {
    direct::g_main_device.store(device, std::memory_order_relaxed);
    NoteDevice(device);
  }
}

namespace {
bool SameAsWritten(uint8_t* base, uint32_t first, uint32_t draw_at, const uint32_t* ops, size_t size) {
  size_t o = 0;
  for (uint32_t p = first; p < draw_at;) {
    const uint32_t h = rex::memory::load_and_swap<uint32_t>(direct::Guest(base, p));
    const uint32_t type = h >> 30;
    if ((type == 0 && !h) || type == 2) { p += 4; continue; }
    if (type == 3 && ((h >> 8) & 0x7F) == xenos::PM4_NOP) { p += 4 * (2 + ((h >> 16) & 0x3FFF)); continue; }
    if (o >= size) return false;
    const uint32_t tag = ops[o], kind = tag & 0xFF, count = tag >> 8;
    if (type == 0) {
      const uint32_t n = ((h >> 16) & 0x3FFF) + 1;
      if (kind != (((h >> 15) & 1) ? direct::kRunSingle : direct::kRun) || count != n || ops[o + 1] != (h & 0x7FFF))
        return false;
      for (uint32_t i = 0; i < n; ++i)
        if (ops[o + 2 + i] != rex::memory::load_and_swap<uint32_t>(direct::Guest(base, p + 4 + 4 * i))) return false;
      o += 2 + n;
      p += 4 * (1 + n);
    } else if (type == 1) {
      if (kind != direct::kType1 || ops[o + 1] != h ||
          ops[o + 2] != rex::memory::load_and_swap<uint32_t>(direct::Guest(base, p + 4)) ||
          ops[o + 3] != rex::memory::load_and_swap<uint32_t>(direct::Guest(base, p + 8)))
        return false;
      o += 4;
      p += 12;
    } else if (direct::ByReference((h >> 8) & 0x7F)) {
      const uint32_t n = ((h >> 16) & 0x3FFF) + 1;
      if (kind != direct::kType3Ref || count != n || ops[o + 1] != h || ops[o + 2] != direct::Physical(p)) return false;
      o += 3;
      p += 4 * (1 + n);
    } else {
      const uint32_t n = ((h >> 16) & 0x3FFF) + 1;
      if (kind != direct::kType3 || count != n || ops[o + 1] != h || ops[o + 2] != direct::Physical(p) ||
          std::memcmp(&ops[o + 3], direct::Guest(base, p + 4), size_t(n) * 4) != 0)
        return false;
      o += 3 + n;
      p += 4 * (1 + n);
    }
  }
  return o == size;
}

void NoteDeviceCall(uint32_t device) {
  using namespace direct;
  for (uint32_t i = 0; i < 4; ++i) {
    const uint32_t seen = g_devices[i].load(std::memory_order_relaxed);
    if (!seen) g_devices[i].store(device, std::memory_order_relaxed);
    if (!seen || seen == device) {
      Bump(g_device_draws[i], 1);
      break;
    }
  }
}

void EndDrawDirectLocked(uint8_t* base, const DrawDirect& d) {
  using namespace direct;
  NoteDeviceCall(d.device);
  const uint32_t end = rex::memory::load_and_swap<uint32_t>(base + d.device + 48);
  if (rex::memory::load_and_swap<uint32_t>(base + d.device + 52) != d.limit ||
      rex::memory::load_and_swap<uint32_t>(base + d.device + 56) != d.soft_limit) {
    Bump(g_skip_segment, 1);
    return;
  }
  if (end <= d.start || end - d.start > 0x10000u) {
    Bump(g_skip_no_draw, 1);
    return;
  }
  const uint32_t first = d.start + 4;
  const uint32_t written = (end - first) / 4 + 1;
  const uint32_t room = kRecordHeader + 2 * written + 4;
  constexpr uint64_t mask = kRingWords - 1;
  const uint64_t pos = g_head.load(std::memory_order_relaxed);
  const uint64_t tail = g_tail.load(std::memory_order_acquire);
  uint64_t start_record = pos;
  if ((pos & mask) + room > kRingWords) start_record = (pos | mask) + 1;
  if (start_record + room - tail > kRingWords || room > kRingWords / 4) {
    Bump(g_skip_full, 1);
    return;
  }
  uint32_t* const rec = &g_ring[start_record & mask];
  uint32_t ops = 0, region = 0;
  bool draw = false;
  const Decode result =
      DecodeRegion(Guest(base, first), Physical(first), written, rec + kRecordHeader, ops, region, draw);
  if (result == Decode::kUnknown) {
    Bump(g_skip_unknown, 1);
    return;
  }
  if (result == Decode::kNopHead) {
    Bump(g_skip_nop_head, 1);
    return;
  }
  if (result != Decode::kOk || !draw) {
    Bump(g_skip_no_draw, 1);
    return;
  }
  if (region < 3 || region - 1 > 0x4000) {
    Bump(g_skip_small, 1);
    return;
  }
  const uint32_t draw_at = first + region * 4;
  const uint32_t need = ops + kRecordHeader;
  if (g_checks_left.load(std::memory_order_relaxed) > 0 || g_verify_all) {
    g_checks_left.store(g_checks_left.load(std::memory_order_relaxed) - 1, std::memory_order_relaxed);
    Bump(g_checked, 1);
    if (!SameAsWritten(base, first, draw_at, rec + kRecordHeader, ops)) {
      ::me::native::VerifyDifference();
      g_failed.store(true, std::memory_order_relaxed);
      REXLOG_ERROR("[native] DIFFERENCE: a direct-state record does not re-encode to the packets Direct3D wrote "
                   "(region {:08X}, {} words); banjo_direct_state off from now on (records already made are still "
                   "applied)", first, region);
      return;
    }
  }
  uint32_t seq = g_seq + 1;
  if (seq == kPad || seq == 0) seq = 1;
  rec[2] = Physical(first);
  std::memcpy(rec + 3, Guest(base, first), 12);
  g_marking.store(true, std::memory_order_seq_cst);
  if (g_wptr_writes.load(std::memory_order_seq_cst) != d.submissions) {
    g_marking.store(false, std::memory_order_release);
    Bump(g_skip_submitted, 1);
    return;
  }
  if (start_record != pos) g_ring[pos & mask] = kPad;
  g_seq = seq;
  rec[0] = seq;
  rec[1] = need;
  g_head.store(start_record + need, std::memory_order_release);
  uint8_t* marker = Guest(base, first);
  rex::memory::store_and_swap<uint32_t>(marker, 0xC0000000u | ((region - 2) << 16) | (xenos::PM4_NOP << 8));
  rex::memory::store_and_swap<uint32_t>(marker + 4, kMagic);
  rex::memory::store_and_swap<uint32_t>(marker + 8, seq);
  g_marking.store(false, std::memory_order_release);
  g_span_converted.Note(Physical(first));
  Bump(g_converted, 1);
  Bump(g_words_covered, region);
}

void EndWholeLocked(uint8_t* base, const DrawDirect& d, uint32_t part_end = 0) {
  using namespace direct;
  if (!part_end) NoteDeviceCall(d.device);
  const uint32_t end = part_end ? part_end : rex::memory::load_and_swap<uint32_t>(base + d.device + 48);
  if (!part_end && (rex::memory::load_and_swap<uint32_t>(base + d.device + 52) != d.limit ||
                    rex::memory::load_and_swap<uint32_t>(base + d.device + 56) != d.soft_limit)) {
    Bump(g_skip_segment, 1);
    return;
  }
  if (part_end && (end > d.limit + 96u || (d.start >= 0xE0000000u) != (end >= 0xE0000000u))) {
    Bump(g_skip_segment, 1);
    return;
  }
  if (end <= d.start) {
    Bump(g_calls_empty, 1);
    return;
  }
  if (end - d.start > 0x40000u) {
    Bump(g_skip_no_draw, 1);
    return;
  }
  const uint32_t first = d.start + 4;
  const uint32_t written = (end - first) / 4 + 1;
  const uint8_t* const src = Guest(base, first);
  const uint32_t physical = Physical(first);
  constexpr uint64_t mask = kRingWords - 1;
  const uint64_t head = g_head.load(std::memory_order_relaxed);
  const uint64_t tail = g_tail.load(std::memory_order_acquire);
  struct Piece {
    uint64_t at;
    uint32_t begin, region, need, seq;
  };
  Piece pieces[kMaxPieces];
  uint32_t n = 0;
  uint64_t cursor = head;
  uint32_t i = 0;
  bool native = false;
  if (d.ops.cur) {
    uint32_t size = 0;
    const uint32_t count = uint32_t(d.ops.cur - d.ops.begin);
    const uint32_t need = kRecordHeader + count;
    uint64_t at = cursor;
    if ((at & mask) + need > kRingWords) at = (cursor | mask) + 1;
    bool head = written >= 3 && written <= kMaxRegion;
    for (uint32_t k = 0; head && k < 3; k += size) head = MayStartAt(k, Classify(src, k, written, size));
    if (head && at + need - tail <= kRingWords) {
      uint32_t* const rec = &g_ring[at & mask];
      std::memcpy(rec + kRecordHeader, d.ops.begin, size_t(count) * 4);
      rec[1] = need;
      rec[2] = Physical(first);
      std::memcpy(rec + 3, src, 12);
      pieces[n++] = {at, 0, written, need, 0};
      cursor = at + need;
      i = written;
      native = true;
    } else {
      Bump(g_native_fallbacks, 1);
    }
  } else if (d.ops.begin) {
    Bump(g_native_fallbacks, 1);
  }
  while (i < written) {
    uint32_t size = 0;
    const Kind kind = Classify(src, i, written, size);
    if (kind == Kind::kPartial) {
      Bump(g_words_partial, written - i);
      break;
    }
    if (kind != Kind::kCopy) {
      Bump(kind == Kind::kBarrier ? g_words_barrier : g_words_head, size);
      i += size;
      continue;
    }
    if (n == kMaxPieces) {
      Bump(g_words_capped, written - i);
      break;
    }
    const uint32_t room = kRecordHeader + 2 * std::min(written - i, kMaxRegion) + 4;
    uint64_t at = cursor;
    if ((at & mask) + room > kRingWords) at = (cursor | mask) + 1;
    if (at + room - tail > kRingWords) {
      Bump(g_skip_full, 1);
      Bump(g_words_capped, written - i);
      break;
    }
    uint32_t* const rec = &g_ring[at & mask];
    uint32_t* out = rec + kRecordHeader;
    const uint32_t stop = DecodePiece(src, physical, written, i, out);
    if (stop - i < 3) {
      Bump(g_words_small, stop > i ? stop - i : size);
      i = stop > i ? stop : i + size;
      continue;
    }
    const uint32_t need = uint32_t(out - rec);
    rec[1] = need;
    rec[2] = Physical(first + i * 4);
    std::memcpy(rec + 3, src + size_t(i) * 4, 12);
    pieces[n++] = {at, i, stop - i, need, 0};
    cursor = at + need;
    i = stop;
  }
  if (!n) return;
  if (g_checks_left.load(std::memory_order_relaxed) > 0 || g_verify_all ||
      (native && g_native_checked.load(std::memory_order_relaxed) < 4096)) {
    g_checks_left.store(g_checks_left.load(std::memory_order_relaxed) - 1, std::memory_order_relaxed);
    if (native) Bump(g_native_checked, 1);
    for (uint32_t k = 0; k < n; ++k) {
      Bump(g_checked, 1);
      const uint32_t* rec = &g_ring[pieces[k].at & mask];
      if (!SamePiece(src + size_t(pieces[k].begin) * 4, pieces[k].region, rec + kRecordHeader,
                     pieces[k].need - kRecordHeader)) {
        ::me::native::VerifyDifference();
        if (native) {
          g_native_failed.store(true, std::memory_order_relaxed);
          REXLOG_ERROR("[native] DIFFERENCE: the native draw path's record operations (banjo_d3d_records_native) do "
                       "not re-encode to the packets it wrote (at {:08X}, {} words); the records are decoded from the "
                       "packets from now on", first, pieces[k].region);
          return;
        }
        g_failed.store(true, std::memory_order_relaxed);
        REXLOG_ERROR("[native] DIFFERENCE: a Direct3D record (banjo_d3d_records) does not re-encode to the packets "
                     "the call wrote (piece at {:08X}, {} words); no more records from now on (those made are still "
                     "applied)", first + pieces[k].begin * 4, pieces[k].region);
        return;
      }
    }
  }
  g_marking.store(true, std::memory_order_seq_cst);
  if (!d.recording && g_wptr_writes.load(std::memory_order_seq_cst) != d.submissions) {
    g_marking.store(false, std::memory_order_release);
    Bump(g_skip_submitted, 1);
    return;
  }
  uint32_t seq = g_seq;
  uint64_t prev = head;
  uint32_t covered = 0;
  for (uint32_t k = 0; k < n; ++k) {
    if (pieces[k].at != prev) g_ring[prev & mask] = kPad;
    if (++seq == kPad || seq == 0) seq = 1;
    g_ring[pieces[k].at & mask] = seq;
    pieces[k].seq = seq;
    if (!g_diag_writer.empty()) {
      g_diag_writer[seq & (kDiagSlots - 1)] = d.writer;
      auto& words = g_diag_words[seq & (kDiagSlots - 1)];
      const uint32_t n = std::min<uint32_t>(pieces[k].region, 47);
      std::memcpy(words.data(), src + size_t(pieces[k].begin) * 4, size_t(n) * 4);
      words[47] = n;
    }
    prev = pieces[k].at + pieces[k].need;
    covered += pieces[k].region;
  }
  g_seq = seq;
  g_head.store(prev, std::memory_order_release);
  if (g_zero_ahead) ReadyAhead(prev);
  for (uint32_t k = 0; k < n; ++k) {
    uint8_t* const marker = Guest(base, first + pieces[k].begin * 4);
    rex::memory::store_and_swap<uint32_t>(marker,
                                          0xC0000000u | ((pieces[k].region - 2) << 16) | (xenos::PM4_NOP << 8));
    rex::memory::store_and_swap<uint32_t>(marker + 4, kMagic);
    rex::memory::store_and_swap<uint32_t>(marker + 8, pieces[k].seq);
  }
  g_marking.store(false, std::memory_order_release);
  for (uint32_t k = 0; k < n && g_big_logged < 32; ++k) {
    if (pieces[k].region < 1024) continue;
    ++g_big_logged;
    REXLOG_INFO("[native] Direct3D record {}: {} words at {:08X} by sub_{:08X} (device {:08X}{})", pieces[k].seq,
                pieces[k].region, Physical(first + pieces[k].begin * 4), d.writer, d.device,
                d.recording ? ", recording" : "");
  }
  g_span_converted.Note(physical);
  Bump(g_calls_converted, 1);
  Bump(g_pieces, n);
  Bump(g_words_covered, covered);
  if (native) Bump(g_native_records, 1);
}
}

void EndDrawDirect(uint8_t* base, const DrawDirect& call, uint32_t& depth) {
  using namespace direct;
  if (call.counted) --depth;
  if (!call.device) return;
  DrawDirect d = call;
  SegmentScope::Part old_parts[SegmentScope::kParts];
  uint32_t parts = 0;
  if (d.slot) {
    const uint64_t now = g_device_calls[d.slot - 1].v.fetch_sub(1, std::memory_order_acq_rel);
    if (uint32_t(now) != 1 || uint32_t(now >> 32) != d.epoch || !d.alone) {
      Bump(g_calls_overlapped, 1);
      return;
    }
  }
  if (d.scope) {
    SegmentScope& t = *static_cast<SegmentScope*>(d.scope);
    if (t.device == d.device) {
      if (t.switches) {
        if (t.part_count && !t.parts_lost &&
            (d.recording || g_wptr_writes.load(std::memory_order_relaxed) == t.begin_submissions)) {
          parts = t.part_count;
          for (uint32_t k = 0; k < parts; ++k) old_parts[k] = t.parts[k];
        }
        d.start = t.start;
        d.limit = t.limit;
        d.soft_limit = t.soft;
        d.submissions = t.submissions;
        d.ops.cur = nullptr;
        Bump(g_calls_switched, 1);
      }
      t.device = 0;
    }
  }
  if (!d.recording && g_wptr_writes.load(std::memory_order_relaxed) != d.submissions) {
    g_skip_submitted.fetch_add(1, std::memory_order_relaxed);
    return;
  }
  if (g_producing.test_and_set(std::memory_order_acquire)) {
    g_skip_busy.fetch_add(1, std::memory_order_relaxed);
    for (uint32_t spin = 0; g_producing.test_and_set(std::memory_order_acquire); ++spin) {
      if (spin > 64) rex::thread::MaybeYield();
    }
  }
  if (g_whole.load(std::memory_order_relaxed)) {
    for (uint32_t k = 0; k < parts; ++k) {
      DrawDirect part = d;
      part.start = old_parts[k].start;
      part.limit = old_parts[k].limit;
      part.soft_limit = old_parts[k].soft;
      part.ops.cur = nullptr;
      EndWholeLocked(base, part, old_parts[k].end);
      Bump(g_parts_converted, 1);
    }
    EndWholeLocked(base, d);
  } else {
    EndDrawDirectLocked(base, d);
  }
  g_producing.clear(std::memory_order_release);
}

bool Enabled() {
  return REXCVAR_GET(masseffect_renderer_native);
}

std::unique_ptr<rex::system::IGraphicsSystem> CreateGraphicsSystem() {
  return std::make_unique<NativeGraphicsSystem>();
}

}
