#pragma once

#include <cstdint>
#include <filesystem>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include <rex/filesystem.h>

namespace rex::filesystem {

inline constexpr std::string_view kSfdHevcSuffix = ".hevc";
inline constexpr std::string_view kPackedSfdHevcSuffix = ".hevc.lz4b";
inline constexpr uint32_t kSfdHevcTagBytes = 10;

bool HasSfdHevcSuffix(std::string_view name);
bool ReadSfdHevcSize(const std::filesystem::path& path, uint64_t* out_size);
std::unique_ptr<FileHandle> OpenSfdHevc(std::unique_ptr<FileHandle> packed);

struct SfdHevcFrame {
  uint64_t offset = 0;
  uint32_t size = 0;
  bool keyframe = false;
};

class SfdHevcMovie {
 public:
  virtual ~SfdHevcMovie() = default;
  uint32_t id = 0;
  std::string name;
  uint32_t width = 0, height = 0, fps_milli = 0;
  std::vector<SfdHevcFrame> frames;
  virtual bool ReadFrame(uint32_t index, std::vector<uint8_t>* out) const = 0;
};

std::shared_ptr<const SfdHevcMovie> FindSfdHevcMovie(uint32_t id);

bool ParseSfdHevcTag(const uint8_t* p, uint32_t* id, uint32_t* display_index);
void MakeSfdHevcTag(uint32_t id, uint32_t display_index, uint8_t* out);

}
