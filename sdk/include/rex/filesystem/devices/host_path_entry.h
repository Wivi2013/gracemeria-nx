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

#pragma once

#include <memory>
#include <string>

#include <rex/filesystem.h>
#include <rex/filesystem/entry.h>

namespace rex::filesystem {

class HostPathDevice;

class HostPathEntry : public Entry {
 public:
  HostPathEntry(Device* device, Entry* parent, const std::string_view path,
                const std::filesystem::path& host_path);
  ~HostPathEntry() override;

  static constexpr uint8_t kIndexLz4Blocks = 1, kIndexXmo = 2, kIndexXmop = 4, kIndexOpusPcm = 8, kIndexSfdHevc = 16;
  struct IndexHint {
    uint8_t kinds = 0;
    uint64_t size = 0;
    std::string guest_name;
  };
  static HostPathEntry* Create(Device* device, Entry* parent,
                               const std::filesystem::path& full_path,
                               rex::filesystem::FileInfo file_info, const IndexHint* hint = nullptr);

  const std::filesystem::path& host_path() const { return host_path_; }
  bool lz4_blocks() const { return lz4_blocks_; }
  bool xmo() const { return xmo_; }
  bool xmop() const { return xmop_; }
  bool opus_pcm() const { return opus_pcm_; }
  bool sfd_hevc() const { return sfd_hevc_; }
  bool packed() const { return lz4_blocks_ || xmo_ || xmop_ || opus_pcm_ || sfd_hevc_; }
  uint8_t index_kinds() const {
    return uint8_t((lz4_blocks_ ? kIndexLz4Blocks : 0) | (xmo_ ? kIndexXmo : 0) | (xmop_ ? kIndexXmop : 0) |
                   (opus_pcm_ ? kIndexOpusPcm : 0) | (sfd_hevc_ ? kIndexSfdHevc : 0));
  }
  uint64_t disk_size() const { return disk_size_; }

  bool children_complete() const { return children_complete_; }

  void AddChildIndex(HostPathEntry* child) { children_.push_back(std::unique_ptr<Entry>(child)); }
  void MarkCompleteIndex(bool complete) { children_complete_ = complete; }
  void DiscardChildrenIndex() {
    children_.clear();
    children_complete_ = false;
  }

  X_STATUS Open(uint32_t desired_access, File** out_file) override;
  bool Truncate() override;

  std::unique_ptr<rex::filesystem::FileHandle> TakeParked();
  void Park(std::unique_ptr<rex::filesystem::FileHandle> handle);

  bool can_map() const override { return !packed(); }
  std::unique_ptr<memory::MappedMemory> OpenMapped(memory::MappedMemory::Mode mode, size_t offset,
                                                   size_t length) override;
  void update() override;
  bool SetAttributes(uint64_t attributes) override;
  void LoadTimes() override;
  void MarkTimesPending() { times_pending_ = true; }
  bool SetCreateTimestamp(uint64_t timestamp) override;
  bool SetAccessTimestamp(uint64_t timestamp) override;
  bool SetWriteTimestamp(uint64_t timestamp) override;

 private:
  friend class HostPathDevice;

  std::unique_ptr<Entry> CreateEntryInternal(const std::string_view name,
                                             uint32_t attributes) override;
  bool DeleteEntryInternal(Entry* entry) override;
  X_STATUS RenameEntryInternal(const std::vector<std::string_view>& path_parts) override;

  std::filesystem::path host_path_;
  bool children_complete_ = false;
  bool lz4_blocks_ = false;
  bool xmo_ = false;
  bool xmop_ = false;
  bool opus_pcm_ = false;
  bool sfd_hevc_ = false;
  uint64_t disk_size_ = 0;
};

void SetHostFileOverride(const std::string& suffix, const std::filesystem::path& replacement);

}
