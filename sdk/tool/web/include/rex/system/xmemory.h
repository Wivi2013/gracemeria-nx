// The browser recompiler's guest memory: only the loaded XEX image lives in it, so it holds 64 MB blocks made on first
// use instead of the runtime's 4 GB of address space, which a 32-bit WebAssembly program cannot reserve.
#pragma once

#include <cstdint>
#include <map>
#include <memory>

namespace rex::memory {

enum MemoryAllocationFlag : uint32_t {
  kMemoryAllocationReserve = 1 << 0,
  kMemoryAllocationCommit = 1 << 1,
};

enum MemoryProtectFlag : uint32_t {
  kMemoryProtectRead = 1 << 0,
  kMemoryProtectWrite = 1 << 1,
  kMemoryProtectNoAccess = 0,
};

class BaseHeap {
 public:
  explicit BaseHeap(uint32_t page_size) : page_size_(page_size) {}
  uint32_t page_size() const { return page_size_; }
  bool AllocFixed(uint32_t address, uint32_t size, uint32_t alignment, uint32_t type, uint32_t protect);
  bool Decommit(uint32_t, uint32_t) { return true; }
  bool Release(uint32_t) { return true; }
  bool Protect(uint32_t, uint32_t, uint32_t) { return true; }
  void Reset() {}

 private:
  uint32_t page_size_;
};

class Memory {
 public:
  static constexpr uint32_t kBlockSize = 64u << 20;

  template <typename T = uint8_t*>
  T TranslateVirtual(uint32_t address) const {
    auto& block = blocks_[address / kBlockSize];
    if (!block) {
      block = std::make_unique<uint8_t[]>(kBlockSize);
    }
    return reinterpret_cast<T>(block.get() + address % kBlockSize);
  }

  BaseHeap* LookupHeap(uint32_t address) const {
    // The Xbox 360's pages: 64 KB at 0x40000000-0x8FFFFFFF, 4 KB elsewhere in the virtual ranges
    return address >= 0x40000000 && address < 0x90000000 ? &large_pages_ : &small_pages_;
  }

  uint32_t FunctionTableBaseIn(uint32_t, uint32_t) const { return 0; }

 private:
  mutable std::map<uint32_t, std::unique_ptr<uint8_t[]>> blocks_;
  mutable BaseHeap large_pages_{64 * 1024};
  mutable BaseHeap small_pages_{4 * 1024};
};

inline bool BaseHeap::AllocFixed(uint32_t address, uint32_t size, uint32_t, uint32_t, uint32_t) {
  return size && uint64_t(address % Memory::kBlockSize) + size <= Memory::kBlockSize;
}

}  // namespace rex::memory
