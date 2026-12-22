#pragma once
#include <cstddef>
#include <cstdint>

namespace rex::kernel_exact {

constexpr uint8_t kMaxSuspendCount = 0x7F;
constexpr bool SuspendAllowed(uint8_t previous) {
  return previous < kMaxSuspendCount;
}

inline bool HasDuplicatePointer(const void *const *objects, size_t count) {
  for (size_t i = 0; i < count; ++i)
    for (size_t j = i + 1; j < count; ++j)
      if (objects[i] == objects[j])
        return true;
  return false;
}
constexpr size_t kMaxWaitObjects = 64;

constexpr uint32_t PageBase(uint32_t address, uint32_t page_size) {
  return page_size ? address & ~(page_size - 1u) : address;
}

constexpr size_t XexHeaderPatchLength(uint32_t descriptor_size, size_t info_offset, size_t bytes_to_header_end,
                                      uint32_t first_compressed_len, bool whole_list) {
  constexpr size_t kEntryHeader = 12;
  if (bytes_to_header_end < kEntryHeader)
    return 0;
  if (!whole_list) {
    const size_t first = size_t(first_compressed_len) + kEntryHeader;
    return first <= bytes_to_header_end ? first : bytes_to_header_end;
  }
  if (descriptor_size < info_offset + kEntryHeader)
    return 0;
  const size_t list = size_t(descriptor_size) - info_offset;
  return list < bytes_to_header_end ? list : bytes_to_header_end;
}

constexpr bool DeltaEntryFits(size_t entry_offset, size_t patch_len, uint32_t old_addr, uint32_t new_addr,
                              uint32_t length, uint32_t compressed_len, size_t dest_size) {
  constexpr size_t kEntryHeader = 12;
  if (entry_offset > patch_len || patch_len - entry_offset < kEntryHeader)
    return false;
  if (compressed_len > 1 && patch_len - entry_offset - kEntryHeader < compressed_len)
    return false;
  if (uint64_t(new_addr) + length > dest_size)
    return false;
  if (compressed_len >= 1 && uint64_t(old_addr) + length > dest_size)
    return false;
  return true;
}

}
