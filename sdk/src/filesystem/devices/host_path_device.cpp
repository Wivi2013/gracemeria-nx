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
#include "startup_trace.h"

#include <algorithm>
#include <atomic>
#include <chrono>

#include <rex/cvar.h>
#include <rex/filesystem.h>
#include <rex/filesystem/devices/host_path_device.h>
#include <rex/filesystem/lz4_blocks.h>
#include <rex/filesystem/opus_pcm.h>
#include <rex/filesystem/sfd_hevc.h>
#include <rex/filesystem/xmo.h>
#include <rex/logging.h>
#include <rex/math.h>
#include <rex/string/utf8.h>

REXCVAR_DECLARE(bool, vfs_redo_index);
REXCVAR_DEFINE_BOOL(deadpool_host_path_device_no_throw, true, "Filesystem",
                    "deadpool-nx: a host folder's device checks and makes its folder with the error_code forms, so an "
                    "I/O error is a missing folder, not an exception. false: the throwing forms, as before")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);

namespace rex::filesystem {

namespace {
std::atomic<uint64_t> g_misses_in_dry{0};
std::atomic<uint64_t> g_stats_in_sd{0};
std::atomic<uint64_t> g_swept_in_sd{0};
std::atomic<uint64_t> g_inputs_in_tree{0};

int AnswerRank(const std::string& name) {
  std::string_view n = name;
  const bool packed = HasLz4BlocksSuffix(n);
  if (packed) n.remove_suffix(kLz4BlocksSuffix.size());
  if (HasOpusPcmSuffix(n) || HasXmoSuffix(n) || HasXmopSuffix(n) || HasSfdHevcSuffix(n)) {
    return 0;
  }
  return packed ? 2 : 1;
}
}

StatsPaths ReadStatsPaths() {
  StatsPaths e;
  e.misses_in_dry = g_misses_in_dry.load(std::memory_order_relaxed);
  e.stats_in_sd = g_stats_in_sd.load(std::memory_order_relaxed);
  e.swept_in_sd = g_swept_in_sd.load(std::memory_order_relaxed);
  e.inputs_in_tree = g_inputs_in_tree.load(std::memory_order_relaxed);
  return e;
}

HostPathDevice::HostPathDevice(const std::string_view mount_path,
                               const std::filesystem::path& host_path, bool read_only,
                               bool allow_share_delete)
    : Device(mount_path),
      name_("STFS"),
      host_path_(host_path),
      read_only_(read_only),
      allow_share_delete_(allow_share_delete) {}

HostPathDevice::~HostPathDevice() = default;

bool HostPathDevice::Initialize() {
  static const bool no_throw = REXCVAR_GET(deadpool_host_path_device_no_throw);
  if (no_throw) {
    std::error_code ec;
    if (!std::filesystem::exists(host_path_, ec) || ec) {
      if (!read_only_) {
        ec.clear();
        std::filesystem::create_directories(host_path_, ec);
      } else {
        REXFS_ERROR("Host path does not exist");
        return false;
      }
    }
  } else if (!std::filesystem::exists(host_path_)) {
    if (!read_only_) {
      std::filesystem::create_directories(host_path_);
    } else {
      REXFS_ERROR("Host path does not exist");
      return false;
    }
  }

  auto root_entry = new HostPathEntry(this, nullptr, "", host_path_);
  root_entry->attributes_ = kFileAttributeDirectory;
  root_entry_ = std::unique_ptr<Entry>(root_entry);

  const auto before = std::chrono::steady_clock::now();
  const bool index = ActiveIndex();
  std::string report_index;
  if (index && !REXCVAR_GET(vfs_redo_index)) {
    uint64_t inputs = 0;
    if (LoadIndex(root_entry, &inputs, &report_index)) {
      g_inputs_in_tree.fetch_add(inputs, std::memory_order_relaxed);
      const double ms = std::chrono::duration<double, std::milli>(
                            std::chrono::steady_clock::now() - before)
                            .count();
      REXFS_INFO("[io] mounted '{}' at {}: {} entries in {:.1f} ms ({}, {})",
                 rex::path_to_utf8(host_path_), mount_path_, inputs, ms,
                 read_only_ ? "read-only" : "read-write", report_index);
      startup_trace::OnMount(this);
      return true;
    }
    REXFS_INFO("[io] VFS index not used, full scan: {}", report_index);
  } else if (index) {
    REXFS_INFO("[io] VFS index ignored (vfs_redo_index): full scan");
  }

  const uint64_t inputs_before = g_inputs_in_tree.load(std::memory_order_relaxed);
  PopulateEntry(root_entry);
  const uint64_t inputs = g_inputs_in_tree.load(std::memory_order_relaxed) - inputs_before;
  const double ms =
      std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - before).count();
  REXFS_INFO("[io] mounted '{}' at {}: {} entries in {:.1f} ms ({})",
             rex::path_to_utf8(host_path_), mount_path_, inputs, ms,
             read_only_ ? "read-only" : "read-write");

  if (index) {
    const auto t = std::chrono::steady_clock::now();
    std::string reason;
    if (SaveIndex(root_entry, inputs, &reason)) {
      REXFS_INFO("[io] VFS index written to {} ({:.1f} ms)", rex::path_to_utf8(PathIndex()),
                 std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t)
                     .count());
    } else {
      REXFS_WARN("[io] VFS index not written: {}", reason);
    }
  }

  startup_trace::OnMount(this);
  return true;
}

void HostPathDevice::Dump(string::StringBuffer* string_buffer) {
  auto global_lock = global_critical_region_.Acquire();
  root_entry_->Dump(string_buffer, 0);
}

Entry* HostPathDevice::ResolvePath(const std::string_view path) {
  auto* resolved = root_entry_->ResolvePath(path);
  if (resolved) {
    return resolved;
  }

  auto* current_entry = static_cast<HostPathEntry*>(root_entry_.get());
  for (const auto& part : rex::string::utf8_split_path(path)) {
    if (part.empty()) {
      continue;
    }

    auto* child = current_entry->GetChild(part);
    if (!child) {
      if (read_only_ && current_entry->children_complete()) {
        g_misses_in_dry.fetch_add(1, std::memory_order_relaxed);
        return nullptr;
      }

      const auto exact_path = current_entry->host_path() / rex::to_path(part);
      rex::filesystem::FileInfo exact_info;
      g_stats_in_sd.fetch_add(1, std::memory_order_relaxed);
      auto found_path = exact_path;
      bool found = false;
      for (const std::string_view suffix :
           {rex::filesystem::kOpusPcmSuffix, rex::filesystem::kSfdHevcSuffix, rex::filesystem::kPackedSfdHevcSuffix,
            rex::filesystem::kXmopSuffix, std::string_view(".xmop.lz4b"), rex::filesystem::kXmoSuffix,
            std::string_view(), rex::filesystem::kLz4BlocksSuffix}) {
        found_path = exact_path;
        found_path += std::string(suffix);
        if ((found = rex::filesystem::GetInfo(found_path, &exact_info))) {
          break;
        }
      }
      if (found) {
        auto* exact_child = HostPathEntry::Create(this, current_entry, found_path, exact_info);
        if (!exact_child) {
          return nullptr;
        }
        current_entry->children_.push_back(std::unique_ptr<Entry>(exact_child));
        current_entry = static_cast<HostPathEntry*>(exact_child);
        continue;
      }

      g_swept_in_sd.fetch_add(1, std::memory_order_relaxed);
      auto child_infos = rex::filesystem::ListFiles(current_entry->host_path());
      std::stable_sort(child_infos.begin(), child_infos.end(), [](const auto& a, const auto& b) {
        return AnswerRank(rex::path_to_utf8(a.name)) < AnswerRank(rex::path_to_utf8(b.name));
      });
      auto match = std::find_if(child_infos.begin(), child_infos.end(), [&](const auto& info) {
        std::string name = rex::path_to_utf8(info.name);
        if (rex::filesystem::HasLz4BlocksSuffix(name)) {
          name.resize(name.size() - rex::filesystem::kLz4BlocksSuffix.size());
        }
        if (rex::filesystem::HasOpusPcmSuffix(name)) {
          name.resize(name.size() - rex::filesystem::kOpusPcmSuffix.size());
        } else if (rex::filesystem::HasXmoSuffix(name)) {
          name.resize(name.size() - rex::filesystem::kXmoSuffix.size());
        } else if (rex::filesystem::HasXmopSuffix(name)) {
          name.resize(name.size() - rex::filesystem::kXmopSuffix.size());
        } else if (rex::filesystem::HasSfdHevcSuffix(name)) {
          name.resize(name.size() - rex::filesystem::kSfdHevcSuffix.size());
        }
        return rex::string::utf8_equal_case(name, part);
      });
      if (match == child_infos.end()) {
        return nullptr;
      }

      auto new_child = HostPathEntry::Create(this, current_entry,
                                             current_entry->host_path() / match->name, *match);
      if (!new_child) {
        return nullptr;
      }
      child = new_child;
      current_entry->children_.push_back(std::unique_ptr<Entry>(new_child));
    }

    current_entry = static_cast<HostPathEntry*>(child);
  }

  return current_entry;
}

void HostPathDevice::PopulateEntry(HostPathEntry* parent_entry) {
  const bool quick = !read_only_;
  auto child_infos = quick ? rex::filesystem::ListFilesQuick(parent_entry->host_path())
                           : rex::filesystem::ListFiles(parent_entry->host_path());
  std::stable_sort(child_infos.begin(), child_infos.end(), [](const auto& a, const auto& b) {
    return AnswerRank(rex::path_to_utf8(a.name)) < AnswerRank(rex::path_to_utf8(b.name));
  });
  for (auto& child_info : child_infos) {
    auto child = HostPathEntry::Create(this, parent_entry,
                                       parent_entry->host_path() / child_info.name, child_info);
    if (quick && child && !child_info.write_timestamp)
      child->MarkTimesPending();
    parent_entry->children_.push_back(std::unique_ptr<Entry>(child));
    g_inputs_in_tree.fetch_add(1, std::memory_order_relaxed);

    if (child_info.type == rex::filesystem::FileInfo::Type::kDirectory) {
      PopulateEntry(child);
    }
  }
  if (!parent_entry->children_.empty()) {
    parent_entry->children_complete_ = true;
  }
}

}
