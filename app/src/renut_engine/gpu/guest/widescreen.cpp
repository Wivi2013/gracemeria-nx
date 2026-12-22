#include "renut_engine/gpu/guest/widescreen.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <string>

#include <rex/cvar.h>
#include <rex/hook.h>
#include <rex/types.h>

#include "renut_engine/gpu/backend/native_window.h"
#include "renut_engine/gpu/d3d/d3d.h"
#include "renut_engine/gpu/guest/guest_memory.h"
#include "renut_engine/gpu/log.h"

#include "renut_engine/gpu/banjo_renut_select.h"

REXCVAR_DEFINE_STRING(renut_aspect_ratio, "Auto", "Nuts&Bolts/Graphics",
                      "Aspect ratio the game renders at. Auto = the game window's when the game "
                      "starts (the monitor's in fullscreen). Narrower than 16:9 stays 16:9. "
                      "Takes effect on restart.")
    .allowed({"Auto", "16:9", "21:9", "32:9"});

namespace renut::gpu {

namespace {

constexpr uint32_t kNativeWidth = 1280;
constexpr uint32_t kNativeHeight = 720;
constexpr double kNativeAspect = 16.0 / 9.0;
constexpr double kMaxAspect = 32.0 / 9.0;

constexpr u32 kActiveCameraVa = 0x82E1B5F0;
constexpr u32 kCameraAspectModeOffset = 0x6C;
constexpr u32 kConsoleAspectModeVa = 0x82E1B6B8;
constexpr u32 kAspectModeConsole = 3;
constexpr u32 kAspectMode4x3 = 0;

constexpr u32 kPoolsCreatedVa = 0x82DF0748;
constexpr u32 kScreenPoolBytes = 0x398000;
constexpr u32 kImagePoolBytes = 0x730000;
constexpr u32 kScratchPoolSizeVa = 0x82DF0710;
constexpr u32 kScratchPoolVa = 0x82DF0714;
constexpr u32 kCopyPoolSizeVa = 0x82DF0718;
constexpr u32 kDepthPoolSizeVa = 0x82DF0730;
constexpr u32 kScreenScratchVa = 0x82DF04CC;
constexpr u32 kHalfWidthScratchVa = 0x82DF0500;
constexpr u32 kTopScratchVa = 0x82DF0534;
constexpr u32 kBottomScratchVa = 0x82DF0568;

std::atomic<uint32_t> g_screen_width{0};

thread_local bool t_sizing_pools = false;

u32 LoadU32(u32 va) {
  const auto *p = GuestPtr<const be_u32>(va);
  return p ? p->get() : 0;
}

void StoreU32(u32 va, u32 value) {
  if (auto *p = GuestPtr<be_u32>(va))
    *p = value;
}

constexpr u32 AlignUp(u32 value, u32 alignment) {
  return (value + alignment - 1) & ~(alignment - 1);
}

constexpr u32 Tiled32bppBytes(u32 width, u32 height) {
  return AlignUp(AlignUp(width, 32) * AlignUp(height, 32) * 4, 0x1000);
}

double ConfiguredAspect() {
  const std::string &setting = REXCVAR_GET(renut_aspect_ratio);
  if (setting == "16:9")
    return kNativeAspect;
  if (setting == "21:9")
    return 64.0 / 27.0;
  if (setting == "32:9")
    return 32.0 / 9.0;
  uint32_t width = 0, height = 0;
  if (!GetRenderWindowPixelSize(width, height) || !width || !height) {
    RGPU_WARN("Widescreen: no game window size yet, staying 16:9");
    return kNativeAspect;
  }
  return double(width) / double(height);
}

uint32_t WidthForAspect(double aspect) {
  if (aspect <= kNativeAspect + 0.01)
    return kNativeWidth;
  const double width = double(kNativeHeight) * std::min(aspect, kMaxAspect);
  return std::max(uint32_t(std::lround(width / 16.0)) * 16, kNativeWidth);
}

bool Widened() {
  return GuestScreenWidth() > kNativeWidth;
}

u32 ScreenPoolBytes() {
  const u32 bytes = AlignUp(AlignUp(GuestScreenWidth(), 64) * AlignUp(kNativeHeight, 32) * 4, 0x1000);
  return std::max(bytes, kScreenPoolBytes);
}

void SetTexture2D(u32 header_va, u32 width, u32 height, u32 base_address) {
  auto *texture = GuestPtr<d3d::BaseTexture>(header_va);
  if (!texture)
    return;
  d3d::TextureFetchConstant &fetch = texture->Format;
  fetch.dword[0] = (fetch.dword[0].get() & ~(0x1FFu << 22)) | ((AlignUp(width, 32) >> 5) << 22);
  fetch.dword[1] = (fetch.dword[1].get() & 0xFFFu) | (base_address & ~0xFFFu);
  fetch.dword[2] = (fetch.dword[2].get() & ~0x3FFFFFFu) | ((height - 1) << 13) | (width - 1);
}

void WidenScratchTextures() {
  const u32 width = GuestScreenWidth();
  const u32 pool_bytes = ScreenPoolBytes();
  StoreU32(kScratchPoolSizeVa, pool_bytes);
  StoreU32(kCopyPoolSizeVa, pool_bytes);
  StoreU32(kDepthPoolSizeVa, pool_bytes);

  const u32 pool = LoadU32(kScratchPoolVa);
  if (!pool)
    return;
  const u32 pool_end = pool + pool_bytes;
  SetTexture2D(kScreenScratchVa, width, kNativeHeight, pool);
  SetTexture2D(kHalfWidthScratchVa, width / 2, kNativeHeight,
               pool_end - Tiled32bppBytes(width / 2, kNativeHeight));
  SetTexture2D(kTopScratchVa, width, 352, pool_end - Tiled32bppBytes(width, 352));
  SetTexture2D(kBottomScratchVa, width, 368, pool_end - Tiled32bppBytes(width, 368));
  RGPU_INFO("Widescreen: screen pools {:#x} bytes", pool_bytes);
}

u32 PoolAllocationBytes(u32 bytes) {
  if (bytes == kScreenPoolBytes)
    return ScreenPoolBytes();
  if (bytes == kImagePoolBytes)
    return bytes + ScreenPoolBytes() - kScreenPoolBytes;
  return bytes;
}

void WidenAspect(PPCContext &ctx, u32 mode) {
  if (mode == kAspectMode4x3 || !Widened())
    return;
  const float scale = float(GuestScreenWidth()) / float(kNativeWidth);
  ctx.f1.f64 = double(float(ctx.f1.f64) * scale);
}

u32 CameraAspectMode() {
  const u32 camera = LoadU32(kActiveCameraVa);
  const u32 mode = camera ? LoadU32(camera + kCameraAspectModeOffset) : kAspectModeConsole;
  return mode == kAspectModeConsole ? LoadU32(kConsoleAspectModeVa) : mode;
}

float XuiOffset() {
  return Widened() ? float(GuestScreenWidth() - kNativeWidth) * 0.5f : 0.0f;
}

void CenterXuiView(u32 matrix_va) {
  if (!Widened())
    return;
  auto *m = GuestPtr<be_f32>(matrix_va);
  if (!m)
    return;
  const float target_width = m[0].get() * float(kNativeWidth);
  const float target_height = m[5].get() * float(kNativeHeight);
  const u32 width = GuestScreenWidth();
  if (target_width > float(width) - 1.0f && target_width < float(AlignUp(width, 32)) + 1.0f &&
      std::fabs(target_height - float(kNativeHeight)) < 1.0f) {
    const float scale = m[5].get();
    m[0] = scale;
    m[12] = m[12].get() + (float(width) - float(kNativeWidth) * scale) * 0.5f;
  }
}

thread_local bool t_sizing_xui_root = false;
std::atomic<u32> g_xui_root{0};
thread_local bool t_placing_marker = false;

}

uint32_t GuestScreenWidth() {
#if !KATAMARI_BANJO_ADDRESS_HOOKS
  return kNativeWidth;
#endif
  uint32_t width = g_screen_width.load(std::memory_order_acquire);
  if (width)
    return width;
  const double aspect = ConfiguredAspect();
  width = WidthForAspect(aspect);
  uint32_t expected = 0;
  if (g_screen_width.compare_exchange_strong(expected, width, std::memory_order_acq_rel)) {
    RGPU_INFO("Widescreen: game screen {}x{} for aspect {:.3f} ({})", width, kNativeHeight, aspect,
              REXCVAR_GET(renut_aspect_ratio));
    return width;
  }
  return expected;
}

}

using namespace renut::gpu;

#if KATAMARI_BANJO_ADDRESS_HOOKS
REX_EXTERN(__imp__sub_823BB7C0);
BANJO_RENUT_HOOK_RAW(sub_823BB7C0) {
  const u32 width_va = ctx.r5.u32;
  const u32 height_va = ctx.r6.u32;
  __imp__sub_823BB7C0(ctx, base);
  if (width_va && height_va && LoadU32(width_va) == kNativeWidth &&
      LoadU32(height_va) == kNativeHeight)
    StoreU32(width_va, GuestScreenWidth());
}

REX_EXTERN(__imp__sub_822E8660);
BANJO_RENUT_HOOK_RAW(sub_822E8660) {
  const bool creates = LoadU32(kPoolsCreatedVa) == 0;
  t_sizing_pools = creates && Widened();
  __imp__sub_822E8660(ctx, base);
  if (t_sizing_pools)
    WidenScratchTextures();
  t_sizing_pools = false;
}

REX_EXTERN(__imp__sub_82333708);
BANJO_RENUT_HOOK_RAW(sub_82333708) {
  if (t_sizing_pools)
    ctx.r3.u64 = PoolAllocationBytes(ctx.r3.u32);
  __imp__sub_82333708(ctx, base);
}

REX_EXTERN(__imp__sub_82208C50);
BANJO_RENUT_HOOK_RAW(sub_82208C50) {
  __imp__sub_82208C50(ctx, base);
  WidenAspect(ctx, CameraAspectMode());
}

REX_EXTERN(__imp__sub_822050D0);
BANJO_RENUT_HOOK_RAW(sub_822050D0) {
  __imp__sub_822050D0(ctx, base);
  WidenAspect(ctx, LoadU32(kConsoleAspectModeVa));
}

REX_EXTERN(__imp__sub_821D55E8);
BANJO_RENUT_HOOK_RAW(sub_821D55E8) {
  CenterXuiView(ctx.r4.u32);
  __imp__sub_821D55E8(ctx, base);
}

REX_EXTERN(__imp__sub_823B7338);
BANJO_RENUT_HOOK_RAW(sub_823B7338) {
  t_sizing_xui_root = true;
  __imp__sub_823B7338(ctx, base);
  t_sizing_xui_root = false;
}

REX_EXTERN(__imp__sub_82A27180);
BANJO_RENUT_HOOK_RAW(sub_82A27180) {
  if (Widened()) {
    const u32 object = ctx.r3.u32;
    if (t_sizing_xui_root)
      g_xui_root = object;
    if (object && object == g_xui_root.load() &&
        std::fabs(float(ctx.f1.f64) - float(GuestScreenWidth())) < 1.0f)
      ctx.f1.f64 = double(kNativeWidth);
  }
  __imp__sub_82A27180(ctx, base);
}

REX_EXTERN(__imp__sub_825CA958);
BANJO_RENUT_HOOK_RAW(sub_825CA958) {
  t_placing_marker = true;
  __imp__sub_825CA958(ctx, base);
  t_placing_marker = false;
}

REX_EXTERN(__imp__sub_825AB958);
BANJO_RENUT_HOOK_RAW(sub_825AB958) {
  t_placing_marker = true;
  __imp__sub_825AB958(ctx, base);
  t_placing_marker = false;
}

REX_EXTERN(__imp__sub_82235C88);
BANJO_RENUT_HOOK_RAW(sub_82235C88) {
  if (t_placing_marker && Widened()) {
    if (auto *position = GuestPtr<be_f32>(ctx.r4.u32))
      position[0] = position[0].get() - XuiOffset();
  }
  __imp__sub_82235C88(ctx, base);
}
#endif
