#pragma once

#include <cstddef>
#include <cstdint>
#include <vector>
#include <memory>
#include <mutex>

#include <plume_render_interface.h>

#include "renut_engine/gpu/d3d/d3d.h"
#include "renut_engine/gpu/guest/guest_records.h"
#include "renut_engine/gpu/render/fetch_filters.h"
#include "renut_engine/gpu/render/vertex_format.h"
#include "shader_cache.h"

namespace renut::gpu {

constexpr u32 kCommonD3DCreated = 0x100000;

struct VertexDeclarationRecord {
  d3d::Shader x360;

  be_u32 guest_count = 0;
  be_u32 guest_max_stream = 0;
  u8 guest_streams[16] = {};
  be_u32 guest_48 = 0;
  GuestVertexElement guest_elements[64];

  RecordKind kind = RecordKind::VertexDeclaration;
  u32 self_va = 0;

  uint64_t layout_hash = 0;
  u8 stream_order[kMaxVertexStreams] = {};
  u8 stream_count = 0;
  std::vector<GuestVertexElement> elements;
  HostVertexLayout layout;
};
static_assert(offsetof(VertexDeclarationRecord, guest_count) == 24 &&
              offsetof(VertexDeclarationRecord, guest_elements) == 52);

struct ShaderRecord {
  d3d::Shader x360;

  RecordKind kind = RecordKind::VertexShader;
  u32 self_va = 0;

  uint64_t hash = 0;
  const ShaderCacheEntry *entry = nullptr;
  std::vector<uint8_t> container;
  u32 fetch_3d_mask = 0;
  plume::RenderShader *host = nullptr;
  std::shared_ptr<VertexDeclarationRecord> bound_declaration;
  std::unique_ptr<VertexDeclarationRecord> fetch_declaration;
  bool fetch_declaration_built = false;
  bool export_only = false;
  struct DrawSummary {
    const u32 *used = nullptr;
    uint64_t groups = 0;
    u32 used_words[8] = {};
    const void *literal_runs = nullptr;
    uint32_t bytes = 0;
    bool exports = false;
    bool bound_fetches = false;
    bool composite = false;
    bool smaa_only = false;
    bool skin_once = false;
    bool known = false;
    bool has_literals = false;
    int8_t reads_vertex_id = -1;
    u32 valid[8] = {};
    u32 vs_input_locations = ~0u;
  };
  mutable DrawSummary draw_summary;
  mutable u32 bool_spec_mask[8] = {};
  mutable bool bool_spec_read = false;

  u32 bound_strides[d3d::kMaxStreams] = {};
  u32 applied_binding = 0;
  u32 fetch_strides[d3d::kMaxStreams] = {};

  std::mutex host_mutex;

  FetchFilterOverrides fetch_filters;

  bool pixel() const { return kind == RecordKind::PixelShader; }
};

ShaderRecord *FindShaderLocked(u32 shader_va, RecordKind kind);
void PrefetchShaderLocked(u32 shader_va, RecordKind kind);
void PrefetchShaderRecordLocked(u32 shader_va, RecordKind kind);
void PrefetchShaderRecordAt(u32 shader_va);
void PrefetchShaderBehind(u32 shader_va);

void ReleaseGuestShaderLocked(u32 shader_va);

bool InPlaceShaderEntry(u32 shader_va, RecordKind kind, const ShaderCacheEntry **entry);
void ForgetInPlaceShader(u32 shader_va);
void NoteInPlaceShader(u32 shader_va, RecordKind kind, const ShaderCacheEntry *entry);

void BuildDeclarationLayout(VertexDeclarationRecord &declaration);

const VertexDeclarationRecord *ShaderFetchDeclarationLocked(ShaderRecord &vs);

const VertexDeclarationRecord *DeclarationWithShaderInputsLocked(const VertexDeclarationRecord *declaration,
                                                                 ShaderRecord &vs);

plume::RenderShader *GetHostShader(ShaderRecord *shader);
[[gnu::always_inline]] inline plume::RenderShader *HostShaderOf(ShaderRecord *shader) {
  if (shader && shader->entry)
    if (plume::RenderShader *host = shader->host)
      return host;
  return GetHostShader(shader);
}

void DestroyShaderRecord(ShaderRecord *shader);
void DestroyVertexDeclarationRecord(VertexDeclarationRecord *declaration);

}
