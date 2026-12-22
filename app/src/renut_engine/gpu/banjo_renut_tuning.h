#pragma once

#include <atomic>

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <string>

#include <xxhash.h>

namespace plume {
struct RenderDevice;
struct RenderPipeline;
}

extern "C" const bool g_banjo_store_cards;
extern "C" const bool g_banjo_card_groups;

namespace banjo::renut_gpu {

struct Latched {
  bool ready = false;
  bool counts = true;
  bool bool_spec = false;
  bool tess_grid = false;
  bool depth_only = false;
  bool output_trim = false;
  bool depth_words_view = false;
  bool tess_spec = false;
  bool fetch_spec = false;
  bool alpha_spec = false;
  bool draw_resolves = false;
  bool resolve_skip = false;
  bool depth_words_lazy = false;
  bool depth_handover = false;
  bool depth24 = false;
  bool push_constants = false;
  bool kick_submit = false;
  bool late_input = false;
  bool ring_cleaner = false;
  bool push_constants_verify = false;
  bool diag_gpu_shaders = false;
  bool diag_trim_poison = false;
  bool half_pixel_offset = false;
  bool point_minmax_radius = false;
  bool depth_words_stencil = false;
  bool alpha_to_mask_test = false;
  bool blend_skip = false;
  bool exact_streams = false;
  bool keep_gpu_written = false;
  bool poison_slots = false;
  bool shared_dedupe = false;
  bool queue_notify_idle = false;
  bool neon_swap = false;
  bool capture_pool = false;
  bool push_point_only = false;
  bool pipeline_memo = false;
  bool cpu_memos = false;
  bool store_cards = false;
  bool store_cards_verify = false;
  bool deltas_narrow = false;
  bool deltas_verify = false;
  bool neon_compare = false;
  bool capture_batches = false;
  bool small_captures = false;
  bool delta_masks = false;
  bool delta_prefetch = false;
  bool color_handover = false;
  bool expand_alias = false;
  bool resolve_keep_dest = false;
  bool occlusion_queries = false;
  bool stack_surface_headers = false;
  bool sample_grid_resolve = false;
  bool surface_size_guard = false;
  bool wipe_overwritten = false;
  bool resolve_exp_bias = false;
  bool depth_slices = false;
  bool ms_slice_resolve = false;
  bool edram_inherit = false;
  bool scanout_handover = false;
  bool depth_handover_sampled = false;
  bool depth_read_layout = false;
  bool resolve_keeps_target = false;
  bool present_no_pow = false;
  bool present_texel_load = false;
  bool gamma_upload_once = false;
  bool depth_handover_readonly = false;
  bool depth_resolve_skip_unread = false;
};
extern Latched g_latched;
extern std::atomic<bool> g_latched_ready;
#if defined(SSASR_NO_AB)
}
#include "renut_engine/gpu/ssasr_no_ab.h"
namespace banjo::renut_gpu {
#else
extern std::atomic<int> g_ab_off;
extern int g_ab_off_plain;
#endif
enum DrawSwitchId : uint8_t {
  kDsRsKeyWords,
  kDsSparseStreams,
  kDsDropUnusedDepth,
  kDsRsIdWays,
  kDsEdramInheritViewSync,
  kDsTileTwins,
  kDsSpecCensus,
  kDsCardGroups,
  kDsPageSerialGroups,
  kDsConstGroups,
  kDsKeptTargetsUnhanded,
  kDsChunkStreams,
  kDsDynamicBuffers,
  kDsMeshNext,
  kDsDiagPush,
  kDsFetchNoneKept,
  kDsSpecLinesNarrow,
  kDsHostPackets,
  kDsTexSlotsKept,
  kDsAsuraViewSync32bpp,
  kDsClearRepeat,
  kDsTextureMemo4Way,
  kDsSasrtProfileVs,
  kDsMeshObjects,
  kDsIbHeaderPrefetch,
  kDsStageSwap,
  kDsSasrtExpShadowNofill,
  kDsFetchUploadMemo,
  kDsRangeProofMemo,
  kDsMeshBindWords,
  kDsChunkWordsNeon,
  kDsChainWordFields,
  kDsGiveReadonly,
  kDsChainResume,
  kDsAllSurfaceHeaders,
  kDsIlomiloClipDisable,
  kDsClamp7e3,
  kDsAsuraShadowDirtyRectOn,
  kDsChainReuseOn,
  kDsSasrtExpNoExports,
  kDsSecondSightingOn,
  kDsChangingFirstOn,
  kDsRangeCensusOn,
  kDsDmcColorHandOverReadonlyOn,
  kDsClipPlaneKeptOn,
  kDsPersistentSharedVerifyOn,
  kDsPointFastStateOn,
  kDsPointFastDrawOn,
  kDsFetch3DKeptOn,
  kDsFetchFiltersOn,
  kDsReuseCensusOn,
  kDsQuadIndicesOn,
  kDsWholeCensusOn,
  kDsWholeNoOverlapOn,
  kDsWrittenBackoffOn,
  kDsFetchCensusOn,
  kDsFetchSameKeptOn,
  kDsAsuraSpecWrittenTargetsOn,
  kDsSpecKeepsOn,
  kDsSpecBoundOnlyOn,
  kDsTexSlotChunksOn,
  kDsFastTargetWordsOn,
  kDsSteadyCensusOn,
  kDsKeySpecKeptOn,
  kDsTerrainDiagOn,
  kDsRttStaticDiagOn,
  kDsUnleashedCensusOn,
  kDsLiteralGroupsKeptOn,
  kDsConstEmptyExitOn,
  kDsConstSkipCompareOn,
  kDsMeshTwoWayOn,
  kDsMeshReproveByObjectOn,
  kDsMeshReprovePrefetchOn,
  kDsFillFirstPassSkipOn,
  kDsStreamSourceMemoOn,
  kDsGeometryObjectsOn,
  kDsRangeSourceMemoOn,
  kDsBoundFetchEndianOn,
  kDsFetchCacheOn,
  kDsFetchFamilyOn,
  kDsTextureEpochPrefetchOn,
  kDsTextureMemo8kOn,
  kDsFetchByBaseOn,
  kDsFetchByBaseCensusOn,
  kDsFetchContainedOn,
  kDsFetchContainedFirstOn,
  kDsFetchPoolSkipContainedOn,
  kDsFetchCacheSmallOnlyOn,
  kDsTextureSlotSkipOn,
  kDsBindCensusOn,
  kDsSsasrFetchConvHiOn,
  kDsSsasrScaleSpecOn,
  kDsSsasrSizeRoundTripOn,
  kDsAsuraFixed16BiasOn,
  kDsDrawKindsCensusOn,
  kDsDepthWordsCensusOn,
  kDsBatch3First,
  kDsFdlConfig = kDsBatch3First,
  kDsFdlWholeVerify,
  kDsFdlShadowCensus,
  kDsMohWholeVerify,
  kDsWgtWholeBuffers,
  kDsFtDefaultsCopy,
  kDsFtObjectsVerify,
  kDsFtSkipVerify,
  kDsPfcLiteralsResident,
  kDsBsStreamMask,
  kDsUvfFetchLead,
  kDsUvfVerify,
  kDsSampleMask,
  kDsEdramCarry,
  kDsDepthRestore,
  kDsSmallKeeps,
  kDsSpecHeld,
  kDsStepMemo,
  kDsMemoBindGen,
  kDsFastForceAny,
  kDsSpecTable,
  kDsSpecStamp,
  kDsKeySpecByKeep,
  kDsHandOverCensus,
  kDsImmediateKeys,
  kDsMemoMatchFirst,
  kDsBatch4First,
  kDsIsDeko3D = kDsBatch4First,
  kDsRt3DepthBiasFields,
  kDsHbWholeRepeat,
  kDsHbPipelineTwoWay,
  kDsDeltasVerify,
  kDsBindingReset,
  kDsChainConstants,
  kDsCpuMemos,
  kDsPushConstantsVerify,
  kDsStoreCardsVerify,
  kDsStoreCards,
  kDsPushConstants,
  kDsDiagGpuShaders,
  kDsConstNanFlush,
  kDsDmcWideAlpha,
  kDsBatch6First,
  kDsFdlDiagAny = kDsBatch6First,
  kDsWorkload,
  kDsRrCoveredSkip,
  kDsBatch7First,
  kDsCapturePoolRt = kDsBatch7First,
  kDsCaptureBatchesRt,
  kDsBatch8First,
  kDsEdramStencilOn = kDsBatch8First,
  kDsLoopConstantsOn,
  kDsPageSerialSupers,
  kDsMemoSetSecondLines,
  kDsProfileMarkKept,
  kDsChunkFieldOne,
  kDsUserClipPlane,
  kDsClipPlaneSkip,
  kDsRound3Keeps,
  kDsCullBoth,
  kDsInertDraws,
  kDsFastPrefetchesLate,
  kDsMeshPrefetchHitLines,
  kDsTargetWritesPrefetchOff,
  kDsKeptHeadersPrefetch,
  kDsTextureMemo16k,
  kDsMeshObjects16k,
  kDsChainFieldsSkip,
  kDsRecordOpsInline,
  kDsZeroStreamOnce,
  kDsGiveBatchBig,
  kDsPgr3ViewportSkip,
  kDsPgr3RingL2,
  kDsPgr3DiagNofill,
  kDsCount,
  kDsTableOn = 191
};
struct alignas(64) DrawSwitchTable {
  uint8_t v[192];
};
static_assert(kDsCount <= kDsTableOn);
extern DrawSwitchTable g_draw_switches;
void ResetDrawSwitches();
[[gnu::always_inline]] inline bool DrawSwitchAllowed(unsigned id) {
  return g_draw_switches.v[kDsTableOn] && g_ab_off_plain != 544 &&
         (g_ab_off_plain != 546 || id < kDsAsuraShadowDirtyRectOn || id >= kDsBatch3First) &&
         (g_ab_off_plain != 547 || id < kDsBatch3First || id >= kDsBatch4First) &&
         (g_ab_off_plain != 548 || id < kDsBatch4First || id >= kDsBatch6First) &&
         (g_ab_off_plain != 555 || id < kDsBatch6First || id >= kDsBatch7First) &&
         (g_ab_off_plain != 557 || id < kDsBatch7First || id >= kDsBatch8First);
}
[[gnu::always_inline]] inline bool DrawSwitchFill(unsigned id, bool value) {
  if (DrawSwitchAllowed(id))
    g_draw_switches.v[id] = value ? 2 : 1;
  return value;
}
template <typename F>
[[gnu::always_inline]] inline bool DrawSwitchValue(unsigned id, F &&value) {
  if (const uint8_t v = g_draw_switches.v[id])
    return v == 2;
  return DrawSwitchFill(id, value());
}
#define RENUT_DRAW_SWITCH_LOCAL(id, expr)                                             \
  [] {                                                                                \
    if (const uint8_t renut_ds_ = ::banjo::renut_gpu::g_draw_switches.v[id])          \
      return renut_ds_ == 2;                                                          \
    static const bool renut_ds_v_ = (expr);                                           \
    return ::banjo::renut_gpu::DrawSwitchFill(id, renut_ds_v_);                       \
  }()
#define RENUT_DRAW_SWITCH_KNOWN(id)                                                     \
  if (const uint8_t renut_ds_ = ::banjo::renut_gpu::g_draw_switches.v[id])            \
  return renut_ds_ == 2
#define RENUT_SWITCH_HOT(NAME, ID)                                                      \
  [[gnu::cold, gnu::noinline]] bool NAME##_slow_();                                   \
  [[gnu::always_inline]] inline bool NAME() {                                         \
    if (const uint8_t renut_ds_ = ::banjo::renut_gpu::g_draw_switches.v[ID])           \
      return renut_ds_ == 2;                                                           \
    return NAME##_slow_();                                                            \
  }
RENUT_SWITCH_HOT(DrawRound3KeepsOn, kDsRound3Keeps)
[[gnu::cold, gnu::noinline]] void LatchTuning();
[[gnu::always_inline]] inline const Latched &Latch() {
  if (!g_latched.ready) [[unlikely]]
    LatchTuning();
  return g_latched;
}

std::filesystem::path NextToExecutable(const std::string &path);
std::filesystem::path NextToShaders(const std::string &path);

bool StartLongLivedThread(void (*fn)(), size_t stack_bytes, bool optional = false);

void NameHostThread(const char *name);
void OnRenderThreadStart();
void OnSubmitWorkerStart(int32_t core);
void OnCopyHelperStart(uint32_t index);
void OnPrebuildWorkerStart();
void OnBackgroundThreadStart(const char *what);
int BackgroundThreadPriority();
uint32_t PrebuildWorkers(uint32_t renut_count);
uint32_t PrebuildReleaseSeconds();
bool UploadCached();
[[gnu::always_inline]] inline bool PushPointOnly() { return Latch().push_point_only && g_ab_off_plain != 4; }
[[gnu::always_inline]] inline bool PipelineMemoOn() { return Latch().pipeline_memo; }
[[gnu::always_inline]] inline bool CpuMemosOn() {
  return DrawSwitchValue(kDsCpuMemos, [] { return Latch().cpu_memos; });
}
[[gnu::always_inline]] inline bool StoreCardsOn() {
  return DrawSwitchValue(kDsStoreCards, [] { return Latch().store_cards; });
}
[[gnu::always_inline]] inline bool StoreCardsVerifyOn() {
  return DrawSwitchValue(kDsStoreCardsVerify, [] { return Latch().store_cards_verify; });
}
extern std::atomic<uint64_t> g_cards_clean, g_cards_clean_bytes, g_cards_dirty;
inline void CountCards(uint64_t bytes, bool clean) {
  if (clean) {
    g_cards_clean.store(g_cards_clean.load(std::memory_order_relaxed) + 1, std::memory_order_relaxed);
    g_cards_clean_bytes.store(g_cards_clean_bytes.load(std::memory_order_relaxed) + bytes, std::memory_order_relaxed);
  } else {
    g_cards_dirty.store(g_cards_dirty.load(std::memory_order_relaxed) + 1, std::memory_order_relaxed);
  }
}
void CountCardsMissed(uint64_t bytes);
void CountKickReuse(int kind, uint64_t bytes);
void CountTextureCards(uint64_t bytes, int what);
[[gnu::always_inline]] inline bool CapturePoolOn() { return Latch().capture_pool && g_ab_off_plain != 5; }
[[gnu::always_inline]] inline bool NeonSwapOn() { return Latch().neon_swap; }
[[gnu::always_inline]] inline bool QueueNotifyIdleOn() { return Latch().queue_notify_idle; }
[[gnu::always_inline]] inline bool SharedDedupeOn() { return Latch().shared_dedupe && g_ab_off_plain != 3; }
extern std::atomic<uint64_t> g_shared_reused, g_shared_uploaded;
extern uint64_t g_ab_draws;
[[gnu::always_inline]] inline void CountSharedConstants(bool reused) {
  ++g_ab_draws;
  if (!Latch().counts)
    return;
  std::atomic<uint64_t> &c = reused ? g_shared_reused : g_shared_uploaded;
  c.store(c.load(std::memory_order_relaxed) + 1, std::memory_order_relaxed);
}

[[gnu::always_inline]] inline bool ExactStreamsOn() { return Latch().exact_streams && g_ab_off_plain != 6; }
void CountExactCheck(uint64_t bytes, bool stale, bool repeat_in_frame);
void CountKick();
void CountDrawKind(bool depth_only, bool depth_only_plain, bool writes_nothing, bool partial_mask);
void CountConstantUse(bool vs_indexed, bool ps_indexed, uint32_t registers);
void CountExactMemoHit(uint64_t bytes);
void CountFenceQuery();
void CountLateStale(uint64_t copies);
bool StreamCachePressureOn();
void CountStreamCachePressure(uint64_t refused, uint64_t dropped_bytes);

uint64_t TextureReserveBytes();
uint64_t StreamCacheMaxBytes(uint64_t renut_max);
extern std::atomic<uint32_t> g_heap_free_mb;
extern std::atomic<uint32_t> g_cpu_free_mb;
bool CpuGovernorOn();
uint32_t CpuLowMarkMb();
uint64_t RegionCpuReserveBytes();
bool MemoryLow();
bool MemoryCritical();
extern std::atomic<uint32_t> g_memory_emergency_looks;
uint32_t MemoryLowMarkMb();
uint64_t StreamCacheIdleFrames(uint64_t renut_frames);
uint32_t UploadTrimResets(uint32_t renut_resets, uint32_t frames_in_flight);
void CountReserveEviction(uint64_t textures);

[[gnu::always_inline]] inline bool KeepGpuWritten() { return Latch().keep_gpu_written; }
void ControlNvkLocked();

[[gnu::always_inline]] inline bool BoolSpecOn() { return Latch().bool_spec && g_ab_off_plain != 7; }
[[gnu::always_inline]] inline bool BlendSkipOn() { return Latch().blend_skip && g_ab_off_plain != 8; }
[[gnu::always_inline]] inline bool AlphaToMaskTestOn() { return Latch().alpha_to_mask_test; }
[[gnu::always_inline]] inline bool DepthWordsStencilOn() { return Latch().depth_words_stencil; }
[[gnu::always_inline]] inline bool PointMinMaxRadiusOn() { return Latch().point_minmax_radius; }
[[gnu::always_inline]] inline bool HalfPixelOffsetOn() { return Latch().half_pixel_offset; }
[[gnu::always_inline]] inline bool DepthOnlyOn() { return Latch().depth_only && g_ab_off_plain != 11; }
void CountDepthOnly();
[[gnu::always_inline]] inline bool OutputTrimOn() { return Latch().output_trim && g_ab_off_plain != 12; }
[[gnu::always_inline]] inline bool DiagTrimPoison() { return Latch().diag_trim_poison; }
[[gnu::always_inline]] inline bool DiagGpuShadersOn() {
  return DrawSwitchValue(kDsDiagGpuShaders, [] { return Latch().diag_gpu_shaders; });
}
[[gnu::always_inline]] inline bool DepthWordsViewOn() { return Latch().depth_words_view && g_ab_off_plain != 13; }
bool RecordWorkerAbOn();
extern std::atomic<uint64_t> g_words_viewed, g_words_copied;
[[gnu::always_inline]] inline void CountDepthWords(bool viewed) {
  if (!Latch().counts)
    return;
  std::atomic<uint64_t> &c = viewed ? g_words_viewed : g_words_copied;
  c.store(c.load(std::memory_order_relaxed) + 1, std::memory_order_relaxed);
}
[[gnu::always_inline]] inline bool DepthResolveSkipUnreadOn() {
  return Latch().depth_resolve_skip_unread && g_ab_off_plain != 156;
}
void CountDepthResolveSkip(int what);
[[gnu::always_inline]] inline bool DrawResolvesOn() { return Latch().draw_resolves; }
extern std::atomic<uint64_t> g_depth_float_sampled;
[[gnu::always_inline]] inline void CountDepthFloatSampled() {
  if (!Latch().counts)
    return;
  g_depth_float_sampled.store(g_depth_float_sampled.load(std::memory_order_relaxed) + 1, std::memory_order_relaxed);
}
bool Deko3DDepthCompressionOn();
bool Deko3DZcullOn();
bool Deko3DMsaaPositionsOn();
bool Deko3DA2cDitherOn();
bool Deko3DStripRestartOn();
bool Deko3DGpuRegionOn();
bool Deko3DBarrierMergeOn();
bool Deko3DBarrierLeanOn();
bool DepthWriteAfterReadIdleOn();
bool Deko3DVtxDedupeOn();
bool Deko3DTextureSkipOn();
bool Deko3DProvisionalCountOn();
bool Deko3DAsyncVariantsOn();
[[gnu::always_inline]] inline bool AlphaSpecOn() { return Latch().alpha_spec; }
[[gnu::always_inline]] inline bool TessSpecOn() { return Latch().tess_spec; }
[[gnu::always_inline]] inline bool FetchSpecOn() { return Latch().fetch_spec; }
bool Deko3DVsOutputsOn();
bool Deko3DUamPrmtOn();
bool EarlyHoistOn();
uint32_t TxqMode();
bool StallPresentOn();
bool EarlyZOn();
bool Gpr32On();
bool LightBranchOn();
bool SkinOnceOn();
bool EagerKicksOn();
bool ProgressiveSubmitOn();
bool SmaaOn();
constexpr int32_t kAaOff = 0, kAaSmaa = 1, kAaFxaa = 2;
int32_t AaMode();
bool FxaaOn();
bool FxaaFusedOn();
bool SmaaFusedOn();
int32_t BenchFxaaCopy();
int32_t BenchFsrMasked();
float FsrSharpnessLinear();
float FsrFlat();
bool FsrMaskedOn();
float FxaaThreshold();
float FxaaThresholdMin();
bool MsaaPerMode();
bool SmaaPerMode();
void NoteConsoleMode(bool docked);
bool ConsoleModeDocked();
int SmaaQuality();
double SmaaThreshold();
std::string SmaaAfterPsList();
std::string SmaaAlsoAfterPsList();
int32_t SmaaCompareSeconds();
void CountSkinOnce(uint32_t kind);
void CountExpAdjust(int adjust);
void CountSkinMiss(uint32_t fields);
bool NullPsOn();
bool DeviceSwizzleOn();
bool LatencyTrimOn();
void CountDeviceSwizzle(uint32_t frame);
void CountHeaderDescDiffer(uint32_t dwords);
uint32_t FurShellEvery();
uint32_t PortraitFurShellEvery();
uint32_t FurShellPercent();
uint32_t PortraitFurShellPercent();
uint32_t PortraitMsaaSamples();
uint32_t MsaaLevel();
void CountFurShell(bool drawn);
void CountChainReuse(int what, bool reused);
void CountChainReuseN(const uint64_t counts[5][2]);
unsigned Deko3DUamFlags();
unsigned Deko3DUamFlags2();
int Deko3DCompileCore();
void (*Deko3DCompileThreadPlacer())();
int Deko3DCompilePriority();
int Deko3DBackgroundCompileShare();
bool Deko3DCompileWaitBoostOn();
bool Deko3DFastFirstCompileOn();
bool Deko3DAsyncCacheReadsOn();
void CountDrawnResolve();
void CountSmaa();
int32_t RenderHeightHandheld();
int32_t RenderHeightDocked();
int32_t DisplayHeightDocked();
int UpscaleFilter();
void BenchCycleOnReport();
std::string BenchCyclePhase();
bool HostMipsOn();
void CountUiUpscale(bool scaled);
void CountUiDepth(bool filled);
extern std::atomic<uint64_t> g_draw_source[2];
inline void CountDrawSource(int source, uint64_t draws = 1) {
  g_draw_source[source].store(g_draw_source[source].load(std::memory_order_relaxed) + draws, std::memory_order_relaxed);
}
[[gnu::always_inline]] inline bool ResolveSkipOn() { return Latch().resolve_skip; }
[[gnu::always_inline]] inline bool DepthWordsLazyOn() { return Latch().depth_words_lazy; }
void CountLazyWords(int what);
void CountFetchAlignment(bool aligned);
[[gnu::always_inline]] inline bool DepthHandOverOn() { return Latch().depth_handover; }
[[gnu::always_inline]] inline bool DepthHandOverReadOnlyOn() {
  return Latch().depth_handover_readonly && g_ab_off_plain != 64;
}
[[gnu::always_inline]] inline bool ColorHandOverOn() { return Latch().color_handover && g_ab_off_plain != 73; }
[[gnu::always_inline]] inline bool ExpandAliasOn() { return Latch().expand_alias && g_ab_off_plain != 211; }
[[gnu::always_inline]] inline bool ResolveKeepDestOn() { return Latch().resolve_keep_dest && g_ab_off_plain != 212; }
[[gnu::always_inline]] inline bool OcclusionQueriesOn() { return Latch().occlusion_queries && g_ab_off_plain != 213; }
[[gnu::always_inline]] inline bool StackSurfaceHeadersOn() { return Latch().stack_surface_headers && g_ab_off_plain != 215; }
[[gnu::always_inline]] inline bool SampleGridResolveOn() { return Latch().sample_grid_resolve && g_ab_off_plain != 216; }
[[gnu::always_inline]] inline bool SurfaceSizeGuardOn() { return Latch().surface_size_guard && g_ab_off_plain != 217; }
[[gnu::always_inline]] inline bool WipeOverwrittenOn() { return Latch().wipe_overwritten && g_ab_off_plain != 218; }
[[gnu::always_inline]] inline bool ResolveExpBiasOn() { return Latch().resolve_exp_bias && g_ab_off_plain != 219; }
[[gnu::always_inline]] inline bool DepthSlicesOn() { return Latch().depth_slices; }
[[gnu::always_inline]] inline bool EdramInheritOn() { return Latch().edram_inherit && g_ab_off_plain != 220; }
[[gnu::always_inline]] inline bool MsSliceResolveOn() { return Latch().ms_slice_resolve && g_ab_off_plain != 221; }
[[gnu::always_inline]] inline bool ScanOutHandOverOn() { return Latch().scanout_handover && g_ab_off_plain != 74; }
[[gnu::always_inline]] inline bool DepthHandOverSampledOn() { return Latch().depth_handover_sampled && g_ab_off_plain != 75; }
[[gnu::always_inline]] inline bool DepthReadLayoutOn() { return Latch().depth_read_layout && g_ab_off_plain != 76; }
[[gnu::always_inline]] inline bool ResolveKeepsTargetOn() { return Latch().resolve_keeps_target && g_ab_off_plain != 77; }
[[gnu::always_inline]] inline bool PresentNoPowOn() { return Latch().present_no_pow && g_ab_off_plain != 78; }
[[gnu::always_inline]] inline bool PresentTexelLoadOn() { return Latch().present_texel_load && g_ab_off_plain != 79; }
[[gnu::always_inline]] inline bool GammaUploadOnceOn() { return Latch().gamma_upload_once; }
void CountColorHandOver(int what);
void CountColorNotLeft(int why);
[[gnu::always_inline]] inline bool Depth24On() { return Latch().depth24; }
[[gnu::always_inline]] inline bool PushConstantsOn() {
  return DrawSwitchValue(kDsPushConstants, [] { return Latch().push_constants; });
}
[[gnu::always_inline]] inline bool KickSubmitOn() { return Latch().kick_submit; }
[[gnu::always_inline]] inline bool LateInputOn() { return Latch().late_input; }
[[gnu::always_inline]] inline bool RingCleanerOn() { return Latch().ring_cleaner; }
void CountKickSubmit(int what);
[[gnu::always_inline]] inline bool PushConstantsVerifyOn() {
  return DrawSwitchValue(kDsPushConstantsVerify, [] { return Latch().push_constants_verify; });
}
extern std::atomic<uint64_t> g_pushed[4];
[[gnu::always_inline]] inline void CountPushedConstants(uint64_t bytes, int what) {
  if (!Latch().counts)
    return;
  g_pushed[what].store(g_pushed[what].load(std::memory_order_relaxed) + bytes, std::memory_order_relaxed);
}
void CountRingPublished(uint64_t bytes);
void CountHandOver(int what);
void CountSkippedResolve(bool depth);
void NotePipelineBuilt();
[[gnu::always_inline]] inline bool TessGridOn() { return Latch().tess_grid && g_ab_off_plain != 9; }
void CountTessGrid(uint64_t corners, uint64_t vertices);
enum class BoolSpecEvent { kDraw, kGeneric, kBuilt };
void CountBoolSpec(BoolSpecEvent event);
void ReportNvk();
void BeforePipelineBind(plume::RenderPipeline *pipeline);
[[gnu::always_inline]] inline bool PoisonSlotsOn() { return Latch().poison_slots; }
int DiagBuildDelayMs();
void ResolveTraceFrameStart();
extern std::atomic<bool> g_trace_frame;
inline bool ResolveTraceOn() { return g_trace_frame.load(std::memory_order_relaxed); }

void BeforeDeviceCreated();
void OnDeviceCreated(plume::RenderDevice *device);
void BeforeDeviceDestroyed();

void StatsGameFrame();
void StatsRenderThreadFrame(double busy_ms);
void StatsGpuFrame(double ms);

struct WorkloadFrame {
  uint64_t draws = 0;
  uint64_t submits = 0;
  uint64_t resolves = 0;
  uint64_t tex_uploads = 0;
  uint64_t upload_bytes = 0;
};
extern WorkloadFrame g_workload_frame;
extern bool g_workload_on;
[[gnu::always_inline]] inline void NoteWorkloadDraw() {
  if (DrawSwitchValue(kDsWorkload, [] { return g_workload_on; }))
    ++g_workload_frame.draws;
}
[[gnu::always_inline]] inline void NoteWorkloadStreamConvert(uint64_t bytes) {
  if (DrawSwitchValue(kDsWorkload, [] { return g_workload_on; }))
    g_workload_frame.upload_bytes += bytes;
}
[[gnu::always_inline]] inline void NoteWorkloadSubmit() {
  if (DrawSwitchValue(kDsWorkload, [] { return g_workload_on; }))
    ++g_workload_frame.submits;
}
[[gnu::always_inline]] inline void NoteWorkloadResolve() {
  if (DrawSwitchValue(kDsWorkload, [] { return g_workload_on; }))
    ++g_workload_frame.resolves;
}
[[gnu::always_inline]] inline void NoteWorkloadTexUpload(uint64_t bytes) {
  if (DrawSwitchValue(kDsWorkload, [] { return g_workload_on; })) {
    ++g_workload_frame.tex_uploads;
    g_workload_frame.upload_bytes += bytes;
  }
}

extern bool g_pmull_hash;
uint64_t PmullHash(const void *data, size_t size, uint64_t seed);

inline uint64_t ContentHash64(const void *data, size_t size, uint64_t seed = 0) {
  if (g_pmull_hash)
    return PmullHash(data, size, seed);
  return XXH3_64bits_withSeed(data, size, seed);
}

}
