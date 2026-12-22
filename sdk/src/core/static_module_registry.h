#pragma once

#include <atomic>
#include <cstddef>
#include <cstring>
#include <initializer_list>
#include <mutex>
#include <string_view>

namespace rex::platform::static_modules {

struct Entry {
  char name[64];
  std::atomic<void*> register_fn;
  std::atomic<void*> image_info_fn;
};

inline constexpr size_t kMaxEntries = 16;

struct Registry {
  Entry entries[kMaxEntries]{};
  std::atomic<size_t> count{0};
  std::mutex mutex;
};

inline Registry& Get() {
  static Registry registry;
  return registry;
}

enum class AddResult { kAdded, kUpdated, kBadName, kNoFunction, kFull };

inline AddResult Add(Registry& r, const char* name, void* register_fn, void* image_info_fn) {
  if (!name) return AddResult::kBadName;
  size_t len = 0;
  while (len < sizeof(Entry::name) && name[len]) ++len;
  if (len == 0 || len >= sizeof(Entry::name)) return AddResult::kBadName;
  if (!register_fn || !image_info_fn) return AddResult::kNoFunction;
  std::lock_guard<std::mutex> lock(r.mutex);
  const size_t n = r.count.load(std::memory_order_relaxed);
  for (size_t i = 0; i < n; ++i) {
    if (std::strcmp(r.entries[i].name, name) == 0) {
      r.entries[i].register_fn.store(register_fn, std::memory_order_release);
      r.entries[i].image_info_fn.store(image_info_fn, std::memory_order_release);
      return AddResult::kUpdated;
    }
  }
  if (n >= kMaxEntries) return AddResult::kFull;
  Entry& e = r.entries[n];
  std::memcpy(e.name, name, len + 1);
  e.register_fn.store(register_fn, std::memory_order_relaxed);
  e.image_info_fn.store(image_info_fn, std::memory_order_relaxed);
  r.count.store(n + 1, std::memory_order_release);
  return AddResult::kAdded;
}

inline const Entry* Find(const Registry& r, std::string_view file_name) {
  if (file_name.empty()) return nullptr;
  std::string_view stem = file_name;
  for (std::string_view ext : {std::string_view(".dll"), std::string_view(".so"), std::string_view(".nro")}) {
    if (stem.size() > ext.size() && stem.substr(stem.size() - ext.size()) == ext) {
      stem.remove_suffix(ext.size());
      break;
    }
  }
  const size_t n = r.count.load(std::memory_order_acquire);
  for (size_t i = 0; i < n && i < kMaxEntries; ++i) {
    const std::string_view name(r.entries[i].name);
    if (name == file_name || name == stem) return &r.entries[i];
  }
  return nullptr;
}

inline void* Symbol(const Entry* e, const char* symbol) {
  if (!e || !symbol) return nullptr;
  if (std::strcmp(symbol, "ReXModule_Register") == 0) return e->register_fn.load(std::memory_order_acquire);
  if (std::strcmp(symbol, "ReXModule_GetImageInfo") == 0) return e->image_info_fn.load(std::memory_order_acquire);
  return nullptr;
}

}
