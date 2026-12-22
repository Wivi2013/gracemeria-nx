#pragma once

#include <cstdint>
#include <cstring>
#if defined(__aarch64__)
#include <arm_neon.h>
#endif

#if defined(PLUME_DEKO3D)
#include <plume_deko3d.h>
#endif

namespace plume {
struct RenderCommandList;
}

namespace banjo::renut_gpu::record {

plume::RenderCommandList *Wrap(plume::RenderCommandList *real);
void Drain();
bool SetBlendConstants(plume::RenderCommandList *cmd, const float rgba[4]);
bool IsProxy(const plume::RenderCommandList *cmd);
bool StageActive();
void FollowStageCores(int &applied);
void Shutdown();
void Report(int seconds);

uint64_t StageCall(void (*fn)(const void *args), const void *args, uint32_t size);
void OnKickCopierStart();
void Hand();
void WaitStageCall(uint64_t serial);
struct RetiredFreeScope {
  explicit RetiredFreeScope(bool played);
  ~RetiredFreeScope();
  RetiredFreeScope(const RetiredFreeScope &) = delete;
  RetiredFreeScope &operator=(const RetiredFreeScope &) = delete;
  bool on;
};

struct EmitCursor {
  uint8_t *wp = nullptr;
  uint8_t *end = nullptr;
  uint8_t *publish_at = nullptr;
  uint32_t commands = 0;
  uint32_t publish_commands = 384;
  bool due = false;
};
constexpr uint32_t kEmitChunkPublishCommands = 384;
extern EmitCursor g_emit;
[[gnu::cold, gnu::noinline]] uint8_t *EmitSlow(uint16_t op, size_t size);
[[gnu::noinline]] void EmitPublishDue();
[[gnu::always_inline]] inline uint8_t *EmitInline(uint16_t op, size_t payload) {
  const size_t size = 8 + ((payload + 7) & ~size_t(7));
  uint8_t *const p = g_emit.wp;
  if (__builtin_expect(size_t(g_emit.end - p) < size, 0))
    return EmitSlow(op, size);
  uint8_t *const next = p + size;
  g_emit.wp = next;
  const uint32_t n = ++g_emit.commands;
  g_emit.due = next >= g_emit.publish_at || n >= g_emit.publish_commands;
  const uint64_t head = uint64_t(op) | uint64_t(uint32_t(size)) << 32;
  std::memcpy(p, &head, sizeof(head));
  return p + sizeof(head);
}
[[gnu::always_inline]] inline void EmitDone() {
  if (g_emit.due)
    EmitPublishDue();
}
constexpr uint16_t kEmitOpD3PushUniform = 34, kEmitOpD3SharedLines = 38, kEmitOpD3BindFetchData = 41,
                   kEmitOpD3PushUniformRaw = 51;
constexpr uint16_t kEmitOpDraw = 4, kEmitOpDrawIndexed = 5, kEmitOpSetPipeline = 6, kEmitOpSetIndexBuffer = 15,
                   kEmitOpSetVertexBuffers = 16;
extern bool g_record_verify;

#if defined(PLUME_DEKO3D)
extern plume::RenderCommandList *g_proxy;

namespace detail {
[[gnu::always_inline]] inline void PushUniform(uint64_t address, uint32_t uboSize, uint32_t offset, const void *data,
                                              uint32_t size) {
  uint8_t *const p = EmitInline(kEmitOpD3PushUniform, 24 + ((size_t(size) + 7) & ~size_t(7)));
  const uint32_t words[4] = {uboSize, offset, size, 0};
  std::memcpy(p, &address, 8);
  std::memcpy(p + 8, words, 16);
  const uint8_t *const from = static_cast<const uint8_t *>(data);
#if defined(__aarch64__)
  if ((size & 15u) == 0 && size <= 1024u) {
    for (uint32_t at = 0; at < size; at += 16)
      vst1q_u8(p + 24 + at, vld1q_u8(from + at));
  } else
#endif
    if (size)
      std::memcpy(p + 24, from, size);
  EmitDone();
}
void BindUniform(uint32_t slot, uint64_t address, uint32_t size);
void BindStorage(uint32_t slot, uint64_t address, uint32_t size);
void BindComputeImage(uint32_t binding, const plume::RenderDescriptorSet *set, uint32_t descriptorIndex);
void SetSharedWords(const void *cpu, uint32_t size);
[[gnu::always_inline]] inline void SharedLinesWritten(uint32_t lines) {
  std::memcpy(EmitInline(kEmitOpD3SharedLines, 8), &lines, 4);
  EmitDone();
}
void BindFragmentTextures(uint32_t first, const uint32_t *slots, uint32_t count);
void BindMemExport(const plume::RenderBuffer *buffer);
[[gnu::always_inline]] inline void BindFetchData(uint64_t address, uint32_t size) {
  uint8_t *const p = EmitInline(kEmitOpD3BindFetchData, 16);
  const uint32_t words[2] = {size, 0};
  std::memcpy(p, &address, 8);
  std::memcpy(p + 8, words, 8);
  EmitDone();
}
void FlushL2();
void DiscardNextDraw();
void InvalidateZcull();
void BlitScaled(const plume::RenderTexture *dst, const plume::RenderTexture *src, uint32_t src_w, uint32_t src_h,
                uint32_t dst_w, uint32_t dst_h, bool linear);
void ResolveLayer(const plume::RenderTexture *dst, uint32_t layer, const plume::RenderTexture *src);
void SetSampleMask(uint32_t mask);
void SetNextPrimitive(uint32_t primitive);
void BufferWait(uint32_t invalidate, bool countsAsBufferWait);
uint64_t BufferWaits();
void ReportCounter(const plume::RenderQueryPool *pool, uint32_t index, uint32_t counter);
[[gnu::always_inline]] inline uint8_t *PushUniformRawBegin(uint64_t address, uint32_t uboSize, uint32_t offset,
                                                         uint32_t size, bool nanFlush) {
  uint8_t *const p = EmitInline(kEmitOpD3PushUniformRaw, 24 + ((size_t(size) + 7) & ~size_t(7)));
  const uint32_t words[4] = {uboSize, offset, size, nanFlush ? 1u : 0u};
  std::memcpy(p, &address, 8);
  std::memcpy(p + 8, words, 16);
  return p + 24;
}
[[gnu::always_inline]] inline void PushUniformRawEnd() { EmitDone(); }
[[gnu::always_inline]] inline void Draw(uint32_t vertices, uint32_t instances, uint32_t first, uint32_t first_instance) {
  uint8_t *const p = EmitInline(kEmitOpDraw, 16);
  const uint32_t w[4] = {vertices, instances, first, first_instance};
  std::memcpy(p, w, 16);
  EmitDone();
}
[[gnu::always_inline]] inline void DrawIndexed(uint32_t count, uint32_t instances, uint32_t first, int32_t base,
                                               uint32_t first_instance) {
  uint8_t *const p = EmitInline(kEmitOpDrawIndexed, 20);
  const uint32_t w[6] = {count, instances, first, uint32_t(base), first_instance, 0u};
  std::memcpy(p, w, 24);
  EmitDone();
}
[[gnu::always_inline]] inline void SetPipeline(const plume::RenderPipeline *pipeline) {
  std::memcpy(EmitInline(kEmitOpSetPipeline, 8), &pipeline, 8);
  EmitDone();
}
[[gnu::always_inline]] inline void SetIndexBuffer(const plume::RenderIndexBufferView &view) {
  static_assert(sizeof(plume::RenderIndexBufferView) == 24);
  std::memcpy(EmitInline(kEmitOpSetIndexBuffer, 24), &view, 24);
  EmitDone();
}
[[gnu::always_inline]] inline void SetVertexBuffer(uint32_t start, const plume::RenderVertexBufferView &view,
                                                   const plume::RenderInputSlot &slot) {
  static_assert(sizeof(plume::RenderVertexBufferView) == 24 && sizeof(plume::RenderInputSlot) == 12);
  uint8_t *const p = EmitInline(kEmitOpSetVertexBuffers, 16 + 24 + 16);
  const uint32_t head[4] = {start, 1u, 1u, 0u};
  std::memcpy(p, head, 16);
  std::memcpy(p + 16, &view, 24);
  std::memcpy(p + 40, &slot, 12);
  EmitDone();
}
}
[[gnu::always_inline]] inline bool InlineOps(plume::RenderCommandList *cmd) { return cmd == g_proxy && !g_record_verify; }

inline bool PushUniform(plume::RenderCommandList *cmd, uint64_t address, uint32_t uboSize, uint32_t offset,
                        const void *data, uint32_t size) {
  if (cmd == g_proxy) {
    detail::PushUniform(address, uboSize, offset, data, size);
    return true;
  }
  return plume::Deko3DPushUniform(cmd, address, uboSize, offset, data, size);
}
inline bool BindUniform(plume::RenderCommandList *cmd, uint32_t slot, uint64_t address, uint32_t size) {
  if (cmd == g_proxy) {
    detail::BindUniform(slot, address, size);
    return true;
  }
  return plume::Deko3DBindUniform(cmd, slot, address, size);
}
inline bool BindStorage(plume::RenderCommandList *cmd, uint32_t slot, uint64_t address, uint32_t size) {
  if (cmd == g_proxy) {
    detail::BindStorage(slot, address, size);
    return true;
  }
  return plume::Deko3DBindStorage(cmd, slot, address, size);
}
inline void BindComputeImage(plume::RenderCommandList *cmd, uint32_t binding, const plume::RenderDescriptorSet *set,
                             uint32_t descriptorIndex) {
  if (cmd == g_proxy)
    detail::BindComputeImage(binding, set, descriptorIndex);
  else
    plume::Deko3DBindComputeImage(cmd, binding, set, descriptorIndex);
}
inline bool SetSharedWords(plume::RenderCommandList *cmd, const void *cpu, uint32_t size) {
  if (cmd == g_proxy) {
    detail::SetSharedWords(cpu, size);
    return true;
  }
  return plume::Deko3DSetSharedWords(cmd, cpu, size);
}
inline void SharedLinesWritten(plume::RenderCommandList *cmd, uint32_t lines) {
  if (cmd == g_proxy)
    detail::SharedLinesWritten(lines);
  else
    plume::Deko3DSharedLinesWritten(cmd, lines);
}
inline bool BindFragmentTextures(plume::RenderCommandList *cmd, uint32_t first, const uint32_t *slots, uint32_t count) {
  if (cmd == g_proxy) {
    detail::BindFragmentTextures(first, slots, count);
    return true;
  }
  return plume::Deko3DBindFragmentTextures(cmd, first, slots, count);
}
inline bool BindMemExport(plume::RenderCommandList *cmd, const plume::RenderBuffer *buffer) {
  if (cmd == g_proxy) {
    detail::BindMemExport(buffer);
    return true;
  }
  return plume::Deko3DBindMemExport(cmd, buffer);
}
inline bool BindFetchData(plume::RenderCommandList *cmd, uint64_t address, uint32_t size) {
  if (cmd == g_proxy) {
    detail::BindFetchData(address, size);
    return true;
  }
  return plume::Deko3DBindFetchData(cmd, address, size);
}
inline void FlushL2(plume::RenderCommandList *cmd) {
  if (cmd == g_proxy)
    detail::FlushL2();
  else
    plume::Deko3DFlushL2(cmd);
}
inline void DiscardNextDraw(plume::RenderCommandList *cmd) {
  if (cmd == g_proxy)
    detail::DiscardNextDraw();
  else
    plume::Deko3DDiscardNextDraw(cmd);
}
inline void BlitScaled(plume::RenderCommandList *cmd, const plume::RenderTexture *dst, const plume::RenderTexture *src,
                       uint32_t src_w, uint32_t src_h, uint32_t dst_w, uint32_t dst_h, bool linear) {
  if (cmd == g_proxy)
    detail::BlitScaled(dst, src, src_w, src_h, dst_w, dst_h, linear);
  else
    plume::Deko3DBlitScaled(cmd, dst, src, src_w, src_h, dst_w, dst_h, linear);
}
inline void ResolveLayer(plume::RenderCommandList *cmd, const plume::RenderTexture *dst, uint32_t layer,
                         const plume::RenderTexture *src) {
  if (cmd == g_proxy)
    detail::ResolveLayer(dst, layer, src);
  else
    plume::Deko3DResolveLayer(cmd, dst, layer, src);
}
inline void InvalidateZcull(plume::RenderCommandList *cmd) {
  if (cmd == g_proxy)
    detail::InvalidateZcull();
  else
    plume::Deko3DInvalidateZcull(cmd);
}
inline void SetSampleMask(plume::RenderCommandList *cmd, uint32_t mask) {
  if (cmd == g_proxy)
    detail::SetSampleMask(mask);
  else
    plume::Deko3DSetSampleMask(cmd, mask);
}
inline void SetNextPrimitive(plume::RenderCommandList *cmd, uint32_t primitive) {
  if (cmd == g_proxy)
    detail::SetNextPrimitive(primitive);
  else
    plume::Deko3DSetNextPrimitive(cmd, primitive);
}
inline void BufferWait(plume::RenderCommandList *cmd, uint32_t invalidate, bool countsAsBufferWait) {
  if (cmd == g_proxy)
    detail::BufferWait(invalidate, countsAsBufferWait);
  else
    plume::Deko3DBufferWait(cmd, invalidate, countsAsBufferWait);
}
inline uint64_t BufferWaits(const plume::RenderCommandList *cmd) {
  if (cmd == g_proxy)
    return detail::BufferWaits();
  return plume::Deko3DBufferWaits(cmd);
}
inline void ReportCounter(plume::RenderCommandList *cmd, const plume::RenderQueryPool *pool, uint32_t index,
                          uint32_t counter) {
  if (cmd == g_proxy)
    detail::ReportCounter(pool, index, counter);
  else
    plume::Deko3DReportCounter(cmd, pool, index, counter);
}
#endif

uint32_t StageThreadHandle();

}
