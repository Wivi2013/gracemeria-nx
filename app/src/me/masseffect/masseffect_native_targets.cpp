#include "me_verify.h"
#include "cpu/banjo_enhancements.h"
#include "masseffect_deferred_recording.h"
#include "masseffect_native_targets.h"
#include "masseffect_waits_hitch.h"
#include "masseffect_native_shaders.h"

#include "me_formats_color.h"
#include "me_resolve.h"
#include "me_edram_layout.h"
#include "me_msaa_raster_grid.h"
#include "me_edram_ownership.h"
#include "me_depth.h"
#include "me_resolved_allocation.h"
#include "me_resolved_sampling.h"
#include "me_msaa_depth_resolve.h"
#include "../me_shader_identity.h"

#include <rex/cvar.h>
#include <rex/graphics/registers.h>
#include <rex/graphics/xenos.h>
#include <rex/graphics/pipeline/texture/util.h>
#include <rex/logging.h>
#include <rex/system/xmemory.h>
#include <rex/ui/presenter.h>
#include <rex/ui/vulkan/device.h>
#include <rex/ui/vulkan/presenter.h>
#include <rex/ui/vulkan/util.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <deque>

extern "C" uint32_t g_banjo_last_reject_cause;
extern "C" {
bool g_banjo_trace_edram = false;
}

extern "C" void RexSwitchPerfCount(unsigned id);
extern "C" void RexSwitchPerfHitch(uint64_t start, uint64_t end);
#include <cmath>
#include <cstring>
#include <map>
#include <string>
#include <tuple>
#include <unordered_map>
#include <unordered_set>
#include <vector>
#define XXH_INLINE_ALL
#include <xxhash.h>

namespace gr = rex::graphics;

namespace masseffect::native {
bool CompareActiveFast();
}
REXCVAR_DEFINE_BOOL(banjo_native_park_resolved, true, "Nuts&Bolts/Graphics",
                    "Native renderer: keep resolved textures whose address is reused with another size/format and "
                    "reuse them, instead of destroying them behind a full GPU wait")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_BOOL(banjo_native_edram4_skip_unsupported, true, "Nuts&Bolts/Graphics",
                    "Native renderer: when the previous content of EDRAM tiles cannot be converted for a draw's target "
                    "(e.g. 2x MSAA <-> 1x), draw anyway over the target's own content instead of dropping the draw");
REXCVAR_DEFINE_BOOL(masseffect_native_reuse_alloc_resolved, true, "Mass Effect",
                   "Reuse fence-safe resolved image allocations in experimental EDRAM mode 4; "
                   "discard all old contents before reuse. false = original fenced recreation");
REXCVAR_DEFINE_BOOL(masseffect_native_logical_resolved_size, true, "Mass Effect",
                   "Experimental MODE4: sample resolved textures at the proven logical fetch extent, "
                   "not their padded row pitch. false = existing direct resolved image");
REXCVAR_DEFINE_INT32(masseffect_native_edram_alias_mode, 4, "Mass Effect",
                     "EDRAM diagnostic: 0 no transfers, 1 exact base, 2 physical tiles, 3 scissor tiles, "
                     "4 experimental shared depth/color ownership (not a complete bit-exact emulation)")
    .range(0, 4);

REXCVAR_DEFINE_INT32(masseffect_native_shadows_scale, 100, "MASSEFFECT",
                     "Native renderer: draws the game's two 1600x1600 shadow maps at this percentage "
                     "and scales them up when they are resolved. 100 = like the Xbox 360 "
                     "(1600, which is 2000 of its 2048 EDRAM tiles); 64 = like the PC version of this "
                     "game (1024). The value is read when the first map is created and does not change at run time")
    .range(50, 100);
REXCVAR_DEFINE_BOOL(masseffect_native_resolver_no_copy, false, "MASSEFFECT",
                    "Native renderer (off for correctness): when a whole render target is resolved to a "
                    "texture of the same size and format, swap the images instead of copying the pixels. "
                    "On MoltenVK the resolved image's old bindless descriptor stays in the argument buffer "
                    "after the swap and ends up referring to the active attachment, which creates read/write "
                    "feedback, horizontal stripes and content from earlier frames. Enable it only with "
                    "per-work-slot descriptor snapshots or on a backend that is proven not to touch "
                    "unselected bindless resources");
REXCVAR_DEFINE_BOOL(masseffect_native_edram4_cache_sync, true, "Mass Effect",
                    "EDRAM mode 4: do not transfer a physical tile again to a view that already received its "
                    "current version (read-only rebinds). false = transfer on every bind, as before");
REXCVAR_DEFINE_BOOL(masseffect_native_edram4_area_rect, true, "Mass Effect",
                    "EDRAM mode 4: a draw with a proven rectangle synchronizes and publishes only the tiles of "
                    "that rectangle, not of its whole scissor. false = whole scissor, as before");
REXCVAR_DEFINE_BOOL(masseffect_native_edram4_clear_consumer, true, "Mass Effect",
                    "EDRAM mode 4: a redirected clear goes straight into the view that pulled the same clear's tiles "
                    "last time (and becomes their owner), so that view's next bind transfers nothing");
REXCVAR_DEFINE_BOOL(masseffect_native_edram4_clear_zero, true, "Mass Effect",
                    "EDRAM mode 4: a redirected depth clear to 0 is applied to a depth owner of the other depth "
                    "encoding (D24S8 / D24FS8) too: the EDRAM word is the same");
REXCVAR_DEFINE_BOOL(masseffect_native_edram4_partial_clear, true, "Mass Effect",
                    "EDRAM mode 4: redirected clears also take partial edge tiles (exact pixel bounds only): the "
                    "covered part is cleared in the tile's owner instead of drawing the clear after a transfer");
REXCVAR_DEFINE_BOOL(masseffect_native_edram4_clear_color, true, "Mass Effect",
                    "EDRAM mode 4: a redirected depth+stencil clear whose tiles a color view owns clears that view "
                    "with the same EDRAM word decoded as its format (as the depth->color export would), instead of "
                    "drawing it and exporting all tiles back");
REXCVAR_DEFINE_BOOL(masseffect_native_edram4_clear_stencil, true, "Mass Effect",
                    "EDRAM mode 4: a proven full-mask constant stencil clear rectangle (depth untouched) drawn "
                    "through another view (the 4x alias D3D Clear uses) is applied to the stencil of each tile's "
                    "current depth owner instead; avoids the full depth round trip owner -> alias -> owner");
REXCVAR_DEFINE_BOOL(masseffect_native_edram4_redirected_clear, true, "Mass Effect",
                    "EDRAM mode 4: a proven constant-depth rectangle (depth ALWAYS, no stencil, no color) over "
                    "tiles owned by another depth view is applied as a depth clear in that owner's view, "
                    "without transferring the tiles to the drawn view and back. false = draw, as before");
REXCVAR_DEFINE_BOOL(masseffect_native_edram4_import_area_tiles, true, "Mass Effect",
                    "EDRAM mode 4: the depth import pass's render area is the transferred tiles' rectangle "
                    "instead of the whole destination. false = whole destination, as before");
REXCVAR_DEFINE_BOOL(masseffect_native_edram4_clear_alias, true, "Mass Effect",
                    "EDRAM mode 4: a redirected depth clear over tiles the 4x view owns itself goes to that view's "
                    "known 1x alias (same base and tile pitch), which becomes the owner. false = draw, as before");
REXCVAR_DEFINE_BOOL(masseffect_native_edram4_fast, true, "Mass Effect",
                    "EDRAM mode 4: O(1) sync/publish when a view already owns every tile of the draw area (ownership "
                    "epoch). false = always scan the tiles, as before");
REXCVAR_DEFINE_BOOL(banjo_ring_edram_memo, true, "Banjo",
                    "Native renderer (CPU enhancement): a draw with the same render-target state as the previous draw "
                    "reuses its EDRAM preparation (only when the full path would do no work: same images, tiles owned "
                    "in the same epoch, nothing pending; self-checked against the full path)")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DECLARE(bool, banjo_cpu_verify);
REXCVAR_DEFINE_BOOL(banjo_ring_target_memo, true, "Banjo",
                    "Native renderer (CPU enhancement, sa2-nx): render-target and depth-target lookups answered from "
                    "a 4-slot memo of their inputs (the maps never drop an entry: same inputs, same image)")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_BOOL(banjo_gpu_edram4_color_consumer, true, "Banjo",
                    "Native renderer (non-CPU enhancement): the colour half of a redirected depth + colour Clear goes "
                    "straight into the view that pulled its tiles the last two times (as the depth half already "
                    "does), which then owns them: the scene's first draw moves no colour tile (768 a frame from the "
                    "1x views into the scene's view before)")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_BOOL(banjo_gpu_edram4_alias_by_shape, true, "Banjo",
                    "Native renderer (non-CPU enhancement): a redirected depth clear drawn through a 4x view finds the "
                    "1x view of the same memory by its shape (same base, format and tile pitch) when none has been "
                    "learned from a transfer. Nuts & Bolts' first shadow map: its clear view is the raster-grid kind, "
                    "which the learning never matched, so the clear was drawn and 768 tiles converted every frame")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DECLARE(int32_t, banjo_diag_gpu_groups);
REXCVAR_DEFINE_BOOL(banjo_gpu_stencil_clear_partial, true, "Banjo",
                    "Native renderer (non-CPU enhancement, package 26): a draw proven to replace the stencil of a "
                    "rectangle without reading it (Direct3D's Clear: test ALWAYS, REPLACE or ZERO, write mask 0xFF, "
                    "the rectangle covered whole) no longer fetches the deferred stencil of every tile of its view "
                    "first. Tiles inside the rectangle need none (the draw replaces all of it), tiles it does not "
                    "touch keep their deferred stencil (fetched by the first draw that reads them, as for any draw), "
                    "and only the tiles it covers in part are fetched, one clipped pass per strip of them. The once a "
                    "frame 96-tile fetch before the 96x96 Clear in the levels and the 512-tile one before the 512x512 "
                    "Clear of the screen after the title. In-run A/B target 57")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_BOOL(banjo_gpu_stencil_fetch_3d, true, "Banjo",
                    "Native renderer (non-CPU enhancement): a late stencil fetch (masseffect_native_edram4_stencil_lazy) "
                    "takes the 3D engine's masked passes (a stencil clear of the tile rows, then one pass per bit ever "
                    "set in the source; none at all when no bit was ever set) instead of the copy engine. Same stencil "
                    "bytes: the masked passes are the original import path. In-run A/B target 32")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_BOOL(banjo_gpu_edram_checks_cpu, true, "Banjo",
                    "Native renderer (non-CPU enhancement): the multisample EDRAM import shaders' image checks (sample "
                    "counts and sizes, four texture queries a pixel a pass) are made once on the CPU and the "
                    "pipelines are created without them (specialization constant kCheckImages). An import whose "
                    "check fails is refused, which is what the shaders' discard of every pixel amounted to. In-run "
                    "A/B target 54")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_BOOL(banjo_gpu_depth1x_zcull, false, "Banjo",
                    "Native renderer (non-CPU enhancement): 1x depth views are created without TRANSFER_DST, so the "
                    "driver can give them a ZCULL plane (hierarchical depth culling: it rejects only what the depth "
                    "test rejects). Their stencil imports take the 3D masked passes. No in-run A/B (image creation); "
                    "configs/banjo_depth1x_zcull.toml turns it on. Check the shadows on the console")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_BOOL(banjo_gpu_edram4_lean_barriers, true, "Banjo",
                    "Native renderer (non-CPU enhancement): no full barrier before and after the EDRAM clear passes "
                    "(redirected and resolve clears, the tiles-once clear, colour-0 halves, stencil clears). Their "
                    "render pass orders them already: its begin waits for all earlier commands and makes earlier "
                    "attachment and copy writes visible, its end makes the clear visible to shaders, copies and later "
                    "passes; a pending batch of compute transfers gets its own barrier first (compute writes are not in "
                    "the pass's scope). The same clears, values and order of access. In-run A/B target 33")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_BOOL(banjo_gpu_resolve_clear_merge, true, "Banjo",
                    "Native renderer (non-CPU enhancement): a resolve's colour clear records all of its rectangles in "
                    "one LOAD pass with one vkCmdClearAttachments (banjo_gpu_edram4_clear_merge's form), and so does its "
                    "depth clear when the image has no ZCULL plane (TRANSFER_DST). Depth images with a plane keep one "
                    "loadOp = CLEAR pass per rectangle: NVK resets ZCULL only for those, and reloading a stale plane "
                    "can kill the GPU context (UnleashedRecomp's GPU loss). The same rectangles and values. In-run A/B "
                    "target 36")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_BOOL(banjo_gpu_edram4_clear_merge, true, "Banjo",
                    "Native renderer (non-CPU enhancement): a redirected depth clear (masseffect_native_edram4_"
                    "redirected_clear) records one full barrier before and one after all of its clears, and one LOAD "
                    "pass per owner image clearing all of that owner's rectangles with one vkCmdClearAttachments "
                    "(rows of tiles that line up merged into one rectangle), instead of a barrier, a CLEAR pass and a "
                    "barrier per run of tiles (393 barriers and ~180 passes per frame in the level on the console). "
                    "Same pixels with the same values: the owners are distinct images or disjoint rectangles, and a "
                    "clear that needs work first (an owner to prepare or restore, a partial stencil to fetch) takes "
                    "the old path. In-run A/B target 28")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_BOOL(banjo_gpu_edram4_copy_batch, true, "Banjo",
                    "Native renderer (non-CPU enhancement): consecutive tile copies between the same two views of one "
                    "synchronization are one vkCmdCopyImage with all their regions (48 separate copies, each between "
                    "its own pair of barriers, for the second shadow map's edge column every frame)")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_BOOL(banjo_gpu_edram4_split_tiles, true, "Banjo",
                    "Native renderer (non-CPU enhancement), EDRAM mode 4: a draw that overwrites part of a tile another "
                    "view holds, and touches nothing else of it (the edge strip of Direct3D's Clear), takes the tile "
                    "without a transfer; the old owner keeps the rest, which is brought over only if something needs "
                    "it before the tile is overwritten whole. The two shadow maps' edge columns were 100 tiles a frame")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_BOOL(banjo_gpu_skip_dead_draws, true, "Banjo",
                    "Native renderer (non-CPU enhancement), EDRAM mode 4: a draw that writes no colour (depth-only mode, "
                    "or no target its pixel shader writes with a colour mask), no depth (depth write off), no stencil "
                    "(off, or both faces with write mask 0 or every op KEEP) and no memory (no memexport) is skipped "
                    "before its EDRAM preparation. Verify mode draws them and checks that the renderer's own write "
                    "analysis publishes nothing for them. In-run A/B target 22")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_INT32(banjo_diag_split_tiles, 0, "Banjo",
                     "Diagnostic for banjo_gpu_edram4_split_tiles: 1 = every split tile is healed right after the draw "
                     "that made it (the heal path runs every time; the picture has to be the same as with the key "
                     "off). 2 = the rest of every new split tile is filled, in its owner's image, with magenta or a "
                     "depth of 0.37: anything that read it without healing first would show (the picture has to be "
                     "the same too). 0 = off")
    .range(0, 2);
REXCVAR_DEFINE_BOOL(banjo_gpu_edram4_clear_color0, true, "Banjo",
                    "GPU (non-CPU enhancement, sa2-nx), EDRAM mode 4: a depth + color 0 clear drawn through a 4x alias "
                    "(Direct3D's Clear) is cleared in the 1x owners of both instead of drawn and transferred 4x -> 1x "
                    "(same bytes)")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_BOOL(banjo_native_partial_resolve_inside, true, "Banjo",
                    "Renderer (correctness, non-CPU group, sa2-nx): a resolve is a later rectangle of an existing "
                    "resolved texture only when it declares that texture's height (or the rows left below its advanced "
                    "base) and its rectangle lies inside it; a "
                    "whole texture allocated a few pages above a freed one gets its own texture instead of being "
                    "written into the old one")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_BOOL(banjo_native_resolved_retire_idle, true, "Banjo",
                    "Renderer (non-CPU group, sa2-nx): a resolved texture nothing resolved to or read for "
                    "banjo_native_resolved_idle_frames presented frames is released (the game freed its render "
                    "target's texture long ago). Without it every address ever resolved to keeps its image for the "
                    "whole session and GPU memory fills up in long sessions")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_INT32(banjo_native_resolved_idle_frames, 3600, "Banjo",
                     "Presented frames without a resolve or a read after which banjo_native_resolved_retire_idle "
                     "releases a resolved texture (3600 is two minutes at 30 fps; at least 120)");
REXCVAR_DEFINE_INT32(banjo_native_resolved_budget_mb, 128, "Banjo",
                     "banjo_native_resolved_retire_idle: above this many MB of resolved textures, those the game "
                     "keeps reading long after drawing them (cached shadow atlases, textures drawn once) are released "
                     "too once idle for banjo_native_resolved_idle_frames; below it they stay. One scene of Nuts & "
                     "Bolts holds about 33 MB. 0 = no budget (they go only when an allocation fails)");
REXCVAR_DEFINE_BOOL(banjo_gpu_resolve_draw, true, "Banjo",
                    "GPU (non-CPU enhancement, sa2-nx): same-format RGBA8 color resolves are drawn on the 3D engine "
                    "(one fragment pass that copies the texels) instead of vkCmdCopyImage on NVK's copy engine (no "
                    "engine switch and wait for idle per resolve)")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_BOOL(masseffect_native_edram4_stencil_lazy, true, "Mass Effect",
                    "EDRAM mode 4: depth imports into a view that never used stencil skip the 8 stencil passes and "
                    "remember where the stencil stayed; importing back there keeps it. false = always 9 passes");
REXCVAR_DEFINE_BOOL(masseffect_native_edram4_stencil_light, true, "Mass Effect",
                    "EDRAM mode 4: the 8 stencil-bit passes of a depth import use a stencil-only fragment shader "
                    "(no depth fetch, no gl_FragDepth). false = the full import shader, as before");
REXCVAR_DEFINE_BOOL(banjo_diag_import9_steps, false, "Banjo",
                    "Diagnostic (package 26): every 9-pass EDRAM depth import gets a GPU interval per step in the "
                    "'GPU time by pass' report: VS 70 = the depth step, 71-78 = stencil bits 0-7, 79 = the pass end, "
                    "80 = from the pass end to the next mark; PS = the import's tile count. Two timestamps more per "
                    "step; off = as before")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_BOOL(masseffect_native_edram4_bits_stencil, true, "Mass Effect",
                    "EDRAM mode 4: depth imports skip the stencil-bit passes of bits that can never be set in the "
                    "source image (tracked from draws, clears and imports). false = all 8 passes");
REXCVAR_DEFINE_BOOL(masseffect_native_edram4_stencil_copy, true, "Mass Effect",
                    "EDRAM mode 4: depth imports into 1x views write the stencil with compute + "
                    "vkCmdCopyBufferToImage(STENCIL) instead of 8 masked draw passes (1x depth views get "
                    "TRANSFER_DST, which costs them their ZCULL plane). false = 8 passes, as before");
REXCVAR_DECLARE(bool, masseffect_native_edram4_stencil_inert);
REXCVAR_DECLARE(std::string, masseffect_diag_trace_tile);
REXCVAR_DEFINE_INT32(masseffect_diag_trace_from_s, 95, "Mass Effect",
                     "Diagnostic: seconds after the renderer starts before masseffect_diag_trace_tile is traced");
REXCVAR_DEFINE_INT32(masseffect_diag_dump_marks_s, 0, "Mass Effect",
                     "Diagnostic: N > 0 seconds after start, log the GPU mark sequence (category, first draw's "
                     "shaders, ms) of 6 consecutive work slots");
REXCVAR_DEFINE_BOOL(masseffect_native_edram4_batch, true, "Mass Effect",
                    "EDRAM mode 4: the transfers one sync needs (one per tile-row run) share one barrier pair "
                    "(compute) and one render pass (depth imports) instead of one each; false = one by one");
REXCVAR_DEFINE_BOOL(masseffect_native_conversion_frag, false, "Mass Effect",
                    "EDRAM mode 4: conversions between 32-bit color views of one EDRAM region (RGBA8 / UNORM10 / 7e3: "
                    "the HDR scene color round trips of the post-processing chain) as a fragment pass over the run's "
                    "tile rectangle instead of a compute dispatch (no storage-image traffic, no 3D<->compute engine "
                    "switch). Same words bit for bit. false = compute shaders")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_INT32(masseffect_native_edram4_stencil_copy_min_tiles, 32, "Mass Effect",
                     "EDRAM mode 4: smallest import (tiles) whose stencil goes through the copy engine; smaller "
                     "ones use masked stencil draws in the import pass (no engine switches). 0 = always copy")
    .range(0, 2048);
REXCVAR_DEFINE_BOOL(masseffect_native_depth_samples_x, true, "MASSEFFECT",
                    "Experimental MODE4: preserve horizontal samples in depth-only 4x MSAA draws. "
                    "Y samples remain collapsed; expanded-depth direct resolves and FragCoord shaders "
                    "are explicitly rejected. Not full MSAA conformance.");
REXCVAR_DEFINE_BOOL(masseffect_native_swap_no_clear, true, "MASSEFFECT",
                    "Native renderer: swap the image also when the resolve command does not clear the "
                    "target. Removes the 1600x1600 copy of the second shadow map (2.4 ms real). If the game "
                    "draws on top without clearing, the content is restored: worst case, the same as "
                    "without the swap. Watch 'restores' in the log: it should stay at 0");
REXCVAR_DEFINE_BOOL(masseffect_native_resolver_valid_content, true, "MASSEFFECT",
                    "Native renderer: before resolving a depth target whose content left in an image "
                    "swap, bring it back. Fixes the flickering menu shadows (the scene was sampling "
                    "the previous frame's map). false = previous behavior");
REXCVAR_DEFINE_BOOL(masseffect_native_restore_area_util, true, "MASSEFFECT",
                    "Native renderer: when bringing back the content of a swapped target, copy only the "
                    "rows the game really resolves instead of the whole image. Targets are created with "
                    "height = max(720, pitch) (the scene is 1280x1280 to draw 1280x720), and what lies "
                    "below the useful area is never drawn nor read");
REXCVAR_DEFINE_BOOL(masseffect_native_lazy_front, false, "MASSEFFECT",
                    "Native renderer: the Swap paints the front buffer from its render target (or a "
                    "retained image) instead of copying it to the texture first: 0.59 Mpixels less per frame. Same "
                    "image; with FXAA it is copied as usual. It checks itself. false = always copy, as before");
REXCVAR_DEFINE_BOOL(masseffect_native_skip_cleared_repeated, true, "MASSEFFECT",
                    "Native renderer: skip a clear when the target is already cleared "
                    "with that same value and nothing has been drawn since. Does not change a single pixel; "
                    "'clears skipped' in the report says how many are saved");
REXCVAR_DECLARE(int32_t, masseffect_native_stats_per_draw_s);
REXCVAR_DECLARE(bool, masseffect_native_pass_narrow_dependency);
REXCVAR_DEFINE_BOOL(masseffect_native_stats_pipeline, false, "MASSEFFECT",
                    "Native renderer: counts shaded fragments, vertex invocations and clipped "
                    "primitives per pass type (target report). The image does not change, "
                    "but the queries cost GPU time: for measuring only");
REXCVAR_DEFINE_INT32(masseffect_native_resolved_read_texels, 4096, "MASSEFFECT",
                     "Native renderer: resolved textures of up to this many texels are also copied "
                     "to guest memory, which the game reads for its exposure (0 = "
                     "none; 4096 = 64x64, the ones exposure uses; 57600 = 320x180)");
REXCVAR_DEFINE_BOOL(masseffect_native_invalidate_textures_each_copy, false, "MASSEFFECT",
                    "Native renderer: drop the texture caches on every copy (the old behavior). "
                    "Otherwise they are dropped only when a resolved texture is created, rebuilt, prepared or "
                    "changes its channel order");
REXCVAR_DEFINE_INT32(masseffect_native_slots_work, 3, "MASSEFFECT",
                     "Native renderer: work slots (1 to 4; 1 for diagnosis). With more, the CPU runs more frames "
                     "ahead of the GPU and stalls less; each costs 64 MB. 2 = the old two-slot behavior")
    .range(1, 4)
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);

REXCVAR_DEFINE_BOOL(masseffect_native_zcull, true, "MASSEFFECT",
                    "Hierarchical depth culling (ZCULL): removes TRANSFER_DST from the game's "
                    "depth buffers so the driver gives them a ZCULL plane");

REXCVAR_DEFINE_BOOL(masseffect_native_output_no_wait, true, "MASSEFFECT",
                    "Native renderer: paint each Swap's output through 3 rotating slots instead of one, so "
                    "the ring does not wait for the GPU to finish the previous output (on the console the ring "
                    "waited 17 ms there per Swap, almost a vsync). Does not change the image; false goes back "
                    "to the old behavior");

REXCVAR_DEFINE_BOOL(masseffect_native_precise_marks, true, "MASSEFFECT",
                    "Native renderer (measurement): GPU timestamps between categories use BOTTOM_OF_PIPE "
                    "(released when the previous work finishes) instead of TOP_OF_PIPE (released when the command "
                    "is read): exact per-category breakdown. Does not change the image");
REXCVAR_DEFINE_BOOL(masseffect_gpu_marks_categories, true, "Mass Effect",
                    "Write a GPU timestamp at every category change (per-category GPU report). false: only the "
                    "first and last timestamp per submission (no per-category breakdown, fewer GPU flushes)")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_INT32(masseffect_native_reads_each, 1, "MASSEFFECT",
                     "Native renderer: for each target, one of every N small copies is read from and "
                     "written to guest memory (1 = all); the game uses them for its exposure");
REXCVAR_DEFINE_BOOL(masseffect_native_ramp_gamma, true, "MASSEFFECT",
                    "Native renderer: apply the gamma ramp the game loads at the output, like the Xbox 360 "
                    "display (without it, midtones and shadows come out darker). false: the image as is")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);

namespace masseffect::native {
namespace shaders {
#include "vulkan_spirv/guest_output_bilinear_ps.h"
#include "vulkan_spirv/guest_output_triangle_strip_rect_vs.h"
#include "shaders/masseffect_output_ramp_gamma_ps.h"
const uint32_t masseffect_edram_7e3_to_rgba8_cs[] = {
#include "masseffect_edram_7e3_to_rgba8.inc"
};
const uint32_t masseffect_edram_rgba8_to_7e3_cs[] = {
#include "masseffect_edram_rgba8_to_7e3.inc"
};
const uint32_t masseffect_edram_16f_to_16f_cs[] = {
#include "masseffect_edram_16f_to_16f.inc"
};
const uint32_t me_resolve_exp_bias_cs[] = {
#include "me_resolve_exp_bias.inc"
};
const uint32_t me_edram_depth_to_rgba8_cs[] = {
#include "me_edram_depth_to_rgba8.inc"
};
const uint32_t me_edram_depth_to_16f_cs[] = {
#include "me_edram_depth_to_16f.inc"
};
const uint32_t me_edram_import_vs[] = {
#include "me_edram_import.inc"
};
const uint32_t me_edram_color_to_depth_fs[] = {
#include "me_edram_color_to_depth.inc"
};
const uint32_t me_edram_color_to_color_fs[] = {
#include "me_edram_color_to_color.inc"
};
const uint32_t me_edram_r64_to_r64_fs[] = {
#include "me_edram_r64_to_r64.inc"
};
const uint32_t sa2_resolve_copy_fs[] = {
#include "sa2_resolve_copy.inc"
};
const uint32_t me_edram_raw64_to_rgba8_cs[] = {
#include "me_edram_raw64_to_rgba8.inc"
};
const uint32_t me_edram_rgba8_to_raw64_cs[] = {
#include "me_edram_rgba8_to_raw64.inc"
};
const uint32_t me_edram_raw64_to_16f_cs[] = {
#include "me_edram_raw64_to_16f.inc"
};
const uint32_t me_edram_16f_to_raw64_cs[] = {
#include "me_edram_16f_to_raw64.inc"
};
const uint32_t me_edram_raw64_to_raw64_cs[] = {
#include "me_edram_raw64_to_raw64.inc"
};
const uint32_t me_edram_depth_to_raw64_cs[] = {
#include "me_edram_depth_to_raw64.inc"
};
const uint32_t me_edram_raw64_to_depth_fs[] = {
#include "me_edram_raw64_to_depth.inc"
};
const uint32_t me_depth_resolve_guestspace_cs[] = {
#include "me_depth_resolve_guestspace.inc"
};
const uint32_t me_depth_resolve_guestspace_msaa2_cs[] = {
#include <me_depth_resolve_guestspace_msaa2_generated.inc>
};
const uint32_t me_edram_depth_to_depth_fs[] = {
#include "me_edram_depth_to_depth.inc"
};
const uint32_t me_edram_depth_to_stencil_fs[] = {
#include "me_edram_depth_to_stencil.inc"
};
const uint32_t me_edram_color_to_stencil_fs[] = {
#include "me_edram_color_to_stencil.inc"
};
const uint32_t me_edram_depth_to_depth_msaa2_fs[] = {
#include <me_edram_depth_to_depth_msaa2_generated.inc>
};
const uint32_t me_edram_depth_msaa2_to_depth_1x_fs[] = {
#include <me_edram_depth_msaa2_to_depth_1x_generated.inc>
};
const uint32_t me_edram_stencil_to_buffer_cs[] = {
#include <me_edram_stencil_to_buffer_generated.inc>
};
const uint32_t me_edram_stencil_msaa2_to_buffer_cs[] = {
#include <me_edram_stencil_msaa2_to_buffer_generated.inc>
};
const uint32_t me_edram_color_stencil_to_buffer_cs[] = {
#include <me_edram_color_stencil_to_buffer_generated.inc>
};
const uint32_t me_edram_depth_to_stencil_msaa2_fs[] = {
#include <me_edram_depth_to_stencil_msaa2_generated.inc>
};
const uint32_t me_edram_depth_msaa2_to_stencil_1x_fs[] = {
#include <me_edram_depth_msaa2_to_stencil_1x_generated.inc>
};
}

namespace {

namespace xenos = rex::graphics::xenos;
using rex::ui::vulkan::VulkanDevice;
using rex::ui::vulkan::VulkanPresenter;

constexpr VkFormat kColorFormat = VK_FORMAT_R8G8B8A8_UNORM;
constexpr uint32_t kMaxTargetHeight = 2048;
constexpr uint32_t kConversionsEDRAMPerSlot = 2048;
constexpr VkImageSubresourceRange kRangeColor = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
constexpr VkImageSubresourceRange kRangeDepth = {
    VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT, 0, 1, 0, 1};
using FnCopyImage = void(VKAPI_PTR*)(VkCommandBuffer, VkImage, VkImageLayout, VkImage,
                                        VkImageLayout, uint32_t, const VkImageCopy*);
using FnClearDepth = void(VKAPI_PTR*)(VkCommandBuffer, VkImage, VkImageLayout,
                                             const VkClearDepthStencilValue*, uint32_t,
                                             const VkImageSubresourceRange*);
using FnBlit = void(VKAPI_PTR*)(VkCommandBuffer, VkImage, VkImageLayout, VkImage, VkImageLayout,
                                uint32_t, const VkImageBlit*, VkFilter);

uint8_t ClassEdramFORMAT(uint32_t format) {
  using F = xenos::ColorRenderTargetFormat;
  switch (F(format)) {
    case F::k_8_8_8_8:
    case F::k_8_8_8_8_GAMMA: return 0;
    case F::k_2_10_10_10:
    case F::k_2_10_10_10_AS_10_10_10_10: return 2;
    case F::k_2_10_10_10_FLOAT:
    case F::k_2_10_10_10_FLOAT_AS_16_16_16_16: return 3;
    case F::k_16_16_16_16_FLOAT: return 7;
    default: return uint8_t(format);
  }
}

int32_t Fixed16p8(float value) {
  if (!(std::abs(value) >= 1.0f / 512.0f)) {
    return 0;
  }
  const double scaled = std::clamp(double(value) * 256.0, -2147483392.0, 2147483392.0);
  return int32_t(std::lround(scaled));
}

int32_t TileDisplacement2D(int32_t x, int32_t y, uint32_t pitch, uint32_t log2_bytes) {
  pitch = (pitch + 31) & ~uint32_t(31);
  const int32_t macro = ((x >> 5) + (y >> 5) * int32_t(pitch >> 5)) << (log2_bytes + 7);
  const int32_t micro = ((x & 7) + ((y & 0xE) << 2)) << log2_bytes;
  const int32_t offset = macro + ((micro & ~0xF) << 1) + (micro & 0xF) + ((y & 1) << 4);
  return ((offset & ~0x1FF) << 3) + ((y & 16) << 7) + ((offset & 0x1C0) << 2) +
         (((((y & 8) >> 2) + (x >> 3)) & 3) << 6) + (offset & 0x3F);
}

const std::array<uint16_t, 1024>& TableTile2DTexel4() {
  static const std::array<uint16_t, 1024> table = [] {
    std::array<uint16_t, 1024> t{};
    for (int32_t y = 0; y < 32; ++y) {
      for (int32_t x = 0; x < 32; ++x) {
        t[size_t(y) * 32 + size_t(x)] = uint16_t(TileDisplacement2D(x, y, 32, 2));
      }
    }
    return t;
  }();
  return table;
}

int32_t ExtenderSign15(uint32_t value) {
  return int32_t(value << 17) >> 17;
}

using Image = ImageNative;

struct Resolved {
  Image image;
  uint32_t guest_format = 0;
  bool swap_rb = false;
  uint64_t reads = 0;
  uint64_t revision = 0;
  uint64_t last_write = 0;
  uint64_t last_read = 0;
  uint32_t writes = 0;
  bool one_shot = false;
};
constexpr uint64_t kResolvedOneShotAge = 600;

struct ResolvedClip {
  uint32_t address = 0;
  Image image;
  VkImage source = VK_NULL_HANDLE;
  uint64_t revision = 0;
  VkDeviceSize bytes = 0;
};

struct ResolvedSleeping {
  uint32_t base = 0;
  Image image;
  VkDeviceSize bytes = 0;
  uint64_t order_retirement = 0;
};

struct TargetRead {
  uint32_t base = 0;
  uint32_t width = 0;
  uint32_t height = 0;
  uint64_t copies = 0;
  uint64_t skipped = 0;
};

struct CopyTarget {
  uint32_t width = 0;
  uint32_t height = 0;
  uint64_t copies = 0;
  uint64_t with_draws = 0;
  uint64_t draws = 0;
  uint64_t pixels = 0;
};

struct TargetState {
  bool clean_clear = false;
  uint64_t clear_value = 0;
  uint64_t draws_on_clear = 0;
  uint32_t used_height = 0;
};

struct Read {
  VkBuffer buffer = VK_NULL_HANDLE;
  VkDeviceMemory memory = VK_NULL_HANDLE;
  uint8_t* data = nullptr;
  VkDeviceSize bytes = 0;
  bool coherent = true;
};
struct PendingRead {
  Read* read;
  uint32_t base;
  int32_t x0;
  int32_t y0;
  uint32_t width;
  uint32_t height;
  uint32_t pitch;
  uint32_t target_height;
  uint32_t info;
};

constexpr uint32_t kSlotsOutput = 3;
constexpr uint32_t kMarksPerSlot = 8192;
constexpr uint8_t kGpuEnd = 0xFF;
constexpr uint32_t kStatsPerSlot = 64;
constexpr uint32_t kCountersStat = 3;
constexpr uint32_t kStatsDrawPerSlot = 8192;
constexpr uint32_t kLabelsShader = 512;

struct SlotWork {
  VkCommandPool pool_work = VK_NULL_HANDLE;
  VkCommandPool pool_upload = VK_NULL_HANDLE;
  VkCommandBuffer work = VK_NULL_HANDLE;
  VkCommandBuffer upload = VK_NULL_HANDLE;
  VkFence fence = VK_NULL_HANDLE;
  VkDescriptorPool pool_conversion_edram = VK_NULL_HANDLE;
  VkDescriptorPool pool_conversion_depth_edram = VK_NULL_HANDLE;
  VkDescriptorPool pool_import_depth_edram = VK_NULL_HANDLE;
  VkDescriptorPool pool_conv_color_frag = VK_NULL_HANDLE;
  VkDescriptorPool pool_stencil_copy = VK_NULL_HANDLE;
  VkBuffer buffer_stencil_copy = VK_NULL_HANDLE;
  VkDeviceMemory memory_stencil_copy = VK_NULL_HANDLE;
  uint32_t conversions_edram = 0;
  bool pending = false;
  uint64_t order = 0;
  std::chrono::steady_clock::time_point sent{};
  std::vector<PendingRead> reads;
  std::vector<uint8_t> categories;
  std::vector<uint32_t> labels;
  std::vector<uint64_t> descriptions;
  std::vector<uint32_t> draws_mark;
  bool precise_marks = false;
  bool ab_off = false;
  std::vector<std::pair<uint32_t, uint8_t>> stats;
  std::vector<std::pair<uint32_t, uint16_t>> stats_draw;
  std::vector<uint32_t> draw_ps;
  std::vector<uint32_t> draw_vs;
};

class TargetsVulkan final : public TargetsNative, public ContextTargets {
 public:
  TargetsVulkan(const VulkanDevice* vulkan_device, rex::memory::Memory* memory)
      : vulkan_device_(vulkan_device),
        dfn_(deferred::Table(vulkan_device->functions())),
        device_(vulkan_device->device()),
        memory_(memory),
        family_(vulkan_device->queue_family_graphics_compute()) {
    resolved_pool_startup_eligible_ =
        !REXCVAR_GET(masseffect_native_resolver_no_copy);
  }

  ~TargetsVulkan() override {
    ++waits_gpu_reason_[1]; WaitGpu();
    draws_.reset();
    for (const auto& [image, framebuffer] : framebuffers_import_depth_edram_)
      if (framebuffer) dfn_.vkDestroyFramebuffer(device_, framebuffer, nullptr);
    framebuffers_import_depth_edram_.clear();
    for (const auto& [key, framebuffer] : framebuffers_conv_color_frag_)
      if (framebuffer) dfn_.vkDestroyFramebuffer(device_, framebuffer, nullptr);
    framebuffers_conv_color_frag_.clear();
    for (const auto& [image, view] : views_raw64_rt_edram_) dfn_.vkDestroyImageView(device_, view, nullptr);
    views_raw64_rt_edram_.clear();
    if (fs_conv_r64_frag_) dfn_.vkDestroyShaderModule(device_, fs_conv_r64_frag_, nullptr);
    if (fs_resolve_copy_) dfn_.vkDestroyShaderModule(device_, fs_resolve_copy_, nullptr);
    for (const auto& [format, pass] : passes_conv_color_frag_) {
      if (pass.pipeline) dfn_.vkDestroyPipeline(device_, pass.pipeline, nullptr);
      if (pass.render_pass) dfn_.vkDestroyRenderPass(device_, pass.render_pass, nullptr);
    }
    if (vs_conv_color_frag_) dfn_.vkDestroyShaderModule(device_, vs_conv_color_frag_, nullptr);
    if (fs_conv_color_frag_) dfn_.vkDestroyShaderModule(device_, fs_conv_color_frag_, nullptr);
    if (layout_pipeline_conv_color_frag_)
      dfn_.vkDestroyPipelineLayout(device_, layout_pipeline_conv_color_frag_, nullptr);
    if (layout_conv_color_frag_)
      dfn_.vkDestroyDescriptorSetLayout(device_, layout_conv_color_frag_, nullptr);
    for (const auto& [format, pass] : passes_import_depth_edram_) {
      for (VkPipeline p : pass.pipelines) if (p) dfn_.vkDestroyPipeline(device_, p, nullptr);
      for (VkPipeline p : pass.pipelines_fast) if (p) dfn_.vkDestroyPipeline(device_, p, nullptr);
      if (pass.render_pass) dfn_.vkDestroyRenderPass(device_, pass.render_pass, nullptr);
    }
    if (vs_import_depth_edram_) dfn_.vkDestroyShaderModule(device_, vs_import_depth_edram_, nullptr);
    if (fs_import_depth_edram_) dfn_.vkDestroyShaderModule(device_, fs_import_depth_edram_, nullptr);
    if (fs_depth_to_depth_edram_) dfn_.vkDestroyShaderModule(device_, fs_depth_to_depth_edram_, nullptr);
    if (fs_depth_to_stencil_edram_) dfn_.vkDestroyShaderModule(device_, fs_depth_to_stencil_edram_, nullptr);
    if (fs_color_to_stencil_edram_) dfn_.vkDestroyShaderModule(device_, fs_color_to_stencil_edram_, nullptr);
    if (fs_stencil_msaa2_edram_) dfn_.vkDestroyShaderModule(device_, fs_stencil_msaa2_edram_, nullptr);
    if (fs_stencil_msaa2_to_1x_edram_) dfn_.vkDestroyShaderModule(device_, fs_stencil_msaa2_to_1x_edram_, nullptr);
    if (fs_depth_to_depth_msaa2_edram_)
      dfn_.vkDestroyShaderModule(device_, fs_depth_to_depth_msaa2_edram_, nullptr);
    if (fs_depth_msaa2_to_depth_1x_edram_)
      dfn_.vkDestroyShaderModule(device_, fs_depth_msaa2_to_depth_1x_edram_, nullptr);
    if (pipeline_resolve_depth_msaa2_edram_)
      dfn_.vkDestroyPipeline(device_, pipeline_resolve_depth_msaa2_edram_, nullptr);
    if (shader_resolve_depth_msaa2_edram_)
      dfn_.vkDestroyShaderModule(device_, shader_resolve_depth_msaa2_edram_, nullptr);
    if (fs_raw64_to_depth_edram_) dfn_.vkDestroyShaderModule(device_, fs_raw64_to_depth_edram_, nullptr);
    for (const auto& [image, view] : views_raw64_edram_) dfn_.vkDestroyImageView(device_, view, nullptr);
    views_raw64_edram_.clear();
    if (layout_pipeline_import_depth_edram_)
      dfn_.vkDestroyPipelineLayout(device_, layout_pipeline_import_depth_edram_, nullptr);
    if (layout_import_depth_edram_)
      dfn_.vkDestroyDescriptorSetLayout(device_, layout_import_depth_edram_, nullptr);
    for (const auto& [image, views] : views_depth_edram_) {
      if (views.depth) dfn_.vkDestroyImageView(device_, views.depth, nullptr);
      if (views.stencil) dfn_.vkDestroyImageView(device_, views.stencil, nullptr);
    }
    views_depth_edram_.clear();
    for (auto& [key, image] : depths_) {
      Destroy(image);
    }
    for (auto& [key, image] : targets_) {
      Destroy(image);
    }
    for (auto& [format, image] : edram4_split_scratch_) Destroy(image);
    edram4_split_scratch_.clear();
    for (auto& [key, resolved] : resolved_) {
      Destroy(resolved.image);
    }
    for (auto& [key, resolved] : parked_resolved_) Destroy(resolved.image);
    for (auto& sleeping : resolved_sleeping_) Destroy(sleeping.image);
    for (auto& clip : resolved_clips_) Destroy(clip.image);
    for (ImageFront& replenished : fronts_images_) {
      Destroy(replenished.image);
    }
    pending_reads_.clear();
    for (SlotWork& slot : slots_) {
      slot.reads.clear();
    }
    for (auto& [key, read] : reads_) {
      DestroyRead(read);
    }
    for (auto& f : framebuffers_) {
      if (f.framebuffer != VK_NULL_HANDLE) {
        dfn_.vkDestroyFramebuffer(device_, f.framebuffer, nullptr);
      }
    }
    if (pipeline_ != VK_NULL_HANDLE) dfn_.vkDestroyPipeline(device_, pipeline_, nullptr);
    for (VkPipeline p : pipelines_conversion_edram_) {
      if (p != VK_NULL_HANDLE) dfn_.vkDestroyPipeline(device_, p, nullptr);
    }
    for (VkShaderModule m : shaders_conversion_edram_) {
      if (m != VK_NULL_HANDLE) dfn_.vkDestroyShaderModule(device_, m, nullptr);
    }
    if (layout_pipeline_conversion_edram_ != VK_NULL_HANDLE)
      dfn_.vkDestroyPipelineLayout(device_, layout_pipeline_conversion_edram_, nullptr);
    if (layout_conversion_edram_ != VK_NULL_HANDLE)
      dfn_.vkDestroyDescriptorSetLayout(device_, layout_conversion_edram_, nullptr);
    for (VkPipeline p : pipelines_conversion_depth_edram_)
      if (p) dfn_.vkDestroyPipeline(device_, p, nullptr);
    for (VkShaderModule m : shaders_conversion_depth_edram_)
      if (m) dfn_.vkDestroyShaderModule(device_, m, nullptr);
    if (layout_pipeline_conversion_depth_edram_)
      dfn_.vkDestroyPipelineLayout(device_, layout_pipeline_conversion_depth_edram_, nullptr);
    if (layout_conversion_depth_edram_)
      dfn_.vkDestroyDescriptorSetLayout(device_, layout_conversion_depth_edram_, nullptr);
    if (sampler_depth_edram_) dfn_.vkDestroySampler(device_, sampler_depth_edram_, nullptr);
    for (VkPipeline p : pipelines_ramp_) {
      if (p != VK_NULL_HANDLE) dfn_.vkDestroyPipeline(device_, p, nullptr);
    }
    if (fs_ramp_ != VK_NULL_HANDLE) dfn_.vkDestroyShaderModule(device_, fs_ramp_, nullptr);
    for (RampOutput& ramp : ramps_output_) {
      if (ramp.buffer != VK_NULL_HANDLE) dfn_.vkDestroyBuffer(device_, ramp.buffer, nullptr);
      if (ramp.memory != VK_NULL_HANDLE) dfn_.vkFreeMemory(device_, ramp.memory, nullptr);
    }
    if (layout_pipeline_ != VK_NULL_HANDLE)
      dfn_.vkDestroyPipelineLayout(device_, layout_pipeline_, nullptr);
    if (pool_descriptors_ != VK_NULL_HANDLE)
      dfn_.vkDestroyDescriptorPool(device_, pool_descriptors_, nullptr);
    if (layout_descriptors_ != VK_NULL_HANDLE)
      dfn_.vkDestroyDescriptorSetLayout(device_, layout_descriptors_, nullptr);
    if (sampler_ != VK_NULL_HANDLE) dfn_.vkDestroySampler(device_, sampler_, nullptr);
    if (vs_ != VK_NULL_HANDLE) dfn_.vkDestroyShaderModule(device_, vs_, nullptr);
    if (fs_ != VK_NULL_HANDLE) dfn_.vkDestroyShaderModule(device_, fs_, nullptr);
    if (render_pass_output_ != VK_NULL_HANDLE)
      dfn_.vkDestroyRenderPass(device_, render_pass_output_, nullptr);
    for (SlotWork& slot : slots_) {
      if (slot.pool_conversion_edram != VK_NULL_HANDLE)
        dfn_.vkDestroyDescriptorPool(device_, slot.pool_conversion_edram, nullptr);
      if (slot.pool_conversion_depth_edram)
        dfn_.vkDestroyDescriptorPool(device_, slot.pool_conversion_depth_edram, nullptr);
      if (slot.pool_import_depth_edram)
        dfn_.vkDestroyDescriptorPool(device_, slot.pool_import_depth_edram, nullptr);
      if (slot.pool_conv_color_frag)
        dfn_.vkDestroyDescriptorPool(device_, slot.pool_conv_color_frag, nullptr);
      if (slot.pool_stencil_copy) dfn_.vkDestroyDescriptorPool(device_, slot.pool_stencil_copy, nullptr);
      if (slot.buffer_stencil_copy) dfn_.vkDestroyBuffer(device_, slot.buffer_stencil_copy, nullptr);
      if (slot.memory_stencil_copy) dfn_.vkFreeMemory(device_, slot.memory_stencil_copy, nullptr);
      if (slot.fence != VK_NULL_HANDLE) dfn_.vkDestroyFence(device_, slot.fence, nullptr);
      if (slot.pool_work != VK_NULL_HANDLE)
        dfn_.vkDestroyCommandPool(device_, slot.pool_work, nullptr);
      if (slot.pool_upload != VK_NULL_HANDLE)
        dfn_.vkDestroyCommandPool(device_, slot.pool_upload, nullptr);
    }
    if (queries_ != VK_NULL_HANDLE) dfn_.vkDestroyQueryPool(device_, queries_, nullptr);
    if (marks_draw_ != VK_NULL_HANDLE) dfn_.vkDestroyQueryPool(device_, marks_draw_, nullptr);
    for (uint32_t i = 0; i < kSlotsOutput; ++i) {
      if (fences_output_[i] != VK_NULL_HANDLE) dfn_.vkDestroyFence(device_, fences_output_[i], nullptr);
      if (pools_output_[i] != VK_NULL_HANDLE) dfn_.vkDestroyCommandPool(device_, pools_output_[i], nullptr);
    }
  }

  bool Initialize() {
    copy_image_ = reinterpret_cast<FnCopyImage>(
        deferred::Proc(vulkan_device_->vulkan_instance()->functions().vkGetDeviceProcAddr, device_, "vkCmdCopyImage"));
    if (!copy_image_) {
      REXLOG_ERROR("[native] targets: the driver does not provide vkCmdCopyImage");
      return false;
    }
    clear_depth_ = reinterpret_cast<FnClearDepth>(
        deferred::Proc(vulkan_device_->vulkan_instance()->functions().vkGetDeviceProcAddr, device_, "vkCmdClearDepthStencilImage"));
    blit_ = reinterpret_cast<FnBlit>(
        deferred::Proc(vulkan_device_->vulkan_instance()->functions().vkGetDeviceProcAddr, device_, "vkCmdBlitImage"));
    const VkFormatFeatureFlags kUsesDepth =
        VK_FORMAT_FEATURE_DEPTH_STENCIL_ATTACHMENT_BIT | VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT |
        VK_FORMAT_FEATURE_TRANSFER_SRC_BIT | VK_FORMAT_FEATURE_TRANSFER_DST_BIT;
    const VkFormatFeatureFlags kScaledUses =
        VK_FORMAT_FEATURE_BLIT_SRC_BIT | VK_FORMAT_FEATURE_BLIT_DST_BIT;
    VkFormatProperties raw64_properties{};
    vulkan_device_->vulkan_instance()->functions().vkGetPhysicalDeviceFormatProperties(
        vulkan_device_->physical_device(), VK_FORMAT_R16G16B16A16_UINT, &raw64_properties);
    const VkFormatFeatureFlags raw64_needed = VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT | VK_FORMAT_FEATURE_STORAGE_IMAGE_BIT;
    raw64_edram_supported_ = (raw64_properties.optimalTilingFeatures & raw64_needed) == raw64_needed;
    VkFormatFeatureFlags chosen_uses = 0;
    for (const VkFormat candidate : {VK_FORMAT_D24_UNORM_S8_UINT, VK_FORMAT_D32_SFLOAT_S8_UINT}) {
      VkFormatProperties properties{};
      vulkan_device_->vulkan_instance()->functions().vkGetPhysicalDeviceFormatProperties(
          vulkan_device_->physical_device(), candidate, &properties);
      const VkFormatFeatureFlags uses = properties.optimalTilingFeatures & kUsesDepth;
      if (!(uses & VK_FORMAT_FEATURE_DEPTH_STENCIL_ATTACHMENT_BIT)) {
        continue;
      }
      if (format_depth_ == VK_FORMAT_UNDEFINED || uses == kUsesDepth) {
        format_depth_ = candidate;
        chosen_uses = uses;
        scalable_depth_ =
            (properties.optimalTilingFeatures & kScaledUses) == kScaledUses;
      }
      if (uses == kUsesDepth) {
        break;
      }
    }
    if (format_depth_ != VK_FORMAT_UNDEFINED) {
      const VkFormatFeatureFlags missing = kUsesDepth & ~chosen_uses;
      REXLOG_INFO("[native] targets: depth format {}{}{}{}",
                  format_depth_ == VK_FORMAT_D24_UNORM_S8_UINT ? "D24S8" : "D32S8",
                  (missing & VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT) ? ", no sampling" : "",
                  (missing & VK_FORMAT_FEATURE_TRANSFER_SRC_BIT) ? ", no copy source" : "",
                  (missing & VK_FORMAT_FEATURE_TRANSFER_DST_BIT) ? ", no copy destination" : "");
      if (!scalable_depth_) {
        REXLOG_INFO("[native] targets: the driver cannot scale depth: the shadow map stays at its size");
      }
    }
    VkCommandPoolCreateInfo info_pool{};
    info_pool.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO;
    info_pool.queueFamilyIndex = family_;
    VkCommandBufferAllocateInfo reserve{};
    reserve.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
    reserve.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
    reserve.commandBufferCount = 1;
    VkFenceCreateInfo info_fence{};
    info_fence.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO;
    for (SlotWork& slot : slots_) {
      if (dfn_.vkCreateCommandPool(device_, &info_pool, nullptr, &slot.pool_work) !=
              VK_SUCCESS ||
          dfn_.vkCreateCommandPool(device_, &info_pool, nullptr, &slot.pool_upload) !=
              VK_SUCCESS ||
          dfn_.vkCreateFence(device_, &info_fence, nullptr, &slot.fence) != VK_SUCCESS) {
        return false;
      }
      reserve.commandPool = slot.pool_work;
      if (dfn_.vkAllocateCommandBuffers(device_, &reserve, &slot.work) != VK_SUCCESS) {
        return false;
      }
      reserve.commandPool = slot.pool_upload;
      if (dfn_.vkAllocateCommandBuffers(device_, &reserve, &slot.upload) != VK_SUCCESS) {
        return false;
      }
    }
    VkDescriptorSetLayoutBinding bindings_conversion[2]{};
    for (uint32_t i = 0; i < 2; ++i) {
      bindings_conversion[i].binding = i;
      bindings_conversion[i].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
      bindings_conversion[i].descriptorCount = 1;
      bindings_conversion[i].stageFlags = VK_SHADER_STAGE_COMPUTE_BIT;
    }
    VkDescriptorSetLayoutCreateInfo info_layout_conversion{};
    info_layout_conversion.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO;
    info_layout_conversion.bindingCount = 2;
    info_layout_conversion.pBindings = bindings_conversion;
    if (dfn_.vkCreateDescriptorSetLayout(device_, &info_layout_conversion, nullptr,
                                         &layout_conversion_edram_) != VK_SUCCESS) {
      return false;
    }
    VkPushConstantRange range_conversion{};
    range_conversion.stageFlags = VK_SHADER_STAGE_COMPUTE_BIT;
    range_conversion.size = sizeof(uint32_t) * 17;
    VkPipelineLayoutCreateInfo info_layout_pipeline_conversion{};
    info_layout_pipeline_conversion.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
    info_layout_pipeline_conversion.setLayoutCount = 1;
    info_layout_pipeline_conversion.pSetLayouts = &layout_conversion_edram_;
    info_layout_pipeline_conversion.pushConstantRangeCount = 1;
    info_layout_pipeline_conversion.pPushConstantRanges = &range_conversion;
    if (dfn_.vkCreatePipelineLayout(device_, &info_layout_pipeline_conversion, nullptr,
                                    &layout_pipeline_conversion_edram_) != VK_SUCCESS) {
      return false;
    }
const std::array<std::pair<const uint32_t*, size_t>, 9> codes_conversion{{
        {shaders::masseffect_edram_7e3_to_rgba8_cs, sizeof(shaders::masseffect_edram_7e3_to_rgba8_cs)},
        {shaders::masseffect_edram_rgba8_to_7e3_cs, sizeof(shaders::masseffect_edram_rgba8_to_7e3_cs)},
        {shaders::masseffect_edram_16f_to_16f_cs, sizeof(shaders::masseffect_edram_16f_to_16f_cs)},
        {shaders::me_resolve_exp_bias_cs, sizeof(shaders::me_resolve_exp_bias_cs)},
        {shaders::me_edram_raw64_to_rgba8_cs, sizeof(shaders::me_edram_raw64_to_rgba8_cs)},
        {shaders::me_edram_rgba8_to_raw64_cs, sizeof(shaders::me_edram_rgba8_to_raw64_cs)},
        {shaders::me_edram_raw64_to_16f_cs, sizeof(shaders::me_edram_raw64_to_16f_cs)},
        {shaders::me_edram_16f_to_raw64_cs, sizeof(shaders::me_edram_16f_to_raw64_cs)},
        {shaders::me_edram_raw64_to_raw64_cs, sizeof(shaders::me_edram_raw64_to_raw64_cs)},
    }};
    for (uint32_t i = 0; i < codes_conversion.size(); ++i) {
      VkShaderModuleCreateInfo info_module_conversion{};
      info_module_conversion.sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO;
      info_module_conversion.codeSize = codes_conversion[i].second;
      info_module_conversion.pCode = codes_conversion[i].first;
      if (dfn_.vkCreateShaderModule(device_, &info_module_conversion, nullptr,
                                    &shaders_conversion_edram_[i]) != VK_SUCCESS) {
        return false;
      }
      VkComputePipelineCreateInfo info_pipeline_conversion{};
      info_pipeline_conversion.sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO;
      info_pipeline_conversion.stage.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
      info_pipeline_conversion.stage.stage = VK_SHADER_STAGE_COMPUTE_BIT;
      info_pipeline_conversion.stage.module = shaders_conversion_edram_[i];
      info_pipeline_conversion.stage.pName = "main";
      info_pipeline_conversion.layout = layout_pipeline_conversion_edram_;
      if (dfn_.vkCreateComputePipelines(device_, VK_NULL_HANDLE, 1, &info_pipeline_conversion,
                                        nullptr, &pipelines_conversion_edram_[i]) != VK_SUCCESS) {
        return false;
      }
    }
    VkDescriptorPoolSize pool_size_conversion{VK_DESCRIPTOR_TYPE_STORAGE_IMAGE,
                                                 kConversionsEDRAMPerSlot * 2};
    VkDescriptorPoolCreateInfo info_pool_conversion{};
    info_pool_conversion.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO;
    info_pool_conversion.maxSets = kConversionsEDRAMPerSlot;
    info_pool_conversion.poolSizeCount = 1;
    info_pool_conversion.pPoolSizes = &pool_size_conversion;
    for (SlotWork& slot : slots_) {
      if (dfn_.vkCreateDescriptorPool(device_, &info_pool_conversion, nullptr,
                                      &slot.pool_conversion_edram) != VK_SUCCESS) {
        return false;
      }
    }
    VkDescriptorSetLayoutBinding bindings_depth[3]{};
    for (uint32_t i = 0; i < 3; ++i) {
      bindings_depth[i].binding = i;
      bindings_depth[i].descriptorType = i == 1 ? VK_DESCRIPTOR_TYPE_STORAGE_IMAGE
                                              : VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
      bindings_depth[i].descriptorCount = 1;
      bindings_depth[i].stageFlags = VK_SHADER_STAGE_COMPUTE_BIT;
    }
    info_layout_conversion.bindingCount = 3;
    info_layout_conversion.pBindings = bindings_depth;
    if (dfn_.vkCreateDescriptorSetLayout(device_, &info_layout_conversion, nullptr,
                                         &layout_conversion_depth_edram_) != VK_SUCCESS) return false;
    info_layout_pipeline_conversion.pSetLayouts = &layout_conversion_depth_edram_;
    if (dfn_.vkCreatePipelineLayout(device_, &info_layout_pipeline_conversion, nullptr,
                                     &layout_pipeline_conversion_depth_edram_) != VK_SUCCESS) return false;
    const std::array<std::pair<const uint32_t*, size_t>, 4> codes_depth{{
        {shaders::me_edram_depth_to_rgba8_cs, sizeof(shaders::me_edram_depth_to_rgba8_cs)},
        {shaders::me_edram_depth_to_16f_cs, sizeof(shaders::me_edram_depth_to_16f_cs)},
        {shaders::me_edram_depth_to_raw64_cs, sizeof(shaders::me_edram_depth_to_raw64_cs)},
        {shaders::me_depth_resolve_guestspace_cs, sizeof(shaders::me_depth_resolve_guestspace_cs)},
    }};
    for (uint32_t i = 0; i < codes_depth.size(); ++i) {
      VkShaderModuleCreateInfo module{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
      module.codeSize = codes_depth[i].second;
      module.pCode = codes_depth[i].first;
      if (dfn_.vkCreateShaderModule(device_, &module, nullptr,
                                     &shaders_conversion_depth_edram_[i]) != VK_SUCCESS) return false;
      VkComputePipelineCreateInfo pipeline{VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO};
      pipeline.stage.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
      pipeline.stage.stage = VK_SHADER_STAGE_COMPUTE_BIT;
      pipeline.stage.module = shaders_conversion_depth_edram_[i];
      pipeline.stage.pName = "main";
      pipeline.layout = layout_pipeline_conversion_depth_edram_;
      if (dfn_.vkCreateComputePipelines(device_, VK_NULL_HANDLE, 1, &pipeline, nullptr,
                                          &pipelines_conversion_depth_edram_[i]) != VK_SUCCESS) return false;
    }
    VkDescriptorPoolSize depth_sizes[2] = {
        {VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, kConversionsEDRAMPerSlot * 2},
        {VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, kConversionsEDRAMPerSlot}};
    info_pool_conversion.poolSizeCount = 2;
    info_pool_conversion.pPoolSizes = depth_sizes;
    for (SlotWork& slot : slots_)
      if (dfn_.vkCreateDescriptorPool(device_, &info_pool_conversion, nullptr,
                                       &slot.pool_conversion_depth_edram) != VK_SUCCESS) return false;
    VkSamplerCreateInfo depth_sampler{VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
    depth_sampler.magFilter = depth_sampler.minFilter = VK_FILTER_NEAREST;
    depth_sampler.mipmapMode = VK_SAMPLER_MIPMAP_MODE_NEAREST;
    depth_sampler.addressModeU = depth_sampler.addressModeV = depth_sampler.addressModeW =
        VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    if (dfn_.vkCreateSampler(device_, &depth_sampler, nullptr, &sampler_depth_edram_) != VK_SUCCESS)
      return false;
    for (uint32_t i = 0; i < kSlotsOutput; ++i) {
      if (dfn_.vkCreateCommandPool(device_, &info_pool, nullptr, &pools_output_[i]) != VK_SUCCESS) {
        return false;
      }
      reserve.commandPool = pools_output_[i];
      if (dfn_.vkAllocateCommandBuffers(device_, &reserve, &commands_output_[i]) != VK_SUCCESS) {
        return false;
      }
      if (dfn_.vkCreateFence(device_, &info_fence, nullptr, &fences_output_[i]) != VK_SUCCESS) {
        return false;
      }
    }
    used_slots_ = uint32_t(std::clamp(REXCVAR_GET(masseffect_native_slots_work), 1,
                                          int32_t(slots_.size())));
    REXLOG_INFO("[native] targets: work slots (masseffect_native_slots_work) = {} of {}", used_slots_,
                slots_.size());
    output_no_wait_ = REXCVAR_GET(masseffect_native_output_no_wait);
    invalidate_each_copy_ = REXCVAR_GET(masseffect_native_invalidate_textures_each_copy);
    REXLOG_INFO("[native] targets: texture caches dropped on every copy (masseffect_native_invalidate_textures_each_copy) = {}",
                invalidate_each_copy_ ? "YES" : "no");
    REXLOG_INFO("[native] targets: output does not wait for the previous one (masseffect_native_output_no_wait) = {}",
                output_no_wait_ ? "YES" : "no");
    precise_marks_ = REXCVAR_GET(masseffect_native_precise_marks);
    marks_categories_ = REXCVAR_GET(masseffect_gpu_marks_categories);
    REXLOG_INFO("[native] targets: GPU timestamps per category (masseffect_gpu_marks_categories) = {}",
                marks_categories_ ? "YES" : "no");
    REXLOG_INFO("[native] targets: precise GPU timestamps (masseffect_native_precise_marks) = {}",
                precise_marks_ ? "YES" : "no");
    {
      const auto& ifn = vulkan_device_->vulkan_instance()->functions();
      uint32_t families = 0;
      ifn.vkGetPhysicalDeviceQueueFamilyProperties(vulkan_device_->physical_device(), &families,
                                                   nullptr);
      std::vector<VkQueueFamilyProperties> queues(families);
      ifn.vkGetPhysicalDeviceQueueFamilyProperties(vulkan_device_->physical_device(), &families,
                                                   queues.data());
      VkPhysicalDeviceProperties physical{};
      ifn.vkGetPhysicalDeviceProperties(vulkan_device_->physical_device(), &physical);
      write_mark_ = reinterpret_cast<FnWriteMark>(
          deferred::Proc(ifn.vkGetDeviceProcAddr, device_, "vkCmdWriteTimestamp"));
      read_queries_ = reinterpret_cast<FnReadQueries>(
          deferred::Proc(ifn.vkGetDeviceProcAddr, device_, "vkGetQueryPoolResults"));
      if (family_ < families && queues[family_].timestampValidBits && write_mark_ &&
          read_queries_ && physical.limits.timestampPeriod > 0.0f) {
        VkQueryPoolCreateInfo info_queries{};
        info_queries.sType = VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO;
        info_queries.queryType = VK_QUERY_TYPE_TIMESTAMP;
        info_queries.queryCount = uint32_t(slots_.size() * kMarksPerSlot);
        if (dfn_.vkCreateQueryPool(device_, &info_queries, nullptr, &queries_) != VK_SUCCESS) {
          queries_ = VK_NULL_HANDLE;
        }
        period_mark_ns_ = physical.limits.timestampPeriod;
      }
      REXLOG_INFO("[native] targets: GPU time per Swap {}",
                  queries_ != VK_NULL_HANDLE ? "measured with timestamps"
                                               : "not available (the queue has no timestamps)");
      if (vulkan_device_->properties().pipelineStatisticsQuery && read_queries_) {
        VkQueryPoolCreateInfo info_stats{};
        info_stats.sType = VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO;
        info_stats.queryType = VK_QUERY_TYPE_PIPELINE_STATISTICS;
        info_stats.queryCount = uint32_t(slots_.size() * kStatsPerSlot);
        info_stats.pipelineStatistics =
            VK_QUERY_PIPELINE_STATISTIC_VERTEX_SHADER_INVOCATIONS_BIT |
            VK_QUERY_PIPELINE_STATISTIC_CLIPPING_PRIMITIVES_BIT |
            VK_QUERY_PIPELINE_STATISTIC_FRAGMENT_SHADER_INVOCATIONS_BIT;
        if (dfn_.vkCreateQueryPool(device_, &info_stats, nullptr, &stats_) != VK_SUCCESS) {
          stats_ = VK_NULL_HANDLE;
        }
      }
      if (stats_ != VK_NULL_HANDLE) {
        VkQueryPoolCreateInfo info_draw{};
        info_draw.sType = VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO;
        info_draw.queryType = VK_QUERY_TYPE_PIPELINE_STATISTICS;
        info_draw.queryCount = uint32_t(slots_.size() * kStatsDrawPerSlot);
        info_draw.pipelineStatistics =
            VK_QUERY_PIPELINE_STATISTIC_VERTEX_SHADER_INVOCATIONS_BIT |
            VK_QUERY_PIPELINE_STATISTIC_CLIPPING_PRIMITIVES_BIT |
            VK_QUERY_PIPELINE_STATISTIC_FRAGMENT_SHADER_INVOCATIONS_BIT;
        if (dfn_.vkCreateQueryPool(device_, &info_draw, nullptr, &stats_draw_) != VK_SUCCESS) {
          stats_draw_ = VK_NULL_HANDLE;
        }
        if (stats_draw_ != VK_NULL_HANDLE && queries_ != VK_NULL_HANDLE) {
          VkQueryPoolCreateInfo info_marks_draw{};
          info_marks_draw.sType = VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO;
          info_marks_draw.queryType = VK_QUERY_TYPE_TIMESTAMP;
          info_marks_draw.queryCount = uint32_t(slots_.size() * kStatsDrawPerSlot * 2);
          if (dfn_.vkCreateQueryPool(device_, &info_marks_draw, nullptr, &marks_draw_) != VK_SUCCESS) {
            marks_draw_ = VK_NULL_HANDLE;
          }
        }
      }
      REXLOG_INFO("[native] targets: pipeline statistics per pass {}",
                  stats_ != VK_NULL_HANDLE ? "available (masseffect_native_stats_pipeline)"
                                                  : "not available");
    }

    VkSamplerCreateInfo info_sampler{};
    info_sampler.sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO;
    info_sampler.magFilter = VK_FILTER_LINEAR;
    info_sampler.minFilter = VK_FILTER_LINEAR;
    info_sampler.mipmapMode = VK_SAMPLER_MIPMAP_MODE_NEAREST;
    info_sampler.addressModeU = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    info_sampler.addressModeV = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    info_sampler.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    if (dfn_.vkCreateSampler(device_, &info_sampler, nullptr, &sampler_) != VK_SUCCESS) {
      return false;
    }

    VkDescriptorSetLayoutBinding bindings[3]{};
    bindings[0].binding = 0;
    bindings[0].descriptorType = VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE;
    bindings[0].descriptorCount = 1;
    bindings[0].stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT;
    bindings[1].binding = 1;
    bindings[1].descriptorType = VK_DESCRIPTOR_TYPE_SAMPLER;
    bindings[1].descriptorCount = 1;
    bindings[1].stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT;
    bindings[1].pImmutableSamplers = &sampler_;
    bindings[2].binding = 2;
    bindings[2].descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
    bindings[2].descriptorCount = 1;
    bindings[2].stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT;
    VkDescriptorSetLayoutCreateInfo info_layout{};
    info_layout.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO;
    info_layout.bindingCount = 3;
    info_layout.pBindings = bindings;
    if (dfn_.vkCreateDescriptorSetLayout(device_, &info_layout, nullptr, &layout_descriptors_) !=
        VK_SUCCESS) {
      return false;
    }
    VkPushConstantRange ranges[2]{};
    ranges[0].stageFlags = VK_SHADER_STAGE_VERTEX_BIT;
    ranges[0].offset = 0;
    ranges[0].size = 16;
    ranges[1].stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT;
    ranges[1].offset = 16;
    ranges[1].size = 16;
    VkPipelineLayoutCreateInfo info_pipeline_layout{};
    info_pipeline_layout.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
    info_pipeline_layout.setLayoutCount = 1;
    info_pipeline_layout.pSetLayouts = &layout_descriptors_;
    info_pipeline_layout.pushConstantRangeCount = 2;
    info_pipeline_layout.pPushConstantRanges = ranges;
    if (dfn_.vkCreatePipelineLayout(device_, &info_pipeline_layout, nullptr, &layout_pipeline_) !=
        VK_SUCCESS) {
      return false;
    }
    VkDescriptorPoolSize sizes[3] = {{VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, kSlotsOutput},
                                       {VK_DESCRIPTOR_TYPE_SAMPLER, kSlotsOutput},
                                       {VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, kSlotsOutput}};
    VkDescriptorPoolCreateInfo info_pool_desc{};
    info_pool_desc.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO;
    info_pool_desc.maxSets = kSlotsOutput;
    info_pool_desc.poolSizeCount = 3;
    info_pool_desc.pPoolSizes = sizes;
    if (dfn_.vkCreateDescriptorPool(device_, &info_pool_desc, nullptr, &pool_descriptors_) !=
        VK_SUCCESS) {
      return false;
    }
    VkDescriptorSetAllocateInfo reserve_desc{};
    reserve_desc.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
    reserve_desc.descriptorPool = pool_descriptors_;
    reserve_desc.descriptorSetCount = 1;
    reserve_desc.pSetLayouts = &layout_descriptors_;
    for (uint32_t i = 0; i < kSlotsOutput; ++i) {
      if (dfn_.vkAllocateDescriptorSets(device_, &reserve_desc, &descriptors_output_[i]) != VK_SUCCESS) {
        return false;
      }
    }
    ramp_gamma_ = REXCVAR_GET(masseffect_native_ramp_gamma);
    if (ramp_gamma_) RecomputeRamp();
    for (uint32_t i = 0; i < kSlotsOutput && ramp_gamma_; ++i) {
      RampOutput& ramp = ramps_output_[i];
      uint32_t type = 0;
      void* mapped = nullptr;
      if (!rex::ui::vulkan::util::CreateDedicatedAllocationBuffer(
              vulkan_device_, sizeof(ramp_values_), VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT,
              rex::ui::vulkan::util::MemoryPurpose::kUpload, ramp.buffer, ramp.memory, &type) ||
          dfn_.vkMapMemory(device_, ramp.memory, 0, VK_WHOLE_SIZE, 0, &mapped) != VK_SUCCESS) {
        REXLOG_WARN("[native] targets: could not create the gamma ramp buffer: the output goes without it");
        ramp_gamma_ = false;
        break;
      }
      ramp.data = static_cast<uint8_t*>(mapped);
      ramp.type = type;
      VkDescriptorBufferInfo info_buffer{ramp.buffer, 0, sizeof(ramp_values_)};
      VkWriteDescriptorSet write{};
      write.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
      write.dstSet = descriptors_output_[i];
      write.dstBinding = 2;
      write.descriptorCount = 1;
      write.descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
      write.pBufferInfo = &info_buffer;
      dfn_.vkUpdateDescriptorSets(device_, 1, &write, 0, nullptr);
    }
    if (!ramp_gamma_) {
      for (RampOutput& ramp : ramps_output_) {
        if (ramp.buffer != VK_NULL_HANDLE) dfn_.vkDestroyBuffer(device_, ramp.buffer, nullptr);
        if (ramp.memory != VK_NULL_HANDLE) dfn_.vkFreeMemory(device_, ramp.memory, nullptr);
        ramp = RampOutput{};
      }
    }

    VkShaderModuleCreateInfo info_module{};
    info_module.sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO;
    info_module.codeSize = sizeof(shaders::guest_output_triangle_strip_rect_vs);
    info_module.pCode = shaders::guest_output_triangle_strip_rect_vs;
    if (dfn_.vkCreateShaderModule(device_, &info_module, nullptr, &vs_) != VK_SUCCESS) {
      return false;
    }
    info_module.codeSize = sizeof(shaders::guest_output_bilinear_ps);
    info_module.pCode = shaders::guest_output_bilinear_ps;
    if (dfn_.vkCreateShaderModule(device_, &info_module, nullptr, &fs_) != VK_SUCCESS) {
      return false;
    }
    if (ramp_gamma_) {
      info_module.codeSize = sizeof(shaders::masseffect_output_ramp_gamma_ps);
      info_module.pCode = shaders::masseffect_output_ramp_gamma_ps;
      if (dfn_.vkCreateShaderModule(device_, &info_module, nullptr, &fs_ramp_) != VK_SUCCESS) {
        return false;
      }
    }

    VkAttachmentDescription attached{};
    attached.format = VulkanPresenter::kGuestOutputFormat;
    attached.samples = VK_SAMPLE_COUNT_1_BIT;
    attached.loadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
    attached.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
    attached.stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
    attached.stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
    attached.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    attached.finalLayout = VulkanPresenter::kGuestOutputInternalLayout;
    VkAttachmentReference reference{0, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL};
    VkSubpassDescription subpass{};
    subpass.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
    subpass.colorAttachmentCount = 1;
    subpass.pColorAttachments = &reference;
    VkRenderPassCreateInfo info_rp{};
    info_rp.sType = VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO;
    info_rp.attachmentCount = 1;
    info_rp.pAttachments = &attached;
    info_rp.subpassCount = 1;
    info_rp.pSubpasses = &subpass;
    if (dfn_.vkCreateRenderPass(device_, &info_rp, nullptr, &render_pass_output_) != VK_SUCCESS) {
      return false;
    }

    pipeline_ = CreatePipelineOutput(fs_, nullptr);
    if (pipeline_ == VK_NULL_HANDLE) {
      return false;
    }
    if (ramp_gamma_ && (PipelineRamp(0) == VK_NULL_HANDLE || PipelineRamp(1) == VK_NULL_HANDLE)) {
      return false;
    }
    REXLOG_INFO("[native] targets: the game's gamma ramp on the output (masseffect_native_ramp_gamma) = {}",
                ramp_gamma_ ? "YES" : "no");
    draws_ = DrawsVulkan::Create(vulkan_device_, memory_, this);
    return true;
  }

  VkPipeline CreatePipelineOutput(VkShaderModule fs, const VkSpecializationInfo* special) {
    VkPipelineShaderStageCreateInfo stages[2]{};
    stages[0].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
    stages[0].stage = VK_SHADER_STAGE_VERTEX_BIT;
    stages[0].module = vs_;
    stages[0].pName = "main";
    stages[1].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
    stages[1].stage = VK_SHADER_STAGE_FRAGMENT_BIT;
    stages[1].module = fs;
    stages[1].pName = "main";
    stages[1].pSpecializationInfo = special;
    VkPipelineVertexInputStateCreateInfo entry{};
    entry.sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO;
    VkPipelineInputAssemblyStateCreateInfo assembly{};
    assembly.sType = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO;
    assembly.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP;
    VkPipelineViewportStateCreateInfo view{};
    view.sType = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO;
    view.viewportCount = 1;
    view.scissorCount = 1;
    VkPipelineRasterizationStateCreateInfo rasterization{};
    rasterization.sType = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO;
    rasterization.polygonMode = VK_POLYGON_MODE_FILL;
    rasterization.cullMode = VK_CULL_MODE_NONE;
    rasterization.frontFace = VK_FRONT_FACE_CLOCKWISE;
    rasterization.lineWidth = 1.0f;
    VkPipelineMultisampleStateCreateInfo sampling{};
    sampling.sType = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO;
    sampling.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;
    VkPipelineColorBlendAttachmentState attached_blend{};
    attached_blend.colorWriteMask = VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT |
                                    VK_COLOR_COMPONENT_B_BIT | VK_COLOR_COMPONENT_A_BIT;
    VkPipelineColorBlendStateCreateInfo blend{};
    blend.sType = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO;
    blend.attachmentCount = 1;
    blend.pAttachments = &attached_blend;
    const VkDynamicState dynamic_offsets[] = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR};
    VkPipelineDynamicStateCreateInfo dynamic{};
    dynamic.sType = VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO;
    dynamic.dynamicStateCount = 2;
    dynamic.pDynamicStates = dynamic_offsets;
    VkGraphicsPipelineCreateInfo info_pipeline{};
    info_pipeline.sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO;
    info_pipeline.stageCount = 2;
    info_pipeline.pStages = stages;
    info_pipeline.pVertexInputState = &entry;
    info_pipeline.pInputAssemblyState = &assembly;
    info_pipeline.pViewportState = &view;
    info_pipeline.pRasterizationState = &rasterization;
    info_pipeline.pMultisampleState = &sampling;
    info_pipeline.pColorBlendState = &blend;
    info_pipeline.pDynamicState = &dynamic;
    info_pipeline.layout = layout_pipeline_;
    info_pipeline.renderPass = render_pass_output_;
    info_pipeline.basePipelineIndex = -1;
    VkPipeline pipeline = VK_NULL_HANDLE;
    if (dfn_.vkCreateGraphicsPipelines(device_, VK_NULL_HANDLE, 1, &info_pipeline, nullptr, &pipeline) !=
        VK_SUCCESS) {
      return VK_NULL_HANDLE;
    }
    return pipeline;
  }

  VkPipeline PipelineRamp(uint32_t index) {
    VkPipeline& pipeline = pipelines_ramp_[index];
    if (pipeline == VK_NULL_HANDLE && !pipelines_failed_ramp_[index]) {
      const VkSpecializationMapEntry inputs[3] = {{0, 0, sizeof(VkBool32)},
                                                    {1, sizeof(VkBool32), sizeof(VkBool32)},
                                                    {2, 2 * sizeof(VkBool32), sizeof(VkBool32)}};
      const VkBool32 values[3] = {(index & 1) ? VK_TRUE : VK_FALSE, VK_FALSE, VK_FALSE};
      const VkSpecializationInfo special{3, inputs, sizeof(values), values};
      const auto before = std::chrono::steady_clock::now();
      pipeline = CreatePipelineOutput(fs_ramp_, &special);
      if (pipeline == VK_NULL_HANDLE) {
        pipelines_failed_ramp_[index] = true;
        REXLOG_ERROR("[native] targets: could not create variant {} of the output pass", index);
      } else {
        REXLOG_INFO("[native] targets: variant {} of the output pass (exact {}) created in {:.1f} ms",
                    index, (index & 1) ? "yes" : "no",
                    std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - before).count());
      }
    }
    return pipeline;
  }

  bool Copy(const RegistersCopy& reg) override { return CopyInternal(reg); }

  struct TilesOnceSpare {
    VkImage color = VK_NULL_HANDLE, depth = VK_NULL_HANDLE;
    uint64_t color_value = 0;
    uint32_t depth_value = 0;
    int32_t rect[4] = {};
    bool valid = false;
  } tiles_once_spare_;
  uint32_t tiles_once_copy_base_ = 0;
  uint64_t tiles_once_framing_serial_ = 0;
  uint64_t tiles_once_copies_ = 0, tiles_once_clears_ = 0;

  bool TilesOnceImages(uint32_t surface_info, uint32_t color_info, uint32_t depth_info, Image*& color,
                       Image*& depth) {
    const uint32_t pitch = surface_info & 0x3FFF;
    msaa_edram_actual_ = (surface_info >> 16) & 0x3;
    depth_raster_grid_eligible_ = false;
    const uint32_t color_format = (color_info >> 16) & 0xF;
    if (HostFormatTargetColor(color_format) == VK_FORMAT_UNDEFINED) return false;
    color = GetTarget(color_info & 0xFFF, color_format, pitch);
    depth = GetDepth(depth_info & 0xFFF, (depth_info >> 16) & 0x1, pitch);
    const auto plain = [](const Image* image) {
      return image && image->prepared && !image->invalid_content && !image->guest_width && !image->guest_height &&
             !image->raster_grid_x && !image->edram_64bpp && me::native::IsSingleSample(uint32_t(image->sample_count));
    };
    return plain(color) && plain(depth) && color->image != depth->image;
  }

  bool TilesOnceCheck(uint32_t surface_info, uint32_t color_info, uint32_t depth_info, uint32_t bottom) override {
    if (REXCVAR_GET(masseffect_native_edram_alias_mode) != 4 || !tiles_once_spare_.valid) return false;
    Image* color = nullptr;
    Image* depth = nullptr;
    if (!TilesOnceImages(surface_info, color_info, depth_info, color, depth)) return false;
    const TilesOnceSpare& s = tiles_once_spare_;
    return color->image == s.color && depth->image == s.depth && bottom == uint32_t(s.rect[3]) &&
           bottom <= color->height && bottom <= depth->height;
  }

  bool CopyTilesOnce(const RegistersCopy& reg, const int32_t rect[4], uint32_t* base) override {
    if (base) *base = 0;
    const uint32_t pitch = reg.rb_surface_info & 0x3FFF;
    int32_t x0, y0, x1, y1;
    if (!Rectangle(reg, pitch, x0, y0, x1, y1)) return false;
    const int32_t left = int32_t(reg.pa_sc_window_scissor_tl & 0x3FFF);
    const int32_t top = int32_t((reg.pa_sc_window_scissor_tl >> 16) & 0x3FFF);
    const int32_t right = int32_t(reg.pa_sc_window_scissor_br & 0x3FFF);
    const int32_t bottom = int32_t((reg.pa_sc_window_scissor_br >> 16) & 0x3FFF);
    if ((reg.pa_sc_window_offset & 0x7FFF7FFFu) || x0 != left || y0 != top || x1 != right || y1 != bottom ||
        rect[0] != x0 || rect[2] != x1 || rect[1] != y1 || rect[3] <= rect[1])
      return false;
    RegistersCopy extension = reg;
    extension.rb_copy_control &= ~0x300u;
    extension.tiles_once_extension = true;
    std::copy(rect, rect + 4, extension.rect_override);
    tiles_once_copy_base_ = 0;
    const uint64_t copies_before = copies_;
    const bool ok = CopyInternal(extension);
    if (base) *base = tiles_once_copy_base_;
    if (!ok || copies_ == copies_before || !tiles_once_copy_base_) return false;
    ++tiles_once_copies_;
    return true;
  }

  int ClearTilesOnce(const RegistersCopy& reg, const int32_t rect[4]) override {
    if (REXCVAR_GET(masseffect_native_edram_alias_mode) != 4 || !draws_) return 0;
    const uint32_t control = reg.rb_copy_control;
    const uint32_t source = control & 0x7;
    if (source != 0 || !((control >> 8) & 0x1) || !((control >> 9) & 0x1) || !clear_depth_) return 0;
    Image* color = nullptr;
    Image* depth = nullptr;
    if (!TilesOnceImages(reg.rb_surface_info, reg.rb_color_info[0], reg.rb_depth_info, color, depth)) return 0;
    if (rect[0] < 0 || rect[1] <= 0 || rect[2] <= rect[0] || rect[3] <= rect[1] ||
        uint32_t(rect[2]) > std::min(color->width, depth->width) ||
        uint32_t(rect[3]) > std::min(color->height, depth->height))
      return 0;
    if ((reg.pa_sc_window_offset & 0x7FFF7FFFu) || (reg.pa_sc_window_scissor_tl & 0x3FFF3FFFu) ||
        rect[0] != 0 || rect[2] != int32_t(reg.pa_sc_window_scissor_br & 0x3FFF) ||
        rect[1] != int32_t((reg.pa_sc_window_scissor_br >> 16) & 0x3FFF))
      return 0;
    draws_->FinishPass();
    if (!Record()) return 0;
    const VkRect2D area{{rect[0], rect[1]}, {uint32_t(rect[2] - rect[0]), uint32_t(rect[3] - rect[1])}};
    const uint64_t color_value = uint64_t(reg.rb_color_clear) | (uint64_t(reg.rb_color_clear_lo) << 32);
    const VkClearColorValue color_clear = ClearValueColor((reg.rb_color_info[0] >> 16) & 0xF, color_value);
    const float depth_clear =
        me::native::NativeDepthClearValue(reg.rb_depth_info, reg.rb_depth_clear, depth->depth_float24_half);
    ForgetClear(*color);
    ForgetClear(*depth);
    BarrierAroundClearEDRAM4();
    const bool color_cleared = draws_->ClearColorInPass(commands_work_, *color, color_clear, area);
    BarrierAroundClearEDRAM4();
    const bool depth_cleared =
        color_cleared && draws_->ClearDepthInPass(commands_work_, *depth, depth_clear, reg.rb_depth_clear & 255u, &area);
    BarrierAroundClearEDRAM4();
    if (!color_cleared || !depth_cleared) {
      tiles_once_spare_.valid = false;
      return 0;
    }
    TilesOnceSpare& s = tiles_once_spare_;
    const bool same = s.valid && s.color == color->image && s.depth == depth->image && s.color_value == color_value &&
                      s.depth_value == reg.rb_depth_clear && std::equal(rect, rect + 4, s.rect);
    s.color = color->image;
    s.depth = depth->image;
    s.color_value = color_value;
    s.depth_value = reg.rb_depth_clear;
    std::copy(rect, rect + 4, s.rect);
    s.valid = true;
    ++tiles_once_clears_;
    return same ? 2 : 1;
  }

  bool CopyInternal(const RegistersCopy& reg) {
    edram4_operation_failed_ = false;
    if (REXCVAR_GET(masseffect_native_edram_alias_mode) == 4 &&
        !ValidateSimultaneousClearEDRAM4(reg)) return false;
    const uint64_t drawn = draws_ ? draws_->Drawn() : 0;
    const uint64_t draws_before = drawn - drawn_last_copy_;
    drawn_last_copy_ = drawn;
    if (draws_) {
      draws_->FinishPass();
      if (invalidate_each_copy_) {
        draws_->InvalidateTextures();
      }
    }
    if (Record()) {
      MarkGpu(kGpuCopies);
    }
    const uint32_t control = reg.rb_copy_control;
    const uint32_t source = control & 0x7;
    const bool clear_color = (control >> 8) & 0x1;
    const uint32_t command = (control >> 20) & 0x3;
    const bool do_copy = command == uint32_t(xenos::CopyCommand::kRaw) ||
                        command == uint32_t(xenos::CopyCommand::kConvert);
    const uint32_t pitch = reg.rb_surface_info & 0x3FFF;
    const uint32_t msaa = (reg.rb_surface_info >> 16) & 0x3;
    msaa_edram_actual_ = msaa;
    depth_raster_grid_eligible_ = false;
    if (msaa != uint32_t(xenos::MsaaSamples::k1X) && warned_.insert(1).second) {
      REXLOG_INFO("[native] targets: MSAA target: used with 1 sample");
    }
    if (source >= xenos::kMaxColorRenderTargets) {
      const bool will_clear = ((control >> 9) & 0x1) && clear_depth_;
      if (do_copy) {
        CopyDepth(reg, pitch, will_clear);
      }
      if (will_clear) {
        ClearDepth(reg, pitch);
      }
      return !edram4_operation_failed_;
    }
    const uint32_t info_color = reg.rb_color_info[source];
    const uint32_t color_format = (info_color >> 16) & 0xF;
    if (HostFormatTargetColor(color_format) == VK_FORMAT_UNDEFINED) {
      return Reject(100 + color_format, "render target format not supported yet");
    }
    int32_t x0, y0, x1, y1;
    if (!Rectangle(reg, pitch, x0, y0, x1, y1)) {
      return false;
    }

    Image* target_render = GetTarget(info_color & 0xFFF, color_format, pitch);
    if (!target_render) {
      return false;
    }
    NoteAreaUtil(*target_render, y1);
    uint32_t base_resolved = 0;
    Resolved* resolved = nullptr;
    uint32_t format_resolved_target = 0;
    uint32_t dx = 0, dy = 0;
    if (do_copy) {
      const uint32_t info_target = reg.rb_copy_dest_info;
      const uint32_t target_format = (info_target >> 7) & 0x3F;
      format_resolved_target = target_format;
      if ((info_target >> 3) & 0x1) {
        Reject(3, "copy to a 3D texture or array: not supported yet");
      } else if (HostFormatResolved(target_format) == VK_FORMAT_UNDEFINED) {
        Reject(300 + target_format, "copy format not supported yet");
      } else {
        const VkFormat host_format_target = HostFormatResolved(target_format);
        const uint32_t log2_texel = Log2TexelBytes(host_format_target);
        const uint32_t pitch_target = reg.rb_copy_dest_pitch & 0x3FFF;
        const uint32_t target_height = (reg.rb_copy_dest_pitch >> 16) & 0x3FFF;
        const uint32_t base_x = uint32_t(x0) & ~uint32_t(31);
        const uint32_t base_y = uint32_t(y0) & ~uint32_t(31);
        const uint32_t base =
            reg.rb_copy_dest_base +
            uint32_t(TileDisplacement2D(int32_t(base_x), int32_t(base_y), pitch_target, log2_texel));
        base_resolved = base & 0x1FFFFFFF;
        tiles_once_copy_base_ = base_resolved;
        dx = uint32_t(x0) - base_x;
        dy = uint32_t(y0) - base_y;
        resolved = SearchResolvedPartial(base_resolved, pitch_target,
                                         std::min(target_height, uint32_t(std::max(y1 - y0, 0))),
                                         target_format, (info_target >> 24) & 0x1,
                                         host_format_target, log2_texel, base_resolved, dx, dy,
                                         std::min(pitch_target, uint32_t(std::max(x1 - x0, 0))), target_height);
        if (!resolved) {
          resolved = GetResolved(base_resolved, pitch_target, target_height, target_format,
                                     (info_target >> 24) & 0x1, host_format_target);
          if (resolved) AbsorbResolvedInside(base_resolved, *resolved, log2_texel);
        }
        if (resolved) {
          NoteCopy(base_resolved, resolved->image.width, resolved->image.height, draws_before);
        }
      }
    }

    if (!Record()) {
      return false;
    }
    Prepare(*target_render);
    area_edram_ = {{x0, y0}, {uint32_t(x1 - x0), uint32_t(y1 - y0)}};
    if (do_copy && !resolved) tiles_once_copy_base_ = 0;
    VkRect2D sync_area = area_edram_;
    if (resolved && uint32_t(x0) < target_render->width && uint32_t(y0) < target_render->height && SplitKeyEDRAM4()) {
      const uint32_t request_width = std::min(uint32_t(x1 - x0), target_render->width - uint32_t(x0));
      const uint32_t request_height = std::min(uint32_t(y1 - y0), target_render->height - uint32_t(y0));
      const uint32_t fits_width = resolved->image.width > dx ? resolved->image.width - dx : 0;
      const uint32_t fits_height = resolved->image.height > dy ? resolved->image.height - dy : 0;
      const bool shrink = blit_ != nullptr && fits_width && fits_height && target_render->format == kColorFormat &&
                          resolved->image.format == kColorFormat &&
                          (request_width * 4 >= fits_width * 5 || request_height * 4 >= fits_height * 5);
      if (!shrink) sync_area.extent = {std::min(request_width, fits_width), std::min(request_height, fits_height)};
    }
    if (REXCVAR_GET(masseffect_native_edram_alias_mode) == 4 && do_copy && !reg.tiles_once_extension &&
        !(edram4_reason_ = 2, SynchronizeEDRAM4(*target_render, sync_area))) return false;
    ActivateTargetColor(info_color & 0xFFF, pitch, *target_render);
    if (resolved) {
      Prepare(resolved->image);
      const uint32_t request_width =
          std::min(uint32_t(x1 - x0), target_render->width - uint32_t(x0));
      const uint32_t request_height = std::min(uint32_t(y1 - y0), target_render->height - uint32_t(y0));
      const uint32_t fits_width = resolved->image.width > dx ? resolved->image.width - dx : 0;
      const uint32_t fits_height = resolved->image.height > dy ? resolved->image.height - dy : 0;
      const uint32_t width = std::min(request_width, fits_width);
      const uint32_t height = std::min(request_height, fits_height);
      const bool shrink = blit_ != nullptr && fits_width && fits_height &&
                           target_render->format == kColorFormat &&
                           resolved->image.format == kColorFormat &&
                           (request_width * 4 >= fits_width * 5 || request_height * 4 >= fits_height * 5);
      if (shrink && uint32_t(x0) < target_render->width && uint32_t(y0) < target_render->height) {
        ResolverPreviousFront(base_resolved, dx == 0 && dy == 0 && fits_width == resolved->image.width &&
                                                   fits_height == resolved->image.height);
        VkImageBlit reduction{};
        reduction.srcSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
        reduction.srcOffsets[0] = {x0, y0, 0};
        reduction.srcOffsets[1] = {x0 + int32_t(request_width), y0 + int32_t(request_height), 1};
        reduction.dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
        reduction.dstOffsets[0] = {int32_t(dx), int32_t(dy), 0};
        reduction.dstOffsets[1] = {int32_t(dx + fits_width), int32_t(dy + fits_height), 1};
        BarrierBeforeCopyResolve();
        blit_(commands_work_, target_render->image, VK_IMAGE_LAYOUT_GENERAL,
              resolved->image.image, VK_IMAGE_LAYOUT_GENERAL, 1, &reduction, VK_FILTER_LINEAR);
        BarrierAfterCopyResolve();
        ++copies_;
        ++reductions_;
        if (reductions_ <= 4) {
          REXLOG_INFO("[resolution] the {}x{} scene is downscaled to {}x{} when resolved (supersampling)",
                      request_width, request_height, fits_width, fits_height);
        }
        ResolvedWritten(base_resolved, uint64_t(request_width) * request_height);
        ResolvedRead(reg, *resolved, x0, y0, dx, dy, fits_width, fits_height);
      } else if (width && height && uint32_t(x0) < target_render->width &&
                 uint32_t(y0) < target_render->height && dx < resolved->image.width &&
                 dy < resolved->image.height) {
        const int32_t exp_bias =
            me::native::ColorResolveExponentBias(command, reg.rb_copy_dest_info);
        if (exp_bias) {
          ResolverPreviousFront(base_resolved, false);
          if (!ResolverWithBias(*target_render, resolved->image, x0, y0, dx, dy,
                                width, height, exp_bias)) {
            return Reject(14, "resolve exponent bias / format not supported");
          }
          ++copies_;
          ++converted_copies_;
          ResolvedWritten(base_resolved, uint64_t(width) * height);
        } else if (target_render->format != resolved->image.format) {
          const uint64_t conversion_key =
              uint64_t(color_format) | (uint64_t(format_resolved_target) << 8) |
              (uint64_t(target_render->format) << 16) |
              (uint64_t(resolved->image.format) << 48);
          if (recorded_conversions_.insert(conversion_key).second) {
            REXLOG_INFO(
                "[native] targets: resolve conversion: guest RT {} host {} base {:03X}/{} -> guest texture {} host {} "
                "{:08X} {}x{} (rect {}x{} at {},{} -> {},{})",
                color_format, uint32_t(target_render->format), info_color & 0xFFF, pitch,
                format_resolved_target, uint32_t(resolved->image.format), base_resolved,
                resolved->image.width, resolved->image.height, width, height, x0, y0, dx, dy);
          }
          if (!blit_) {
            Reject(4, "copy with format conversion without vkCmdBlitImage");
          } else {
            VkImageBlit conversion{};
            conversion.srcSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
            conversion.srcOffsets[0] = {x0, y0, 0};
            conversion.srcOffsets[1] = {x0 + int32_t(width), y0 + int32_t(height), 1};
            conversion.dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
            conversion.dstOffsets[0] = {int32_t(dx), int32_t(dy), 0};
            conversion.dstOffsets[1] = {int32_t(dx + width), int32_t(dy + height), 1};
            ResolverPreviousFront(base_resolved, dx == 0 && dy == 0 && width == resolved->image.width &&
                                                       height == resolved->image.height);
            BarrierBeforeCopyResolve();
            blit_(commands_work_, target_render->image, VK_IMAGE_LAYOUT_GENERAL, resolved->image.image,
                  VK_IMAGE_LAYOUT_GENERAL, 1, &conversion, VK_FILTER_NEAREST);
            BarrierAfterCopyResolve();
            ++copies_;
            ++converted_copies_;
            ResolvedWritten(base_resolved, uint64_t(width) * height);
          }
        } else {
        VkImageCopy copy{};
        copy.srcSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
        copy.srcOffset = {x0, y0, 0};
        copy.dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
        copy.dstOffset = {int32_t(dx), int32_t(dy), 0};
        copy.extent = {width, height, 1};
        ResolverPreviousFront(base_resolved,
                                dx == 0 && dy == 0 && width == resolved->image.width && height == resolved->image.height);
        if (!PostponeCopyFront(base_resolved, *target_render, *resolved, copy)) {
          if (!ResolveColorFrag(*target_render, resolved->image, x0, y0, dx, dy, width, height)) {
            BarrierBeforeCopyResolve();
            copy_image_(commands_work_, target_render->image, VK_IMAGE_LAYOUT_GENERAL,
                           resolved->image.image, VK_IMAGE_LAYOUT_GENERAL, 1, &copy);
            BarrierAfterCopyResolve();
          }
          ++copies_;
          ResolvedWritten(base_resolved, uint64_t(width) * height);
          ResolvedRead(reg, *resolved, x0, y0, dx, dy, width, height);
        }
        }
      }
    }
    if (clear_color) {
      const auto clear_rect = me::native::ClipClearRectangle(
          x0, y0, x1, y1, target_render->width, target_render->height);
      const VkRect2D clear_area{{clear_rect.x, clear_rect.y},
                                {clear_rect.width, clear_rect.height}};
      const bool clear_whole = clear_rect.whole(target_render->width, target_render->height);
      if (!clear_rect.width || !clear_rect.height) return Reject(15, "empty color clear rectangle");
      const uint64_t raw_value =
          uint64_t(reg.rb_color_clear) | (uint64_t(reg.rb_color_clear_lo) << 32);
      if (REXCVAR_GET(masseffect_native_edram_alias_mode) == 4) {
        me::native::EdramClearPlan plan;
        VkRect2D sdk_area{};
        me::native::EdramClearRectangles rectangles;
        if (!GetPlanClearedEDRAM4(reg, plan, sdk_area) ||
            !PrepareRangeClearEDRAM4(*target_render, plan.color, sdk_area, rectangles)) return false;
        if (rectangles.count && !draws_)
          return FailureEDRAM4("SDK color clear needs rectangle render passes", *target_render);
        if (plan.color.length) {
          ForgetClear(*target_render);
          const VkClearColorValue color = ClearValueColor(color_format, raw_value);
          if (rectangles.count >= 2 && ResolveClearMerge()) {
            const std::vector<VkRect2D> rects = RectsOfPlan(rectangles);
            VkClearValue value{};
            value.color = color;
            BarrierAroundClearEDRAM4();
            if (!draws_->ClearRectsInPass(commands_work_, *target_render, VK_IMAGE_ASPECT_COLOR_BIT, value,
                                          rects.data(), uint32_t(rects.size())))
              return FailureEDRAM4("SDK color clear render pass failed", *target_render);
            BarrierAroundClearEDRAM4();
            ++resolve_clears_merged_;
            resolve_clear_passes_saved_ += rectangles.count - 1;
          } else
          for (uint32_t i = 0; i < rectangles.count; ++i) {
            const auto& rectangle = rectangles.rectangles[i];
            const VkRect2D region{{int32_t(rectangle.x), int32_t(rectangle.y)},
                                  {rectangle.width, rectangle.height}};
            BarrierAroundClearEDRAM4();
            if (!draws_->ClearColorInPass(commands_work_, *target_render, color, region))
              return FailureEDRAM4("SDK color clear render pass failed", *target_render);
            BarrierAroundClearEDRAM4();
          }
          if (rectangles.count) {
            MarkGpu(kGpuCleared);
            ++cleared_;
          }
          PublishRangeClearEDRAM4(*target_render, plan.color);
        }
      } else {
      if (clear_whole) target_render->invalid_content = false;
      else if (!RestoreContent(*target_render) &&
               REXCVAR_GET(masseffect_native_edram_alias_mode) == 4) return false;
      if (clear_whole && REXCVAR_GET(masseffect_native_edram_alias_mode) != 4 &&
          RedundantClear(*target_render, raw_value)) {
        ++cleared_skipped_;
      } else {
        if (clear_whole) RotateFrontBeforeClear(*target_render);
        else ForgetClear(*target_render);
        MarkGpu(kGpuCleared);
        const VkClearColorValue color = ClearValueColor(color_format, raw_value);
        if (!clear_whole) {
          BarrierBeforeCopyResolve();
          if (!draws_ || !draws_->ClearColorInPass(commands_work_, *target_render,
                                                       color, clear_area)) {
            return Reject(16, "partial color clear render pass failed");
          }
          BarrierAfterCopyResolve();
        } else {
          BarrierBeforeCopyResolve();
          dfn_.vkCmdClearColorImage(commands_work_, target_render->image,
                                    VK_IMAGE_LAYOUT_GENERAL, &color, 1, &kRangeColor);
          BarrierAfterCopyResolve();
        }
        ++cleared_;
      }
      }
    }
    if (((control >> 9) & 0x1) && clear_depth_) {
      ClearDepth(reg, pitch);
    }
    return !edram4_operation_failed_;
  }

  void ClearDepth(const RegistersCopy& reg, uint32_t pitch) {
    const uint32_t info = reg.rb_depth_info;
    const bool previous_eligibility = depth_raster_grid_eligible_;
    depth_raster_grid_eligible_ = msaa_edram_actual_ == 2;
    Image* depth = GetDepth(info & 0xFFF, (info >> 16) & 0x1, pitch);
    depth_raster_grid_eligible_ = previous_eligibility;
    if (!depth || !Record()) {
      return;
    }
    Prepare(*depth);
    int32_t x0, y0, x1, y1;
    if (!Rectangle(reg, pitch, x0, y0, x1, y1)) return;
    x0 *= 1u << depth->raster_grid_x;
    x1 *= 1u << depth->raster_grid_x;
    if (depth->guest_width && depth->guest_height) {
      x0 = int32_t(int64_t(x0) * depth->width / depth->guest_width);
      y0 = int32_t(int64_t(y0) * depth->height / depth->guest_height);
      x1 = int32_t((int64_t(x1) * depth->width + depth->guest_width - 1) /
                    depth->guest_width);
      y1 = int32_t((int64_t(y1) * depth->height + depth->guest_height - 1) /
                    depth->guest_height);
    }
    const auto clear_rect = me::native::ClipClearRectangle(
        x0, y0, x1, y1, depth->width, depth->height);
    if (!clear_rect.width || !clear_rect.height) return;
    const VkRect2D clear_area{{clear_rect.x, clear_rect.y},
                              {clear_rect.width, clear_rect.height}};
    const bool clear_whole = clear_rect.whole(depth->width, depth->height);
    const bool mode4 = REXCVAR_GET(masseffect_native_edram_alias_mode) == 4;
    if (mode4) {
      me::native::EdramClearPlan plan;
      VkRect2D sdk_area{};
      me::native::EdramClearRectangles rectangles;
      if (!GetPlanClearedEDRAM4(reg, plan, sdk_area) ||
          !PrepareRangeClearEDRAM4(*depth, plan.depth, sdk_area, rectangles)) return;
      if (rectangles.count && !draws_) {
        FailureEDRAM4("SDK depth clear needs rectangle render passes", *depth);
        return;
      }
      if (!plan.depth.length) return;
      ForgetClear(*depth);
      const VkClearDepthStencilValue value{me::native::NativeDepthClearValue(info, reg.rb_depth_clear, depth->depth_float24_half),
                                           reg.rb_depth_clear & 255u};
      if (rectangles.count >= 2 && depth->accepts_target_of_copy && ResolveClearMerge()) {
        const std::vector<VkRect2D> rects = RectsOfPlan(rectangles);
        VkClearValue clear_value{};
        clear_value.depthStencil = value;
        BarrierAroundClearEDRAM4();
        depth->edram4_bits_stencil |= uint8_t(value.stencil);
        if (!draws_->ClearRectsInPass(commands_work_, *depth, VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT,
                                      clear_value, rects.data(), uint32_t(rects.size()))) {
          FailureEDRAM4("SDK depth clear render pass failed", *depth);
          return;
        }
        BarrierAroundClearEDRAM4();
        ++resolve_clears_merged_;
        resolve_clear_passes_saved_ += rectangles.count - 1;
      } else
      for (uint32_t i = 0; i < rectangles.count; ++i) {
        const auto& rectangle = rectangles.rectangles[i];
        const VkRect2D region{{int32_t(rectangle.x), int32_t(rectangle.y)},
                              {rectangle.width, rectangle.height}};
        BarrierAroundClearEDRAM4();
        depth->edram4_bits_stencil |= uint8_t(value.stencil);
        if (!draws_->ClearDepthInPass(commands_work_, *depth,
                                                value.depth, value.stencil, &region)) {
          FailureEDRAM4("SDK depth clear render pass failed", *depth);
          return;
        }
        BarrierAroundClearEDRAM4();
      }
      if (rectangles.count) {
        MarkGpu(kGpuCleared);
      }
      PublishRangeClearEDRAM4(*depth, plan.depth);
      return;
    }
    if (!clear_whole && !draws_) {
      Reject(17, "partial depth clear requires a render pass");
      return;
    }
    if (clear_whole) depth->invalid_content = false;
    else {
      if (!RestoreContent(*depth) && mode4) return;
      ForgetClear(*depth);
    }
    const VkClearDepthStencilValue val{me::native::NativeDepthClearValue(info, reg.rb_depth_clear, depth->depth_float24_half),
                                         reg.rb_depth_clear & 0xFF};
    if (!mode4 && clear_whole && depth->accepts_target_of_copy &&
        RedundantClear(*depth, uint64_t(reg.rb_depth_clear))) {
      ++cleared_skipped_depth_;
      return;
    }
    MarkGpu(kGpuCleared);
    if ((!clear_whole || !depth->accepts_target_of_copy) && draws_) {
      depth->edram4_bits_stencil |= uint8_t(val.stencil);
      const bool cleared = draws_->ClearDepthInPass(commands_work_, *depth, val.depth,
                                                              val.stencil, clear_whole ? nullptr : &clear_area);
      if (!cleared) {
        if (mode4) FailureEDRAM4("depth clear render pass failed", *depth);
        if (++cleared_in_failed_pass_ <= 8) {
          REXLOG_WARN("[native] targets: could NOT clear the {}x{} depth by opening a pass; it keeps "
                      "its previous content (failure {})",
                      depth->width, depth->height, cleared_in_failed_pass_);
        }
      }
      if (mode4 && cleared) PublishEDRAM4(*depth, clear_area);
      return;
    }
    depth->edram4_bits_stencil |= uint8_t(val.stencil);
    BarrierBeforeCopyResolve();
    clear_depth_(commands_work_, depth->image, VK_IMAGE_LAYOUT_GENERAL, &val, 1,
                        &kRangeDepth);
    BarrierAfterCopyResolve();
    if (mode4) PublishEDRAM4(*depth, clear_area);
  }

  void CopyDepth(const RegistersCopy& reg, uint32_t pitch, bool will_clear) {
    const bool mode4 = REXCVAR_GET(masseffect_native_edram_alias_mode) == 4;
    const auto failure = [&](const char* reason, const Image* owner = nullptr) {
      if (!mode4) return;
      Image diagnostic;
      diagnostic.edram_depth = true;
      diagnostic.edram_base = uint16_t(reg.rb_depth_info & 0xFFFu);
      diagnostic.edram_format = uint8_t((reg.rb_depth_info >> 16) & 1u);
      FailureEDRAM4(reason, owner ? *owner : diagnostic);
    };
    const uint32_t info_target = reg.rb_copy_dest_info;
    if ((info_target >> 3) & 0x1) {
      Reject(3, "copy to a 3D texture or array: not supported yet");
      failure("depth resolve array/3D destination unsupported");
      return;
    }
    if (!copy_image_ || !pitch) {
      failure("depth resolve missing transfer function or pitch");
      return;
    }
    int32_t x0 = 0, y0 = 0, x1 = 0, y1 = 0;
    const bool vertex_contract =
        (reg.fetch_vertices[0] & 3u) == uint32_t(xenos::FetchConstantType::kVertex) &&
        ((reg.fetch_vertices[1] >> 2) & 0xFFFFFFu) == 6u;
    if (!Rectangle(reg, pitch, x0, y0, x1, y1)) {
      if (!vertex_contract) failure("depth resolve unsupported rectangle vertex contract");
      return;
    }
    if (x0 < 0 || y0 < 0 || x1 < x0 || y1 < y0) {
      failure("depth resolve invalid signed rectangle");
      return;
    }
    const uint32_t info = reg.rb_depth_info;
    if (mode4 && REXCVAR_GET(masseffect_native_depth_samples_x) && msaa_edram_actual_ == 2) {
      failure("4x depth resolve unsupported with horizontal sample preservation");
      return;
    }
    Image* depth = GetDepth(info & 0xFFF, (info >> 16) & 0x1, pitch);
    if (!depth) {
      failure("depth resolve source allocation/format failure");
      return;
    }
    if (mode4) {
      if (!Record()) {
        failure("depth resolve cannot begin recording", depth);
        return;
      }
      edram4_reason_ = 3;
      if (!reg.tiles_once_extension &&
          !SynchronizeEDRAM4(*depth,
          VkRect2D{{x0, y0}, {uint32_t(x1 - x0), uint32_t(y1 - y0)}})) {
        failure("depth resolve source synchronization failed", depth);
        return;
      }
    }
    const uint32_t pitch_target = reg.rb_copy_dest_pitch & 0x3FFF;
    const uint32_t target_height = (reg.rb_copy_dest_pitch >> 16) & 0x3FFF;
    if (mode4 && (!pitch_target || !target_height)) {
      failure("depth resolve zero destination dimensions", depth);
      return;
    }
    const uint32_t base_x = uint32_t(x0) & ~uint32_t(31);
    const uint32_t base_y = uint32_t(y0) & ~uint32_t(31);
    const uint32_t base =
        reg.rb_copy_dest_base +
        uint32_t(TileDisplacement2D(int32_t(base_x), int32_t(base_y), pitch_target, 2));
    uint32_t dx = uint32_t(x0) - base_x;
    uint32_t dy = uint32_t(y0) - base_y;
    const uint32_t texture_format = ((info >> 16) & 0x1) ? 23 : 22;
    const VkFormat resolved_host_format = depth->depth_float24_half
        ? VK_FORMAT_R32_SFLOAT : depth->format;
    if (depth->depth_float24_half) {
      VkFormatProperties properties{};
      vulkan_device_->vulkan_instance()->functions().vkGetPhysicalDeviceFormatProperties(
          vulkan_device_->physical_device(), resolved_host_format, &properties);
      const VkFormatFeatureFlags needed = VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT |
          VK_FORMAT_FEATURE_STORAGE_IMAGE_BIT | VK_FORMAT_FEATURE_TRANSFER_SRC_BIT |
          VK_FORMAT_FEATURE_TRANSFER_DST_BIT;
      if ((properties.optimalTilingFeatures & needed) != needed) {
        FailureEDRAM4("guestspace depth resolve requires sampled/storage R32 format", *depth);
        return;
      }
    }
    if (depth->depth_float24_half && (depth->guest_width || depth->guest_height)) {
      FailureEDRAM4("scaled half-range depth resolve unsupported", *depth);
      return;
    }
    uint32_t resolved_width = pitch_target, resolved_height = target_height;
    if (depth->guest_width && depth->guest_width != depth->width) {
      resolved_width = uint32_t(uint64_t(pitch_target) * depth->width / depth->guest_width);
      resolved_height = uint32_t(uint64_t(target_height) * depth->height / depth->guest_height);
    }
    uint32_t base_resolved = base & 0x1FFFFFFF;
    const uint32_t base_named = base_resolved;
    Resolved* resolved = SearchResolvedPartial(base_resolved, resolved_width,
                                               std::min(resolved_height, uint32_t(std::max(y1 - y0, 0))),
                                               texture_format, false, resolved_host_format, 2,
                                               base_resolved, dx, dy,
                                               std::min(resolved_width, uint32_t(std::max(x1 - x0, 0))),
                                               resolved_height);
    if (!resolved) {
      resolved = GetResolved(base_resolved, resolved_width, resolved_height,
                                 texture_format, false, resolved_host_format);
    }
    if (!resolved || !Record()) {
      failure("depth resolve destination allocation/recording failure", depth);
      return;
    }
    resolved->image.resolved_depth_guestspace = depth->depth_float24_half;
    tiles_once_copy_base_ = base_named;
    NoteCopy(base_resolved, resolved->image.width, resolved->image.height, 0);
    Prepare(*depth);
    Prepare(resolved->image);
    if (mode4 && (!depth->prepared || !resolved->image.prepared)) {
      failure("depth resolve source/destination initialization failure", depth);
      return;
    }
    NoteAreaUtil(*depth, y1);
    const uint32_t guest_width = depth->guest_width ? depth->guest_width : depth->width;
    const uint32_t guest_height = depth->guest_height ? depth->guest_height : depth->height;
    const bool scaled = guest_width != depth->width || guest_height != depth->height;
    if (mode4 && (uint32_t(x0) >= guest_width || uint32_t(y0) >= guest_height ||
                  dx >= resolved->image.width || dy >= resolved->image.height)) {
      failure("depth resolve source/destination offset outside backing", depth);
      return;
    }
    const uint32_t width = std::min({uint32_t(x1 - x0), guest_width - uint32_t(x0),
                                     resolved->image.width - dx});
    const uint32_t height = std::min({uint32_t(y1 - y0), guest_height - uint32_t(y0),
                                    resolved->image.height - dy});
    if (!width || !height || uint32_t(x0) >= guest_width ||
        uint32_t(y0) >= guest_height || dx >= resolved->image.width ||
        dy >= resolved->image.height) {
      return;
    }
    if (depth->invalid_content) {
      if (REXCVAR_GET(masseffect_native_resolver_valid_content)) {
        if (!RestoreContent(*depth, true) &&
            REXCVAR_GET(masseffect_native_edram_alias_mode) == 4) return;
      } else {
        ++resolver_old_content_;
      }
    }
    if (depth->depth_float24_half) {
      if (!ResolverDepthGuestspaceEDRAM4(*depth, resolved->image,
          uint32_t(x0), uint32_t(y0), dx, dy, width, height,
          (reg.rb_copy_control >> 4) & 7u)) return;
      ++copies_;
      ResolvedWritten(base_resolved, uint64_t(width) * height);
      return;
    }
    if (scaled) {
      const auto aX = [&](int32_t v) {
        return int32_t(int64_t(v) * depth->width / guest_width);
      };
      const auto aY = [&](int32_t v) {
        return int32_t(int64_t(v) * depth->height / guest_height);
      };
      const uint32_t img_width = std::min(
          {uint32_t(std::max(1, aX(x0 + int32_t(width)) - aX(x0))),
           depth->width - uint32_t(aX(x0)), resolved->image.width - uint32_t(aX(int32_t(dx)))});
      const uint32_t img_height = std::min(
          {uint32_t(std::max(1, aY(y0 + int32_t(height)) - aY(y0))),
           depth->height - uint32_t(aY(y0)), resolved->image.height - uint32_t(aY(int32_t(dy)))});
      if (!img_width || !img_height) {
        return;
      }
      VkImageCopy copy{};
      copy.srcSubresource = {VK_IMAGE_ASPECT_DEPTH_BIT, 0, 0, 1};
      copy.srcOffset = {aX(x0), aY(y0), 0};
      copy.dstSubresource = {VK_IMAGE_ASPECT_DEPTH_BIT, 0, 0, 1};
      copy.dstOffset = {aX(int32_t(dx)), aY(int32_t(dy)), 0};
      copy.extent = {img_width, img_height, 1};
      BarrierBeforeCopyResolve();
      copy_image_(commands_work_, depth->image, VK_IMAGE_LAYOUT_GENERAL,
                     resolved->image.image, VK_IMAGE_LAYOUT_GENERAL, 1, &copy);
      BarrierAfterCopyResolve();
      ++copies_;
      ResolvedWritten(base_resolved, uint64_t(img_width) * img_height);
      return;
    }
    if (ResolverNoCopy()) {
      const bool whole = x0 == 0 && y0 == 0 && dx == 0 && dy == 0 &&
                          width == depth->width && height == depth->height;
      const bool can = whole && (will_clear || REXCVAR_GET(masseffect_native_swap_no_clear));
      if (can) {
        if (SwapWithResolved(*depth, *resolved, base_resolved)) {
          if (!will_clear) {
            ++swaps_no_clear_;
          }
          return;
        }
        ++no_swap_[2];
      } else {
        ++no_swap_[whole ? 0 : 1];
        if (warnings_no_swap_ < 8) {
          ++warnings_no_swap_;
          REXLOG_INFO("[native] targets: no swap: {}x{} of {}x{} at ({},{})->({},{}), clears {} (base {:03X})",
                      width, height, depth->width, depth->height, x0, y0, dx, dy, will_clear,
                      base & 0xFFF);
        }
      }
    }
    VkImageCopy copy{};
    copy.srcSubresource = {VK_IMAGE_ASPECT_DEPTH_BIT, 0, 0, 1};
    copy.srcOffset = {x0, y0, 0};
    copy.dstSubresource = {VK_IMAGE_ASPECT_DEPTH_BIT, 0, 0, 1};
    copy.dstOffset = {int32_t(dx), int32_t(dy), 0};
    copy.extent = {width, height, 1};
    BarrierBeforeCopyResolve();
    copy_image_(commands_work_, depth->image, VK_IMAGE_LAYOUT_GENERAL,
                   resolved->image.image, VK_IMAGE_LAYOUT_GENERAL, 1, &copy);
    BarrierAfterCopyResolve();
    ++copies_;
    ResolvedWritten(base_resolved, uint64_t(width) * height);
  }

  void RampGamma(const std::array<std::array<uint16_t, 3>, 256>& ramp) override {
    ramp_game_ = ramp;
    RecomputeRamp();
  }

  void RecomputeRamp() {
    for (uint32_t i = 0; i < 256; ++i) {
      for (uint32_t c = 0; c < 3; ++c) {
        ramp_values_[i * 4 + c] = float(ramp_game_[i][c] & 0x3FF) / 1023.0f;
      }
      ramp_values_[i * 4 + 3] = 1.0f;
    }
    const size_t extra = 256 * 4;
    ramp_values_[extra] = 1.0f;
    ramp_values_[extra + 1] = 0.0f;
    ramp_values_[extra + 2] = 1.0f;
    ramp_values_[extra + 3] = 0.0f;
    ramp_values_[extra + 4] = 0.0f;
    ramp_values_[extra + 5] = 0.0f;
    ramp_values_[extra + 6] = 0.0f;
    ramp_values_[extra + 7] = 0.0f;
    ++version_ramp_;
  }

  bool Present(rex::ui::Presenter* presenter, const TextureSwap& swap, uint32_t width,
                 uint32_t height) override {
    edram4_cleared_in_frame_.clear();
    OpenWindowDiagnostic();
    RexSwitchPerfCount(0);
    {
      const auto now = std::chrono::steady_clock::now();
      if (last_swap_ != std::chrono::steady_clock::time_point{}) {
        const double ms = std::chrono::duration<double, std::milli>(now - last_swap_).count();
        if (ms > 45.0) {
          uint64_t end = 0;
#if defined(__aarch64__)
          asm volatile("mrs %0, cntpct_el0" : "=r"(end));
#endif
          const uint64_t long_value = uint64_t((ms + 33.3) * 19200.0);
          RexSwitchPerfHitch(end > long_value ? end - long_value : 0, end);
        }
        if (ms > 60.0 && warnings_hitch_ < 1000) {
          ++warnings_hitch_;
          const double gpu_ms = double(gpu_ns_ - hitch_gpu_ns_) / 1e6 * 1.627;
          MASSEFFECT_REPORT_RING(
              "[hitch] frame of {:.1f} ms (GPU {:.1f} real, record {:.1f}): {} copies, "
              "{} clears, {} swaps, {} restores, {} GPU waits",
              ms, gpu_ms, double(ns_record_ - hitch_ns_record_) / 1e6, copies_ - hitch_copies_,
              cleared_ - cleared_hitch_, swaps_ - hitch_resolves_,
              restores_ - hitch_restores_, waits_gpu_ - hitch_waits_);
          namespace e = masseffect::waits;
          MASSEFFECT_REPORT_RING(
              "[hitch] waits (ms): GPU fence {:.1f}, output {:.1f} | textures checked {:.1f} MB, "
              "postponed {}",
              double(ns_waits_gpu_ - hitch_ns_waits_gpu_) / 1e6,
              double(ns_wait_output_ - hitch_ns_wait_output_) / 1e6,
              double(e::g_bytes_fingerprint.load(std::memory_order_relaxed) - hitch_bytes_fingerprint_) / 1048576.0,
              e::g_postponed_fingerprints.load(std::memory_order_relaxed) - hitch_postponed_fingerprints_);
          const auto dif = [](const std::atomic<uint64_t>& a, uint64_t before) {
            return a.load(std::memory_order_relaxed) - before;
          };
          MASSEFFECT_REPORT_RING("[hitch] ring: textures {:.1f} ms ({} uploads, {:.1f} MB; "
                      "{} created; fingerprints {:.1f} + {:.1f} ms); waiting for the vertex copy thread {:.1f} ms "
                      "({} times), helping it {:.1f} ms ({} copies); "
                      "creating textures {:.1f} ms on the ring, {} bound on the thread, waiting for it {:.1f} ms",
                      double(dif(e::g_ns_textures, hitch_ns_textures_)) / 1e6,
                      dif(e::g_textures_uploads, hitch_textures_uploads_),
                      double(dif(e::g_bytes_uploaded, hitch_bytes_uploaded_)) / 1048576.0,
                      dif(e::g_created_textures, hitch_created_textures_),
                      double(dif(e::g_ns_raw_fingerprint, hitch_ns_raw_fingerprint_)) / 1e6,
                      double(dif(e::g_ns_data_fingerprint, hitch_ns_data_fingerprint_)) / 1e6,
                      double(dif(e::g_ns_waiting_copies, hitch_ns_waiting_copies_)) / 1e6,
                      dif(e::g_waits_copies, hitch_waits_copies_),
                      double(dif(e::g_ns_helping_copies, hitch_ns_helping_copies_)) / 1e6,
                      dif(e::g_helped_copies, hitch_helped_copies_),
                      double(dif(e::g_ns_create_textures, hitch_ns_create_textures_)) / 1e6,
                      dif(e::g_bound_textures_thread, hitch_bound_textures_thread_),
                      double(dif(e::g_ns_waiting_bindings, hitch_ns_waiting_bindings_)) / 1e6);
        }
        hitch_ns_waits_gpu_ = ns_waits_gpu_;
        hitch_ns_textures_ = masseffect::waits::g_ns_textures.load(std::memory_order_relaxed);
        hitch_textures_uploads_ = masseffect::waits::g_textures_uploads.load(std::memory_order_relaxed);
        hitch_bytes_uploaded_ = masseffect::waits::g_bytes_uploaded.load(std::memory_order_relaxed);
        hitch_created_textures_ = masseffect::waits::g_created_textures.load(std::memory_order_relaxed);
        hitch_ns_raw_fingerprint_ = masseffect::waits::g_ns_raw_fingerprint.load(std::memory_order_relaxed);
        hitch_ns_data_fingerprint_ = masseffect::waits::g_ns_data_fingerprint.load(std::memory_order_relaxed);
        hitch_bytes_fingerprint_ = masseffect::waits::g_bytes_fingerprint.load(std::memory_order_relaxed);
        hitch_postponed_fingerprints_ = masseffect::waits::g_postponed_fingerprints.load(std::memory_order_relaxed);
        hitch_ns_waiting_copies_ = masseffect::waits::g_ns_waiting_copies.load(std::memory_order_relaxed);
        hitch_waits_copies_ = masseffect::waits::g_waits_copies.load(std::memory_order_relaxed);
        hitch_ns_helping_copies_ = masseffect::waits::g_ns_helping_copies.load(std::memory_order_relaxed);
        hitch_helped_copies_ = masseffect::waits::g_helped_copies.load(std::memory_order_relaxed);
        hitch_ns_create_textures_ = masseffect::waits::g_ns_create_textures.load(std::memory_order_relaxed);
        hitch_bound_textures_thread_ = masseffect::waits::g_bound_textures_thread.load(std::memory_order_relaxed);
        hitch_ns_waiting_bindings_ = masseffect::waits::g_ns_waiting_bindings.load(std::memory_order_relaxed);
        hitch_ns_wait_output_ = ns_wait_output_;
        hitch_gpu_ns_ = gpu_ns_;
        hitch_ns_record_ = ns_record_;
        hitch_copies_ = copies_;
        hitch_restores_ = restores_;
        hitch_waits_ = waits_gpu_;
        cleared_hitch_ = cleared_;
        hitch_resolves_ = swaps_;
      }
      last_swap_ = now;
    }
    const uint32_t base = (swap.dword[1] & 0xFFFFF000) & 0x1FFFFFFF;
    ++trace_frame_;
    Image* const source_front = FrontOnPresent(base, width, height);
    if (!presenter || !SendWork(false)) {
      return false;
    }
    auto it = resolved_.find(base);
    if (it == resolved_.end() || !it->second.image.prepared) {
      Reject(4, "Swap without a resolved texture: the test color is painted");
      return false;
    }
    Resolved& resolved = it->second;
    resolved.last_read = presented_;
    const uint32_t w = std::min(width ? width : resolved.image.width, resolved.image.width);
    const uint32_t h = std::min(height ? height : resolved.image.height, resolved.image.height);
    bool painted = false;
    presenter->RefreshGuestOutput(
        w, h, 1280, 720, [&](rex::ui::Presenter::GuestOutputRefreshContext& base_context) {
          auto& context =
              static_cast<VulkanPresenter::VulkanGuestOutputRefreshContext&>(base_context);
          painted = PaintOutput(context, source_front ? *source_front : resolved.image, w, h,
                                 source_front != nullptr);
          return painted;
        });
    if (painted) {
      ++presented_;
      if (retire_resolved_urgently_.load(std::memory_order_relaxed)) [[unlikely]] {
        retire_resolved_urgently_.store(false, std::memory_order_relaxed);
        RetireIdleResolved(120, true);
      } else if ((presented_ & 31) == 0) {
        const uint64_t idle = uint64_t(std::max(REXCVAR_GET(banjo_native_resolved_idle_frames), 120));
        RetireIdleResolved(idle);
        const int32_t budget_mb = REXCVAR_GET(banjo_native_resolved_budget_mb);
        if (budget_mb > 0 && ResolvedBytes() > (VkDeviceSize(budget_mb) << 20)) RetireIdleResolved(idle, true);
        ReportResolved();
      }
    }
    return painted;
  }

  void OpenWindowDiagnostic() {
    const int32_t each = REXCVAR_GET(masseffect_native_stats_per_draw_s);
    if (each <= 0) {
      window_diagnostic_ = false;
      return;
    }
    const auto now = std::chrono::steady_clock::now();
    if (window_diagnostic_) {
      window_diagnostic_ = false;
      return;
    }
    if (std::chrono::duration_cast<std::chrono::seconds>(now - last_window_).count() >= each) {
      ReportCostPerShader();
      last_window_ = now;
      window_diagnostic_ = true;
      read_window_ = false;
    }
  }

  void Stats(uint64_t& copies, uint64_t& cleared, uint64_t& presented,
                    uint64_t& rejections) const override {
    copies = copies_;
    cleared = cleared_;
    presented = presented_;
    rejections = rejections_;
  }

  uint64_t waits_gpu_ = 0;
  uint64_t ns_waits_gpu_ = 0;
  uint64_t ns_record_ = 0;

  void TimeGpuPerCategory(
      std::array<uint64_t, kGpuCategories>& nanoseconds) const override {
    nanoseconds = gpu_categories_ns_;
  }

  uint64_t resolve_clears_widened_ = 0;
  bool dead_draw_checking_ = false;
  uint64_t dead_draws_skipped_ = 0, dead_draws_checked_ = 0, dead_draws_disagreed_ = 0;
  bool DeadDrawEDRAM4(const SubmissionDraw& p) const {
    static const bool key =
        banjo::EnhancementActive(banjo::EnhancementGroup::kNonCpu, REXCVAR_GET(banjo_gpu_skip_dead_draws));
    if (!key || !me::native::AbOn(22) || p.tiles_once) return false;
    const uint32_t* r = p.registers;
    const uint32_t mode = r[gr::XE_GPU_REG_RB_MODECONTROL] & 7u;
    if (mode == uint32_t(xenos::EdramMode::kColorDepth)) {
      if (!p.ps) return false;
      const uint32_t mask = r[gr::XE_GPU_REG_RB_COLOR_MASK];
      for (uint32_t i = 0; i < 4; ++i)
        if ((p.ps->outputs & (1u << i)) && ((mask >> (i * 4)) & 15u)) return false;
    } else if (mode != uint32_t(xenos::EdramMode::kDepthOnly)) {
      return false;
    }
    const uint32_t dc = r[gr::XE_GPU_REG_RB_DEPTHCONTROL];
    if ((dc & 6) == 6) return false;
    if (dc & 1) {
      const uint32_t front = r[gr::XE_GPU_REG_RB_STENCILREFMASK];
      const uint32_t back = (dc & 0x80) ? r[gr::XE_GPU_REG_RB_STENCILREFMASK_BF] : front;
      const bool front_writes = ((front >> 16) & 255u) && (((dc >> 11) & 7) || ((dc >> 14) & 7) || ((dc >> 17) & 7));
      const bool back_writes = ((back >> 16) & 255u) &&
          ((dc & 0x80) ? (((dc >> 23) & 7) || ((dc >> 26) & 7) || ((dc >> 29) & 7)) : front_writes);
      if (front_writes || back_writes) return false;
    }
    if ((p.vs && p.vs->memexport) || (p.ps && p.ps->memexport)) return false;
    return true;
  }
  uint64_t ResolveClearsWidened() const override { return resolve_clears_widened_; }

  void TimeGpuAb(std::array<uint64_t, kGpuCategories>& on,
                 std::array<uint64_t, kGpuCategories>& off) const override {
    on = gpu_ab_ns_[0];
    off = gpu_ab_ns_[1];
  }

  void StatsPipeline(std::array<uint64_t, kGpuCategories>& fragments,
                            std::array<uint64_t, kGpuCategories>& vertices,
                            std::array<uint64_t, kGpuCategories>& primitives) const override {
    fragments = fragments_category_;
    vertices = vertices_category_;
    primitives = primitives_category_;
  }

  bool Draw(const SubmissionDraw& submission) override {
    depth_raster_grid_eligible_ = false;
    if (submission.registers) {
      msaa_edram_actual_ = (submission.registers[gr::XE_GPU_REG_RB_SURFACE_INFO] >> 16) & 3;
    }
    const bool mode4 = REXCVAR_GET(masseffect_native_edram_alias_mode) == 4;
    dead_draw_checking_ = false;
    if (mode4 && submission.registers && DeadDrawEDRAM4(submission)) {
      static const bool verify = REXCVAR_GET(banjo_cpu_verify);
      if (!verify) {
        ++dead_draws_skipped_;
        return true;
      }
      dead_draw_checking_ = true;
    }
    const bool tiles_once = submission.tiles_once != 0 && mode4;
    const bool tiles_second = tiles_once && submission.tiles_once != 4;
    if (mode4 && !tiles_second && RedirectClearDepthEDRAM4(submission)) { edram4_memo_.valid = false; return true; }
    if (mode4 && !tiles_second && RedirectClearStencilEDRAM4(submission)) { edram4_memo_.valid = false; return true; }
    if (mode4 && !PrepareDrawEDRAM4Memo(submission)) return false;
    if (REXCVAR_GET(masseffect_native_edram_alias_mode) == 3 && submission.registers && submission.ps) {
      const uint32_t* r = submission.registers;
      const uint32_t tl = r[gr::XE_GPU_REG_PA_SC_WINDOW_SCISSOR_TL];
      const uint32_t br = r[gr::XE_GPU_REG_PA_SC_WINDOW_SCISSOR_BR];
      const uint32_t window = r[gr::XE_GPU_REG_PA_SC_WINDOW_OFFSET];
      const int32_t wx = (tl >> 31) ? 0 : int32_t(window << 17) >> 17;
      const int32_t wy = (tl >> 31) ? 0 : int32_t((window >> 16) << 17) >> 17;
      const int32_t x0 = std::max(0, int32_t(tl & 0x3FFF) + wx);
      const int32_t y0 = std::max(0, int32_t((tl >> 16) & 0x3FFF) + wy);
      const int32_t x1 = std::max(x0, int32_t(br & 0x3FFF) + wx);
      const int32_t y1 = std::max(y0, int32_t((br >> 16) & 0x3FFF) + wy);
      area_edram_ = {{x0, y0}, {uint32_t(x1 - x0), uint32_t(y1 - y0)}};
      const uint32_t pitch = r[gr::XE_GPU_REG_RB_SURFACE_INFO] & 0x3FFF;
      const uint32_t mask = r[gr::XE_GPU_REG_RB_COLOR_MASK];
      if ((r[gr::XE_GPU_REG_RB_MODECONTROL] & 7) == uint32_t(xenos::EdramMode::kColorDepth)) {
        for (uint32_t i = 0; i < 4; ++i) {
          if (!((mask >> (i * 4)) & 0xF) || !(submission.ps->outputs & (1u << i))) continue;
          const uint32_t info = r[kDiagRegsColorInfo[i]];
          Image* image = GetTarget(info & 0xFFF, (info >> 16) & 0xF, pitch);
          if (image && Record()) {
            Prepare(*image);
            ActivateTargetColor(info & 0xFFF, pitch, *image);
          }
        }
      }
    }
    const uint64_t draw_count_before = draws_ ? draws_->Drawn() : 0;
    bool result = false;
    if (tiles_once && draws_) {
      uint32_t* const window = const_cast<uint32_t*>(submission.registers) + gr::XE_GPU_REG_PA_SC_WINDOW_OFFSET;
      static_assert(uint32_t(gr::XE_GPU_REG_PA_SC_WINDOW_SCISSOR_TL) == uint32_t(gr::XE_GPU_REG_PA_SC_WINDOW_OFFSET) + 1 &&
                    uint32_t(gr::XE_GPU_REG_PA_SC_WINDOW_SCISSOR_BR) == uint32_t(gr::XE_GPU_REG_PA_SC_WINDOW_OFFSET) + 2);
      const uint32_t saved[3] = {window[0], window[1], window[2]};
      draws_->RaiseUtilHeight(submission.registers[gr::XE_GPU_REG_RB_SURFACE_INFO] & 0x3FFF,
                              ((submission.tiles_window[2] >> 16) & 0x3FFF) +
                                  ((submission.tiles_window[0] >> 16) & 0x3FFF));
      SubmissionDraw wide = submission;
      wide.generation_framing = 0x8000000000000000ull | ++tiles_once_framing_serial_;
      window[0] = submission.tiles_window[0];
      window[1] = submission.tiles_window[1];
      window[2] = submission.tiles_window[2];
      result = draws_->Draw(wide);
      window[0] = saved[0];
      window[1] = saved[1];
      window[2] = saved[2];
    } else {
      result = draws_ && draws_->Draw(submission);
    }
    if (mode4 && draws_ && draws_->Drawn() == draw_count_before &&
        DrawTouchesTraceTileEDRAM4() && TraceEventEDRAM4(TraceTileEDRAM4()))
      REXLOG_INFO("[native] EDRAM TILE TRACE draw-result frame={} physical={} before={} after={} success={}",
                  trace_frame_, TraceTileEDRAM4(), draw_count_before,
                  draws_ ? draws_->Drawn() : 0, result);
    if (dead_draw_checking_) {
      dead_draw_checking_ = false;
      ++dead_draws_checked_;
      bool writes = false;
      for (uint32_t slot = 0; slot < 5; ++slot)
        if (edram4_draw_images_[slot] && edram4_draw_writes_[slot]) writes = true;
      if (writes) {
        ++dead_draws_disagreed_;
        ::me::native::VerifyDifference();
        if (dead_draws_disagreed_ <= 8)
          REXLOG_ERROR("[native] DIFFERENCE: a draw taken as writing nothing (banjo_gpu_skip_dead_draws) has writes in "
                       "the renderer's own analysis: VS n{} PS n{}", submission.vs ? int(submission.vs->number) : -1,
                       submission.ps ? int(submission.ps->number) : -1);
      }
    }
    if (mode4 && result && draws_->Drawn() > draw_count_before && submission.tiles_once != 2) {
      for (uint32_t slot = 0; slot < 5; ++slot) {
        if (slot == 0 && edram4_draw_images_[0] && edram4_draw_writes_[0] &&
            submission.edram_stencil_clear.eligible) {
          if (!PublishStencilClearEDRAM4(*edram4_draw_images_[0],
                                          submission.edram_stencil_clear,
                                          edram4_draw_plan_.length_tiles[0])) return false;
        } else if (edram4_draw_images_[slot] && edram4_draw_writes_[slot]) {
          edram4_published_no_stencil_ = slot == 0 && !edram4_draw_writes_stencil_;
          PublishEDRAM4(*edram4_draw_images_[slot],
                         RasterArea(*edram4_draw_images_[slot], edram4_draw_area_),
                         edram4_draw_plan_.length_tiles[slot]);
          edram4_published_no_stencil_ = false;
        }
      }
      if (!edram4_split_pending_.empty()) SplitsAfterPublishEDRAM4();
      if (submission.banjo_padding_count) PaddingPoisonEDRAM4(submission);
    }
    edram4_split_pending_.clear();
    return result;
  }

  StatsDraws StatsOfDraws() const override {
    return draws_ ? draws_->Stats() : StatsDraws{};
  }

  void WaitUploads() override {
    if (draws_) {
      draws_->WaitUploads();
    }
  }

  size_t PendingCopies() const override {
    return draws_ ? draws_->PendingCopies() : 0;
  }

  VkCommandBuffer CommandsWork() override {
    return Record() ? commands_work_ : VK_NULL_HANDLE;
  }

  VkCommandBuffer CommandsUpload() override {
    if (!Record()) {
      return VK_NULL_HANDLE;
    }
    if (!recording_upload_) {
      VkCommandBufferBeginInfo start{};
      start.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
      start.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
      if (dfn_.vkBeginCommandBuffer(commands_upload_, &start) != VK_SUCCESS) {
        return VK_NULL_HANDLE;
      }
      VkMemoryBarrier before_uploads{};
      before_uploads.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER;
      before_uploads.srcAccessMask = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT;
      before_uploads.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
      dfn_.vkCmdPipelineBarrier(commands_upload_, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
                                VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 1, &before_uploads,
                                0, nullptr, 0, nullptr);
      recording_upload_ = true;
    }
    return commands_upload_;
  }

  uint64_t GenerationCommands() const override { return generation_commands_; }

  ImageNative* TargetColor(uint32_t base, uint32_t format, uint32_t pitch) override {
    Image* image = GetTarget(base, format, pitch);
    if (!image || !Record()) {
      return nullptr;
    }
    Prepare(*image);
    if (REXCVAR_GET(masseffect_native_edram_alias_mode) == 4) {
      BeforeWriteColor(*image);
      if (!RestoreContent(*image)) return nullptr;
      return image;
    }
    ActivateTargetColor(base, pitch, *image);
    BeforeWriteColor(*image);
    RestoreContent(*image);
    return image;
  }

  ImageNative* TargetDepth(uint32_t base, uint32_t format, uint32_t pitch) override {
    Image* image = GetDepth(base, format, pitch);
    if (!image || !Record()) {
      return nullptr;
    }
    Prepare(*image);
    if (!RestoreContent(*image) && REXCVAR_GET(masseffect_native_edram_alias_mode) == 4)
      return nullptr;
    return image;
  }

  void GpuMemoryIsShort() override { retire_resolved_urgently_.store(true, std::memory_order_relaxed); }

  const ImageNative* ResolvedTexture(uint32_t address) override {
    const auto it = resolved_.find(address);
    if (it == resolved_.end()) {
      if (!retired_resolved_.empty()) [[unlikely]] NoteFetchAfterRetirement(address);
      return nullptr;
    }
    const uint64_t age = presented_ - it->second.last_write;
    if (age > oldest_read_resolved_) [[unlikely]] {
      oldest_read_resolved_ = age;
      oldest_read_address_ = address;
    }
    if (age >= kResolvedOneShotAge && !it->second.one_shot) [[unlikely]] {
      it->second.one_shot = true;
      if (one_shot_logged_ < 24) {
        ++one_shot_logged_;
        REXLOG_INFO("[native] targets: resolved texture at {:08X} ({}x{}) is kept by the game: read {} presented "
                    "frames after its last resolve ({} resolves so far); it is not released when idle, only when "
                    "memory is short or over budget (banjo_native_resolved_retire_idle)",
                    address, it->second.image.width, it->second.image.height, age, it->second.writes);
      }
    }
    it->second.last_read = presented_;
    ++it->second.reads;
    if (!presented_fronts_.empty() && presented_fronts_.count(address)) {
      NoteReadFront(address);
    }
    return it->second.image.prepared ? &it->second.image : nullptr;
  }

  const ImageNative* ResolvedTextureForFetch(uint32_t address, const uint32_t fetch[6],
                                              const ImageNative& source) override {
    const uint32_t width = (fetch[2] & 0x1FFFu) + 1;
    const uint32_t height = ((fetch[2] >> 13) & 0x1FFFu) + 1;
    const auto failure = [&](const char* reason) -> const ImageNative* {
      if (++clips_failures_ <= 32)
        REXLOG_ERROR("[native] resolved logical crop rejected {:08X} {}x{}: {}", address,
                     width, height, reason);
      return nullptr;
    };
    // This guard also covers the exact-size and disabled-crop fast paths. A
    // known multisample backing must never fall through to stale guest RAM or
    // become an ordinary sampler2D / buffer-image crop.
    if (!me::native::IsSingleSample(uint32_t(source.sample_count)))
      return failure("multisample backing requires a proven single-sample resolve");
    if (width != source.width || height != source.height) {
      if (const ImageNative* parked = ParkedForFetch(address, width, height, (fetch[1] & 0x3F))) {
        ++parked_fetches_;
        return parked;
      }
    }
    if (!REXCVAR_GET(masseffect_native_logical_resolved_size) ||
        REXCVAR_GET(masseffect_native_edram_alias_mode) != 4 ||
        !resolved_pool_startup_eligible_ || ResolverNoCopy() ||
        (width == source.width && height == source.height)) return &source;
    if (resolved_pool_device_error_) return failure("GPU fence/submission error");
    if (pending_fronts_.count(address)) RecordCopyFront(address);
    auto r = resolved_.find(address);
    if (r == resolved_.end() || !r->second.image.prepared ||
        r->second.image.invalid_content ||
        expired_fronts_.count(address) ||
        pending_fronts_.count(address)) return failure("unmaterialized or stale source");
    const Image canonical = r->second.image;
    if (!me::native::IsSingleSample(uint32_t(canonical.sample_count)))
      return failure("materialized crop source is multisampled");
    const uint64_t source_revision = r->second.revision;
    uint32_t texel_bytes = 0;
    switch (canonical.format) {
      case VK_FORMAT_R8_UNORM: texel_bytes = 1; break;
      case VK_FORMAT_R8G8_UNORM:
      case VK_FORMAT_R16_UNORM:
      case VK_FORMAT_R16_SFLOAT: texel_bytes = 2; break;
      case VK_FORMAT_R8G8B8A8_UNORM:
      case VK_FORMAT_A2B10G10R10_UNORM_PACK32:
      case VK_FORMAT_R16G16_UNORM:
      case VK_FORMAT_R16G16_SFLOAT:
      case VK_FORMAT_R32_SFLOAT: texel_bytes = 4; break;
      case VK_FORMAT_R16G16B16A16_UNORM:
      case VK_FORMAT_R16G16B16A16_SFLOAT:
      case VK_FORMAT_R32G32_SFLOAT: texel_bytes = 8; break;
      default: break;
    }
    xenos::xe_gpu_texture_fetch_t texture_fetch{};
    std::memcpy(&texture_fetch, fetch, sizeof(texture_fetch));
    uint32_t base_page = 0, mip_page = 0, mip_min = 0, mip_max = 0;
    gr::texture_util::GetSubresourcesFromFetchConstant(texture_fetch, nullptr, nullptr, nullptr,
                                                     &base_page, &mip_page, &mip_min, &mip_max);
    me::native::ResolvedSamplingContract contract{};
    contract.logical_width = width;
    contract.logical_height = height;
    contract.guest_pitch = ((fetch[0] >> 22) & 0x1FFu) << 5;
    contract.backing_width = canonical.width;
    contract.backing_height = canonical.height;
    contract.bytes_per_texel = texel_bytes;
    contract.base_formats_compatible = canonical.resolved_guest_format < 64 &&
        gr::GetBaseFormat(xenos::TextureFormat(canonical.resolved_guest_format)) ==
        gr::GetBaseFormat(texture_fetch.format);
    contract.source_origin_zero = texture_fetch.tiled && base_page && (base_page << 12) == address &&
        (!texture_fetch.packed_mips || gr::texture_util::GetPackedMipLevel(width, height) != 0);
    contract.single_level_2d = texture_fetch.type == xenos::FetchConstantType::kTexture &&
        texture_fetch.dimension == xenos::DataDimension::k2DOrStacked && !texture_fetch.stacked &&
        mip_min == 0 && mip_max == 0 && mip_page == 0 && texture_fetch.mip_address == 0;
    contract.scale_1x = canonical.guest_width == 0 && canonical.guest_height == 0;
    constexpr VkDeviceSize kMaxBytes = 128ull << 20;
    const auto plan = me::native::AnalyzeResolvedSampling(contract, kMaxBytes);
    if (plan.mode == me::native::ResolvedSamplingMode::Unsupported) {
      if (clips_failures_ < 32)
        REXLOG_ERROR("[native] resolved crop contract failure {}: pitch {} backing {}x{} "
                     "guest formats {}/{} host {}", int(plan.failure), contract.guest_pitch,
                     canonical.width, canonical.height, canonical.resolved_guest_format,
                     uint32_t(texture_fetch.format), int(canonical.format));
      return failure("unproven logical fetch layout");
    }
    if (plan.mode == me::native::ResolvedSamplingMode::Direct) return &r->second.image;
    if (!copy_image_) return failure("image-copy entry point unavailable");
    ResolvedClip* crop = nullptr;
    for (auto& entry : resolved_clips_)
      if (entry.address == address && entry.image.width == width &&
          entry.image.height == height && entry.image.format == canonical.format) {
        crop = &entry;
        break;
      }
    if (crop && crop->source == canonical.image && crop->revision == r->second.revision) {
      ++clips_cache_hits_;
      return &crop->image;
    }
    if (!crop) {
      if (!me::native::ResolvedAllocationFits(resolved_clips_.size(), clips_bytes_,
                                             plan.copy_bytes)) return failure("bounded crop cache capacity");
      ResolvedClip new_value;
      new_value.address = address;
      if (!Create(new_value.image, width, height, VK_IMAGE_USAGE_SAMPLED_BIT |
                  VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT,
                  canonical.format)) return failure("crop allocation failed");
      VkMemoryRequirements requirements{};
      dfn_.vkGetImageMemoryRequirements(device_, new_value.image.image, &requirements);
      if (!me::native::ResolvedAllocationFits(resolved_clips_.size(), clips_bytes_,
                                             requirements.size)) {
        Destroy(new_value.image);
        return failure("actual Vulkan allocation exceeds bounded crop cache");
      }
      new_value.bytes = requirements.size;
      clips_bytes_ += new_value.bytes;
      resolved_clips_.push_back(new_value);
      crop = &resolved_clips_.back();
      ++clips_allocations_;
    }
    if (draws_) draws_->FinishPass();
    if (!Record()) return failure("crop work recording failed");
    r = resolved_.find(address);
    if (r == resolved_.end() || r->second.image.image != canonical.image ||
        r->second.revision != source_revision) return failure("source changed while closing previous pass");
    Prepare(crop->image);
    if (!crop->image.prepared) return failure("crop initialization failed");
    VkMemoryBarrier before{};
    before.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER;
    before.srcAccessMask = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT;
    before.dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT | VK_ACCESS_TRANSFER_WRITE_BIT;
    dfn_.vkCmdPipelineBarrier(commands_work_, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
        VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 1, &before, 0, nullptr, 0, nullptr);
    VkImageCopy copy{};
    copy.srcSubresource = copy.dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    copy.extent = {width, height, 1};
    copy_image_(commands_work_, canonical.image, VK_IMAGE_LAYOUT_GENERAL,
                    crop->image.image, VK_IMAGE_LAYOUT_GENERAL, 1, &copy);
    before.srcAccessMask = VK_ACCESS_TRANSFER_READ_BIT | VK_ACCESS_TRANSFER_WRITE_BIT;
    before.dstAccessMask = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT;
    dfn_.vkCmdPipelineBarrier(commands_work_, VK_PIPELINE_STAGE_TRANSFER_BIT,
        VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 1, &before, 0, nullptr, 0, nullptr);
    crop->source = canonical.image;
    crop->revision = source_revision;
    crop->image.swap_rb = canonical.swap_rb;
    crop->image.resolved_guest_format = canonical.resolved_guest_format;
    crop->image.resolved_depth_guestspace = canonical.resolved_depth_guestspace;
    ++clips_copies_;
    const auto now = std::chrono::steady_clock::now();
    if (clips_copies_ <= 8 || now - clips_report_ >= std::chrono::seconds(10)) {
      clips_report_ = now;
      REXLOG_INFO("[native] resolved logical crop {:08X}: {}x{} -> {}x{}, revision {}; "
                  "allocations={}, copies={}, cache hits={}, failures={}, bytes={}", address,
                  canonical.width, canonical.height, width, height, crop->revision,
                  clips_allocations_, clips_copies_, clips_cache_hits_, clips_failures_, clips_bytes_);
    }
    return &crop->image;
  }

  struct PendingFront {
    Image* target = nullptr;
    VkImage source_vk = VK_NULL_HANDLE;
    int32_t retained = -1;
    VkImage texture_vk = VK_NULL_HANDLE;
    VkImageCopy copy{};
  };
  struct ImageFront {
    Image image;
    uint32_t retained_per = 0;
  };

  bool IsFrontOnlyOfTheSwap(uint32_t address) const {
    const auto presented = presented_fronts_.find(address);
    if (presented == presented_fronts_.end() || presented_ - presented->second > kFrontFrames) {
      return false;
    }
    const auto read = read_fronts_.find(address);
    return read == read_fronts_.end() || presented_ - read->second > kFrontFrames;
  }

  void ReleaseRetained(const PendingFront& pending) {
    if (pending.retained >= 0 && size_t(pending.retained) < fronts_images_.size()) {
      fronts_images_[size_t(pending.retained)].retained_per = 0;
    }
  }

  Image* SourceFront(const PendingFront& pending) {
    Image* source = nullptr;
    if (pending.retained >= 0) {
      if (size_t(pending.retained) < fronts_images_.size()) {
        source = &fronts_images_[size_t(pending.retained)].image;
      }
    } else {
      source = pending.target;
    }
    return source && source->image == pending.source_vk && source->prepared ? source : nullptr;
  }

  void RecordCopyFront(uint32_t address) {
    const auto p = pending_fronts_.find(address);
    if (p == pending_fronts_.end()) {
      return;
    }
    const PendingFront pending = p->second;
    pending_fronts_.erase(p);
    const auto r = resolved_.find(address);
    Image* const source = SourceFront(pending);
    if (r == resolved_.end() || r->second.image.image != pending.texture_vk || !source || !copy_image_ ||
        !Record()) {
      ReleaseRetained(pending);
      expired_fronts_.insert(address);
      return;
    }
    if (draws_) {
      draws_->FinishPass();
    }
    MarkGpu(kGpuCopies);
    BarrierBeforeCopyResolve();
    copy_image_(commands_work_, pending.source_vk, VK_IMAGE_LAYOUT_GENERAL, pending.texture_vk,
                   VK_IMAGE_LAYOUT_GENERAL, 1, &pending.copy);
    BarrierAfterCopyResolve();
    ++copies_;
    ResolvedWritten(address, uint64_t(pending.copy.extent.width) * pending.copy.extent.height);
    expired_fronts_.erase(address);
    ReleaseRetained(pending);
  }

  void ResolverPreviousFront(uint32_t address, bool whole) {
    if (whole && !expired_fronts_.empty()) {
      expired_fronts_.erase(address);
    }
    if (pending_fronts_.empty()) {
      return;
    }
    const auto p = pending_fronts_.find(address);
    if (p == pending_fronts_.end()) {
      return;
    }
    if (!whole) {
      RecordCopyFront(address);
      ++copied_front_write_;
      return;
    }
    front_saved_pixels_ += uint64_t(p->second.copy.extent.width) * p->second.copy.extent.height;
    ReleaseRetained(p->second);
    pending_fronts_.erase(p);
    ++replaced_front_;
  }

  bool PostponeCopyFront(uint32_t address, Image& target, const Resolved& resolved, const VkImageCopy& copy) {
    if (off_front_ || !REXCVAR_GET(masseffect_native_lazy_front)) {
      return false;
    }
    if (copy.srcOffset.x != 0 || copy.srcOffset.y != 0 || copy.dstOffset.x != 0 || copy.dstOffset.y != 0 ||
        copy.extent.width != resolved.image.width || copy.extent.height != resolved.image.height ||
        target.format != kColorFormat || resolved.image.format != kColorFormat) {
      return false;
    }
    const int32_t texels_read = REXCVAR_GET(masseffect_native_resolved_read_texels);
    if (uint64_t(copy.extent.width) * copy.extent.height <= uint64_t(std::max<int32_t>(texels_read, 0))) {
      return false;
    }
    if (!IsFrontOnlyOfTheSwap(address)) {
      return false;
    }
    PendingFront& pending = pending_fronts_[address];
    pending.target = &target;
    pending.source_vk = target.image;
    pending.retained = -1;
    pending.texture_vk = resolved.image.image;
    pending.copy = copy;
    ResolvedWritten(address);
    expired_fronts_.erase(address);
    ++postponed_front_;
    return true;
  }

  void BeforeWriteColor(const Image& target) {
    if (pending_fronts_.empty() || target.image == VK_NULL_HANDLE) {
      return;
    }
    for (auto it = pending_fronts_.begin(); it != pending_fronts_.end();) {
      if (it->second.retained >= 0 || it->second.source_vk != target.image) {
        ++it;
        continue;
      }
      const uint32_t address = it->first;
      ++it;
      RecordCopyFront(address);
      ++copied_front_write_;
    }
  }

  void RotateFrontBeforeClear(Image& target) {
    if (pending_fronts_.empty() || target.image == VK_NULL_HANDLE) {
      return;
    }
    uint32_t base = 0;
    uint32_t how_many = 0;
    for (const auto& [address, pending] : pending_fronts_) {
      if (pending.retained < 0 && pending.source_vk == target.image) {
        base = address;
        ++how_many;
      }
    }
    if (how_many == 0) {
      return;
    }
    int32_t free = -1;
    if (how_many == 1) {
      for (size_t i = 0; i < fronts_images_.size(); ++i) {
        const Image& candidate = fronts_images_[i].image;
        if (fronts_images_[i].retained_per == 0 && candidate.image != VK_NULL_HANDLE &&
            candidate.width == target.width && candidate.height == target.height &&
            candidate.format == target.format) {
          free = int32_t(i);
          break;
        }
      }
      if (free < 0 && fronts_images_.size() < kFrontImagesMax) {
        ImageFront new_entry;
        if (Create(new_entry.image, target.width, target.height,
                  VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT |
                      VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT,
                  target.format)) {
          Prepare(new_entry.image);
          fronts_images_.push_back(new_entry);
          free = int32_t(fronts_images_.size()) - 1;
          REXLOG_INFO("[native] targets: lazy front: spare image {} of {}x{} for the front buffer target",
                      fronts_images_.size(), target.width, target.height);
        }
      }
    }
    if (free < 0) {
      ++front_no_replenished_;
      BeforeWriteColor(target);
      return;
    }
    Image& replenished = fronts_images_[size_t(free)].image;
    std::swap(target.image, replenished.image);
    std::swap(target.memory, replenished.memory);
    std::swap(target.view, replenished.view);
    std::swap(target.prepared, replenished.prepared);
    fronts_images_[size_t(free)].retained_per = base;
    pending_fronts_[base].retained = free;
    if (draws_) {
      draws_->InvalidateImages(target.image, replenished.image);
    }
    ++front_rotations_;
  }

  void NoteReadFront(uint32_t address) {
    read_fronts_[address] = presented_;
    if (!pending_fronts_.empty() && pending_fronts_.count(address)) {
      RecordCopyFront(address);
      ++copied_front_read_;
    }
    if (!expired_fronts_.empty() && expired_fronts_.erase(address)) {
      ++front_late_reads_;
      if (!off_front_) {
        off_front_ = true;
        ::me::native::VerifyDifference();
        REXLOG_ERROR("[native] targets: lazy front: DIFFERENCE, a draw samples front buffer {:08X} without its last "
                     "copy. Turned off for the rest of the session: always copy",
                     address);
      }
    }
  }

  Image* FrontOnPresent(uint32_t address, uint32_t width, uint32_t height) {
    presented_fronts_[address] = presented_;
    if (!expired_fronts_.empty() && expired_fronts_.erase(address)) {
      ++front_late_reads_;
      if (!off_front_) {
        off_front_ = true;
        ::me::native::VerifyDifference();
        REXLOG_ERROR("[native] targets: lazy front: DIFFERENCE, the Swap paints front buffer {:08X} without its last copy. "
                     "Turned off for the rest of the session: always copy",
                     address);
      }
    }
    if (pending_fronts_.empty()) {
      return nullptr;
    }
    const auto p = pending_fronts_.find(address);
    if (p == pending_fronts_.end()) {
      return nullptr;
    }
    const auto r = resolved_.find(address);
    Image* const source = SourceFront(p->second);
    bool can = source && r != resolved_.end() && r->second.image.image == p->second.texture_vk &&
                 r->second.image.prepared && ramp_gamma_ &&
                 !off_front_;
    if (can) {
      const Image& texture = r->second.image;
      const uint32_t w = std::min(width ? width : texture.width, texture.width);
      const uint32_t h = std::min(height ? height : texture.height, texture.height);
      can = w == texture.width && h == texture.height && p->second.copy.extent.width == w &&
              p->second.copy.extent.height == h;
    }
    if (!can) {
      RecordCopyFront(address);
      ++copied_front_swap_;
      return nullptr;
    }
    if (p->second.retained >= 0) {
      ++painted_retained_front_;
    } else {
      ++painted_front_target_;
    }
    return source;
  }

  bool SendAndWait() override { return SendWork(false) && Record(); }

  bool WaitGpuOfTheAll() override {
    ++waits_gpu_reason_[2]; WaitGpu();
    return Record();
  }

  void MarkGpu(uint32_t category) override {
    if (queries_ == VK_NULL_HANDLE || !recording_) {
      return;
    }
    SlotWork& slot = slots_[slot_];
    if (slot.categories.size() + 1 >= kMarksPerSlot) {
      ++exhausted_marks_;
      return;
    }
    if (
(!slot.categories.empty() && slot.categories.back() == category)) {
      return;
    }
    if (!marks_categories_ && !slot.categories.empty()) {
      return;
    }
    write_mark_(commands_work_,
                    slot.precise_marks ? VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT : VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,
                    queries_, slot_ * kMarksPerSlot + uint32_t(slot.categories.size()));
    slot.categories.push_back(uint8_t(category));
    slot.labels.push_back(0);
    slot.descriptions.push_back(0);
    slot.draws_mark.push_back(0);
  }

  void DescribeMarkGpu(uint64_t description) override {
    SlotWork& slot = slots_[slot_];
    if (!slot.descriptions.empty()) slot.descriptions.back() = description;
  }

  void CountDrawMarkGpu() override {
    SlotWork& slot = slots_[slot_];
    if (!slot.draws_mark.empty()) ++slot.draws_mark.back();
  }

  void LabelMarkGpu(uint32_t label) override {
    SlotWork& slot = slots_[slot_];
    if (!slot.labels.empty() && !slot.labels.back()) slot.labels.back() = label;
  }

  void SplitMarkGpu(uint32_t label) override {
    if (queries_ == VK_NULL_HANDLE || !recording_ || !marks_categories_) return;
    SlotWork& slot = slots_[slot_];
    if (slot.categories.empty()) return;
    if (!slot.draws_mark.back() && !slot.labels.back()) {
      slot.labels.back() = label;
      return;
    }
    if (slot.categories.size() + 1 >= kMarksPerSlot) {
      ++exhausted_marks_;
      return;
    }
    const uint8_t category = slot.categories.back();
    write_mark_(commands_work_,
                slot.precise_marks ? VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT : VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,
                queries_, slot_ * kMarksPerSlot + uint32_t(slot.categories.size()));
    slot.categories.push_back(category);
    slot.labels.push_back(label);
    slot.descriptions.push_back(slot.descriptions.empty() ? 0 : slot.descriptions.back());
    slot.draws_mark.push_back(0);
  }

  uint32_t BeginStats(uint32_t category) override {
    if (stats_ == VK_NULL_HANDLE || !recording_ ||
        !REXCVAR_GET(masseffect_native_stats_pipeline) ||
        REXCVAR_GET(masseffect_native_stats_per_draw_s) > 0) {
      return UINT32_MAX;
    }
    SlotWork& slot = slots_[slot_];
    if (slot.stats.size() >= kStatsPerSlot) {
      ++stats_no_site_;
      if (stats_no_site_ % 200 == 1) {
        REXLOG_WARN("[native] targets: no room for pass statistics ({} times): the work has more than {} "
                    "passes", stats_no_site_, kStatsPerSlot);
      }
      return UINT32_MAX;
    }
    const uint32_t index =
        slot_ * kStatsPerSlot + uint32_t(slot.stats.size());
    dfn_.vkCmdBeginQuery(commands_work_, stats_, index, 0);
    slot.stats.emplace_back(index, uint8_t(category));
    return index;
  }

  void FinishStats(uint32_t index) override {
    if (stats_ != VK_NULL_HANDLE && index != UINT32_MAX && recording_) {
      dfn_.vkCmdEndQuery(commands_work_, stats_, index);
    }
  }

  uint32_t BeginStatsDraw(uint32_t label, uint32_t category, uint32_t vs_more_one) override {
    if (stats_draw_ == VK_NULL_HANDLE || !recording_ || !window_diagnostic_) {
      return UINT32_MAX;
    }
    SlotWork& slot = slots_[slot_];
    if (slot.stats_draw.size() >= kStatsDrawPerSlot) {
      ++stats_draw_no_site_;
      if (stats_draw_no_site_ % 2000 == 1) {
        REXLOG_WARN("[native] targets: no room for per-draw statistics ({} times)",
                    stats_draw_no_site_);
      }
      return UINT32_MAX;
    }
    const uint32_t index = slot_ * kStatsDrawPerSlot +
                            uint32_t(slot.stats_draw.size());
    if (marks_draw_ != VK_NULL_HANDLE) {
      write_mark_(commands_work_, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, marks_draw_, index * 2);
    }
    dfn_.vkCmdBeginQuery(commands_work_, stats_draw_, index, 0);
    slot.stats_draw.emplace_back(
        index, uint16_t((category % kGpuCategories) * kLabelsShader + label % kLabelsShader));
    slot.draw_ps.push_back(((category % kGpuCategories) << 24) | (label & 0xFFFFFF));
    slot.draw_vs.push_back(vs_more_one);
    return index;
  }

  void FinishStatsDraw(uint32_t index) override {
    if (stats_draw_ != VK_NULL_HANDLE && index != UINT32_MAX && recording_) {
      dfn_.vkCmdEndQuery(commands_work_, stats_draw_, index);
      if (marks_draw_ != VK_NULL_HANDLE) {
        write_mark_(commands_work_, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, marks_draw_, index * 2 + 1);
      }
    }
  }

 private:
  bool Reject(uint32_t cause, const char* text) {
    ++rejections_;
    if (warned_.insert(cause).second) {
      REXLOG_WARN("[native] targets: {} (cause {})", text, cause);
    }
    return false;
  }

  bool Rectangle(const RegistersCopy& reg, uint32_t pitch, int32_t& x0, int32_t& y0,
                  int32_t& x1, int32_t& y1) {
    if (reg.tiles_once_extension) {
      x0 = reg.rect_override[0];
      y0 = reg.rect_override[1];
      x1 = reg.rect_override[2];
      y1 = reg.rect_override[3];
      return x0 >= 0 && y0 >= 0 && x1 > x0 && y1 > y0;
    }
    const uint32_t type = reg.fetch_vertices[0] & 0x3;
    const uint32_t address = reg.fetch_vertices[0] >> 2;
    const auto order = static_cast<xenos::Endian>(reg.fetch_vertices[1] & 0x3);
    const uint32_t size = (reg.fetch_vertices[1] >> 2) & 0xFFFFFF;
    if (type != uint32_t(xenos::FetchConstantType::kVertex) || size != 3 * 2) {
      return Reject(5, "copy vertices in an unsupported format");
    }
    const uint8_t* vertices = memory_->TranslatePhysical(address * 4);
    const float mid_pixel =
        (reg.pa_su_vtx_cntl & 0x1) == uint32_t(xenos::PixelCenter::kD3DZero) ? 0.5f : 0.0f;
    int32_t fixed[6];
    for (int i = 0; i < 6; ++i) {
      float value;
      std::memcpy(&value, vertices + i * 4, sizeof(value));
      fixed[i] = Fixed16p8(xenos::GpuSwap(value, order) + mid_pixel);
    }
    x0 = (std::min({fixed[0], fixed[2], fixed[4]}) + 127) >> 8;
    y0 = (std::min({fixed[1], fixed[3], fixed[5]}) + 127) >> 8;
    x1 = (std::max({fixed[0], fixed[2], fixed[4]}) + 127) >> 8;
    y1 = (std::max({fixed[1], fixed[3], fixed[5]}) + 127) >> 8;

    const int32_t x_displacement = ExtenderSign15(reg.pa_sc_window_offset & 0x7FFF);
    const int32_t y_displacement = ExtenderSign15((reg.pa_sc_window_offset >> 16) & 0x7FFF);
    if ((reg.pa_su_sc_mode_cntl >> 16) & 0x1) {
      x0 += x_displacement;
      y0 += y_displacement;
      x1 += x_displacement;
      y1 += y_displacement;
    }
    int32_t left = int32_t(reg.pa_sc_window_scissor_tl & 0x3FFF);
    int32_t top = int32_t((reg.pa_sc_window_scissor_tl >> 16) & 0x3FFF);
    int32_t right = int32_t(reg.pa_sc_window_scissor_br & 0x3FFF);
    int32_t bottom = int32_t((reg.pa_sc_window_scissor_br >> 16) & 0x3FFF);
    if (!((reg.pa_sc_window_scissor_tl >> 31) & 0x1)) {
      left += x_displacement;
      top += y_displacement;
      right += x_displacement;
      bottom += y_displacement;
    }
    left = std::max(left, 0);
    top = std::max(top, 0);
    right = std::max(right, left);
    bottom = std::max(bottom, top);
    x0 = std::clamp(x0, left, right);
    y0 = std::clamp(y0, top, bottom);
    x1 = std::clamp(x1, left, right);
    y1 = std::clamp(y1, top, bottom);
    x0 &= ~int32_t(7);
    y0 &= ~int32_t(7);
    x1 = (x1 + 7) & ~int32_t(7);
    y1 = (y1 + 7) & ~int32_t(7);
    const int32_t pitch_aligned = int32_t(pitch & ~uint32_t(7));
    x0 = std::min(x0, pitch_aligned);
    x1 = std::min(x1, pitch_aligned);
    if (x0 >= x1 || y0 >= y1) {
      return Reject(6, "empty copy rectangle");
    }
    return true;
  }

  struct TargetMemo {
    uint64_t in = ~0ull;
    Image* image = nullptr;
  };
  std::array<TargetMemo, 4> target_memo_{}, depth_memo_{};
  uint64_t target_memo_hits_ = 0, target_memo_checked_ = 0;
  bool target_memo_on_ = true;
  bool TargetMemoActive() const {
    static const bool active =
        banjo::EnhancementActive(banjo::EnhancementGroup::kCpu, REXCVAR_GET(banjo_ring_target_memo));
    return active && target_memo_on_;
  }
  Image* TargetMemoHit(Image* memoized, Image* (TargetsVulkan::*lookup)(uint32_t, uint32_t, uint32_t), uint32_t base,
                       uint32_t format, uint32_t pitch, const char* what) {
    ++target_memo_hits_;
    static const bool verify_all = REXCVAR_GET(banjo_cpu_verify);
    if (!verify_all) return memoized;
    ++target_memo_checked_;
    Image* const full = (this->*lookup)(base, format, pitch);
    if (full != memoized) {
      ::me::native::VerifyDifference();
      target_memo_on_ = false;
      REXLOG_ERROR("[native] DIFFERENCE: {} memo for base {:X} format {} pitch {} gave another image than the lookup; "
                   "banjo_ring_target_memo off for the session", what, base, format, pitch);
    }
    return full;
  }

  Image* GetTarget(uint32_t base, uint32_t format, uint32_t pitch) {
    const uint64_t memo_in = (uint64_t(msaa_edram_actual_ & 0xF) << 40) | (uint64_t(base & 0xFFFFF) << 20) |
                             (uint64_t(format & 0xF) << 16) | (pitch & 0xFFFF);
    TargetMemo& memo = target_memo_[(base ^ (pitch >> 4)) & 3];
    const bool active = TargetMemoActive();
    if (active && memo.in == memo_in)
      return TargetMemoHit(memo.image, &TargetsVulkan::GetTargetLookup, base, format, pitch, "render target");
    Image* const found = GetTargetLookup(base, format, pitch);
    if (found && active && base <= 0xFFFFF && format <= 0xF && pitch <= 0xFFFF && msaa_edram_actual_ <= 0xF)
      memo = {memo_in, found};
    return found;
  }

  Image* GetTargetLookup(uint32_t base, uint32_t format, uint32_t pitch) {
    if (!pitch) {
      Reject(7, "render target with pitch 0");
      return nullptr;
    }
    const VkFormat host_format = HostFormatTargetColor(format);
    if (host_format == VK_FORMAT_UNDEFINED) {
      Reject(100 + format, "render target format not supported yet");
      return nullptr;
    }
    const uint8_t class_edram = ClassEdramFORMAT(format);
    const bool edram_64bpp = xenos::IsColorRenderTargetFormat64bpp(
        xenos::ColorRenderTargetFormat(format));
    const uint64_t key = (uint64_t(msaa_edram_actual_) << 44) |
                           (uint64_t(base) << 32) | (uint64_t(class_edram) << 24) |
                           (uint64_t(uint32_t(host_format) & 0xFF) << 16) | pitch;
    auto it = targets_.find(key);
    if (it != targets_.end()) {
      return &it->second;
    }
    const uint32_t height = std::min(kMaxTargetHeight, std::max<uint32_t>(720, (pitch + 15) & ~15u));
    Image image;
    image.edram_base = uint16_t(base);
    image.edram_format = class_edram;
    image.edram_64bpp = edram_64bpp;
    image.edram_msaa_x = msaa_edram_actual_ >= 2;
    image.edram_msaa_y = msaa_edram_actual_ >= 1;
    if (!Create(image, pitch, height,
               VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT |
                   VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT |
                   VK_IMAGE_USAGE_STORAGE_BIT,
               host_format)) {
      Reject(8, "could not create a render target");
      return nullptr;
    }
    REXLOG_INFO("[native] targets: render target base {:03X}, format {}, {}x{}", base, format, pitch, height);
    return &targets_.emplace(key, image).first->second;
  }

  struct OwnerTileEDRAM {
    Image* image = nullptr;
    uint16_t tile_local = 0;
    uint32_t version = 0;
  };

  uint32_t edram4_version_ = 0;
  uint32_t edram4_reason_ = 0;
  uint64_t edram4_overwrites_ = 0;
  uint64_t edram4_redirected_ = 0, edram4_redirected_tiles_ = 0, edram4_redirected_no_ = 0;
  std::map<std::string, uint64_t> edram4_stencil_no_reasons_, edram4_depth_no_reasons_;
  std::map<std::pair<const char*, uint32_t>, uint64_t> edram4_depth_no_pending_;
  uint64_t edram4_redirected_color_tiles_ = 0;
  uint64_t clear_merge_uses_ = 0, clear_merge_regions_ = 0, clear_merge_passes_ = 0, clear_merge_rects_ = 0,
           clear_merge_old_path_ = 0;
  struct RedirectedStamp { uint64_t site = 0; uint64_t version = 0; };
  std::unordered_map<const Image*, uint32_t> edram4_cleared_in_frame_;
  static uint64_t SiteClear(const Image* drawn, uint32_t ordinal) {
    return (uint64_t(reinterpret_cast<uintptr_t>(drawn)) << 8) ^ ordinal;
  }
  std::array<RedirectedStamp, 2048> edram4_stamps_{};
  struct Consumer { Image* view = nullptr; uint32_t confidence = 0; };
  std::unordered_map<uint64_t, Consumer> edram4_consumer_;
  uint64_t edram4_consumer_uses_ = 0;
  std::array<uint64_t, kGpuCategories> cat_intervals_{}, cat_max_ns_{}, cat_long_{};
  std::unordered_map<uint64_t, uint64_t> gpu_labels_ns_;
  int32_t dump_remaining_marks_ = 0;
  bool dump_done_marks_ = false;
  std::chrono::steady_clock::time_point dump_start_ = std::chrono::steady_clock::now();
  uint64_t edram4_stencil_redirected_ = 0, edram4_stencil_redirected_tiles_ = 0, edram4_stencil_redirected_no_ = 0;
  uint64_t exhausted_marks_ = 0;
  int8_t d32s8_supported_ = -1;
  uint64_t mark_max_ns_ = 0;
  std::string mark_max_desc_;
  uint64_t edram4_epoch_ = 1;
  uint64_t edram4_sync_fast_ = 0, edram4_pub_fast_ = 0;
  static bool ContainsRect(const VkRect2D& a, const VkRect2D& b) {
    return b.extent.width && b.extent.height && b.offset.x >= a.offset.x && b.offset.y >= a.offset.y &&
           int64_t(b.offset.x) + b.extent.width <= int64_t(a.offset.x) + a.extent.width &&
           int64_t(b.offset.y) + b.extent.height <= int64_t(a.offset.y) + a.extent.height;
  }
  uint64_t edram4_sync_calls_ = 0, edram4_sync_visited_ = 0, edram4_pub_calls_ = 0, edram4_pub_visited_ = 0;
  struct Edram4DrawDesc {
    uint32_t slot = 0;
    int vs = -1, ps = -1;
    uint32_t prim = 0, count = 0, dc = 0, clip = 0, vte = 0, mask = 0, blend0 = 0;
    int32_t x = 0, y = 0;
    uint32_t width = 0, height = 0, overwrite = 0;
    int estimate = -1;
    bool valid = false;
    Edram4DrawDesc() = default;
    Edram4DrawDesc(uint32_t slot_, int vs_, int ps_, uint32_t prim_, uint32_t count_, uint32_t dc_, uint32_t clip_,
                   uint32_t vte_, uint32_t mask_, uint32_t blend0_, int32_t x_, int32_t y_, uint32_t width_,
                   uint32_t height_, uint32_t overwrite_, int estimate_)
        : slot(slot_), vs(vs_), ps(ps_), prim(prim_), count(count_), dc(dc_), clip(clip_), vte(vte_), mask(mask_),
          blend0(blend0_), x(x_), y(y_), width(width_), height(height_), overwrite(overwrite_),
          estimate(estimate_), valid(true) {}
    std::string Format() const {
      if (!valid) return {};
      return fmt::format(
          "slot{} VS n{} PS n{} prim {} count {} dc {:08X} clip {:08X} vte {:08X} mask {:08X} blend0 {:08X} "
          "scissor {},{}+{}x{} overwrite {:X} est {}",
          slot, vs, ps, prim, count, dc, clip, vte, mask, blend0, x, y, width, height, overwrite, estimate);
    }
  };
  Edram4DrawDesc edram4_draw_desc_;
  uint32_t edram4_traces_ = 0;
  uint32_t banjo_plan_failures_ = 0;
  uint32_t absorbed_logged_ = 0;
  uint64_t banjo_transfers_skipped_ = 0;
  std::array<std::array<uint64_t, 5>, 4> edram4_transfer_ops_{}, edram4_transfer_tiles_{};
  std::array<uint64_t, 5> edram4_transfer_full_{};
  struct ParEDRAM4 {
    uint64_t ops = 0, tiles = 0;
    std::string example;
    std::map<std::string, std::pair<uint64_t, uint64_t>> draws;
  };
  std::map<std::string, ParEDRAM4> edram4_transfer_pairs_;
  const SubmissionDraw* edram4_submission_ = nullptr;
  uint32_t edram4_slot_ = 0;
  std::string DescribeDrawEDRAM4() const {
    if (!edram4_submission_ || !edram4_submission_->registers) return "-";
    const auto& p = *edram4_submission_;
    const uint32_t* r = p.registers;
    return fmt::format(
        "slot{} VS n{} PS n{} prim {} count {} dc {:08X} stencil {:08X} mode {} mask {:08X} blend0 {:08X} "
        "scissor {},{}+{}x{} surf {:08X} depth {:08X} color0 {:08X}",
        edram4_slot_, p.vs ? int(p.vs->number) : -1, p.ps ? int(p.ps->number) : -1,
        r[gr::XE_GPU_REG_VGT_DRAW_INITIATOR] & 63, r[gr::XE_GPU_REG_VGT_DRAW_INITIATOR] >> 16,
        r[gr::XE_GPU_REG_RB_DEPTHCONTROL], r[gr::XE_GPU_REG_RB_STENCILREFMASK],
        r[gr::XE_GPU_REG_RB_MODECONTROL] & 7, r[gr::XE_GPU_REG_RB_COLOR_MASK],
        r[gr::XE_GPU_REG_RB_BLENDCONTROL0], edram4_draw_area_.offset.x, edram4_draw_area_.offset.y,
        edram4_draw_area_.extent.width, edram4_draw_area_.extent.height,
        r[gr::XE_GPU_REG_RB_SURFACE_INFO], r[gr::XE_GPU_REG_RB_DEPTH_INFO], r[kDiagRegsColorInfo[0]]);
  }
  std::unordered_map<const Image*, std::vector<uint32_t>> edram4_views_;
  uint64_t edram4_sync_skipped_ = 0, edram4_sync_copied_ = 0;
  bool SynchronizedEDRAM4(const Image& view, uint32_t physical, uint32_t version) const {
    if (!version || !REXCVAR_GET(masseffect_native_edram4_cache_sync)) return false;
    const auto it = edram4_views_.find(&view);
    return it != edram4_views_.end() && it->second[physical & 2047u] == version;
  }
  void NoteSynchronizedEDRAM4(const Image& view, uint32_t physical, uint32_t version) {
    auto& versions = edram4_views_[&view];
    if (versions.empty()) versions.assign(2048, 0);
    versions[physical & 2047u] = version;
  }
  void ForgetSynchronizedEDRAM4(const Image& view) {
    edram4_memo_.valid = false;
    edram4_views_.erase(&view);
    edram4_alias_1x_.erase(&view);
    for (auto it = edram4_consumer_.begin(); it != edram4_consumer_.end();)
      it = it->second.view == &view ? edram4_consumer_.erase(it) : std::next(it);
    edram4_stencil_source_.erase(&view);
    for (auto& [v, sources] : edram4_stencil_source_)
      for (auto& f : sources) if (f.image == &view) f = {};
    for (auto it = edram4_alias_1x_.begin(); it != edram4_alias_1x_.end();)
      it = it->second == &view ? edram4_alias_1x_.erase(it) : std::next(it);
  }
  std::unordered_map<const Image*, Image*> edram4_alias_1x_;
  struct SpanEDRAM4 {
    Image* source;
    uint32_t tile_source, tile, count;
    bool native_msaa_import;
  };
  struct CopyStencilPending {
    Image* source;
    Image* target;
    uint32_t source_start, target_start, count;
    VkRect2D scissor;
  };
  struct BatchEDRAM4 {
    bool active = false;
    bool compute_pending = false;
    bool import_open = false;
    VkRenderPass import_pass = VK_NULL_HANDLE;
    VkFramebuffer import_fb = VK_NULL_HANDLE;
    bool has_area = false;
    VkRect2D area_import{};
    std::vector<CopyStencilPending> copies_stencil;
  } edram4_batch_;
  uint64_t edram4_batch_spans_ = 0, edram4_batch_saved_passes_ = 0, edram4_batch_saved_barriers_ = 0;
  struct SourceStencil { const Image* image = nullptr; uint16_t tile = 0; };
  std::unordered_map<const Image*, std::vector<SourceStencil>> edram4_stencil_source_;
  uint64_t edram4_stencil_sources_serial_ = 0;
  std::vector<SourceStencil>& StencilSourcesWrite(const Image* view) {
    ++edram4_stencil_sources_serial_;
    return edram4_stencil_source_[view];
  }

  struct EdramDrawMemo {
    bool valid = false;
    std::array<uint32_t, 14> key{};
    bool skipped_mode = false;
    bool ps_null = true;
    uint32_t ps_outputs = 0;
    int64_t used_height = -1;
    uint64_t stencil_serial = 0;
    std::array<Image*, 5> images{};
    std::array<bool, 5> writes{};
    bool writes_stencil = false;
    bool depth_raster_grid_eligible = false;
    VkRect2D area{};
    me::native::EdramBoundPlan plan{};
    uint32_t last_slot = 0;
  };
  EdramDrawMemo edram4_memo_;
  bool edram4_memo_on_ = true;
  uint32_t edram4_memo_checks_left_ = 4096;
  uint64_t edram4_memo_hits_ = 0, edram4_memo_misses_ = 0, edram4_memo_ineligible_ = 0, edram4_memo_checked_ = 0;
  bool edram4_published_no_stencil_ = false;
  std::vector<VkRect2D> edram4_cuts_extra_;
  bool edram4_import_stencil_only_ = false;
  uint64_t edram4_stencil_fetched_ = 0, edram4_stencil_fetched_tiles_ = 0;
  uint64_t fetch3d_ = 0, fetch3d_clear_only_ = 0;
  static bool StencilFetch3dKey() {
    static const bool on =
        banjo::EnhancementActive(banjo::EnhancementGroup::kNonCpu, REXCVAR_GET(banjo_gpu_stencil_fetch_3d));
    return on;
  }
  static bool StencilFetch3d() { return StencilFetch3dKey() && me::native::AbOn(32); }
  static bool StencilClearPartial() {
    static const bool on =
        banjo::EnhancementActive(banjo::EnhancementGroup::kNonCpu, REXCVAR_GET(banjo_gpu_stencil_clear_partial));
    return on && me::native::AbOn(57);
  }
  uint64_t partial_draws_ = 0, partial_strips_ = 0, partial_tiles_ = 0, partial_fallback_ = 0, partial_left_ = 0;
  static bool EdramChecksCpu() {
    static const bool on =
        banjo::EnhancementActive(banjo::EnhancementGroup::kNonCpu, REXCVAR_GET(banjo_gpu_edram_checks_cpu));
    return on;
  }
  uint64_t edram_checks_cpu_imports_ = 0;
  uint64_t edram4_bits_skipped_ = 0;
  std::optional<VkRect2D> edram4_stencil_replacement_;
  uint64_t edram4_stencil_replaced_ = 0;
  std::map<std::string, std::pair<uint64_t, uint64_t>> edram4_import9_pairs_;
  bool edram4_draw_writes_stencil_ = false;
  uint64_t edram4_stencil_inherited_ = 0;
  uint64_t edram4_stencil_skipped_ = 0, edram4_stencil_returned_ = 0, edram4_stencil_inexact_ = 0,
           edram4_stencil_late_ = 0, edram4_stencil_exported_ = 0;
  bool StencilDeferredEDRAM4(const Image& view, uint32_t start, uint32_t count) const {
    const auto it = edram4_stencil_source_.find(&view);
    if (it == edram4_stencil_source_.end()) return false;
    for (uint32_t i = 0; i < count; ++i) if (it->second[(start + i) & 2047u].image) return true;
    return false;
  }
  void StencilRealEDRAM4(const Image& view, uint32_t start, uint32_t count) {
    const auto it = edram4_stencil_source_.find(&view);
    if (it == edram4_stencil_source_.end()) return;
    for (uint32_t i = 0; i < count; ++i) it->second[(start + i) & 2047u] = {};
  }

  struct ViewsDepthEDRAM {
    VkImageView depth = VK_NULL_HANDLE;
    VkImageView stencil = VK_NULL_HANDLE;
  };

  struct PassImportDepthEDRAM {
    VkRenderPass render_pass = VK_NULL_HANDLE;
    std::array<VkPipeline, 6> pipelines{};
    std::array<VkPipeline, 6> pipelines_fast{};
  };

  struct PassConversionColorFrag {
    VkRenderPass render_pass = VK_NULL_HANDLE;
    VkPipeline pipeline = VK_NULL_HANDLE;
  };

  bool FailureEDRAM4(const char* reason, const Image& target, const Image* source = nullptr) {
    edram4_operation_failed_ = true;
    const auto class_value = [](const Image& image) {
      return uint32_t(image.edram_format) | (uint32_t(image.edram_depth) << 8) |
             (uint32_t(image.edram_64bpp) << 9) | (uint32_t(image.edram_msaa_x) << 10) |
             (uint32_t(image.edram_msaa_y) << 11);
    };
    const std::string key = std::string(reason) + "/" + std::to_string(class_value(target)) + "/" +
                            std::to_string(source ? class_value(*source) : UINT32_MAX);
    auto found = edram4_rejections_per_class_.find(key);
    if (found == edram4_rejections_per_class_.end()) {
      if (edram4_rejections_per_class_.size() >= 128) {
        if (!edram4_log_cap_) {
          edram4_log_cap_ = true;
          REXLOG_WARN("[native] EDRAM mode4 reject log capped at 128 distinct contracts; total failures still counted");
        }
        return false;
      }
      found = edram4_rejections_per_class_.emplace(key, 0).first;
    }
    if (++found->second <= 3) {
      REXLOG_WARN("[native] EDRAM mode4 REJECT {}: dest {:03X}/{} depth {} source {:03X}/{} depth {} "
                  "(diagnostic transfers, NOT complete emulation)",
                  reason, target.edram_base, target.edram_format, target.edram_depth,
                  source ? source->edram_base : 0u, source ? source->edram_format : 0u,
                  source ? source->edram_depth : false);
    }
    return false;
  }

  bool TileUsedEDRAM4(const Image& image, uint32_t tile, const VkRect2D& area,
                       bool* covered_whole = nullptr) const {
    const uint32_t pitch_tiles = PitchTilesEDRAM(image);
    if (!pitch_tiles || !area.extent.width || !area.extent.height) return false;
    const uint32_t tile_width = 80u >> (uint32_t(image.edram_64bpp) + image.edram_msaa_x);
    const uint32_t tile_height = 16u >> image.edram_msaa_y;
    const uint32_t x = (tile % pitch_tiles) * tile_width;
    const uint32_t y = (tile / pitch_tiles) * tile_height;
    const int64_t x0 = std::max<int64_t>(0, area.offset.x);
    const int64_t y0 = std::max<int64_t>(0, area.offset.y);
    const int64_t x1 = int64_t(area.offset.x) + area.extent.width;
    const int64_t y1 = int64_t(area.offset.y) + area.extent.height;
    if (covered_whole)
      *covered_whole = x >= x0 && y >= y0 && x + tile_width <= x1 && y + tile_height <= y1 &&
                          x + tile_width <= image.width && y + tile_height <= image.height;
    return x < image.width && y < image.height && x < x1 && y < y1 &&
           int64_t(x + tile_width) > x0 && int64_t(y + tile_height) > y0;
  }

  struct RangeTiles4 { uint32_t pitch = 0, tx0 = 0, tx1 = 0, ty0 = 0, ty1 = 0; };
  static bool RangeTilesEDRAM4(const Image& image, const VkRect2D& area, RangeTiles4& r) {
    r.pitch = PitchTilesEDRAM(image);
    if (!r.pitch || !area.extent.width || !area.extent.height) return false;
    const uint32_t tile_width = 80u >> (uint32_t(image.edram_64bpp) + image.edram_msaa_x);
    const uint32_t tile_height = 16u >> image.edram_msaa_y;
    const int64_t x0 = std::max<int64_t>(0, area.offset.x), y0 = std::max<int64_t>(0, area.offset.y);
    const int64_t x1 = std::min<int64_t>(int64_t(area.offset.x) + area.extent.width, image.width);
    const int64_t y1 = std::min<int64_t>(int64_t(area.offset.y) + area.extent.height, image.height);
    if (x1 <= x0 || y1 <= y0) return false;
    r.tx0 = uint32_t(x0 / tile_width);
    r.tx1 = std::min<uint32_t>(r.pitch, uint32_t((x1 + tile_width - 1) / tile_width));
    r.ty0 = uint32_t(y0 / tile_height);
    r.ty1 = uint32_t((y1 + tile_height - 1) / tile_height);
    return r.tx1 > r.tx0;
  }

  bool ValidateSimultaneousClearEDRAM4(const RegistersCopy& reg) {
    me::native::EdramClearPlan plan;
    VkRect2D area{};
    if (!GetPlanClearedEDRAM4(reg, plan, area)) return false;
    if (!plan.depth.length && !plan.color.length) return true;
    const uint32_t control = reg.rb_copy_control;
    const uint32_t source = control & 7u;
    const uint32_t pitch = reg.rb_surface_info & 0x3FFF;
    const uint32_t msaa = (reg.rb_surface_info >> 16) & 3u;
    Image color{}, depth{};
    const uint32_t color_info = source < xenos::kMaxColorRenderTargets ? reg.rb_color_info[source] : 0;
    color.edram_base = color_info & 0xFFF;
    color.edram_format = (color_info >> 16) & 15u;
    color.edram_64bpp = xenos::IsColorRenderTargetFormat64bpp(
        xenos::ColorRenderTargetFormat(color.edram_format));
    depth.edram_base = reg.rb_depth_info & 0xFFF;
    depth.edram_format = (reg.rb_depth_info >> 16) & 1u;
    depth.edram_depth = true;
    color.width = depth.width = pitch;
    color.height = depth.height = std::min(kMaxTargetHeight,
        std::max<uint32_t>(720, (pitch + 15) & ~15u));
    color.edram_msaa_x = depth.edram_msaa_x = msaa >= 2;
    color.edram_msaa_y = depth.edram_msaa_y = msaa >= 1;
    const me::native::EdramPixelRectangle cutout{uint32_t(area.offset.x), uint32_t(area.offset.y),
        area.extent.width, area.extent.height};
    if (!me::native::PlanEdramClearRectangles(plan.color, PitchTilesEDRAM(color), msaa,
            color.edram_64bpp, color.width, color.height, cutout).valid ||
        !me::native::PlanEdramClearRectangles(plan.depth, PitchTilesEDRAM(depth), msaa,
            false, depth.width, depth.height, cutout).valid)
      return FailureEDRAM4("SDK clear span lacks complete physical backing", color, &depth);
    return true;
  }

  bool GetPlanClearedEDRAM4(const RegistersCopy& reg, me::native::EdramClearPlan& plan,
                                 VkRect2D& area) {
    const uint32_t control = reg.rb_copy_control, source = control & 7u;
    const bool color = source < xenos::kMaxColorRenderTargets && (control & (1u << 8));
    const bool depth = (control & (1u << 9)) && clear_depth_;
    if (!color && !depth) { plan.valid = true; return true; }
    const uint32_t pitch = reg.rb_surface_info & 0x3FFF;
    const uint32_t msaa = (reg.rb_surface_info >> 16) & 3u;
    Image diagnostic{};
    if (!pitch || pitch > 8192 || msaa > 2)
      return FailureEDRAM4("invalid clear physical layout", diagnostic);
    int32_t x0, y0, x1, y1;
    if (!Rectangle(reg, pitch, x0, y0, x1, y1))
      return FailureEDRAM4("clear rectangle unavailable", diagnostic);
    if (reg.banjo_surface_size && !reg.pa_sc_window_offset) {
      const int32_t sw = int32_t(reg.banjo_surface_size & 0xFFFFu), sh = int32_t(reg.banjo_surface_size >> 16);
      const int32_t rows = msaa ? 8 : 16;
      if (x0 <= 0 && y0 <= 0 && x1 >= sw && y1 >= sh && sw <= int32_t(pitch)) {
        const int32_t wx1 = int32_t(pitch), wy1 = std::max(y1, (sh + rows - 1) / rows * rows);
        if (wx1 != x1 || wy1 != y1) ++resolve_clears_widened_;
        x1 = wx1;
        y1 = wy1;
      }
    }
    const uint32_t height = std::min(kMaxTargetHeight,
        std::max<uint32_t>(720, (pitch + 15) & ~15u));
    const auto rectangle = me::native::ClipClearRectangle(x0, y0, x1, y1, pitch, height);
    area = {{rectangle.x, rectangle.y}, {rectangle.width, rectangle.height}};
    me::native::EdramClearRequest request;
    request.depth_base = reg.rb_depth_info & 0xFFF;
    request.color_base = color ? reg.rb_color_info[source] & 0xFFF : 0;
    request.pitch_tiles_at_32bpp = me::native::EdramLayout(msaa, false).pitch_tiles(pitch);
    request.msaa = msaa;
    request.clear_depth = depth;
    request.clear_color = color;
    request.color_wide = color && xenos::IsColorRenderTargetFormat64bpp(
        xenos::ColorRenderTargetFormat((reg.rb_color_info[source] >> 16) & 15));
    request.x_pixels = uint32_t(rectangle.x);
    request.y_pixels = uint32_t(rectangle.y);
    request.width_pixels = rectangle.width;
    request.height_pixels = rectangle.height;
    plan = me::native::PlanEdramClearRanges(request);
    if (!plan.valid) return FailureEDRAM4("invalid SDK clear range", diagnostic);
    return true;
  }

  bool PrepareRangeClearEDRAM4(Image& image, me::native::EdramRelativeSpan span,
      const VkRect2D& cutout, me::native::EdramClearRectangles& rectangles) {
    if (image.guest_width || image.guest_height)
      return FailureEDRAM4("scaled clear has no physical backing", image);
    const VkRect2D host_cutout = RasterArea(image, cutout);
    rectangles = me::native::PlanEdramClearRectangles(span, PitchTilesEDRAM(image),
        image.edram_msaa_x ? 2u : image.edram_msaa_y, image.edram_64bpp, image.width, image.height,
        {uint32_t(host_cutout.offset.x), uint32_t(host_cutout.offset.y), host_cutout.extent.width, host_cutout.extent.height});
    if (!rectangles.valid) return FailureEDRAM4("clear span has missing tile padding", image);
    if (!span.length) return true;
    const VkRect2D backing{{0, 0}, {image.width, image.height}};
    edram4_reason_ = 1;
    return SynchronizeEDRAM4(image, backing, span.end(), true, span.start, &host_cutout);
  }

  void PublishRangeClearEDRAM4(Image& image, me::native::EdramRelativeSpan span) {
    for (uint32_t tile = span.start; tile < span.end(); ++tile) {
      const uint32_t physical = (image.edram_base + tile) & 2047u;
      if (physical == TraceTileEDRAM4() && TraceEventEDRAM4(physical)) {
        const auto old = owners_tiles_edram4_[physical];
        REXLOG_INFO("[native] EDRAM TILE TRACE clear-publish frame={} draw={} physical={} "
                    "before=[{}] after=[{}] range={}:{}",
                    trace_frame_, draws_ ? draws_->Drawn() : 0,
                    physical, TraceImageEDRAM4(old.image, old.tile_local),
                    TraceImageEDRAM4(&image, tile), span.start, span.end());
      }
      DropSplitEDRAM4(physical);
      owners_tiles_edram4_[(image.edram_base + tile) & 2047] = {&image, uint16_t(tile), ++edram4_version_};
    }
    ++edram4_epoch_;
    if (image.edram_depth) StencilRealEDRAM4(image, span.start, span.end() - span.start);
  }

  static bool LeanBarriersKey() {
    static const bool on =
        banjo::EnhancementActive(banjo::EnhancementGroup::kNonCpu, REXCVAR_GET(banjo_gpu_edram4_lean_barriers));
    return on;
  }
  void BarrierAroundClearEDRAM4() {
    if (LeanBarriersKey() && me::native::AbOn(33)) {
      CloseComputeBatchEDRAM4();
      ++lean_barriers_skipped_;
      return;
    }
    BarrierClearEDRAM4();
  }
  uint64_t lean_barriers_skipped_ = 0;
  uint64_t lean_resolve_barriers_ = 0;
  static bool ResolveClearMerge() {
    static const bool on =
        banjo::EnhancementActive(banjo::EnhancementGroup::kNonCpu, REXCVAR_GET(banjo_gpu_resolve_clear_merge));
    return on && me::native::AbOn(36);
  }
  uint64_t resolve_clears_merged_ = 0, resolve_clear_passes_saved_ = 0;
  static std::vector<VkRect2D> RectsOfPlan(const me::native::EdramClearRectangles& rectangles) {
    std::vector<VkRect2D> out;
    out.reserve(rectangles.count);
    for (uint32_t i = 0; i < rectangles.count; ++i) {
      const auto& r = rectangles.rectangles[i];
      out.push_back({{int32_t(r.x), int32_t(r.y)}, {r.width, r.height}});
    }
    return out;
  }

  void BarrierClearEDRAM4() {
    VkMemoryBarrier barrier{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
    barrier.srcAccessMask = barrier.dstAccessMask =
        VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT;
    dfn_.vkCmdPipelineBarrier(commands_work_, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
        VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 1, &barrier, 0, nullptr, 0, nullptr);
  }

  uint32_t TraceTileEDRAM4() const {
    if (trace_tile_none_ && trace_tile_fast_) return UINT32_MAX;
    return TraceTileEDRAM4Slow();
  }
  const bool trace_tile_fast_ = CompareActiveFast();
  uint64_t trace_frame_ = 0;
  mutable bool trace_tile_none_ = false;

  uint32_t TraceTileEDRAM4Slow() const {
    static const uint32_t selected = [] {
      static const std::string from_cvar = [] {
        std::string v = REXCVAR_GET(masseffect_diag_trace_tile);
        std::erase(v, '"');
        REXLOG_INFO("[native] EDRAM tile trace cvar: '{}'", v);
        return v;
      }();
      const char* value = from_cvar.c_str();
      if (!value || !*value) return UINT32_MAX;
      uint32_t tile = 0;
      for (const char* p = value; *p; ++p) {
        if (*p < '0' || *p > '9' || tile > 2047u / 10u) return UINT32_MAX;
        tile = tile * 10u + uint32_t(*p - '0');
        if (tile >= 2048) return UINT32_MAX;
      }
      return tile;
    }();
    if (selected == UINT32_MAX) {
      trace_tile_none_ = true;
      if (trace_tile_fast_) return UINT32_MAX;
    }
    if (selected == UINT32_MAX || REXCVAR_GET(masseffect_diag_trace_tile).empty()) return UINT32_MAX;
    static const auto start = std::chrono::steady_clock::now();
    if (std::chrono::steady_clock::now() - start <
        std::chrono::seconds(REXCVAR_GET(masseffect_diag_trace_from_s))) return UINT32_MAX;
    static const bool warned = [&] {
      REXLOG_INFO("[native] EDRAM tile trace active: physical tile {}", selected);
      return true;
    }();
    (void)warned;
    return selected;
  }

  bool TraceEventEDRAM4(uint32_t tile) const {
    if (tile == UINT32_MAX) return false;
    static uint64_t frame = UINT64_MAX;
    static uint32_t events = 0;
    if (frame != trace_frame_) {
      frame = trace_frame_;
      events = 0;
    }
    if (events++ < 1024) return true;
    if (events == 1025)
      REXLOG_WARN("[native] EDRAM TILE TRACE truncated frame={} physical={} cap=1024",
                  frame, tile);
    return false;
  }

  std::string TraceImageEDRAM4(const Image* image, uint32_t local) const {
    if (!image) return "none";
    return fmt::format("token={:X} vkimage={:X} base={:03X} guestfmt={} hostfmt={} depth={} pitchtiles={} "
                       "extent={}x{} msaaXY={},{} gridX={} half={} wide={} local={}",
                       reinterpret_cast<uintptr_t>(image), (uint64_t)image->image, image->edram_base,
                       uint32_t(image->edram_format), uint32_t(image->format),
                       image->edram_depth, PitchTilesEDRAM(*image),
                       image->width, image->height, image->edram_msaa_x, image->edram_msaa_y,
                       image->raster_grid_x, image->depth_float24_half, image->edram_64bpp, local);
  }

  bool DrawTouchesTraceTileEDRAM4() const {
    const uint32_t physical = TraceTileEDRAM4();
    if (physical == UINT32_MAX) return false;
    for (uint32_t slot = 0; slot < 5; ++slot) {
      const Image* image = edram4_draw_images_[slot];
      if (!image) continue;
      const uint32_t local = (physical - image->edram_base) & 2047u;
      if (local < edram4_draw_plan_.length_tiles[slot] &&
          TileUsedEDRAM4(*image, local, RasterArea(*image, edram4_draw_area_))) return true;
    }
    return false;
  }

  void PublishEDRAM4(Image& image, const VkRect2D& area, uint32_t limit = 2048,
                      bool keep_version = false) {
    const uint32_t rows = (image.height + (16u >> image.edram_msaa_y) - 1) /
                           (16u >> image.edram_msaa_y);
    const uint32_t tiles = std::min({PitchTilesEDRAM(image) * rows, limit, 2048u});
    const uint32_t trace_physical = TraceTileEDRAM4();
    RangeTiles4 range;
    ++edram4_pub_calls_;
    if (!edram4_split_pending_.empty()) [[unlikely]] {
      for (const SplitPendingEDRAM4& q : edram4_split_pending_)
        if (!q.split.rest && q.target == &image && owners_tiles_edram4_[q.physical].image == &image)
          DropSplitEDRAM4(q.physical);
    }
    if (REXCVAR_GET(masseffect_native_edram4_fast) && !keep_version &&
        image.edram4_epoch == edram4_epoch_ && !image.edram4_exported &&
        ContainsRect(image.edram4_own, area)) {
      ++edram4_pub_fast_;
      return;
    }
    if (!RangeTilesEDRAM4(image, area, range)) return;
    bool change_owner = false;
    edram4_pub_visited_ += uint64_t(range.tx1 - range.tx0) * (range.ty1 - range.ty0);
    for (uint32_t ty = range.ty0; ty < range.ty1 && ty * range.pitch < tiles; ++ty)
    for (uint32_t tile = ty * range.pitch + range.tx0; tile < std::min(ty * range.pitch + range.tx1, tiles); ++tile) {
      {
        const uint32_t physical = (image.edram_base + tile) & 2047u;
        const auto old = owners_tiles_edram4_[physical];
        if (physical == trace_physical &&
            (old.image != &image || old.tile_local != tile) && TraceEventEDRAM4(physical)) {
          REXLOG_INFO("[native] EDRAM TILE TRACE publish frame={} draw={} physical={} "
                      "before=[{}] after=[{}] area={},{}+{}x{} limit={}",
                      trace_frame_, draws_ ? draws_->Drawn() : 0,
                      physical, TraceImageEDRAM4(old.image, old.tile_local),
                      TraceImageEDRAM4(&image, tile), area.offset.x, area.offset.y,
                      area.extent.width, area.extent.height, limit);
        }
        if (old.image != &image || old.tile_local != tile) {
          change_owner = true;
          if (edram4_splits_[physical].rest || !edram4_split_pending_.empty()) [[unlikely]]
            SplitOwnerChangeEDRAM4(image, physical);
          if (image.edram_depth && REXCVAR_GET(masseffect_native_edram4_stencil_lazy)) {
            if (edram4_published_no_stencil_ && old.image &&
                (old.image->edram_depth ||
                 (!old.image->edram_64bpp && (old.image->edram_format == 0 || old.image->edram_format == 2 ||
                                               old.image->edram_format == 3)))) {
              const auto previous = edram4_stencil_source_.find(old.image);
              const SourceStencil f = previous != edram4_stencil_source_.end() && previous->second[old.tile_local & 2047u].image
                  ? previous->second[old.tile_local & 2047u] : SourceStencil{old.image, uint16_t(old.tile_local & 2047u)};
              auto& sources = StencilSourcesWrite(&image);
              if (sources.empty()) sources.resize(2048);
              sources[tile & 2047u] = f.image == &image && f.tile == (tile & 2047u) ? SourceStencil{} : f;
              ++edram4_stencil_inherited_;
            } else {
              StencilRealEDRAM4(image, tile, 1);
            }
          }
        }
        if (keep_version && old.version && REXCVAR_GET(masseffect_native_edram4_cache_sync)) {
          if (old.image && old.image != &image) {
            NoteSynchronizedEDRAM4(*old.image, physical, old.version);
            image.edram4_exported = true;
          }
          NoteSynchronizedEDRAM4(image, physical, old.version);
          owners_tiles_edram4_[physical] = {&image, uint16_t(tile), old.version};
        } else {
          owners_tiles_edram4_[physical] = {&image, uint16_t(tile), ++edram4_version_};
        }
      }
    }
    if (change_owner) ++edram4_epoch_;
    if (range.ty1 * range.pitch <= tiles) {
      const VkRect2D own{{std::max(0, area.offset.x), std::max(0, area.offset.y)},
                            {uint32_t(std::min<int64_t>(int64_t(area.offset.x) + area.extent.width, image.width) -
                                      std::max(0, area.offset.x)),
                             uint32_t(std::min<int64_t>(int64_t(area.offset.y) + area.extent.height, image.height) -
                                      std::max(0, area.offset.y))}};
      const bool previous_covers = image.edram4_epoch != edram4_epoch_ || ContainsRect(own, image.edram4_own);
      if (!keep_version && previous_covers) image.edram4_exported = false;
      if (image.edram4_epoch != edram4_epoch_ || ContainsRect(own, image.edram4_own)) {
        image.edram4_own = own;
        image.edram4_epoch = edram4_epoch_;
      }
    }
  }

  bool PublishStencilClearEDRAM4(Image& drawn,
      const me::native::StencilClearOwnershipProof& proof, uint32_t limit) {
    if (!proof.eligible || !drawn.edram_depth || drawn.guest_width || drawn.guest_height ||
        proof.length_tiles != limit || !limit || limit > 2048 ||
        PitchTilesEDRAM(drawn) != proof.columns_tiles)
      return FailureEDRAM4("canonical stencil clear invalid physical proof", drawn);
    if (!HealSplitsInRangeEDRAM4(drawn, 0, limit, "stencil clear in its owner")) return false;
    struct Region { Image* owner; uint32_t local, first, count; VkRect2D area; };
    std::vector<Region> regions;
    for (uint32_t tile = 0; tile < limit;) {
      const auto owner = owners_tiles_edram4_[(drawn.edram_base + tile) & 2047u];
      if (!owner.image || owner.image == &drawn) { ++tile; continue; }
      Image& canonical = *owner.image;
      if (!canonical.edram_depth || canonical.edram_64bpp ||
          canonical.guest_width || canonical.guest_height || canonical.image == drawn.image ||
          !canonical.prepared)
        return FailureEDRAM4("canonical stencil clear needs an independent depth owner", drawn, &canonical);
      const uint32_t pitch = PitchTilesEDRAM(canonical);
      const uint32_t width = 80u >> canonical.edram_msaa_x;
      const uint32_t height = 16u >> canonical.edram_msaa_y;
      if (!pitch || canonical.width % width)
        return FailureEDRAM4("canonical stencil clear lacks physical padding", drawn, &canonical);
      const uint32_t x = (owner.tile_local % pitch) * width;
      const uint32_t y = (owner.tile_local / pitch) * height;
      if (x >= canonical.width || y >= canonical.height ||
          width > canonical.width - x || height > canonical.height - y)
        return FailureEDRAM4("canonical stencil clear exceeds depth backing", drawn, &canonical);
      uint32_t count = 1;
      while (tile + count < limit && (owner.tile_local % pitch) + count < pitch) {
        const auto next = owners_tiles_edram4_[(drawn.edram_base + tile + count) & 2047u];
        if (next.image != &canonical || next.tile_local != owner.tile_local + count) break;
        ++count;
      }
      if (uint64_t(width) * count > canonical.width - x)
        return FailureEDRAM4("canonical stencil clear row exceeds depth backing", drawn, &canonical);
      regions.push_back({&canonical, owner.tile_local, tile, count,
                        {{int32_t(x), int32_t(y)}, {width * count, height}}});
      tile += count;
    }
    if (!regions.empty()) {
      if (!draws_) return FailureEDRAM4("canonical stencil clear needs attachment commands", drawn);
      draws_->FinishPass();
      if (!Record()) return false;
      for (const auto& region : regions) {
        Image& canonical = *region.owner;
        Prepare(canonical);
        if (!canonical.prepared || !RestoreContent(canonical)) return false;
        ForgetClear(canonical);
        BarrierAroundClearEDRAM4();
        canonical.edram4_bits_stencil |= uint8_t(proof.stencil_reference);
        StencilRealEDRAM4(canonical, region.local, region.count);
        if (!draws_->ClearStencilInPass(commands_work_, canonical,
                                           proof.stencil_reference, region.area))
          return FailureEDRAM4("canonical stencil-only attachment clear failed", drawn, &canonical);
        BarrierAroundClearEDRAM4();
        const uint32_t physical = TraceTileEDRAM4();
        const uint32_t local = (physical - drawn.edram_base) & 2047u;
        if (physical != UINT32_MAX && local >= region.first &&
            local - region.first < region.count && TraceEventEDRAM4(physical))
          REXLOG_INFO("[native] EDRAM TILE TRACE stencil-only-preserve frame={} draw={} physical={} "
                      "drawn=[{}] canonical=[{}] stencil={} area={},{}+{}x{}",
                      trace_frame_, draws_->Drawn(), physical,
                      TraceImageEDRAM4(&drawn, local),
                      TraceImageEDRAM4(&canonical, region.local + local - region.first),
                      proof.stencil_reference, region.area.offset.x, region.area.offset.y,
                      region.area.extent.width, region.area.extent.height);
      }
    }
    StencilRealEDRAM4(drawn, 0, limit);
    for (uint32_t tile = 0; tile < limit; ++tile) {
      auto& owner = owners_tiles_edram4_[(drawn.edram_base + tile) & 2047u];
      if (!owner.image) { owner = {&drawn, uint16_t(tile)}; ++edram4_epoch_; }
      owner.version = ++edram4_version_;
    }
    if (++edram4_stencil_preserves_ <= 16)
      REXLOG_INFO("[native] canonical stencil-only clear preserved depth: draw={} base={:03X} "
                  "tiles={} canonical row regions={} reference={}",
                  draws_ ? draws_->Drawn() : 0, drawn.edram_base, limit,
                  regions.size(), proof.stencil_reference);
    return true;
  }

  static std::string DescribeEDRAM4(const Image* im) {
    if (!im) return "nobody";
    return fmt::format("{}{:03X}/f{}:{}x{}:mx{}my{}g{}{}", im->edram_depth ? "D" : "C", im->edram_base,
                       im->edram_format, im->width, im->height, im->edram_msaa_x, im->edram_msaa_y,
                       im->raster_grid_x, im->depth_float24_half ? "h" : "");
  }
  std::map<std::string, uint32_t> trace_transfers_;
  uint32_t trace_transfer_tiles_ = 0;

  struct SplitTileEDRAM4 {
    Image* rest = nullptr;
    uint16_t rest_local = 0;
    uint32_t rest_version = 0;
    VkRect2D part{};
    bool stencil = false;
  };
  std::array<SplitTileEDRAM4, xenos::kEdramTileCount> edram4_splits_{};
  std::vector<uint16_t> edram4_split_list_;
  uint64_t edram4_split_serial_ = 1;
  struct SplitPendingEDRAM4 {
    uint32_t physical;
    Image* target;
    SplitTileEDRAM4 split;
  };
  std::vector<SplitPendingEDRAM4> edram4_split_pending_;
  struct SplitMemoEDRAM4 {
    const Image* image = nullptr;
    VkRect2D area{};
    uint32_t tiles = 0, start = 0;
    uint64_t serial = 0;
  };
  std::array<SplitMemoEDRAM4, 8> edram4_split_memo_{};
  std::unordered_map<uint32_t, Image> edram4_split_scratch_;
  bool edram4_split_failed_ = false;
  uint64_t edram4_splits_made_ = 0, edram4_splits_dropped_ = 0, edram4_splits_healed_ = 0, edram4_splits_kept_ = 0,
           edram4_splits_left_to_draw_ = 0, edram4_splits_own_stencil_ = 0, edram4_splits_poisoned_ = 0;
  uint32_t edram4_split_heals_logged_ = 0;
  std::map<std::string, uint64_t> edram4_split_heal_reasons_;
  std::array<uint8_t, xenos::kEdramTileCount> edram4_split_needed_{}, edram4_split_skip_{};
  std::optional<VkRect2D> edram4_import_clip_;
  uint64_t edram4_split_heals_by_import_ = 0;
  uint64_t edram4_splits_not_taken_ = 0;

  static bool SplitKeyEDRAM4() {
    static const bool on =
        banjo::EnhancementActive(banjo::EnhancementGroup::kNonCpu, REXCVAR_GET(banjo_gpu_edram4_split_tiles));
    return on && me::native::AbOn(18);
  }
  static VkRect2D TileRectEDRAM4(const Image& image, uint32_t local) {
    const uint32_t pitch = std::max(PitchTilesEDRAM(image), 1u);
    const uint32_t tw = 80u >> (uint32_t(image.edram_64bpp) + image.edram_msaa_x), th = 16u >> image.edram_msaa_y;
    return {{int32_t((local % pitch) * tw), int32_t((local / pitch) * th)}, {tw, th}};
  }
  static VkRect2D RestRectEDRAM4(const VkRect2D& tile, const VkRect2D& part) {
    const int32_t tx0 = tile.offset.x, ty0 = tile.offset.y;
    const int32_t tx1 = tx0 + int32_t(tile.extent.width), ty1 = ty0 + int32_t(tile.extent.height);
    const int32_t px0 = part.offset.x, py0 = part.offset.y;
    const int32_t px1 = px0 + int32_t(part.extent.width), py1 = py0 + int32_t(part.extent.height);
    const auto rect = [](int32_t x0, int32_t y0, int32_t x1, int32_t y1) {
      return x1 > x0 && y1 > y0 ? VkRect2D{{x0, y0}, {uint32_t(x1 - x0), uint32_t(y1 - y0)}} : VkRect2D{};
    };
    if (py0 == ty0 && py1 == ty1) {
      if (px0 == tx0) return rect(px1, ty0, tx1, ty1);
      if (px1 == tx1) return rect(tx0, ty0, px0, ty1);
    } else if (px0 == tx0 && px1 == tx1) {
      if (py0 == ty0) return rect(tx0, py1, tx1, ty1);
      if (py1 == ty1) return rect(tx0, ty0, tx1, py0);
    }
    return {};
  }
  static VkRect2D IntersectRectEDRAM4(const VkRect2D& a, const VkRect2D& b) {
    const int64_t x0 = std::max<int64_t>(a.offset.x, b.offset.x), y0 = std::max<int64_t>(a.offset.y, b.offset.y);
    const int64_t x1 = std::min<int64_t>(int64_t(a.offset.x) + a.extent.width, int64_t(b.offset.x) + b.extent.width);
    const int64_t y1 = std::min<int64_t>(int64_t(a.offset.y) + a.extent.height, int64_t(b.offset.y) + b.extent.height);
    if (x1 <= x0 || y1 <= y0) return {};
    return {{int32_t(x0), int32_t(y0)}, {uint32_t(x1 - x0), uint32_t(y1 - y0)}};
  }
  void EraseSplitEDRAM4(uint32_t physical) {
    if (!edram4_splits_[physical].rest) return;
    edram4_splits_[physical] = {};
    const auto it = std::find(edram4_split_list_.begin(), edram4_split_list_.end(), uint16_t(physical));
    if (it != edram4_split_list_.end()) edram4_split_list_.erase(it);
    ++edram4_split_serial_;
    ++edram4_epoch_;
  }
  void DropSplitEDRAM4(uint32_t physical) {
    if (!edram4_splits_[physical].rest) return;
    EraseSplitEDRAM4(physical);
    ++edram4_splits_dropped_;
    edram4_split_needed_[physical] = 0;
  }
  bool IsCreditorEDRAM4(const Image* image) const {
    for (const uint16_t physical : edram4_split_list_)
      if (edram4_splits_[physical].rest == image) return true;
    return false;
  }
  Image* SplitScratchEDRAM4(const Image& like) {
    auto it = edram4_split_scratch_.find(uint32_t(like.format));
    if (it == edram4_split_scratch_.end()) {
      Image image;
      const VkImageUsageFlags usage =
          (like.edram_depth ? VkImageUsageFlags(VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT)
                            : VkImageUsageFlags(VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT)) |
          VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
      if (!Create(image, 80, 16 * kSplitScratchTiles, usage, like.format)) return nullptr;
      image.edram_depth = like.edram_depth;
      it = edram4_split_scratch_.emplace(uint32_t(like.format), image).first;
    }
    Prepare(it->second);
    return it->second.prepared ? &it->second : nullptr;
  }
  int SplitTargetEDRAM4(const Image& target) const {
    if (!edram4_submission_ || !edram4_submission_->registers || !copy_image_ ||
        REXCVAR_GET(masseffect_native_resolver_no_copy))
      return 0;
    if (target.raster_grid_x || target.guest_width || target.guest_height ||
        (!target.accepts_target_of_copy && !target.edram_depth) ||
        !me::native::IsSingleSample(uint32_t(target.sample_count)))
      return 0;
    if (!target.edram_depth) return 1;
    if (!REXCVAR_GET(masseffect_native_edram4_stencil_lazy)) return 0;
    if (!(edram4_submission_->registers[gr::XE_GPU_REG_RB_DEPTHCONTROL] & 1)) return 1;
    const SubmissionDraw& q = *edram4_submission_;
    return edram4_slot_ == 0 && q.edram_stencil_replace_rect && q.edram_overwrite_rect &&
           *q.edram_stencil_replace_rect == *q.edram_overwrite_rect ? 2 : 0;
  }
  bool SplitStencilWholeEDRAM4(uint32_t physical) const {
    const Image* const owner = owners_tiles_edram4_[physical].image;
    return owner && owner->edram_depth && !edram4_splits_[physical].stencil;
  }
  bool SplitCandidateEDRAM4(Image& target, uint32_t tile, const VkRect2D& area, const VkRect2D& cutout,
                            const OwnerTileEDRAM& owner, bool own_stencil) {
    const uint32_t physical = (target.edram_base + tile) & 2047u;
    if (edram4_splits_[physical].rest || !owner.image) return false;
    if (edram4_split_skip_[physical]) {
      --edram4_split_skip_[physical];
      ++edram4_splits_not_taken_;
      return false;
    }
    Image& source = *owner.image;
    if (!me::native::IsSingleSample(uint32_t(source.sample_count)) || source.guest_width || source.guest_height ||
        source.invalid_content)
      return false;
    const uint32_t sw = 80u >> (uint32_t(source.edram_64bpp) + source.edram_msaa_x), sh = 16u >> source.edram_msaa_y;
    const uint32_t sp = PitchTilesEDRAM(source);
    if (!sp || source.width % sw || (uint32_t(owner.tile_local) / sp) * sh + sh > source.height) return false;
    if (target.edram_depth && !(source.edram_depth || (!source.edram_64bpp && (source.edram_format == 0 ||
                                                                                 source.edram_format == 2 ||
                                                                                 source.edram_format == 3))))
      return false;
    const VkRect2D rect = TileRectEDRAM4(target, tile);
    if (uint32_t(rect.offset.x) + rect.extent.width > target.width ||
        uint32_t(rect.offset.y) + rect.extent.height > target.height)
      return false;
    const VkRect2D part = IntersectRectEDRAM4(cutout, rect);
    if (!part.extent.width || !ContainsRect(part, IntersectRectEDRAM4(area, rect))) return false;
    if (!target.accepts_target_of_copy && !RestRectEDRAM4(rect, part).extent.width) return false;
    edram4_split_pending_.push_back({physical, &target, {&source, owner.tile_local, owner.version, part, own_stencil}});
    if (own_stencil) ++edram4_splits_own_stencil_;
    return true;
  }
  struct SplitHealEDRAM4 { uint16_t physical; const char* why; };
  static constexpr uint32_t kSplitScratchTiles = 64;
  static constexpr const char* kSplitHealDiagnostic = "diagnostic: healed at once";
  bool HealSplitEDRAM4(uint32_t physical, const char* why) {
    const SplitHealEDRAM4 one{uint16_t(physical), why};
    return HealSplitsEDRAM4(&one, 1);
  }
  bool HealSplitsEDRAM4(const SplitHealEDRAM4* list, size_t count) {
    struct Item {
      uint32_t physical;
      SplitTileEDRAM4 s;
      OwnerTileEDRAM owner;
      VkRect2D tile;
      bool stencil_too, done;
    };
    std::vector<Item> items;
    items.reserve(count);
    for (size_t i = 0; i < count; ++i) {
      const uint32_t physical = list[i].physical;
      const SplitTileEDRAM4 s = edram4_splits_[physical];
      if (!s.rest) continue;
      const OwnerTileEDRAM owner = owners_tiles_edram4_[physical];
      EraseSplitEDRAM4(physical);
      ++edram4_splits_healed_;
      ++edram4_split_heal_reasons_[list[i].why];
      if (list[i].why != kSplitHealDiagnostic) {
        uint8_t& needed = edram4_split_needed_[physical];
        if (needed < 255) ++needed;
        if (needed >= 4) edram4_split_skip_[physical] = 15;
      }
      if (!owner.image) continue;
      if (edram4_split_heals_logged_ < 24) {
        ++edram4_split_heals_logged_;
        REXLOG_INFO("[native] EDRAM mode4 split tile healed ({}): physical {} of {} (its part {},{}+{}x{}), rest from "
                    "{} tile {}, draw {}", list[i].why, physical, DescribeEDRAM4(owner.image), s.part.offset.x,
                    s.part.offset.y, s.part.extent.width, s.part.extent.height, DescribeEDRAM4(s.rest), s.rest_local,
                    draws_ ? draws_->Drawn() : 0);
      }
      items.push_back({physical, s, owner, {}, false, false});
    }
    if (items.empty()) return true;
    if (!Record()) return false;
    std::vector<VkRect2D> cuts;
    cuts.swap(edram4_cuts_extra_);
    const auto replacement = edram4_stencil_replacement_;
    edram4_stencil_replacement_.reset();
    const SubmissionDraw* const submission = edram4_submission_;
    edram4_submission_ = nullptr;
    std::vector<SplitPendingEDRAM4> pending;
    pending.swap(edram4_split_pending_);
    bool ok = true;
    const char* failure = nullptr;
    Image* failed_owner = nullptr;
    Image* failed_rest = nullptr;
    for (size_t first = 0; first < items.size() && ok; ++first) {
      if (items[first].done) continue;
      Image* const x = items[first].owner.image;
      std::vector<Item*> group;
      for (size_t i = first; i < items.size() && group.size() < kSplitScratchTiles; ++i)
        if (!items[i].done && items[i].owner.image == x) {
          items[i].done = true;
          group.push_back(&items[i]);
        }
      failed_owner = x;
      failed_rest = group[0]->s.rest;
      Prepare(*x);
      if (!x->prepared || !RestoreContent(*x)) { ok = false; failure = "split tile: its owner is not available"; break; }
      if (!x->accepts_target_of_copy) {
        for (size_t i = first; i < items.size(); ++i)
          if (!items[i].done && items[i].owner.image == x) {
            items[i].done = true;
            group.push_back(&items[i]);
          }
        if (draws_) draws_->FinishPass();
        ForgetClear(*x);
        for (Item* it : group) {
          if (!ok) break;
          it->tile = TileRectEDRAM4(*x, it->owner.tile_local);
          const VkRect2D rest = RestRectEDRAM4(it->tile, it->s.part);
          failed_rest = it->s.rest;
          if (!rest.extent.width) { ok = false; failure = "split tile: a rest of more than one rectangle"; break; }
          if (x->edram4_usa_stencil && StencilDeferredEDRAM4(*x, it->owner.tile_local, 1) &&
              !FetchStencilDeferredEDRAM4(*x, it->owner.tile_local, 1)) {
            ok = false;
            failure = "split tile: its stencil could not be fetched";
            break;
          }
          owners_tiles_edram4_[it->physical] = {it->s.rest, it->s.rest_local, it->s.rest_version};
          ++edram4_epoch_;
          edram4_import_clip_ = rest;
          ok = SynchronizeEDRAM4(*x, it->tile, it->owner.tile_local + 1, false, it->owner.tile_local);
          edram4_import_clip_.reset();
          owners_tiles_edram4_[it->physical] = {x, it->owner.tile_local, ++edram4_version_};
          ++edram4_epoch_;
          if (const auto v = edram4_views_.find(x); v != edram4_views_.end()) v->second[it->physical & 2047u] = 0;
          ++edram4_split_heals_by_import_;
          if (!ok) failure = "split tile: the import of its rest failed";
        }
        if (draws_) draws_->FinishPass();
        continue;
      }
      Image* const scratch = SplitScratchEDRAM4(*x);
      if (!scratch || !copy_image_) { ok = false; failure = "split tile: no scratch image"; break; }
      std::vector<VkImageCopy> out, in;
      for (size_t k = 0; k < group.size(); ++k) {
        Item& it = *group[k];
        it.tile = TileRectEDRAM4(*x, it.owner.tile_local);
        it.stencil_too = x->edram_depth && !StencilDeferredEDRAM4(*x, it.owner.tile_local, 1);
        const auto add = [&](VkImageAspectFlags aspect) {
          VkImageCopy c{};
          c.srcSubresource = c.dstSubresource = {aspect, 0, 0, 1};
          c.srcOffset = {it.s.part.offset.x, it.s.part.offset.y, 0};
          c.dstOffset = {it.s.part.offset.x - it.tile.offset.x,
                         it.s.part.offset.y - it.tile.offset.y + int32_t(16 * k), 0};
          c.extent = {it.s.part.extent.width, it.s.part.extent.height, 1};
          out.push_back(c);
          std::swap(c.srcOffset, c.dstOffset);
          in.push_back(c);
        };
        if (!x->edram_depth) {
          add(VK_IMAGE_ASPECT_COLOR_BIT);
        } else {
          add(VK_IMAGE_ASPECT_DEPTH_BIT);
          if (it.stencil_too) add(VK_IMAGE_ASPECT_STENCIL_BIT);
        }
      }
      if (draws_) draws_->FinishPass();
      ForgetClear(*x);
      RecordCopyTilesEDRAM4(*x, *scratch, out);
      for (const Item* it : group)
        owners_tiles_edram4_[it->physical] = {it->s.rest, it->s.rest_local, it->s.rest_version};
      ++edram4_epoch_;
      for (const Item* it : group) {
        if (!ok) break;
        failed_rest = it->s.rest;
        ok = SynchronizeEDRAM4(*x, it->tile, it->owner.tile_local + 1, false, it->owner.tile_local);
        if (ok && it->stencil_too) ok = FetchStencilDeferredEDRAM4(*x, it->owner.tile_local, 1);
      }
      if (draws_) draws_->FinishPass();
      if (ok) RecordCopyTilesEDRAM4(*scratch, *x, in);
      const auto versions = edram4_views_.find(x);
      for (const Item* it : group) {
        owners_tiles_edram4_[it->physical] = {x, it->owner.tile_local, ++edram4_version_};
        if (versions != edram4_views_.end()) versions->second[it->physical & 2047u] = 0;
      }
      ++edram4_epoch_;
      if (!ok) failure = "split tile: the transfer of its rest failed";
    }
    edram4_cuts_extra_.swap(cuts);
    edram4_stencil_replacement_ = replacement;
    edram4_submission_ = submission;
    edram4_split_pending_.swap(pending);
    if (!ok) {
      edram4_split_failed_ = true;
      return failed_owner ? FailureEDRAM4(failure, *failed_owner, failed_rest) : false;
    }
    return true;
  }
  bool SplitsBeforeSyncEDRAM4(Image& target, const VkRect2D& area, uint32_t tiles, bool clear_overwrite,
                              uint32_t start, const VkRect2D* clear_cutout) {
    SplitMemoEDRAM4& memo =
        edram4_split_memo_[edram4_reason_ == 0 ? std::min<uint32_t>(edram4_slot_, 4) : 5 + std::min<uint32_t>(edram4_reason_, 2)];
    if (!clear_overwrite && memo.image == &target && memo.serial == edram4_split_serial_ && memo.tiles == tiles &&
        memo.start == start && SameRect(memo.area, area))
      return true;
    std::vector<SplitHealEDRAM4> heals;
    for (const uint16_t physical : edram4_split_list_) {
      const uint32_t local = (uint32_t(physical) - target.edram_base) & 2047u;
      if (local < start || local >= tiles) continue;
      bool overwritten = false;
      if (!TileUsedEDRAM4(target, local, area, &overwritten)) continue;
      if (clear_cutout) {
        overwritten = false;
        TileUsedEDRAM4(target, local, *clear_cutout, &overwritten);
        for (size_t c = 0; !overwritten && clear_overwrite && c < edram4_cuts_extra_.size(); ++c)
          TileUsedEDRAM4(target, local, edram4_cuts_extra_[c], &overwritten);
      }
      overwritten = overwritten && clear_overwrite;
      const auto owner = owners_tiles_edram4_[physical];
      const bool own = owner.image == &target;
      if (overwritten && edram4_reason_ <= 1) {
        const bool full_word = edram4_reason_ == 1 || !target.edram_depth ||
            (edram4_stencil_replacement_ &&
             ContainsRect(*edram4_stencil_replacement_, TileRectEDRAM4(target, local)));
        if (full_word || SplitStencilWholeEDRAM4(physical)) {
          if (own && edram4_reason_ == 0) edram4_split_pending_.push_back({physical, &target, {}});
          continue;
        }
        heals.push_back({physical, "overwritten whole, its stencil kept"});
        continue;
      }
      if (own && !overwritten &&
          ContainsRect(edram4_splits_[physical].part, IntersectRectEDRAM4(area, TileRectEDRAM4(target, local)))) {
        ++edram4_splits_kept_;
        continue;
      }
      heals.push_back({physical, clear_overwrite ? "overwritten in part" : own ? "its owner drew outside its part"
                                                                               : "read by another view"});
    }
    if (!heals.empty() && !HealSplitsEDRAM4(heals.data(), heals.size())) return false;
    if (heals.empty() && !clear_overwrite) memo = {&target, area, tiles, start, edram4_split_serial_};
    return true;
  }
  bool HealSplitsInRangeEDRAM4(const Image& view, uint32_t first, uint32_t count, const char* why) {
    if (edram4_split_list_.empty()) return true;
    std::vector<SplitHealEDRAM4> heals;
    for (const uint16_t physical : edram4_split_list_)
      if (((uint32_t(physical) - view.edram_base - first) & 2047u) < count) heals.push_back({physical, why});
    return heals.empty() || HealSplitsEDRAM4(heals.data(), heals.size());
  }
  void SplitOwnerChangeEDRAM4(Image& image, uint32_t physical) {
    DropSplitEDRAM4(physical);
    for (const SplitPendingEDRAM4& q : edram4_split_pending_) {
      if (!q.split.rest || q.physical != physical || q.target != &image) continue;
      edram4_splits_[physical] = q.split;
      edram4_split_list_.push_back(uint16_t(physical));
      ++edram4_split_serial_;
      ++edram4_splits_made_;
      break;
    }
  }
  void PaddingPoisonEDRAM4(const SubmissionDraw& p) {
    if (!draws_) return;
    draws_->FinishPass();
    if (!Record()) return;
    for (uint32_t slot = 0; slot < 2; ++slot) {
      Image* const x = edram4_draw_images_[slot];
      if (!x || !(p.edram_overwrite_slots & (1u << slot))) continue;
      ForgetClear(*x);
      BarrierAroundClearEDRAM4();
      for (uint32_t k = 0; k < p.banjo_padding_count && k < p.banjo_padding_rects.size(); ++k) {
        const auto& q = p.banjo_padding_rects[k];
        if (q[2] <= q[0] || q[3] <= q[1]) continue;
        const VkRect2D r = RasterArea(*x, VkRect2D{{q[0], q[1]}, {uint32_t(q[2] - q[0]), uint32_t(q[3] - q[1])}});
        if (!r.extent.width || !r.extent.height) continue;
        if (x->edram_depth) {
          draws_->ClearOnlyDepthInPass(commands_work_, *x, 0.37f, r);
        } else {
          VkClearColorValue loud{};
          loud.float32[0] = loud.float32[2] = loud.float32[3] = 1.0f;
          draws_->ClearColorInPass(commands_work_, *x, loud, r);
        }
      }
      BarrierAroundClearEDRAM4();
    }
  }

  void SplitsAfterPublishEDRAM4() {
    const int diag = REXCVAR_GET(banjo_diag_split_tiles);
    if (diag == 1) {
      const std::vector<SplitPendingEDRAM4> made = edram4_split_pending_;
      for (const SplitPendingEDRAM4& q : made)
        if (q.split.rest && edram4_splits_[q.physical].rest) HealSplitEDRAM4(q.physical, kSplitHealDiagnostic);
    } else if (diag == 2 && draws_) {
      draws_->FinishPass();
      if (!Record()) return;
      for (const SplitPendingEDRAM4& q : edram4_split_pending_) {
        if (!q.split.rest || !edram4_splits_[q.physical].rest) continue;
        const OwnerTileEDRAM owner = owners_tiles_edram4_[q.physical];
        Image* const x = owner.image;
        if (!x || x != q.target) continue;
        const VkRect2D tile = TileRectEDRAM4(*x, owner.tile_local);
        const VkRect2D& part = edram4_splits_[q.physical].part;
        const int32_t tx0 = tile.offset.x, ty0 = tile.offset.y;
        const int32_t tx1 = tx0 + int32_t(tile.extent.width), ty1 = ty0 + int32_t(tile.extent.height);
        const int32_t px0 = part.offset.x, py0 = part.offset.y;
        const int32_t px1 = px0 + int32_t(part.extent.width), py1 = py0 + int32_t(part.extent.height);
        const VkRect2D rest[4] = {{{tx0, ty0}, {uint32_t(tx1 - tx0), uint32_t(py0 - ty0)}},
                                  {{tx0, py1}, {uint32_t(tx1 - tx0), uint32_t(ty1 - py1)}},
                                  {{tx0, py0}, {uint32_t(px0 - tx0), uint32_t(py1 - py0)}},
                                  {{px1, py0}, {uint32_t(tx1 - px1), uint32_t(py1 - py0)}}};
        ForgetClear(*x);
        BarrierAroundClearEDRAM4();
        for (const VkRect2D& r : rest) {
          if (!r.extent.width || !r.extent.height) continue;
          if (x->edram_depth) {
            draws_->ClearOnlyDepthInPass(commands_work_, *x, 0.37f, r);
          } else {
            VkClearColorValue loud{};
            loud.float32[0] = loud.float32[2] = loud.float32[3] = 1.0f;
            draws_->ClearColorInPass(commands_work_, *x, loud, r);
          }
          ++edram4_splits_poisoned_;
        }
        BarrierAroundClearEDRAM4();
      }
    }
  }

  bool SynchronizeEDRAM4(Image& target, const VkRect2D& area, uint32_t limit = 2048,
                         bool clear_overwrite = false, uint32_t start = 0,
                         const VkRect2D* clear_cutout = nullptr) {
    if (target.guest_width || target.guest_height)
      return FailureEDRAM4("scaled depth has no bit-preserving physical view", target);
    if (!me::native::IsSingleSample(uint32_t(target.sample_count)) &&
        !IsDepthNative2xEDRAM4(target))
      return FailureEDRAM4("unsupported hardware multisample physical destination", target);
    Prepare(target);
    if (!target.prepared) return FailureEDRAM4("destination was not prepared", target);
    if (!RestoreContent(target)) return false;
    const uint32_t rows = (target.height + (16u >> target.edram_msaa_y) - 1) /
                           (16u >> target.edram_msaa_y);
    const uint32_t tiles = std::min({PitchTilesEDRAM(target) * rows, limit, 2048u});
    const uint32_t trace_physical = TraceTileEDRAM4();
    const uint32_t trace_local = (trace_physical - target.edram_base) & 2047u;
    if (trace_physical != UINT32_MAX && trace_local >= start && trace_local < tiles &&
        owners_tiles_edram4_[trace_physical].image != &target &&
        TileUsedEDRAM4(target, trace_local, area) && TraceEventEDRAM4(trace_physical)) {
      const auto owner = owners_tiles_edram4_[trace_physical];
      bool entire = false;
      TileUsedEDRAM4(target, trace_local, clear_cutout ? *clear_cutout : area, &entire);
      if (owner.image != &target)
        REXLOG_INFO("[native] EDRAM TILE TRACE sync-bind frame={} draw={} physical={} "
                  "target=[{}] owner=[{}] same={} clear_overwrite={} entire={} "
                  "area={},{}+{}x{} range={}:{}",
                  trace_frame_, draws_ ? draws_->Drawn() : 0,
                  trace_physical, TraceImageEDRAM4(&target, trace_local),
                  TraceImageEDRAM4(owner.image, owner.tile_local), owner.image == &target,
                  clear_overwrite, entire, area.offset.x, area.offset.y,
                  area.extent.width, area.extent.height, start, tiles);
    }
    if (!edram4_split_list_.empty()) [[unlikely]] {
      if (!SplitsBeforeSyncEDRAM4(target, area, tiles, clear_overwrite, start, clear_cutout)) return false;
    }
    if (REXCVAR_GET(masseffect_native_edram4_fast) && target.edram4_epoch == edram4_epoch_ &&
        ContainsRect(target.edram4_own, area)) {
      ++edram4_sync_fast_;
      return true;
    }
    const int split_candidates = clear_overwrite && clear_cutout && edram4_reason_ == 0 && edram4_cuts_extra_.empty() &&
        !edram4_split_failed_ && SplitKeyEDRAM4() ? SplitTargetEDRAM4(target) : 0;
    RangeTiles4 range;
    const bool has_range = RangeTilesEDRAM4(target, area, range);
    ++edram4_sync_calls_;
    if (has_range) edram4_sync_visited_ += uint64_t(range.tx1 - range.tx0) * (range.ty1 - range.ty0);
    const bool cache_sync = REXCVAR_GET(masseffect_native_edram4_cache_sync);
    const std::vector<uint32_t>* versions_target = nullptr;
    const auto synchronized = [&](uint32_t physical, uint32_t version) {
      if (!version || !cache_sync) return false;
      if (!versions_target) {
        const auto it = edram4_views_.find(&target);
        if (it == edram4_views_.end()) return false;
        versions_target = &it->second;
      }
      return (*versions_target)[physical & 2047u] == version;
    };
    std::vector<SpanEDRAM4> spans;
    const bool complete_width = has_range && range.tx0 == 0 && range.tx1 == range.pitch;
    const uint32_t ty_end = complete_width ? range.ty0 + 1 : range.ty1;
    for (uint32_t ty = has_range ? range.ty0 : 0; has_range && ty < ty_end && ty * range.pitch < tiles; ++ty) {
    const uint32_t row_end = std::min(complete_width ? range.ty1 * range.pitch : ty * range.pitch + range.tx1,
                                       tiles);
    for (uint32_t tile = std::max(ty * range.pitch + range.tx0, start); tile < row_end;) {
      const auto owner_state = owners_tiles_edram4_[(target.edram_base + tile) & 2047u];
      if (!owner_state.image || owner_state.image == &target) { ++tile; continue; }
      bool whole = false;
      if (!TileUsedEDRAM4(target, tile, area, &whole)) { ++tile; continue; }
      if (clear_cutout) {
        whole = false;
        TileUsedEDRAM4(target, tile, *clear_cutout, &whole);
        for (size_t c = 0; !whole && clear_overwrite && c < edram4_cuts_extra_.size(); ++c)
          TileUsedEDRAM4(target, tile, edram4_cuts_extra_[c], &whole);
      }
      if (clear_overwrite && whole) {
        ++tile;
        continue;
      }
      if (synchronized(target.edram_base + tile, owner_state.version)) {
        ++edram4_sync_skipped_;
        ++tile;
        continue;
      }
      if (split_candidates &&
          SplitCandidateEDRAM4(target, tile, area, *clear_cutout, owner_state, split_candidates == 2)) {
        ++tile;
        continue;
      }
      Image& source = *owner_state.image;
      const bool native_msaa_import = IsDepthNative2xEDRAM4(source) &&
          (IsDepthNative2xEDRAM4(target) || IsDepthNative1xEDRAM4(target));
      if ((!me::native::IsSingleSample(uint32_t(source.sample_count)) ||
           !me::native::IsSingleSample(uint32_t(target.sample_count))) && !native_msaa_import)
        return FailureEDRAM4("mixed hardware samples / color multisample physical alias unsupported",
                           target, &source);
      if (source.guest_width || source.guest_height)
        return FailureEDRAM4("scaled source has no physical transfer", target, &source);
      const uint32_t source_tile_width = 80u >>
          (uint32_t(source.edram_64bpp) + source.edram_msaa_x);
      if (source.width % source_tile_width)
        return FailureEDRAM4("source lacks tile-rounded physical padding", target, &source);
      Prepare(source);
      if (!source.prepared) return FailureEDRAM4("source was not prepared", target, &source);
      uint32_t count = 1;
      while (tile + count < row_end) {
        bool whole_next = false;
        const auto next = owners_tiles_edram4_[(target.edram_base + tile + count) & 2047u];
        const bool used = TileUsedEDRAM4(target, tile + count, area, &whole_next);
        if (clear_cutout) {
          whole_next = false;
          TileUsedEDRAM4(target, tile + count, *clear_cutout, &whole_next);
          for (size_t c = 0; !whole_next && clear_overwrite && c < edram4_cuts_extra_.size(); ++c)
            TileUsedEDRAM4(target, tile + count, edram4_cuts_extra_[c], &whole_next);
        }
        if (!used ||
            (clear_overwrite && whole_next) || next.image != &source ||
            next.tile_local != owner_state.tile_local + count ||
            synchronized(target.edram_base + tile + count, next.version)) break;
        ++count;
      }
      const uint32_t source_tile_height = 16u >> source.edram_msaa_y;
      if ((uint32_t(owner_state.tile_local) + count - 1) / PitchTilesEDRAM(source) *
              source_tile_height + source_tile_height > source.height)
        return FailureEDRAM4("source tile range exceeds available physical rows", target, &source);
      if (draws_) draws_->FinishPass();
      ForgetClear(target);
      if (trace_physical != UINT32_MAX && trace_local >= tile &&
          trace_local - tile < count && TraceEventEDRAM4(trace_physical)) {
        const uint32_t source_local = owner_state.tile_local + trace_local - tile;
        const uint32_t dest_width = 80u >> (uint32_t(target.edram_64bpp) + target.edram_msaa_x);
        const uint32_t dest_height = 16u >> target.edram_msaa_y;
        REXLOG_INFO("[native] EDRAM TILE TRACE import-attempt frame={} draw={} physical={} "
                    "source=[{}] target=[{}] groupedSource={} groupedDest={} count={} "
                    "sourceTileOrigin={},{} targetTileOrigin={},{} sourceTileExtent={}x{} "
                    "targetTileExtent={}x{} physicalSampleToHostShiftSrc={},{} dst={},{}",
                    trace_frame_, draws_ ? draws_->Drawn() : 0,
                    trace_physical, TraceImageEDRAM4(&source, source_local),
                    TraceImageEDRAM4(&target, trace_local), owner_state.tile_local, tile, count,
                    (source_local % PitchTilesEDRAM(source)) * source_tile_width,
                    (source_local / PitchTilesEDRAM(source)) * source_tile_height,
                    (trace_local % PitchTilesEDRAM(target)) * dest_width,
                    (trace_local / PitchTilesEDRAM(target)) * dest_height,
                    source_tile_width, source_tile_height, dest_width, dest_height,
                    source.edram_msaa_x, source.edram_msaa_y,
                    target.edram_msaa_x, target.edram_msaa_y);
      }
      {
        uint32_t class_value = 4;
        if (target.edram_depth && source.edram_depth)
          class_value = (source.edram_msaa_x != target.edram_msaa_x ||
                   source.raster_grid_x != target.raster_grid_x) ? 0 : 1;
        else if (target.edram_depth) class_value = 2;
        else if (source.edram_depth) class_value = 3;
        const uint32_t reason = std::min<uint32_t>(edram4_reason_, 3);
        ++edram4_transfer_ops_[reason][class_value];
        edram4_transfer_tiles_[reason][class_value] += count;
        if (count + 8 >= tiles) ++edram4_transfer_full_[class_value];
        if (edram4_reason_ == 0 && count >= 64 && edram4_traces_ < 60) {
          ++edram4_traces_;
          REXLOG_INFO("[native] EDRAM mode4 transfer trace {}: {} tiles {:03X} {}x{} my{} -> {}x{} my{} by {}",
                      edram4_traces_, count, target.edram_base, source.width, source.height, source.edram_msaa_y,
                      target.width, target.height, target.edram_msaa_y, edram4_draw_desc_.Format());
        }
        const auto describe = [](const Image& im) {
          return fmt::format("{}{:03X}/f{}:{}x{}:mx{}my{}g{}{}", im.edram_depth ? "D" : "C", im.edram_base,
                             im.edram_format, im.width, im.height, im.edram_msaa_x, im.edram_msaa_y,
                             im.raster_grid_x, im.depth_float24_half ? "h" : "");
        };
        auto& par = edram4_transfer_pairs_[describe(source) + "->" + describe(target)];
        if (!par.ops) par.example = edram4_reason_ == 0 ? DescribeDrawEDRAM4() : "-";
        if (edram4_reason_ == 0 && edram4_submission_ && edram4_submission_->registers) {
          const auto& q = *edram4_submission_;
          const bool ow = q.edram_overwrite_rect && (q.edram_overwrite_slots & (1u << edram4_slot_));
          auto& d = par.draws[fmt::format("VS{}/PS{}/p{}/m{}/dc{:X}/ow{}", q.vs ? int(q.vs->number) : -1,
                                            q.ps ? int(q.ps->number) : -1,
                                            q.registers[gr::XE_GPU_REG_VGT_DRAW_INITIATOR] & 63,
                                            q.registers[gr::XE_GPU_REG_RB_MODECONTROL] & 7,
                                            q.registers[gr::XE_GPU_REG_RB_DEPTHCONTROL],
                                            ow ? fmt::format("{},{}-{},{}", (*q.edram_overwrite_rect)[0],
                                                             (*q.edram_overwrite_rect)[1],
                                                             (*q.edram_overwrite_rect)[2],
                                                             (*q.edram_overwrite_rect)[3])
                                               : std::string("-"))];
          ++d.first;
          d.second += count;
        }
        ++par.ops;
        par.tiles += count;
      }
      spans.push_back({&source, owner_state.tile_local, tile, count, native_msaa_import});
      if (::g_banjo_trace_edram) [[unlikely]] {
        ++trace_transfers_[fmt::format("{} -> {}", DescribeEDRAM4(&source), DescribeEDRAM4(&target))];
        trace_transfer_tiles_ += count;
      }
      {
        const RedirectedStamp& stamp = edram4_stamps_[(target.edram_base + tile) & 2047u];
        if (stamp.site && stamp.version == owner_state.version) {
          Consumer& c = edram4_consumer_[stamp.site];
          c = c.view == &target ? Consumer{&target, std::min(c.confidence + 1, 8u)} : Consumer{&target, 1};
        }
      }
      tile += count;
    }
    }
    if (::g_banjo_trace_edram && !trace_transfers_.empty()) [[unlikely]] {
      std::string list;
      for (const auto& [k, v] : trace_transfers_) list += fmt::format(" [{}: {} runs]", k, v);
      static const char* const kReasons[] = {"draw", "clear", "bind", "resolve"};
      REXLOG_INFO("[trace] #{} EDRAM transfer for a {} (slot {}, area {},{}+{}x{}{}): {} tiles{}",
                  draws_ ? draws_->Drawn() : 0, kReasons[std::min<uint32_t>(edram4_reason_, 3)], edram4_slot_,
                  area.offset.x, area.offset.y, area.extent.width, area.extent.height,
                  clear_overwrite ? ", overwrite" : "", trace_transfer_tiles_, list);
      if (edram4_reason_ == 0 && edram4_submission_)
        REXLOG_INFO("[trace]    by {} | proof: {}", DescribeDrawEDRAM4(),
                    edram4_submission_->edram_proof_note ? edram4_submission_->edram_proof_note : "-");
      trace_transfers_.clear();
      trace_transfer_tiles_ = 0;
    }
    if (spans.empty()) {
      if (!target.edram_depth && !clear_overwrite) PublishEDRAM4(target, area, limit, true);
      return true;
    }
    const bool batch = REXCVAR_GET(masseffect_native_edram4_batch) && spans.size() > 1 && !edram4_batch_.active &&
        slots_[slot_].conversions_edram + 2 * spans.size() + 16 < kConversionsEDRAMPerSlot;
    if (batch) {
      edram4_batch_ = {};
      edram4_batch_.active = true;
      edram4_batch_spans_ += spans.size();
      if (target.edram_depth)
        for (const auto& t : spans) {
          VkRect2D r;
          if (!RectImportEDRAM4(target, t.tile, t.count, r)) continue;
          if (!edram4_batch_.has_area) {
            edram4_batch_.area_import = r;
            edram4_batch_.has_area = true;
            continue;
          }
          VkRect2D& u = edram4_batch_.area_import;
          const int32_t x0 = std::min(u.offset.x, r.offset.x), y0 = std::min(u.offset.y, r.offset.y);
          const int32_t x1 = std::max<int32_t>(u.offset.x + u.extent.width, r.offset.x + r.extent.width);
          const int32_t y1 = std::max<int32_t>(u.offset.y + u.extent.height, r.offset.y + r.extent.height);
          u = {{x0, y0}, {uint32_t(x1 - x0), uint32_t(y1 - y0)}};
        }
    }
    static const bool copy_batch_key =
        banjo::EnhancementActive(banjo::EnhancementGroup::kNonCpu, REXCVAR_GET(banjo_gpu_edram4_copy_batch));
    const bool copy_batch = copy_batch_key && me::native::AbOn(8);
    const auto finish_batch = [&](bool ok) {
      FlushCopyTilesEDRAM4();
      if (!batch) return ok;
      const bool closed = CloseBatchEDRAM4();
      edram4_batch_.active = false;
      if (!closed) edram4_views_.erase(&target);
      return ok && closed;
    };
    for (const SpanEDRAM4& t : spans) {
      Image& source = *t.source;
      const uint32_t tile = t.tile, count = t.count;
      const bool native_msaa_import = t.native_msaa_import;
      struct { uint32_t tile_local; } owner_state{t.tile_source};
      if (!edram4_copy_pending_.regions.empty()) {
        const bool plain_copy = edram4_copy_pending_.source == &source && edram4_copy_pending_.target == &target &&
            !source.invalid_content &&
            (target.edram_depth
                 ? source.edram_depth && !native_msaa_import &&
                       source.depth_float24_half == target.depth_float24_half &&
                       source.edram_format == target.edram_format && source.edram_msaa_x == target.edram_msaa_x &&
                       source.edram_msaa_y == target.edram_msaa_y && target.accepts_target_of_copy
                 : !source.edram_depth && source.format == target.format &&
                       source.edram_format == target.edram_format && source.edram_64bpp == target.edram_64bpp &&
                       source.edram_msaa_x == target.edram_msaa_x && source.edram_msaa_y == target.edram_msaa_y);
        if (!plain_copy) FlushCopyTilesEDRAM4();
      }
      if (source.invalid_content) {
        if (batch && !CloseBatchEDRAM4()) return finish_batch(false);
        if (!RestoreContent(source)) return finish_batch(false);
      }
      if (target.edram_depth && source.edram_depth && source.edram_msaa_x && source.edram_msaa_y &&
          !target.edram_msaa_x && !target.edram_msaa_y && source.edram_base == target.edram_base &&
          PitchTilesEDRAM(source) == PitchTilesEDRAM(target) && source.edram_format == target.edram_format &&
          source.depth_float24_half == target.depth_float24_half)
        edram4_alias_1x_[&source] = &target;
      bool success = false;
      if (target.edram_depth) {
        if (native_msaa_import || !source.edram_depth) {
          success = ImportColorDepthEDRAM4(source, target, owner_state.tile_local, tile, count);
        } else if (source.depth_float24_half != target.depth_float24_half ||
            source.edram_format != target.edram_format ||
            source.edram_msaa_x != target.edram_msaa_x ||
            source.edram_msaa_y != target.edram_msaa_y || !target.accepts_target_of_copy)
          success = ImportColorDepthEDRAM4(source, target, owner_state.tile_local, tile, count);
        else {
          if (batch && !CloseBatchEDRAM4()) return finish_batch(false);
          if (copy_batch) {
            success = RegionsCopyTilesEDRAM4(source, target, owner_state.tile_local, tile, count,
                                             edram4_copy_pending_.regions);
            if (success) {
              edram4_copy_pending_.source = &source;
              edram4_copy_pending_.target = &target;
              ++edram4_copy_pending_.runs;
            }
          } else {
            success = CopyTilesEDRAM4(source, target, owner_state.tile_local, tile, count);
          }
          target.edram4_bits_stencil |= source.edram4_bits_stencil;
          if (success && REXCVAR_GET(masseffect_native_edram4_stencil_lazy)) {
            if (StencilDeferredEDRAM4(source, owner_state.tile_local, count)) {
              if (target.edram4_usa_stencil) ++edram4_stencil_inexact_;
              auto& sources = StencilSourcesWrite(&target);
              if (sources.empty()) sources.resize(2048);
              const auto& de = edram4_stencil_source_[&source];
              for (uint32_t i = 0; i < count; ++i)
                sources[(tile + i) & 2047u] = de[(owner_state.tile_local + i) & 2047u];
            } else {
              StencilRealEDRAM4(target, tile, count);
            }
          }
        }
      } else if (source.edram_depth) {
        if (StencilDeferredEDRAM4(source, owner_state.tile_local, count)) {
          ++edram4_stencil_exported_;
          if (batch && !CloseBatchEDRAM4()) return finish_batch(false);
          edram4_batch_.active = false;
          const bool fetched = FetchStencilDeferredEDRAM4(source, owner_state.tile_local, count);
          edram4_batch_.active = batch;
          if (!fetched) return finish_batch(false);
        }
        success = ConvertDepthEDRAM4(source, target, owner_state.tile_local, tile, count);
      } else if (source.format == target.format && source.edram_format == target.edram_format &&
                 source.edram_64bpp == target.edram_64bpp &&
                 source.edram_msaa_x == target.edram_msaa_x && source.edram_msaa_y == target.edram_msaa_y) {
        if (batch && !CloseBatchEDRAM4()) return finish_batch(false);
        if (copy_batch) {
          success = RegionsCopyTilesEDRAM4(source, target, owner_state.tile_local, tile, count,
                                           edram4_copy_pending_.regions);
          if (success) {
            edram4_copy_pending_.source = &source;
            edram4_copy_pending_.target = &target;
            ++edram4_copy_pending_.runs;
          }
        } else {
          success = CopyTilesEDRAM4(source, target, owner_state.tile_local, tile, count);
        }
      } else {
        success = ConvertAliasEDRAM(source, target, owner_state.tile_local, tile, count);
      }
      if (!success && REXCVAR_GET(banjo_native_edram4_skip_unsupported)) {
        if (banjo_transfers_skipped_++ < 8)
          REXLOG_INFO("[native] EDRAM4 transfer skipped (unsupported): dest base {} msaa {}x{} depth {} <- source "
                      "base {} msaa {}x{} depth {}, {} tiles", target.edram_base, target.edram_msaa_x,
                      target.edram_msaa_y, target.edram_depth, source.edram_base, source.edram_msaa_x,
                      source.edram_msaa_y, source.edram_depth, count);
        for (uint32_t i = 0; i < count; ++i) {
          const uint32_t physical = (target.edram_base + tile + i) & 2047u;
          NoteSynchronizedEDRAM4(target, physical, owners_tiles_edram4_[physical].version);
        }
        continue;
      }
      if (!success) return finish_batch(FailureEDRAM4("physical transfer unsupported or failed", target, &source));
      for (uint32_t i = 0; i < count; ++i) {
        const uint32_t physical = (target.edram_base + tile + i) & 2047u;
        NoteSynchronizedEDRAM4(target, physical, owners_tiles_edram4_[physical].version);
        if (owners_tiles_edram4_[physical].image) owners_tiles_edram4_[physical].image->edram4_exported = true;
      }
      edram4_sync_copied_ += count;
    }
    if (!finish_batch(true)) return false;
    if (!target.edram_depth && !clear_overwrite) PublishEDRAM4(target, area, limit, true);
    return true;
  }

  bool RectImportEDRAM4(const Image& target, uint32_t target_start, uint32_t count, VkRect2D& rect) const {
    const uint32_t destination_pitch = PitchTilesEDRAM(target);
    if (!destination_pitch || !count) return false;
    const uint32_t destination_tile_width = 80u >> target.edram_msaa_x;
    const uint32_t destination_tile_height = 16u >> target.edram_msaa_y;
    const uint32_t first_row = target_start / destination_pitch;
    const uint32_t last_row = (target_start + count - 1) / destination_pitch;
    const uint32_t sx = first_row == last_row ? (target_start % destination_pitch) * destination_tile_width : 0;
    const uint32_t sy = first_row * destination_tile_height;
    const uint32_t right = first_row == last_row
        ? std::min(target.width, ((target_start + count - 1) % destination_pitch + 1) * destination_tile_width)
        : target.width;
    const uint32_t bottom = std::min(target.height, (last_row + 1) * destination_tile_height);
    if (sx >= target.width || sy >= target.height || right <= sx || bottom <= sy) return false;
    rect = {{int32_t(sx), int32_t(sy)}, {right - sx, bottom - sy}};
    return true;
  }

  void CloseComputeBatchEDRAM4() {
    if (!edram4_batch_.compute_pending) return;
    edram4_batch_.compute_pending = false;
    VkMemoryBarrier after{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
    after.srcAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT;
    after.dstAccessMask = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT;
    dfn_.vkCmdPipelineBarrier(commands_work_, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                              VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 1, &after, 0, nullptr, 0, nullptr);
  }

  bool CloseImportBatchEDRAM4() {
    if (edram4_batch_.import_open) {
      edram4_batch_.import_open = false;
      dfn_.vkCmdEndRenderPass(commands_work_);
      if (draws_) draws_->NotifyGraphicsExternalState();
    }
    bool ok = true;
    std::vector<CopyStencilPending> copies;
    copies.swap(edram4_batch_.copies_stencil);
    for (const auto& c : copies)
      if (!CopyStencilEDRAM4(*c.source, *c.target, c.source_start, c.target_start, c.count, c.scissor))
        ok = FailureEDRAM4("copy-engine stencil import failed", *c.target, c.source);
    return ok;
  }

  bool CloseBatchEDRAM4() {
    CloseComputeBatchEDRAM4();
    return CloseImportBatchEDRAM4();
  }

  bool CopyTilesEDRAM4(Image& source, Image& target, uint32_t source_start,
                         uint32_t target_start, uint32_t count) {
    std::vector<VkImageCopy> regions;
    if (!RegionsCopyTilesEDRAM4(source, target, source_start, target_start, count, regions)) return false;
    RecordCopyTilesEDRAM4(source, target, regions);
    return true;
  }

  struct PendingCopyEDRAM4 {
    Image* source = nullptr;
    Image* target = nullptr;
    std::vector<VkImageCopy> regions;
    uint32_t runs = 0;
  } edram4_copy_pending_;
  uint64_t edram4_copy_batches_ = 0, edram4_copy_batched_runs_ = 0;
  void FlushCopyTilesEDRAM4() {
    PendingCopyEDRAM4& p = edram4_copy_pending_;
    if (p.regions.empty()) return;
    RecordCopyTilesEDRAM4(*p.source, *p.target, p.regions);
    ++edram4_copy_batches_;
    edram4_copy_batched_runs_ += p.runs;
    p.regions.clear();
    p.runs = 0;
    p.source = p.target = nullptr;
  }

  bool RegionsCopyTilesEDRAM4(Image& source, Image& target, uint32_t source_start,
                              uint32_t target_start, uint32_t count, std::vector<VkImageCopy>& regions_out) {
    if (!me::native::IsSingleSample(uint32_t(source.sample_count)) ||
        !me::native::IsSingleSample(uint32_t(target.sample_count))) return false;
    if (!copy_image_) return false;
    const uint32_t tile_width = 80u >> (uint32_t(target.edram_64bpp) + target.edram_msaa_x);
    const uint32_t tile_height = 16u >> target.edram_msaa_y;
    std::vector<VkImageCopy> regions;
    for (uint32_t i = 0; i < count; ++i) {
      const uint32_t so = source_start + i, sd = target_start + i;
      const uint32_t sx = (so % PitchTilesEDRAM(source)) * tile_width;
      const uint32_t sy = (so / PitchTilesEDRAM(source)) * tile_height;
      const uint32_t dx = (sd % PitchTilesEDRAM(target)) * tile_width;
      const uint32_t dy = (sd / PitchTilesEDRAM(target)) * tile_height;
      if (sx >= source.width || sy >= source.height || dx >= target.width || dy >= target.height)
        return false;
      if (source.width - sx < std::min(tile_width, target.width - dx) ||
          source.height - sy < std::min(tile_height, target.height - dy)) return false;
      const VkExtent3D extent{std::min({tile_width, source.width - sx, target.width - dx}),
                              std::min({tile_height, source.height - sy, target.height - dy}), 1};
      const auto add = [&](VkImageAspectFlags aspect) {
        VkImageCopy r{};
        r.srcSubresource = r.dstSubresource = {aspect, 0, 0, 1};
        r.srcOffset = {int32_t(sx), int32_t(sy), 0};
        r.dstOffset = {int32_t(dx), int32_t(dy), 0};
        r.extent = extent;
        regions.push_back(r);
      };
      if (target.edram_depth) {
        add(VK_IMAGE_ASPECT_DEPTH_BIT);
        add(VK_IMAGE_ASPECT_STENCIL_BIT);
      } else add(VK_IMAGE_ASPECT_COLOR_BIT);
    }
    regions_out.insert(regions_out.end(), regions.begin(), regions.end());
    return true;
  }

  void RecordCopyTilesEDRAM4(Image& source, Image& target, const std::vector<VkImageCopy>& regions) {
    VkMemoryBarrier before{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
    before.srcAccessMask = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT;
    before.dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT | VK_ACCESS_TRANSFER_WRITE_BIT;
    dfn_.vkCmdPipelineBarrier(commands_work_, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
                                VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 1, &before,
                                0, nullptr, 0, nullptr);
    copy_image_(commands_work_, source.image, VK_IMAGE_LAYOUT_GENERAL, target.image,
                    VK_IMAGE_LAYOUT_GENERAL, uint32_t(regions.size()), regions.data());
    VkMemoryBarrier after{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
    after.srcAccessMask = VK_ACCESS_TRANSFER_READ_BIT | VK_ACCESS_TRANSFER_WRITE_BIT;
    after.dstAccessMask = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT;
    dfn_.vkCmdPipelineBarrier(commands_work_, VK_PIPELINE_STAGE_TRANSFER_BIT,
                                VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 1, &after,
                                0, nullptr, 0, nullptr);
  }

  static uint32_t WordFloat24EDRAM4(float z) {
    if (!(z > 0.0f)) return 0u;
    uint32_t bits = std::bit_cast<uint32_t>(z);
    if (bits >= 0x3FFFFFF8u) return 0xFFFFFFu;
    if (bits < 0x38800000u) bits = ((bits & 0x7FFFFFu) | 0x800000u) >> std::min(113u - (bits >> 23), 24u);
    else bits += 0xC8000000u;
    return (bits >> 3) & 0xFFFFFFu;
  }
  static float From7e3EDRAM4(uint32_t f10) {
    f10 &= 0x3FFu;
    if (!f10) return 0.0f;
    uint32_t mantissa = f10 & 0x7Fu, exponent = f10 >> 7;
    if (!exponent) {
      const uint32_t displacement = 7u - uint32_t(std::bit_width(mantissa) - 1);
      exponent = 1u - displacement;
      mantissa = (mantissa << displacement) & 0x7Fu;
    }
    return std::bit_cast<float>(((exponent + 124u) << 23) | (mantissa << 16));
  }

  template <typename ColorFor, typename Region>
  bool PartialEDRAM4(Image& drawn, uint32_t local, uint32_t px0, uint32_t px1, uint32_t py0, uint32_t py1,
                     const ColorFor& color_for, Region& region) {
    const auto owner = owners_tiles_edram4_[(drawn.edram_base + local) & 2047u];
    Image* w = owner.image ? owner.image : nullptr;
    if (!w || w->guest_width || w->guest_height || w->raster_grid_x || !w->prepared || w->invalid_content ||
        w->edram_64bpp || !me::native::IsSingleSample(uint32_t(w->sample_count))) return false;
    const uint32_t wp = PitchTilesEDRAM(*w);
    if (!wp) return false;
    const uint32_t ox = (owner.tile_local % wp) * (80u >> w->edram_msaa_x);
    const uint32_t oy = (owner.tile_local / wp) * (16u >> w->edram_msaa_y);
    const uint32_t sx0 = px0 << drawn.edram_msaa_x, sx1 = px1 << drawn.edram_msaa_x;
    const uint32_t sy0 = py0 << drawn.edram_msaa_y, sy1 = py1 << drawn.edram_msaa_y;
    const uint32_t mx = (1u << w->edram_msaa_x) - 1u, my = (1u << w->edram_msaa_y) - 1u;
    if ((sy0 & my) || (sy1 & my)) return false;
    const auto rect = [&](uint32_t a, uint32_t b) -> VkRect2D {
      return {{int32_t(ox + (a >> w->edram_msaa_x)), int32_t(oy + (sy0 >> w->edram_msaa_y))},
              {(b - a) >> w->edram_msaa_x, (sy1 - sy0) >> w->edram_msaa_y}};
    };
    region.owner = w;
    region.first_local = local;
    region.owner_local = owner.tile_local;
    region.count = 1;
    region.reassign = false;
    region.area2 = {};
    region.partial = true;
    if (w->edram_depth) {
      if (w != &drawn && (w->edram_format != drawn.edram_format ||
                          w->depth_float24_half != drawn.depth_float24_half)) return false;
      if ((sx0 & mx) || (sx1 & mx)) return false;
      region.area = rect(sx0, sx1);
    } else {
      if (!color_for(*w)) return false;
      const uint32_t a0 = sx0, a1 = std::min(sx1, 40u), b0 = std::max(sx0, 40u), b1 = sx1;
      bool first = true;
      if (a1 > a0) {
        if (((a0 + 40) & mx) || ((a1 + 40) & mx)) return false;
        region.area = rect(a0 + 40, a1 + 40);
        first = false;
      }
      if (b1 > b0) {
        if (((b0 - 40) & mx) || ((b1 - 40) & mx)) return false;
        (first ? region.area : region.area2) = rect(b0 - 40, b1 - 40);
      }
    }
    const VkRect2D& r = region.area;
    return r.extent.width && r.extent.height && uint32_t(r.offset.x) + r.extent.width <= w->width &&
           uint32_t(r.offset.y) + r.extent.height <= w->height &&
           (!region.area2.extent.width ||
            uint32_t(region.area2.offset.x) + region.area2.extent.width <= w->width);
  }


  bool RedirectClearDepthEDRAM4(const SubmissionDraw& p) {
    if (p.banjo_clear_own_surface) return false;
    if (!REXCVAR_GET(masseffect_native_edram4_redirected_clear) || !p.registers || !p.edram_overwrite_rect ||
        !(p.edram_overwrite_slots & 1) || !draws_) return false;
    const auto no = [&](const char* reason) {
      ++edram4_depth_no_pending_[{reason, p.registers[gr::XE_GPU_REG_RB_DEPTH_INFO]}];
      if (::g_banjo_trace_edram) [[unlikely]]
        REXLOG_INFO("[trace] #{} EDRAM clear NOT redirected: {} (slots {}, rect {},{}-{},{})",
                    draws_ ? draws_->Drawn() : 0, reason, p.edram_overwrite_slots, (*p.edram_overwrite_rect)[0],
                    (*p.edram_overwrite_rect)[1], (*p.edram_overwrite_rect)[2], (*p.edram_overwrite_rect)[3]);
      return false;
    };
    if (!p.edram_overwrite_depth) return no("depth not proven constant");
    ColorClearEDRAM4 color_clear;
    if (p.edram_overwrite_slots == 3) {
      if (!PlanClearColor0EDRAM4(p, color_clear)) return no("also writes color (color 0 not redirectable)");
    } else if (p.edram_overwrite_slots != 1) {
      return no("also writes color");
    }
    const uint32_t* r = p.registers;
    const uint32_t mode = r[gr::XE_GPU_REG_RB_MODECONTROL] & 7;
    const uint32_t dc = r[gr::XE_GPU_REG_RB_DEPTHCONTROL];
    if (mode != 5 && !(mode == uint32_t(xenos::EdramMode::kColorDepth) &&
                       (!r[gr::XE_GPU_REG_RB_COLOR_MASK] || !color_clear.runs.empty())))
      return no("color mask on");
    if ((dc & 0x76) != 0x76) return no("depth not ALWAYS+write");
    int32_t stencil_value = -1;
    if (dc & 1) {
      if (!REXCVAR_GET(masseffect_native_edram4_clear_stencil) || !p.edram_stencil_replace_rect ||
          *p.edram_stencil_replace_rect != *p.edram_overwrite_rect) return no("stencil not replaced over the rect");
      const auto value_for = [](uint32_t zpass, uint32_t refmask) -> int32_t {
        return zpass == 2 ? int32_t(refmask & 0xFFu) : zpass == 1 ? 0 : -1;
      };
      stencil_value = value_for((dc >> 14) & 7, r[gr::XE_GPU_REG_RB_STENCILREFMASK]);
      if (stencil_value < 0 || ((dc & 0x80) &&
          value_for((dc >> 26) & 7, r[gr::XE_GPU_REG_RB_STENCILREFMASK_BF]) != stencil_value))
        return no("stencil value not constant");
    }
    if (((r[gr::XE_GPU_REG_RB_DEPTH_INFO] >> 16) & 1) &&
        !(*p.edram_overwrite_depth == 0.0f || *p.edram_overwrite_depth == 1.0f)) return no("D24FS8 depth not 0/1");
    const uint32_t info = r[gr::XE_GPU_REG_RB_DEPTH_INFO];
    const uint32_t pitch = r[gr::XE_GPU_REG_RB_SURFACE_INFO] & 0x3FFF;
    if (!Record()) return false;
    Image* drawn = GetDepth(info & 0xFFF, (info >> 16) & 1, pitch);
    if (!drawn || drawn->guest_width || drawn->guest_height || drawn->raster_grid_x) return no("drawn view unsupported");
    const auto& o = *p.edram_overwrite_rect;
    const uint32_t tw = 80u >> drawn->edram_msaa_x, th = 16u >> drawn->edram_msaa_y;
    std::optional<VkClearColorValue> color_rgba8, color_16f;
    if (stencil_value >= 0 && REXCVAR_GET(masseffect_native_edram4_clear_color)) {
      const float z = std::clamp(*p.edram_overwrite_depth, 0.0f, 1.0f);
      const uint32_t depth = drawn->edram_format == 0 ? uint32_t(std::nearbyint(double(z) * 16777215.0))
                                                             : WordFloat24EDRAM4(z);
      const uint32_t word = (depth << 8) | uint32_t(stencil_value);
      VkClearColorValue a{}, b{};
      for (uint32_t i = 0; i < 4; ++i) a.float32[i] = float((word >> (8 * i)) & 255u) * (1.0f / 255.0f);
      color_rgba8 = a;
      for (uint32_t i = 0; i < 3; ++i) b.float32[i] = From7e3EDRAM4(word >> (10 * i));
      b.float32[3] = float(word >> 30) * (1.0f / 3.0f);
      color_16f = b;
    }
    const bool word_zero = color_rgba8 && stencil_value == 0 && *p.edram_overwrite_depth == 0.0f;
    const auto color_for = [&](const Image& w) -> std::optional<VkClearColorValue> {
      if (w.edram_depth || !color_rgba8) return std::nullopt;
      if (word_zero) return VkClearColorValue{};
      if (w.edram_64bpp) return std::nullopt;
      if (w.format == VK_FORMAT_R8G8B8A8_UNORM && (w.edram_format == 0 || w.edram_format == 1)) return color_rgba8;
      if (w.format == VK_FORMAT_R16G16B16A16_SFLOAT && w.edram_format == 3) return color_16f;
      if (w.format == VK_FORMAT_R16G16B16A16_SFLOAT && w.edram_format == 2) {
        const uint32_t word = [&] {
          VkClearColorValue a = *color_rgba8;
          uint32_t v = 0;
          for (uint32_t i = 0; i < 4; ++i) v |= uint32_t(std::lround(a.float32[i] * 255.0f)) << (8 * i);
          return v;
        }();
        VkClearColorValue c{};
        for (uint32_t i = 0; i < 3; ++i) c.float32[i] = float((word >> (10 * i)) & 0x3FFu) / 1023.0f;
        c.float32[3] = float(word >> 30) / 3.0f;
        return c;
      }
      return std::nullopt;
    };
    const bool aligned = !(o[0] % tw || o[1] % th || o[2] % tw || o[3] % th);
    const bool partial_ok = REXCVAR_GET(masseffect_native_edram4_partial_clear) && p.edram_bounds_rect &&
        *p.edram_bounds_rect == o && o[2] > o[0] && o[3] > o[1];
    if (o[0] < 0 || o[1] < 0 || (!aligned && !partial_ok) ||
        uint32_t(o[2]) > drawn->width || uint32_t(o[3]) > drawn->height) {
      ++edram4_redirected_no_;
      ++edram4_depth_no_reasons_[fmt::format("rect {},{}-{},{} not tile-aligned in {:03X}:{}x{}:mx{}my{}", o[0], o[1],
                                             o[2], o[3], drawn->edram_base, drawn->width, drawn->height,
                                             drawn->edram_msaa_x, drawn->edram_msaa_y)];
      return false;
    }
    const uint32_t pitch_tiles = PitchTilesEDRAM(*drawn);
    const bool zero_depth = *p.edram_overwrite_depth == 0.0f && REXCVAR_GET(masseffect_native_edram4_clear_zero);
    struct Region {
      Image* owner;
      uint32_t first_local, owner_local, count;
      VkRect2D area;
      bool reassign;
      VkRect2D area2{};
      bool partial = false;
    };
    std::vector<Region> regions;
    const auto alias_it = edram4_alias_1x_.find(drawn);
    Image* alias = alias_it != edram4_alias_1x_.end() && REXCVAR_GET(masseffect_native_edram4_clear_alias)
                       ? alias_it->second : nullptr;
    static const bool alias_by_shape =
        banjo::EnhancementActive(banjo::EnhancementGroup::kNonCpu, REXCVAR_GET(banjo_gpu_edram4_alias_by_shape));
    if (!alias && alias_by_shape && me::native::AbOn(6) && REXCVAR_GET(masseffect_native_edram4_clear_alias) &&
        drawn->edram_msaa_x && drawn->edram_msaa_y && !drawn->edram_64bpp) {
      const uint64_t key = (uint64_t(drawn->depth_float24_half) << 48) | (uint64_t(info & 0xFFF) << 20) |
                           (uint64_t((info >> 16) & 1) << 16) | (pitch * 2u);
      const auto found = depths_.find(key);
      if (found != depths_.end()) {
        Image& a = found->second;
        if (a.image != drawn->image && a.prepared && a.edram_depth && !a.edram_msaa_x && !a.edram_msaa_y &&
            !a.raster_grid_x && !a.guest_width && !a.guest_height && !a.edram_64bpp &&
            a.edram_base == drawn->edram_base && a.edram_format == drawn->edram_format &&
            a.depth_float24_half == drawn->depth_float24_half &&
            PitchTilesEDRAM(a) == PitchTilesEDRAM(*drawn) && me::native::IsSingleSample(uint32_t(a.sample_count))) {
          alias = &a;
          ++edram4_alias_by_shape_;
        }
      }
    }
    struct Goal { Image* w; uint32_t local; bool reassign; };
    const auto goal = [&](uint32_t local) -> Goal {
      const auto owner = owners_tiles_edram4_[(drawn->edram_base + local) & 2047u];
      const bool owner_utilizable = owner.image && owner.image != drawn && owner.image->edram_depth &&
          ((owner.image->edram_format == drawn->edram_format &&
            owner.image->depth_float24_half == drawn->depth_float24_half) || zero_depth);
      const bool color_supported = owner.image && !owner.image->edram_depth && !owner.image->edram_64bpp &&
          (owner.image->edram_format == 0 || owner.image->edram_format == 2 || owner.image->edram_format == 3);
      if (owner_utilizable || (owner.image && owner.image != drawn && (!alias || (!owner.image->edram_depth &&
                                                                                    !color_supported))))
        return {owner.image, owner.tile_local, false};
      return {alias, local, true};
    };
    const uint32_t ty_end = (uint32_t(o[3]) + th - 1) / th, tx_end = (uint32_t(o[2]) + tw - 1) / tw;
    if (!edram4_split_list_.empty()) [[unlikely]] {
      for (uint32_t ty = uint32_t(o[1]) / th; ty < ty_end; ++ty)
        for (uint32_t tx = uint32_t(o[0]) / tw; tx < tx_end; ++tx) {
          const uint32_t physical = (drawn->edram_base + ty * pitch_tiles + tx) & 2047u;
          const bool whole = int32_t(tx * tw) >= o[0] && int32_t((tx + 1) * tw) <= o[2] &&
                             int32_t(ty * th) >= o[1] && int32_t((ty + 1) * th) <= o[3];
          if (!edram4_splits_[physical].rest) continue;
          const char* const why = !whole ? "cleared in part in its owner"
              : stencil_value < 0 && !SplitStencilWholeEDRAM4(physical) ? "depth cleared whole, its stencil kept"
              : nullptr;
          if (why && !HealSplitEDRAM4(physical, why)) return false;
        }
    }
    bool direct = false;
    const uint64_t site = SiteClear(drawn, edram4_cleared_in_frame_[drawn]++);
    if (!aligned && stencil_value < 0 && p.edram_overwrite_slots == 1 && !edram4_split_failed_ && SplitKeyEDRAM4() &&
        !(dc & 1)) {
      const auto it = edram4_consumer_.find(site);
      if (it != edram4_consumer_.end() && it->second.view == drawn && it->second.confidence >= 2) {
        ++edram4_splits_left_to_draw_;
        return no("partial tiles left to the drawn view (banjo_gpu_edram4_split_tiles)");
      }
    }
    if (aligned && REXCVAR_GET(masseffect_native_edram4_clear_consumer)) {
      const auto it = edram4_consumer_.find(site);
      Image* c = it != edram4_consumer_.end() && it->second.confidence >= 2 ? it->second.view : nullptr;
      const bool c_ok = c && c != drawn && c->image != drawn->image && c->prepared && !c->invalid_content &&
          !c->guest_width && !c->guest_height && !c->raster_grid_x &&
          me::native::IsSingleSample(uint32_t(c->sample_count)) &&
          (c->edram_depth ? !c->edram_64bpp && ((c->edram_format == drawn->edram_format &&
                                                      c->depth_float24_half == drawn->depth_float24_half) ||
                                                     zero_depth)
                                : bool(color_for(*c)));
      const uint32_t cp = c_ok ? PitchTilesEDRAM(*c) : 0;
      const uint32_t cw = c_ok ? 80u >> (c->edram_msaa_x + uint32_t(c->edram_64bpp)) : 0;
      const uint32_t ch = c_ok ? 16u >> c->edram_msaa_y : 0;
      if (cp && !(c->width % cw)) {
        direct = true;
        for (uint32_t ty = uint32_t(o[1]) / th; direct && ty < ty_end; ++ty) {
          for (uint32_t tx = uint32_t(o[0]) / tw; tx < tx_end;) {
            const uint32_t local = ty * pitch_tiles + tx;
            const uint32_t lc = (drawn->edram_base + local - c->edram_base) & 2047u;
            uint32_t count = 1;
            while (tx + count < tx_end && (lc % cp) + count < cp) ++count;
            const uint32_t x = (lc % cp) * cw, y = (lc / cp) * ch, width = cw * count;
            if (x >= c->width || y >= c->height || width > c->width - x || ch > c->height - y) {
              direct = false;
              break;
            }
            regions.push_back({c, local, lc, count, {{int32_t(x), int32_t(y)}, {width, ch}}, true});
            tx += count;
          }
        }
        if (direct) ++edram4_consumer_uses_;
        else regions.clear();
      }
    }
    const auto tile_whole = [&](uint32_t tx, uint32_t ty) {
      return int32_t(tx * tw) >= o[0] && int32_t((tx + 1) * tw) <= o[2] &&
             int32_t(ty * th) >= o[1] && int32_t((ty + 1) * th) <= o[3];
    };
    for (uint32_t ty = uint32_t(o[1]) / th; !direct && ty < ty_end; ++ty) {
      for (uint32_t tx = uint32_t(o[0]) / tw; tx < tx_end;) {
        const uint32_t local = ty * pitch_tiles + tx;
        if (!tile_whole(tx, ty)) {
          const uint32_t px0 = uint32_t(std::max<int32_t>(o[0], int32_t(tx * tw))) - tx * tw;
          const uint32_t px1 = uint32_t(std::min<int32_t>(o[2], int32_t((tx + 1) * tw))) - tx * tw;
          const uint32_t py0 = uint32_t(std::max<int32_t>(o[1], int32_t(ty * th))) - ty * th;
          const uint32_t py1 = uint32_t(std::min<int32_t>(o[3], int32_t((ty + 1) * th))) - ty * th;
          Region region{};
          if (!PartialEDRAM4(*drawn, local, px0, px1, py0, py1, color_for, region)) {
            ++edram4_redirected_no_;
            ++edram4_depth_no_reasons_["partial tile: owner unsupported"];
            if (::g_banjo_trace_edram) [[unlikely]] {
              const auto owner = owners_tiles_edram4_[(drawn->edram_base + local) & 2047u];
              REXLOG_INFO("[trace] #{} EDRAM clear NOT redirected: partial tile {} ({},{}-{},{} of it) of {} owned by "
                          "{}; rect {},{}-{},{} depth {} stencil {}", draws_->Drawn(), local, px0, py0, px1, py1,
                          DescribeEDRAM4(drawn), DescribeEDRAM4(owner.image), o[0], o[1], o[2], o[3],
                          *p.edram_overwrite_depth, stencil_value);
            }
            return false;
          }
          regions.push_back(region);
          ++tx;
          continue;
        }
        const Goal t = goal(local);
        Image* w = t.w;
        const bool color_ok = w && w != drawn && !t.reassign && color_for(*w) && !w->guest_width && !w->guest_height &&
            w->prepared && !w->invalid_content && !w->raster_grid_x &&
            me::native::IsSingleSample(uint32_t(w->sample_count));
        if (!color_ok && (!w || w == drawn || !w->edram_depth || w->edram_64bpp || w->guest_width ||
            w->guest_height || w->image == drawn->image || !w->prepared ||
            ((w->edram_format != drawn->edram_format || w->depth_float24_half != drawn->depth_float24_half) &&
             !zero_depth) ||
            !me::native::IsSingleSample(uint32_t(w->sample_count)))) {
          ++edram4_redirected_no_;
          ++edram4_depth_no_reasons_[!w ? std::string("no target (no 1x alias)") : w == drawn
              ? std::string("drawn view") : fmt::format("target {}{:03X}/f{}:{}x{}:mx{}my{} samples{} (clear of "
                  "{:03X}/f{} mx{}my{} depth {} stencil {})",
                  w->edram_depth ? "D" : "C", w->edram_base, w->edram_format, w->width, w->height,
                  w->edram_msaa_x, w->edram_msaa_y, uint32_t(w->sample_count), drawn->edram_base,
                  drawn->edram_format, drawn->edram_msaa_x, drawn->edram_msaa_y, *p.edram_overwrite_depth,
                  stencil_value)];
          if (::g_banjo_trace_edram) [[unlikely]]
            REXLOG_INFO("[trace] #{} EDRAM clear NOT redirected: tile {} of {} has target {} (reassign {}); rect "
                        "{},{}-{},{} depth {} stencil {}", draws_->Drawn(), local, DescribeEDRAM4(drawn),
                        DescribeEDRAM4(w), t.reassign, o[0], o[1], o[2], o[3], *p.edram_overwrite_depth,
                        stencil_value);
          return false;
        }
        const uint32_t wp = PitchTilesEDRAM(*w);
        const uint32_t ww = 80u >> w->edram_msaa_x, wh = 16u >> w->edram_msaa_y;
        if (!wp || w->width % ww || (t.reassign && wp != pitch_tiles)) { ++edram4_redirected_no_; return false; }
        uint32_t count = 1;
        while (tx + count < tx_end && tile_whole(tx + count, ty) && (t.local % wp) + count < wp) {
          const Goal n = goal(local + count);
          if (n.w != w || n.local != t.local + count || n.reassign != t.reassign) break;
          ++count;
        }
        const uint32_t x = (t.local % wp) * ww << w->raster_grid_x;
        const uint32_t y = (t.local / wp) * wh;
        const uint32_t width = (ww * count) << w->raster_grid_x;
        if (x >= w->width || y >= w->height || width > w->width - x || wh > w->height - y) {
          ++edram4_redirected_no_;
          return false;
        }
        regions.push_back({w, local, t.local, count, {{int32_t(x), int32_t(y)}, {width, wh}}, t.reassign});
        tx += count;
      }
    }
    if (regions.empty()) return false;
    draws_->FinishPass();
    if (!Record()) return false;
    static const bool clear_merge =
        banjo::EnhancementActive(banjo::EnhancementGroup::kNonCpu, REXCVAR_GET(banjo_gpu_edram4_clear_merge));
    bool merge = false;
    if (clear_merge && me::native::AbOn(28)) {
      merge = true;
      for (const auto& region : regions) {
        const Image& w = *region.owner;
        if (!w.prepared || w.invalid_content || (!w.edram_depth && !color_for(w)) ||
            (w.edram_depth && !w.accepts_target_of_copy) ||
            (region.partial && stencil_value >= 0 && StencilDeferredEDRAM4(w, region.owner_local, 1))) {
          merge = false;
          ++clear_merge_old_path_;
          break;
        }
      }
    }
    if (merge) {
      struct Batch {
        Image* w;
        std::vector<VkRect2D> rects;
      };
      std::vector<Batch> batches;
      for (const auto& region : regions) {
        ForgetClear(*region.owner);
        auto it = std::find_if(batches.begin(), batches.end(), [&](const Batch& b) { return b.w == region.owner; });
        if (it == batches.end()) it = batches.insert(batches.end(), Batch{region.owner, {}});
        const auto add = [&](const VkRect2D& r) {
          if (!it->rects.empty()) {
            VkRect2D& last = it->rects.back();
            if (last.offset.x == r.offset.x && last.extent.width == r.extent.width &&
                last.offset.y + int32_t(last.extent.height) == r.offset.y) {
              last.extent.height += r.extent.height;
              return;
            }
          }
          it->rects.push_back(r);
        };
        add(region.area);
        if (!region.owner->edram_depth && region.area2.extent.width) add(region.area2);
      }
      BarrierAroundClearEDRAM4();
      for (const Batch& b : batches) {
        Image& w = *b.w;
        VkClearValue value{};
        VkImageAspectFlags aspects = VK_IMAGE_ASPECT_COLOR_BIT;
        if (w.edram_depth) {
          value.depthStencil = {me::native::GuestDepthToNative(*p.edram_overwrite_depth, w.depth_float24_half),
                                stencil_value >= 0 ? uint32_t(stencil_value) : 0u};
          aspects = VK_IMAGE_ASPECT_DEPTH_BIT | (stencil_value >= 0 ? VK_IMAGE_ASPECT_STENCIL_BIT : 0u);
        } else {
          value.color = *color_for(w);
        }
        if (!draws_->ClearRectsInPass(commands_work_, w, aspects, value, b.rects.data(), uint32_t(b.rects.size())))
          return FailureEDRAM4(w.edram_depth ? "redirected depth clear failed"
                                             : "redirected depth clear into a color owner failed",
                               *drawn, &w);
        clear_merge_rects_ += b.rects.size();
      }
      BarrierAroundClearEDRAM4();
      ++clear_merge_uses_;
      clear_merge_regions_ += regions.size();
      clear_merge_passes_ += batches.size();
    }
    for (const auto& region : regions) {
      Image& w = *region.owner;
      if (!merge) {
        Prepare(w);
        if (!w.prepared || !RestoreContent(w)) return false;
        ForgetClear(w);
        BarrierAroundClearEDRAM4();
      }
      if (!w.edram_depth) {
        if (!merge) {
          const auto color = color_for(w);
          if (!color || !draws_->ClearColorInPass(commands_work_, w, *color, region.area) ||
              (region.area2.extent.width &&
               !draws_->ClearColorInPass(commands_work_, w, *color, region.area2)))
            return FailureEDRAM4("redirected depth clear into a color owner failed", *drawn, &w);
          BarrierAroundClearEDRAM4();
        }
        for (uint32_t i = 0; i < region.count; ++i) {
          const uint32_t physical = (drawn->edram_base + region.first_local + i) & 2047u;
          auto& d = owners_tiles_edram4_[physical];
          if (!region.partial) DropSplitEDRAM4(physical);
          if (region.reassign) {
            d = {&w, uint16_t((region.owner_local + i) & 2047u), 0};
            ++edram4_epoch_;
          }
          d.version = ++edram4_version_;
          edram4_stamps_[physical] = {site, d.version};
        }
        edram4_redirected_color_tiles_ += region.count;
        continue;
      }
      if (!merge) {
        if (region.partial && stencil_value >= 0 && StencilDeferredEDRAM4(w, region.owner_local, 1) &&
            !FetchStencilDeferredEDRAM4(w, region.owner_local, 1))
          return FailureEDRAM4("partial redirected clear: stencil fetch failed", *drawn, &w);
        const float native = me::native::GuestDepthToNative(*p.edram_overwrite_depth, w.depth_float24_half);
        if (stencil_value >= 0 ? !draws_->ClearDepthInPass(commands_work_, w, native,
                                                                    uint32_t(stencil_value), &region.area)
                               : !draws_->ClearOnlyDepthInPass(commands_work_, w, native, region.area))
          return FailureEDRAM4("redirected depth clear failed", *drawn, &w);
        BarrierAroundClearEDRAM4();
      }
      if (stencil_value >= 0) w.edram4_bits_stencil |= uint8_t(stencil_value);
      for (uint32_t i = 0; i < region.count; ++i) {
        auto& d = owners_tiles_edram4_[(drawn->edram_base + region.first_local + i) & 2047u];
        if (!region.partial) DropSplitEDRAM4((drawn->edram_base + region.first_local + i) & 2047u);
        if (region.reassign) {
          const uint32_t local = (region.owner_local + i) & 2047u;
          if (stencil_value < 0 && REXCVAR_GET(masseffect_native_edram4_stencil_lazy) && d.image &&
              d.image != &w) {
            const auto previous = edram4_stencil_source_.find(d.image);
            const SourceStencil f = previous != edram4_stencil_source_.end() && previous->second[d.tile_local & 2047u].image
                ? previous->second[d.tile_local & 2047u] : SourceStencil{d.image, uint16_t(d.tile_local & 2047u)};
            auto& sources = StencilSourcesWrite(&w);
            if (sources.empty()) sources.resize(2048);
            sources[local] = f.image == &w && f.tile == local ? SourceStencil{} : f;
          }
          d = {&w, uint16_t(local), 0};
          ++edram4_epoch_;
        }
        d.version = ++edram4_version_;
        edram4_stamps_[(drawn->edram_base + region.first_local + i) & 2047u] = {site, d.version};
      }
      if (stencil_value >= 0) StencilRealEDRAM4(w, region.owner_local, region.count);
      edram4_redirected_tiles_ += region.count;
    }
    if (!color_clear.runs.empty() && !CommitClearColor0EDRAM4(color_clear))
      return FailureEDRAM4("redirected color 0 clear failed", *drawn, color_clear.drawn);
    ++edram4_redirected_;
    if (::g_banjo_trace_edram) [[unlikely]] {
      std::map<std::string, uint32_t> owners;
      for (const auto& region : regions)
        owners[DescribeEDRAM4(region.owner) + (region.reassign ? " (takes the tiles)" : "")] += region.count;
      std::string list;
      for (const auto& [k, v] : owners) list += fmt::format(" [{} tiles in {}]", v, k);
      REXLOG_INFO("[trace] #{} EDRAM clear redirected: through {} rect {},{}-{},{} depth {} stencil {} color half {} "
                  "runs{}{}", draws_->Drawn(), DescribeEDRAM4(drawn), o[0], o[1], o[2], o[3],
                  *p.edram_overwrite_depth, stencil_value, color_clear.runs.size(), direct ? " (learned consumer)" : "",
                  list);
    }
    return true;
  }

  struct ColorClearEDRAM4 {
    struct Run {
      Image* owner;
      uint32_t first_local, count;
      VkRect2D area;
      uint32_t owner_local = 0;
      bool reassign = false;
    };
    std::vector<Run> runs;
    VkClearColorValue value{};
    Image* drawn = nullptr;
    uint64_t site = 0;
  };
  uint64_t edram4_color_consumer_uses_ = 0, edram4_color_consumer_tiles_ = 0, edram4_alias_by_shape_ = 0;
  bool PlanClearColor0EDRAM4(const SubmissionDraw& p, ColorClearEDRAM4& plan) {
    static const bool on =
        banjo::EnhancementActive(banjo::EnhancementGroup::kNonCpu, REXCVAR_GET(banjo_gpu_edram4_clear_color0));
    if (!on || !p.edram_overwrite_color0 || !p.edram_overwrite_rect || p.banjo_clear_own_surface) return false;
    const uint32_t* r = p.registers;
    const uint32_t info = r[gr::XE_GPU_REG_RB_COLOR_INFO];
    if (((info >> 16) & 0xF) != 0) return false;
    for (uint32_t c = 0; c < 4; ++c) {
      const float v = (*p.edram_overwrite_color0)[c];
      if (std::isnan(v)) return false;
      const double f = double(std::clamp(v, 0.0f, 1.0f)) * 255.0;
      if (std::abs(f - std::floor(f) - 0.5) < 1.0 / 1024.0) return false;
      plan.value.float32[c] = float(std::lround(f)) / 255.0f;
    }
    if (!Record()) return false;
    Image* drawn = GetTarget(info & 0xFFF, 0, r[gr::XE_GPU_REG_RB_SURFACE_INFO] & 0x3FFF);
    if (!drawn || drawn->edram_depth || drawn->edram_64bpp || drawn->guest_width || drawn->guest_height ||
        drawn->raster_grid_x || drawn->format != VK_FORMAT_R8G8B8A8_UNORM) return false;
    const auto& o = *p.edram_overwrite_rect;
    const uint32_t tw = 80u >> drawn->edram_msaa_x, th = 16u >> drawn->edram_msaa_y;
    if (o[0] < 0 || o[1] < 0 || o[0] % tw || o[1] % th || o[2] % tw || o[3] % th || o[2] <= o[0] ||
        o[3] <= o[1] || uint32_t(o[2]) > drawn->width || uint32_t(o[3]) > drawn->height) return false;
    const uint32_t pitch_tiles = PitchTilesEDRAM(*drawn);
    if (!pitch_tiles) return false;
    static const bool consumer_key =
        banjo::EnhancementActive(banjo::EnhancementGroup::kNonCpu, REXCVAR_GET(banjo_gpu_edram4_color_consumer));
    if (consumer_key && me::native::AbOn(5)) {
      plan.site = SiteClear(drawn, edram4_cleared_in_frame_[drawn]++) ^ 0x8000000000000000ull;
      const auto it = edram4_consumer_.find(plan.site);
      Image* c = it != edram4_consumer_.end() && it->second.confidence >= 2 ? it->second.view : nullptr;
      const bool c_ok = c && c != drawn && c->image != drawn->image && !c->edram_depth && !c->edram_64bpp &&
          c->format == VK_FORMAT_R8G8B8A8_UNORM && c->edram_format == 0 && c->prepared && !c->invalid_content &&
          !c->guest_width && !c->guest_height && !c->raster_grid_x &&
          me::native::IsSingleSample(uint32_t(c->sample_count));
      const uint32_t cp = c_ok ? PitchTilesEDRAM(*c) : 0;
      const uint32_t cw = c_ok ? 80u >> c->edram_msaa_x : 0, ch = c_ok ? 16u >> c->edram_msaa_y : 0;
      if (cp && !(c->width % cw)) {
        bool direct = true;
        const uint32_t tx_end = uint32_t(o[2]) / tw;
        for (uint32_t ty = uint32_t(o[1]) / th; direct && ty < uint32_t(o[3]) / th; ++ty) {
          for (uint32_t tx = uint32_t(o[0]) / tw; tx < tx_end;) {
            const uint32_t local = ty * pitch_tiles + tx;
            const uint32_t lc = (drawn->edram_base + local - c->edram_base) & 2047u;
            uint32_t count = 1;
            while (tx + count < tx_end && (lc % cp) + count < cp) ++count;
            const uint32_t x = (lc % cp) * cw, y = (lc / cp) * ch, width = cw * count;
            if (x >= c->width || y >= c->height || width > c->width - x || ch > c->height - y) {
              direct = false;
              break;
            }
            plan.runs.push_back({c, local, count, {{int32_t(x), int32_t(y)}, {width, ch}}, lc, true});
            tx += count;
          }
        }
        if (direct) {
          plan.drawn = drawn;
          return true;
        }
        plan.runs.clear();
      }
    }
    for (uint32_t ty = uint32_t(o[1]) / th; ty < uint32_t(o[3]) / th; ++ty) {
      for (uint32_t tx = uint32_t(o[0]) / tw; tx < uint32_t(o[2]) / tw;) {
        const uint32_t local = ty * pitch_tiles + tx;
        const auto owner = owners_tiles_edram4_[(drawn->edram_base + local) & 2047u];
        Image* w = owner.image;
        if (!w || w == drawn || w->image == drawn->image || w->edram_depth || w->edram_64bpp ||
            w->format != VK_FORMAT_R8G8B8A8_UNORM || w->edram_format != 0 || !w->prepared || w->invalid_content ||
            w->guest_width || w->guest_height || w->raster_grid_x ||
            !me::native::IsSingleSample(uint32_t(w->sample_count))) return false;
        const uint32_t wp = PitchTilesEDRAM(*w);
        const uint32_t ww = 80u >> w->edram_msaa_x, wh = 16u >> w->edram_msaa_y;
        if (!wp || w->width % ww) return false;
        uint32_t count = 1;
        while (tx + count < uint32_t(o[2]) / tw && (owner.tile_local % wp) + count < wp) {
          const auto next = owners_tiles_edram4_[(drawn->edram_base + local + count) & 2047u];
          if (next.image != w || next.tile_local != owner.tile_local + count) break;
          ++count;
        }
        const uint32_t x = (owner.tile_local % wp) * ww, y = (owner.tile_local / wp) * wh, width = ww * count;
        if (x >= w->width || y >= w->height || width > w->width - x || wh > w->height - y) return false;
        plan.runs.push_back({w, local, count, {{int32_t(x), int32_t(y)}, {width, wh}}});
        tx += count;
      }
    }
    plan.drawn = drawn;
    return !plan.runs.empty();
  }
  bool CommitClearColor0EDRAM4(const ColorClearEDRAM4& plan) {
    struct Area {
      Image* w;
      VkRect2D rect;
    };
    std::vector<Area> areas;
    for (const auto& run : plan.runs) {
      if (!areas.empty() && areas.back().w == run.owner && areas.back().rect.offset.x == run.area.offset.x &&
          areas.back().rect.extent.width == run.area.extent.width &&
          areas.back().rect.offset.y + int32_t(areas.back().rect.extent.height) == run.area.offset.y) {
        areas.back().rect.extent.height += run.area.extent.height;
      } else {
        areas.push_back({run.owner, run.area});
      }
    }
    draws_->FinishPass();
    if (!Record()) return false;
    for (const auto& a : areas) {
      Prepare(*a.w);
      if (!a.w->prepared || !RestoreContent(*a.w)) return false;
      ForgetClear(*a.w);
    }
    BarrierAroundClearEDRAM4();
    for (const auto& a : areas)
      if (!draws_->ClearColorInPass(commands_work_, *a.w, plan.value, a.rect)) return false;
    BarrierAroundClearEDRAM4();
    bool to_consumer = false;
    for (const auto& run : plan.runs) {
      for (uint32_t i = 0; i < run.count; ++i) {
        const uint32_t physical = (plan.drawn->edram_base + run.first_local + i) & 2047u;
        auto& d = owners_tiles_edram4_[physical];
        DropSplitEDRAM4(physical);
        if (run.reassign) {
          d = {run.owner, uint16_t((run.owner_local + i) & 2047u), 0};
          ++edram4_epoch_;
        }
        d.version = ++edram4_version_;
        if (plan.site) edram4_stamps_[physical] = {plan.site, d.version};
      }
      edram4_redirected_color0_tiles_ += run.count;
      if (run.reassign) {
        to_consumer = true;
        edram4_color_consumer_tiles_ += run.count;
      }
    }
    if (to_consumer) ++edram4_color_consumer_uses_;
    edram4_redirected_color0_areas_ += areas.size();
    return true;
  }
  uint64_t edram4_redirected_color0_tiles_ = 0, edram4_redirected_color0_areas_ = 0;

  bool RedirectClearStencilEDRAM4(const SubmissionDraw& p) {
    if (!REXCVAR_GET(masseffect_native_edram4_clear_stencil) || !p.registers || !p.edram_stencil_replace_rect ||
        !draws_) return false;
    const uint32_t* r = p.registers;
    const uint32_t mode = r[gr::XE_GPU_REG_RB_MODECONTROL] & 7;
    const uint32_t dc = r[gr::XE_GPU_REG_RB_DEPTHCONTROL];
    if (mode != 5 && !(mode == uint32_t(xenos::EdramMode::kColorDepth) && !r[gr::XE_GPU_REG_RB_COLOR_MASK]))
      return false;
    if (!(dc & 1) || (dc & 6)) return false;
    const auto value_for = [](uint32_t zpass, uint32_t refmask) -> int32_t {
      return zpass == 2 ? int32_t(refmask & 0xFFu) : zpass == 1 ? 0 : -1;
    };
    const int32_t value = value_for((dc >> 14) & 7, r[gr::XE_GPU_REG_RB_STENCILREFMASK]);
    if (value < 0) return false;
    if ((dc & 0x80) && value_for((dc >> 26) & 7, r[gr::XE_GPU_REG_RB_STENCILREFMASK_BF]) != value) return false;
    const uint32_t info = r[gr::XE_GPU_REG_RB_DEPTH_INFO];
    const uint32_t pitch = r[gr::XE_GPU_REG_RB_SURFACE_INFO] & 0x3FFF;
    if (!Record()) return false;
    Image* drawn = GetDepth(info & 0xFFF, (info >> 16) & 1, pitch);
    if (!drawn || drawn->guest_width || drawn->guest_height || drawn->raster_grid_x) return false;
    const auto& o = *p.edram_stencil_replace_rect;
    const uint32_t tw = 80u >> drawn->edram_msaa_x, th = 16u >> drawn->edram_msaa_y;
    if (o[0] < 0 || o[1] < 0 || o[2] <= o[0] || o[3] <= o[1] || o[0] % tw || o[1] % th || o[2] % tw ||
        o[3] % th || uint32_t(o[2]) > drawn->width || uint32_t(o[3]) > drawn->height) {
      ++edram4_stencil_redirected_no_;
      return false;
    }
    const uint32_t pitch_tiles = PitchTilesEDRAM(*drawn);
    if (!HealSplitsInRangeEDRAM4(*drawn, 0, pitch_tiles * ((uint32_t(o[3]) + th - 1) / th), "stencil clear in its owner"))
      return false;
    struct Region { Image* owner; uint32_t first_local, owner_local, count; VkRect2D area; };
    std::vector<Region> regions;
    for (uint32_t ty = uint32_t(o[1]) / th; ty < uint32_t(o[3]) / th; ++ty) {
      for (uint32_t tx = uint32_t(o[0]) / tw; tx < uint32_t(o[2]) / tw;) {
        const uint32_t local = ty * pitch_tiles + tx;
        const auto owner = owners_tiles_edram4_[(drawn->edram_base + local) & 2047u];
        Image* w = owner.image;
        if (!w || w == drawn || !w->edram_depth || w->edram_64bpp || w->guest_width || w->guest_height ||
            w->image == drawn->image || !w->prepared || w->invalid_content ||
            !me::native::IsSingleSample(uint32_t(w->sample_count))) {
          ++edram4_stencil_redirected_no_;
          ++edram4_stencil_no_reasons_[!w ? std::string("no owner") : w == drawn ? std::string("drawn view owns")
              : fmt::format("owner {}{:03X}/f{}:{}x{}:mx{}my{} samples{}", w->edram_depth ? "D" : "C",
                            w->edram_base, w->edram_format, w->width, w->height, w->edram_msaa_x, w->edram_msaa_y,
                            uint32_t(w->sample_count))];
          return false;
        }
        const uint32_t wp = PitchTilesEDRAM(*w);
        const uint32_t ww = 80u >> w->edram_msaa_x, wh = 16u >> w->edram_msaa_y;
        if (!wp || w->width % ww) { ++edram4_stencil_redirected_no_; return false; }
        uint32_t count = 1;
        while (tx + count < uint32_t(o[2]) / tw && (owner.tile_local % wp) + count < wp) {
          const auto n = owners_tiles_edram4_[(drawn->edram_base + local + count) & 2047u];
          if (n.image != w || n.tile_local != owner.tile_local + count) break;
          ++count;
        }
        const uint32_t x = (owner.tile_local % wp) * ww << w->raster_grid_x;
        const uint32_t y = (owner.tile_local / wp) * wh;
        const uint32_t width = (ww * count) << w->raster_grid_x;
        if (x >= w->width || y >= w->height || width > w->width - x || wh > w->height - y) {
          ++edram4_stencil_redirected_no_;
          return false;
        }
        regions.push_back({w, local, uint32_t(owner.tile_local), count, {{int32_t(x), int32_t(y)}, {width, wh}}});
        tx += count;
      }
    }
    if (regions.empty()) return false;
    draws_->FinishPass();
    if (!Record()) return false;
    for (const auto& region : regions) {
      Image& w = *region.owner;
      ForgetClear(w);
      BarrierAroundClearEDRAM4();
      if (!draws_->ClearStencilInPass(commands_work_, w, uint32_t(value), region.area))
        return FailureEDRAM4("redirected stencil clear failed", *drawn, &w);
      BarrierAroundClearEDRAM4();
      StencilRealEDRAM4(w, region.owner_local, region.count);
      w.edram4_bits_stencil |= uint8_t(value);
      for (uint32_t i = 0; i < region.count; ++i)
        owners_tiles_edram4_[(drawn->edram_base + region.first_local + i) & 2047u].version = ++edram4_version_;
      edram4_stencil_redirected_tiles_ += region.count;
    }
    ++edram4_stencil_redirected_;
    return true;
  }

  bool FetchStencilDeferredEDRAM4(Image& view, uint32_t start, uint32_t count) {
    const auto it = edram4_stencil_source_.find(&view);
    if (it == edram4_stencil_source_.end()) return true;
    for (uint32_t i = 0; i < count;) {
      const SourceStencil f = it->second[(start + i) & 2047u];
      if (!f.image) { ++i; continue; }
      uint32_t n = 1;
      while (i + n < count) {
        const SourceStencil g = it->second[(start + i + n) & 2047u];
        if (g.image != f.image || g.tile != ((f.tile + n) & 2047u)) break;
        ++n;
      }
      Image& src_data = *const_cast<Image*>(f.image);
      edram4_import_stencil_only_ = true;
      const bool ok = src_data.prepared && ImportColorDepthEDRAM4(src_data, view, f.tile, (start + i) & 2047u, n);
      edram4_import_stencil_only_ = false;
      if (!ok) return FailureEDRAM4("deferred stencil fetch failed", view, &src_data);
      StencilRealEDRAM4(view, start + i, n);
      ++edram4_stencil_fetched_;
      edram4_stencil_fetched_tiles_ += n;
      i += n;
    }
    return true;
  }

  bool FetchStencilPartialEDRAM4(Image& view, const VkRect2D& replaced, const VkRect2D& area) {
    const auto it = edram4_stencil_source_.find(&view);
    if (it == edram4_stencil_source_.end()) return true;
    ++partial_draws_;
    RangeTiles4 rt;
    if (RangeTilesEDRAM4(view, area, rt)) {
      const uint32_t tw = 80u >> (uint32_t(view.edram_64bpp) + view.edram_msaa_x), th = 16u >> view.edram_msaa_y;
      const auto partial = [&](uint32_t tx, uint32_t ty) {
        const uint32_t t = ty * rt.pitch + tx;
        if (t >= 2048 || !it->second[t].image) return false;
        bool whole = false;
        TileUsedEDRAM4(view, t, replaced, &whole);
        return !whole;
      };
      std::vector<std::array<uint32_t, 4>> rects;
      for (uint32_t ty = rt.ty0; ty < rt.ty1; ++ty) {
        for (uint32_t tx = rt.tx0; tx < rt.tx1;) {
          if (!partial(tx, ty)) { ++tx; continue; }
          uint32_t end = tx + 1;
          while (end < rt.tx1 && partial(end, ty)) ++end;
          bool merged = false;
          for (auto& q : rects)
            if (q[3] == ty && q[0] == tx && q[1] == end) { q[3] = ty + 1; merged = true; break; }
          if (!merged) rects.push_back({tx, end, ty, ty + 1});
          tx = end;
        }
      }
      for (const auto& q : rects) {
        const uint32_t first = q[2] * rt.pitch + q[0], last = (q[3] - 1) * rt.pitch + q[1] - 1;
        const SourceStencil f = it->second[first & 2047u];
        bool one = f.image != nullptr && last < 2048;
        for (uint32_t ty = q[2]; ty < q[3] && one; ++ty)
          for (uint32_t tx = q[0]; tx < q[1] && one; ++tx) {
            const uint32_t t = ty * rt.pitch + tx;
            const SourceStencil g = it->second[t & 2047u];
            one = g.image == f.image && g.tile == ((f.tile + (t - first)) & 2047u);
          }
        if (!one) {
          ++partial_fallback_;
          for (uint32_t ty = q[2]; ty < q[3]; ++ty)
            for (uint32_t tx = q[0]; tx < q[1]; ++tx)
              if (!FetchStencilDeferredEDRAM4(view, ty * rt.pitch + tx, 1)) return false;
          continue;
        }
        Image& src_data = *const_cast<Image*>(f.image);
        const VkRect2D clip = RasterArea(view, VkRect2D{{int32_t(q[0] * tw), int32_t(q[2] * th)},
                                                         {(q[1] - q[0]) * tw, (q[3] - q[2]) * th}});
        edram4_import_stencil_only_ = true;
        edram4_import_clip_ = clip;
        const bool ok = src_data.prepared && ImportColorDepthEDRAM4(src_data, view, f.tile, first, last - first + 1);
        edram4_import_clip_.reset();
        edram4_import_stencil_only_ = false;
        if (!ok) return FailureEDRAM4("deferred stencil fetch (partial tiles) failed", view, &src_data);
        for (uint32_t ty = q[2]; ty < q[3]; ++ty) StencilRealEDRAM4(view, ty * rt.pitch + q[0], q[1] - q[0]);
        ++edram4_stencil_fetched_;
        edram4_stencil_fetched_tiles_ += (q[1] - q[0]) * (q[3] - q[2]);
        ++partial_strips_;
        partial_tiles_ += (q[1] - q[0]) * (q[3] - q[2]);
      }
    }
    for (const SourceStencil& g : it->second) partial_left_ += g.image ? 1 : 0;
    return true;
  }

  bool EdramMemoKey(const SubmissionDraw& p, std::array<uint32_t, 14>& key) const {
    if (!p.registers || !p.vs || p.edram_bounds_rect || p.edram_overwrite_rect || p.edram_overwrite_rect_count ||
        p.edram_stencil_replace_rect || p.edram_stencil_clear.eligible)
      return false;
    const uint32_t* r = p.registers;
    key = {r[gr::XE_GPU_REG_RB_MODECONTROL], r[gr::XE_GPU_REG_PA_SC_WINDOW_SCISSOR_TL],
           r[gr::XE_GPU_REG_PA_SC_WINDOW_SCISSOR_BR], r[gr::XE_GPU_REG_PA_SC_WINDOW_OFFSET],
           r[gr::XE_GPU_REG_RB_SURFACE_INFO], r[gr::XE_GPU_REG_RB_DEPTHCONTROL], r[gr::XE_GPU_REG_RB_DEPTH_INFO],
           r[gr::XE_GPU_REG_RB_COLOR_MASK], r[kDiagRegsColorInfo[0]], r[kDiagRegsColorInfo[1]],
           r[kDiagRegsColorInfo[2]], r[kDiagRegsColorInfo[3]], r[gr::XE_GPU_REG_RB_STENCILREFMASK],
           r[gr::XE_GPU_REG_RB_STENCILREFMASK_BF]};
    return true;
  }

  bool EdramMemoStillFast(const EdramDrawMemo& m) const {
    if (!recording_) return false;
    const uint32_t dc = m.key[5];
    for (uint32_t slot = 0; slot < 5; ++slot) {
      if (!(m.plan.active_mask & (1u << slot))) continue;
      const Image* image = m.images[slot];
      if (!image || !image->prepared || image->invalid_content) return false;
      if (image->edram4_epoch != edram4_epoch_) return false;
      if (!ContainsRect(image->edram4_own, RasterArea(*image, m.area))) return false;
      if (slot == 0 && (dc & 1) && !image->edram4_usa_stencil) return false;
    }
    return true;
  }

  void EdramMemoApply(const EdramDrawMemo& m) {
    edram4_cuts_extra_.clear();
    edram4_stencil_replacement_.reset();
    edram4_submission_ = nullptr;
    edram4_draw_images_ = m.images;
    edram4_draw_writes_ = m.writes;
    if (m.skipped_mode) return;
    edram4_draw_writes_stencil_ = m.writes_stencil;
    edram4_draw_area_ = m.area;
    edram4_draw_plan_ = m.plan;
    depth_raster_grid_eligible_ = m.depth_raster_grid_eligible;
    edram4_reason_ = 0;
    edram4_slot_ = m.last_slot;
  }

  static bool SameRect(const VkRect2D& a, const VkRect2D& b) {
    return a.offset.x == b.offset.x && a.offset.y == b.offset.y && a.extent.width == b.extent.width &&
           a.extent.height == b.extent.height;
  }
  static bool SamePlan(const me::native::EdramBoundPlan& a, const me::native::EdramBoundPlan& b) {
    return a.valid == b.valid && a.requested_mask == b.requested_mask && a.active_mask == b.active_mask &&
           a.suppressed_mask == b.suppressed_mask && a.pitch_tiles_at_32bpp == b.pitch_tiles_at_32bpp &&
           a.length_tiles == b.length_tiles && a.sorted_slots == b.sorted_slots && a.count == b.count;
  }

  bool EdramMemoCheck(const SubmissionDraw& p, const EdramDrawMemo& m) {
    const uint64_t sync_before = edram4_sync_calls_, fetched_before = edram4_stencil_fetched_;
    const uint64_t late_before = edram4_stencil_late_, epoch_before = edram4_epoch_;
    const uint64_t serial_before = edram4_stencil_sources_serial_;
    const bool ok = PrepareDrawEDRAM4(p);
    ++edram4_memo_checked_;
    const char* diff = nullptr;
    if (!ok) diff = "the full path failed";
    else if (edram4_sync_calls_ != sync_before) diff = "a synchronization left its fast path";
    else if (edram4_stencil_fetched_ != fetched_before || edram4_stencil_late_ != late_before) diff = "stencil work";
    else if (edram4_epoch_ != epoch_before || edram4_stencil_sources_serial_ != serial_before) diff = "ownership changed";
    else if (edram4_draw_images_ != m.images || edram4_draw_writes_ != m.writes) diff = "images or writes";
    else if (!m.skipped_mode &&
             (edram4_draw_writes_stencil_ != m.writes_stencil || !SameRect(edram4_draw_area_, m.area) ||
              !SamePlan(edram4_draw_plan_, m.plan) || depth_raster_grid_eligible_ != m.depth_raster_grid_eligible ||
              edram4_slot_ != m.last_slot))
      diff = "area, plan or stencil";
    if (diff) {
      ::me::native::VerifyDifference();
      REXLOG_ERROR("[native] DIFFERENCE: EDRAM draw memo ({}) at draw {}; banjo_ring_edram_memo off for the session",
                   diff, draws_ ? draws_->Drawn() : 0);
      edram4_memo_on_ = false;
      edram4_memo_.valid = false;
    }
    return ok;
  }

  bool PrepareDrawEDRAM4Memo(const SubmissionDraw& p) {
    static const bool active =
        banjo::EnhancementActive(banjo::EnhancementGroup::kCpu, REXCVAR_GET(banjo_ring_edram_memo));
    static const bool verify_all = REXCVAR_GET(banjo_cpu_verify);
    std::array<uint32_t, 14> key;
    EdramDrawMemo& m = edram4_memo_;
    edram4_split_pending_.clear();
    if (!active || !edram4_memo_on_ || !REXCVAR_GET(masseffect_native_edram4_fast) ||
        ::me::native::g_ab_off_target.load(std::memory_order_relaxed) == 2 ||
        TraceTileEDRAM4() != UINT32_MAX || !EdramMemoKey(p, key)) {
      m.valid = false;
      ++edram4_memo_ineligible_;
      return PrepareDrawEDRAM4(p);
    }
    const bool ps_null = !p.ps;
    const uint32_t ps_outputs = p.ps ? (p.ps->outputs & 15u) : 0u;
    const int64_t used = p.edram_used_height_estimate ? int64_t(*p.edram_used_height_estimate) : -1;
    if (m.valid && m.key == key && m.ps_null == ps_null && m.ps_outputs == ps_outputs && m.used_height == used &&
        m.stencil_serial == edram4_stencil_sources_serial_ && (m.skipped_mode || EdramMemoStillFast(m))) {
      ++edram4_memo_hits_;
      if (edram4_memo_checks_left_ > 0 || verify_all) {
        if (edram4_memo_checks_left_ > 0) --edram4_memo_checks_left_;
        return EdramMemoCheck(p, m);
      }
      EdramMemoApply(m);
      return true;
    }
    ++edram4_memo_misses_;
    const bool ok = PrepareDrawEDRAM4(p);
    if (!ok) {
      m.valid = false;
      return false;
    }
    const uint32_t mode = key[0] & 7;
    m.valid = true;
    m.key = key;
    m.ps_null = ps_null;
    m.ps_outputs = ps_outputs;
    m.used_height = used;
    m.stencil_serial = edram4_stencil_sources_serial_;
    m.skipped_mode = mode != uint32_t(xenos::EdramMode::kColorDepth) && mode != 5;
    m.images = edram4_draw_images_;
    m.writes = edram4_draw_writes_;
    m.writes_stencil = edram4_draw_writes_stencil_;
    m.depth_raster_grid_eligible = depth_raster_grid_eligible_;
    m.area = edram4_draw_area_;
    m.plan = edram4_draw_plan_;
    m.last_slot = edram4_slot_;
    return true;
  }

  bool PrepareDrawEDRAM4(const SubmissionDraw& p) {
    edram4_cuts_extra_.clear();
    edram4_stencil_replacement_.reset();
    edram4_split_pending_.clear();
    struct Clean {
      TargetsVulkan* d;
      ~Clean() { d->edram4_cuts_extra_.clear(); d->edram4_stencil_replacement_.reset(); d->edram4_submission_ = nullptr; }
    } clean{this};
    edram4_draw_images_.fill(nullptr);
    edram4_draw_writes_.fill(false);
    if (!p.registers || !p.vs) return false;
    const uint32_t* r = p.registers;
    const uint32_t mode = r[gr::XE_GPU_REG_RB_MODECONTROL] & 7;
    if (mode != uint32_t(xenos::EdramMode::kColorDepth) && mode != 5) return true;
    const uint32_t tl = r[gr::XE_GPU_REG_PA_SC_WINDOW_SCISSOR_TL];
    const uint32_t br = r[gr::XE_GPU_REG_PA_SC_WINDOW_SCISSOR_BR];
    const uint32_t window = r[gr::XE_GPU_REG_PA_SC_WINDOW_OFFSET];
    const int32_t wx = (tl >> 31) ? 0 : int32_t(window << 17) >> 17;
    const int32_t wy = (tl >> 31) ? 0 : int32_t((window >> 16) << 17) >> 17;
    const int32_t x0 = std::max(0, int32_t(tl & 0x3FFF) + wx);
    const int32_t y0 = std::max(0, int32_t((tl >> 16) & 0x3FFF) + wy);
    const int32_t x1 = std::max(x0, int32_t(br & 0x3FFF) + wx);
    const int32_t y1 = std::max(y0, int32_t((br >> 16) & 0x3FFF) + wy);
    edram4_draw_area_ = {{x0, y0}, {uint32_t(x1 - x0), uint32_t(y1 - y0)}};
    if ((p.edram_bounds_rect || p.edram_overwrite_rect) && REXCVAR_GET(masseffect_native_edram4_area_rect)) {
      const auto& o = p.edram_bounds_rect ? *p.edram_bounds_rect : *p.edram_overwrite_rect;
      const int32_t ax0 = std::max(x0, o[0]), ay0 = std::max(y0, o[1]);
      const int32_t ax1 = std::max(ax0, std::min(x1, o[2])), ay1 = std::max(ay0, std::min(y1, o[3]));
      edram4_draw_area_ = {{ax0, ay0}, {uint32_t(ax1 - ax0), uint32_t(ay1 - ay0)}};
    }
    me::native::EdramBoundRequest request;
    request.pitch_pixels = r[gr::XE_GPU_REG_RB_SURFACE_INFO] & 0x3FFF;
    request.msaa = msaa_edram_actual_;
    request.used_height_pixels = std::min(uint32_t(y1), kMaxTargetHeight);
    if (p.edram_used_height_estimate)
      request.used_height_pixels = std::min(request.used_height_pixels, *p.edram_used_height_estimate);
    const uint32_t dc = r[gr::XE_GPU_REG_RB_DEPTHCONTROL];
    request.depth_used = (dc & 3) != 0;
    request.views[0].base = r[gr::XE_GPU_REG_RB_DEPTH_INFO] & 0xFFF;
    const uint32_t mask = r[gr::XE_GPU_REG_RB_COLOR_MASK];
    for (uint32_t i = 0; i < 4; ++i) {
      const uint32_t info = r[kDiagRegsColorInfo[i]];
      request.views[i + 1] = {info & 0xFFF,
          xenos::IsColorRenderTargetFormat64bpp(xenos::ColorRenderTargetFormat((info >> 16) & 15))};
      if (mode == uint32_t(xenos::EdramMode::kColorDepth) && p.ps && (p.ps->outputs & (1u << i)))
        request.normalized_color_mask |= uint16_t(mask & (15u << (i * 4)));
    }
    depth_raster_grid_eligible_ = request.depth_used && !request.normalized_color_mask;
    edram4_draw_plan_ = me::native::PlanEdramBoundRanges(request);
    if (!edram4_draw_plan_.valid) {
      ::g_banjo_last_reject_cause = 9002;
      if (banjo_plan_failures_++ < 12)
        REXLOG_INFO("[native] EDRAM4 plan invalid: pitch {} msaa {} used height {} (scissor {},{}-{},{} window {:08X}"
                    " est {}) depth base {} used {} color base {} mask {:04X}", request.pitch_pixels, request.msaa,
                    request.used_height_pixels, x0, y0, x1, y1, window,
                    p.edram_used_height_estimate ? int(*p.edram_used_height_estimate) : -1, request.views[0].base,
                    request.depth_used, request.views[1].base, request.normalized_color_mask);
      return false;
    }
    if (!Record()) return false;
    for (uint32_t slot = 0; slot < 5; ++slot) {
      if (!(edram4_draw_plan_.active_mask & (1u << slot))) continue;
      const uint32_t info = slot ? r[kDiagRegsColorInfo[slot - 1]] : r[gr::XE_GPU_REG_RB_DEPTH_INFO];
      Image* image = slot ? GetTarget(info & 0xFFF, (info >> 16) & 15, request.pitch_pixels)
                             : GetDepth(info & 0xFFF, (info >> 16) & 1, request.pitch_pixels);
      edram4_reason_ = 0;
      edram4_submission_ = &p;
      edram4_slot_ = slot;
      if (!image) { ::g_banjo_last_reject_cause = 9004; return false; }
      if (slot == 0 && (dc & 1) && !image->edram4_usa_stencil) {
        image->edram4_usa_stencil = true;
        if (StencilDeferredEDRAM4(*image, 0, 2048)) ++edram4_stencil_late_;
      }
      if (edram4_traces_ < 60)
        edram4_draw_desc_ = Edram4DrawDesc(uint32_t(slot),
            p.vs ? int(p.vs->number) : -1, p.ps ? int(p.ps->number) : -1,
            r[gr::XE_GPU_REG_VGT_DRAW_INITIATOR] & 63, r[gr::XE_GPU_REG_VGT_DRAW_INITIATOR] >> 16, dc,
            r[gr::XE_GPU_REG_PA_CL_CLIP_CNTL], r[gr::XE_GPU_REG_PA_CL_VTE_CNTL], r[gr::XE_GPU_REG_RB_COLOR_MASK],
            r[gr::XE_GPU_REG_RB_BLENDCONTROL0], edram4_draw_area_.offset.x, edram4_draw_area_.offset.y,
            edram4_draw_area_.extent.width, edram4_draw_area_.extent.height, p.edram_overwrite_slots,
            p.edram_used_height_estimate ? int(*p.edram_used_height_estimate) : -1);
      edram4_stencil_replacement_.reset();
      if (slot == 0 && p.edram_stencil_replace_rect && REXCVAR_GET(masseffect_native_edram4_stencil_lazy)) {
        const auto& sr = *p.edram_stencil_replace_rect;
        edram4_stencil_replacement_ = RasterArea(*image, VkRect2D{{sr[0], sr[1]},
            {uint32_t(sr[2] - sr[0]), uint32_t(sr[3] - sr[1])}});
      }
      edram4_cuts_extra_.clear();
      for (uint32_t k = 0; k < p.edram_overwrite_rect_count && k < p.edram_overwrite_rects.size(); ++k) {
        const auto& q = p.edram_overwrite_rects[k];
        edram4_cuts_extra_.push_back(RasterArea(*image, VkRect2D{{q[0], q[1]},
            {uint32_t(q[2] - q[0]), uint32_t(q[3] - q[1])}}));
      }
      if (p.edram_overwrite_rect && (p.edram_overwrite_slots & (1u << slot))) {
        const auto& o = *p.edram_overwrite_rect;
        const VkRect2D overwritten = RasterArea(*image, VkRect2D{{o[0], o[1]},
            {uint32_t(o[2] - o[0]), uint32_t(o[3] - o[1])}});
        if (!SynchronizeEDRAM4(*image, RasterArea(*image, edram4_draw_area_),
                               edram4_draw_plan_.length_tiles[slot], true, 0, &overwritten))
          return false;
        ++edram4_overwrites_;
      } else if (!SynchronizeEDRAM4(*image, RasterArea(*image, edram4_draw_area_),
                                    edram4_draw_plan_.length_tiles[slot])) {
        ::g_banjo_last_reject_cause = 9005;
        return false;
      }
      edram4_cuts_extra_.clear();
      edram4_stencil_replacement_.reset();
      if (slot == 0 && (dc & 1)) {
        std::optional<VkRect2D> replacement;
        if (p.edram_stencil_replace_rect) {
          const auto& sr = *p.edram_stencil_replace_rect;
          replacement = RasterArea(*image, VkRect2D{{sr[0], sr[1]},
              {uint32_t(sr[2] - sr[0]), uint32_t(sr[3] - sr[1])}});
          for (uint32_t t = 0; t < edram4_draw_plan_.length_tiles[0] && t < 2048; ++t) {
            bool whole = false;
            if (TileUsedEDRAM4(*image, t, *replacement, &whole) && whole) StencilRealEDRAM4(*image, t, 1);
          }
        }
        if (replacement && StencilClearPartial()) {
          if (!FetchStencilPartialEDRAM4(*image, *replacement, RasterArea(*image, edram4_draw_area_))) return false;
        } else if (!FetchStencilDeferredEDRAM4(*image, 0, edram4_draw_plan_.length_tiles[0])) {
          return false;
        }
      }
      edram4_draw_images_[slot] = image;
      const uint32_t front = r[gr::XE_GPU_REG_RB_STENCILREFMASK];
      const uint32_t back = (dc & 0x80) ? r[gr::XE_GPU_REG_RB_STENCILREFMASK_BF] : front;
      const bool front_writes = ((front >> 16) & 255u) &&
          (((dc >> 11) & 7) || ((dc >> 14) & 7) || ((dc >> 17) & 7));
      const bool back_writes = ((back >> 16) & 255u) && ((dc & 0x80)
          ? (((dc >> 23) & 7) || ((dc >> 26) & 7) || ((dc >> 29) & 7)) : front_writes);
      edram4_draw_writes_[slot] = slot != 0 || ((dc & 6) == 6) ||
                                    ((dc & 1) && (front_writes || back_writes));
      if (slot == 0) edram4_draw_writes_stencil_ = (dc & 1) && (front_writes || back_writes);
      if (slot == 0 && (dc & 1)) {
        const auto bits_face = [](uint32_t refmask, uint32_t ops) -> uint8_t {
          const uint32_t ref = refmask & 255u, wmask = (refmask >> 16) & 255u;
          uint32_t b = 0;
          for (uint32_t k = 0; k < 3; ++k) {
            const uint32_t op = (ops >> (k * 3)) & 7u;
            if (op == 2) b |= ref & wmask;
            else if (op >= 3) b |= wmask;
          }
          return uint8_t(b);
        };
        image->edram4_bits_stencil |= bits_face(front, (dc >> 11) & 0x1FFu);
        if (dc & 0x80) image->edram4_bits_stencil |= bits_face(back, (dc >> 23) & 0x1FFu);
      }
    }
    const std::array<uint32_t, 18> trace_state{
        r[gr::XE_GPU_REG_RB_SURFACE_INFO], r[gr::XE_GPU_REG_RB_DEPTH_INFO], dc, mask,
        r[gr::XE_GPU_REG_PA_CL_CLIP_CNTL], r[gr::XE_GPU_REG_PA_CL_VTE_CNTL],
        r[gr::XE_GPU_REG_PA_CL_VPORT_YSCALE], r[gr::XE_GPU_REG_PA_CL_VPORT_YOFFSET],
        tl, br, window, r[gr::XE_GPU_REG_PA_SC_SCREEN_SCISSOR_TL],
        r[gr::XE_GPU_REG_PA_SC_SCREEN_SCISSOR_BR], request.used_height_pixels,
        r[gr::XE_GPU_REG_PA_SU_SC_MODE_CNTL], r[gr::XE_GPU_REG_PA_SU_VTX_CNTL],
        r[gr::XE_GPU_REG_RB_COLOR_INFO], mode};
    static uint64_t trace_state_frame = UINT64_MAX;
    static std::array<uint32_t, 18> last_trace_state{};
    if (DrawTouchesTraceTileEDRAM4() &&
        (trace_state_frame != trace_frame_ || last_trace_state != trace_state) &&
        TraceEventEDRAM4(TraceTileEDRAM4())) {
      trace_state_frame = trace_frame_;
      last_trace_state = trace_state;
      REXLOG_INFO("[native] EDRAM TILE TRACE draw-request frame={} nextDraw={} physical={} "
                  "vs={} ps={} surface={:08X} depthinfo={:08X} depthcontrol={:08X} colorMask={:08X} "
                  "clip={:08X} vte={:08X} yscale={:08X} yoffset={:08X} windowTL={:08X} "
                  "windowBR={:08X} windowOffset={:08X} screenTL={:08X} screenBR={:08X} usedHeight={} "
                  "suMode={:08X} vtxCntl={:08X}",
                  trace_frame_, draws_ ? draws_->Drawn() + 1 : 0,
                  TraceTileEDRAM4(), p.vs->number, p.ps ? int32_t(p.ps->number) : -1,
                  r[gr::XE_GPU_REG_RB_SURFACE_INFO], r[gr::XE_GPU_REG_RB_DEPTH_INFO], dc, mask,
                  r[gr::XE_GPU_REG_PA_CL_CLIP_CNTL], r[gr::XE_GPU_REG_PA_CL_VTE_CNTL],
                  r[gr::XE_GPU_REG_PA_CL_VPORT_YSCALE], r[gr::XE_GPU_REG_PA_CL_VPORT_YOFFSET],
                  tl, br, window, r[gr::XE_GPU_REG_PA_SC_SCREEN_SCISSOR_TL],
                  r[gr::XE_GPU_REG_PA_SC_SCREEN_SCISSOR_BR], request.used_height_pixels,
                  r[gr::XE_GPU_REG_PA_SU_SC_MODE_CNTL], r[gr::XE_GPU_REG_PA_SU_VTX_CNTL]);
    }
    return true;
  }

  static VkRect2D RasterArea(const ImageNative& image, VkRect2D area) {
    area.offset.x = int32_t(int64_t(area.offset.x) * (1u << image.raster_grid_x));
    area.extent.width *= 1u << image.raster_grid_x;
    return area;
  }

  static uint32_t PitchTilesEDRAM(const Image& image) {
    return me::native::EdramLayout(image.edram_msaa_x ? 2 : image.edram_msaa_y,
                                   image.edram_64bpp).pitch_tiles(image.width);
  }

  static void MergeRegionsCopy(std::vector<VkImageCopy>& regions) {
    if (regions.size() < 2) return;
    const auto per_row = [](const VkImageCopy& a, const VkImageCopy& b) {
      return std::tie(a.srcOffset.y, a.dstOffset.y, a.srcOffset.x) <
             std::tie(b.srcOffset.y, b.dstOffset.y, b.srcOffset.x);
    };
    std::sort(regions.begin(), regions.end(), per_row);
    std::vector<VkImageCopy> rows;
    rows.reserve(regions.size());
    for (const VkImageCopy& r : regions) {
      if (!rows.empty()) {
        VkImageCopy& u = rows.back();
        if (u.srcOffset.y == r.srcOffset.y && u.dstOffset.y == r.dstOffset.y &&
            u.extent.height == r.extent.height &&
            u.srcOffset.x + int32_t(u.extent.width) == r.srcOffset.x &&
            u.dstOffset.x + int32_t(u.extent.width) == r.dstOffset.x) {
          u.extent.width += r.extent.width;
          continue;
        }
      }
      rows.push_back(r);
    }
    std::sort(rows.begin(), rows.end(), [](const VkImageCopy& a, const VkImageCopy& b) {
      return std::tie(a.srcOffset.x, a.dstOffset.x, a.extent.width, a.srcOffset.y) <
             std::tie(b.srcOffset.x, b.dstOffset.x, b.extent.width, b.srcOffset.y);
    });
    regions.clear();
    for (const VkImageCopy& r : rows) {
      if (!regions.empty()) {
        VkImageCopy& u = regions.back();
        if (u.srcOffset.x == r.srcOffset.x && u.dstOffset.x == r.dstOffset.x &&
            u.extent.width == r.extent.width &&
            u.srcOffset.y + int32_t(u.extent.height) == r.srcOffset.y &&
            u.dstOffset.y + int32_t(u.extent.height) == r.dstOffset.y) {
          u.extent.height += r.extent.height;
          continue;
        }
      }
      regions.push_back(r);
    }
  }

  void ReportOverlapsEDRAM() {
    if (!overlaps_copies_ && !overlaps_conversions_) return;
    REXLOG_INFO("[native] EDRAM overlap sync: {} copy batches, {} tiles in {} merged regions; "
                "{} format conversions over {} tiles",
                overlaps_copies_, overlaps_tiles_, overlaps_regions_, overlaps_conversions_,
                overlaps_tiles_converted_);
    overlaps_copies_ = overlaps_tiles_ = overlaps_regions_ = 0;
    overlaps_conversions_ = overlaps_tiles_converted_ = 0;
  }
  uint64_t overlaps_copies_ = 0, overlaps_tiles_ = 0, overlaps_regions_ = 0;
  uint64_t overlaps_conversions_ = 0, overlaps_tiles_converted_ = 0;

  void SynchronizeOverlapsEDRAM(uint32_t base, Image& target, const VkRect2D* area = nullptr) {
    if (!copy_image_ || !target.width || !target.height) return;
    constexpr uint32_t kTileWidth = xenos::kEdramTileWidthSamples;
    constexpr uint32_t kTileHeight = xenos::kEdramTileHeightSamples;
    constexpr uint32_t kTilesMask = xenos::kEdramTileCount - 1;
    const uint32_t pitch_target = PitchTilesEDRAM(target);
    const uint32_t tile_height_target = kTileHeight >> target.edram_msaa_y;
    const uint32_t rows_target = (target.height + tile_height_target - 1) / tile_height_target;
    const uint32_t tiles_target =
        std::min(pitch_target * rows_target, xenos::kEdramTileCount);
    const auto tile_used = [&](uint32_t tile) {
      if (!area) return true;
      if (!area->extent.width || !area->extent.height) return false;
      const uint32_t tile_width = kTileWidth >> (uint32_t(target.edram_64bpp) + target.edram_msaa_x);
      const uint32_t x = (tile % pitch_target) * tile_width;
      const uint32_t y = (tile / pitch_target) * tile_height_target;
      return x < target.width && y < target.height &&
          x < uint32_t(area->offset.x) + area->extent.width &&
          x + tile_width > uint32_t(area->offset.x) &&
          y < uint32_t(area->offset.y) + area->extent.height &&
          y + tile_height_target > uint32_t(area->offset.y);
    };
    std::unordered_map<Image*, std::vector<VkImageCopy>> per_source;
    struct ConversionRange {
      Image* source;
      uint32_t tile_source;
      uint32_t tile_target;
      uint32_t count;
    };
    std::vector<ConversionRange> conversions;
    uint32_t distinct_formats = 0;
    for (uint32_t tile_target = 0; tile_target < tiles_target; ++tile_target) {
      if (!tile_used(tile_target)) continue;
      OwnerTileEDRAM& owner = owners_tiles_edram_[(base + tile_target) & kTilesMask];
      if (!owner.image || owner.image == &target) continue;
      Image& source = *owner.image;
      if (source.format != target.format ||
          source.edram_format != target.edram_format ||
          source.edram_64bpp != target.edram_64bpp ||
          source.edram_msaa_x != target.edram_msaa_x ||
          source.edram_msaa_y != target.edram_msaa_y || !source.width || !source.height) {
        const uint32_t source_start = owner.tile_local;
        uint32_t count = 1;
        while (tile_target + count < tiles_target && tile_used(tile_target + count)) {
          OwnerTileEDRAM& next =
              owners_tiles_edram_[(base + tile_target + count) & kTilesMask];
          if (next.image != &source ||
              uint32_t(next.tile_local) != source_start + count) {
            break;
          }
          ++count;
        }
        conversions.push_back({&source, source_start, tile_target, count});
        distinct_formats += count;
        tile_target += count - 1;
        continue;
      }
      const uint32_t pitch_source = PitchTilesEDRAM(source);
      const uint32_t tile_width_source = kTileWidth >> (uint32_t(source.edram_64bpp) + source.edram_msaa_x);
      const uint32_t tile_width_target = kTileWidth >> (uint32_t(target.edram_64bpp) + target.edram_msaa_x);
      const uint32_t sx = (uint32_t(owner.tile_local) % pitch_source) * tile_width_source;
      const uint32_t sy = (uint32_t(owner.tile_local) / pitch_source) * (kTileHeight >> source.edram_msaa_y);
      const uint32_t dx = (tile_target % pitch_target) * tile_width_target;
      const uint32_t dy = (tile_target / pitch_target) * tile_height_target;
      if (sx >= source.width || sy >= source.height || dx >= target.width || dy >= target.height) continue;
      VkImageCopy region{};
      region.srcSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
      region.srcOffset = {int32_t(sx), int32_t(sy), 0};
      region.dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
      region.dstOffset = {int32_t(dx), int32_t(dy), 0};
      region.extent = {std::min(tile_width_target, std::min(source.width - sx, target.width - dx)),
                       std::min(tile_height_target, std::min(source.height - sy, target.height - dy)), 1};
      per_source[&source].push_back(region);
    }
    if (!per_source.empty()) {
      if (draws_) draws_->FinishPass();
      ForgetClear(target);
      BarrierBeforeCopyResolve();
      uint32_t regions_total = 0;
      for (auto& [source, regions] : per_source) {
        regions_total += uint32_t(regions.size());
        overlaps_tiles_ += regions.size();
        MergeRegionsCopy(regions);
        overlaps_regions_ += regions.size();
        copy_image_(commands_work_, source->image, VK_IMAGE_LAYOUT_GENERAL, target.image,
                       VK_IMAGE_LAYOUT_GENERAL, uint32_t(regions.size()), regions.data());
      }
      ++overlaps_copies_;
      BarrierAfterCopyResolve();
      const uint64_t label = (uint64_t(base) << 32) | uint32_t(target.format);
      if (overlaps_edram_recorded_.insert(label).second) {
        REXLOG_INFO("[native] targets: physical EDRAM base {:03X}: {} tiles from {} images",
                    base, regions_total, per_source.size());
      }
    }
    uint32_t tiles_converted = 0;
    bool conversion_failed = false;
    if (!conversions.empty()) {
      if (draws_) draws_->FinishPass();
      ForgetClear(target);
    }
    for (const ConversionRange& conversion : conversions) {
      ++overlaps_conversions_;
      overlaps_tiles_converted_ += conversion.count;
      if (ConvertAliasEDRAM(*conversion.source, target, conversion.tile_source,
                              conversion.tile_target, conversion.count)) {
        tiles_converted += conversion.count;
      } else {
        conversion_failed = true;
      }
    }
    if (distinct_formats) {
      const uint64_t label = (uint64_t(base) << 32) | 0xFFFFFFFFu;
      if (overlaps_edram_recorded_.insert(label).second) {
        REXLOG_INFO("[native] targets: physical EDRAM base {:03X}: {}/{} tiles converted between formats in {} ranges",
                    base, tiles_converted, distinct_formats, conversions.size());
      }
    }
    if (conversion_failed) {
      REXLOG_WARN("[native] targets: physical EDRAM base {:03X}: a conversion failed; the new owner is not published",
                  base);
      return;
    }
    for (uint32_t tile_target = 0; tile_target < tiles_target; ++tile_target) {
      if (!tile_used(tile_target)) continue;
      owners_tiles_edram_[(base + tile_target) & kTilesMask] =
          {&target, uint16_t(tile_target)};
    }
  }

  void ActivateTargetColor(uint32_t base, uint32_t pitch, Image& target) {
    const int32_t mode = REXCVAR_GET(masseffect_native_edram_alias_mode);
    if (!mode) return;
    if (mode == 4) return;
    if (mode == 2 || mode == 3) {
      SynchronizeOverlapsEDRAM(base, target, mode == 3 ? &area_edram_ : nullptr);
      return;
    }
    const uint64_t key = base;
    auto [it, new_entry] = targets_color_active_.try_emplace(key, &target);
    Image* previous = it->second;
    if (new_entry || previous == &target) {
      return;
    }
    if (draws_) {
      draws_->FinishPass();
    }
    Prepare(*previous);
    Prepare(target);
    bool copied = false;
    const bool same_representation = previous->format == target.format &&
        previous->edram_format == target.edram_format &&
        previous->edram_64bpp == target.edram_64bpp;
    if (!same_representation && previous->width != target.width) {
      const uint64_t intermediate_key = (uint64_t(base) << 32) |
                                        (uint64_t(target.edram_format) << 24) |
                                        (uint64_t(uint32_t(target.format) & 0xFF) << 16) |
                                        previous->width;
      auto intermediate_it = targets_.find(intermediate_key);
      if (intermediate_it != targets_.end()) {
        Image& intermediate = intermediate_it->second;
        Prepare(intermediate);
        if (ConvertAliasEDRAM(*previous, intermediate)) {
          copied = CopyAliasEDRAMPitch(intermediate, target);
        }
      }
    }
    if (!copied && same_representation && previous->width != target.width) {
      copied = CopyAliasEDRAMPitch(*previous, target);
    }
    if (!copied && ConvertAliasEDRAM(*previous, target)) {
      copied = true;
    }
    if (copied) {
      ForgetClear(target);
      const uint64_t pair = (uint64_t(uint32_t(previous->format)) << 32) |
                              uint32_t(target.format);
      if (conversions_edram_recorded_.insert(pair).second) {
        REXLOG_INFO("[native] targets: exact EDRAM alias base {:03X}: {}/host {} -> {}/host {}", base,
                    previous->width, uint32_t(previous->format), target.width,
                    uint32_t(target.format));
      }
    } else if (blit_) {
      VkImageBlit region{};
      region.srcSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
      region.srcOffsets[1] = {int32_t(std::min(previous->width, target.width)),
                              int32_t(std::min(previous->height, target.height)), 1};
      region.dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
      region.dstOffsets[1] = region.srcOffsets[1];
      BarrierBeforeCopyResolve();
      blit_(commands_work_, previous->image, VK_IMAGE_LAYOUT_GENERAL, target.image,
            VK_IMAGE_LAYOUT_GENERAL, 1, &region, VK_FILTER_NEAREST);
      BarrierAfterCopyResolve();
      ForgetClear(target);
      const uint64_t pair = (uint64_t(uint32_t(previous->format)) << 32) |
                              uint32_t(target.format);
      if (conversions_edram_recorded_.insert(pair).second) {
        REXLOG_INFO("[native] targets: alias EDRAM base {:03X}/{}: host {} -> {}", base, pitch,
                    uint32_t(previous->format), uint32_t(target.format));
      }
    } else {
      Reject(4, "EDRAM alias between formats without vkCmdBlitImage");
    }
    it->second = &target;
  }

  bool CopyAliasEDRAMPitch(Image& source, Image& target) {
    if (!copy_image_ || source.format != target.format ||
        source.edram_format != target.edram_format ||
        source.edram_64bpp != target.edram_64bpp || !source.width || !target.width) {
      return false;
    }
    const uint32_t kTileWidth = xenos::kEdramTileWidthSamples >> uint32_t(source.edram_64bpp);
    constexpr uint32_t kTileHeight = xenos::kEdramTileHeightSamples;
    const uint32_t pitch_source = (source.width + kTileWidth - 1) / kTileWidth;
    const uint32_t pitch_target = (target.width + kTileWidth - 1) / kTileWidth;
    const uint32_t rows_source = (source.height + kTileHeight - 1) / kTileHeight;
    const uint32_t rows_target = (target.height + kTileHeight - 1) / kTileHeight;
    const uint32_t tiles = std::min(pitch_source * rows_source, pitch_target * rows_target);
    std::vector<VkImageCopy> regions;
    regions.reserve(std::min<uint32_t>(tiles, 256));
    for (uint32_t tile = 0; tile < tiles;) {
      const uint32_t sx_tile = tile % pitch_source;
      const uint32_t sy_tile = tile / pitch_source;
      const uint32_t dx_tile = tile % pitch_target;
      const uint32_t dy_tile = tile / pitch_target;
      const uint32_t run = std::min({tiles - tile, pitch_source - sx_tile,
                                         pitch_target - dx_tile});
      const uint32_t sx = sx_tile * kTileWidth;
      const uint32_t sy = sy_tile * kTileHeight;
      const uint32_t dx = dx_tile * kTileWidth;
      const uint32_t dy = dy_tile * kTileHeight;
      VkImageCopy region{};
      region.srcSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
      region.srcOffset = {int32_t(sx), int32_t(sy), 0};
      region.dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
      region.dstOffset = {int32_t(dx), int32_t(dy), 0};
      region.extent = {std::min({run * kTileWidth, source.width - sx,
                                 target.width - dx}),
                       std::min({kTileHeight, source.height - sy, target.height - dy}), 1};
      if (region.extent.width && region.extent.height) {
        regions.push_back(region);
      }
      tile += run;
    }
    if (regions.empty()) {
      return false;
    }
    BarrierBeforeCopyResolve();
    copy_image_(commands_work_, source.image, VK_IMAGE_LAYOUT_GENERAL, target.image,
                   VK_IMAGE_LAYOUT_GENERAL, uint32_t(regions.size()), regions.data());
    BarrierAfterCopyResolve();
    return true;
  }

  bool ResolverWithBias(Image& source, Image& target, int32_t sx, int32_t sy,
                        uint32_t dx, uint32_t dy, uint32_t width, uint32_t height,
                        int32_t exp_bias) {
    if (source.format != VK_FORMAT_R16G16B16A16_SFLOAT ||
        target.format != VK_FORMAT_R16G16B16A16_SFLOAT ||
        source.image == target.image || !width || !height) return false;
    if (!pipelines_conversion_edram_[3] ||
        !EnsureCapacityConversionEDRAM4("resolve bias")) return false;
    SlotWork& slot = slots_[slot_];
    VkDescriptorSet set = VK_NULL_HANDLE;
    VkDescriptorSetAllocateInfo reserve{};
    reserve.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
    reserve.descriptorPool = slot.pool_conversion_edram;
    reserve.descriptorSetCount = 1;
    reserve.pSetLayouts = &layout_conversion_edram_;
    if (dfn_.vkAllocateDescriptorSets(device_, &reserve, &set) != VK_SUCCESS) return false;
    ++slot.conversions_edram;
    const VkDescriptorImageInfo images[2] = {
        {VK_NULL_HANDLE, source.view, VK_IMAGE_LAYOUT_GENERAL},
        {VK_NULL_HANDLE, target.view, VK_IMAGE_LAYOUT_GENERAL}};
    VkWriteDescriptorSet writes[2]{};
    for (uint32_t i = 0; i < 2; ++i) {
      writes[i].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
      writes[i].dstSet = set;
      writes[i].dstBinding = i;
      writes[i].descriptorCount = 1;
      writes[i].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
      writes[i].pImageInfo = &images[i];
    }
    dfn_.vkUpdateDescriptorSets(device_, 2, writes, 0, nullptr);
    VkMemoryBarrier before{};
    before.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER;
    before.srcAccessMask = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT;
    before.dstAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT;
    dfn_.vkCmdPipelineBarrier(commands_work_, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
                              VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0, 1, &before,
                              0, nullptr, 0, nullptr);
    const struct {
      int32_t source_offset[2];
      int32_t destination_offset[2];
      uint32_t extent[2];
      int32_t exponent_bias;
    } constants = {{sx, sy}, {int32_t(dx), int32_t(dy)}, {width, height}, exp_bias};
    static_assert(sizeof(constants) == 28);
    dfn_.vkCmdBindPipeline(commands_work_, VK_PIPELINE_BIND_POINT_COMPUTE,
                           pipelines_conversion_edram_[3]);
    dfn_.vkCmdBindDescriptorSets(commands_work_, VK_PIPELINE_BIND_POINT_COMPUTE,
                                 layout_pipeline_conversion_edram_, 0, 1, &set, 0, nullptr);
    dfn_.vkCmdPushConstants(commands_work_, layout_pipeline_conversion_edram_,
                            VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(constants), &constants);
    dfn_.vkCmdDispatch(commands_work_, (width + 7) / 8, (height + 7) / 8, 1);
    VkMemoryBarrier after{};
    after.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER;
    after.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT;
    after.dstAccessMask = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT;
    dfn_.vkCmdPipelineBarrier(commands_work_, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                              VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 1, &after,
                              0, nullptr, 0, nullptr);
    return true;
  }

  VkImageView GetViewRaw64EDRAM4(Image& image) {
    if (!raw64_edram_supported_ || image.format != VK_FORMAT_R16G16B16A16_SFLOAT) return VK_NULL_HANDLE;
    auto [it, fresh] = views_raw64_edram_.try_emplace(image.image, VK_NULL_HANDLE);
    if (fresh) {
      VkImageViewCreateInfo view{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
      view.image = image.image;
      view.viewType = VK_IMAGE_VIEW_TYPE_2D;
      view.format = VK_FORMAT_R16G16B16A16_UINT;
      view.subresourceRange = kRangeColor;
      VkImageViewUsageCreateInfo usage{VK_STRUCTURE_TYPE_IMAGE_VIEW_USAGE_CREATE_INFO};
      usage.usage = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_STORAGE_BIT;
      view.pNext = &usage;
      if (dfn_.vkCreateImageView(device_, &view, nullptr, &it->second) != VK_SUCCESS) {
        views_raw64_edram_.erase(it);
        return VK_NULL_HANDLE;
      }
    }
    return it->second;
  }

  ViewsDepthEDRAM* GetViewsDepthEDRAM4(Image& source) {
    auto [it, new_value] = views_depth_edram_.try_emplace(source.image);
    if (new_value) {
      VkImageViewCreateInfo view{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
      view.image = source.image;
      view.viewType = VK_IMAGE_VIEW_TYPE_2D;
      view.format = source.format;
      view.subresourceRange = {VK_IMAGE_ASPECT_DEPTH_BIT, 0, 1, 0, 1};
      if (dfn_.vkCreateImageView(device_, &view, nullptr, &it->second.depth) != VK_SUCCESS) {
        views_depth_edram_.erase(it);
        return nullptr;
      }
      view.subresourceRange.aspectMask = VK_IMAGE_ASPECT_STENCIL_BIT;
      if (dfn_.vkCreateImageView(device_, &view, nullptr, &it->second.stencil) != VK_SUCCESS) {
        dfn_.vkDestroyImageView(device_, it->second.depth, nullptr);
        views_depth_edram_.erase(it);
        return nullptr;
      }
    }
    return &it->second;
  }

  static bool IsDepthNative2xEDRAM4(const Image& image) {
    return image.sample_count == VK_SAMPLE_COUNT_2_BIT && image.edram_depth &&
        image.format == VK_FORMAT_D32_SFLOAT_S8_UINT && !image.edram_64bpp &&
        !image.guest_width && !image.guest_height && image.raster_grid_x == 0 &&
        image.edram_msaa_x == 0 && image.edram_msaa_y == 1 && image.edram_format <= 1 &&
        (!image.depth_float24_half || image.edram_format == 1);
  }

  static bool IsDepthNative1xEDRAM4(const Image& image) {
    return image.sample_count == VK_SAMPLE_COUNT_1_BIT && image.edram_depth &&
        image.format == VK_FORMAT_D32_SFLOAT_S8_UINT && !image.edram_64bpp &&
        !image.guest_width && !image.guest_height && image.raster_grid_x == 0 &&
        image.edram_msaa_x == 0 && image.edram_msaa_y == 0 && image.edram_format <= 1 &&
        (!image.depth_float24_half || image.edram_format == 1);
  }

  bool AcceptsImportDepthNative2xEDRAM4(VkFormat format) {
    if (format != VK_FORMAT_D32_SFLOAT_S8_UINT) return false;
    if (native2x_supported_ >= 0) return native2x_supported_ != 0;
    native2x_supported_ = AcceptsImportDepthNative2xNoCacheEDRAM4(format) ? 1 : 0;
    return native2x_supported_ != 0;
  }
  int8_t native2x_supported_ = -1;
  bool AcceptsImportDepthNative2xNoCacheEDRAM4(VkFormat format) {
    const auto& properties = vulkan_device_->properties();
    if (!properties.sampleRateShading || !properties.standardSampleLocations) return false;
    for (VkSampleCountFlags mask : {properties.framebufferDepthSampleCounts,
        properties.framebufferStencilSampleCounts, properties.sampledImageDepthSampleCounts,
        properties.sampledImageStencilSampleCounts})
      if (!me::native::IsHardwareSampleCountSupportedByMask(VK_SAMPLE_COUNT_2_BIT, mask)) return false;
    const auto& ifn = vulkan_device_->vulkan_instance()->functions();
    VkFormatProperties format_properties{};
    ifn.vkGetPhysicalDeviceFormatProperties(vulkan_device_->physical_device(), format, &format_properties);
    constexpr VkFormatFeatureFlags required = VK_FORMAT_FEATURE_DEPTH_STENCIL_ATTACHMENT_BIT |
                                              VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT;
    if ((format_properties.optimalTilingFeatures & required) != required) return false;
    VkImageFormatProperties image_properties{};
    const auto image_format_properties = reinterpret_cast<PFN_vkGetPhysicalDeviceImageFormatProperties>(
        ifn.vkGetInstanceProcAddr(vulkan_device_->vulkan_instance()->instance(),
                                 "vkGetPhysicalDeviceImageFormatProperties"));
    return image_format_properties && image_format_properties(vulkan_device_->physical_device(), format,
        VK_IMAGE_TYPE_2D, VK_IMAGE_TILING_OPTIMAL,
        VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT, 0,
        &image_properties) == VK_SUCCESS &&
        me::native::IsHardwareSampleCountSupportedByMask(VK_SAMPLE_COUNT_2_BIT, image_properties.sampleCounts);
  }

  PassImportDepthEDRAM* EnsureImportDepthEDRAM4(VkFormat format,
      VkSampleCountFlagBits sample_count = VK_SAMPLE_COUNT_1_BIT,
      VkSampleCountFlagBits source_sample_count = VK_SAMPLE_COUNT_1_BIT) {
    const bool native2x = sample_count == VK_SAMPLE_COUNT_2_BIT;
    const bool source_msaa2 = source_sample_count == VK_SAMPLE_COUNT_2_BIT;
    if ((!me::native::IsSingleSample(uint32_t(sample_count)) && !native2x) ||
        (!me::native::IsSingleSample(uint32_t(source_sample_count)) && !source_msaa2) ||
        (native2x && !source_msaa2) ||
        (source_msaa2 && !AcceptsImportDepthNative2xEDRAM4(format))) return nullptr;
    if (import_depth_edram_failed_) return nullptr;
    const auto fail = [&]() -> PassImportDepthEDRAM* {
      import_depth_edram_failed_ = true;
      return nullptr;
    };
    if (!layout_import_depth_edram_) {
      VkDescriptorSetLayoutBinding binding[2]{};
      for (uint32_t i = 0; i < 2; ++i) {
        binding[i].binding = i;
        binding[i].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
        binding[i].descriptorCount = 1;
        binding[i].stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT;
      }
      VkDescriptorSetLayoutCreateInfo layout{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
      layout.bindingCount = 2;
      layout.pBindings = binding;
      if (dfn_.vkCreateDescriptorSetLayout(device_, &layout, nullptr, &layout_import_depth_edram_) != VK_SUCCESS)
        return fail();
      VkPushConstantRange range{VK_SHADER_STAGE_FRAGMENT_BIT, 0, 72};
      VkPipelineLayoutCreateInfo pipeline_layout{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
      pipeline_layout.setLayoutCount = 1;
      pipeline_layout.pSetLayouts = &layout_import_depth_edram_;
      pipeline_layout.pushConstantRangeCount = 1;
      pipeline_layout.pPushConstantRanges = &range;
      if (dfn_.vkCreatePipelineLayout(device_, &pipeline_layout, nullptr,
                                       &layout_pipeline_import_depth_edram_) != VK_SUCCESS) return fail();
      VkShaderModuleCreateInfo module{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
      module.codeSize = sizeof(shaders::me_edram_import_vs);
      module.pCode = shaders::me_edram_import_vs;
      if (dfn_.vkCreateShaderModule(device_, &module, nullptr, &vs_import_depth_edram_) != VK_SUCCESS)
        return fail();
      module.codeSize = sizeof(shaders::me_edram_color_to_depth_fs);
      module.pCode = shaders::me_edram_color_to_depth_fs;
      if (dfn_.vkCreateShaderModule(device_, &module, nullptr, &fs_import_depth_edram_) != VK_SUCCESS)
        return fail();
      module.codeSize = sizeof(shaders::me_edram_raw64_to_depth_fs);
      module.pCode = shaders::me_edram_raw64_to_depth_fs;
      if (dfn_.vkCreateShaderModule(device_, &module, nullptr, &fs_raw64_to_depth_edram_) != VK_SUCCESS)
        return fail();
      module.codeSize = sizeof(shaders::me_edram_depth_to_depth_fs);
      module.pCode = shaders::me_edram_depth_to_depth_fs;
      if (dfn_.vkCreateShaderModule(device_, &module, nullptr, &fs_depth_to_depth_edram_) != VK_SUCCESS)
        return fail();
      module.codeSize = sizeof(shaders::me_edram_depth_to_stencil_fs);
      module.pCode = shaders::me_edram_depth_to_stencil_fs;
      if (dfn_.vkCreateShaderModule(device_, &module, nullptr, &fs_depth_to_stencil_edram_) != VK_SUCCESS)
        return fail();
      module.codeSize = sizeof(shaders::me_edram_color_to_stencil_fs);
      module.pCode = shaders::me_edram_color_to_stencil_fs;
      if (dfn_.vkCreateShaderModule(device_, &module, nullptr, &fs_color_to_stencil_edram_) != VK_SUCCESS)
        return fail();
      VkDescriptorPoolSize size{VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, kConversionsEDRAMPerSlot * 2};
      VkDescriptorPoolCreateInfo pool{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
      pool.maxSets = kConversionsEDRAMPerSlot;
      pool.poolSizeCount = 1;
      pool.pPoolSizes = &size;
      for (auto& slot : slots_)
        if (dfn_.vkCreateDescriptorPool(device_, &pool, nullptr, &slot.pool_import_depth_edram) != VK_SUCCESS)
          return fail();
    }
    if (native2x && !fs_stencil_msaa2_edram_) {
      VkShaderModuleCreateInfo module{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
      module.codeSize = sizeof(shaders::me_edram_depth_to_stencil_msaa2_fs);
      module.pCode = shaders::me_edram_depth_to_stencil_msaa2_fs;
      if (dfn_.vkCreateShaderModule(device_, &module, nullptr, &fs_stencil_msaa2_edram_) != VK_SUCCESS)
        return fail();
    }
    if (source_msaa2 && !native2x && !fs_stencil_msaa2_to_1x_edram_) {
      VkShaderModuleCreateInfo module{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
      module.codeSize = sizeof(shaders::me_edram_depth_msaa2_to_stencil_1x_fs);
      module.pCode = shaders::me_edram_depth_msaa2_to_stencil_1x_fs;
      if (dfn_.vkCreateShaderModule(device_, &module, nullptr, &fs_stencil_msaa2_to_1x_edram_) != VK_SUCCESS)
        return fail();
    }
    if (native2x && !fs_depth_to_depth_msaa2_edram_) {
      VkShaderModuleCreateInfo module{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
      module.codeSize = sizeof(shaders::me_edram_depth_to_depth_msaa2_fs);
      module.pCode = shaders::me_edram_depth_to_depth_msaa2_fs;
      if (dfn_.vkCreateShaderModule(device_, &module, nullptr, &fs_depth_to_depth_msaa2_edram_) != VK_SUCCESS)
        return fail();
    }
    if (source_msaa2 && !native2x && !fs_depth_msaa2_to_depth_1x_edram_) {
      VkShaderModuleCreateInfo module{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
      module.codeSize = sizeof(shaders::me_edram_depth_msaa2_to_depth_1x_fs);
      module.pCode = shaders::me_edram_depth_msaa2_to_depth_1x_fs;
      if (dfn_.vkCreateShaderModule(device_, &module, nullptr, &fs_depth_msaa2_to_depth_1x_edram_) != VK_SUCCESS)
        return fail();
    }
    const uint64_t pass_key = uint64_t(uint32_t(format)) | (uint64_t(sample_count) << 32) |
                              (uint64_t(source_sample_count) << 40);
    auto [it, new_value] = passes_import_depth_edram_.try_emplace(pass_key);
    PassImportDepthEDRAM& pass = it->second;
    if (!new_value) return pass.render_pass && pass.pipelines[2] && pass.pipelines[3] &&
        (source_msaa2 || (pass.pipelines[0] && pass.pipelines[1] && pass.pipelines[4] && pass.pipelines[5]))
        ? &pass : nullptr;
    VkAttachmentDescription attachment{};
    attachment.format = format;
    attachment.samples = sample_count;
    attachment.loadOp = attachment.stencilLoadOp = VK_ATTACHMENT_LOAD_OP_LOAD;
    attachment.storeOp = attachment.stencilStoreOp = VK_ATTACHMENT_STORE_OP_STORE;
    attachment.initialLayout = attachment.finalLayout = VK_IMAGE_LAYOUT_GENERAL;
    VkAttachmentReference reference{0, VK_IMAGE_LAYOUT_GENERAL};
    VkSubpassDescription subpass{};
    subpass.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
    subpass.pDepthStencilAttachment = &reference;
    VkSubpassDependency dependencies[2]{};
    dependencies[0].srcSubpass = VK_SUBPASS_EXTERNAL;
    dependencies[0].dstSubpass = 0;
    dependencies[0].srcStageMask = VK_PIPELINE_STAGE_ALL_COMMANDS_BIT;
    dependencies[0].dstStageMask = VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT |
        VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT;
    dependencies[0].srcAccessMask = REXCVAR_GET(masseffect_native_pass_narrow_dependency)
        ? VkAccessFlags(VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT | VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT |
                        VK_ACCESS_TRANSFER_WRITE_BIT)
        : VkAccessFlags(VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT);
    dependencies[0].dstAccessMask = VK_ACCESS_SHADER_READ_BIT |
        VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_READ_BIT | VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;
    dependencies[1].srcSubpass = 0;
    dependencies[1].dstSubpass = VK_SUBPASS_EXTERNAL;
    dependencies[1].srcStageMask = VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT |
        VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT;
    dependencies[1].dstStageMask = VK_PIPELINE_STAGE_ALL_COMMANDS_BIT;
    dependencies[1].srcAccessMask = VK_ACCESS_SHADER_READ_BIT |
        VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_READ_BIT | VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;
    dependencies[1].dstAccessMask = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT;
    VkRenderPassCreateInfo render_pass{VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO};
    render_pass.attachmentCount = 1;
    render_pass.pAttachments = &attachment;
    render_pass.subpassCount = 1;
    render_pass.pSubpasses = &subpass;
    render_pass.dependencyCount = 2;
    render_pass.pDependencies = dependencies;
    if (dfn_.vkCreateRenderPass(device_, &render_pass, nullptr, &pass.render_pass) != VK_SUCCESS)
      return fail();
    VkPipelineShaderStageCreateInfo stages[2]{};
    stages[0].sType = stages[1].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
    stages[0].stage = VK_SHADER_STAGE_VERTEX_BIT;
    stages[0].module = vs_import_depth_edram_;
    stages[0].pName = "main";
    stages[1].stage = VK_SHADER_STAGE_FRAGMENT_BIT;
    stages[1].module = fs_import_depth_edram_;
    stages[1].pName = "main";
    VkPipelineVertexInputStateCreateInfo vertex{VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
    VkPipelineInputAssemblyStateCreateInfo assembly{VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO};
    assembly.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
    VkPipelineViewportStateCreateInfo viewport{VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO};
    viewport.viewportCount = viewport.scissorCount = 1;
    VkPipelineRasterizationStateCreateInfo raster{VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO};
    raster.polygonMode = VK_POLYGON_MODE_FILL;
    raster.cullMode = VK_CULL_MODE_NONE;
    raster.frontFace = VK_FRONT_FACE_COUNTER_CLOCKWISE;
    raster.lineWidth = 1.0f;
    VkPipelineMultisampleStateCreateInfo multisample{VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO};
    multisample.rasterizationSamples = sample_count;
    multisample.sampleShadingEnable = native2x ? VK_TRUE : VK_FALSE;
    multisample.minSampleShading = native2x ? 1.0f : 0.0f;
    VkPipelineDepthStencilStateCreateInfo depth{VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO};
    depth.depthTestEnable = depth.depthWriteEnable = VK_TRUE;
    depth.depthCompareOp = VK_COMPARE_OP_ALWAYS;
    depth.stencilTestEnable = VK_TRUE;
    depth.front.failOp = depth.front.depthFailOp = VK_STENCIL_OP_KEEP;
    depth.front.passOp = VK_STENCIL_OP_REPLACE;
    depth.front.compareOp = VK_COMPARE_OP_ALWAYS;
    depth.front.compareMask = depth.front.writeMask = 255;
    depth.back = depth.front;
    VkPipelineColorBlendStateCreateInfo color{VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO};
    const VkDynamicState dynamic_states[] = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR,
        VK_DYNAMIC_STATE_STENCIL_REFERENCE, VK_DYNAMIC_STATE_STENCIL_WRITE_MASK};
    VkPipelineDynamicStateCreateInfo dynamic{VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO};
    dynamic.dynamicStateCount = uint32_t(std::size(dynamic_states));
    dynamic.pDynamicStates = dynamic_states;
    VkGraphicsPipelineCreateInfo pipeline{VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO};
    pipeline.stageCount = 2;
    pipeline.pStages = stages;
    pipeline.pVertexInputState = &vertex;
    pipeline.pInputAssemblyState = &assembly;
    pipeline.pViewportState = &viewport;
    pipeline.pRasterizationState = &raster;
    pipeline.pMultisampleState = &multisample;
    pipeline.pDepthStencilState = &depth;
    pipeline.pColorBlendState = &color;
    pipeline.pDynamicState = &dynamic;
    pipeline.layout = layout_pipeline_import_depth_edram_;
    pipeline.renderPass = pass.render_pass;
    for (uint32_t i = 0; i < 6; ++i) {
      if (source_msaa2 && (i < 2 || i >= 4)) continue;
      depth.depthTestEnable = depth.depthWriteEnable = (i & 1) == 0 ? VK_TRUE : VK_FALSE;
      stages[1].module = source_msaa2 ? (native2x ? fs_depth_to_depth_msaa2_edram_ :
          fs_depth_msaa2_to_depth_1x_edram_) : i < 2 ? fs_import_depth_edram_ :
          i < 4 ? fs_depth_to_depth_edram_ : fs_raw64_to_depth_edram_;
      if ((i & 1) && REXCVAR_GET(masseffect_native_edram4_stencil_light))
        stages[1].module = source_msaa2 ? (native2x ? fs_stencil_msaa2_edram_ : fs_stencil_msaa2_to_1x_edram_)
            : i == 1 ? fs_color_to_stencil_edram_ : i == 3 ? fs_depth_to_stencil_edram_ : stages[1].module;
      if (dfn_.vkCreateGraphicsPipelines(device_, VK_NULL_HANDLE, 1, &pipeline, nullptr,
                                           &pass.pipelines[i]) != VK_SUCCESS) return fail();
      if (EdramChecksCpu()) {
        const VkBool32 check_images = VK_FALSE;
        const VkSpecializationMapEntry entry{0, 0, sizeof(VkBool32)};
        const VkSpecializationInfo specialization{1, &entry, sizeof(check_images), &check_images};
        stages[1].pSpecializationInfo = &specialization;
        const VkResult fast = dfn_.vkCreateGraphicsPipelines(device_, VK_NULL_HANDLE, 1, &pipeline, nullptr,
                                                             &pass.pipelines_fast[i]);
        stages[1].pSpecializationInfo = nullptr;
        if (fast != VK_SUCCESS) return fail();
      }
    }
    return &pass;
  }

  static constexpr VkDeviceSize kBufferStencilCopy = 2u << 20;
  VkDescriptorSetLayout layout_stencil_copy_ = VK_NULL_HANDLE;
  VkPipelineLayout layout_pipeline_stencil_copy_ = VK_NULL_HANDLE;
  VkShaderModule shaders_stencil_copy_[3] = {};
  VkPipeline pipelines_stencil_copy_[3] = {};
  bool stencil_failed_copy_ = false;
  uint64_t edram4_stencil_copies_ = 0, edram4_stencil_copies_tiles_ = 0;

  bool EnsureStencilCopyEDRAM4() {
    if (stencil_failed_copy_) return false;
    SlotWork& slot = slots_[slot_];
    if (pipelines_stencil_copy_[0] && slot.buffer_stencil_copy) return true;
    const auto fail = [&]() { stencil_failed_copy_ = true; REXLOG_WARN("[native] copy-engine stencil import unavailable"); return false; };
    if (!layout_stencil_copy_) {
      VkDescriptorSetLayoutBinding b[2]{};
      b[0] = {0, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr};
      b[1] = {1, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr};
      VkDescriptorSetLayoutCreateInfo li{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
      li.bindingCount = 2;
      li.pBindings = b;
      if (dfn_.vkCreateDescriptorSetLayout(device_, &li, nullptr, &layout_stencil_copy_) != VK_SUCCESS) return fail();
      VkPushConstantRange range{VK_SHADER_STAGE_COMPUTE_BIT, 0, 56};
      VkPipelineLayoutCreateInfo pl{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
      pl.setLayoutCount = 1;
      pl.pSetLayouts = &layout_stencil_copy_;
      pl.pushConstantRangeCount = 1;
      pl.pPushConstantRanges = &range;
      if (dfn_.vkCreatePipelineLayout(device_, &pl, nullptr, &layout_pipeline_stencil_copy_) != VK_SUCCESS) return fail();
      const std::pair<const uint32_t*, size_t> codes[3] = {
          {shaders::me_edram_stencil_to_buffer_cs, sizeof(shaders::me_edram_stencil_to_buffer_cs)},
          {shaders::me_edram_stencil_msaa2_to_buffer_cs, sizeof(shaders::me_edram_stencil_msaa2_to_buffer_cs)},
          {shaders::me_edram_color_stencil_to_buffer_cs, sizeof(shaders::me_edram_color_stencil_to_buffer_cs)}};
      for (uint32_t i = 0; i < 3; ++i) {
        VkShaderModuleCreateInfo m{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
        m.codeSize = codes[i].second;
        m.pCode = codes[i].first;
        if (dfn_.vkCreateShaderModule(device_, &m, nullptr, &shaders_stencil_copy_[i]) != VK_SUCCESS) return fail();
        VkComputePipelineCreateInfo cp{VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO};
        cp.stage.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
        cp.stage.stage = VK_SHADER_STAGE_COMPUTE_BIT;
        cp.stage.module = shaders_stencil_copy_[i];
        cp.stage.pName = "main";
        cp.layout = layout_pipeline_stencil_copy_;
        if (dfn_.vkCreateComputePipelines(device_, VK_NULL_HANDLE, 1, &cp, nullptr, &pipelines_stencil_copy_[i]) != VK_SUCCESS)
          return fail();
      }
    }
    if (!slot.buffer_stencil_copy) {
      VkBufferCreateInfo bi{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
      bi.size = kBufferStencilCopy;
      bi.usage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_SRC_BIT;
      bi.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
      if (dfn_.vkCreateBuffer(device_, &bi, nullptr, &slot.buffer_stencil_copy) != VK_SUCCESS) return fail();
      VkMemoryRequirements req;
      dfn_.vkGetBufferMemoryRequirements(device_, slot.buffer_stencil_copy, &req);
      const uint32_t type = rex::ui::vulkan::util::ChooseMemoryType(vulkan_device_->memory_types(), req.memoryTypeBits,
                                                                     rex::ui::vulkan::util::MemoryPurpose::kDeviceLocal);
      if (type == UINT32_MAX) return fail();
      VkMemoryAllocateInfo ai{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
      ai.allocationSize = req.size;
      ai.memoryTypeIndex = type;
      if (dfn_.vkAllocateMemory(device_, &ai, nullptr, &slot.memory_stencil_copy) != VK_SUCCESS) return fail();
      if (dfn_.vkBindBufferMemory(device_, slot.buffer_stencil_copy, slot.memory_stencil_copy, 0) != VK_SUCCESS)
        return fail();
      VkDescriptorPoolSize sizes[2] = {{VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, kConversionsEDRAMPerSlot},
                                       {VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, kConversionsEDRAMPerSlot}};
      VkDescriptorPoolCreateInfo pi{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
      pi.maxSets = kConversionsEDRAMPerSlot;
      pi.poolSizeCount = 2;
      pi.pPoolSizes = sizes;
      if (dfn_.vkCreateDescriptorPool(device_, &pi, nullptr, &slot.pool_stencil_copy) != VK_SUCCESS) return fail();
    }
    return true;
  }

  bool CopyStencilEDRAM4(Image& source, Image& target, uint32_t source_start, uint32_t target_start,
                           uint32_t count, const VkRect2D& rect) {
    const bool msaa2 = source.sample_count == VK_SAMPLE_COUNT_2_BIT;
    const bool color = !source.edram_depth;
    ViewsDepthEDRAM* views = color ? nullptr : GetViewsDepthEDRAM4(source);
    const VkImageView view_source = color ? source.view : views ? views->stencil : VK_NULL_HANDLE;
    if (!view_source || (color && msaa2) || rect.extent.width % 4 ||
        VkDeviceSize(rect.extent.width) * rect.extent.height > kBufferStencilCopy) return false;
    SlotWork& slot = slots_[slot_];
    MarkGpu(kGpuEdramImport9);
    VkDescriptorSet set = VK_NULL_HANDLE;
    VkDescriptorSetAllocateInfo alloc{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
    alloc.descriptorPool = slot.pool_stencil_copy;
    alloc.descriptorSetCount = 1;
    alloc.pSetLayouts = &layout_stencil_copy_;
    if (dfn_.vkAllocateDescriptorSets(device_, &alloc, &set) != VK_SUCCESS) return false;
    const VkDescriptorImageInfo img{sampler_depth_edram_, view_source, VK_IMAGE_LAYOUT_GENERAL};
    const VkDescriptorBufferInfo buf{slot.buffer_stencil_copy, 0, VK_WHOLE_SIZE};
    VkWriteDescriptorSet w[2]{};
    for (uint32_t i = 0; i < 2; ++i) {
      w[i].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
      w[i].dstSet = set;
      w[i].dstBinding = i;
      w[i].descriptorCount = 1;
    }
    w[0].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
    w[0].pImageInfo = &img;
    w[1].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
    w[1].pBufferInfo = &buf;
    dfn_.vkUpdateDescriptorSets(device_, 2, w, 0, nullptr);
    struct {
      uint32_t source_size[2], pitch_tiles_source, pitch_tiles_target, tile_source_start, tile_target_start,
          tiles_count, source_msaa_x, source_msaa_y, rect_x, rect_y, rect_w, rect_h, source_format;
    } k{{source.width, source.height}, PitchTilesEDRAM(source), PitchTilesEDRAM(target), source_start,
        target_start, count, source.edram_msaa_x, source.edram_msaa_y, uint32_t(rect.offset.x),
        uint32_t(rect.offset.y), rect.extent.width, rect.extent.height, uint32_t(source.edram_format)};
    static_assert(sizeof(k) == 56);
    dfn_.vkCmdBindPipeline(commands_work_, VK_PIPELINE_BIND_POINT_COMPUTE,
                           pipelines_stencil_copy_[color ? 2 : msaa2 ? 1 : 0]);
    dfn_.vkCmdBindDescriptorSets(commands_work_, VK_PIPELINE_BIND_POINT_COMPUTE, layout_pipeline_stencil_copy_,
                                 0, 1, &set, 0, nullptr);
    dfn_.vkCmdPushConstants(commands_work_, layout_pipeline_stencil_copy_, VK_SHADER_STAGE_COMPUTE_BIT, 0,
                            sizeof(k), &k);
    dfn_.vkCmdDispatch(commands_work_, (rect.extent.width / 4 + 7) / 8, (rect.extent.height + 7) / 8, 1);
    VkMemoryBarrier mid{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
    mid.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT | VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;
    mid.dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT | VK_ACCESS_TRANSFER_WRITE_BIT;
    dfn_.vkCmdPipelineBarrier(commands_work_,
                              VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT,
                              VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 1, &mid, 0, nullptr, 0, nullptr);
    std::vector<VkBufferImageCopy> regions;
    const uint32_t pitch = PitchTilesEDRAM(target);
    for (uint32_t t = 0; t < count;) {
      const uint32_t tile = target_start + t, row = tile / pitch, col = tile % pitch;
      const uint32_t n = std::min(count - t, pitch - col);
      const uint32_t x = col * 80u, y = row * 16u;
      if (x >= target.width || y >= target.height) { t += n; continue; }
      VkBufferImageCopy r{};
      r.bufferOffset = VkDeviceSize(y - uint32_t(rect.offset.y)) * rect.extent.width + (x - uint32_t(rect.offset.x));
      r.bufferRowLength = rect.extent.width;
      r.bufferImageHeight = rect.extent.height;
      r.imageSubresource = {VK_IMAGE_ASPECT_STENCIL_BIT, 0, 0, 1};
      r.imageOffset = {int32_t(x), int32_t(y), 0};
      r.imageExtent = {std::min(n * 80u, target.width - x), std::min(16u, target.height - y), 1};
      regions.push_back(r);
      t += n;
    }
    dfn_.vkCmdCopyBufferToImage(commands_work_, slot.buffer_stencil_copy, target.image, VK_IMAGE_LAYOUT_GENERAL,
                                uint32_t(regions.size()), regions.data());
    VkMemoryBarrier after{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
    after.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT | VK_ACCESS_TRANSFER_READ_BIT;
    after.dstAccessMask = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT;
    dfn_.vkCmdPipelineBarrier(commands_work_, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
                              0, 1, &after, 0, nullptr, 0, nullptr);
    ++edram4_stencil_copies_;
    edram4_stencil_copies_tiles_ += count;
    return true;
  }

  bool ImportColorDepthEDRAM4(Image& source, Image& target,
                                 uint32_t source_start, uint32_t target_start, uint32_t count) {
    const bool source_depth = source.edram_depth;
    const bool source_raw64 = source.edram_64bpp;
    const bool native_msaa_import = IsDepthNative2xEDRAM4(source) &&
        (IsDepthNative2xEDRAM4(target) || IsDepthNative1xEDRAM4(target));
    if (!me::native::IsSingleSample(uint32_t(source.sample_count)) ||
        !me::native::IsSingleSample(uint32_t(target.sample_count))) {
      if (!native_msaa_import || source.edram_format != target.edram_format ||
          source.depth_float24_half != target.depth_float24_half || source.image == target.image)
        return FailureEDRAM4("native2x import requires distinct same-format depth views", target, &source);
      if (!count || source_start >= 2048 || target_start >= 2048 ||
          count > 2048 - source_start || count > 2048 - target_start)
        return FailureEDRAM4("native2x import tile range exceeds physical EDRAM", target, &source);
    }
    const VkImageView raw_source = source_raw64 ? GetViewRaw64EDRAM4(source) : VK_NULL_HANDLE;
    if (source_raw64 && (!raw_source || source.edram_format != 7))
      return FailureEDRAM4("raw FP16 depth import UINT view unavailable", target, &source);
    if (!target.edram_depth ||
        source.guest_width || target.guest_width || !count || target.edram_format > 1 ||
        (source_depth ? source.edram_format > 1 :
          (!source_raw64 && source.edram_format != 0 && source.edram_format != 2 && source.edram_format != 3)))
      return FailureEDRAM4("depth import source class / scaled view unsupported", target, &source);
    const uint32_t source_pitch = PitchTilesEDRAM(source);
    if (native_msaa_import && (source_pitch > 2048 || PitchTilesEDRAM(target) > 2048))
      return FailureEDRAM4("native2x import pitch exceeds physical EDRAM", target, &source);
    const uint32_t source_tile_width = 80u >> (source.edram_msaa_x + uint32_t(source_raw64));
    const uint32_t source_tile_height = 16u >> source.edram_msaa_y;
    if (!source_pitch || source.width % source_tile_width ||
        (source_start + count - 1) / source_pitch * source_tile_height + source_tile_height > source.height)
      return FailureEDRAM4("color->depth missing source sample/padding", target, &source);
    const uint32_t destination_pitch = PitchTilesEDRAM(target);
    if (!destination_pitch || !count)
      return FailureEDRAM4("depth import empty destination tile range", target, &source);
    const uint32_t destination_tile_width = 80u >> target.edram_msaa_x;
    const uint32_t destination_tile_height = 16u >> target.edram_msaa_y;
    const uint32_t first_row = target_start / destination_pitch;
    const uint32_t last_row = (target_start + count - 1) / destination_pitch;
    const uint32_t sx = first_row == last_row ? (target_start % destination_pitch) * destination_tile_width : 0;
    const uint32_t sy = first_row * destination_tile_height;
    const uint32_t right = first_row == last_row
        ? std::min(target.width, ((target_start + count - 1) % destination_pitch + 1) * destination_tile_width)
        : target.width;
    const uint32_t bottom = std::min(target.height, (last_row + 1) * destination_tile_height);
    if (sx >= target.width || sy >= target.height || right <= sx || bottom <= sy)
      return FailureEDRAM4("depth import destination tile range outside attachment", target, &source);
    VkRect2D scissor{{int32_t(sx), int32_t(sy)}, {right - sx, bottom - sy}};
    if (edram4_import_clip_) {
      scissor = IntersectRectEDRAM4(scissor, *edram4_import_clip_);
      if (!scissor.extent.width || !scissor.extent.height) return true;
    }
    PassImportDepthEDRAM* pass = EnsureImportDepthEDRAM4(target.format, target.sample_count,
                                                        source.sample_count);
    if (!pass || !sampler_depth_edram_)
      return FailureEDRAM4("color->depth graphics resources unavailable", target, &source);
    auto [framebuffer, new_value] = framebuffers_import_depth_edram_.try_emplace(target.image, VK_NULL_HANDLE);
    if (new_value) {
      VkFramebufferCreateInfo info{VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO};
      info.renderPass = pass->render_pass;
      info.attachmentCount = 1;
      info.pAttachments = &target.view;
      info.width = target.width;
      info.height = target.height;
      info.layers = 1;
      if (dfn_.vkCreateFramebuffer(device_, &info, nullptr, &framebuffer->second) != VK_SUCCESS) {
        framebuffers_import_depth_edram_.erase(framebuffer);
        return false;
      }
    }
    const VkFramebuffer import_framebuffer = framebuffer->second;
    if (!EnsureCapacityConversionEDRAM4("depth import")) return false;
    SlotWork& slot = slots_[slot_];
    VkDescriptorSet set = VK_NULL_HANDLE;
    VkDescriptorSetAllocateInfo allocate{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
    allocate.descriptorPool = slot.pool_import_depth_edram;
    allocate.descriptorSetCount = 1;
    allocate.pSetLayouts = &layout_import_depth_edram_;
    if (dfn_.vkAllocateDescriptorSets(device_, &allocate, &set) != VK_SUCCESS) return false;
    ++slot.conversions_edram;
    ViewsDepthEDRAM* depth_views = source_depth ? GetViewsDepthEDRAM4(source) : nullptr;
    if (source_depth && !depth_views) return false;
    VkDescriptorImageInfo sampled[2] = {
        {sampler_depth_edram_, source_depth ? depth_views->depth : source_raw64 ? raw_source : source.view, VK_IMAGE_LAYOUT_GENERAL},
        {sampler_depth_edram_, source_depth ? depth_views->stencil : VK_NULL_HANDLE, VK_IMAGE_LAYOUT_GENERAL}};
    VkWriteDescriptorSet descriptor[2]{};
    for (uint32_t i = 0; i < (source_depth ? 2u : 1u); ++i) {
      descriptor[i].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
      descriptor[i].dstSet = set;
      descriptor[i].dstBinding = i;
      descriptor[i].descriptorCount = 1;
      descriptor[i].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
      descriptor[i].pImageInfo = &sampled[i];
    }
    dfn_.vkUpdateDescriptorSets(device_, source_depth ? 2u : 1u, descriptor, 0, nullptr);
    struct Constants {
      uint32_t source_size[2], target_size[2];
      uint32_t pitch_source, pitch_target, source_start, target_start, count;
      uint32_t source_format, target_format, source_64bpp, target_64bpp;
      uint32_t source_msaa_x, source_msaa_y, target_msaa_x, target_msaa_y;
      uint32_t stencil_mask;
    } constants{{source.width, source.height}, {target.width, target.height},
                PitchTilesEDRAM(source), PitchTilesEDRAM(target), source_start, target_start, count,
                uint32_t(source.edram_format) | (source.depth_float24_half ? 256u : 0u),
                uint32_t(target.edram_format) | (target.depth_float24_half ? 256u : 0u),
                uint32_t(source_raw64), 0, source.edram_msaa_x, source.edram_msaa_y,
                target.edram_msaa_x, target.edram_msaa_y, 0};
    static_assert(sizeof(Constants) == 72);
    const bool source_msaa2_shader = !me::native::IsSingleSample(uint32_t(source.sample_count)) ||
                                     !me::native::IsSingleSample(uint32_t(target.sample_count));
    bool checks_cpu = EdramChecksCpu() && ::me::native::AbOn(54);
    if (checks_cpu && source_msaa2_shader && !me::native::IsSingleSample(uint32_t(source.sample_count)) &&
        source.sample_count != VK_SAMPLE_COUNT_2_BIT)
      return FailureEDRAM4("depth import: multisample source without 2 samples (checked on the CPU)", target, &source);
    if (checks_cpu) ++edram_checks_cpu_imports_;
    if (draws_) draws_->FinishPass();
    const bool in_batch = edram4_batch_.active;
    if (in_batch) CloseComputeBatchEDRAM4();
    const bool continue_pass = in_batch && edram4_batch_.import_open &&
        edram4_batch_.import_pass == pass->render_pass && edram4_batch_.import_fb == import_framebuffer;
    if (in_batch && !continue_pass && !CloseImportBatchEDRAM4()) return false;
    if (continue_pass) {
      ++edram4_batch_saved_passes_;
    } else {
    VkRenderPassBeginInfo begin{VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO};
    begin.renderPass = pass->render_pass;
    begin.framebuffer = import_framebuffer;
    begin.renderArea = REXCVAR_GET(masseffect_native_edram4_import_area_tiles)
        ? scissor : VkRect2D{{0, 0}, {target.width, target.height}};
    if (in_batch && edram4_batch_.has_area && REXCVAR_GET(masseffect_native_edram4_import_area_tiles) &&
        ContainsRect(edram4_batch_.area_import, scissor))
      begin.renderArea = edram4_batch_.area_import;
    dfn_.vkCmdBeginRenderPass(commands_work_, &begin, VK_SUBPASS_CONTENTS_INLINE);
    if (in_batch) {
      edram4_batch_.import_open = true;
      edram4_batch_.import_pass = pass->render_pass;
      edram4_batch_.import_fb = import_framebuffer;
    }
    }
    const VkViewport viewport = REXCVAR_GET(masseffect_native_edram4_import_area_tiles)
        ? VkViewport{float(scissor.offset.x), float(scissor.offset.y), float(scissor.extent.width),
                     float(scissor.extent.height), 0, 1}
        : VkViewport{0, 0, float(target.width), float(target.height), 0, 1};
    dfn_.vkCmdSetViewport(commands_work_, 0, 1, &viewport);
    dfn_.vkCmdSetScissor(commands_work_, 0, 1, &scissor);
    dfn_.vkCmdBindDescriptorSets(commands_work_, VK_PIPELINE_BIND_POINT_GRAPHICS,
                                   layout_pipeline_import_depth_edram_, 0, 1, &set, 0, nullptr);
    uint32_t steps = 9;
    bool keep_stencil = false;
    const bool stencil_replaced = edram4_stencil_replacement_ &&
        scissor.offset.x >= edram4_stencil_replacement_->offset.x &&
        scissor.offset.y >= edram4_stencil_replacement_->offset.y &&
        int64_t(scissor.offset.x) + scissor.extent.width <=
            int64_t(edram4_stencil_replacement_->offset.x) + edram4_stencil_replacement_->extent.width &&
        int64_t(scissor.offset.y) + scissor.extent.height <=
            int64_t(edram4_stencil_replacement_->offset.y) + edram4_stencil_replacement_->extent.height;
    if (stencil_replaced) {
      steps = 1;
      StencilRealEDRAM4(target, target_start, count);
      ++edram4_stencil_replaced_;
    } else if (REXCVAR_GET(masseffect_native_edram4_stencil_lazy)) {
      const auto source_source = edram4_stencil_source_.find(&source);
      const auto source_for = [&](uint32_t i) -> SourceStencil {
        const uint32_t local = (source_start + i) & 2047u;
        if (source_source != edram4_stencil_source_.end() && source_source->second[local].image)
          return source_source->second[local];
        return {&source, uint16_t(local)};
      };
      const uint32_t dc_draw = edram4_submission_ && edram4_submission_->registers
          ? edram4_submission_->registers[gr::XE_GPU_REG_RB_DEPTHCONTROL] : 1u;
      const bool stencil_inert = REXCVAR_GET(masseffect_native_edram4_stencil_inert) &&
          ((dc_draw >> 8) & 7) == 7 && (!(dc_draw & 0x80) || ((dc_draw >> 20) & 7) == 7) &&
          !edram4_draw_writes_stencil_;
      const bool draw_no_stencil = edram4_reason_ == 0 && edram4_submission_ && edram4_submission_->registers &&
          edram4_slot_ == 0 && (!(dc_draw & 1) || stencil_inert);
      if (edram4_import_stencil_only_) {
      } else if (!target.edram4_usa_stencil || draw_no_stencil) {
        auto& sources = StencilSourcesWrite(&target);
        if (sources.empty()) sources.resize(2048);
        for (uint32_t i = 0; i < count; ++i) sources[(target_start + i) & 2047u] = source_for(i);
        steps = 1;
        ++edram4_stencil_skipped_;
      } else if (StencilDeferredEDRAM4(source, source_start, count)) {
        bool own = true;
        for (uint32_t i = 0; i < count && own; ++i) {
          const SourceStencil f = source_for(i);
          own = f.image == &target && f.tile == ((target_start + i) & 2047u);
        }
        if (own) {
          steps = 1;
          keep_stencil = true;
          ++edram4_stencil_returned_;
        } else {
          ++edram4_stencil_inexact_;
        }
        StencilRealEDRAM4(target, target_start, count);
      } else {
        StencilRealEDRAM4(target, target_start, count);
      }
    }
    uint32_t first_step = 0;
    const bool fetch_3d = edram4_import_stencil_only_ && (StencilFetch3d() || edram4_import_clip_);
    const bool copy_stencil = !fetch_3d && REXCVAR_GET(masseffect_native_edram4_stencil_copy) &&
        (source_depth || (source.edram_format == 0 || source.edram_format == 2 || source.edram_format == 3)) &&
        !source_raw64 && (steps > 1 || edram4_import_stencil_only_) &&
        me::native::IsSingleSample(uint32_t(target.sample_count)) && target.accepts_target_of_copy &&
        !target.edram_msaa_x && !target.edram_msaa_y && !target.raster_grid_x &&
        (me::native::IsSingleSample(uint32_t(source.sample_count)) ||
         (source.sample_count == VK_SAMPLE_COUNT_2_BIT && source.edram_msaa_y == 1 && !source.edram_msaa_x)) &&
        (source_depth || me::native::IsSingleSample(uint32_t(source.sample_count))) &&
        scissor.extent.width % 4 == 0 &&
        VkDeviceSize(scissor.extent.width) * scissor.extent.height <= kBufferStencilCopy &&
        count >= uint32_t(REXCVAR_GET(masseffect_native_edram4_stencil_copy_min_tiles)) &&
        EnsureStencilCopyEDRAM4();
    if (copy_stencil) {
      steps = edram4_import_stencil_only_ ? 0 : 1;
    } else if (edram4_import_stencil_only_) {
      steps = 9;
      first_step = 1;
      VkClearAttachment clear{};
      clear.aspectMask = VK_IMAGE_ASPECT_STENCIL_BIT;
      std::vector<VkClearRect> rects;
      const uint32_t dp = PitchTilesEDRAM(target);
      const uint32_t tw = 80u >> target.edram_msaa_x, th = 16u >> target.edram_msaa_y;
      for (uint32_t t = 0; t < count && dp;) {
        const uint32_t tile = target_start + t, col = tile % dp;
        const uint32_t n = std::min(count - t, dp - col);
        const uint32_t x = (col * tw) << target.raster_grid_x, y = (tile / dp) * th;
        if (x < target.width && y < target.height) {
          const VkRect2D run = IntersectRectEDRAM4(
              {{int32_t(x), int32_t(y)}, {std::min((n * tw) << target.raster_grid_x, target.width - x),
                                          std::min(th, target.height - y)}}, scissor);
          if (run.extent.width && run.extent.height) rects.push_back({run, 0, 1});
        }
        t += n;
      }
      if (!rects.empty()) dfn_.vkCmdClearAttachments(commands_work_, 1, &clear, uint32_t(rects.size()), rects.data());
    }
    if (::g_banjo_trace_edram) [[unlikely]]
      REXLOG_INFO("[trace] #{} EDRAM depth import {} -> {}: {} tiles, {} passes{}{}", draws_ ? draws_->Drawn() : 0,
                  DescribeEDRAM4(&source), DescribeEDRAM4(&target), count, steps,
                  copy_stencil ? " + stencil by the copy engine" : "",
                  stencil_replaced ? " (stencil replaced by the draw)" : "");
    if (steps > 1) {
      MarkGpu(kGpuEdramImport9);
      auto& n = edram4_import9_pairs_[fmt::format("{}{:03X}:{}x{}:mx{}my{}->{:03X}:{}x{}:mx{}my{}{}",
          source.edram_depth ? "D" : "C", source.edram_base, source.width, source.height, source.edram_msaa_x,
          source.edram_msaa_y, target.edram_base, target.width, target.height, target.edram_msaa_x,
          target.edram_msaa_y, StencilDeferredEDRAM4(source, source_start, count) ? " deferred" : "")];
      ++n.first;
      n.second += count;
    }
    const uint8_t bits_source = source_depth && !source_raw64 ? source.edram4_bits_stencil : uint8_t(255);
    target.edram4_bits_stencil |= bits_source;
    if (fetch_3d) {
      ++fetch3d_;
      if (!bits_source && REXCVAR_GET(masseffect_native_edram4_bits_stencil)) ++fetch3d_clear_only_;
    }
    const bool skip_bits = REXCVAR_GET(masseffect_native_edram4_bits_stencil);
    static const bool diag_import9_steps = REXCVAR_GET(banjo_diag_import9_steps);
    const bool diag_steps = diag_import9_steps && steps > 1;
    for (uint32_t step = first_step; step < steps; ++step) {
      if (step && skip_bits && !(bits_source & (1u << (step - 1)))) {
        ++edram4_bits_skipped_;
        continue;
      }
      if (diag_steps) SplitMarkGpu(((70u + step) << 16) | std::min(count, 0xFFFFu));
      constants.stencil_mask = step ? (1u << (step - 1)) : 0u;
      const uint32_t mask = step ? constants.stencil_mask : (keep_stencil ? 0u : 255u);
      const uint32_t pipeline_index = (source_depth ? 2u : source_raw64 ? 4u : 0u) + (step != 0);
      dfn_.vkCmdBindPipeline(commands_work_, VK_PIPELINE_BIND_POINT_GRAPHICS,
                               checks_cpu && pass->pipelines_fast[pipeline_index] ? pass->pipelines_fast[pipeline_index]
                                                                                  : pass->pipelines[pipeline_index]);
      dfn_.vkCmdSetStencilReference(commands_work_, VK_STENCIL_FACE_FRONT_AND_BACK, constants.stencil_mask);
      dfn_.vkCmdSetStencilWriteMask(commands_work_, VK_STENCIL_FACE_FRONT_AND_BACK, mask);
      dfn_.vkCmdPushConstants(commands_work_, layout_pipeline_import_depth_edram_,
                                VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(constants), &constants);
      dfn_.vkCmdDraw(commands_work_, 3, 1, 0, 0);
    }
    if (in_batch) {
      if (copy_stencil)
        edram4_batch_.copies_stencil.push_back({&source, &target, source_start, target_start, count, scissor});
    } else {
    if (diag_steps) SplitMarkGpu((79u << 16) | std::min(count, 0xFFFFu));
    dfn_.vkCmdEndRenderPass(commands_work_);
    if (diag_steps) SplitMarkGpu((80u << 16) | std::min(count, 0xFFFFu));
    if (copy_stencil && !CopyStencilEDRAM4(source, target, source_start, target_start, count, scissor))
      return FailureEDRAM4("copy-engine stencil import failed", target, &source);
    if (draws_) draws_->NotifyGraphicsExternalState();
    }
    if (++edram4_imports_ <= 32)
      REXLOG_INFO("[native] EDRAM mode4 {}->depth {:03X}/{} to {:03X}/{} tiles {}:{} count {} "
                  "(9-pass stencil fallback; hardware samples {}->{}, nativeMSimport={})",
                  source_depth ? "depth" : "color", source.edram_base, source.edram_format,
                  target.edram_base, target.edram_format,
                  source_start, target_start, count,
                  uint32_t(source.sample_count), uint32_t(target.sample_count), native_msaa_import);
    if (target.edram_format == 1 && !target.depth_float24_half && !edram4_float_import_warned_) {
      edram4_float_import_warned_ = true;
      REXLOG_WARN("[native] EDRAM mode4 D24FS8 import clamps guest depth >1: native unhalved host range "
                  "cannot preserve these raw float24 encodings; NOT conformance");
    }
    return true;
  }

  bool EnsureResolveDepthNative2xEDRAM4() {
    if (pipeline_resolve_depth_msaa2_edram_) return true;
    if (!AcceptsImportDepthNative2xEDRAM4(VK_FORMAT_D32_SFLOAT_S8_UINT) ||
        !layout_pipeline_conversion_depth_edram_) return false;
    if (!shader_resolve_depth_msaa2_edram_) {
      VkShaderModuleCreateInfo module{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
      module.codeSize = sizeof(shaders::me_depth_resolve_guestspace_msaa2_cs);
      module.pCode = shaders::me_depth_resolve_guestspace_msaa2_cs;
      if (dfn_.vkCreateShaderModule(device_, &module, nullptr,
                                     &shader_resolve_depth_msaa2_edram_) != VK_SUCCESS) return false;
    }
    VkComputePipelineCreateInfo pipeline{VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO};
    pipeline.stage = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0,
                      VK_SHADER_STAGE_COMPUTE_BIT, shader_resolve_depth_msaa2_edram_, "main", nullptr};
    pipeline.layout = layout_pipeline_conversion_depth_edram_;
    return dfn_.vkCreateComputePipelines(device_, VK_NULL_HANDLE, 1, &pipeline, nullptr,
                                          &pipeline_resolve_depth_msaa2_edram_) == VK_SUCCESS;
  }

  bool ResolverDepthGuestspaceEDRAM4(Image& source, Image& target,
      uint32_t sx, uint32_t sy, uint32_t dx, uint32_t dy, uint32_t width, uint32_t height,
      uint32_t raw_sample_select = 0) {
    if (!source.depth_float24_half || target.format != VK_FORMAT_R32_SFLOAT ||
        !target.resolved_depth_guestspace || !width || !height ||
        sx >= source.width || sy >= source.height || dx >= target.width || dy >= target.height ||
        width > source.width - sx || height > source.height - sy ||
        width > target.width - dx || height > target.height - dy)
      return FailureEDRAM4("guestspace depth resolve invalid contract/rectangle", target, &source);
    const bool native2x = IsDepthNative2xEDRAM4(source);
    if (!me::native::IsSingleSample(uint32_t(target.sample_count)) ||
        (!me::native::IsSingleSample(uint32_t(source.sample_count)) && !native2x))
      return FailureEDRAM4("guestspace depth resolve hardware sample contract unsupported", target, &source);
    const auto selected = native2x ? me::native::SanitizeNative2xDepthCopySampleSelect(raw_sample_select)
                                   : std::optional<uint32_t>(0);
    if (!selected || (native2x && !EnsureResolveDepthNative2xEDRAM4()))
      return FailureEDRAM4("native2x guestspace resolve selector/capability/resources unsupported", target, &source);
    const VkPipeline pipeline = native2x ? pipeline_resolve_depth_msaa2_edram_
                                        : pipelines_conversion_depth_edram_[3];
    if (!EnsureCapacityConversionEDRAM4("guestspace depth resolve"))
      return FailureEDRAM4("guestspace resolve cannot acquire recording slot", target, &source);
    ViewsDepthEDRAM* views = GetViewsDepthEDRAM4(source);
    if (!views || !pipeline)
      return FailureEDRAM4("guestspace depth resolve resources unavailable", target, &source);
    SlotWork& slot = slots_[slot_];
    VkDescriptorSet set = VK_NULL_HANDLE;
    VkDescriptorSetAllocateInfo allocate{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
    allocate.descriptorPool = slot.pool_conversion_depth_edram;
    allocate.descriptorSetCount = 1;
    allocate.pSetLayouts = &layout_conversion_depth_edram_;
    if (dfn_.vkAllocateDescriptorSets(device_, &allocate, &set) != VK_SUCCESS)
      return FailureEDRAM4("guestspace resolve descriptor allocation failed", target, &source);
    ++slot.conversions_edram;
    VkDescriptorImageInfo images[2] = {
        {sampler_depth_edram_, views->depth, VK_IMAGE_LAYOUT_GENERAL},
        {VK_NULL_HANDLE, target.view, VK_IMAGE_LAYOUT_GENERAL}};
    VkWriteDescriptorSet writes[2]{};
    for (uint32_t i = 0; i < 2; ++i) {
      writes[i].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
      writes[i].dstSet = set;
      writes[i].dstBinding = i;
      writes[i].descriptorCount = 1;
      writes[i].descriptorType = i ? VK_DESCRIPTOR_TYPE_STORAGE_IMAGE : VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
      writes[i].pImageInfo = &images[i];
    }
    dfn_.vkUpdateDescriptorSets(device_, 2, writes, 0, nullptr);
    struct Constants {
      uint32_t source_size[2], destination_size[2], source_offset[2], destination_offset[2], extent[2];
      float guest_factor;
      uint32_t sample_select;
    } constants{{source.width, source.height}, {target.width, target.height},
                {sx, sy}, {dx, dy}, {width, height}, 2.0f, *selected};
    static_assert(offsetof(Constants, sample_select) == 44 && sizeof(Constants) == 48);
    const uint32_t constant_bytes = native2x ? 48u : 44u;
    const bool lean = LeanBarriersKey() && me::native::AbOn(33);
    constexpr VkPipelineStageFlags kWriters =
        VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT |
        VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT | VK_PIPELINE_STAGE_TRANSFER_BIT |
        VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT |
        VK_PIPELINE_STAGE_VERTEX_SHADER_BIT;
    constexpr VkAccessFlags kWrites =
        VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT |
        VK_ACCESS_TRANSFER_WRITE_BIT | VK_ACCESS_SHADER_WRITE_BIT;
    VkMemoryBarrier before{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
    before.srcAccessMask = lean ? kWrites : VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT;
    before.dstAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT;
    dfn_.vkCmdPipelineBarrier(commands_work_, lean ? kWriters : VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
        VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0, 1, &before, 0, nullptr, 0, nullptr);
    if (lean) ++lean_resolve_barriers_;
    dfn_.vkCmdBindPipeline(commands_work_, VK_PIPELINE_BIND_POINT_COMPUTE, pipeline);
    dfn_.vkCmdBindDescriptorSets(commands_work_, VK_PIPELINE_BIND_POINT_COMPUTE,
        layout_pipeline_conversion_depth_edram_, 0, 1, &set, 0, nullptr);
    dfn_.vkCmdPushConstants(commands_work_, layout_pipeline_conversion_depth_edram_,
        VK_SHADER_STAGE_COMPUTE_BIT, 0, constant_bytes, &constants);
    dfn_.vkCmdDispatch(commands_work_, (width + 7) / 8, (height + 7) / 8, 1);
    VkMemoryBarrier after{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
    after.srcAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT;
    after.dstAccessMask = lean ? VkAccessFlags(VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT |
                                               VK_ACCESS_TRANSFER_READ_BIT | VK_ACCESS_TRANSFER_WRITE_BIT |
                                               VK_ACCESS_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT |
                                               VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_READ_BIT |
                                               VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT)
                               : VkAccessFlags(VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT);
    dfn_.vkCmdPipelineBarrier(commands_work_, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
        lean ? kWriters : VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 1, &after, 0, nullptr, 0, nullptr);
    return true;
  }

  bool ConvertDepthEDRAM4(Image& source, Image& target,
                             uint32_t source_start, uint32_t target_start, uint32_t count) {
    if (!source.edram_depth || target.edram_depth)
      return FailureEDRAM4("depth export source/destination class unsupported", target, &source);
    const VkImageView raw_destination = target.edram_64bpp ? GetViewRaw64EDRAM4(target) : VK_NULL_HANDLE;
    if (target.edram_64bpp && (!raw_destination || target.edram_format != 7))
      return FailureEDRAM4("raw FP16 UINT sampled/storage view unavailable", target, &source);
    const uint32_t pipeline = target.edram_64bpp ? 2u : target.format == VK_FORMAT_R8G8B8A8_UNORM ? 0u :
        (target.format == VK_FORMAT_R16G16B16A16_SFLOAT &&
         (target.edram_format == 2 || target.edram_format == 3)) ? 1u : UINT32_MAX;
    if (pipeline == UINT32_MAX || source.edram_format > 1 || !count) return false;
    ViewsDepthEDRAM* views = GetViewsDepthEDRAM4(source);
    if (!views) return false;
    if (!pipelines_conversion_depth_edram_[pipeline] ||
        !EnsureCapacityConversionEDRAM4("depth export")) return false;
    SlotWork& slot = slots_[slot_];
    VkDescriptorSet set = VK_NULL_HANDLE;
    VkDescriptorSetAllocateInfo allocate{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
    allocate.descriptorPool = slot.pool_conversion_depth_edram;
    allocate.descriptorSetCount = 1;
    allocate.pSetLayouts = &layout_conversion_depth_edram_;
    if (dfn_.vkAllocateDescriptorSets(device_, &allocate, &set) != VK_SUCCESS) return false;
    ++slot.conversions_edram;
    VkDescriptorImageInfo images[3] = {
        {sampler_depth_edram_, views->depth, VK_IMAGE_LAYOUT_GENERAL},
        {VK_NULL_HANDLE, raw_destination ? raw_destination : target.view, VK_IMAGE_LAYOUT_GENERAL},
        {sampler_depth_edram_, views->stencil, VK_IMAGE_LAYOUT_GENERAL}};
    VkWriteDescriptorSet writes[3]{};
    for (uint32_t i = 0; i < 3; ++i) {
      writes[i].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
      writes[i].dstSet = set;
      writes[i].dstBinding = i;
      writes[i].descriptorCount = 1;
      writes[i].descriptorType = i == 1 ? VK_DESCRIPTOR_TYPE_STORAGE_IMAGE
                                       : VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
      writes[i].pImageInfo = &images[i];
    }
    dfn_.vkUpdateDescriptorSets(device_, 3, writes, 0, nullptr);
    struct Constants {
      uint32_t source_size[2], target_size[2];
      uint32_t pitch_source, pitch_target, source_start, target_start, count;
      uint32_t source_format, target_format, source_64bpp, target_64bpp;
      uint32_t source_msaa_x, source_msaa_y, target_msaa_x, target_msaa_y;
    } constants{{source.width, source.height}, {target.width, target.height},
                PitchTilesEDRAM(source), PitchTilesEDRAM(target), source_start, target_start,
                count, uint32_t(source.edram_format) | (source.depth_float24_half ? 256u : 0u),
                target.edram_format, 0, uint32_t(target.edram_64bpp),
                source.edram_msaa_x, source.edram_msaa_y, target.edram_msaa_x, target.edram_msaa_y};
    static_assert(sizeof(Constants) == 68);
    if (draws_) draws_->FinishPass();
    if (edram4_batch_.active && !CloseImportBatchEDRAM4()) return false;
    if (edram4_batch_.compute_pending) {
      ++edram4_batch_saved_barriers_;
    } else {
    VkMemoryBarrier before{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
    before.srcAccessMask = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT;
    before.dstAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT;
    dfn_.vkCmdPipelineBarrier(commands_work_, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
                                VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0, 1, &before,
                                0, nullptr, 0, nullptr);
    }
    dfn_.vkCmdBindPipeline(commands_work_, VK_PIPELINE_BIND_POINT_COMPUTE,
                             pipelines_conversion_depth_edram_[pipeline]);
    dfn_.vkCmdBindDescriptorSets(commands_work_, VK_PIPELINE_BIND_POINT_COMPUTE,
                                   layout_pipeline_conversion_depth_edram_, 0, 1, &set, 0, nullptr);
    dfn_.vkCmdPushConstants(commands_work_, layout_pipeline_conversion_depth_edram_,
                              VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(constants), &constants);
    dfn_.vkCmdDispatch(commands_work_, (count * 80u + 7) / 8, 2, 1);
    if (edram4_batch_.active) {
      edram4_batch_.compute_pending = true;
    } else {
    VkMemoryBarrier after{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
    after.srcAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT;
    after.dstAccessMask = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT;
    dfn_.vkCmdPipelineBarrier(commands_work_, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                                VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 1, &after,
                                0, nullptr, 0, nullptr);
    }
    if (++edram4_exports_ <= 32)
      REXLOG_INFO("[native] EDRAM mode4 depth->color {:03X}/{} to {:03X}/{} tiles {}:{} count {} "
                  "guest MSAA source {}{} destination {}{} (single-sample approximation)",
                  source.edram_base, source.edram_format, target.edram_base, target.edram_format,
                  source_start, target_start, count, source.edram_msaa_x, source.edram_msaa_y,
                  target.edram_msaa_x, target.edram_msaa_y);
    return true;
  }

  VkImageView GetViewRaw64RTEDRAM4(Image& image) {
    if (!raw64_edram_supported_ || image.format != VK_FORMAT_R16G16B16A16_SFLOAT) return VK_NULL_HANDLE;
    auto [it, fresh] = views_raw64_rt_edram_.try_emplace(image.image, VK_NULL_HANDLE);
    if (fresh) {
      VkImageViewCreateInfo view{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
      view.image = image.image;
      view.viewType = VK_IMAGE_VIEW_TYPE_2D;
      view.format = VK_FORMAT_R16G16B16A16_UINT;
      view.subresourceRange = kRangeColor;
      VkImageViewUsageCreateInfo usage{VK_STRUCTURE_TYPE_IMAGE_VIEW_USAGE_CREATE_INFO};
      usage.usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
      view.pNext = &usage;
      if (dfn_.vkCreateImageView(device_, &view, nullptr, &it->second) != VK_SUCCESS) {
        views_raw64_rt_edram_.erase(it);
        return VK_NULL_HANDLE;
      }
    }
    return it->second;
  }

  PassConversionColorFrag* EnsureConversionColorFrag(VkFormat format, uint32_t variant) {
    if (conv_color_frag_failed_ || !sampler_depth_edram_) return nullptr;
    const auto fail = [&]() -> PassConversionColorFrag* {
      conv_color_frag_failed_ = true;
      REXLOG_WARN("[native] EDRAM mode4 fragment color conversions unavailable: compute path");
      return nullptr;
    };
    if (!layout_conv_color_frag_) {
      VkDescriptorSetLayoutBinding binding{};
      binding.binding = 0;
      binding.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
      binding.descriptorCount = 1;
      binding.stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT;
      VkDescriptorSetLayoutCreateInfo layout{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
      layout.bindingCount = 1;
      layout.pBindings = &binding;
      if (dfn_.vkCreateDescriptorSetLayout(device_, &layout, nullptr, &layout_conv_color_frag_) != VK_SUCCESS)
        return fail();
      VkPushConstantRange range{VK_SHADER_STAGE_FRAGMENT_BIT, 0, 68};
      VkPipelineLayoutCreateInfo pipeline_layout{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
      pipeline_layout.setLayoutCount = 1;
      pipeline_layout.pSetLayouts = &layout_conv_color_frag_;
      pipeline_layout.pushConstantRangeCount = 1;
      pipeline_layout.pPushConstantRanges = &range;
      if (dfn_.vkCreatePipelineLayout(device_, &pipeline_layout, nullptr, &layout_pipeline_conv_color_frag_) !=
          VK_SUCCESS)
        return fail();
      VkShaderModuleCreateInfo module{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
      module.codeSize = sizeof(shaders::me_edram_import_vs);
      module.pCode = shaders::me_edram_import_vs;
      if (dfn_.vkCreateShaderModule(device_, &module, nullptr, &vs_conv_color_frag_) != VK_SUCCESS) return fail();
      module.codeSize = sizeof(shaders::me_edram_color_to_color_fs);
      module.pCode = shaders::me_edram_color_to_color_fs;
      if (dfn_.vkCreateShaderModule(device_, &module, nullptr, &fs_conv_color_frag_) != VK_SUCCESS) return fail();
      module.codeSize = sizeof(shaders::me_edram_r64_to_r64_fs);
      module.pCode = shaders::me_edram_r64_to_r64_fs;
      if (dfn_.vkCreateShaderModule(device_, &module, nullptr, &fs_conv_r64_frag_) != VK_SUCCESS) return fail();
      VkDescriptorPoolSize size{VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, kConversionsEDRAMPerSlot};
      VkDescriptorPoolCreateInfo pool{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
      pool.maxSets = kConversionsEDRAMPerSlot;
      pool.poolSizeCount = 1;
      pool.pPoolSizes = &size;
      for (auto& slot : slots_)
        if (dfn_.vkCreateDescriptorPool(device_, &pool, nullptr, &slot.pool_conv_color_frag) != VK_SUCCESS)
          return fail();
    }
    if (variant == 2 && !fs_resolve_copy_) {
      VkShaderModuleCreateInfo module{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
      module.codeSize = sizeof(shaders::sa2_resolve_copy_fs);
      module.pCode = shaders::sa2_resolve_copy_fs;
      if (dfn_.vkCreateShaderModule(device_, &module, nullptr, &fs_resolve_copy_) != VK_SUCCESS) {
        fs_resolve_copy_ = VK_NULL_HANDLE;
        return nullptr;
      }
    }
    auto [it, new_value] = passes_conv_color_frag_.try_emplace(uint64_t(uint32_t(format)) | (uint64_t(variant) << 32));
    PassConversionColorFrag& pass = it->second;
    if (!new_value) return pass.render_pass && pass.pipeline ? &pass : nullptr;
    const auto fail_pass = [&]() -> PassConversionColorFrag* {
      if (variant != 2) return fail();
      REXLOG_WARN("[native] targets: the resolve copy pass (banjo_gpu_resolve_draw) could not be created: copies as "
                  "before");
      return nullptr;
    };
    VkAttachmentDescription attachment{};
    attachment.format = format;
    attachment.samples = VK_SAMPLE_COUNT_1_BIT;
    attachment.loadOp = VK_ATTACHMENT_LOAD_OP_LOAD;
    attachment.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
    attachment.stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
    attachment.stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
    attachment.initialLayout = attachment.finalLayout = VK_IMAGE_LAYOUT_GENERAL;
    VkAttachmentReference reference{0, VK_IMAGE_LAYOUT_GENERAL};
    VkSubpassDescription subpass{};
    subpass.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
    subpass.colorAttachmentCount = 1;
    subpass.pColorAttachments = &reference;
    VkSubpassDependency dependencies[2]{};
    dependencies[0].srcSubpass = VK_SUBPASS_EXTERNAL;
    dependencies[0].dstSubpass = 0;
    dependencies[0].srcStageMask = VK_PIPELINE_STAGE_ALL_COMMANDS_BIT;
    dependencies[0].dstStageMask = VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT | VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
    dependencies[0].srcAccessMask = REXCVAR_GET(masseffect_native_pass_narrow_dependency)
        ? VkAccessFlags(VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT | VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT |
                        VK_ACCESS_TRANSFER_WRITE_BIT)
        : VkAccessFlags(VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT);
    dependencies[0].dstAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_COLOR_ATTACHMENT_READ_BIT |
                                    VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
    dependencies[1].srcSubpass = 0;
    dependencies[1].dstSubpass = VK_SUBPASS_EXTERNAL;
    dependencies[1].srcStageMask = VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT | VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
    dependencies[1].dstStageMask = VK_PIPELINE_STAGE_ALL_COMMANDS_BIT;
    dependencies[1].srcAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_COLOR_ATTACHMENT_READ_BIT |
                                    VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
    dependencies[1].dstAccessMask = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT;
    if (variant == 2) {
      dependencies[0].srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT |
                                      VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT | VK_ACCESS_TRANSFER_WRITE_BIT |
                                      VK_ACCESS_SHADER_WRITE_BIT;
      dependencies[1].srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
      dependencies[1].dstStageMask = VK_PIPELINE_STAGE_VERTEX_SHADER_BIT | VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT |
                                     VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_TRANSFER_BIT |
                                     VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT |
                                     VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT |
                                     VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT;
      dependencies[1].dstAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_TRANSFER_READ_BIT |
                                      VK_ACCESS_TRANSFER_WRITE_BIT | VK_ACCESS_COLOR_ATTACHMENT_READ_BIT |
                                      VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT |
                                      VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_READ_BIT |
                                      VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;
    }
    VkRenderPassCreateInfo render_pass{VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO};
    render_pass.attachmentCount = 1;
    render_pass.pAttachments = &attachment;
    render_pass.subpassCount = 1;
    render_pass.pSubpasses = &subpass;
    render_pass.dependencyCount = 2;
    render_pass.pDependencies = dependencies;
    if (dfn_.vkCreateRenderPass(device_, &render_pass, nullptr, &pass.render_pass) != VK_SUCCESS) return fail_pass();
    VkPipelineShaderStageCreateInfo stages[2]{};
    stages[0].sType = stages[1].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
    stages[0].stage = VK_SHADER_STAGE_VERTEX_BIT;
    stages[0].module = vs_conv_color_frag_;
    stages[0].pName = "main";
    stages[1].stage = VK_SHADER_STAGE_FRAGMENT_BIT;
    stages[1].module = variant == 2 ? fs_resolve_copy_ : variant ? fs_conv_r64_frag_ : fs_conv_color_frag_;
    stages[1].pName = "main";
    VkPipelineVertexInputStateCreateInfo vertex{VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
    VkPipelineInputAssemblyStateCreateInfo assembly{VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO};
    assembly.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
    VkPipelineViewportStateCreateInfo viewport{VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO};
    viewport.viewportCount = viewport.scissorCount = 1;
    VkPipelineRasterizationStateCreateInfo raster{VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO};
    raster.polygonMode = VK_POLYGON_MODE_FILL;
    raster.cullMode = VK_CULL_MODE_NONE;
    raster.frontFace = VK_FRONT_FACE_COUNTER_CLOCKWISE;
    raster.lineWidth = 1.0f;
    VkPipelineMultisampleStateCreateInfo multisample{VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO};
    multisample.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;
    VkPipelineColorBlendAttachmentState blend_attachment{};
    blend_attachment.blendEnable = VK_FALSE;
    blend_attachment.colorWriteMask = VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT |
                                      VK_COLOR_COMPONENT_B_BIT | VK_COLOR_COMPONENT_A_BIT;
    VkPipelineColorBlendStateCreateInfo color{VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO};
    color.attachmentCount = 1;
    color.pAttachments = &blend_attachment;
    const VkDynamicState dynamic_states[] = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR};
    VkPipelineDynamicStateCreateInfo dynamic{VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO};
    dynamic.dynamicStateCount = uint32_t(std::size(dynamic_states));
    dynamic.pDynamicStates = dynamic_states;
    VkGraphicsPipelineCreateInfo pipeline{VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO};
    pipeline.stageCount = 2;
    pipeline.pStages = stages;
    pipeline.pVertexInputState = &vertex;
    pipeline.pInputAssemblyState = &assembly;
    pipeline.pViewportState = &viewport;
    pipeline.pRasterizationState = &raster;
    pipeline.pMultisampleState = &multisample;
    pipeline.pColorBlendState = &color;
    pipeline.pDynamicState = &dynamic;
    pipeline.layout = layout_pipeline_conv_color_frag_;
    pipeline.renderPass = pass.render_pass;
    if (dfn_.vkCreateGraphicsPipelines(device_, VK_NULL_HANDLE, 1, &pipeline, nullptr, &pass.pipeline) != VK_SUCCESS)
      return fail_pass();
    return &pass;
  }

  bool ResolveColorFrag(Image& source, Image& target, int32_t sx, int32_t sy, uint32_t dx, uint32_t dy,
                        uint32_t width, uint32_t height) {
    if (!resolve_draw_read_) {
      resolve_draw_read_ = true;
      resolve_draw_on_ =
          banjo::EnhancementActive(banjo::EnhancementGroup::kNonCpu, REXCVAR_GET(banjo_gpu_resolve_draw));
    }
    if (!resolve_draw_on_ || conv_color_frag_failed_ || !sampler_depth_edram_) return false;
    if (source.format != VK_FORMAT_R8G8B8A8_UNORM || target.format != VK_FORMAT_R8G8B8A8_UNORM ||
        source.image == target.image || !source.view || !target.view || !width || !height ||
        source.guest_width || source.guest_height || target.guest_width || target.guest_height ||
        source.raster_grid_x || target.raster_grid_x ||
        !me::native::IsSingleSample(uint32_t(source.sample_count)) ||
        !me::native::IsSingleSample(uint32_t(target.sample_count)) || sx < 0 || sy < 0 ||
        uint64_t(sx) + width > source.width || uint64_t(sy) + height > source.height ||
        uint64_t(dx) + width > target.width || uint64_t(dy) + height > target.height ||
        slots_[slot_].conversions_edram >= kConversionsEDRAMPerSlot) {
      ++resolve_draws_declined_;
      return false;
    }
    PassConversionColorFrag* pass = EnsureConversionColorFrag(VK_FORMAT_R8G8B8A8_UNORM, 2);
    if (!pass) {
      ++resolve_draws_declined_;
      return false;
    }
    auto [framebuffer, new_value] = framebuffers_conv_color_frag_.try_emplace({target.image, 2u}, VK_NULL_HANDLE);
    if (new_value) {
      VkFramebufferCreateInfo info{VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO};
      info.renderPass = pass->render_pass;
      info.attachmentCount = 1;
      info.pAttachments = &target.view;
      info.width = target.width;
      info.height = target.height;
      info.layers = 1;
      if (dfn_.vkCreateFramebuffer(device_, &info, nullptr, &framebuffer->second) != VK_SUCCESS) {
        framebuffers_conv_color_frag_.erase(framebuffer);
        ++resolve_draws_declined_;
        return false;
      }
    }
    const VkFramebuffer framebuffer_copy = framebuffer->second;
    if (draws_) draws_->FinishPass();
    if (edram4_batch_.active) {
      CloseComputeBatchEDRAM4();
      if (!CloseImportBatchEDRAM4()) {
        ++resolve_draws_declined_;
        return false;
      }
    }
    SlotWork& slot = slots_[slot_];
    VkDescriptorSet set = VK_NULL_HANDLE;
    VkDescriptorSetAllocateInfo reserve{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
    reserve.descriptorPool = slot.pool_conv_color_frag;
    reserve.descriptorSetCount = 1;
    reserve.pSetLayouts = &layout_conv_color_frag_;
    if (dfn_.vkAllocateDescriptorSets(device_, &reserve, &set) != VK_SUCCESS) {
      ++resolve_draws_declined_;
      return false;
    }
    ++slot.conversions_edram;
    VkDescriptorImageInfo sampled{sampler_depth_edram_, source.view, VK_IMAGE_LAYOUT_GENERAL};
    VkWriteDescriptorSet write{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
    write.dstSet = set;
    write.dstBinding = 0;
    write.descriptorCount = 1;
    write.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
    write.pImageInfo = &sampled;
    dfn_.vkUpdateDescriptorSets(device_, 1, &write, 0, nullptr);
    const int32_t delta[2] = {sx - int32_t(dx), sy - int32_t(dy)};
    const VkRect2D area{{int32_t(dx), int32_t(dy)}, {width, height}};
    VkRenderPassBeginInfo begin{VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO};
    begin.renderPass = pass->render_pass;
    begin.framebuffer = framebuffer_copy;
    begin.renderArea = area;
    dfn_.vkCmdBeginRenderPass(commands_work_, &begin, VK_SUBPASS_CONTENTS_INLINE);
    const VkViewport viewport{float(dx), float(dy), float(width), float(height), 0, 1};
    dfn_.vkCmdSetViewport(commands_work_, 0, 1, &viewport);
    dfn_.vkCmdSetScissor(commands_work_, 0, 1, &area);
    dfn_.vkCmdBindPipeline(commands_work_, VK_PIPELINE_BIND_POINT_GRAPHICS, pass->pipeline);
    dfn_.vkCmdBindDescriptorSets(commands_work_, VK_PIPELINE_BIND_POINT_GRAPHICS,
                                 layout_pipeline_conv_color_frag_, 0, 1, &set, 0, nullptr);
    dfn_.vkCmdPushConstants(commands_work_, layout_pipeline_conv_color_frag_, VK_SHADER_STAGE_FRAGMENT_BIT, 0,
                            sizeof(delta), delta);
    dfn_.vkCmdDraw(commands_work_, 3, 1, 0, 0);
    dfn_.vkCmdEndRenderPass(commands_work_);
    if (draws_) draws_->NotifyGraphicsExternalState();
    if (++resolve_draws_ == 1)
      REXLOG_INFO("[native] targets: resolves drawn on the 3D engine (banjo_gpu_resolve_draw): first one {}x{} at "
                  "{},{} -> {},{}", width, height, sx, sy, dx, dy);
    return true;
  }

  bool ConvertAliasColorFragEDRAM4(Image& source, Image& target, uint32_t source_start,
                                     uint32_t target_start, uint32_t count) {
    const auto NoFrag = [&](uint32_t reason) {
      ++conv_color_frag_reasons_[std::min<uint32_t>(reason, 15)];
      return false;
    };
    if (conv_color_frag_failed_ || !count || source.edram_64bpp != target.edram_64bpp ||
        source.edram_depth || target.edram_depth || source.guest_width || target.guest_width ||
        !me::native::IsSingleSample(uint32_t(source.sample_count)) ||
        !me::native::IsSingleSample(uint32_t(target.sample_count)))
      return NoFrag(0);
    const bool source_8888 = source.format == VK_FORMAT_R8G8B8A8_UNORM;
    const bool target_8888 = target.format == VK_FORMAT_R8G8B8A8_UNORM;
    const uint32_t variant = source.edram_64bpp ? 1u : 0u;
    if (variant == 0) {
      if ((source_8888 && target_8888) ||
          (!source_8888 && source.format != VK_FORMAT_R16G16B16A16_SFLOAT) ||
          (!target_8888 && target.format != VK_FORMAT_R16G16B16A16_SFLOAT))
        return NoFrag(1);
    } else if (!target.edram_64bpp || source.format != VK_FORMAT_R16G16B16A16_SFLOAT ||
               target.format != VK_FORMAT_R16G16B16A16_SFLOAT) {
      return NoFrag(2);
    }
    if (!PitchTilesEDRAM(source) || !PitchTilesEDRAM(target)) return NoFrag(3);
    VkRect2D scissor;
    {
      const uint32_t pitch = PitchTilesEDRAM(target);
      const uint32_t tile_w = 80u >> (uint32_t(target.edram_64bpp) + target.edram_msaa_x);
      const uint32_t tile_h = 16u >> target.edram_msaa_y;
      const uint32_t first = target_start / pitch, last = (target_start + count - 1) / pitch;
      const uint32_t sx = first == last ? (target_start % pitch) * tile_w : 0;
      const uint32_t sy = first * tile_h;
      const uint32_t right = first == last
          ? std::min(target.width, ((target_start + count - 1) % pitch + 1) * tile_w) : target.width;
      const uint32_t bottom = std::min(target.height, (last + 1) * tile_h);
      if (!tile_w || !tile_h || sx >= target.width || sy >= target.height || right <= sx || bottom <= sy)
        return NoFrag(4);
      scissor = {{int32_t(sx), int32_t(sy)}, {right - sx, bottom - sy}};
    }
    VkImageView view_source = source.view, view_target = target.view;
    if (variant) {
      view_source = GetViewRaw64EDRAM4(source);
      view_target = GetViewRaw64RTEDRAM4(target);
      if (!view_source || !view_target) return NoFrag(5);
    }
    PassConversionColorFrag* pass = EnsureConversionColorFrag(
        variant ? VK_FORMAT_R16G16B16A16_UINT : target.format, variant);
    if (!pass) return NoFrag(6);
    auto [framebuffer, new_value] = framebuffers_conv_color_frag_.try_emplace({target.image, variant}, VK_NULL_HANDLE);
    if (new_value) {
      VkFramebufferCreateInfo info{VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO};
      info.renderPass = pass->render_pass;
      info.attachmentCount = 1;
      info.pAttachments = &view_target;
      info.width = target.width;
      info.height = target.height;
      info.layers = 1;
      if (dfn_.vkCreateFramebuffer(device_, &info, nullptr, &framebuffer->second) != VK_SUCCESS) {
        framebuffers_conv_color_frag_.erase(framebuffer);
        return NoFrag(7);
      }
    }
    const VkFramebuffer framebuffer_conversion = framebuffer->second;
    if (!EnsureCapacityConversionEDRAM4("color alias")) return false;
    LabelMarkGpu(((16u + (variant ? 4u : source_8888 ? 2u : target_8888 ? 1u : 3u)) << 16) |
                      std::min(count, 0xFFFFu));
    SlotWork& slot = slots_[slot_];
    VkDescriptorSet set = VK_NULL_HANDLE;
    VkDescriptorSetAllocateInfo reserve{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
    reserve.descriptorPool = slot.pool_conv_color_frag;
    reserve.descriptorSetCount = 1;
    reserve.pSetLayouts = &layout_conv_color_frag_;
    if (dfn_.vkAllocateDescriptorSets(device_, &reserve, &set) != VK_SUCCESS) return false;
    ++slot.conversions_edram;
    VkDescriptorImageInfo sampled{sampler_depth_edram_, view_source, VK_IMAGE_LAYOUT_GENERAL};
    VkWriteDescriptorSet write{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
    write.dstSet = set;
    write.dstBinding = 0;
    write.descriptorCount = 1;
    write.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
    write.pImageInfo = &sampled;
    dfn_.vkUpdateDescriptorSets(device_, 1, &write, 0, nullptr);
    struct Constants {
      uint32_t source_size[2], target_size[2];
      uint32_t pitch_source, pitch_target, source_start, target_start, count;
      uint32_t source_format, target_format, source_64bpp, target_64bpp;
      uint32_t source_msaa_x, source_msaa_y, target_msaa_x, target_msaa_y;
    } constants{{source.width, source.height}, {target.width, target.height},
                 PitchTilesEDRAM(source), PitchTilesEDRAM(target), source_start, target_start, count,
                 uint32_t(source.edram_format) | (source_8888 ? 0x10000u : 0u),
                 uint32_t(target.edram_format) | (target_8888 ? 0x10000u : 0u), variant, variant,
                 source.edram_msaa_x, source.edram_msaa_y, target.edram_msaa_x, target.edram_msaa_y};
    static_assert(sizeof(Constants) == 68);
    if (draws_) draws_->FinishPass();
    if (edram4_batch_.active) {
      CloseComputeBatchEDRAM4();
      if (!CloseImportBatchEDRAM4()) return false;
    }
    VkRenderPassBeginInfo begin{VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO};
    begin.renderPass = pass->render_pass;
    begin.framebuffer = framebuffer_conversion;
    begin.renderArea = scissor;
    dfn_.vkCmdBeginRenderPass(commands_work_, &begin, VK_SUBPASS_CONTENTS_INLINE);
    const VkViewport viewport{float(scissor.offset.x), float(scissor.offset.y), float(scissor.extent.width),
                              float(scissor.extent.height), 0, 1};
    dfn_.vkCmdSetViewport(commands_work_, 0, 1, &viewport);
    dfn_.vkCmdSetScissor(commands_work_, 0, 1, &scissor);
    dfn_.vkCmdBindPipeline(commands_work_, VK_PIPELINE_BIND_POINT_GRAPHICS, pass->pipeline);
    dfn_.vkCmdBindDescriptorSets(commands_work_, VK_PIPELINE_BIND_POINT_GRAPHICS,
                                 layout_pipeline_conv_color_frag_, 0, 1, &set, 0, nullptr);
    dfn_.vkCmdPushConstants(commands_work_, layout_pipeline_conv_color_frag_, VK_SHADER_STAGE_FRAGMENT_BIT, 0,
                            sizeof(constants), &constants);
    dfn_.vkCmdDraw(commands_work_, 3, 1, 0, 0);
    dfn_.vkCmdEndRenderPass(commands_work_);
    if (draws_) draws_->NotifyGraphicsExternalState();
    if (++conv_color_frag_uses_ == 1)
      REXLOG_INFO("[native] EDRAM mode4 color conversions as fragment passes (masseffect_native_conversion_frag): "
                  "first one {:03X}/f{} -> {:03X}/f{}, {} tiles, rect {},{}+{}x{}",
                  source.edram_base, source.edram_format, target.edram_base, target.edram_format, count,
                  scissor.offset.x, scissor.offset.y, scissor.extent.width, scissor.extent.height);
    return true;
  }

  bool ConvertAliasEDRAM(Image& source, Image& target,
                           uint32_t tile_source_start = 0,
                           uint32_t tile_target_start = 0,
                           uint32_t tiles_count = 0) {
    uint32_t pipeline = UINT32_MAX;
    if (source.format == VK_FORMAT_R16G16B16A16_SFLOAT &&
        target.format == VK_FORMAT_R8G8B8A8_UNORM) {
      pipeline = 0;
    } else if (source.format == VK_FORMAT_R8G8B8A8_UNORM &&
               target.format == VK_FORMAT_R16G16B16A16_SFLOAT) {
      pipeline = 1;
    } else if (source.format == VK_FORMAT_R16G16B16A16_SFLOAT &&
               target.format == VK_FORMAT_R16G16B16A16_SFLOAT) {
      pipeline = 2;
    } else {
      return false;
    }
    const bool raw_alias = REXCVAR_GET(masseffect_native_edram_alias_mode) == 4 &&
                           (source.edram_64bpp || target.edram_64bpp);
    VkImageView raw_source = VK_NULL_HANDLE, raw_destination = VK_NULL_HANDLE;
    if (raw_alias) {
      if (source.edram_64bpp) raw_source = GetViewRaw64EDRAM4(source);
      if (target.edram_64bpp) raw_destination = GetViewRaw64EDRAM4(target);
      if ((source.edram_64bpp && !raw_source) || (target.edram_64bpp && !raw_destination))
        return FailureEDRAM4("raw FP16 color alias UINT views unavailable", target, &source);
      pipeline = source.edram_64bpp
          ? (target.edram_64bpp ? 8u : target.format == VK_FORMAT_R8G8B8A8_UNORM ? 4u : 6u)
          : source.format == VK_FORMAT_R8G8B8A8_UNORM ? 5u : 7u;
    }
    if ((pipeline <= 2 || pipeline == 8) && tiles_count && REXCVAR_GET(masseffect_native_edram_alias_mode) == 4 &&
        REXCVAR_GET(masseffect_native_conversion_frag) &&
        ConvertAliasColorFragEDRAM4(source, target, tile_source_start, tile_target_start, tiles_count))
      return true;
    else if ((pipeline <= 2 || pipeline == 8) && tiles_count && REXCVAR_GET(masseffect_native_conversion_frag))
      ++conv_color_frag_rejections_;
    if (pipeline >= pipelines_conversion_edram_.size() ||
        pipelines_conversion_edram_[pipeline] == VK_NULL_HANDLE ||
        !EnsureCapacityConversionEDRAM4("color alias")) {
      return false;
    }
    LabelMarkGpu(((pipeline + 1u) << 16) | std::min(tiles_count, 0xFFFFu));
    SlotWork& slot = slots_[slot_];
    VkDescriptorSet set = VK_NULL_HANDLE;
    VkDescriptorSetAllocateInfo reserve{};
    reserve.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
    reserve.descriptorPool = slot.pool_conversion_edram;
    reserve.descriptorSetCount = 1;
    reserve.pSetLayouts = &layout_conversion_edram_;
    if (dfn_.vkAllocateDescriptorSets(device_, &reserve, &set) != VK_SUCCESS) {
      return false;
    }
    ++slot.conversions_edram;
    const VkDescriptorImageInfo images[2] = {
        {VK_NULL_HANDLE, raw_source ? raw_source : source.view, VK_IMAGE_LAYOUT_GENERAL},
        {VK_NULL_HANDLE, raw_destination ? raw_destination : target.view, VK_IMAGE_LAYOUT_GENERAL},
    };
    VkWriteDescriptorSet writes[2]{};
    for (uint32_t i = 0; i < 2; ++i) {
      writes[i].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
      writes[i].dstSet = set;
      writes[i].dstBinding = i;
      writes[i].descriptorCount = 1;
      writes[i].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
      writes[i].pImageInfo = &images[i];
    }
    dfn_.vkUpdateDescriptorSets(device_, 2, writes, 0, nullptr);

    struct ConstantsConversion {
      uint32_t source_size[2];
      uint32_t target_size[2];
      uint32_t pitch_tiles_source;
      uint32_t pitch_tiles_target;
      uint32_t tile_source_start;
      uint32_t tile_target_start;
      uint32_t tiles_count;
      uint32_t source_format;
      uint32_t target_format;
      uint32_t source_64bpp;
      uint32_t target_64bpp;
      uint32_t source_msaa_x, source_msaa_y;
      uint32_t target_msaa_x, target_msaa_y;
    } constants = {{source.width, source.height},
                     {target.width, target.height},
                     PitchTilesEDRAM(source),
                     PitchTilesEDRAM(target),
                     tile_source_start,
                     tile_target_start,
                     tiles_count,
                     source.edram_format,
                     target.edram_format,
                     uint32_t(source.edram_64bpp),
                     uint32_t(target.edram_64bpp),
                     source.edram_msaa_x, source.edram_msaa_y,
                     target.edram_msaa_x, target.edram_msaa_y};
    static_assert(sizeof(ConstantsConversion) == 68);
    VkMemoryBarrier before{};
    before.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER;
    before.srcAccessMask = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT;
    before.dstAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT;
    if (edram4_batch_.active && !CloseImportBatchEDRAM4()) return false;
    if (edram4_batch_.compute_pending)
      ++edram4_batch_saved_barriers_;
    else
    dfn_.vkCmdPipelineBarrier(
        commands_work_, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
        VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0, 1, &before, 0, nullptr, 0, nullptr);
    dfn_.vkCmdBindPipeline(commands_work_, VK_PIPELINE_BIND_POINT_COMPUTE,
                           pipelines_conversion_edram_[pipeline]);
    dfn_.vkCmdBindDescriptorSets(commands_work_, VK_PIPELINE_BIND_POINT_COMPUTE,
                                 layout_pipeline_conversion_edram_, 0, 1, &set, 0, nullptr);
    dfn_.vkCmdPushConstants(commands_work_, layout_pipeline_conversion_edram_,
                            VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(constants), &constants);
    const uint32_t dispatch_width = tiles_count
                                        ? tiles_count * xenos::kEdramTileWidthSamples
                                        : constants.pitch_tiles_target * xenos::kEdramTileWidthSamples;
    const uint32_t dispatch_height = tiles_count ? xenos::kEdramTileHeightSamples
                                                   : target.height << target.edram_msaa_y;
    dfn_.vkCmdDispatch(commands_work_, (dispatch_width + 7) / 8,
                       (dispatch_height + 7) / 8, 1);
    if (edram4_batch_.active) {
      edram4_batch_.compute_pending = true;
      return true;
    }
    VkMemoryBarrier after{};
    after.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER;
    after.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT;
    after.dstAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT |
                             VK_ACCESS_TRANSFER_READ_BIT | VK_ACCESS_TRANSFER_WRITE_BIT |
                             VK_ACCESS_COLOR_ATTACHMENT_READ_BIT |
                             VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
    dfn_.vkCmdPipelineBarrier(
        commands_work_, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
        VK_PIPELINE_STAGE_VERTEX_SHADER_BIT | VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT |
            VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_TRANSFER_BIT |
            VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
        0, 1, &after, 0, nullptr, 0, nullptr);
    return true;
  }

  Image* GetDepth(uint32_t base, uint32_t format, uint32_t pitch) {
    const int32_t alias_mode = REXCVAR_GET(masseffect_native_edram_alias_mode);
    const bool samples_x = REXCVAR_GET(masseffect_native_depth_samples_x);
    const uint64_t memo_in = (uint64_t(uint32_t(alias_mode) & 0xFF) << 48) | (uint64_t(samples_x) << 47) |
                             (uint64_t(depth_raster_grid_eligible_) << 46) |
                             (uint64_t(msaa_edram_actual_ & 0xF) << 40) | (uint64_t(base & 0xFFFFF) << 20) |
                             (uint64_t(format & 0xF) << 16) | (pitch & 0xFFFF);
    TargetMemo& memo = depth_memo_[(base ^ (pitch >> 4)) & 3];
    const bool active = TargetMemoActive();
    if (active && memo.in == memo_in)
      return TargetMemoHit(memo.image, &TargetsVulkan::GetDepthLookup, base, format, pitch, "depth target");
    Image* const found = GetDepthLookup(base, format, pitch);
    if (found && active && base <= 0xFFFFF && format <= 0xF && pitch <= 0xFFFF && msaa_edram_actual_ <= 0xF)
      memo = {memo_in, found};
    return found;
  }

  Image* GetDepthLookup(uint32_t base, uint32_t format, uint32_t pitch) {
    if (!pitch || format_depth_ == VK_FORMAT_UNDEFINED) {
      Reject(11, "no depth target (pitch 0 or format unavailable)");
      return nullptr;
    }
    const bool half = format == 1 && REXCVAR_GET(masseffect_native_edram_alias_mode) == 4;
    const VkFormat host_format = half ? VK_FORMAT_D32_SFLOAT_S8_UINT : format_depth_;
    if (half) {
      if (d32s8_supported_ < 0) {
        VkFormatProperties props{};
        vulkan_device_->vulkan_instance()->functions().vkGetPhysicalDeviceFormatProperties(
            vulkan_device_->physical_device(), host_format, &props);
        const VkFormatFeatureFlags needed = VK_FORMAT_FEATURE_DEPTH_STENCIL_ATTACHMENT_BIT |
            VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT | VK_FORMAT_FEATURE_TRANSFER_SRC_BIT |
            VK_FORMAT_FEATURE_TRANSFER_DST_BIT;
        d32s8_supported_ = (props.optimalTilingFeatures & needed) == needed ? 1 : 0;
      }
      if (!d32s8_supported_) {
        Reject(12, "MODE4 half-range requires sampled D32S8 attachment and transfers");
        return nullptr;
      }
    }
    const auto raster_grid = me::native::GetMsaaRasterGrid(
        REXCVAR_GET(masseffect_native_depth_samples_x) &&
          REXCVAR_GET(masseffect_native_edram_alias_mode) == 4,
        msaa_edram_actual_, depth_raster_grid_eligible_);
    if (!raster_grid.valid) {
      Reject(12, "invalid depth MSAA raster grid");
      return nullptr;
    }
    const uint32_t grid_x_log2 = raster_grid.grid_x == 2 ? 1u : 0u;
    const uint64_t key = (uint64_t(grid_x_log2) << 49) |
                           (uint64_t(half) << 48) | (uint64_t(msaa_edram_actual_) << 32) |
                           (uint64_t(base) << 20) | (uint64_t(format) << 16) | pitch;
    auto it = depths_.find(key);
    if (it != depths_.end()) {
      return &it->second;
    }
    const uint32_t height = std::min(kMaxTargetHeight, std::max<uint32_t>(720, (pitch + 15) & ~15u));
    uint32_t image_width = pitch, image_height = height;
    uint32_t guest_width = 0, guest_height = 0;
    if (pitch == kSideShadows && height == kSideShadows) {
      if (scale_shadows_ == 0) {
        scale_shadows_ = uint32_t(std::clamp(REXCVAR_GET(masseffect_native_shadows_scale), 50, 100));
        if (!blit_ || !scalable_depth_) {
          scale_shadows_ = 100;
        }
      }
      if (scale_shadows_ < 100) {
        image_width = std::max<uint32_t>(64, ((pitch * scale_shadows_ / 100) + 15) & ~15u);
        image_height = std::max<uint32_t>(64, ((height * scale_shadows_ / 100) + 15) & ~15u);
        guest_width = pitch;
        guest_height = height;
        REXLOG_INFO("[native] targets: shadow map at {} %: drawn and resolved at {}x{} (the game asks for {}x{})",
                    scale_shadows_, image_width, image_height, pitch, height);
      }
    }
    if (grid_x_log2 && (guest_width || guest_height || image_width > 4096)) {
      Reject(12, "expanded MSAA depth cannot combine with scaled shadows or exceed 8192 width");
      return nullptr;
    }
    image_width <<= grid_x_log2;
    const bool zcull = REXCVAR_GET(masseffect_native_zcull);
    const bool is_map_of_shadows = (pitch == kSideShadows && height == kSideShadows);
    static const bool depth1x_zcull =
        banjo::EnhancementActive(banjo::EnhancementGroup::kNonCpu, REXCVAR_GET(banjo_gpu_depth1x_zcull));
    const bool with_transfer_dst = is_map_of_shadows || !zcull ||
        (!depth1x_zcull && REXCVAR_GET(masseffect_native_edram4_stencil_copy) && msaa_edram_actual_ == 0);
    VkImageUsageFlags usage_depth = VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT |
                                        VK_IMAGE_USAGE_TRANSFER_SRC_BIT |
                                        VK_IMAGE_USAGE_SAMPLED_BIT;
    if (with_transfer_dst) {
      usage_depth |= VK_IMAGE_USAGE_TRANSFER_DST_BIT;
    }
    Image image;
    image.edram_depth = true;
    image.depth_float24_half = half;
    image.edram_base = uint16_t(base);
    image.edram_format = uint8_t(format);
    image.raster_grid_x = grid_x_log2;
    image.edram_msaa_x = uint32_t(msaa_edram_actual_ >= 2) - grid_x_log2;
    image.edram_msaa_y = msaa_edram_actual_ >= 1;
    if (!Create(image, image_width, image_height, usage_depth, host_format)) {
      Reject(12, "could not create a depth target");
      return nullptr;
    }
    image.guest_width = guest_width;
    image.guest_height = guest_height;
    image.accepts_target_of_copy = with_transfer_dst;
    REXLOG_INFO("[native] targets: depth target base {:03X}, format {}, {}x{} (host {}x{}); ZCULL plane possible: {}",
                base, format, pitch, height, image_width, image_height,
                !with_transfer_dst ? "yes"
                : is_map_of_shadows ? "no, shadow map (TRANSFER_DST: it swaps with its resolved texture and is restored "
                                      "by copies)"
                : !zcull            ? "no, masseffect_native_zcull is off"
                                    : "no, 1x view whose stencil is imported by copies "
                                      "(TRANSFER_DST: masseffect_native_edram4_stencil_copy)");
    if (grid_x_log2)
      REXLOG_INFO("[native] depth raster X samples retained: base {:03X}/{} guest {}x{} -> host {}x{}; "
                  "Y still collapsed, not native MSAA", base, format, pitch, height, image_width, image_height);
    return &depths_.emplace(key, image).first->second;
  }

  static uint32_t Log2TexelBytes(VkFormat format) {
    switch (format) {
      case VK_FORMAT_R8_UNORM:
        return 0;
      case VK_FORMAT_R8G8_UNORM:
      case VK_FORMAT_R16_UNORM:
      case VK_FORMAT_R16_SFLOAT:
        return 1;
      case VK_FORMAT_R16G16B16A16_SFLOAT:
      case VK_FORMAT_R16G16B16A16_UNORM:
      case VK_FORMAT_R32G32_SFLOAT:
        return 3;
      case VK_FORMAT_R32G32B32A32_SFLOAT:
        return 4;
      default:
        return 2;
    }
  }

  void AbsorbResolvedInside(uint32_t base, Resolved& outer, uint32_t log2_texel) {
    if (IsDepthFormat(outer.image.format) || !me::native::IsSingleSample(uint32_t(outer.image.sample_count))) return;
    std::vector<std::pair<uint32_t, uint32_t>> inner;
    for (auto& [inner_base, candidate] : resolved_) {
      if (inner_base == base || (inner_base & 0x80000000u) || &candidate == &outer) continue;
      if (candidate.image.width != outer.image.width || candidate.image.format != outer.image.format ||
          candidate.guest_format != outer.guest_format || candidate.image.height >= outer.image.height ||
          !me::native::IsSingleSample(uint32_t(candidate.image.sample_count)) || !candidate.image.prepared ||
          pending_fronts_.count(inner_base))
        continue;
      for (uint32_t y = 32; y < outer.image.height; y += 32) {
        const uint32_t address =
            (base + uint32_t(TileDisplacement2D(0, int32_t(y), outer.image.width, log2_texel))) & 0x1FFFFFFF;
        if (address != inner_base) continue;
        if (y + candidate.image.height <= outer.image.height) inner.emplace_back(inner_base, y);
        break;
      }
    }
    if (inner.empty() || !Record()) return;
    Prepare(outer.image);
    if (!outer.image.prepared) return;
    for (const auto& [inner_base, row] : inner) {
      auto it = resolved_.find(inner_base);
      if (it == resolved_.end()) continue;
      Image& source = it->second.image;
      VkImageCopy copy{};
      copy.srcSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
      copy.dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
      copy.dstOffset = {0, int32_t(row), 0};
      copy.extent = {source.width, source.height, 1};
      BarrierBeforeCopyResolve();
      copy_image_(commands_work_, source.image, VK_IMAGE_LAYOUT_GENERAL, outer.image.image, VK_IMAGE_LAYOUT_GENERAL,
                  1, &copy);
      BarrierAfterCopyResolve();
      if (absorbed_logged_++ < 16)
        REXLOG_INFO("[native] targets: resolved {:08X} {}x{} absorbed into {:08X} {}x{} at row {}", inner_base,
                    source.width, source.height, base, outer.image.width, outer.image.height, row);
      bool owned = false;
      for (const auto& owner : owners_tiles_edram4_)
        if (owner.image == &source) { owned = true; break; }
      if (!owned && IsCreditorEDRAM4(&source)) owned = true;
      if (owned) continue;
      if (!SleepResolved(inner_base, source)) {
        if (!SendWork(true)) {
          resolved_pool_device_error_ = true;
          return;
        }
        ++waits_gpu_reason_[4]; WaitGpu();
        if (resolved_pool_device_error_) return;
        if (draws_) draws_->ForgetImage(source.image);
        Destroy(source);
        if (!Record()) return;
      }
      resolved_.erase(it);
    }
    outer.revision = ++revision_resolved_;
    if (draws_) draws_->InvalidateTextures();
  }

  Resolved* SearchResolvedPartial(uint32_t base_segment, uint32_t segment_width,
                                  uint32_t segment_height, uint32_t guest_format,
                                  bool swap_rb, VkFormat host_format, uint32_t log2_texel,
                                  uint32_t& base_resolved, uint32_t& dx, uint32_t& dy,
                                  uint32_t rect_width, uint32_t declared_height) {
    if (resolved_.count(base_segment)) {
      return nullptr;
    }
    static const bool partial_inside =
        banjo::EnhancementActive(banjo::EnhancementGroup::kNonCpu, REXCVAR_GET(banjo_native_partial_resolve_inside));
    for (auto& [base_candidate, candidate] : resolved_) {
      if (base_candidate & 0x80000000u || candidate.guest_format != guest_format ||
          candidate.swap_rb != swap_rb || candidate.image.format != host_format ||
          candidate.image.width != segment_width) {
        continue;
      }
      for (uint32_t y = 0; y < candidate.image.height; y += 32) {
        for (uint32_t x = 0; x < candidate.image.width; x += 32) {
          const uint32_t address =
              (base_candidate + uint32_t(TileDisplacement2D(int32_t(x), int32_t(y),
                                                                 segment_width, log2_texel))) &
              0x1FFFFFFF;
          if (address != base_segment || x + dx >= candidate.image.width ||
              y + dy >= candidate.image.height ||
              y + dy + segment_height > candidate.image.height) {
            continue;
          }
          const bool height_fits =
              candidate.image.height == declared_height || candidate.image.height == y + declared_height;
          if (partial_inside && (!height_fits || x + dx + rect_width > candidate.image.width)) {
            const uint64_t key = (uint64_t(base_candidate) << 32) | base_segment;
            if (partial_refused_.insert(key).second) {
              REXLOG_INFO("[native] targets: resolve to {:08X} ({}x{}, rectangle {}x{}) starts inside the resolved "
                          "texture at {:08X} ({}x{}), at {},{}, but is not a rectangle of it: it gets its own texture "
                          "(banjo_native_partial_resolve_inside; {} such pairs so far)",
                          base_segment, segment_width, declared_height, rect_width, segment_height, base_candidate,
                          candidate.image.width, candidate.image.height, x + dx, y + dy, partial_refused_.size());
            }
            continue;
          }
          base_resolved = base_candidate;
          dx += x;
          dy += y;
          candidate.last_write = presented_;
          ++candidate.writes;
          const uint64_t key = (uint64_t(base_candidate) << 32) | base_segment;
          if (partial_recorded_.insert(key).second) {
            REXLOG_INFO("[native] targets: partial resolve: advanced base {:08X} belongs to {:08X}; "
                        "local destination {},{} inside {}x{} (segment {}x{})",
                        base_segment, base_candidate, dx, dy, candidate.image.width,
                        candidate.image.height, segment_width, segment_height);
          }
          return &candidate;
        }
      }
    }
    return nullptr;
  }

  uint64_t RetireIdleResolved(uint64_t idle, bool urgent = false) {
    static const bool active =
        banjo::EnhancementActive(banjo::EnhancementGroup::kNonCpu, REXCVAR_GET(banjo_native_resolved_retire_idle));
    if (!active || resolved_pool_device_error_ || ResolverNoCopy()) return 0;
    uint64_t released = 0;
    uint32_t count = 0;
    for (auto it = resolved_.begin(); it != resolved_.end();) {
      Resolved& r = it->second;
      const uint32_t base = it->first;
      bool keep = presented_ - std::max(r.last_write, r.last_read) < idle || pending_fronts_.count(base) != 0;
      if (!keep && r.one_shot) {
        keep = !urgent || presented_ - std::max(r.last_write, r.last_read) <
                              uint64_t(std::max(REXCVAR_GET(banjo_native_resolved_idle_frames), 120));
      }
      if (!keep) {
        for (const auto& [address, pending] : pending_fronts_)
          if (pending.texture_vk == r.image.image || pending.source_vk == r.image.image) { keep = true; break; }
      }
      if (!keep) {
        for (const auto& owner : owners_tiles_edram4_)
          if (owner.image == &r.image) { keep = true; break; }
        if (!keep && IsCreditorEDRAM4(&r.image)) keep = true;
      }
      if (keep) {
        ++it;
        continue;
      }
      VkDeviceSize bytes = 0;
      if (r.image.image != VK_NULL_HANDLE) {
        VkMemoryRequirements requirements{};
        dfn_.vkGetImageMemoryRequirements(device_, r.image.image, &requirements);
        bytes = requirements.size;
      }
      if (retired_resolved_logged_ < 48) {
        ++retired_resolved_logged_;
        REXLOG_INFO("[native] targets: resolved texture at {:08X} ({}x{}, {} KB) released: not resolved to for {} "
                    "presented frames, not read for {} (banjo_native_resolved_retire_idle)",
                    base, r.image.width, r.image.height, bytes >> 10, presented_ - r.last_write,
                    presented_ - r.last_read);
      }
      if (r.image.image != VK_NULL_HANDLE) {
        if (draws_) draws_->ForgetImage(r.image.image);
        Destroy(r.image);
      }
      presented_fronts_.erase(base);
      expired_fronts_.erase(base);
#if !defined(__SWITCH__)
      if (retired_resolved_.size() < 4096) retired_resolved_[base] = presented_;
#endif
      released += bytes;
      ++count;
      it = resolved_.erase(it);
    }
    for (auto it = parked_resolved_.begin(); it != parked_resolved_.end();) {
      Resolved& r = it->second;
      bool keep = presented_ - std::max(r.last_write, r.last_read) < idle;
      if (!keep) {
        for (const auto& [address, pending] : pending_fronts_)
          if (pending.texture_vk == r.image.image || pending.source_vk == r.image.image) { keep = true; break; }
      }
      if (keep) {
        ++it;
        continue;
      }
      if (r.image.image != VK_NULL_HANDLE) {
        VkMemoryRequirements requirements{};
        dfn_.vkGetImageMemoryRequirements(device_, r.image.image, &requirements);
        released += requirements.size;
        if (draws_) draws_->ForgetImage(r.image.image);
        Destroy(r.image);
      }
      ++count;
      it = parked_resolved_.erase(it);
    }
    if (count) {
      retired_resolved_count_ += count;
      retired_resolved_bytes_ += released;
      if (draws_) draws_->InvalidateTextures();
    }
    return released;
  }

  VkDeviceSize ResolvedBytes() {
    VkDeviceSize bytes = 0;
    for (const auto& [base, r] : resolved_) {
      if (r.image.image == VK_NULL_HANDLE) continue;
      VkMemoryRequirements requirements{};
      dfn_.vkGetImageMemoryRequirements(device_, r.image.image, &requirements);
      bytes += requirements.size;
    }
    for (const auto& [key, r] : parked_resolved_) {
      if (r.image.image == VK_NULL_HANDLE) continue;
      VkMemoryRequirements requirements{};
      dfn_.vkGetImageMemoryRequirements(device_, r.image.image, &requirements);
      bytes += requirements.size;
    }
    return bytes;
  }

  void NoteFetchAfterRetirement(uint32_t address) {
    const auto it = retired_resolved_.find(address);
    if (it == retired_resolved_.end()) return;
    ++fetches_after_retirement_;
    if (it->second == UINT64_MAX) return;
    if (fetches_after_retirement_logged_ < 32) {
      ++fetches_after_retirement_logged_;
      REXLOG_INFO("[native] targets: fetch at {:08X}, whose resolved texture was released {} presented frames ago "
                  "(banjo_native_resolved_retire_idle): the texture in guest memory is read",
                  address, presented_ - it->second);
    }
    it->second = UINT64_MAX;
  }

  void ReportResolved() {
    if (presented_ < report_resolved_next_) return;
    report_resolved_next_ = presented_ + 600;
    VkDeviceSize bytes = 0, bytes_one_shot = 0;
    uint32_t one_shot = 0;
    for (const auto& [base, r] : resolved_) {
      if (r.image.image == VK_NULL_HANDLE) continue;
      VkMemoryRequirements requirements{};
      dfn_.vkGetImageMemoryRequirements(device_, r.image.image, &requirements);
      bytes += requirements.size;
      if (r.one_shot) {
        ++one_shot;
        bytes_one_shot += requirements.size;
      }
    }
    for (const auto& [key, r] : parked_resolved_) {
      if (r.image.image == VK_NULL_HANDLE) continue;
      VkMemoryRequirements requirements{};
      dfn_.vkGetImageMemoryRequirements(device_, r.image.image, &requirements);
      bytes += requirements.size;
    }
    REXLOG_INFO("[native] targets: {} resolved textures and {} parked hold {} MB ({} of them kept by the game long "
                "after drawing, {} KB); {} released when idle so far ({} MB; "
                "banjo_native_resolved_retire_idle {}); the oldest read came {} presented frames after its resolve "
                "(at {:08X}); {} fetches at released addresses",
                resolved_.size(), parked_resolved_.size(), bytes >> 20, one_shot, bytes_one_shot >> 10,
                retired_resolved_count_, retired_resolved_bytes_ >> 20,
                banjo::EnhancementActive(banjo::EnhancementGroup::kNonCpu,
                                         REXCVAR_GET(banjo_native_resolved_retire_idle)) ? "on" : "off",
                oldest_read_resolved_, oldest_read_address_, fetches_after_retirement_);
  }

  void ResolvedReportPool(bool detail = false) {
    if (REXCVAR_GET(masseffect_native_edram_alias_mode) != 4) return;
    const auto now = std::chrono::steady_clock::now();
    if (!detail && now - resolved_pool_report_ < std::chrono::seconds(10)) return;
    resolved_pool_report_ = now;
    REXLOG_INFO("[native] resolved allocation pool enabled={}: allocations={}, reuse={}, "
                "retirements={}, evictions={}, eviction waits={}, ineligible={}, busy={}, "
                "dormant={} / {} bytes", REXCVAR_GET(masseffect_native_reuse_alloc_resolved),
                resolved_pool_allocations_, resolved_pool_hits_, resolved_pool_retirements_,
                resolved_pool_evictions_, resolved_pool_waits_, resolved_pool_ineligible_,
                resolved_pool_busy_, resolved_sleeping_.size(), resolved_sleeping_bytes_);
  }

  bool CanSleepResolved(const Image& image) {
    static uint32_t why_logged = 0;
    auto refuse = [&](const char* why) {
      if (why_logged < 24) {
        ++why_logged;
        REXLOG_INFO("[native] banjo: resolved image {}x{} fmt {} not poolable: {}", image.width, image.height,
                    uint32_t(image.format), why);
      }
      return false;
    };
    if (!resolved_pool_startup_eligible_) return refuse("startup");
    if (resolved_pool_device_error_) return refuse("device error");
    if (!me::native::IsSingleSample(uint32_t(image.sample_count))) return refuse("msaa");
    if (!REXCVAR_GET(masseffect_native_reuse_alloc_resolved)) return refuse("cvar");
    if (ResolverNoCopy()) return refuse("resolve without copy");
    if (IsDepthFormat(image.format)) return refuse("depth format");
    if (!image.prepared) return refuse("not prepared");
    if (image.invalid_content) return refuse("invalid content");
    if (!pending_fronts_.empty()) return refuse("pending fronts");
    for (const auto& owner : owners_tiles_edram4_)
      if (owner.image == &image) return refuse("edram4 owner");
    if (IsCreditorEDRAM4(&image)) return refuse("edram4 split tile rest");
    for (const auto& [key, target] : targets_)
      if (target.invalid_content) return refuse("a color target has invalid content");
    for (const auto& [key, target] : depths_)
      if (target.invalid_content) return refuse("a depth target has invalid content");
    return true;
  }

  bool ResolvedSleepingFinished(const ResolvedSleeping& sleeping) {
    if (resolved_pool_device_error_ || sends_ < sleeping.order_retirement) return false;
    for (const auto& slot : slots_) {
      if (!slot.pending || slot.order <= order_completed_work_) continue;
      const VkResult status = dfn_.vkGetFenceStatus(device_, slot.fence);
      if (status == VK_SUCCESS) order_completed_work_ =
          me::native::ObserveResolvedAllocationCompletion(order_completed_work_, slot.order, true);
      else if (status != VK_NOT_READY) {
        resolved_pool_device_error_ = true;
        REXLOG_ERROR("[native] resolved allocation pool disabled: fence status {}", int(status));
        return false;
      }
    }
    return me::native::ResolvedAllocationReady(sleeping.order_retirement, order_completed_work_);
  }

  void EvictResolvedSleeping(size_t index) {
    auto& sleeping = resolved_sleeping_[index];
    if (draws_) draws_->ForgetImage(sleeping.image.image);
    Destroy(sleeping.image);
    resolved_sleeping_bytes_ -= sleeping.bytes;
    resolved_sleeping_.erase(resolved_sleeping_.begin() + index);
    ++resolved_pool_evictions_;
  }

  bool SleepResolved(uint32_t base, Image& image) {
    if (!CanSleepResolved(image)) return false;
    VkMemoryRequirements requirements{};
    dfn_.vkGetImageMemoryRequirements(device_, image.image, &requirements);
    constexpr VkDeviceSize kMaxBytes = 128ull * 1024 * 1024;
    if (requirements.size > kMaxBytes) return false;
    while (!me::native::ResolvedAllocationFits(resolved_sleeping_.size(),
                                              resolved_sleeping_bytes_, requirements.size)) {
      size_t safe = resolved_sleeping_.size();
      for (size_t i = 0; i < resolved_sleeping_.size(); ++i)
        if (ResolvedSleepingFinished(resolved_sleeping_[i])) { safe = i; break; }
      if (safe == resolved_sleeping_.size()) {
        ++resolved_pool_waits_;
        ++waits_gpu_reason_[3]; WaitGpu();
        if (resolved_pool_device_error_) return false;
        if (!ResolvedSleepingFinished(resolved_sleeping_[0])) {
          resolved_pool_device_error_ = true;
          REXLOG_ERROR("[native] resolved allocation eviction lacks successful retirement fence");
          return false;
        }
        safe = 0;
      }
      EvictResolvedSleeping(safe);
    }
    if (draws_) draws_->FinishPass();
    if (!Record() || !CanSleepResolved(image)) return false;
    resolved_sleeping_.push_back({base, image, requirements.size, sends_ + 1});
    resolved_sleeping_bytes_ += requirements.size;
    image = {};
    ++resolved_pool_retirements_;
    return true;
  }

  bool WakeResolved(uint32_t base, uint32_t width, uint32_t height, VkFormat format,
                        Image& image) {
    if (resolved_pool_device_error_ || !REXCVAR_GET(masseffect_native_reuse_alloc_resolved) ||
        ResolverNoCopy() ||
        !pending_fronts_.empty()) return false;
    for (size_t i = 0; i < resolved_sleeping_.size(); ++i) {
      const auto& sleeping = resolved_sleeping_[i];
      if (sleeping.base != base || sleeping.image.width != width ||
          sleeping.image.height != height || sleeping.image.format != format) continue;
      if (!CanSleepResolved(sleeping.image)) continue;
      if (!ResolvedSleepingFinished(sleeping)) { ++resolved_pool_busy_; continue; }
      if (draws_) draws_->FinishPass();
      if (!Record()) return false;
      const Image backing = resolved_sleeping_[i].image;
      image = {};
      image.image = backing.image;
      image.memory = backing.memory;
      image.view = backing.view;
      image.width = backing.width;
      image.height = backing.height;
      image.format = backing.format;
      image.prepared = true;
      resolved_sleeping_bytes_ -= resolved_sleeping_[i].bytes;
      resolved_sleeping_.erase(resolved_sleeping_.begin() + i);
      VkImageMemoryBarrier barrier{};
      barrier.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
      barrier.srcAccessMask = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT;
      barrier.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
      barrier.oldLayout = barrier.newLayout = VK_IMAGE_LAYOUT_GENERAL;
      barrier.srcQueueFamilyIndex = barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
      barrier.image = image.image;
      barrier.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
      const VkCommandBuffer cmd = slots_[slot_].work;
      dfn_.vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
          VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, nullptr, 0, nullptr, 1, &barrier);
      const VkClearColorValue zero{};
      dfn_.vkCmdClearColorImage(cmd, image.image, VK_IMAGE_LAYOUT_GENERAL, &zero, 1,
                               &barrier.subresourceRange);
      barrier.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
      barrier.dstAccessMask = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT;
      dfn_.vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT,
          VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 0, nullptr, 0, nullptr, 1, &barrier);
      image.swap_rb = false;
      image.depth_float24_half = false;
      image.resolved_depth_guestspace = false;
      image.resolved_guest_format = UINT32_MAX;
      ++resolved_pool_hits_;
      ResolvedReportPool(resolved_pool_hits_ <= 8);
      return true;
    }
    return false;
  }

  static uint64_t ResolvedRangeBytes(uint32_t width, uint32_t height) {
    return 16ull * ((uint64_t(width) + 31) & ~31ull) * ((uint64_t(height) + 31) & ~31ull);
  }

  Resolved* GetResolved(uint32_t base, uint32_t width, uint32_t height, uint32_t format,
                            bool swap_rb, VkFormat host_format = kColorFormat) {
    if (!width || !height) {
      Reject(9, "copy to a texture of size 0");
      return nullptr;
    }
    uint64_t reads = 0;
    auto it = resolved_.find(base);
    const uint64_t range_bytes = std::max(ResolvedRangeBytes(width, height),
        it != resolved_.end() ? ResolvedRangeBytes(it->second.image.width, it->second.image.height) : 0);
    if (it != resolved_.end()) {
      if (it->second.image.width == width && it->second.image.height == height &&
          it->second.image.format == host_format &&
          me::native::IsSingleSample(uint32_t(it->second.image.sample_count))) {
        if (it->second.guest_format != format || it->second.swap_rb != swap_rb) {
          it->second.revision = ++revision_resolved_;
          if (draws_) draws_->InvalidateTexturesAt(base, range_bytes);
        }
        it->second.guest_format = format;
        it->second.swap_rb = swap_rb;
        it->second.image.swap_rb = swap_rb;
        it->second.image.resolved_guest_format = format;
        it->second.last_write = presented_;
        ++it->second.writes;
        ResolvedReportPool();
        return &it->second;
      }
      if (changes_resolved_recorded_format_ < 400) {
        ++changes_resolved_recorded_format_;
        REXLOG_INFO("[native] resolved texture changes at {:08X}: {}x{} guest format {} host {} -> {}x{} guest {} host {} "
                    "(swap {})",
                    base, it->second.image.width, it->second.image.height, it->second.guest_format,
                    uint32_t(it->second.image.format), width, height, format, uint32_t(host_format), presented_);
      }
      reads = it->second.reads;
      bool owned = false;
      for (const auto& owner : owners_tiles_edram4_)
        if (owner.image == &it->second.image) { owned = true; break; }
      if (!owned && IsCreditorEDRAM4(&it->second.image)) owned = true;
      if (REXCVAR_GET(banjo_native_park_resolved) && !ResolverNoCopy() && !owned && parked_resolved_.size() < 64) {
        const uint64_t old_key = ParkedKey(base, it->second.image.width, it->second.image.height,
                                           uint32_t(it->second.image.format));
        it->second.last_write = presented_;
        parked_resolved_[old_key] = std::move(it->second);
        resolved_.erase(it);
        ++parked_resolved_stores_;
        auto p = parked_resolved_.find(ParkedKey(base, width, height, uint32_t(host_format)));
        if (p != parked_resolved_.end()) {
          Resolved back = std::move(p->second);
          parked_resolved_.erase(p);
          back.revision = ++revision_resolved_;
          back.guest_format = format;
          back.swap_rb = swap_rb;
          back.image.swap_rb = swap_rb;
          back.image.resolved_guest_format = format;
          back.reads = reads;
          back.last_write = back.last_read = presented_;
          ++back.writes;
          ++parked_resolved_reuses_;
          if (draws_) draws_->InvalidateTexturesAt(base, range_bytes);
          return &resolved_.emplace(base, std::move(back)).first->second;
        }
        it = resolved_.end();
      }
      if (it != resolved_.end() && !SleepResolved(base, it->second.image)) {
        ++resolved_pool_ineligible_;
        if (!SendWork(true)) {
          resolved_pool_device_error_ = true;
          return nullptr;
        }
        ++waits_gpu_reason_[4]; WaitGpu();
        if (resolved_pool_device_error_) return nullptr;
        if (draws_) draws_->ForgetImage(it->second.image.image);
        Destroy(it->second.image);
      }
      if (it != resolved_.end()) resolved_.erase(it);
    }
    Resolved resolved;
    resolved.reads = reads;
    resolved.revision = ++revision_resolved_;
    resolved.last_write = resolved.last_read = presented_;
    resolved.writes = 1;
    if (!retired_resolved_.empty()) retired_resolved_.erase(base);
    const VkImageUsageFlags usage_target = host_format == VK_FORMAT_R32_SFLOAT ? 0u :
        IsDepthFormat(host_format) ? VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT
                                         : VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
    const bool reused = WakeResolved(base, width, height, host_format, resolved.image);
    if (resolved_pool_device_error_) return nullptr;
    if (!reused && !Create(resolved.image, width, height,
               VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT |
                   VK_IMAGE_USAGE_TRANSFER_DST_BIT | usage_target |
                   ((host_format == VK_FORMAT_R16G16B16A16_SFLOAT || host_format == VK_FORMAT_R32_SFLOAT)
                        ? VkImageUsageFlags(VK_IMAGE_USAGE_STORAGE_BIT) : VkImageUsageFlags(0)),
               host_format)) {
      Reject(10, "could not create a resolved texture");
      return nullptr;
    }
    resolved.guest_format = format;
    resolved.swap_rb = swap_rb;
    resolved.image.swap_rb = swap_rb;
    resolved.image.resolved_guest_format = format;
    if (!reused) {
      ++resolved_pool_allocations_;
      REXLOG_INFO("[native] targets: resolved texture at {:08X}, {}x{}, format {}", base, width, height,
                  format);
    }
    if (draws_) {
      draws_->InvalidateTexturesAt(base, range_bytes);
    }
    ResolvedReportPool();
    return &resolved_.emplace(base, resolved).first->second;
  }

  bool ResolverNoCopy() { return REXCVAR_GET(masseffect_native_resolver_no_copy); }

  static bool IsDepthFormat(VkFormat format) {
    return format == VK_FORMAT_D24_UNORM_S8_UINT || format == VK_FORMAT_D32_SFLOAT_S8_UINT ||
           format == VK_FORMAT_D16_UNORM || format == VK_FORMAT_D32_SFLOAT ||
           format == VK_FORMAT_X8_D24_UNORM_PACK32;
  }

  bool SwapWithResolved(Image& target, Resolved& resolved, uint32_t base) {
    if (!me::native::IsSingleSample(uint32_t(target.sample_count)) ||
        !me::native::IsSingleSample(uint32_t(resolved.image.sample_count))) return false;
    if (REXCVAR_GET(masseffect_native_edram_alias_mode) == 4 && target.edram_depth) return false;
    if (target.width != resolved.image.width || target.height != resolved.image.height ||
        target.format != resolved.image.format) {
      return false;
    }
    if (!target.accepts_target_of_copy) {
      return false;
    }
    if (!pending_fronts_.empty()) {
      BeforeWriteColor(target);
      ResolverPreviousFront(base, true);
    }
    std::swap(target.image, resolved.image.image);
    std::swap(target.memory, resolved.image.memory);
    std::swap(target.view, resolved.image.view);
    std::swap(target.prepared, resolved.image.prepared);
    resolved.image.swap_rb = resolved.swap_rb;
    resolved.image.invalid_content = false;
    target.invalid_content = true;
    target.resolved_base = base;
    ++swaps_;
    ResolvedWritten(base);
    ForgetClear(target);
    if (draws_) {
      draws_->InvalidateImages(target.image, resolved.image.image);
    }
    return true;
  }

  bool RestoreContent(Image& target, bool for_resolver = false) {
    if (!target.invalid_content) {
      return true;
    }
    ForgetSynchronizedEDRAM4(target);
    const bool mode4 = REXCVAR_GET(masseffect_native_edram_alias_mode) == 4;
    if (!mode4) target.invalid_content = false;
    if (!pending_fronts_.empty()) {
      if (pending_fronts_.count(target.resolved_base)) {
        RecordCopyFront(target.resolved_base);
        ++copied_front_read_;
      }
      BeforeWriteColor(target);
    }
    auto it = resolved_.find(target.resolved_base);
    if (mode4 && target.depth_float24_half)
      return FailureEDRAM4("half-range owner cannot restore stencil from guestspace R32 resolve", target);
    if (it == resolved_.end() || it->second.image.width != target.width ||
        it->second.image.height != target.height || it->second.image.format != target.format ||
        !copy_image_ || !Record()) {
      if (for_resolver) {
        ++resolver_no_source_;
      }
      if (mode4) FailureEDRAM4("swapped owner restoration has no valid source", target);
      return false;
    }
    if (for_resolver) {
      if (!CopyOfLapForResolver(target, it->second.image)) return false;
      target.invalid_content = false;
      return true;
    }
    Prepare(it->second.image);
    Prepare(target);
    if (mode4 && (!target.prepared || !it->second.image.prepared ||
                  !target.accepts_target_of_copy)) {
      FailureEDRAM4("swapped owner restore images cannot receive the copy", target);
      return false;
    }
    const VkImageAspectFlags aspect =
        IsDepthFormat(target.format) ? VK_IMAGE_ASPECT_DEPTH_BIT : VK_IMAGE_ASPECT_COLOR_BIT;
    uint32_t height = target.height;
    if (!mode4 && REXCVAR_GET(masseffect_native_restore_area_util)) {
      const auto e = target_state_.find(&target);
      if (e != target_state_.end() && e->second.used_height &&
          e->second.used_height < target.height) {
        height = e->second.used_height;
        ++clipped_restores_;
        pixels_restore_saved_ += uint64_t(target.width) * (target.height - height);
      }
    }
    VkImageCopy copy{};
    copy.srcSubresource = {aspect, 0, 0, 1};
    copy.dstSubresource = {aspect, 0, 0, 1};
    copy.extent = {target.width, height, 1};
    MarkGpu(kGpuCopies);
    std::array<VkImageCopy, 2> restore_regions{copy, copy};
    uint32_t restore_count = 1;
    if (mode4 && aspect == VK_IMAGE_ASPECT_DEPTH_BIT) {
      restore_regions[1].srcSubresource.aspectMask = VK_IMAGE_ASPECT_STENCIL_BIT;
      restore_regions[1].dstSubresource.aspectMask = VK_IMAGE_ASPECT_STENCIL_BIT;
      restore_count = 2;
    }
    if (mode4) {
      if (draws_) draws_->FinishPass();
      VkMemoryBarrier before{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
      before.srcAccessMask = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT;
      before.dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT | VK_ACCESS_TRANSFER_WRITE_BIT;
      dfn_.vkCmdPipelineBarrier(commands_work_, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
          VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 1, &before, 0, nullptr, 0, nullptr);
    }
    copy_image_(commands_work_, it->second.image.image, VK_IMAGE_LAYOUT_GENERAL,
                   target.image, VK_IMAGE_LAYOUT_GENERAL, restore_count, restore_regions.data());
    if (mode4) BarrierAfterCopyResolve();
    target.invalid_content = false;
    ++restores_;
    restored_pixels_ += uint64_t(target.width) * height;
    ForgetClear(target);
    return true;
  }

  void BarrierBeforeCopyResolve() {
    VkMemoryBarrier barrier{};
    barrier.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER;
    barrier.srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT |
                            VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT |
                            VK_ACCESS_TRANSFER_WRITE_BIT;
    barrier.dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT | VK_ACCESS_TRANSFER_WRITE_BIT;
    dfn_.vkCmdPipelineBarrier(commands_work_,
                              VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT |
                                  VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT |
                                  VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT |
                                  VK_PIPELINE_STAGE_TRANSFER_BIT,
                              VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 1, &barrier, 0, nullptr, 0, nullptr);
  }

  void BarrierAfterCopyResolve() {
    VkMemoryBarrier barrier{};
    barrier.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER;
    barrier.srcAccessMask = VK_ACCESS_TRANSFER_READ_BIT | VK_ACCESS_TRANSFER_WRITE_BIT;
    barrier.dstAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_TRANSFER_READ_BIT |
                            VK_ACCESS_TRANSFER_WRITE_BIT | VK_ACCESS_COLOR_ATTACHMENT_READ_BIT |
                            VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT |
                            VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_READ_BIT |
                            VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;
    dfn_.vkCmdPipelineBarrier(commands_work_, VK_PIPELINE_STAGE_TRANSFER_BIT,
                              VK_PIPELINE_STAGE_VERTEX_SHADER_BIT |
                                  VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT |
                                  VK_PIPELINE_STAGE_TRANSFER_BIT |
                                  VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT |
                                  VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT |
                                  VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT,
                              0, 1, &barrier, 0, nullptr, 0, nullptr);
  }

  bool CopyOfLapForResolver(Image& target, Image& source) {
    Prepare(source);
    Prepare(target);
    const bool mode4 = REXCVAR_GET(masseffect_native_edram_alias_mode) == 4;
    if (mode4 && (!target.prepared || !source.prepared ||
                  !target.accepts_target_of_copy))
      return FailureEDRAM4("resolve owner restore images cannot receive the copy", target, &source);
    const VkImageAspectFlags aspect =
        IsDepthFormat(target.format) ? VK_IMAGE_ASPECT_DEPTH_BIT : VK_IMAGE_ASPECT_COLOR_BIT;
    VkMemoryBarrier barrier{};
    barrier.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER;
    barrier.srcAccessMask = VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT |
                            VK_ACCESS_TRANSFER_WRITE_BIT;
    barrier.dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT | VK_ACCESS_TRANSFER_WRITE_BIT;
    constexpr VkPipelineStageFlags kWrites =
        VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT |
        VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT | VK_PIPELINE_STAGE_TRANSFER_BIT;
    if (mode4) {
      if (draws_) draws_->FinishPass();
      barrier.srcAccessMask = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT;
    }
    dfn_.vkCmdPipelineBarrier(commands_work_, mode4 ? VK_PIPELINE_STAGE_ALL_COMMANDS_BIT : kWrites,
                              VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 1, &barrier, 0,
                              nullptr, 0, nullptr);
    VkImageCopy copy{};
    copy.srcSubresource = {aspect, 0, 0, 1};
    copy.dstSubresource = {aspect, 0, 0, 1};
    copy.extent = {target.width, target.height, 1};
    MarkGpu(kGpuCopies);
    std::array<VkImageCopy, 2> restore_regions{copy, copy};
    uint32_t restore_count = 1;
    if (mode4 && aspect == VK_IMAGE_ASPECT_DEPTH_BIT) {
      restore_regions[1].srcSubresource.aspectMask = VK_IMAGE_ASPECT_STENCIL_BIT;
      restore_regions[1].dstSubresource.aspectMask = VK_IMAGE_ASPECT_STENCIL_BIT;
      restore_count = 2;
    }
    copy_image_(commands_work_, source.image, VK_IMAGE_LAYOUT_GENERAL, target.image, VK_IMAGE_LAYOUT_GENERAL,
                   restore_count, restore_regions.data());
    barrier.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    barrier.dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT | VK_ACCESS_TRANSFER_WRITE_BIT | VK_ACCESS_SHADER_READ_BIT |
                            VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_READ_BIT |
                            VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;
    dfn_.vkCmdPipelineBarrier(commands_work_, VK_PIPELINE_STAGE_TRANSFER_BIT,
                              VK_PIPELINE_STAGE_TRANSFER_BIT | VK_PIPELINE_STAGE_VERTEX_SHADER_BIT |
                                  VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT | VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT |
                                  VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT,
                              0, 1, &barrier, 0, nullptr, 0, nullptr);
    ++restores_for_resolver_;
    restored_pixels_ += uint64_t(target.width) * target.height;
    ForgetClear(target);
    return true;
  }

  void ResolvedWritten(uint32_t base, uint64_t pixels = 0) {
    if (auto it = resolved_.find(base); it != resolved_.end()) {
      it->second.revision = ++revision_resolved_;
      for (const auto& crop : resolved_clips_) {
        if (crop.address == base) {
          if (draws_) draws_->InvalidateTexturesAt(base, ResolvedRangeBytes(it->second.image.width, it->second.image.height));
          break;
        }
      }
    }
    if (pixels) {
      const auto c = copies_per_target_.find(base);
      if (c != copies_per_target_.end()) {
        c->second.pixels += pixels;
      }
    }
  }

  void ForgetClear(const Image& target) {
    const auto e = target_state_.find(&target);
    if (e == target_state_.end()) {
      return;
    }
    if (e->second.clean_clear &&
        e->second.draws_on_clear == (draws_ ? draws_->Drawn() : 0)) {
      ++cleared_useless_;
      cleared_useless_pixels_ += uint64_t(target.width) * target.height;
    }
    e->second.clean_clear = false;
  }

  void NoteAreaUtil(const Image& target, int32_t y1) {
    if (y1 > 0) {
      auto& e = target_state_[&target];
      e.used_height = std::max(e.used_height, std::min(uint32_t(y1), target.height));
    }
  }

  bool RedundantClear(const Image& target, uint64_t value) {
    auto& e = target_state_[&target];
    const uint64_t drawn = draws_ ? draws_->Drawn() : 0;
    if (REXCVAR_GET(masseffect_native_skip_cleared_repeated) && e.clean_clear &&
        e.clear_value == value && e.draws_on_clear == drawn) {
      cleared_skipped_pixels_ += uint64_t(target.width) * target.height;
      return true;
    }
    e.clean_clear = true;
    e.clear_value = value;
    e.draws_on_clear = drawn;
    return false;
  }

  bool Create(Image& image, uint32_t width, uint32_t height, VkImageUsageFlags usage,
             VkFormat format = kColorFormat,
             VkSampleCountFlagBits sample_count = VK_SAMPLE_COUNT_1_BIT) {
    ForgetSynchronizedEDRAM4(image);
    if (!me::native::IsSingleSample(uint32_t(sample_count)))
      return Reject(9, "real multisample allocation is not enabled in this backend");
    VkImageCreateInfo info{};
    info.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
    info.flags = format == VK_FORMAT_R16G16B16A16_SFLOAT ? VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT : 0;
    info.imageType = VK_IMAGE_TYPE_2D;
    info.format = format;
    info.extent = {width, height, 1};
    info.mipLevels = 1;
    info.arrayLayers = 1;
    info.samples = sample_count;
    info.tiling = VK_IMAGE_TILING_OPTIMAL;
    info.usage = usage;
    info.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    info.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    if (!rex::ui::vulkan::util::CreateDedicatedAllocationImage(
            vulkan_device_, info, rex::ui::vulkan::util::MemoryPurpose::kDeviceLocal, image.image,
            image.memory)) {
      if (!draws_ || !draws_->DropTexturesPerMissingOfMemory() ||
          !rex::ui::vulkan::util::CreateDedicatedAllocationImage(
              vulkan_device_, info, rex::ui::vulkan::util::MemoryPurpose::kDeviceLocal, image.image,
              image.memory)) {
        REXLOG_ERROR("[native] targets: out of GPU memory for a {}x{} target (format {}) and dropping the cache "
                     "was not enough",
                     width, height, uint32_t(format));
        retire_resolved_urgently_.store(true, std::memory_order_relaxed);
        return false;
      }
    }
    VkImageViewCreateInfo info_view{};
    info_view.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
    info_view.image = image.image;
    info_view.viewType = VK_IMAGE_VIEW_TYPE_2D;
    info_view.format = format;
    info_view.subresourceRange = IsDepthFormat(format) ? kRangeDepth : kRangeColor;
    if (dfn_.vkCreateImageView(device_, &info_view, nullptr, &image.view) != VK_SUCCESS) {
      Destroy(image);
      return false;
    }
    image.width = width;
    image.height = height;
    image.format = format;
    image.sample_count = sample_count;
    image.prepared = false;
    return true;
  }

  void Destroy(Image& image) {
    ForgetSynchronizedEDRAM4(image);
    if (!pending_fronts_.empty() && image.image != VK_NULL_HANDLE) {
      for (auto it = pending_fronts_.begin(); it != pending_fronts_.end();) {
        if (it->second.texture_vk == image.image) {
          ReleaseRetained(it->second);
          it = pending_fronts_.erase(it);
        } else if (it->second.source_vk == image.image) {
          expired_fronts_.insert(it->first);
          ReleaseRetained(it->second);
          it = pending_fronts_.erase(it);
        } else {
          ++it;
        }
      }
    }
    if (draws_ && image.view != VK_NULL_HANDLE) {
      draws_->ForgetView(image.view);
    }
    if (auto it = views_raw64_edram_.find(image.image); it != views_raw64_edram_.end()) {
      dfn_.vkDestroyImageView(device_, it->second, nullptr);
      views_raw64_edram_.erase(it);
    }
    if (auto it = views_depth_edram_.find(image.image); it != views_depth_edram_.end()) {
      if (it->second.depth) dfn_.vkDestroyImageView(device_, it->second.depth, nullptr);
      if (it->second.stencil) dfn_.vkDestroyImageView(device_, it->second.stencil, nullptr);
      views_depth_edram_.erase(it);
    }
    for (uint32_t variant = 0; variant < 2; ++variant)
      if (auto it = framebuffers_conv_color_frag_.find({image.image, variant});
          it != framebuffers_conv_color_frag_.end()) {
        if (it->second) dfn_.vkDestroyFramebuffer(device_, it->second, nullptr);
        framebuffers_conv_color_frag_.erase(it);
      }
    if (auto it = views_raw64_rt_edram_.find(image.image); it != views_raw64_rt_edram_.end()) {
      dfn_.vkDestroyImageView(device_, it->second, nullptr);
      views_raw64_rt_edram_.erase(it);
    }
    if (auto it = framebuffers_import_depth_edram_.find(image.image);
        it != framebuffers_import_depth_edram_.end()) {
      dfn_.vkDestroyFramebuffer(device_, it->second, nullptr);
      framebuffers_import_depth_edram_.erase(it);
    }
    for (size_t i = edram4_split_list_.size(); i-- > 0;) {
      const uint32_t physical = edram4_split_list_[i];
      if (edram4_splits_[physical].rest == &image || owners_tiles_edram4_[physical].image == &image)
        EraseSplitEDRAM4(physical);
    }
    for (auto& owner : owners_tiles_edram4_) if (owner.image == &image) owner = {};
    ++edram4_epoch_;
    if (image.view != VK_NULL_HANDLE) dfn_.vkDestroyImageView(device_, image.view, nullptr);
    if (image.image != VK_NULL_HANDLE) dfn_.vkDestroyImage(device_, image.image, nullptr);
    if (image.memory != VK_NULL_HANDLE) dfn_.vkFreeMemory(device_, image.memory, nullptr);
    image = Image{};
  }

  void Prepare(Image& image) {
    if (image.prepared) {
      return;
    }
    const VkCommandBuffer commands = CommandsUpload();
    if (commands == VK_NULL_HANDLE) {
      return;
    }
    VkImageMemoryBarrier barrier{};
    barrier.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
    barrier.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    barrier.newLayout = VK_IMAGE_LAYOUT_GENERAL;
    barrier.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    const bool depth = image.format == VK_FORMAT_D24_UNORM_S8_UINT ||
                             image.format == VK_FORMAT_D32_SFLOAT_S8_UINT;
    barrier.image = image.image;
    barrier.subresourceRange = depth ? kRangeDepth : kRangeColor;
    barrier.dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT | VK_ACCESS_TRANSFER_WRITE_BIT;
    dfn_.vkCmdPipelineBarrier(commands, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,
                              VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, nullptr, 0, nullptr, 1,
                              &barrier);
    if (depth) {
      if (!image.accepts_target_of_copy && draws_) {
        if (!draws_->ClearDepthInPass(commands, image, 1.0f, 0) &&
            ++cleared_in_failed_pass_ <= 8) {
          REXLOG_WARN("[native] targets: could NOT prepare the {}x{} depth by opening a clear "
                      "pass (failure {})",
                      image.width, image.height, cleared_in_failed_pass_);
        }
      } else if (clear_depth_) {
        const VkClearDepthStencilValue far_value{1.0f, 0};
        clear_depth_(commands, image.image, VK_IMAGE_LAYOUT_GENERAL, &far_value, 1,
                            &kRangeDepth);
      }
    } else {
      const VkClearColorValue zero{};
      dfn_.vkCmdClearColorImage(commands, image.image, VK_IMAGE_LAYOUT_GENERAL, &zero,
                                1, &kRangeColor);
    }
    image.prepared = true;
    if (draws_) {
      draws_->InvalidateTextures();
    }
  }

  std::map<std::string, uint64_t> edram4_operations_;
  bool EnsureCapacityConversionEDRAM4(const char* operation) {
    if (REXCVAR_GET(masseffect_native_edram_alias_mode) != 4)
      return slots_[slot_].conversions_edram < kConversionsEDRAMPerSlot;
    if (draws_) draws_->FinishPass();
    if (!Record()) return false;
    ++edram4_operations_[operation];
    MarkGpu(std::strcmp(operation, "depth import") == 0     ? kGpuEdramImport
              : std::strcmp(operation, "depth export") == 0   ? kGpuEdramExport
              : std::strcmp(operation, "guestspace depth resolve") == 0 ? kGpuCopies
                                                              : kGpuEdramAlias);
    if (slots_[slot_].conversions_edram < kConversionsEDRAMPerSlot) return true;
    const uint32_t slot_previous = slot_;
    const uint32_t used = slots_[slot_].conversions_edram;
    ++edram4_capacity_rollovers_;
    if (edram4_capacity_rollovers_ <= 8)
      REXLOG_WARN("[native] EDRAM mode4 conversion capacity rollover {}: slot {} count {}/{} operation {}",
                  edram4_capacity_rollovers_, slot_previous, used,
                  kConversionsEDRAMPerSlot, operation);
    if (!SendWork(true) || !Record()) {
      ++edram4_capacity_rollover_failures_;
      REXLOG_ERROR("[native] EDRAM mode4 conversion capacity rollover failed: slot {} operation {}",
                   slot_previous, operation);
      return false;
    }
    return slots_[slot_].conversions_edram < kConversionsEDRAMPerSlot;
  }

  bool Record() {
    if (recording_) {
      return true;
    }
    const auto before_record = std::chrono::steady_clock::now();
    const bool recording = BeginRecording();
    ns_record_ += uint64_t(std::chrono::duration_cast<std::chrono::nanoseconds>(
        std::chrono::steady_clock::now() - before_record).count());
    return recording;
  }

  bool BeginRecording() {
    slot_ = (slot_ + 1) % used_slots_;
    SlotWork& slot = slots_[slot_];
    Complete(slot);
    if (resolved_pool_device_error_) return false;
    dfn_.vkResetCommandPool(device_, slot.pool_work, 0);
    dfn_.vkResetCommandPool(device_, slot.pool_upload, 0);
    dfn_.vkResetDescriptorPool(device_, slot.pool_conversion_edram, 0);
    dfn_.vkResetDescriptorPool(device_, slot.pool_conversion_depth_edram, 0);
    if (slot.pool_import_depth_edram)
      dfn_.vkResetDescriptorPool(device_, slot.pool_import_depth_edram, 0);
    if (slot.pool_conv_color_frag) dfn_.vkResetDescriptorPool(device_, slot.pool_conv_color_frag, 0);
    if (slot.pool_stencil_copy) dfn_.vkResetDescriptorPool(device_, slot.pool_stencil_copy, 0);
    slot.conversions_edram = 0;
    commands_work_ = slot.work;
    commands_upload_ = slot.upload;
    recording_upload_ = false;
    VkCommandBufferBeginInfo start{};
    start.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
    start.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    if (dfn_.vkBeginCommandBuffer(commands_work_, &start) != VK_SUCCESS) {
      return false;
    }
    slot.categories.clear();
    slot.labels.clear();
    slot.descriptions.clear();
    slot.draws_mark.clear();
    if (queries_ != VK_NULL_HANDLE) {
      dfn_.vkCmdResetQueryPool(commands_work_, queries_, slot_ * kMarksPerSlot,
                               kMarksPerSlot);
    }
    slot.stats.clear();
    slot.stats_draw.clear();
    slot.draw_ps.clear();
    slot.draw_vs.clear();
    if (marks_draw_ != VK_NULL_HANDLE && window_diagnostic_) {
      dfn_.vkCmdResetQueryPool(commands_work_, marks_draw_, slot_ * kStatsDrawPerSlot * 2,
                               kStatsDrawPerSlot * 2);
    }
    if (stats_ != VK_NULL_HANDLE && REXCVAR_GET(masseffect_native_stats_pipeline) &&
        REXCVAR_GET(masseffect_native_stats_per_draw_s) <= 0) {
      dfn_.vkCmdResetQueryPool(commands_work_, stats_,
                               slot_ * kStatsPerSlot, kStatsPerSlot);
    }
    if (stats_draw_ != VK_NULL_HANDLE && window_diagnostic_) {
      dfn_.vkCmdResetQueryPool(commands_work_, stats_draw_,
                               slot_ * kStatsDrawPerSlot,
                               kStatsDrawPerSlot);
    }
    slot.precise_marks = precise_marks_;
    slot.ab_off = ::me::native::g_ab_off_target.load(std::memory_order_relaxed) != 0;
    recording_ = true;
    MarkGpu(kGpuOther);
    ++generation_commands_;
    if (draws_) {
      draws_->UseSlot(slot_);
    }
    return true;
  }

  void Complete(SlotWork& slot) {
    for (SlotWork& other : slots_) {
      if (&other != &slot && other.pending && other.order < slot.order &&
          dfn_.vkGetFenceStatus(device_, other.fence) == VK_SUCCESS) {
        CompleteA(other);
      }
    }
    CompleteA(slot);
  }

  void CompleteA(SlotWork& slot) {
    if (!slot.pending) {
      return;
    }
    const auto before_wait = std::chrono::steady_clock::now();
    const VkResult result_wait = dfn_.vkWaitForFences(device_, 1, &slot.fence, VK_TRUE, UINT64_MAX);
    if (result_wait != VK_SUCCESS) {
      resolved_pool_device_error_ = true;
      REXLOG_ERROR("[native] work fence wait failed {}; resolved allocation cache disabled", int(result_wait));
      return;
    }
    order_completed_work_ = me::native::ObserveResolvedAllocationCompletion(
        order_completed_work_, slot.order, true);
    ns_waits_gpu_ += uint64_t(std::chrono::duration_cast<std::chrono::nanoseconds>(
                                    std::chrono::steady_clock::now() - before_wait)
                                    .count());
    ++waits_gpu_;
    dfn_.vkResetFences(device_, 1, &slot.fence);
    slot.pending = false;
    const uint32_t marked = uint32_t(slot.categories.size());
    if (queries_ != VK_NULL_HANDLE && marked >= 2) {
      static std::vector<uint64_t> marks_buffer(kMarksPerSlot);
      uint64_t* const marks = marks_buffer.data();
      const uint32_t index = uint32_t(&slot - slots_.data());
      if (read_queries_(device_, queries_, index * kMarksPerSlot, marked,
                          sizeof(uint64_t) * marked, marks, sizeof(uint64_t),
                          VK_QUERY_RESULT_64_BIT) == VK_SUCCESS &&
          marks[marked - 1] >= marks[0]) {
        if (dump_remaining_marks_ > 0 || (REXCVAR_GET(masseffect_diag_dump_marks_s) > 0 && !dump_done_marks_ &&
            std::chrono::steady_clock::now() - dump_start_ >
                std::chrono::seconds(REXCVAR_GET(masseffect_diag_dump_marks_s)))) {
          if (!dump_done_marks_) { dump_done_marks_ = true; dump_remaining_marks_ = 6; }
          --dump_remaining_marks_;
          std::string list;
          for (uint32_t i = 0; i + 1 < marked; ++i) {
            const double ms = marks[i + 1] >= marks[i] ? double(marks[i + 1] - marks[i]) * period_mark_ns_ / 1e6 : -1;
            if (ms < 0.05) continue;
            const uint32_t e = i < slot.labels.size() ? slot.labels[i] : 0;
            const uint64_t dsc = i < slot.descriptions.size() ? slot.descriptions[i] : 0;
            const uint32_t nd = i < slot.draws_mark.size() ? slot.draws_mark[i] : 0;
            list += fmt::format(" [{}:c{} VS{} PS{} {}x{} f{}/d{} {} draws {:.2f}]", i, slot.categories[i], e >> 16,
                                 e & 0xFFFF, dsc >> 48, (dsc >> 32) & 0xFFFF, (dsc >> 16) & 0xFFFF, dsc & 0xFFFF, nd, ms);
          }
          REXLOG_INFO("[native] GPU marks of one slot ({} marks):{}", marked, list);
        }
        for (uint32_t i = 0; i + 1 < marked; ++i) {
          if (marks[i + 1] >= marks[i] && slot.categories[i] < kGpuCategories) {
            const uint64_t ns = uint64_t(double(marks[i + 1] - marks[i]) * period_mark_ns_);
            gpu_categories_ns_[slot.categories[i]] += ns;
            gpu_ab_ns_[slot.ab_off ? 1 : 0][slot.categories[i]] += ns;
            if (i < slot.labels.size())
              gpu_labels_ns_[(uint64_t(slot.categories[i]) << 32) | slot.labels[i]] += ns;
            ++cat_intervals_[slot.categories[i]];
            cat_max_ns_[slot.categories[i]] = std::max(cat_max_ns_[slot.categories[i]], ns);
            if (ns >= 1000000) ++cat_long_[slot.categories[i]];
            if (ns > mark_max_ns_) {
              mark_max_ns_ = ns;
              mark_max_desc_ = fmt::format("{:.2f} ms in category {} at mark {}/{} (prev cat {}, next cat {})",
                  double(ns) / 1e6, slot.categories[i], i, marked,
                  i ? int(slot.categories[i - 1]) : -1,
                  i + 1 < marked - 1 ? int(slot.categories[i + 1]) : -1);
            }
          }
        }
        if (mark_previous_end_ != 0) {
          if (marks[0] >= mark_previous_end_) {
            const uint64_t gap = uint64_t(double(marks[0] - mark_previous_end_) * period_mark_ns_);
            gpu_categories_ns_[kGpuGapBetweenJobs] += gap;
            gpu_ab_ns_[slot.ab_off ? 1 : 0][kGpuGapBetweenJobs] += gap;
          }
        }
        mark_previous_end_ = marks[marked - 1];
        gpu_ns_ += uint64_t(double(marks[marked - 1] - marks[0]) * period_mark_ns_);
      } else {
        mark_previous_end_ = 0;
      }
    } else {
      mark_previous_end_ = 0;
    }
    slot.categories.clear();
    slot.labels.clear();
    slot.descriptions.clear();
    slot.draws_mark.clear();
    ReadStats(slot);
    ReadStatsDraw(slot);
    WriteReads(slot.reads);
  }

  void ReadStatsDraw(SlotWork& slot) {
    if (slot.stats_draw.empty()) {
      return;
    }
    const uint32_t n = uint32_t(slot.stats_draw.size());
    std::vector<uint64_t> values(size_t(n) * kCountersStat, 0);
    if (stats_draw_ != VK_NULL_HANDLE && read_queries_ &&
        read_queries_(device_, stats_draw_, slot.stats_draw.front().first, n,
                        sizeof(uint64_t) * values.size(), values.data(),
                        sizeof(uint64_t) * kCountersStat,
                        VK_QUERY_RESULT_64_BIT) == VK_SUCCESS) {
      for (uint32_t i = 0; i < n; ++i) {
      }
      std::vector<uint64_t> marks(size_t(n) * 2, 0);
      const bool with_marks =
          marks_draw_ != VK_NULL_HANDLE && slot.draw_ps.size() == n &&
          read_queries_(device_, marks_draw_, slot.stats_draw.front().first * 2, n * 2,
                          sizeof(uint64_t) * marks.size(), marks.data(), sizeof(uint64_t),
                          VK_QUERY_RESULT_64_BIT) == VK_SUCCESS;
      if (slot.draw_ps.size() == n) {
        for (uint32_t i = 0; i < n; ++i) {
          CostShader& cost = cost_per_shader_[slot.draw_ps[i]];
          if (with_marks && marks[i * 2 + 1] > marks[i * 2]) {
            const uint64_t ns = uint64_t(double(marks[i * 2 + 1] - marks[i * 2]) * period_mark_ns_);
            cost.ns += ns;
            if (ns >= cost.draw_more_expensive_ns && i < slot.draw_vs.size()) {
              cost.draw_more_expensive_ns = uint32_t(std::min<uint64_t>(ns, UINT32_MAX));
              cost.vs = slot.draw_vs[i];
            }
          }
          cost.vertices += values[i * kCountersStat + 0];
          cost.primitives += values[i * kCountersStat + 1];
          cost.fragments += values[i * kCountersStat + 2];
          ++cost.draws;
        }
      }
      if (!read_window_) {
        read_window_ = true;
        ++cost_frames_;
      }
    }
    slot.stats_draw.clear();
    slot.draw_ps.clear();
    slot.draw_vs.clear();
  }

  void ReportCostPerShader() {
    if (cost_per_shader_.empty() || !cost_frames_) {
      return;
    }
    constexpr double kScale = 1.627;
    std::vector<std::pair<uint32_t, CostShader>> order(cost_per_shader_.begin(), cost_per_shader_.end());
    std::sort(order.begin(), order.end(),
              [](const auto& a, const auto& b) { return a.second.ns > b.second.ns; });
    std::array<double, kGpuCategories> per_category{};
    double total = 0.0;
    uint64_t draws = 0, fragments = 0;
    for (const auto& [key, cost] : order) {
      const double ms = double(cost.ns) * kScale / 1e6 / double(cost_frames_);
      per_category[(key >> 24) % kGpuCategories] += ms;
      total += ms;
      draws += cost.draws;
      fragments += cost.fragments;
    }
    std::string categories;
    for (uint32_t c = 0; c < kGpuCategories; ++c) {
      if (per_category[c] >= 0.05) categories += fmt::format(" c{} {:.1f}", c, per_category[c]);
    }
    REXLOG_INFO("[native] per-draw GPU time ({} diagnostic frames, serialized): {:.1f} ms/frame, {} draws, "
                "{:.2f} Mfrag; by category (ms):{}",
                cost_frames_, total, draws / cost_frames_,
                double(fragments) / 1e6 / double(cost_frames_), categories);
    const size_t n = std::min<size_t>(order.size(), 25);
    for (size_t i = 0; i < n; ++i) {
      const auto& [key, cost] = order[i];
      const double ms = double(cost.ns) * kScale / 1e6 / double(cost_frames_);
      const uint32_t ps = key & 0xFFFFFF;
      REXLOG_INFO("[native]   #{} PS n{} cat {}: {:.2f} ms/frame, {} draws, {:.3f} Mfrag, {:.1f} ns/frag, "
                  "{} vertices, {} clip prims, costliest draw {:.2f} ms with VS n{}",
                  i + 1, ps ? int(ps) - 1 : -1, key >> 24, ms, cost.draws / cost_frames_,
                  double(cost.fragments) / 1e6 / double(cost_frames_),
                  cost.fragments ? double(cost.ns) * kScale / double(cost.fragments) : 0.0,
                  cost.vertices / cost_frames_, cost.primitives / cost_frames_,
                  double(cost.draw_more_expensive_ns) * kScale / 1e6, cost.vs ? int(cost.vs) - 1 : -1);
    }
    cost_per_shader_.clear();
    cost_frames_ = 0;
  }

  void ReadStats(SlotWork& slot) {
    if (slot.stats.empty()) {
      return;
    }
    const uint32_t n = uint32_t(slot.stats.size());
    std::array<uint64_t, kStatsPerSlot * kCountersStat> values{};
    if (stats_ != VK_NULL_HANDLE && read_queries_ &&
        read_queries_(device_, stats_, slot.stats.front().first, n,
                        sizeof(uint64_t) * kCountersStat * n, values.data(),
                        sizeof(uint64_t) * kCountersStat,
                        VK_QUERY_RESULT_64_BIT) == VK_SUCCESS) {
      for (uint32_t i = 0; i < n; ++i) {
        const uint8_t c = slot.stats[i].second;
        if (c < kGpuCategories) {
          vertices_category_[c] += values[i * kCountersStat + 0];
          primitives_category_[c] += values[i * kCountersStat + 1];
          fragments_category_[c] += values[i * kCountersStat + 2];
        }
      }
    }
    slot.stats.clear();
  }

  bool SendWork(bool wait) {
    if (recording_) {
      ++report_sends_;
      if (draws_) {
        draws_->BeforeSend();
      }
      recording_ = false;
      std::array<VkCommandBuffer, 2> buffers{};
      uint32_t n = 0;
      if (recording_upload_) {
        recording_upload_ = false;
        VkMemoryBarrier after_uploads{};
        after_uploads.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER;
        after_uploads.srcAccessMask = VK_ACCESS_MEMORY_WRITE_BIT;
        after_uploads.dstAccessMask = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT;
        dfn_.vkCmdPipelineBarrier(commands_upload_, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
                                  VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 1, &after_uploads,
                                  0, nullptr, 0, nullptr);
        if (dfn_.vkEndCommandBuffer(commands_upload_) != VK_SUCCESS) {
          return false;
        }
        buffers[n++] = commands_upload_;
      }
      if (queries_ != VK_NULL_HANDLE) {
        SlotWork& marked = slots_[slot_];
        write_mark_(commands_work_, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, queries_,
                        slot_ * kMarksPerSlot + uint32_t(marked.categories.size()));
        marked.categories.push_back(kGpuEnd);
      }
      if (dfn_.vkEndCommandBuffer(commands_work_) != VK_SUCCESS) {
        return false;
      }
      buffers[n++] = commands_work_;
      VkSubmitInfo send{};
      send.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
      send.commandBufferCount = n;
      send.pCommandBuffers = buffers.data();
      {
        const auto queue = vulkan_device_->AcquireQueue(family_, 0);
        if (dfn_.vkQueueSubmit(queue.queue(), 1, &send, slots_[slot_].fence) != VK_SUCCESS) {
          return false;
        }
      }
      SlotWork& slot = slots_[slot_];
      slot.pending = true;
      slot.order = ++sends_;
      slot.sent = std::chrono::steady_clock::now();
      slot.reads.insert(slot.reads.end(), pending_reads_.begin(),
                             pending_reads_.end());
      pending_reads_.clear();
    }
    if (wait) {
      Complete(slots_[slot_]);
    }
    return true;
  }

  static uint64_t ParkedKey(uint32_t base, uint32_t width, uint32_t height, uint32_t format) {
    return (uint64_t(base) << 32) ^ (uint64_t(width & 0xFFF) << 20) ^ (uint64_t(height & 0xFFF) << 8) ^
           (uint64_t(format) * 0x9E3779B1ull);
  }
  std::unordered_map<uint64_t, Resolved> parked_resolved_;
  uint64_t parked_resolved_stores_ = 0, parked_resolved_reuses_ = 0;
  uint64_t parked_fetches_ = 0;

  const ImageNative* ParkedForFetch(uint32_t address, uint32_t width, uint32_t height, uint32_t guest_format) {
    for (auto& [key, parked] : parked_resolved_) {
      if (parked.image.width != width || parked.image.height != height || !parked.image.prepared) continue;
      if (key != ParkedKey(address, width, height, uint32_t(parked.image.format))) continue;
      if (parked.guest_format >= 64 || guest_format >= 64 ||
          gr::GetBaseFormat(xenos::TextureFormat(parked.guest_format)) !=
              gr::GetBaseFormat(xenos::TextureFormat(guest_format)))
        continue;
      parked.last_read = presented_;
      return &parked.image;
    }
    return nullptr;
  }

  std::array<uint64_t, 16> waits_gpu_reason_{};
  void ReportWaitsGpu() {
    std::string list;
    if (parked_resolved_stores_ || parked_resolved_reuses_)
      list += fmt::format(" (banjo parked resolves: {} stored, {} reused, {} parked)", parked_resolved_stores_,
                          parked_resolved_reuses_, parked_resolved_.size());
    parked_resolved_stores_ = parked_resolved_reuses_ = 0;
    for (size_t i = 1; i < waits_gpu_reason_.size(); ++i) {
      if (waits_gpu_reason_[i]) list += fmt::format(" site{}={}", i, waits_gpu_reason_[i]);
      waits_gpu_reason_[i] = 0;
    }
    if (!edram4_operations_.empty()) {
      std::string ops;
      for (const auto& [name, n] : edram4_operations_) ops += fmt::format(" {}={}", name, n);
      edram4_operations_.clear();
      REXLOG_INFO("[native] EDRAM mode4 operations since last report:{}; sync cache: {} tiles skipped, "
                  "{} transferred; batched: {} runs, {} import passes and {} compute barrier pairs saved",
                  ops, edram4_sync_skipped_, edram4_sync_copied_, edram4_batch_spans_,
                  edram4_batch_saved_passes_, edram4_batch_saved_barriers_);
      edram4_sync_skipped_ = edram4_sync_copied_ = 0;
      edram4_batch_spans_ = edram4_batch_saved_passes_ = edram4_batch_saved_barriers_ = 0;
      if (dead_draws_skipped_ || dead_draws_checked_) {
        REXLOG_INFO("[native] draws that write nothing (banjo_gpu_skip_dead_draws), since the last report: {} skipped; "
                    "verify mode: {} drawn and checked, {} with writes in the renderer's analysis (cumulative)",
                    dead_draws_skipped_, dead_draws_checked_, dead_draws_disagreed_);
        dead_draws_skipped_ = dead_draws_checked_ = 0;
      }
      static const char* kCaller[4] = {"draw", "clear", "color-resolve", "depth-resolve"};
      static const char* kKind[5] = {"depth-repr-switch", "depth-depth", "color->depth", "depth->color",
                                     "color->color"};
      std::string causes;
      for (uint32_t m = 0; m < 4; ++m)
        for (uint32_t k = 0; k < 5; ++k)
          if (edram4_transfer_ops_[m][k])
            causes += fmt::format(" {}/{}={}ops/{}tiles", kCaller[m], kKind[k], edram4_transfer_ops_[m][k],
                                  edram4_transfer_tiles_[m][k]);
      std::string full;
      for (uint32_t k = 0; k < 5; ++k)
        if (edram4_transfer_full_[k]) full += fmt::format(" {}={}", kKind[k], edram4_transfer_full_[k]);
      REXLOG_INFO("[native] EDRAM mode4 transfer causes:{}; whole-target runs:{}", causes,
                  full.empty() ? " none" : full);
      if (REXCVAR_GET(masseffect_native_conversion_frag)) {
        REXLOG_INFO("[native] EDRAM mode4 color conversions as fragment passes: {} done, {} declined (compute) since "
                    "the last report", conv_color_frag_uses_ - conv_color_frag_uses_report_,
                    conv_color_frag_rejections_ - conv_color_frag_rejections_report_);
        {
          std::string m;
          for (uint32_t k = 0; k < conv_color_frag_reasons_.size(); ++k)
            if (conv_color_frag_reasons_[k]) m += fmt::format(" [{}: {}]", k, conv_color_frag_reasons_[k]);
          if (!m.empty()) REXLOG_INFO("[native] EDRAM mode4 fragment conversions declined by (return #):{}", m);
          conv_color_frag_reasons_ = {};
        }
        conv_color_frag_uses_report_ = conv_color_frag_uses_;
        conv_color_frag_rejections_report_ = conv_color_frag_rejections_;
      }
      std::vector<std::pair<std::string, ParEDRAM4>> pairs(edram4_transfer_pairs_.begin(),
                                                           edram4_transfer_pairs_.end());
      std::sort(pairs.begin(), pairs.end(),
                [](const auto& a, const auto& b) { return a.second.ops > b.second.ops; });
      std::string top;
      for (size_t i = 0; i < std::min<size_t>(pairs.size(), 10); ++i)
        top += fmt::format(" [{} {}ops/{}tiles]", pairs[i].first, pairs[i].second.ops, pairs[i].second.tiles);
      for (size_t i = 0; i < std::min<size_t>(pairs.size(), 8); ++i)
      {
        std::vector<std::pair<std::string, std::pair<uint64_t, uint64_t>>> d(pairs[i].second.draws.begin(),
                                                                             pairs[i].second.draws.end());
        std::sort(d.begin(), d.end(), [](const auto& a, const auto& b) { return a.second.first > b.second.first; });
        std::string list;
        for (size_t j = 0; j < std::min<size_t>(d.size(), 5); ++j)
          list += fmt::format(" {}={}ops/{}t", d[j].first, d[j].second.first, d[j].second.second);
        REXLOG_INFO("[native] EDRAM mode4 pair {} draws:{} | first: {}", pairs[i].first, list,
                    pairs[i].second.example);
      }
      REXLOG_INFO("[native] EDRAM mode4 top transfer pairs:{}; proven-overwrite binds {}; redirected depth "
                  "clears {} ({} tiles), declined {}; redirected stencil clears {} ({} tiles), declined {}; "
                  "GPU marks dropped {}", top, edram4_overwrites_,
                  edram4_redirected_, edram4_redirected_tiles_, edram4_redirected_no_,
                  edram4_stencil_redirected_, edram4_stencil_redirected_tiles_, edram4_stencil_redirected_no_,
                  exhausted_marks_);
      exhausted_marks_ = 0;
      if (!edram4_stencil_no_reasons_.empty()) {
        std::string m;
        for (const auto& [k, v] : edram4_stencil_no_reasons_) m += fmt::format(" [{}: {}]", k, v);
        REXLOG_INFO("[native] EDRAM mode4 stencil clear redirect declined by:{}", m);
        edram4_stencil_no_reasons_.clear();
      }
      for (const auto& [reason, count] : edram4_depth_no_pending_) {
        edram4_depth_no_reasons_[fmt::format("{} (depth info {:08X})", reason.first, reason.second)] += count;
      }
      edram4_depth_no_pending_.clear();
      if (!edram4_depth_no_reasons_.empty()) {
        std::string m;
        for (const auto& [k, v] : edram4_depth_no_reasons_) m += fmt::format(" [{}: {}]", k, v);
        REXLOG_INFO("[native] EDRAM mode4 depth clear redirect declined by:{}", m);
        edram4_depth_no_reasons_.clear();
      }
      if (const uint64_t memo_total = edram4_memo_hits_ + edram4_memo_misses_ + edram4_memo_ineligible_) {
        REXLOG_INFO("[native] EDRAM draw memo (banjo_ring_edram_memo {}): {} draws prepared from the memo, {} by the "
                    "full path, {} not eligible ({:.1f} % from the memo); {} checked against the full path",
                    edram4_memo_on_ ? "on" : "off", edram4_memo_hits_, edram4_memo_misses_, edram4_memo_ineligible_,
                    100.0 * double(edram4_memo_hits_) / double(memo_total), edram4_memo_checked_);
        edram4_memo_hits_ = edram4_memo_misses_ = edram4_memo_ineligible_ = edram4_memo_checked_ = 0;
      }
      if (target_memo_hits_) {
        REXLOG_INFO("[native] target memo (banjo_ring_target_memo {}): {} lookups answered from the memo ({} checked "
                    "against the lookup)", target_memo_on_ ? "on" : "off", target_memo_hits_, target_memo_checked_);
        target_memo_hits_ = target_memo_checked_ = 0;
      }
      if (edram4_redirected_color_tiles_)
        REXLOG_INFO("[native] EDRAM mode4 redirected clears into color owners: {} tiles", edram4_redirected_color_tiles_);
      edram4_redirected_color_tiles_ = 0;
      if (clear_merge_uses_ || clear_merge_old_path_)
        REXLOG_INFO("[native] EDRAM mode4 redirected clears merged (banjo_gpu_edram4_clear_merge): {} clears, {} runs "
                    "of tiles in {} passes and {} rectangles ({} barriers instead of {}); {} took the old path",
                    clear_merge_uses_, clear_merge_regions_, clear_merge_passes_, clear_merge_rects_,
                    2 * clear_merge_uses_, 2 * clear_merge_regions_, clear_merge_old_path_);
      clear_merge_uses_ = clear_merge_regions_ = clear_merge_passes_ = clear_merge_rects_ = clear_merge_old_path_ = 0;
      if (edram4_consumer_uses_)
        REXLOG_INFO("[native] EDRAM mode4 redirected clears straight into their consumer: {}", edram4_consumer_uses_);
      if (edram4_color_consumer_uses_ || edram4_alias_by_shape_ || edram4_copy_batches_)
        REXLOG_INFO("[native] EDRAM mode4, since the last report: colour halves of clears straight into their consumer "
                    "(banjo_gpu_edram4_color_consumer) {} ({} tiles); depth clears given their 1x view by shape "
                    "(banjo_gpu_edram4_alias_by_shape) {}; tile copies (banjo_gpu_edram4_copy_batch) {} runs in {} "
                    "vkCmdCopyImage", edram4_color_consumer_uses_, edram4_color_consumer_tiles_,
                    edram4_alias_by_shape_, edram4_copy_batched_runs_, edram4_copy_batches_);
      edram4_color_consumer_uses_ = edram4_color_consumer_tiles_ = edram4_alias_by_shape_ = 0;
      edram4_copy_batches_ = edram4_copy_batched_runs_ = 0;
      if (edram4_splits_made_ || edram4_splits_healed_ || edram4_splits_left_to_draw_ || !edram4_split_list_.empty()) {
        std::string why;
        for (const auto& [k, v] : edram4_split_heal_reasons_) why += fmt::format(" [{}: {}]", k, v);
        REXLOG_INFO("[native] EDRAM mode4 split tiles (banjo_gpu_edram4_split_tiles), since the last report: {} tiles "
                    "taken without a transfer ({} asked for with their own stencil), {} splits ended by a whole "
                    "overwrite (their rest never moved), {} healed{}; {} checks found the draw inside its part; {} "
                    "partial clears left to the drawn view; {} tiles split now; {} tiles not taken split (their "
                    "rest was needed the last times); {} heals by a clipped import{}", edram4_splits_made_,
                    edram4_splits_own_stencil_, edram4_splits_dropped_, edram4_splits_healed_, why,
                    edram4_splits_kept_, edram4_splits_left_to_draw_, edram4_split_list_.size(),
                    edram4_splits_not_taken_, edram4_split_heals_by_import_,
                    edram4_splits_poisoned_ ? fmt::format("; DIAGNOSTIC: {} rest rectangles filled (cumulative)",
                                                          edram4_splits_poisoned_) : std::string());
        edram4_splits_made_ = edram4_splits_dropped_ = edram4_splits_healed_ = edram4_splits_kept_ = 0;
        edram4_splits_left_to_draw_ = edram4_splits_own_stencil_ = edram4_splits_not_taken_ = 0;
        edram4_split_heal_reasons_.clear();
      }
      if (edram4_redirected_color0_tiles_) {
        REXLOG_INFO("[native] EDRAM mode4 depth + color 0 clears redirected into their 1x owners "
                    "(banjo_gpu_edram4_clear_color0): {} tiles in {} clears", edram4_redirected_color0_tiles_,
                    edram4_redirected_color0_areas_);
        edram4_redirected_color0_tiles_ = edram4_redirected_color0_areas_ = 0;
      }
      if (resolve_draws_ != resolve_draws_report_ || resolve_draws_declined_ != resolve_draws_declined_report_) {
        REXLOG_INFO("[native] resolves drawn on the 3D engine (banjo_gpu_resolve_draw) since the last report: {}, "
                    "copied as before: {}", resolve_draws_ - resolve_draws_report_,
                    resolve_draws_declined_ - resolve_draws_declined_report_);
        resolve_draws_report_ = resolve_draws_;
        resolve_draws_declined_report_ = resolve_draws_declined_;
      }
      edram4_consumer_uses_ = 0;
      edram4_stencil_redirected_ = edram4_stencil_redirected_tiles_ = edram4_stencil_redirected_no_ = 0;
      REXLOG_INFO("[native] GPU longest single interval since last report: {}", mark_max_desc_.empty() ? "-" : mark_max_desc_);
      {
        std::string cats;
        for (uint32_t c = 0; c < kGpuCategories; ++c)
          if (cat_intervals_[c])
            cats += fmt::format(" [cat {}: {} intervals, {} >= 1 ms, max {:.2f} ms]", c, cat_intervals_[c],
                                cat_long_[c], double(cat_max_ns_[c]) / 1e6);
        REXLOG_INFO("[native] GPU intervals by category:{}", cats);
        std::vector<std::pair<uint64_t, uint64_t>> top(gpu_labels_ns_.begin(), gpu_labels_ns_.end());
        std::sort(top.begin(), top.end(), [](const auto& a, const auto& b) { return a.second > b.second; });
        std::string list;
        static const size_t lines = REXCVAR_GET(banjo_diag_gpu_groups) ? 48 : 16;
        for (size_t k = 0; k < std::min<size_t>(top.size(), lines); ++k)
          list += fmt::format(" [cat {} VS{} PS{}: {:.1f} ms]", top[k].first >> 32, (top[k].first >> 16) & 0xFFFF,
                               top[k].first & 0xFFFF, double(top[k].second) / 1e6);
        REXLOG_INFO("[native] GPU time by pass (category, first draw's shaders), 10 s:{}", list);
        gpu_labels_ns_.clear();
        cat_intervals_ = {};
        cat_max_ns_ = {};
        cat_long_ = {};
      }
      mark_max_ns_ = 0;
      mark_max_desc_.clear();
      REXLOG_INFO("[native] EDRAM mode4 CPU bookkeeping since last report: sync {} calls / {} tiles, publish {} calls "
                  "/ {} tiles; O(1) fast paths: sync {}, publish {}", edram4_sync_calls_, edram4_sync_visited_,
                  edram4_pub_calls_, edram4_pub_visited_, edram4_sync_fast_, edram4_pub_fast_);
      edram4_sync_fast_ = edram4_pub_fast_ = 0;
      REXLOG_INFO("[native] EDRAM mode4 lazy stencil: {} depth-only imports, {} returned home (stencil kept), "
                  "{} inexact, {} late stencil users, {} exports of deferred stencil, {} tiles inherited by depth-only "
                  "draws, {} before a full stencil replace, {} late fetches ({} tiles)", edram4_stencil_skipped_,
                  edram4_stencil_returned_, edram4_stencil_inexact_, edram4_stencil_late_,
                  edram4_stencil_exported_, edram4_stencil_inherited_, edram4_stencil_replaced_,
                  edram4_stencil_fetched_, edram4_stencil_fetched_tiles_);
      edram4_stencil_inherited_ = edram4_stencil_replaced_ = edram4_stencil_fetched_ =
          edram4_stencil_fetched_tiles_ = 0;
      if (resolve_clears_merged_)
        REXLOG_INFO("[native] resolve clears in one pass (banjo_gpu_resolve_clear_merge): {} clears, {} passes saved",
                    resolve_clears_merged_, resolve_clear_passes_saved_);
      resolve_clears_merged_ = resolve_clear_passes_saved_ = 0;
      if (lean_barriers_skipped_ || lean_resolve_barriers_)
        REXLOG_INFO("[native] EDRAM clear passes without full barriers (banjo_gpu_edram4_lean_barriers): {} barriers "
                    "left out; {} depth resolves with narrowed barriers", lean_barriers_skipped_,
                    lean_resolve_barriers_);
      lean_barriers_skipped_ = lean_resolve_barriers_ = 0;
      if (fetch3d_)
        REXLOG_INFO("[native] late stencil fetches in the 3D engine (banjo_gpu_stencil_fetch_3d): {} imports ({} a "
                    "stencil clear only: no bit ever set in the source)", fetch3d_, fetch3d_clear_only_);
      fetch3d_ = fetch3d_clear_only_ = 0;
      if (partial_draws_)
        REXLOG_INFO("[native] stencil-replacing draws that fetched only their partly covered tiles "
                    "(banjo_gpu_stencil_clear_partial): {} draws, {} strips ({} tiles) fetched, {} rectangles tile by "
                    "tile; deferred tiles left in those views for later readers (the old rule fetched them): {}",
                    partial_draws_, partial_strips_, partial_tiles_, partial_fallback_, partial_left_);
      partial_draws_ = partial_strips_ = partial_tiles_ = partial_fallback_ = partial_left_ = 0;
      if (edram_checks_cpu_imports_)
        REXLOG_INFO("[native] EDRAM depth imports with the image checks made on the CPU (banjo_gpu_edram_checks_cpu): "
                    "{}", edram_checks_cpu_imports_);
      edram_checks_cpu_imports_ = 0;
      std::string nine;
      for (const auto& [k, v] : edram4_import9_pairs_) nine += fmt::format(" [{} {}ops/{}t]", k, v.first, v.second);
      REXLOG_INFO("[native] EDRAM mode4 9-pass imports:{}; stencil bit passes skipped (bit never set): {}; "
                  "copy-engine stencil imports {} ({} tiles)",
                  nine.empty() ? " none" : nine, edram4_bits_skipped_, edram4_stencil_copies_,
                  edram4_stencil_copies_tiles_);
      edram4_bits_skipped_ = edram4_stencil_copies_ = edram4_stencil_copies_tiles_ = 0;
      edram4_import9_pairs_.clear();
      edram4_stencil_skipped_ = edram4_stencil_returned_ = edram4_stencil_inexact_ = edram4_stencil_late_ =
          edram4_stencil_exported_ = 0;
      edram4_sync_calls_ = edram4_sync_visited_ = edram4_pub_calls_ = edram4_pub_visited_ = 0;
      edram4_overwrites_ = edram4_redirected_ = edram4_redirected_tiles_ = edram4_redirected_no_ = 0;
      edram4_transfer_pairs_.clear();
      edram4_transfer_ops_ = {}; edram4_transfer_tiles_ = {}; edram4_transfer_full_ = {};
    }
    uint64_t full_count = 0, ns_full = 0;
    if (draws_) {
      const auto e = draws_->Stats();
      full_count = e.full_sends - report_full_sends_;
      ns_full = e.ns_full_sends - report_ns_full_sends_;
      report_full_sends_ = e.full_sends;
      report_ns_full_sends_ = e.ns_full_sends;
      if (const uint64_t timed = e.drawn_timed - report_drawn_timed_) {
        auto us = [&](size_t i) { return double(e.stages_ns[i] - report_stages_ns_[i]) / 1e3 / double(timed); };
        REXLOG_INFO("[native] Draw stages (us per timed draw, {} timed): state {:.2f}, indices {:.2f}, textures "
                    "{:.2f}, pass {:.2f} (pass changes {:.2f}: finish {:.2f}, targets {:.2f}, framebuffer {:.2f}, "
                    "begin {:.2f}), uploads {:.2f}, pipeline {:.2f}, recording {:.2f}", timed, us(0), us(1), us(2),
                    us(3), us(7), us(8), us(9), us(10), us(11), us(4), us(5), us(6));
      }
      report_drawn_timed_ = e.drawn_timed;
      report_stages_ns_ = e.stages_ns;
    }
    REXLOG_INFO("[native] submissions since last report: {} ({} for a full upload buffer, {:.1f} ms inside "
                "them); slot fence waits {} ({:.1f} ms); full GPU drains:{}",
                report_sends_, full_count, double(ns_full) / 1e6, waits_gpu_ - report_waits_gpu_,
                double(ns_waits_gpu_ - report_ns_waits_gpu_) / 1e6, list.empty() ? " none" : list);
    report_sends_ = 0;
    report_waits_gpu_ = waits_gpu_;
    report_ns_waits_gpu_ = ns_waits_gpu_;
  }
  uint64_t report_sends_ = 0, report_full_sends_ = 0, report_ns_full_sends_ = 0;
  uint64_t report_drawn_timed_ = 0;
  std::array<uint64_t, kStagesDraw> report_stages_ns_{};
  uint64_t report_waits_gpu_ = 0, report_ns_waits_gpu_ = 0;

  void WaitGpu() {
    if (recording_) {
      if (!SendWork(false)) {
        resolved_pool_device_error_ = true;
        REXLOG_ERROR("[native] GPU submission failed; resolved allocation cache disabled");
        return;
      }
    }
    for (SlotWork& slot : slots_) {
      Complete(slot);
    }
    WaitOutputs();
  }

  void WaitOutputs() {
    for (uint32_t i = 0; i < kSlotsOutput; ++i) {
      if (pending_outputs_[i]) {
        const VkResult waited = dfn_.vkWaitForFences(device_, 1, &fences_output_[i], VK_TRUE, UINT64_MAX);
        if (waited != VK_SUCCESS) {
          resolved_pool_device_error_ = true;
          REXLOG_ERROR("[native] output fence wait failed {}; resolved allocation cache disabled", int(waited));
          return;
        }
        dfn_.vkResetFences(device_, 1, &fences_output_[i]);
        pending_outputs_[i] = false;
      }
    }
  }

  void NoteCopy(uint32_t base, uint32_t width, uint32_t height, uint64_t draws) {
    CopyTarget& d = copies_per_target_[base];
    d.width = width;
    d.height = height;
    ++d.copies;
    d.draws += draws;
    d.with_draws += draws != 0 ? 1 : 0;
    const auto now = std::chrono::steady_clock::now();
    if (now - report_copies_ < std::chrono::seconds(10)) {
      return;
    }
    report_copies_ = now;
    if (REXCVAR_GET(masseffect_native_edram_alias_mode) == 4)
      REXLOG_INFO("[native] EDRAM mode4 conversion capacity totals: {} rollovers, {} failed, current slot {} count {}/{}",
                  edram4_capacity_rollovers_, edram4_capacity_rollover_failures_, slot_,
                  slots_[slot_].conversions_edram, kConversionsEDRAMPerSlot);
    std::vector<std::pair<uint32_t, CopyTarget>> order(copies_per_target_.begin(),
                                                         copies_per_target_.end());
    std::sort(order.begin(), order.end(),
              [](const auto& a, const auto& b) { return a.first < b.first; });
    std::string list;
    uint32_t written = 0;
    for (const auto& [address, c] : order) {
      if (++written > 48) {
        list += fmt::format(" (and {} more addresses)", order.size() - 48);
        break;
      }
      const auto r = resolved_.find(address);
      const uint64_t reads = r != resolved_.end() ? r->second.reads : 0;
      if (r != resolved_.end()) {
        r->second.reads = 0;
      }
      list += fmt::format(" {:08X} {}x{}: {} copies, {} with draws ({:.1f} draws per copy), "
                           "{:.2f} Mpixels, {} reads{};",
                           address, c.width, c.height, c.copies, c.with_draws,
                           c.copies ? double(c.draws) / double(c.copies) : 0.0,
                           double(c.pixels) / 1e6, reads,
                           c.copies && !reads ? " *** NOBODY READS IT ***" : "");
    }
    copies_per_target_.clear();
    MASSEFFECT_REPORT_RING("[native] targets: faces resolved since the previous report:{}", list);
    ReportOverlapsEDRAM();
    ReportWaitsGpu();
    if (swaps_ || restores_) {
      MASSEFFECT_REPORT_RING("[native] targets: resolves without copy: {} swaps ({} without clear) and {} "
                  "restores since startup -> {}",
                  swaps_, swaps_no_clear_, restores_,
                  restores_ == 0 ? "not a single restore: the saving is clean"
                                       : "*** there are restores: the saving is NOT clean ***");
      if (restores_for_resolver_ || resolver_no_source_ || resolver_old_content_) {
        MASSEFFECT_REPORT_RING("[native] targets: resolve with valid content: {} times the content was brought back "
                             "before resolving (the resolve used to read the previous frame's image: the "
                             "menu flicker); {} without source; {} read as before (setting off)",
                             restores_for_resolver_, resolver_no_source_, resolver_old_content_);
      }
      const double frames = double(presented_ - presented_report_copies_);
      const double perFot = frames > 0.0 ? 1.0 / frames : 0.0;
      const double mp_rest = double(restored_pixels_ - restored_previous_pixels_) / 1e6;
      const double mp_saving =
          double(pixels_restore_saved_ - pixels_restore_saved_previous_) / 1e6;
      MASSEFFECT_REPORT_RING("[native] targets: restores per frame: {:.2f} Mpixels copied ({:.2f} ms "
                  "real) and {:.2f} Mpixels saved ({:.2f} ms); since startup: {} clipped "
                  "to the useful area",
                  mp_rest * perFot, mp_rest * perFot * 0.78, mp_saving * perFot,
                  mp_saving * perFot * 0.78, clipped_restores_);
      restored_previous_pixels_ = restored_pixels_;
      pixels_restore_saved_previous_ = pixels_restore_saved_;
    }
    if (cleared_skipped_ || cleared_skipped_depth_) {
      const double frames = double(presented_ - presented_report_copies_);
      const double perFot = frames > 0.0 ? 1.0 / frames : 0.0;
      const double mp = double(cleared_skipped_pixels_ - cleared_skipped_previous_pixels_) / 1e6;
      MASSEFFECT_REPORT_RING("[native] targets: clears skipped: {} color and {} depth since startup; "
                  "{:.2f} Mpixels per frame not cleared ({:.2f} ms real)",
                  cleared_skipped_, cleared_skipped_depth_, mp * perFot,
                  mp * perFot * 0.075);
      cleared_skipped_previous_pixels_ = cleared_skipped_pixels_;
    }
    if (cleared_useless_) {
      const double frames = double(presented_ - presented_report_copies_);
      const double perFot = frames > 0.0 ? 1.0 / frames : 0.0;
      const double mp = double(cleared_useless_pixels_ - cleared_useless_previous_pixels_) / 1e6;
      MASSEFFECT_REPORT_RING("[native] targets: clears that served no purpose (the target changed content without "
                  "anything being drawn): {} since startup; {:.2f} Mpixels per frame "
                  "({:.2f} ms real)",
                  cleared_useless_, mp * perFot, mp * perFot * 0.075);
      cleared_useless_previous_pixels_ = cleared_useless_pixels_;
    }
    if (postponed_front_ || front_late_reads_) {
      const double frames = double(presented_ - presented_report_copies_);
      const double perFot = frames > 0.0 ? 1.0 / frames : 0.0;
      const double mp = double(front_saved_pixels_ - front_saved_previous_pixels_) / 1e6;
      MASSEFFECT_REPORT_RING("[native] targets: lazy front (deferred): {} copies to front buffers postponed since startup; "
                           "Swaps painted from the target {} and from a retained image {}; {} clears on a "
                           "spare image ({} without a spare); recorded: {} when sampled, {} before writing the "
                           "target again or another resolve, {} in the Swap (FXAA, no ramp or another output); {} dropped "
                           "without copying (another resolve covers them entirely): {:.2f} Mpixels per frame not copied (~{:.2f} "
                           "ms real); {} spare images; late reads {}{}",
                           postponed_front_, painted_front_target_, painted_retained_front_,
                           front_rotations_, front_no_replenished_, copied_front_read_,
                           copied_front_write_, copied_front_swap_, replaced_front_, mp * perFot,
                           mp * perFot * 0.60, fronts_images_.size(), front_late_reads_,
                           off_front_ ? " *** TURNED OFF BY THE GUARD ***" : " (0 = the image is the same)");
      front_saved_previous_pixels_ = front_saved_pixels_;
    }
    presented_report_copies_ = presented_;
    if (no_swap_[0] || no_swap_[1] || no_swap_[2]) {
      MASSEFFECT_REPORT_RING("[native] targets: depth copies without swap since the previous report: {} because the "
                  "command does not clear the target, {} because it is not resolved whole, {} because it was not possible",
                  no_swap_[0], no_swap_[1], no_swap_[2]);
      no_swap_ = {};
    }
  }

  void ResolvedRead(const RegistersCopy& reg, const Resolved& resolved, int32_t x0, int32_t y0,
                    uint32_t dx, uint32_t dy, uint32_t width, uint32_t height) {
    const int32_t max = REXCVAR_GET(masseffect_native_resolved_read_texels);
    if (max <= 0 || uint64_t(width) * height > uint64_t(max) ||
        resolved.image.format != kColorFormat) {
      return;
    }
    const uint64_t target_key =
        (uint64_t(reg.rb_copy_dest_base) << 28) ^ (uint64_t(width) << 14) ^ uint64_t(height);
    TargetRead& target = reads_per_target_[target_key];
    target.base = reg.rb_copy_dest_base;
    target.width = width;
    target.height = height;
    const uint64_t each = uint64_t(std::max(REXCVAR_GET(masseffect_native_reads_each), 1));
    if (target.copies++ % each != 0) {
      ++target.skipped;
      return;
    }
    const VkDeviceSize bytes = VkDeviceSize(width) * height * 4;
    const uint64_t key = (uint64_t(reg.rb_copy_dest_base) << 32) ^ (uint64_t(uint32_t(x0)) << 16) ^
                           uint64_t(uint32_t(y0));
    Read* pointer = &reads_[key ^ (uint64_t(slot_) << 63)];
    if (pointer->bytes < bytes && pointer->buffer != VK_NULL_HANDLE) {
      SendWork(true);
      ++waits_gpu_reason_[5]; WaitGpu();
      DestroyRead(*pointer);
      if (!Record()) {
        return;
      }
      pointer = &reads_[key ^ (uint64_t(slot_) << 63)];
      if (pointer->bytes < bytes && pointer->buffer != VK_NULL_HANDLE) {
        DestroyRead(*pointer);
      }
    }
    Read& read = *pointer;
    if (read.bytes < bytes) {
      uint32_t type = 0;
      if (!rex::ui::vulkan::util::CreateDedicatedAllocationBuffer(
              vulkan_device_, bytes, VK_BUFFER_USAGE_TRANSFER_DST_BIT,
              rex::ui::vulkan::util::MemoryPurpose::kReadback, read.buffer, read.memory, &type)) {
        read = Read{};
        Reject(16, "could not create a read-back buffer for a resolved texture");
        return;
      }
      void* mapped = nullptr;
      if (dfn_.vkMapMemory(device_, read.memory, 0, VK_WHOLE_SIZE, 0, &mapped) != VK_SUCCESS) {
        DestroyRead(read);
        Reject(16, "could not create a read-back buffer for a resolved texture");
        return;
      }
      read.data = static_cast<uint8_t*>(mapped);
      read.bytes = bytes;
      read.coherent = (vulkan_device_->memory_types().host_coherent >> type) & 0x1;
    }
    VkBufferImageCopy copy{};
    copy.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    copy.imageOffset = {int32_t(dx), int32_t(dy), 0};
    copy.imageExtent = {width, height, 1};
    dfn_.vkCmdCopyImageToBuffer(commands_work_, resolved.image.image, VK_IMAGE_LAYOUT_GENERAL,
                                read.buffer, 1, &copy);
    pending_reads_.push_back({&read, reg.rb_copy_dest_base, x0, y0, width, height,
                                    reg.rb_copy_dest_pitch & 0x3FFF,
                                    (reg.rb_copy_dest_pitch >> 16) & 0x3FFF, reg.rb_copy_dest_info});
    if (done_reads_++ == 0) {
      REXLOG_INFO("[native] targets: read-back of resolved textures of up to {} texels (the "
                  "first: {:08X}, {}x{})",
                  max, reg.rb_copy_dest_base, width, height);
    }
  }

  void WriteReads(std::vector<PendingRead>& reads) {
    const auto before_reads = std::chrono::steady_clock::now();
    if (before_reads - report_reads_ >= std::chrono::seconds(10)) {
      std::string list;
      for (auto it = reads_per_target_.begin(); it != reads_per_target_.end();) {
        TargetRead& d = it->second;
        if (!d.copies) {
          it = reads_per_target_.erase(it);
          continue;
        }
        list += fmt::format(" {:08X} {}x{} {}/{};", d.base, d.width, d.height, d.copies - d.skipped,
                             d.copies);
        d.copies = 0;
        d.skipped = 0;
        ++it;
      }
      if (!list.empty()) {
        MASSEFFECT_REPORT_RING("[native] targets: read-backs per target (done/copies):{}", list);
      }
      report_reads_ = before_reads;
    }
    for (const PendingRead& p : reads) {
      const Read& read = *p.read;
      if (!read.data) {
        continue;
      }
      if (!read.coherent) {
        VkMappedMemoryRange range{};
        range.sType = VK_STRUCTURE_TYPE_MAPPED_MEMORY_RANGE;
        range.memory = read.memory;
        range.size = VK_WHOLE_SIZE;
        dfn_.vkInvalidateMappedMemoryRanges(device_, 1, &range);
      }
      const bool swap = (p.info >> 24) & 0x1;
      const uint32_t order_copy = p.info & 0x7;
      const auto order =
          order_copy <= 3 ? static_cast<xenos::Endian>(order_copy) : xenos::Endian::k8in32;
      const uint32_t permutation =
          xenos::GpuSwap(swap ? uint32_t(0x03000102) : uint32_t(0x03020100), order);
      const uint8_t b0 = uint8_t(permutation), b1 = uint8_t(permutation >> 8),
                    b2 = uint8_t(permutation >> 16), b3 = uint8_t(permutation >> 24);
      uint8_t* const physical = memory_->TranslatePhysical(0);
      const uint64_t base = uint64_t(p.base & 0x1FFFFFFF);
      const auto& table = TableTile2DTexel4();
      const uint64_t tiles_per_row = ((p.pitch + 31) & ~uint32_t(31)) >> 5;
      for (uint32_t j = 0; j < p.height; ++j) {
        const uint32_t ty = uint32_t(p.y0) + j;
        if (p.target_height && ty >= p.target_height) {
          break;
        }
        const uint64_t row = base + ((uint64_t(ty >> 5) * tiles_per_row) << 12);
        const uint16_t* const local = table.data() + size_t(ty & 31) * 32;
        const uint8_t* s = read.data + size_t(j) * p.width * 4;
        for (uint32_t i = 0; i < p.width; ++i, s += 4) {
          const uint32_t tx = uint32_t(p.x0) + i;
          if (tx >= p.pitch) {
            break;
          }
          const uint64_t address = row + (uint64_t(tx >> 5) << 12) + local[tx & 31];
          if (address + 4 > 0x20000000) {
            continue;
          }
          const uint8_t t0 = s[b0], t1 = s[b1], t2 = s[b2], t3 = s[b3];
          uint8_t* const d = physical + address;
          d[0] = t0;
          d[1] = t1;
          d[2] = t2;
          d[3] = t3;
        }
      }
    }
    reads.clear();
  }

  void DestroyRead(Read& read) {
    if (read.memory != VK_NULL_HANDLE) {
      if (read.data) {
        dfn_.vkUnmapMemory(device_, read.memory);
      }
      dfn_.vkFreeMemory(device_, read.memory, nullptr);
    }
    if (read.buffer != VK_NULL_HANDLE) {
      dfn_.vkDestroyBuffer(device_, read.buffer, nullptr);
    }
    read = Read{};
  }

  bool PaintOutput(VulkanPresenter::VulkanGuestOutputRefreshContext& context, Image& source,
                    uint32_t width, uint32_t height, bool from_target = false) {
    const uint32_t s = output_no_wait_ ? (output_current_ + 1) % kSlotsOutput : 0;
    if (pending_outputs_[s]) {
      const auto before_wait = std::chrono::steady_clock::now();
      dfn_.vkWaitForFences(device_, 1, &fences_output_[s], VK_TRUE, UINT64_MAX);
      ns_wait_output_ += Ns(before_wait, std::chrono::steady_clock::now());
      dfn_.vkResetFences(device_, 1, &fences_output_[s]);
      pending_outputs_[s] = false;
    }
    output_current_ = s;
    if (ramp_gamma_ && ramps_output_[s].version != version_ramp_) {
      RampOutput& ramp = ramps_output_[s];
      std::memcpy(ramp.data, ramp_values_.data(), sizeof(ramp_values_));
      rex::ui::vulkan::util::FlushMappedMemoryRange(vulkan_device_, ramp.memory, ramp.type);
      ramp.version = version_ramp_;
    }
    VkFramebuffer framebuffer = VK_NULL_HANDLE;
    for (const auto& f : framebuffers_) {
      if (f.framebuffer != VK_NULL_HANDLE && f.version == context.image_version()) {
        framebuffer = f.framebuffer;
      }
    }
    if (framebuffer == VK_NULL_HANDLE) {
      auto& f = framebuffers_[next_framebuffer_];
      next_framebuffer_ = (next_framebuffer_ + 1) % framebuffers_.size();
      if (f.framebuffer != VK_NULL_HANDLE) {
        WaitOutputs();
        dfn_.vkDestroyFramebuffer(device_, f.framebuffer, nullptr);
        f.framebuffer = VK_NULL_HANDLE;
      }
      VkImageView view = context.image_view();
      VkFramebufferCreateInfo info{};
      info.sType = VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO;
      info.renderPass = render_pass_output_;
      info.attachmentCount = 1;
      info.pAttachments = &view;
      info.width = width;
      info.height = height;
      info.layers = 1;
      if (dfn_.vkCreateFramebuffer(device_, &info, nullptr, &f.framebuffer) != VK_SUCCESS) {
        f.framebuffer = VK_NULL_HANDLE;
        return false;
      }
      f.version = context.image_version();
      framebuffer = f.framebuffer;
    }

    VkDescriptorImageInfo info_image{};
    info_image.imageView = source.view;
    info_image.imageLayout = VK_IMAGE_LAYOUT_GENERAL;
    VkWriteDescriptorSet write{};
    write.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
    write.dstSet = descriptors_output_[s];
    write.dstBinding = 0;
    write.descriptorCount = 1;
    write.descriptorType = VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE;
    write.pImageInfo = &info_image;
    dfn_.vkUpdateDescriptorSets(device_, 1, &write, 0, nullptr);

    dfn_.vkResetCommandPool(device_, pools_output_[s], 0);
    VkCommandBufferBeginInfo start{};
    start.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
    start.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    if (dfn_.vkBeginCommandBuffer(commands_output_[s], &start) != VK_SUCCESS) {
      return false;
    }
    VkRenderPassBeginInfo pass{};
    pass.sType = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO;
    pass.renderPass = render_pass_output_;
    pass.framebuffer = framebuffer;
    pass.renderArea.extent = {width, height};
    if (from_target) {
      VkMemoryBarrier barrier{};
      barrier.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER;
      barrier.srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT | VK_ACCESS_TRANSFER_WRITE_BIT;
      barrier.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
      dfn_.vkCmdPipelineBarrier(commands_output_[s],
                                VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT | VK_PIPELINE_STAGE_TRANSFER_BIT,
                                VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, 0, 1, &barrier, 0, nullptr, 0, nullptr);
    }
    dfn_.vkCmdBeginRenderPass(commands_output_[s], &pass, VK_SUBPASS_CONTENTS_INLINE);
    const VkViewport viewport{0.0f, 0.0f, float(width), float(height), 0.0f, 1.0f};
    dfn_.vkCmdSetViewport(commands_output_[s], 0, 1, &viewport);
    const VkRect2D scissor{{0, 0}, {width, height}};
    dfn_.vkCmdSetScissor(commands_output_[s], 0, 1, &scissor);
    VkPipeline pipeline = pipeline_;
    if (ramp_gamma_) {
      const bool exact = from_target || (width == source.width && height == source.height);
      pipeline = PipelineRamp(exact ? 1 : 0);
      if (pipeline == VK_NULL_HANDLE) {
        pipeline = pipelines_ramp_[exact ? 1 : 0];
      }
      if (!exact && !warned_bilinear_ramp_) {
        warned_bilinear_ramp_ = true;
        REXLOG_INFO("[native] targets: {}x{} output from a {}x{} source: ramp with bilinear sampling", width,
                    height, source.width, source.height);
      }
    }
    dfn_.vkCmdBindPipeline(commands_output_[s], VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline);
    dfn_.vkCmdBindDescriptorSets(commands_output_[s], VK_PIPELINE_BIND_POINT_GRAPHICS,
                                 layout_pipeline_, 0, 1, &descriptors_output_[s], 0, nullptr);
    const float rectangle[4] = {-1.0f, -1.0f, 2.0f, 2.0f};
    dfn_.vkCmdPushConstants(commands_output_[s], layout_pipeline_, VK_SHADER_STAGE_VERTEX_BIT, 0,
                            sizeof(rectangle), rectangle);
    struct {
      int32_t displacement[2];
      float inverse[2];
    } bilinear = {{0, 0}, {1.0f / float(width), 1.0f / float(height)}};
    dfn_.vkCmdPushConstants(commands_output_[s], layout_pipeline_, VK_SHADER_STAGE_FRAGMENT_BIT, 16,
                            sizeof(bilinear), &bilinear);
    dfn_.vkCmdDraw(commands_output_[s], 4, 1, 0, 0);
    dfn_.vkCmdEndRenderPass(commands_output_[s]);
    if (from_target) {
      dfn_.vkCmdPipelineBarrier(commands_output_[s], VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,
                                VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT | VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0,
                                nullptr, 0, nullptr, 0, nullptr);
    }
    if (dfn_.vkEndCommandBuffer(commands_output_[s]) != VK_SUCCESS) {
      return false;
    }
    VkSubmitInfo send{};
    send.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
    send.commandBufferCount = 1;
    send.pCommandBuffers = &commands_output_[s];
    {
      const auto queue = vulkan_device_->AcquireQueue(family_, 0);
      if (dfn_.vkQueueSubmit(queue.queue(), 1, &send, fences_output_[s]) != VK_SUCCESS) {
        return false;
      }
    }
    pending_outputs_[s] = true;
    context.SetIs8bpc(true);
    return true;
  }

  struct Framebuffer {
    uint64_t version = UINT64_MAX;
    VkFramebuffer framebuffer = VK_NULL_HANDLE;
  };

  const VulkanDevice* vulkan_device_;
  const VulkanDevice::Functions& dfn_;
  VkDevice device_;
  rex::memory::Memory* memory_;
  uint32_t family_;

  std::array<VkCommandPool, kSlotsOutput> pools_output_{};
  FnCopyImage copy_image_ = nullptr;
  uint32_t reductions_ = 0;
  VkCommandBuffer commands_work_ = VK_NULL_HANDLE;
  VkCommandBuffer commands_upload_ = VK_NULL_HANDLE;
  std::array<SlotWork, 4> slots_{};
  uint32_t used_slots_ = 3;
  uint32_t slot_ = 1;
  uint64_t sends_ = 0;
  std::array<VkCommandBuffer, kSlotsOutput> commands_output_{};
  std::array<VkFence, kSlotsOutput> fences_output_{};
  bool recording_ = false;
  std::array<bool, kSlotsOutput> pending_outputs_{};
  uint32_t output_current_ = 0;
  bool output_no_wait_ = false;
  bool precise_marks_ = false;
  bool marks_categories_ = true;
  bool invalidate_each_copy_ = false;
  bool recording_upload_ = false;
  uint64_t generation_commands_ = 0;
  FnClearDepth clear_depth_ = nullptr;
  using FnWriteMark = void(VKAPI_PTR*)(VkCommandBuffer, VkPipelineStageFlags, VkQueryPool,
                                          uint32_t);
  using FnReadQueries = VkResult(VKAPI_PTR*)(VkDevice, VkQueryPool, uint32_t, uint32_t, size_t,
                                              void*, VkDeviceSize, VkQueryResultFlags);
  FnWriteMark write_mark_ = nullptr;
  FnReadQueries read_queries_ = nullptr;
  VkQueryPool queries_ = VK_NULL_HANDLE;
  VkQueryPool stats_ = VK_NULL_HANDLE;
  std::array<uint64_t, kGpuCategories> fragments_category_{};
  std::array<uint64_t, kGpuCategories> vertices_category_{};
  std::array<uint64_t, kGpuCategories> primitives_category_{};
  uint64_t stats_no_site_ = 0;
  VkQueryPool stats_draw_ = VK_NULL_HANDLE;
  VkQueryPool marks_draw_ = VK_NULL_HANDLE;
  struct CostShader {
    uint64_t ns = 0, fragments = 0, draws = 0, vertices = 0, primitives = 0;
    uint32_t vs = 0, draw_more_expensive_ns = 0;
  };
  std::unordered_map<uint32_t, CostShader> cost_per_shader_;
  uint64_t cost_frames_ = 0;
  uint64_t stats_draw_no_site_ = 0;
  std::array<uint64_t, 3> no_swap_{};
  uint32_t warnings_no_swap_ = 0;
  bool window_diagnostic_ = false;
  bool read_window_ = false;
  std::chrono::steady_clock::time_point last_window_ = std::chrono::steady_clock::now();
  double period_mark_ns_ = 0.0;
  uint64_t gpu_ns_ = 0;
  std::array<uint64_t, kGpuCategories> gpu_categories_ns_{};
  std::array<uint64_t, kGpuCategories> gpu_ab_ns_[2]{};
  uint64_t mark_previous_end_ = 0;
  uint64_t ns_wait_output_ = 0;
  static uint64_t Ns(std::chrono::steady_clock::time_point from, std::chrono::steady_clock::time_point until) {
    return until > from ? uint64_t(std::chrono::duration_cast<std::chrono::nanoseconds>(until - from).count()) : 0;
  }
  std::chrono::steady_clock::time_point last_swap_{};
  FnBlit blit_ = nullptr;
  static constexpr uint32_t kSideShadows = 1600;
  bool scalable_depth_ = false;
  uint32_t scale_shadows_ = 0;
  std::unordered_map<uint64_t, Read> reads_;
  std::unordered_map<uint64_t, TargetRead> reads_per_target_;
  std::chrono::steady_clock::time_point report_reads_{};
  std::vector<PendingRead> pending_reads_;
  uint64_t done_reads_ = 0;
  uint64_t drawn_last_copy_ = 0;
  std::unordered_map<uint32_t, CopyTarget> copies_per_target_;
  std::chrono::steady_clock::time_point report_copies_{};
  VkFormat format_depth_ = VK_FORMAT_UNDEFINED;
  std::unique_ptr<DrawsVulkan> draws_;

  std::unordered_map<uint64_t, Image> targets_;
  std::unordered_map<uint64_t, Image*> targets_color_active_;
  std::array<OwnerTileEDRAM, xenos::kEdramTileCount> owners_tiles_edram_{};
  std::array<OwnerTileEDRAM, xenos::kEdramTileCount> owners_tiles_edram4_{};
  std::unordered_map<VkImage, ViewsDepthEDRAM> views_depth_edram_;
  std::unordered_map<uint64_t, PassImportDepthEDRAM> passes_import_depth_edram_;
  std::unordered_map<VkImage, VkFramebuffer> framebuffers_import_depth_edram_;
  std::unordered_map<uint64_t, PassConversionColorFrag> passes_conv_color_frag_;
  std::map<std::pair<VkImage, uint32_t>, VkFramebuffer> framebuffers_conv_color_frag_;
  std::unordered_map<VkImage, VkImageView> views_raw64_rt_edram_;
  VkShaderModule fs_conv_r64_frag_ = VK_NULL_HANDLE;
  VkShaderModule fs_resolve_copy_ = VK_NULL_HANDLE;
  bool resolve_draw_on_ = false;
  bool resolve_draw_read_ = false;
  uint64_t resolve_draws_ = 0, resolve_draws_declined_ = 0, resolve_draws_report_ = 0, resolve_draws_declined_report_ = 0;
  VkDescriptorSetLayout layout_conv_color_frag_ = VK_NULL_HANDLE;
  VkPipelineLayout layout_pipeline_conv_color_frag_ = VK_NULL_HANDLE;
  VkShaderModule vs_conv_color_frag_ = VK_NULL_HANDLE;
  VkShaderModule fs_conv_color_frag_ = VK_NULL_HANDLE;
  bool conv_color_frag_failed_ = false;
  uint64_t conv_color_frag_uses_ = 0;
  std::array<uint64_t, 16> conv_color_frag_reasons_{};
  uint64_t conv_color_frag_rejections_ = 0, conv_color_frag_uses_report_ = 0, conv_color_frag_rejections_report_ = 0;
  std::array<Image*, 5> edram4_draw_images_{};
  std::array<bool, 5> edram4_draw_writes_{};
  me::native::EdramBoundPlan edram4_draw_plan_{};
  VkRect2D edram4_draw_area_{};
  uint64_t edram4_exports_ = 0;
  uint64_t edram4_imports_ = 0;
  uint64_t edram4_stencil_preserves_ = 0;
  uint64_t edram4_capacity_rollovers_ = 0, edram4_capacity_rollover_failures_ = 0;
  std::unordered_map<std::string, uint32_t> edram4_rejections_per_class_;
  bool edram4_log_cap_ = false;
  bool edram4_operation_failed_ = false;
  bool import_depth_edram_failed_ = false, edram4_float_import_warned_ = false;
  std::unordered_set<uint64_t> overlaps_edram_recorded_;
  std::unordered_set<uint64_t> conversions_edram_recorded_;
  std::unordered_map<uint32_t, Resolved> resolved_;
  uint64_t revision_resolved_ = 0;
  std::deque<ResolvedClip> resolved_clips_;
  VkDeviceSize clips_bytes_ = 0;
  uint64_t clips_allocations_ = 0, clips_copies_ = 0, clips_cache_hits_ = 0;
  uint64_t clips_failures_ = 0;
  std::chrono::steady_clock::time_point clips_report_{};
  std::vector<ResolvedSleeping> resolved_sleeping_;
  VkDeviceSize resolved_sleeping_bytes_ = 0;
  uint64_t order_completed_work_ = 0;
  bool resolved_pool_device_error_ = false;
  bool resolved_pool_startup_eligible_ = false;
  uint64_t resolved_pool_hits_ = 0, resolved_pool_retirements_ = 0;
  uint64_t resolved_pool_evictions_ = 0, resolved_pool_waits_ = 0;
  uint64_t resolved_pool_allocations_ = 0, resolved_pool_ineligible_ = 0, resolved_pool_busy_ = 0;
  std::chrono::steady_clock::time_point resolved_pool_report_{};
  std::unordered_set<uint64_t> partial_recorded_;
  std::unordered_set<uint64_t> partial_refused_;
  uint64_t retired_resolved_count_ = 0, retired_resolved_bytes_ = 0, report_resolved_next_ = 600;
  uint64_t oldest_read_resolved_ = 0, fetches_after_retirement_ = 0;
  uint32_t oldest_read_address_ = 0, retired_resolved_logged_ = 0, fetches_after_retirement_logged_ = 0;
  uint32_t one_shot_logged_ = 0;
  std::unordered_map<uint32_t, uint64_t> retired_resolved_;
  std::atomic<bool> retire_resolved_urgently_{false};
  VkRect2D area_edram_{};
  uint32_t msaa_edram_actual_ = 0;
  bool depth_raster_grid_eligible_ = false;
  static constexpr uint32_t kDiagRegsColorInfo[4] = {0x2001, 0x2003, 0x2004, 0x2005};
  std::unordered_map<uint64_t, Image> depths_;

  VkSampler sampler_ = VK_NULL_HANDLE;
  VkDescriptorSetLayout layout_conversion_edram_ = VK_NULL_HANDLE;
  VkDescriptorSetLayout layout_conversion_depth_edram_ = VK_NULL_HANDLE;
  VkPipelineLayout layout_pipeline_conversion_depth_edram_ = VK_NULL_HANDLE;
  VkSampler sampler_depth_edram_ = VK_NULL_HANDLE;
  std::array<VkShaderModule, 4> shaders_conversion_depth_edram_{};
  std::array<VkPipeline, 4> pipelines_conversion_depth_edram_{};
  VkDescriptorSetLayout layout_import_depth_edram_ = VK_NULL_HANDLE;
  VkPipelineLayout layout_pipeline_import_depth_edram_ = VK_NULL_HANDLE;
  VkShaderModule vs_import_depth_edram_ = VK_NULL_HANDLE, fs_import_depth_edram_ = VK_NULL_HANDLE;
  VkShaderModule fs_depth_to_depth_edram_ = VK_NULL_HANDLE;
  VkShaderModule fs_depth_to_stencil_edram_ = VK_NULL_HANDLE, fs_color_to_stencil_edram_ = VK_NULL_HANDLE;
  VkShaderModule fs_stencil_msaa2_edram_ = VK_NULL_HANDLE, fs_stencil_msaa2_to_1x_edram_ = VK_NULL_HANDLE;
  VkShaderModule fs_depth_to_depth_msaa2_edram_ = VK_NULL_HANDLE;
  VkShaderModule fs_depth_msaa2_to_depth_1x_edram_ = VK_NULL_HANDLE;
  VkShaderModule shader_resolve_depth_msaa2_edram_ = VK_NULL_HANDLE;
  VkPipeline pipeline_resolve_depth_msaa2_edram_ = VK_NULL_HANDLE;
  VkShaderModule fs_raw64_to_depth_edram_ = VK_NULL_HANDLE;
  bool raw64_edram_supported_ = false;
  std::unordered_map<VkImage, VkImageView> views_raw64_edram_;
  VkPipelineLayout layout_pipeline_conversion_edram_ = VK_NULL_HANDLE;
  std::array<VkShaderModule, 9> shaders_conversion_edram_{};
  std::array<VkPipeline, 9> pipelines_conversion_edram_{};
  VkDescriptorSetLayout layout_descriptors_ = VK_NULL_HANDLE;
  VkPipelineLayout layout_pipeline_ = VK_NULL_HANDLE;
  VkDescriptorPool pool_descriptors_ = VK_NULL_HANDLE;
  std::array<VkDescriptorSet, kSlotsOutput> descriptors_output_{};
  VkShaderModule vs_ = VK_NULL_HANDLE;
  VkShaderModule fs_ = VK_NULL_HANDLE;
  VkRenderPass render_pass_output_ = VK_NULL_HANDLE;
  VkPipeline pipeline_ = VK_NULL_HANDLE;
  struct RampOutput {
    VkBuffer buffer = VK_NULL_HANDLE;
    VkDeviceMemory memory = VK_NULL_HANDLE;
    uint8_t* data = nullptr;
    uint32_t type = 0;
    uint64_t version = UINT64_MAX;
  };
  bool ramp_gamma_ = false;
  std::array<RampOutput, kSlotsOutput> ramps_output_{};
  VkShaderModule fs_ramp_ = VK_NULL_HANDLE;
  std::array<VkPipeline, 2> pipelines_ramp_{};
  std::array<bool, 2> pipelines_failed_ramp_{};
  bool warned_bilinear_ramp_ = false;
  std::array<std::array<uint16_t, 3>, 256> ramp_game_ = [] {
    std::array<std::array<uint16_t, 3>, 256> t{};
    for (uint32_t i = 0; i < 256; ++i) {
      t[i].fill(uint16_t(i * 0x3FF / 0xFF));
    }
    return t;
  }();
  static constexpr size_t kFloatRamp = 256 * 4 + 8;
  std::array<float, kFloatRamp> ramp_values_{};
  uint64_t version_ramp_ = 0;
  std::array<Framebuffer, VulkanPresenter::kMaxActiveGuestOutputImageVersions> framebuffers_{};
  size_t next_framebuffer_ = 0;

  uint64_t swaps_ = 0;
  uint64_t restores_ = 0;
  uint64_t restores_for_resolver_ = 0;
  uint64_t resolver_no_source_ = 0;
  uint64_t resolver_old_content_ = 0;
  uint64_t swaps_no_clear_ = 0;
  std::unordered_map<const Image*, TargetState> target_state_;
  uint64_t cleared_skipped_ = 0;
  uint64_t cleared_skipped_depth_ = 0;
  uint64_t cleared_skipped_pixels_ = 0;
  uint64_t cleared_useless_ = 0;
  uint64_t cleared_useless_pixels_ = 0;
  uint64_t clipped_restores_ = 0;
  uint64_t restored_pixels_ = 0;
  uint64_t pixels_restore_saved_ = 0;
  std::unordered_map<uint32_t, PendingFront> pending_fronts_;
  std::vector<ImageFront> fronts_images_;
  std::unordered_map<uint32_t, uint64_t> presented_fronts_;
  std::unordered_map<uint32_t, uint64_t> read_fronts_;
  std::unordered_set<uint32_t> expired_fronts_;
  bool off_front_ = false;
  uint64_t postponed_front_ = 0;
  uint64_t painted_front_target_ = 0;
  uint64_t painted_retained_front_ = 0;
  uint64_t front_rotations_ = 0;
  uint64_t front_no_replenished_ = 0;
  uint64_t copied_front_read_ = 0;
  uint64_t copied_front_write_ = 0;
  uint64_t copied_front_swap_ = 0;
  uint64_t replaced_front_ = 0;
  uint64_t front_late_reads_ = 0;
  uint64_t front_saved_pixels_ = 0;
  uint64_t front_saved_previous_pixels_ = 0;
  static constexpr uint64_t kFrontFrames = 8;
  static constexpr size_t kFrontImagesMax = 3;
  uint64_t restored_previous_pixels_ = 0;
  uint64_t pixels_restore_saved_previous_ = 0;
  uint64_t cleared_skipped_previous_pixels_ = 0;
  uint64_t cleared_useless_previous_pixels_ = 0;
  uint64_t presented_report_copies_ = 0;
  uint64_t hitch_copies_ = 0, cleared_hitch_ = 0, hitch_resolves_ = 0;
  uint64_t hitch_restores_ = 0, hitch_waits_ = 0;
  uint64_t hitch_ns_waits_gpu_ = 0, hitch_ns_wait_output_ = 0;
  uint64_t hitch_bytes_fingerprint_ = 0, hitch_postponed_fingerprints_ = 0;
  uint64_t hitch_ns_textures_ = 0;
  uint64_t hitch_textures_uploads_ = 0, hitch_bytes_uploaded_ = 0, hitch_created_textures_ = 0;
  uint64_t hitch_ns_raw_fingerprint_ = 0, hitch_ns_data_fingerprint_ = 0;
  uint64_t hitch_ns_waiting_copies_ = 0, hitch_waits_copies_ = 0;
  uint64_t hitch_ns_helping_copies_ = 0, hitch_helped_copies_ = 0;
  uint64_t hitch_ns_create_textures_ = 0, hitch_bound_textures_thread_ = 0;
  uint64_t hitch_ns_waiting_bindings_ = 0;
  uint64_t hitch_gpu_ns_ = 0;
  uint64_t hitch_ns_record_ = 0;
  uint32_t warnings_hitch_ = 0;
  uint64_t copies_ = 0;
  uint64_t converted_copies_ = 0;
  std::unordered_set<uint64_t> recorded_conversions_;
  uint64_t cleared_in_failed_pass_ = 0;
  uint64_t cleared_ = 0;
  uint64_t presented_ = 0;
  uint32_t changes_resolved_recorded_format_ = 0;
  uint64_t rejections_ = 0;
  std::unordered_set<uint32_t> warned_;
};

}

std::unique_ptr<TargetsNative> TargetsNative::Create(const VulkanDevice* vulkan_device,
                                                        rex::memory::Memory* memory) {
  if (!vulkan_device || !memory) {
    return nullptr;
  }
  auto targets = std::make_unique<TargetsVulkan>(vulkan_device, memory);
  if (!targets->Initialize()) {
    REXLOG_ERROR("[native] targets: could not prepare the target presentation");
    return nullptr;
  }
  return targets;
}

}
