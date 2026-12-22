#pragma once
#include <cstdint>

#include "renut_engine/gpu/banjo_renut_tuning.h"

namespace banjo::renut_gpu {
struct UltLatched {
  bool ready = false;
  bool const_nan_flush = false;
  bool texture_scale_size_check = false;
  bool fetch3d_on_2d = false;
  bool target_gamma_bias = false;
  bool dmc_wide_alpha = false;
};
extern UltLatched g_ult;
[[gnu::cold, gnu::noinline]] void LatchUltimateSwitches();
[[gnu::always_inline]] inline const UltLatched &Ult() {
  if (!g_ult.ready) [[unlikely]]
    LatchUltimateSwitches();
  return g_ult;
}
int Deko3DUserClipEnable();
[[gnu::always_inline]] inline bool ConstNanFlushOn() {
  return DrawSwitchValue(kDsConstNanFlush, [] { return Ult().const_nan_flush; });
}
bool StripMarkersOn();
bool FetchOverPointerOn();
bool FetchOwnerSameDataOn();
[[gnu::always_inline]] inline bool TextureScaleSizeCheckOn() { return Ult().texture_scale_size_check; }
bool ResolveClearsBothOn();
[[gnu::always_inline]] inline bool Fetch3DOn2DOn() { return Ult().fetch3d_on_2d; }
bool CullBothOn();
bool DepthBiasOn();
bool Deko3DDepthResolveOn();
bool Deko3DDepthResolveLazyOn();
bool Deko3DCopyWaitOn();
bool Deko3DClearNewOn();
bool Deko3DVolumeAsArrayOn();
bool VsKillAndOn();
bool ExportOnlyDrawsOn();
bool VertexFiniteOn();
bool VertexHalvesOnePassOn();
bool EdramClearOverlapOn();
bool DepthCoversColourOn();
bool MissingInputW1On();
RENUT_SWITCH_HOT(LoopConstantsOn, ::banjo::renut_gpu::kDsLoopConstantsOn)
RENUT_SWITCH_HOT(UserClipPlaneOn, ::banjo::renut_gpu::kDsUserClipPlane)
bool XmaCacheGovernorOn();
RENUT_SWITCH_HOT(IlomiloClipDisableOn, ::banjo::renut_gpu::kDsIlomiloClipDisable)
bool IlomiloRectDepthClampOn();
bool PointLeanGsOn();
bool IlomiloGsNoClipOn();
bool TextureSignsOn();
bool TextureExpAdjustOn();
bool TextureIntFormatOn();
bool TextureIntExactOn();
[[gnu::always_inline]] inline bool TargetGammaBiasOn() { return Ult().target_gamma_bias; }
bool TargetBiasRgbOn();
bool Fixed16FloatOn();
bool Fixed16ClampOn();
extern bool g_depth_restore_on;
extern bool g_ultimate_latched;
[[gnu::cold, gnu::noinline]] void LatchUltimate();
[[gnu::always_inline]] inline bool DepthRestoreOn() {
  if (!g_ultimate_latched) [[unlikely]]
    LatchUltimate();
  return g_depth_restore_on;
}
bool ReverseDepthRemapOn();
int SplitFrameMb();
bool TextureKeepOnSignsOn();
bool ConstantF4PendingOn();
bool ResolveReadbackOn();
bool ExportsHeldOn();
bool TextureFetchOnlyOn();
bool TextureMemoFetchOnlyOn();
bool TextureMemoFetchOnlyVerifyOn();
bool ReplayInheritSameOn();
bool HeldExportsGuardOn();
bool PlainFetchesOn();
bool RecordsLockFreeOn();
bool Format10BitExactOn();
bool FormatEdramAsVariantsOn();
bool Format7e3Rg11b10On();
bool DepthFloatNoStencilOn();
bool Float32PointFilterOn();
bool DiagFormatsOn();
bool ZeroLevelRecheckOn();
bool VertexReadableCheckOn();
RENUT_SWITCH_HOT(Clamp7e3On, ::banjo::renut_gpu::kDsClamp7e3)
[[gnu::always_inline]] inline bool DmcWideAlphaOn() {
  return DrawSwitchValue(kDsDmcWideAlpha, [] { return Ult().dmc_wide_alpha; });
}
}
