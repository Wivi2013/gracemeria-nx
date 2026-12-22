/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2013 Ben Vanik. All rights reserved.                             *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 *
 * @modified    Tom Clay, 2026 - Adapted for ReXGlue runtime
 */

#include <rex/filesystem/devices/host_path_device.h>
#include <rex/filesystem/devices/host_path_entry.h>
#include <rex/filesystem/devices/host_path_file.h>
#include <rex/filesystem/cache_id_rule.h>
#include "startup_trace.h"

#include <algorithm>
#include <atomic>
#include <cstring>
#include <map>
#include <memory>
#include <mutex>
#include <new>
#include <string>
#include <unordered_map>
#include <vector>

#include <rex/cvar.h>
#include <rex/logging.h>
#include <rex/platform.h>
#include <rex/string.h>

REXCVAR_DEFINE_INT32(masseffect_io_window_kb, 256, "Filesystem",
                     "Read-ahead per file, in KB (0 = off). Read-only data only.");
REXCVAR_DEFINE_BOOL(fnv_io_bink_read_ahead, true, "Filesystem",
                    "A read-only Bink movie (.bik) reads ahead at least 512 KB (masseffect_io_window_kb above 0; "
                    "FNV-NX / f3-nx). false: the window every file has");

REXCVAR_DEFINE_INT32(masseffect_io_windows_max, 16, "Filesystem",
                     "Maximum number of files with read-ahead at the same time.");

REXCVAR_DEFINE_INT32(masseffect_io_chunk_mb, 4, "Filesystem",
                     "Splits large direct reads into pieces of this many MB (0 = in a single call).");

REXCVAR_DEFINE_INT32(masseffect_io_cache_mb, 0, "Filesystem",
                     "RAM cache of what was already read from disk, in MB (0 = off). Read-only data "
                     "only. The game rereads the same data over and over.");

REXCVAR_DEFINE_BOOL(io_cache_id_absolute, true, "Filesystem",
                    "The read caches key a file by its absolute path (its device's mount path included), so the same "
                    "name in two devices (every DLC package's catalog files) is two files. false: the path within the "
                    "device, as before (a read could be answered with another package's bytes)")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);

REXCVAR_DEFINE_INT32(masseffect_io_ranges_mb, 64, "Filesystem",
                     "Cache of reads by exact range, total cap in MB (0 = off). 64 = the measured "
                     "footprint of a session (56.6 MB) without evictions; more buys nothing.");

REXCVAR_DEFINE_INT32(masseffect_io_ranges_min_kb, 256, "Filesystem",
                     "Only reads of this many KB or more are cached. 256 = the point where the simulation "
                     "stops gaining (with 128 evictions go up and hits go down).");

REXCVAR_DEFINE_INT32(masseffect_io_ranges_min_mb, 0, "Filesystem",
                     "OBSOLETE (build 131): use masseffect_io_ranges_min_kb. If it is > 0 it takes precedence over the KB one.");

REXCVAR_DEFINE_INT32(rex_io_ranges_auto_off_mb, 128, "Filesystem",
                     "The range cache switches itself off (and frees its memory) when this many MB have gone in without "
                     "a single hit; 0 never");

REXCVAR_DEFINE_INT32(masseffect_io_ranges_max_mb, 12, "Filesystem",
                     "No entry of the range cache exceeds this many MB.");

namespace rex::filesystem {

namespace {
std::atomic<uint64_t> g_hits{0};
std::atomic<uint64_t> g_filled{0};
std::atomic<uint64_t> g_direct{0};
std::atomic<uint64_t> g_bytes_ram{0};
std::atomic<int64_t> g_live_windows{0};

constexpr size_t kSubmissionMaxFraction = 4;

constexpr size_t kBlockCache = 256 * 1024;

struct BlockCache {
  std::vector<uint8_t> data;
  uint64_t usage = 0;
};

std::mutex g_cache_mutex;
std::unordered_map<uint64_t, BlockCache> g_cache;
std::map<uint64_t, uint64_t> g_cache_lru;
std::unordered_map<std::string, uint32_t> g_cache_ids;
uint64_t g_cache_bytes = 0;
uint64_t g_cache_usage = 0;
uint64_t g_cache_hits = 0;
uint64_t g_cache_failures = 0;
uint64_t g_cache_bytes_served = 0;
uint64_t g_cache_bytes_disk = 0;
uint64_t g_cache_evicted = 0;
uint64_t g_cache_report = 0;
bool g_cache_no_memory = false;

uint32_t IdOfPath(const std::string& path) {
  std::lock_guard lock(g_cache_mutex);
  const auto [it, new_value] = g_cache_ids.try_emplace(path, uint32_t(g_cache_ids.size() + 1));
  return it->second;
}

void TouchBlock(uint64_t key, BlockCache& block) {
  if (block.usage) {
    g_cache_lru.erase(block.usage);
  }
  block.usage = ++g_cache_usage;
  g_cache_lru[block.usage] = key;
}

void PruneCache(size_t limit) {
  while (g_cache_bytes > limit && !g_cache_lru.empty()) {
    const auto old = g_cache_lru.begin();
    const auto it = g_cache.find(old->second);
    if (it != g_cache.end()) {
      g_cache_bytes -= it->second.data.size();
      g_cache.erase(it);
      ++g_cache_evicted;
    }
    g_cache_lru.erase(old);
  }
}

bool ReadWithCache(FileHandle* fh, uint32_t id, std::span<uint8_t> buffer, size_t byte_offset,
                  size_t* out_bytes_read) {
  const size_t limit = static_cast<size_t>(REXCVAR_GET(masseffect_io_cache_mb)) * 1024u * 1024u;
  const size_t request = buffer.size();
  if (!limit || !request || !id || g_cache_no_memory) {
    return false;
  }
  const uint64_t first = byte_offset / kBlockCache;
  const uint64_t last = (byte_offset + request - 1) / kBlockCache;
  if ((last - first + 1) * kBlockCache > limit / 2) {
    return false;
  }

  std::lock_guard lock(g_cache_mutex);
  size_t copied = 0;
  for (uint64_t b = first; b <= last; ++b) {
    const uint64_t key = (static_cast<uint64_t>(id) << 32) | b;
    auto it = g_cache.find(key);
    if (it == g_cache.end()) {
      uint64_t end = b;
      while (end < last && !g_cache.count((static_cast<uint64_t>(id) << 32) | (end + 1))) {
        ++end;
      }
      const size_t span = static_cast<size_t>(end - b + 1) * kBlockCache;
      size_t read = 0;
      try {
        std::vector<uint8_t> tmp(span);
        const int32_t chunk_mb = REXCVAR_GET(masseffect_io_chunk_mb);
        const size_t chunk = chunk_mb > 0 ? static_cast<size_t>(chunk_mb) * 1024u * 1024u : span;
        while (read < span) {
          size_t n = 0;
          const size_t requests = std::min(chunk, span - read);
          if (!fh->Read(b * kBlockCache + read, tmp.data() + read, requests, &n)) {
            if (read == 0) {
              return false;
            }
            break;
          }
          if (n == 0) {
            break;
          }
          read += n;
        }
        ++g_cache_failures;
        g_cache_bytes_disk += read;
        for (uint64_t k = b; k <= end; ++k) {
          const size_t from = static_cast<size_t>(k - b) * kBlockCache;
          if (from >= read) {
            break;
          }
          const size_t n = std::min(kBlockCache, read - from);
          const uint64_t ck = (static_cast<uint64_t>(id) << 32) | k;
          BlockCache& new_value = g_cache[ck];
          new_value.data.assign(tmp.begin() + from, tmp.begin() + from + n);
          g_cache_bytes += n;
          TouchBlock(ck, new_value);
        }
      } catch (const std::bad_alloc&) {
        const uint64_t had = g_cache_bytes >> 20;
        g_cache_no_memory = true;
        g_cache.clear();
        g_cache_lru.clear();
        g_cache_bytes = 0;
        REXLOG_WARN("[io] RAM cache: out of memory, switching it off (it was at {} MB). The game keeps reading "
                    "from disk as before",
                    had);
        return false;
      }
      PruneCache(limit);
      it = g_cache.find(key);
      if (it == g_cache.end()) {
        break;
      }
    } else {
      ++g_cache_hits;
      TouchBlock(key, it->second);
    }
    const size_t inside = byte_offset + copied - static_cast<size_t>(b * kBlockCache);
    if (inside >= it->second.data.size()) {
      break;
    }
    const size_t n = std::min(it->second.data.size() - inside, request - copied);
    std::memcpy(buffer.data() + copied, it->second.data.data() + inside, n);
    copied += n;
    if (it->second.data.size() < kBlockCache) {
      break;
    }
  }
  g_cache_bytes_served += copied;
  *out_bytes_read = copied;

  const uint64_t laps = g_cache_hits + g_cache_failures;
  if (laps >= g_cache_report + 200) {
    g_cache_report = laps;
    REXLOG_INFO("[io] RAM cache: {} blocks ({} MB of {}), {} served from RAM and {} from disk "
                "({:.1f} % hits); {:.1f} MB delivered, {:.1f} read from the SD, {} blocks "
                "evicted",
                g_cache.size(), g_cache_bytes >> 20, REXCVAR_GET(masseffect_io_cache_mb), g_cache_hits,
                g_cache_failures, laps ? 100.0 * double(g_cache_hits) / double(laps) : 0.0,
                double(g_cache_bytes_served) / 1048576.0, double(g_cache_bytes_disk) / 1048576.0,
                g_cache_evicted);
  }
  return true;
}

struct RangeEntry {
  uint32_t id = 0;
  uint64_t displacement = 0;
  uint32_t request = 0;
  std::shared_ptr<const std::vector<uint8_t>> data;
  uint64_t usage = 0;
};

std::mutex g_ranges_mutex;
std::vector<RangeEntry> g_ranges;
uint64_t g_ranges_usage = 0;
uint64_t g_ranges_bytes = 0;
bool g_ranges_no_memory = false;
uint64_t g_ranges_stored = 0;

std::atomic<uint64_t> g_ranges_hits{0};
std::atomic<uint64_t> g_ranges_failures{0};
std::atomic<uint64_t> g_ranges_bytes_ram{0};
std::atomic<uint64_t> g_ranges_bytes_disk{0};
std::atomic<uint64_t> g_ranges_evictions{0};
std::atomic<uint64_t> g_ranges_inputs{0};
std::atomic<uint64_t> g_ranges_bytes_live{0};
std::atomic<uint64_t> g_low_ranges_floor{0};
std::atomic<uint64_t> g_ranges_over_ceiling{0};
std::atomic<uint64_t> g_sequential_ranges{0};
std::atomic<uint64_t> g_sequential_ranges_mb{0};

std::unordered_map<uint32_t, uint64_t> g_last_ranges_end;

int64_t FloorBytes() {
  const int64_t old_mb = REXCVAR_GET(masseffect_io_ranges_min_mb);
  if (old_mb > 0) {
    return old_mb * 1024 * 1024;
  }
  return int64_t(REXCVAR_GET(masseffect_io_ranges_min_kb)) * 1024;
}

bool EligibleRange(size_t request) {
  const int64_t cap = int64_t(REXCVAR_GET(masseffect_io_ranges_mb)) * 1024 * 1024;
  if (cap <= 0) {
    return false;
  }
  const int64_t ceiling = int64_t(REXCVAR_GET(masseffect_io_ranges_max_mb)) * 1024 * 1024;
  if (int64_t(request) < FloorBytes()) {
    g_low_ranges_floor.fetch_add(1, std::memory_order_relaxed);
    return false;
  }
  if (int64_t(request) > ceiling || int64_t(request) > cap) {
    g_ranges_over_ceiling.fetch_add(1, std::memory_order_relaxed);
    return false;
  }
  return true;
}

constexpr uint64_t kMinSweep = uint64_t(4) << 20;

bool IsSweepAndNote(uint32_t id, uint64_t displacement, uint32_t request) {
  auto it = g_last_ranges_end.find(id);
  const bool followed = it != g_last_ranges_end.end() && it->second == displacement;
  g_last_ranges_end[id] = displacement + request;
  return followed && request >= kMinSweep;
}

std::shared_ptr<const std::vector<uint8_t>> SearchRange(uint32_t id, uint64_t displacement,
                                                        uint32_t request) {
  std::lock_guard lock(g_ranges_mutex);
  for (auto& e : g_ranges) {
    if (e.id == id && e.displacement == displacement && e.request == request) {
      e.usage = ++g_ranges_usage;
      return e.data;
    }
  }
  return nullptr;
}

void SaveRange(uint32_t id, uint64_t displacement, uint32_t request, const uint8_t* data,
                  size_t bytes) {
  if (!bytes) {
    return;
  }
  {
    std::lock_guard lock(g_ranges_mutex);
    if (g_ranges_no_memory) {
      return;
    }
    static const uint64_t auto_off = uint64_t(std::max(0, int(REXCVAR_GET(rex_io_ranges_auto_off_mb)))) << 20;
    if (auto_off && g_ranges_stored >= auto_off && g_ranges_hits.load(std::memory_order_relaxed) == 0) {
      const uint64_t had = g_ranges_bytes >> 20;
      g_ranges_no_memory = true;
      g_ranges.clear();
      g_ranges_bytes = 0;
      g_ranges_inputs.store(0, std::memory_order_relaxed);
      g_ranges_bytes_live.store(0, std::memory_order_relaxed);
      REXLOG_INFO("[io] range cache: no hit in {} MB stored, switched off ({} MB freed; rex_io_ranges_auto_off_mb)",
                  g_ranges_stored >> 20, had);
      return;
    }
    if (IsSweepAndNote(id, displacement, request)) {
      g_sequential_ranges.fetch_add(1, std::memory_order_relaxed);
      g_sequential_ranges_mb.fetch_add(bytes, std::memory_order_relaxed);
      return;
    }
  }

  std::shared_ptr<std::vector<uint8_t>> copy;
  try {
    copy = std::make_shared<std::vector<uint8_t>>(data, data + bytes);
  } catch (const std::bad_alloc&) {
    uint64_t had = 0;
    {
      std::lock_guard lock(g_ranges_mutex);
      had = g_ranges_bytes >> 20;
      g_ranges_no_memory = true;
      g_ranges.clear();
      g_ranges_bytes = 0;
    }
    g_ranges_inputs.store(0, std::memory_order_relaxed);
    g_ranges_bytes_live.store(0, std::memory_order_relaxed);
    REXLOG_WARN("[io] range cache: out of memory, switching it off (it was at {} MB). The game keeps reading "
                "from disk as before",
                had);
    return;
  }

  const size_t cap = size_t(REXCVAR_GET(masseffect_io_ranges_mb)) * 1024u * 1024u;
  std::lock_guard lock(g_ranges_mutex);
  for (const auto& e : g_ranges) {
    if (e.id == id && e.displacement == displacement && e.request == request) {
      return;
    }
  }
  RangeEntry& new_entry = g_ranges.emplace_back();
  new_entry.id = id;
  new_entry.displacement = displacement;
  new_entry.request = request;
  new_entry.data = std::move(copy);
  new_entry.usage = ++g_ranges_usage;
  g_ranges_bytes += bytes;
  g_ranges_stored += bytes;

  while (g_ranges_bytes > cap && g_ranges.size() > 1) {
    size_t old = 0;
    for (size_t i = 1; i < g_ranges.size(); ++i) {
      if (g_ranges[i].usage < g_ranges[old].usage) {
        old = i;
      }
    }
    g_ranges_bytes -= g_ranges[old].data->size();
    g_ranges.erase(g_ranges.begin() + static_cast<ptrdiff_t>(old));
    g_ranges_evictions.fetch_add(1, std::memory_order_relaxed);
  }
  g_ranges_inputs.store(g_ranges.size(), std::memory_order_relaxed);
  g_ranges_bytes_live.store(g_ranges_bytes, std::memory_order_relaxed);
}
}

uint64_t TrimRangeCache(uint64_t keep_bytes) {
  std::vector<std::shared_ptr<const std::vector<uint8_t>>> gone;
  uint64_t freed = 0;
  {
    std::lock_guard lock(g_ranges_mutex);
    while (g_ranges_bytes > keep_bytes && !g_ranges.empty()) {
      size_t old = 0;
      for (size_t i = 1; i < g_ranges.size(); ++i)
        if (g_ranges[i].usage < g_ranges[old].usage) old = i;
      const uint64_t bytes = g_ranges[old].data ? g_ranges[old].data->size() : 0;
      g_ranges_bytes -= std::min<uint64_t>(bytes, g_ranges_bytes);
      freed += bytes;
      gone.push_back(std::move(g_ranges[old].data));
      g_ranges.erase(g_ranges.begin() + long(old));
    }
    g_ranges_inputs.store(g_ranges.size(), std::memory_order_relaxed);
    g_ranges_bytes_live.store(g_ranges_bytes, std::memory_order_relaxed);
  }
  return freed;
}

StatsRanges ReadStatsRanges() {
  StatsRanges e;
  e.hits = g_ranges_hits.load(std::memory_order_relaxed);
  e.failures = g_ranges_failures.load(std::memory_order_relaxed);
  e.bytes_ram = g_ranges_bytes_ram.load(std::memory_order_relaxed);
  e.bytes_disk = g_ranges_bytes_disk.load(std::memory_order_relaxed);
  e.inputs = g_ranges_inputs.load(std::memory_order_relaxed);
  e.bytes_live = g_ranges_bytes_live.load(std::memory_order_relaxed);
  e.cap_drops = g_ranges_evictions.load(std::memory_order_relaxed);
  e.low_floor = g_low_ranges_floor.load(std::memory_order_relaxed);
  e.over_ceiling = g_ranges_over_ceiling.load(std::memory_order_relaxed);
  e.sequential = g_sequential_ranges.load(std::memory_order_relaxed);
  e.sequential_bytes = g_sequential_ranges_mb.load(std::memory_order_relaxed);
  e.floor_kb = uint64_t(FloorBytes() / 1024);
  const int32_t cap = REXCVAR_GET(masseffect_io_ranges_mb);
  e.cap_mb = cap > 0 ? uint64_t(cap) : 0;
  {
    std::lock_guard lock(g_ranges_mutex);
    e.no_memory = g_ranges_no_memory;
  }
  return e;
}

StatsWindow ReadStatsWindow() {
  StatsWindow e;
  e.hits = g_hits.load(std::memory_order_relaxed);
  e.filled = g_filled.load(std::memory_order_relaxed);
  e.direct = g_direct.load(std::memory_order_relaxed);
  e.bytes_ram = g_bytes_ram.load(std::memory_order_relaxed);
  int64_t live = g_live_windows.load(std::memory_order_relaxed);
  e.live_windows = live > 0 ? static_cast<uint64_t>(live) : 0;
  return e;
}

HostPathFile::HostPathFile(uint32_t file_access, HostPathEntry* entry,
                           std::unique_ptr<rex::filesystem::FileHandle> file_handle)
    : File(file_access, entry), file_handle_(std::move(file_handle)) {
  int32_t kb = REXCVAR_GET(masseffect_io_window_kb);
  const bool wants_write =
      (file_access & (FileAccess::kGenericWrite | FileAccess::kFileWriteData |
                      FileAccess::kFileAppendData | FileAccess::kGenericAll)) != 0;
  static const bool bink_read_ahead = REXCVAR_GET(fnv_io_bink_read_ahead);
  if (bink_read_ahead && kb > 0 && kb < 512 && file_handle_ && entry && entry->is_read_only() && !wants_write) {
    const auto& name = entry->name();
    if (name.size() >= 4 && rex::string::compare_case(name.c_str() + name.size() - 4, ".bik") == 0) {
      kb = 512;
    }
  }
  if (file_handle_ && entry && entry->is_read_only() && !wants_write &&
      (REXCVAR_GET(masseffect_io_cache_mb) > 0 || REXCVAR_GET(masseffect_io_ranges_mb) > 0)) {
    static const bool absolute = REXCVAR_GET(io_cache_id_absolute);
    cache_id_ = IdOfPath(::rex::filesystem::CacheIdKey(absolute, entry->path(), entry->absolute_path()));
  }
  if (file_handle_ && entry && entry->is_read_only() && !wants_write) {
    trace_tag_ = startup_trace::OnOpen(static_cast<HostPathDevice*>(entry->device()), entry->path());
  }
  if (file_handle_ && kb > 0 && entry && entry->is_read_only() && !wants_write) {
    const int64_t max = REXCVAR_GET(masseffect_io_windows_max);
    if (g_live_windows.fetch_add(1, std::memory_order_relaxed) < max) {
      window_size_ = static_cast<size_t>(kb) * 1024u;
      active_window_ = true;
      counted_window_ = true;
    } else {
      g_live_windows.fetch_sub(1, std::memory_order_relaxed);
    }
  }
}

HostPathFile::~HostPathFile() {
  if (counted_window_) {
    g_live_windows.fetch_sub(1, std::memory_order_relaxed);
  }
  const bool wants_write =
      (file_access() & (FileAccess::kGenericWrite | FileAccess::kFileWriteData |
                        FileAccess::kFileAppendData | FileAccess::kGenericAll)) != 0;
  if (file_handle_ && entry() && entry()->is_read_only() && !wants_write) {
    static_cast<HostPathEntry*>(entry())->Park(std::move(file_handle_));
  }
}

void HostPathFile::Destroy() {
  rex::filesystem::Entry* const closing = entry();
  const bool remove = closing && closing->delete_on_close();
  delete this;
  if (remove) closing->Delete();
}

X_STATUS HostPathFile::Flush() {
  if (!file_handle_) {
    return X_STATUS_SUCCESS;
  }
  file_handle_->Flush();
  return X_STATUS_SUCCESS;
}

X_STATUS HostPathFile::Rename(const std::filesystem::path& file_path) {
#if REX_PLATFORM_SWITCH
  if (file_handle_) {
    file_handle_.reset();
    const X_STATUS status = entry()->Rename(file_path);
    auto* host_entry = static_cast<HostPathEntry*>(entry());
    file_handle_ = rex::filesystem::FileHandle::OpenExisting(
        host_entry->host_path(), file_access(),
        static_cast<HostPathDevice*>(host_entry->device())->allow_share_delete());
    if (!file_handle_) {
      REXFS_ERROR("HostPathFile::Rename: could not reopen '{}' after rename",
                  rex::path_to_utf8(host_entry->host_path()));
    }
    return status;
  }
#endif
  return entry()->Rename(file_path);
}

bool HostPathFile::FillWindow(size_t byte_offset, size_t request, std::span<uint8_t> buffer,
                                   size_t* out_bytes_read, X_STATUS* out_status) {
  if (window_.size() != window_size_) {
    window_.resize(window_size_);
  }

  size_t read = 0;
  ++filled_window_;
  g_filled.fetch_add(1, std::memory_order_relaxed);
  if (!file_handle_->Read(byte_offset, window_.data(), window_size_, &read)) {
    window_bytes_ = 0;
    active_window_ = false;
    window_.clear();
    window_.shrink_to_fit();
    return false;
  }

  window_start_ = byte_offset;
  window_bytes_ = read;

  if (read < request) {
    if (++short_window_ >= 4) {
      active_window_ = false;
      window_bytes_ = 0;
      window_.clear();
      window_.shrink_to_fit();
    }
    return false;
  }
  short_window_ = 0;

  std::memcpy(buffer.data(), window_.data(), request);
  *out_bytes_read = request;
  *out_status = X_STATUS_SUCCESS;
  g_bytes_ram.fetch_add(request, std::memory_order_relaxed);
  return true;
}

X_STATUS HostPathFile::DirectRead(std::span<uint8_t> buffer, size_t byte_offset,
                                   size_t* out_bytes_read) {
  const size_t request = buffer.size();
  const int32_t chunk_mb = REXCVAR_GET(masseffect_io_chunk_mb);
  const size_t chunk = chunk_mb > 0 ? static_cast<size_t>(chunk_mb) * 1024u * 1024u : 0;

  if (!chunk || request <= chunk) {
    if (file_handle_->Read(byte_offset, buffer.data(), request, out_bytes_read)) {
      return X_STATUS_SUCCESS;
    }
    *out_bytes_read = 0;
    return X_STATUS_END_OF_FILE;
  }

  size_t total = 0;
  while (total < request) {
    const size_t n = std::min(chunk, request - total);
    size_t read = 0;
    if (!file_handle_->Read(byte_offset + total, buffer.data() + total, n, &read)) {
      if (total == 0) {
        *out_bytes_read = 0;
        return X_STATUS_END_OF_FILE;
      }
      break;
    }
    if (read == 0) {
      break;
    }
    total += read;
  }

  *out_bytes_read = total;
  return X_STATUS_SUCCESS;
}

X_STATUS HostPathFile::ReadSync(std::span<uint8_t> buffer, size_t byte_offset,
                                size_t* out_bytes_read) {
  if (!file_handle_) {
    return X_STATUS_FILE_IS_A_DIRECTORY;
  }
  if (!(file_access_ & (FileAccess::kGenericRead | FileAccess::kFileReadData))) {
    return X_STATUS_ACCESS_DENIED;
  }

  const size_t request = buffer.size();
  if (trace_tag_ && startup_trace::OnRead(trace_tag_, byte_offset, buffer, out_bytes_read)) {
    if (startup_trace::VerifyEnabled()) {
      std::vector<uint8_t> check(request);
      size_t n = 0;
      const bool read = file_handle_->Read(byte_offset, check.data(), request, &n);
      startup_trace::ReportVerify(trace_tag_, byte_offset, request,
                                  read && n == *out_bytes_read &&
                                      std::memcmp(check.data(), buffer.data(), n) == 0);
    }
    return X_STATUS_SUCCESS;
  }
  if (active_window_ && request && request <= window_size_ / kSubmissionMaxFraction) {
    if (window_bytes_ && byte_offset >= window_start_ &&
        byte_offset + request <= window_start_ + window_bytes_) {
      std::memcpy(buffer.data(), window_.data() + (byte_offset - window_start_), request);
      *out_bytes_read = request;
      ++window_hits_;
      g_hits.fetch_add(1, std::memory_order_relaxed);
      g_bytes_ram.fetch_add(request, std::memory_order_relaxed);
      return X_STATUS_SUCCESS;
    }

    X_STATUS state = X_STATUS_SUCCESS;
    const bool served = FillWindow(byte_offset, request, buffer, out_bytes_read, &state);

    if (active_window_ && filled_window_ >= 8 && window_hits_ < filled_window_) {
      active_window_ = false;
      window_bytes_ = 0;
      window_.clear();
      window_.shrink_to_fit();
    }

    if (served) {
      return state;
    }
  }

  const bool eligible_range = cache_id_ && EligibleRange(request);
  if (eligible_range) {
    if (auto data = SearchRange(cache_id_, byte_offset, uint32_t(request))) {
      const size_t n = std::min(data->size(), request);
      std::memcpy(buffer.data(), data->data(), n);
      *out_bytes_read = n;
      g_ranges_hits.fetch_add(1, std::memory_order_relaxed);
      g_ranges_bytes_ram.fetch_add(n, std::memory_order_relaxed);
      return X_STATUS_SUCCESS;
    }
  }

  if (cache_id_ && request) {
    size_t read = 0;
    if (ReadWithCache(file_handle_.get(), cache_id_, buffer, byte_offset, &read)) {
      *out_bytes_read = read;
      return X_STATUS_SUCCESS;
    }
  }

  g_direct.fetch_add(1, std::memory_order_relaxed);
  const X_STATUS state = DirectRead(buffer, byte_offset, out_bytes_read);

  if (eligible_range && state == X_STATUS_SUCCESS && *out_bytes_read) {
    g_ranges_failures.fetch_add(1, std::memory_order_relaxed);
    g_ranges_bytes_disk.fetch_add(*out_bytes_read, std::memory_order_relaxed);
    SaveRange(cache_id_, byte_offset, uint32_t(request), buffer.data(), *out_bytes_read);
  }
  return state;
}

X_STATUS HostPathFile::WriteSync(std::span<const uint8_t> buffer, size_t byte_offset,
                                 size_t* out_bytes_written) {
  if (!file_handle_) {
    return X_STATUS_FILE_IS_A_DIRECTORY;
  }
  if (!(file_access_ &
        (FileAccess::kGenericWrite | FileAccess::kFileWriteData | FileAccess::kFileAppendData))) {
    return X_STATUS_ACCESS_DENIED;
  }

  active_window_ = false;
  window_bytes_ = 0;

  if (file_handle_->Write(byte_offset, buffer.data(), buffer.size(), out_bytes_written)) {
    return X_STATUS_SUCCESS;
  } else {
    return X_STATUS_END_OF_FILE;
  }
}

X_STATUS HostPathFile::SetLength(size_t length) {
  if (!file_handle_) {
    return X_STATUS_FILE_IS_A_DIRECTORY;
  }
  if (!(file_access_ & (FileAccess::kGenericWrite | FileAccess::kFileWriteData))) {
    return X_STATUS_ACCESS_DENIED;
  }

  active_window_ = false;
  window_bytes_ = 0;

  if (file_handle_->SetLength(length)) {
    return X_STATUS_SUCCESS;
  } else {
    return X_STATUS_END_OF_FILE;
  }
}

}
