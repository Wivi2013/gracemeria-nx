#pragma once

#include <cstddef>
#include <cstring>
#include <new>
#include <type_traits>
#include <utility>

#include <rex/system/kernel_state.h>
#include <rex/types.h>

namespace renut::gpu {

enum class RecordKind : u32 {
  VertexShader,
  PixelShader,
  VertexDeclaration,
  Texture,
  Surface,
  VertexBuffer,
  IndexBuffer,
};

namespace records {

bool Init();

void *AllocRaw(size_t size);
void FreeRaw(void *host);
void Register(u32 guest_va, RecordKind kind);
void Unregister(u32 guest_va);
bool Lookup(u32 guest_va, RecordKind *out_kind);
uint64_t Generation();

void MarkOwned(u32 guest_va, bool owned);
int OwnedFast(u32 guest_va);
int OursFast(u32 guest_va);

u32 AllocPhysicalBlock(u32 size, bool quiet = false);
bool ReserveEarlyBlocks(u32 size);
void PrepareBeforeGame();

}

template <typename T, typename... Args>
T *CreateRecord(RecordKind kind, Args &&...args) {
  static_assert(std::is_destructible_v<T>);
  void *host = records::AllocRaw(sizeof(T));
  if (!host)
    return nullptr;
  std::memset(host, 0, sizeof(T));
  T *record = new (host) T(std::forward<Args>(args)...);
  record->kind = kind;
  record->self_va = REX_KERNEL_MEMORY()->HostToGuestVirtual(host);
  records::Register(record->self_va, kind);
  return record;
}

template <typename T>
void DestroyRecord(T *record) {
  if (!record)
    return;
  records::Unregister(record->self_va);
  record->~T();
  records::FreeRaw(record);
}

template <typename T>
T *FindRecord(u32 guest_va, RecordKind kind) {
  RecordKind found;
  if (!guest_va || !records::Lookup(guest_va, &found) || found != kind)
    return nullptr;
  return REX_KERNEL_MEMORY()->TranslateVirtual<T *>(guest_va);
}

}
