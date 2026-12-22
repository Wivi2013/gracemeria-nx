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

#pragma once

#include <cstdint>
#include <span>
#include <string>
#include <vector>

#include <rex/filesystem.h>
#include <rex/filesystem/file.h>

namespace rex::filesystem {

class HostPathEntry;

struct StatsWindow {
  uint64_t hits = 0;
  uint64_t filled = 0;
  uint64_t direct = 0;
  uint64_t bytes_ram = 0;
  uint64_t live_windows = 0;
};
StatsWindow ReadStatsWindow();

struct StatsRanges {
  uint64_t hits = 0;
  uint64_t failures = 0;
  uint64_t bytes_ram = 0;
  uint64_t bytes_disk = 0;
  uint64_t inputs = 0;
  uint64_t bytes_live = 0;
  uint64_t cap_drops = 0;
  uint64_t cap_mb = 0;
  uint64_t low_floor = 0;
  uint64_t over_ceiling = 0;
  uint64_t sequential = 0;
  uint64_t sequential_bytes = 0;
  uint64_t floor_kb = 0;
  bool no_memory = false;
};
StatsRanges ReadStatsRanges();
uint64_t TrimRangeCache(uint64_t keep_bytes);

class HostPathFile : public File {
 public:
  HostPathFile(uint32_t file_access, HostPathEntry* entry,
               std::unique_ptr<rex::filesystem::FileHandle> file_handle);
  ~HostPathFile() override;

  void Destroy() override;

  X_STATUS ReadSync(std::span<uint8_t> buffer, size_t byte_offset, size_t* out_bytes_read) override;
  X_STATUS WriteSync(std::span<const uint8_t> buffer, size_t byte_offset,
                     size_t* out_bytes_written) override;
  X_STATUS SetLength(size_t length) override;
  X_STATUS Flush() override;
  X_STATUS Rename(const std::filesystem::path& file_path) override;

 private:
  bool FillWindow(size_t byte_offset, size_t request, std::span<uint8_t> buffer,
                       size_t* out_bytes_read, X_STATUS* out_status);

  X_STATUS DirectRead(std::span<uint8_t> buffer, size_t byte_offset, size_t* out_bytes_read);

  std::unique_ptr<rex::filesystem::FileHandle> file_handle_;

  std::vector<uint8_t> window_;
  size_t window_start_ = 0;
  size_t window_bytes_ = 0;
  size_t window_size_ = 0;
  uint32_t short_window_ = 0;
  uint32_t filled_window_ = 0;
  uint32_t window_hits_ = 0;
  bool active_window_ = false;
  bool counted_window_ = false;
  uint32_t cache_id_ = 0;
  uint32_t trace_tag_ = 0;
};

}
