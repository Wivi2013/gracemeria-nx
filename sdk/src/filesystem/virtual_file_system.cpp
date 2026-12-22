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

#include <atomic>
#include <rex/filesystem/vfs.h>
#include <rex/logging.h>
#include <rex/string.h>

#include <rex/filesystem/devices/host_path_entry.h>
#include <rex/filesystem/guest_path_rules.h>

REXCVAR_DEFINE_BOOL(vfs_longest_match, true, "Filesystem",
                    "A guest path resolves through the longest matching link and device name, at a component "
                    "boundary. false: the first one whose name the path starts with, as before")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);

REXCVAR_DEFINE_BOOL(vfs_relative_paths, true, "Filesystem",
                    "Port 562 (fnv-nx): a path with no drive and no root (\"Fallout - Textures.bsa\") opens from "
                    "game:\\, the title's current directory, as on the 360. false: such a path finds no device (as "
                    "before)");

REXCVAR_DEFINE_BOOL(allow_game_relative_writes, false, "Filesystem",
                    "Not useful to non-developers. Allows code to write to paths "
                    "relative to game://. Used for "
                    "generating test data to compare with original hardware.");

namespace rex::filesystem {

VirtualFileSystem::VirtualFileSystem() {}

VirtualFileSystem::~VirtualFileSystem() {
  devices_.clear();
  symlinks_.clear();
}

bool VirtualFileSystem::RegisterDevice(std::unique_ptr<Device> device) {
  auto global_lock = global_critical_region_.Acquire();
  devices_.emplace_back(std::move(device));
  return true;
}

bool VirtualFileSystem::UnregisterDevice(const std::string_view path) {
  auto global_lock = global_critical_region_.Acquire();
  for (auto it = devices_.begin(); it != devices_.end(); ++it) {
    if ((*it)->mount_path() == path) {
      REXFS_DEBUG("Unregistered device: {}", (*it)->mount_path());
      devices_.erase(it);
      return true;
    }
  }
  return false;
}

bool VirtualFileSystem::RegisterSymbolicLink(const std::string_view path,
                                             const std::string_view target) {
  auto global_lock = global_critical_region_.Acquire();
  symlinks_.insert({std::string(path), std::string(target)});
  REXFS_DEBUG("Registered symbolic link: {} => {}", path, target);

  return true;
}

bool VirtualFileSystem::UnregisterSymbolicLink(const std::string_view path) {
  auto global_lock = global_critical_region_.Acquire();
  auto it = std::find_if(symlinks_.cbegin(), symlinks_.cend(), [&](const auto& s) {
    return rex::string::utf8_equal_case(path, s.first);
  });
  if (it == symlinks_.end()) {
    return false;
  }
  REXFS_DEBUG("Unregistered symbolic link: {} => {}", it->first, it->second);

  symlinks_.erase(it);
  return true;
}

namespace {
bool MountNameMatches(std::string_view path, std::string_view name, bool components) {
  if (!rex::string::utf8_starts_with_case(path, name)) {
    return false;
  }
  if (!components || name.empty() || path.size() == name.size()) {
    return true;
  }
  const char last = name.back();
  return last == '\\' || last == ':' || path[name.size()] == '\\';
}
template <typename It, typename Name>
It FindMountName(It first, It last, std::string_view path, Name name) {
  static const bool longest = REXCVAR_GET(vfs_longest_match);
  It best = last;
  size_t best_size = 0;
  for (It it = first; it != last; ++it) {
    const std::string_view candidate = name(*it);
    if (!MountNameMatches(path, candidate, longest)) {
      continue;
    }
    if (!longest) {
      return it;
    }
    if (best == last || candidate.size() > best_size) {
      best = it;
      best_size = candidate.size();
    }
  }
  return best;
}
const auto kLinkName = [](const auto& s) -> std::string_view { return s.first; };
const auto kDeviceName = [](const auto& d) -> std::string_view { return d->mount_path(); };
}

bool VirtualFileSystem::FindSymbolicLink(const std::string_view path, std::string& target) {
  auto it = FindMountName(symlinks_.cbegin(), symlinks_.cend(), path, kLinkName);
  if (it == symlinks_.cend()) {
    return false;
  }
  target = (*it).second;
  return true;
}

bool VirtualFileSystem::ResolveSymbolicLink(const std::string_view path, std::string& result) {
  result = path;
  bool was_resolved = false;
  while (true) {
    auto it = FindMountName(symlinks_.cbegin(), symlinks_.cend(), result, kLinkName);
    if (it == symlinks_.cend()) {
      break;
    }
    auto target_path = (*it).second;
    auto relative_path = result.substr((*it).first.size());
    result = target_path + relative_path;
    was_resolved = true;
  }
  return was_resolved;
}

Entry* VirtualFileSystem::ResolvePath(const std::string_view path) {
  auto global_lock = global_critical_region_.Acquire();

  auto normalized_path(rex::string::utf8_canonicalize_guest_path(path));

  std::string resolved_path;
  bool had_symlink = ResolveSymbolicLink(normalized_path, resolved_path);
  if (had_symlink) {
    normalized_path = resolved_path;
  }

  auto it = FindMountName(devices_.cbegin(), devices_.cend(), normalized_path, kDeviceName);
  if (it == devices_.cend() && IsBareRelativeGuestPath(normalized_path)) {
    static const bool relative_on = REXCVAR_GET(vfs_relative_paths);
    std::string rooted;
    if (relative_on && ResolveSymbolicLink(std::string("game:\\") + normalized_path, rooted)) {
      auto rooted_it = FindMountName(devices_.cbegin(), devices_.cend(), rooted, kDeviceName);
      if (rooted_it != devices_.cend()) {
        static std::atomic<uint32_t> told{0};
        if (told.fetch_add(1, std::memory_order_relaxed) < 8)
          REXFS_INFO("VFS: relative '{}' opened as game:\\{} (vfs_relative_paths)", path, normalized_path);
        normalized_path = std::move(rooted);
        had_symlink = true;
        it = rooted_it;
      }
    }
  }
  if (it == devices_.cend()) {
    REXFS_WARN("VFS: '{}' -> [no device]", path);
    if (path != "ShaderDumpxe:\\CompareBackEnds") {
      REXFS_ERROR("ResolvePath({}) failed - device not found", path);
    }
    return nullptr;
  }

  const auto& device = *it;
  auto relative_path = normalized_path.substr(device->mount_path().size());
  auto* entry = device->ResolvePath(relative_path);

  if (entry) {
    if (had_symlink) {
      REXFS_TRACE("VFS resolved '{}' via symlink '{}' on device '{}' -> '{}'", path,
                  normalized_path, device->mount_path(), entry->absolute_path());
    } else {
      REXFS_TRACE("VFS resolved '{}' on device '{}' -> '{}'", path, device->mount_path(),
                  entry->absolute_path());
    }
  } else {
    if (had_symlink) {
      REXFS_DEBUG("VFS: entry not found for '{}' (via symlink '{}') on device '{}'", path,
                  normalized_path, device->mount_path());
    } else {
      REXFS_DEBUG("VFS: entry not found for '{}' on device '{}'", path, device->mount_path());
    }
  }

  return entry;
}

Entry* VirtualFileSystem::CreatePath(const std::string_view path, uint32_t attributes) {
  auto path_parts = rex::string::utf8_split_path(path);
  if (path_parts.empty()) {
    return nullptr;
  }
  auto partial_path = std::string(path_parts[0]);
  auto partial_entry = ResolvePath(partial_path);
  if (!partial_entry) {
    return nullptr;
  }
  auto parent_entry = partial_entry;
  for (size_t i = 1; i < path_parts.size() - 1; ++i) {
    partial_path = rex::string::utf8_join_guest_paths(partial_path, path_parts[i]);
    auto child_entry = ResolvePath(partial_path);
    if (!child_entry) {
      child_entry = parent_entry->CreateEntry(path_parts[i], kFileAttributeDirectory);
    }
    if (!child_entry) {
      return nullptr;
    }
    parent_entry = child_entry;
  }
  return parent_entry->CreateEntry(path_parts[path_parts.size() - 1], attributes);
}

bool VirtualFileSystem::DeletePath(const std::string_view path) {
  auto entry = ResolvePath(path);
  if (!entry) {
    return false;
  }
  auto parent = entry->parent();
  if (!parent) {
    return false;
  }
  return parent->Delete(entry);
}

X_STATUS VirtualFileSystem::OpenFile(Entry* root_entry, const std::string_view path,
                                     FileDisposition creation_disposition, uint32_t desired_access,
                                     bool is_directory, bool is_non_directory, File** out_file,
                                     FileAction* out_action) {

  if (desired_access & FileAccess::kGenericRead) {
    desired_access |= FileAccess::kFileReadData;
  }
  if (desired_access & FileAccess::kGenericWrite) {
    desired_access |= FileAccess::kFileWriteData;
  }
  if (desired_access & FileAccess::kGenericAll) {
    desired_access |= FileAccess::kFileReadData | FileAccess::kFileWriteData;
  }

  Entry* parent_entry = nullptr;
  Entry* entry = nullptr;

  auto base_path = rex::string::utf8_find_base_guest_path(path);
  if (!base_path.empty()) {
    parent_entry = !root_entry ? ResolvePath(base_path) : root_entry->ResolvePath(base_path);
    if (!parent_entry) {
      static std::atomic<uint32_t> logged{0};
      if (logged.fetch_add(1, std::memory_order_relaxed) < 32)
        REXFS_WARN("[io] open '{}': its folder '{}' does not resolve (no device or link for it)", path, base_path);
      *out_action = FileAction::kDoesNotExist;
      return X_STATUS_NO_SUCH_FILE;
    }

    auto file_name = rex::string::utf8_find_name_from_guest_path(path);
    entry = parent_entry->GetChild(file_name);
  } else {
    entry = !root_entry ? ResolvePath(path) : root_entry->GetChild(path);
  }

  if (entry) {
    if (entry->attributes() & kFileAttributeDirectory && is_non_directory) {
      return X_STATUS_FILE_IS_A_DIRECTORY;
    }

    if (parent_entry && !parent_entry->is_read_only()) {
      const auto* host_path_entry = dynamic_cast<const HostPathEntry*>(parent_entry);
      if (host_path_entry) {
        const auto file_path = host_path_entry->host_path() / rex::to_path(entry->name());
        std::error_code exists_error;
        if (!std::filesystem::exists(file_path, exists_error) && !exists_error) {
          entry->Delete();
          entry = nullptr;
        }
      }
    }
  }

  switch (creation_disposition) {
    case FileDisposition::kOpen:
    case FileDisposition::kOverwrite:
      if (!entry) {
        *out_action = FileAction::kDoesNotExist;
        return X_STATUS_NO_SUCH_FILE;
      }
      break;
    case FileDisposition::kCreate:
      if (entry) {
        *out_action = FileAction::kExists;
        return X_STATUS_OBJECT_NAME_COLLISION;
      }
      break;
    default:
      break;
  }

  bool wants_write =
      desired_access & FileAccess::kFileWriteData || desired_access & FileAccess::kFileAppendData;
  if (wants_write &&
      ((parent_entry && parent_entry->is_read_only()) || (entry && entry->is_read_only()))) {
    REXFS_WARN("Attempted to open read-only file/dir for write: {}", path);
    desired_access = FileAccess::kGenericRead | FileAccess::kFileReadData;
  }

  bool created = false;
  if (!entry) {
    created = true;
    *out_action = FileAction::kCreated;
  } else {
    switch (creation_disposition) {
      case FileDisposition::kCreate:
        assert_always();
        return X_STATUS_ACCESS_DENIED;
      case FileDisposition::kSuperscede:
        if (entry->Delete()) {
          entry = nullptr;
        } else if (!entry->Truncate()) {
          return X_STATUS_ACCESS_DENIED;
        }
        *out_action = FileAction::kSuperseded;
        break;
      case FileDisposition::kOpen:
      case FileDisposition::kOpenIf:
        *out_action = FileAction::kOpened;
        break;
      case FileDisposition::kOverwrite:
      case FileDisposition::kOverwriteIf:
        if (entry->Delete()) {
          entry = nullptr;
        } else if (!entry->Truncate()) {
          return X_STATUS_ACCESS_DENIED;
        }
        *out_action = FileAction::kOverwritten;
        break;
    }
  }
  if (!entry) {
    entry = CreatePath(path, !is_directory ? kFileAttributeNormal : kFileAttributeDirectory);
    if (!entry) {
      return X_STATUS_ACCESS_DENIED;
    }
  }

  auto result = entry->Open(desired_access, out_file);
  if (XFAILED(result)) {
    REXFS_WARN("Open of '{}' failed: access {:#x}, disposition {}", path, desired_access,
               uint32_t(creation_disposition));
    *out_action = FileAction::kDoesNotExist;
  }
  return result;
}

}
