/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2020 Ben Vanik. All rights reserved.                             *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 *
 * @modified    Tom Clay, 2026 - Adapted for ReXGlue runtime
 */

#include <rex/filesystem/devices/host_path_entry.h>

#include <cctype>
#include <string>
#include <utility>
#include <vector>
#include <rex/filesystem/devices/host_path_file.h>
#include "startup_trace.h"

#include <rex/filesystem.h>
#include <rex/filesystem/device.h>
#include <rex/filesystem/devices/host_path_device.h>
#include <rex/filesystem/lz4_blocks.h>
#include <rex/filesystem/opus_pcm.h>
#include <rex/filesystem/sfd_hevc.h>
#include <rex/filesystem/xmo.h>
#include <rex/logging.h>
#include <rex/math.h>
#include <rex/memory/mapped_memory.h>
#include <rex/string.h>
#include <rex/cvar.h>

#include <algorithm>
#include <atomic>
#include <list>
#include <mutex>

REXCVAR_DEFINE_BOOL(filesystem_keep_open, true, "Filesystem",
                    "Keep the host handles of read-only game files open after the guest closes them and reuse "
                    "them on the next open (no open, timestamp or close request to the file system).");
REXCVAR_DEFINE_INT32(filesystem_keep_open_max, 32, "Filesystem",
                     "How many closed read-only handles stay open at most (the oldest is closed beyond it).");

#if REX_PLATFORM_SWITCH
namespace rex::filesystem {
bool TruncateOpenFile(const std::filesystem::path& path);
}
#endif

namespace rex::filesystem {

namespace {

struct ParkedHandle {
  const HostPathEntry* entry;
  std::unique_ptr<FileHandle> handle;
};

struct Parked {
  std::mutex mutex;
  std::list<ParkedHandle> list;
};
Parked& P() {
  static Parked* p = new Parked();
  return *p;
}
std::atomic<uint64_t> g_keep_reused{0};
std::atomic<uint64_t> g_keep_parked{0};
std::atomic<uint64_t> g_keep_evicted{0};
std::atomic<uint64_t> g_keep_restats_skipped{0};
std::atomic<uint64_t> g_keep_retries{0};

size_t DropAllParked() {
  std::list<ParkedHandle> all;
  {
    std::lock_guard lock(P().mutex);
    all.swap(P().list);
  }
  return all.size();
}

}

StatsKeepOpen ReadStatsKeepOpen() {
  StatsKeepOpen s;
  s.reused = g_keep_reused.load(std::memory_order_relaxed);
  s.parked = g_keep_parked.load(std::memory_order_relaxed);
  s.evicted = g_keep_evicted.load(std::memory_order_relaxed);
  s.restats_skipped = g_keep_restats_skipped.load(std::memory_order_relaxed);
  std::lock_guard lock(P().mutex);
  s.live = P().list.size();
  return s;
}

void NoteRestatSkipped() {
  g_keep_restats_skipped.fetch_add(1, std::memory_order_relaxed);
}

std::unique_ptr<FileHandle> HostPathEntry::TakeParked() {
  std::lock_guard lock(P().mutex);
  for (auto it = P().list.begin(); it != P().list.end(); ++it) {
    if (it->entry == this) {
      auto handle = std::move(it->handle);
      P().list.erase(it);
      g_keep_reused.fetch_add(1, std::memory_order_relaxed);
      return handle;
    }
  }
  return nullptr;
}

void HostPathEntry::Park(std::unique_ptr<FileHandle> handle) {
  static const bool keep = REXCVAR_GET(filesystem_keep_open);
  static const size_t keep_max = size_t(std::max(0, int(REXCVAR_GET(filesystem_keep_open_max))));
  if (!handle || !keep || !keep_max) {
    return;
  }
  std::unique_ptr<FileHandle> evicted;
  std::lock_guard lock(P().mutex);
  P().list.push_front(ParkedHandle{this, std::move(handle)});
  g_keep_parked.fetch_add(1, std::memory_order_relaxed);
  if (P().list.size() > keep_max) {
    evicted = std::move(P().list.back().handle);
    P().list.pop_back();
    g_keep_evicted.fetch_add(1, std::memory_order_relaxed);
  }
}

HostPathEntry::HostPathEntry(Device* device, Entry* parent, const std::string_view path,
                             const std::filesystem::path& host_path)
    : Entry(device, parent, path), host_path_(host_path) {}

HostPathEntry::~HostPathEntry() {
  std::list<ParkedHandle> mine;
  std::lock_guard lock(P().mutex);
  for (auto it = P().list.begin(); it != P().list.end();) {
    auto next = std::next(it);
    if (it->entry == this) {
      mine.splice(mine.end(), P().list, it);
    }
    it = next;
  }
}

REXCVAR_DEFINE_BOOL(host_file_overrides, true, "Filesystem",
                    "A game file an app named in SetHostFileOverride is served from the replacement host file (the size "
                    "of the replacement, a plain file). false: every file is its own, as before. Read at start")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);

namespace {
std::vector<std::pair<std::string, std::filesystem::path>>& HostFileOverrides() {
  static std::vector<std::pair<std::string, std::filesystem::path>> overrides;
  return overrides;
}
}

void SetHostFileOverride(const std::string& suffix, const std::filesystem::path& replacement) {
  if (suffix.empty() || replacement.empty()) {
    REXFS_WARN("SetHostFileOverride: an empty suffix or replacement; not set");
    return;
  }
  std::string key = suffix;
  for (char& c : key) c = char(std::tolower(static_cast<unsigned char>(c)));
  HostFileOverrides().emplace_back(std::move(key), replacement);
}

HostPathEntry* HostPathEntry::Create(Device* device, Entry* parent,
                                     const std::filesystem::path& full_path,
                                     rex::filesystem::FileInfo file_info, const IndexHint* hint) {
  std::string name = rex::path_to_utf8(file_info.name);
  const bool scan = hint == nullptr;
  const uint64_t disk_size = file_info.total_size;
  bool lz4_blocks = false;
  uint64_t lz4_size = 0;
  const bool packed_hevc_name =
      scan && file_info.type == rex::filesystem::FileInfo::Type::kFile && HasLz4BlocksSuffix(name) &&
      HasSfdHevcSuffix(std::string_view(name).substr(0, name.size() - kLz4BlocksSuffix.size()));
  bool packed_hevc = false;
  uint64_t packed_hevc_size = 0;
  if (packed_hevc_name) {
    std::filesystem::path plain = full_path;
    plain.replace_extension();
    plain.replace_extension();
    rex::filesystem::FileInfo plain_info;
    if (rex::filesystem::GetInfo(plain, &plain_info)) {
      REXFS_WARN("{} and {} are both in the game folder: the plain file is used (delete one of them)",
                 rex::path_to_utf8(plain), rex::path_to_utf8(full_path));
    } else if (ReadSfdHevcSize(full_path, &packed_hevc_size)) {
      packed_hevc = true;
      name.resize(name.size() - kPackedSfdHevcSuffix.size());
    } else {
      REXFS_WARN("{} is not a valid packed .hevc movie: left as it is", rex::path_to_utf8(full_path));
    }
  }
  const bool packed_xmop_name =
      scan && file_info.type == rex::filesystem::FileInfo::Type::kFile && HasLz4BlocksSuffix(name) &&
      HasXmopSuffix(std::string_view(name).substr(0, name.size() - kLz4BlocksSuffix.size()));
  bool packed_xmop = false;
  uint64_t packed_xmop_size = 0;
  if (packed_xmop_name) {
    std::filesystem::path plain = full_path;
    plain.replace_extension();
    plain.replace_extension();
    rex::filesystem::FileInfo plain_info;
    if (rex::filesystem::GetInfo(plain, &plain_info)) {
      REXFS_WARN("{} and {} are both in the game folder: the plain file is used (delete one of them)",
                 rex::path_to_utf8(plain), rex::path_to_utf8(full_path));
    } else if (ReadXmopSize(full_path, &packed_xmop_size)) {
      packed_xmop = true;
      name.resize(name.size() - kXmopSuffix.size() - kLz4BlocksSuffix.size());
    } else {
      REXFS_WARN("{} is not a valid packed .xmop package: left as it is", rex::path_to_utf8(full_path));
    }
  }
  if (scan && !packed_hevc_name && !packed_xmop_name && file_info.type == rex::filesystem::FileInfo::Type::kFile &&
      HasLz4BlocksSuffix(name)) {
    std::filesystem::path plain = full_path;
    plain.replace_extension();
    rex::filesystem::FileInfo plain_info;
    if (rex::filesystem::GetInfo(plain, &plain_info)) {
      REXFS_WARN("{} and {} are both in the game folder: the plain file is used (delete one of them)",
                 rex::path_to_utf8(plain), rex::path_to_utf8(full_path));
    } else if (ReadLz4BlocksSize(full_path, &lz4_size)) {
      lz4_blocks = true;
      name.resize(name.size() - kLz4BlocksSuffix.size());
    } else {
      REXFS_WARN("{} is not a valid .lz4b file: left as it is", rex::path_to_utf8(full_path));
    }
  }
  bool xmo = false, xmop = false;
  if (scan && file_info.type == rex::filesystem::FileInfo::Type::kFile &&
      (HasXmoSuffix(name) || HasXmopSuffix(name))) {
    const bool pack = HasXmopSuffix(name);
    std::filesystem::path plain = full_path;
    plain.replace_extension();
    rex::filesystem::FileInfo plain_info;
    if (rex::filesystem::GetInfo(plain, &plain_info)) {
      REXFS_WARN("{} and {} are both in the game folder: the plain file is used (delete one of them)",
                 rex::path_to_utf8(plain), rex::path_to_utf8(full_path));
    } else if (pack ? ReadXmopSize(full_path, &lz4_size) : ReadXmoSize(full_path, &lz4_size)) {
      (pack ? xmop : xmo) = true;
      name.resize(name.size() - (pack ? kXmopSuffix : kXmoSuffix).size());
    } else {
      REXFS_WARN("{} is not a valid {} file: left as it is", rex::path_to_utf8(full_path), pack ? ".xmop" : ".xmo");
    }
  }
  bool opus_pcm = false;
  if (scan && file_info.type == rex::filesystem::FileInfo::Type::kFile && HasOpusPcmSuffix(name)) {
    std::filesystem::path plain = full_path;
    plain.replace_extension();
    rex::filesystem::FileInfo plain_info;
    if (rex::filesystem::GetInfo(plain, &plain_info)) {
      REXFS_WARN("{} and {} are both in the game folder: the plain file is used (delete one of them)",
                 rex::path_to_utf8(plain), rex::path_to_utf8(full_path));
    } else if (ReadOpusPcmSize(full_path, &lz4_size)) {
      opus_pcm = true;
      name.resize(name.size() - kOpusPcmSuffix.size());
    } else {
      REXFS_WARN("{} is not a valid .opcm file: left as it is", rex::path_to_utf8(full_path));
    }
  }
  bool sfd_hevc = false;
  if (scan && file_info.type == rex::filesystem::FileInfo::Type::kFile && HasSfdHevcSuffix(name)) {
    std::filesystem::path plain = full_path;
    plain.replace_extension();
    rex::filesystem::FileInfo plain_info;
    if (rex::filesystem::GetInfo(plain, &plain_info)) {
      REXFS_WARN("{} and {} are both in the game folder: the plain file is used (delete one of them)",
                 rex::path_to_utf8(plain), rex::path_to_utf8(full_path));
    } else if (ReadSfdHevcSize(full_path, &lz4_size)) {
      sfd_hevc = true;
      name.resize(name.size() - kSfdHevcSuffix.size());
    } else {
      REXFS_WARN("{} is not a valid .hevc movie: left as it is", rex::path_to_utf8(full_path));
    }
  }
  if (packed_hevc) {
    sfd_hevc = true;
    lz4_size = packed_hevc_size;
  }
  if (packed_xmop) {
    xmop = true;
    lz4_size = packed_xmop_size;
  }
  if (hint && hint->kinds && file_info.type == rex::filesystem::FileInfo::Type::kFile) {
    lz4_blocks = (hint->kinds & kIndexLz4Blocks) != 0;
    xmo = (hint->kinds & kIndexXmo) != 0;
    xmop = (hint->kinds & kIndexXmop) != 0;
    opus_pcm = (hint->kinds & kIndexOpusPcm) != 0;
    sfd_hevc = (hint->kinds & kIndexSfdHevc) != 0;
    lz4_size = hint->size;
    name = hint->guest_name;
  }
  std::filesystem::path host_path = full_path;
  static const bool overrides_on = REXCVAR_GET(host_file_overrides);
  if (overrides_on && !HostFileOverrides().empty() && file_info.type == rex::filesystem::FileInfo::Type::kFile) {
    std::string generic = full_path.generic_string();
    for (char& c : generic) c = char(std::tolower(static_cast<unsigned char>(c)));
    for (const auto& [suffix, replacement] : HostFileOverrides()) {
      rex::filesystem::FileInfo info;
      if (generic.size() < suffix.size() || generic.compare(generic.size() - suffix.size(), suffix.size(), suffix) != 0)
        continue;
      if (suffix.front() != '/' && generic.size() > suffix.size() && generic[generic.size() - suffix.size() - 1] != '/')
        continue;
      if (!rex::filesystem::GetInfo(replacement, &info))
        continue;
      host_path = replacement;
      file_info.total_size = info.total_size;
      lz4_blocks = xmo = xmop = opus_pcm = sfd_hevc = false;
      REXFS_INFO("{} is served from {}", rex::path_to_utf8(full_path), rex::path_to_utf8(replacement));
      break;
    }
  }
  auto path = rex::string::utf8_join_guest_paths(parent->path(), name);
  auto entry = new HostPathEntry(device, parent, path, host_path);
  entry->lz4_blocks_ = lz4_blocks;
  entry->xmo_ = xmo;
  entry->xmop_ = xmop;
  entry->opus_pcm_ = opus_pcm;
  entry->sfd_hevc_ = sfd_hevc;
  entry->disk_size_ = disk_size;
  if (lz4_blocks || xmo || xmop || opus_pcm || sfd_hevc) {
    file_info.total_size = size_t(lz4_size);
  }

  entry->create_timestamp_ = file_info.create_timestamp;
  entry->access_timestamp_ = file_info.access_timestamp;
  entry->write_timestamp_ = file_info.write_timestamp;
  if (file_info.type == rex::filesystem::FileInfo::Type::kDirectory) {
    entry->attributes_ = kFileAttributeDirectory;
  } else {
    entry->attributes_ = kFileAttributeNormal;
    if (device->is_read_only()) {
      entry->attributes_ |= kFileAttributeReadOnly;
    }
    entry->size_ = file_info.total_size;
    entry->allocation_size_ = rex::round_up(file_info.total_size, device->bytes_per_sector());
  }
  return entry;
}

X_STATUS HostPathEntry::Open(uint32_t desired_access, File** out_file) {
  if (is_read_only() &&
      (desired_access & (FileAccess::kFileWriteData | FileAccess::kFileAppendData))) {
    REXFS_ERROR("Attempting to open file for write access on read-only device");
    return X_STATUS_ACCESS_DENIED;
  }
  if (attributes_ & kFileAttributeDirectory) {
    *out_file = new HostPathFile(desired_access, this, nullptr);
    return X_STATUS_SUCCESS;
  }

  if (packed() && (desired_access & (FileAccess::kGenericWrite | FileAccess::kFileWriteData |
                                        FileAccess::kFileAppendData | FileAccess::kGenericAll))) {
    return X_STATUS_ACCESS_DENIED;
  }

  std::unique_ptr<rex::filesystem::FileHandle> file_handle;
  if (is_read_only() && !(desired_access & (FileAccess::kGenericWrite | FileAccess::kFileWriteData |
                                            FileAccess::kFileAppendData | FileAccess::kGenericAll))) {
    file_handle = TakeParked();
    if (file_handle) {
      *out_file = new HostPathFile(desired_access, this, std::move(file_handle));
      return X_STATUS_SUCCESS;
    }
    file_handle = startup_trace::TakePreopened(static_cast<HostPathDevice*>(device_), path());
  }
  if (!file_handle) {
    file_handle = rex::filesystem::FileHandle::OpenExisting(
        host_path_, desired_access, static_cast<HostPathDevice*>(device_)->allow_share_delete());
  }
  if (!file_handle) {
    if (const size_t dropped = DropAllParked()) {
      file_handle = rex::filesystem::FileHandle::OpenExisting(
          host_path_, desired_access, static_cast<HostPathDevice*>(device_)->allow_share_delete());
      if (g_keep_retries.fetch_add(1, std::memory_order_relaxed) < 20)
        REXFS_WARN("[io] keep-open: opening '{}' failed with {} handles parked; all closed, opened again: {}",
                   rex::path_to_utf8(host_path_), dropped, file_handle ? "opened" : "failed again");
    }
  }
  if (!file_handle) {
    return X_STATUS_NO_SUCH_FILE;
  }
  if (lz4_blocks_) {
    file_handle = OpenLz4Blocks(std::move(file_handle));
    if (!file_handle) {
      return X_STATUS_NO_SUCH_FILE;
    }
  } else if (xmo_) {
    file_handle = OpenXmo(std::move(file_handle));
    if (!file_handle) {
      return X_STATUS_NO_SUCH_FILE;
    }
  } else if (xmop_) {
    file_handle = OpenXmop(std::move(file_handle));
    if (!file_handle) {
      return X_STATUS_NO_SUCH_FILE;
    }
  } else if (opus_pcm_) {
    file_handle = OpenOpusPcm(std::move(file_handle));
    if (!file_handle) {
      return X_STATUS_NO_SUCH_FILE;
    }
  } else if (sfd_hevc_) {
    file_handle = OpenSfdHevc(std::move(file_handle));
    if (!file_handle) {
      return X_STATUS_NO_SUCH_FILE;
    }
  }
  *out_file = new HostPathFile(desired_access, this, std::move(file_handle));
  return X_STATUS_SUCCESS;
}

std::unique_ptr<memory::MappedMemory> HostPathEntry::OpenMapped(memory::MappedMemory::Mode mode,
                                                                size_t offset, size_t length) {
  if (packed()) {
    return nullptr;
  }
  return memory::MappedMemory::Open(host_path_, mode, offset, length);
}

bool HostPathEntry::Truncate() {
  if (is_read_only() || (attributes_ & kFileAttributeDirectory)) {
    return false;
  }
#if REX_PLATFORM_SWITCH
  if (rex::filesystem::TruncateOpenFile(host_path_)) {
    size_ = 0;
    allocation_size_ = 0;
    return true;
  }
#endif
  auto file_handle = rex::filesystem::FileHandle::OpenExisting(
      host_path_, FileAccess::kGenericWrite,
      static_cast<HostPathDevice*>(device_)->allow_share_delete());
  if (file_handle) {
    if (!file_handle->SetLength(0)) {
      return false;
    }
  } else {
    auto file = rex::filesystem::OpenFile(host_path_, "wb");
    if (!file) {
      return false;
    }
    fclose(file);
  }
  size_ = 0;
  allocation_size_ = 0;
  return true;
}

std::unique_ptr<Entry> HostPathEntry::CreateEntryInternal(const std::string_view name,
                                                          uint32_t attributes) {
  auto full_path = host_path_ / rex::to_path(name);
  if (attributes & kFileAttributeDirectory) {
    std::error_code ec;
    std::filesystem::create_directories(full_path, ec);
    if (ec || !std::filesystem::is_directory(full_path, ec)) {
      return nullptr;
    }
  } else {
    auto file = rex::filesystem::OpenFile(full_path, "wb");
    if (!file) {
      return nullptr;
    }
    fclose(file);
  }
  rex::filesystem::FileInfo file_info;
  if (!rex::filesystem::GetInfo(full_path, &file_info)) {
    return nullptr;
  }
  return std::unique_ptr<Entry>(HostPathEntry::Create(device_, this, full_path, file_info));
}

bool HostPathEntry::DeleteEntryInternal(Entry* entry) {
  auto full_path = host_path_ / rex::to_path(entry->name());
  std::error_code ec;
  if (entry->attributes() & kFileAttributeDirectory) {
    auto removed = std::filesystem::remove_all(full_path, ec);
    if (removed < 1 || removed == static_cast<std::uintmax_t>(-1)) {
      return false;
    }
  } else {
    if (std::filesystem::is_directory(full_path, ec) || !std::filesystem::remove(full_path, ec)) {
      return false;
    }
  }
  return std::filesystem::status(full_path, ec).type() == std::filesystem::file_type::not_found;
}

X_STATUS HostPathEntry::RenameEntryInternal(const std::vector<std::string_view>& path_parts) {
  auto new_host_path = static_cast<HostPathDevice*>(device_)->host_path();
  for (const auto& path_part : path_parts) {
    new_host_path /= rex::to_path(path_part);
  }

  std::error_code ec;
  std::filesystem::rename(host_path_, new_host_path, ec);
  if (ec) {
    REXFS_ERROR("RenameEntryInternal: failed to rename '{}' to '{}': {} ({})",
                rex::path_to_utf8(host_path_), rex::path_to_utf8(new_host_path), ec.message(),
                ec.value());
    return X_STATUS_ACCESS_DENIED;
  }

  host_path_ = new_host_path;
  return X_STATUS_SUCCESS;
}

void HostPathEntry::update() {
  rex::filesystem::FileInfo file_info;
  if (!rex::filesystem::GetInfo(host_path_, &file_info)) {
    return;
  }
  if (file_info.type == rex::filesystem::FileInfo::Type::kFile) {
    if (lz4_blocks_) {
      uint64_t size = 0;
      if (!ReadLz4BlocksSize(host_path_, &size)) {
        return;
      }
      file_info.total_size = size_t(size);
    } else if (xmo_ || xmop_) {
      uint64_t size = 0;
      if (!(xmop_ ? ReadXmopSize(host_path_, &size) : ReadXmoSize(host_path_, &size))) {
        return;
      }
      file_info.total_size = size_t(size);
    } else if (opus_pcm_) {
      uint64_t size = 0;
      if (!ReadOpusPcmSize(host_path_, &size)) {
        return;
      }
      file_info.total_size = size_t(size);
    } else if (sfd_hevc_) {
      uint64_t size = 0;
      if (!ReadSfdHevcSize(host_path_, &size)) {
        return;
      }
      file_info.total_size = size_t(size);
    }
    size_ = file_info.total_size;
    allocation_size_ = rex::round_up(file_info.total_size, device()->bytes_per_sector());
  }
}

bool HostPathEntry::SetAttributes(uint64_t attributes) {
  if (device_->is_read_only()) {
    return false;
  }
  attributes_ = static_cast<uint32_t>(attributes);
  return true;
}

void HostPathEntry::LoadTimes() {
  times_pending_ = false;
  rex::filesystem::FileInfo info{};
  if (rex::filesystem::GetInfo(host_path_, &info)) {
    create_timestamp_ = info.create_timestamp;
    access_timestamp_ = info.access_timestamp;
    write_timestamp_ = info.write_timestamp;
  }
}

bool HostPathEntry::SetCreateTimestamp(uint64_t timestamp) {
  if (device_->is_read_only()) {
    return false;
  }
  if (times_pending_)
    LoadTimes();
  create_timestamp_ = timestamp;
  return true;
}

bool HostPathEntry::SetAccessTimestamp(uint64_t timestamp) {
  if (device_->is_read_only()) {
    return false;
  }
  if (times_pending_)
    LoadTimes();
  access_timestamp_ = timestamp;
  return true;
}

bool HostPathEntry::SetWriteTimestamp(uint64_t timestamp) {
  if (device_->is_read_only()) {
    return false;
  }
  if (times_pending_)
    LoadTimes();
  write_timestamp_ = timestamp;
  return true;
}

}
