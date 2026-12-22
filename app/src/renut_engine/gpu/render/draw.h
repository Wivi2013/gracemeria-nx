#pragma once

#include <cstring>

#include <string>

#include <cstdint>
#include <memory>
#include <utility>
#include <vector>

#include <rex/types.h>

#include "renut_engine/gpu/d3d/d3d.h"
#include "renut_engine/gpu/backend/video.h"
#include "renut_engine/gpu/banjo_renut_tuning.h"

struct ShaderCacheEntry;

namespace renut::gpu {

bool GuestRangeCardsClean(const u8 *data, size_t bytes, uint64_t proven);
uint64_t CardsInterval();

struct DrawCall {
  u32 primitive = 0;
  bool indexed = false;
  u32 start_vertex = 0;
  u32 count = 0;
  i32 base_vertex = 0;
  u32 start_index = 0;

  bool tessellation = false;

  const u8 *up_vertices = nullptr;
  u32 up_stride = 0;
  u32 up_vertex_count = 0;
  const u8 *up_indices = nullptr;
  bool up_indices_32 = false;
};

void FlushVertexFillsLocked();
struct SasrtKickCopies;
void SasrtNoteKickStreams(const u8 *device_bytes);
bool SasrtKickNotesOn();
bool SasrtKickRecordingNotesOn();
constexpr u32 kSasrtKickFetchFirst = 64, kSasrtKickFetchSlots = 32;
u32 SasrtKickFetchRanges(const u8 *device_bytes, std::pair<u32, u32> *out);
void SasrtNoteKickRanges(const std::pair<u32, u32> *ranges, size_t count);
std::shared_ptr<SasrtKickCopies> SasrtTakeKickCopies();
void SasrtSetKickCopies(std::shared_ptr<SasrtKickCopies> copies);
void SasrtKickCopiesFrame();

struct SlotExtent {
  u32 pages[2], sizes[2];
};
struct DrawSlotExtents {
  u32 mask = 0;
  SlotExtent slot[d3d::kTextureFetchSlots];
};
extern const DrawSlotExtents *g_draw_slot_extents;
bool RecordExtentsOn();

struct TextureObject;
TextureObject *FindTextureObject(u32 va, const u32 header[6]);
struct GeometryObject;
GeometryObject *FindStreamObject(const u32 key[6]);
GeometryObject *FindIndexObject(const u32 key[3]);
bool GeometryObjectsRecorded();
uint64_t TextureObjectHash(u32 va, const u32 header[6]);
TextureObject *FindTextureObjectAt(uint64_t hash, u32 va, const u32 header[6]);
uint64_t StreamObjectHash(const u32 key[6]);
GeometryObject *FindStreamObjectAt(uint64_t hash, const u32 key[6]);
uint64_t IndexObjectHash(const u32 key[3]);
GeometryObject *FindIndexObjectAt(uint64_t hash, const u32 key[3]);
bool LookupTablesOn();
void PrefetchGeometryObject(const GeometryObject *o, bool index);
void PrefetchTextureObject(const TextureObject *o);
void PrefetchGeometryCopies(const GeometryObject *o, bool index);
void PrefetchCardsAt(u32 offset);
void PrefetchCardRange(u32 page, u32 pages);
bool GeometryObjectPooled(const GeometryObject *o);
u32 CardOffsetOfAddress(u32 address);
template <u32 kWords>
[[gnu::always_inline]] inline bool SameWords(const u32 *a, const u32 *b) {
  uint64_t diff = 0;
  u32 i = 0;
  for (; i + 2 <= kWords; i += 2) {
    uint64_t x, y;
    std::memcpy(&x, a + i, 8);
    std::memcpy(&y, b + i, 8);
    diff |= x ^ y;
  }
  if constexpr (kWords % 2 != 0)
    diff |= a[kWords - 1] ^ b[kWords - 1];
  return diff == 0;
}
struct DrawResources {
  TextureObject *slot[d3d::kTextureFetchSlots] = {};
  u32 mask = 0;
  u32 ib[3] = {};
  bool ib_valid = false;
  u32 vb_mask = 0;
  u32 vb[16][2] = {};
  u32 obj_mask = 0;
  GeometryObject *streams[16] = {};
  GeometryObject *index_obj = nullptr;
};
extern const DrawResources *g_draw_resources;
bool ResourceObjectsOn();

bool ShadowCasterCulledLocked(const u8 *device_state, const DrawCall &call);
u32 ShadowCullIndices();

struct ReplayConstants {
  const u8 *running = nullptr;
  uint64_t vs_set = 0, ps_set = 0;
  uint64_t *vs_dirty = nullptr, *ps_dirty = nullptr;
  uint64_t replay = 0;
  const u8 *const *groups = nullptr;
};
extern bool g_group_pointers_verify;
extern uint64_t g_group_pointer_reads, g_group_pointer_differ;

bool DrawStateLocked(const u8 *device_state, const DrawCall &call,
                     const ReplayConstants *replay = nullptr);

struct TileTwin {
  const u8 *device_b = nullptr;
  DrawCall call_b{};
  bool active = false;
  bool merged = false;
};
extern TileTwin g_tile_twin;
bool TileTwinMergeOn();

enum DrawField : u32 {
  kFieldFetch = 1u << 0,
  kFieldBools = 1u << 1,
  kFieldDest = 1u << 2,
  kFieldViewPackets = 1u << 3,
  kFieldMisc = 1u << 4,
  kField29C0 = 1u << 5,
  kFieldUnread = 1u << 6,
  kFieldPrivate = 1u << 7,
  kFieldDecl = 1u << 8,
  kFieldTail = 1u << 9,
  kFieldIndex = 1u << 10,
  kFieldTargets = 1u << 11,
  kFieldStreams = 1u << 12,
  kFieldTexWords = 1u << 13,
  kFieldScissor = 1u << 14,
  kFieldShaders = 1u << 15,
  kFieldPredication = 1u << 16,
  kFieldVertexFetch = 1u << 17,
  kFieldsAll = (1u << 18) - 1,
};
constexpr u32 kDeviceOwnDeclarationBegin = 0x2F98, kDeviceOwnDeclarationEnd = 0x2F98 + 52 + 15 * 12;
constexpr u32 FieldOfOffset(u32 at) {
  if (at < 0x480)
    return 0;
  if (at >= kDeviceOwnDeclarationBegin && at < kDeviceOwnDeclarationEnd)
    return kFieldDecl | kFieldTail;
  if (at < 0x6F0)
    return kFieldFetch;
  if (at < 0x780)
    return kFieldVertexFetch;
  if (at < 0x2780)
    return 0;
  if (at < 0x2880)
    return kFieldBools;
  if (at < 0x28C0)
    return kFieldDest;
  if (at < 0x2968)
    return kFieldViewPackets;
  if (at >= 0x29C0 && at < 0x29C4)
    return kField29C0;
  if (at < 0x2A80)
    return kFieldMisc;
  if (at < 0x2DF8)
    return kFieldUnread;
  if (at >= d3d::kDeviceOffsetVertexDeclaration && at < d3d::kDeviceOffsetVertexDeclaration + 4)
    return kFieldDecl;
  if (at < 0x2EF8)
    return kFieldPrivate;
  if (at < d3d::kDeviceOffsetIndexBuffer)
    return kFieldTail;
  if (at < d3d::kDeviceOffsetRenderTargets)
    return kFieldIndex;
  if (at < d3d::kDeviceOffsetStreamSources)
    return kFieldTargets;
  if (at < d3d::kDeviceOffsetTextures)
    return kFieldStreams;
  if (at < d3d::kDeviceOffsetTextures + 4 * d3d::kTextureFetchSlots)
    return kFieldTexWords;
  if (at < 0x317C)
    return kFieldTail;
  if (at < d3d::kDeviceOffsetPixelShader)
    return kFieldScissor;
  if (at < d3d::kDeviceOffsetVertexShader + 4)
    return kFieldShaders;
  if (at < d3d::kDeviceOffsetPredication)
    return kFieldTail;
  return kFieldPredication;
}
constexpr u32 FieldsOfRange(u32 at, u32 size) {
  u32 fields = 0;
  for (u32 w = at & ~3u; w < at + size; w += 4)
    fields |= FieldOfOffset(w);
  return fields;
}

struct ChainHint {
  uint64_t seq = 0;
  uint64_t changed[2] = {};
  u32 fields = kFieldsAll;
  uint64_t packet_key = 0;
  bool census_material_changed = false, census_material_met = false;
};
void PrefetchHostPacket(uint64_t key);
void InvalidateHostPacketsLocked();
extern ChainHint g_chain_hint;
struct alignas(64) ChainSeqCounter {
  uint64_t value = 1;
};
inline ChainSeqCounter g_chain_seq_counter;
inline uint64_t NextChainSeq() { return ++g_chain_seq_counter.value; }
constexpr u32 kChainHeadChunks = 30;
constexpr u32 kChainTailBegin = 10112;
constexpr u32 ChainChunkOf(u32 device_offset) {
  return device_offset < kChainTailBegin ? device_offset / 64 : kChainHeadChunks + (device_offset - kChainTailBegin) / 64;
}
struct ChainMask {
  uint64_t m[2] = {};
};
constexpr ChainMask ChainMaskOf(u32 first, u32 last) {
  ChainMask r{};
  for (u32 c = ChainChunkOf(first); c <= ChainChunkOf(last); ++c)
    r.m[c / 64] |= uint64_t(1) << (c % 64);
  return r;
}
struct ChainFieldTable {
  u32 f[128];
};
constexpr ChainFieldTable MakeChainFieldTable() {
  ChainFieldTable t{};
  for (u32 c = 0; c < 128; ++c) {
    const u32 at = c < kChainHeadChunks ? c * 64 : kChainTailBegin + (c - kChainHeadChunks) * 64;
    t.f[c] = at < d3d::kDeviceSnapshotSize ? FieldsOfRange(at, 64) : 0;
  }
  return t;
}
inline constexpr ChainFieldTable kChainFieldTable = MakeChainFieldTable();
inline u32 ChainFields(const uint64_t changed[2]) {
  u32 fields = 0;
  for (u32 w = 0; w < 2; ++w)
    for (uint64_t bits = changed[w]; bits; bits &= bits - 1)
      fields |= kChainFieldTable.f[w * 64 + u32(__builtin_ctzll(bits))];
  return fields;
}

template <u32 First, u32 Last>
inline bool ChainChanged(const ChainHint &h) {
  constexpr ChainMask m = ChainMaskOf(First, Last);
  static_assert(First <= Last && (Last < kChainTailBegin || First >= kChainTailBegin));
  return ((h.changed[0] & m.m[0]) | (h.changed[1] & m.m[1])) != 0;
}

struct ClearRect {
  i32 x1, y1, x2, y2;
};

void SetTilesLocked(const ClearRect *rects, u32 count);

u32 SetReplayPredicationLocked(u32 mask);

void ClearStateLocked(const u8 *device_state, u32 flags, const ClearRect *rect,
                      const float color[4], float depth, u32 stencil);

struct HostTexture;

void EnsureDepthWordsLocked(HostTexture &dest);
std::string DepthWordsCensusReport();
void DepthResolveReadLocked(HostTexture &dest, int path = 0);

void ResolveStateLocked(const u8 *device_state, u32 flags, const ClearRect *source_rect,
                        u32 dest_texture_va, const d3d::TextureFetchConstant *dest_format,
                        i32 dest_x, i32 dest_y, u32 dest_level, u32 dest_slice,
                        const float clear_color[4], float clear_depth, u32 clear_stencil);

constexpr u32 kResolveTargetWords = 8;
constexpr u32 kClearViewportOffset = d3d::kDeviceOffsetViewport;
static_assert(kClearViewportOffset + 16 <= d3d::kDeviceSnapshotSize);
void ReadClearViewport(const u8 *device_state, float viewport[4]);
void ClearTargetsLocked(const u32 *target_words, const float *viewport, u32 flags, const ClearRect *rect,
                        const float color[4], float depth, u32 stencil);
void ReadResolveTargets(const u8 *device_state, u32 targets[kResolveTargetWords]);
void ResolveTargetsLocked(const u32 *targets, u32 flags, const ClearRect *source_rect,
                          u32 dest_texture_va, const d3d::TextureFetchConstant *dest_format,
                          i32 dest_x, i32 dest_y, u32 dest_level, u32 dest_slice,
                          const float clear_color[4], float clear_depth, u32 clear_stencil);

bool ReadResolvedTextureLocked(u32 texture_va, u32 &width, u32 &height, std::vector<u32> &words);
bool ReadRenderTargetLocked(const u8 *device_state, u32 source, u32 &width, u32 &height,
                            std::vector<u32> &words);

PresentImage FrontBufferImageLocked(u32 texture_va);
PresentImage FrontBufferImageLocked(u32 texture_va, const i32 scaler[4]);
bool FrontBufferWrittenLocked(u32 texture_va);

void ForgetVertexDeclarationLocked(u32 declaration_va);
std::string RepeatCensusReport();

RENUT_SWITCH_HOT(UnleashedCensusOn, ::banjo::renut_gpu::kDsUnleashedCensusOn)
void NoteHookResource(u32 header, u8 kind);
void ForgetHookResource(u32 header);
void NoteResourceLock(u32 resource, u32 bytes);
void NoteCommandBufferRun(const void *recording, u32 draws, uint64_t swap);
std::string UnleashedCensusReport();
std::string FastCensusReport();
std::string FastDrawReport();
std::string TextureAnswersReport();
std::string CheckAheadReport();
RENUT_SWITCH_HOT(DrawKindsCensusOn, ::banjo::renut_gpu::kDsDrawKindsCensusOn)
void NoteDrawKind(uint64_t ticks);
void NoteDrawMerge(bool same_state, bool contiguous);
bool MergeDrawsOn();
bool MergeableShadersLocked(const u8 *device_state);
bool SortableShadersLocked(u32 vs_va, u32 ps_va);
bool ShaderSortableByHash(uint64_t hash, const ShaderCacheEntry *entry, bool pixel);
void CountMergedDraws(uint64_t draws, uint64_t ops);
std::string DrawKindsReport();
std::string DroppedDrawsReport();
std::string ActedCensusReport();
inline uint64_t RenderTicks() {
#if defined(__aarch64__)
  uint64_t t;
  asm volatile("mrs %0, cntpct_el0" : "=r"(t));
  return t;
#else
  return uint64_t(__builtin_ia32_rdtsc());
#endif
}
void InvalidateFastDrawLocked();
void ForgetBoundGraphicsStateLocked();
void InvalidateFastDrawForRecordLocked(const void *record);
u32 FastTextureMaskGuess();
void PrefetchTextureMemoLocked(u32 va, const d3d::TextureFetchConstant &fetch);
std::string WholeBuffersReport();
std::string ConvertReuseReport();

void AdvanceStreamCacheFrameLocked();

struct StreamCacheMemory {
  uint64_t pool_bytes = 0;
  uint64_t cached_bytes = 0;
  size_t streams = 0;
  size_t index_ranges = 0;
};
StreamCacheMemory StreamCacheMemoryLocked();

}
