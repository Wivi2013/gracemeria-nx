#pragma once

#include <cstdint>
#include <filesystem>
#include <memory>
#include <string_view>
#include <vector>

namespace rex::filesystem {
class FileHandle;

inline constexpr std::string_view kXmoSuffix = ".xmo";
inline constexpr std::string_view kXmopSuffix = ".xmop";
inline constexpr uint16_t kXmoTagMagic = 0xA55C;
inline constexpr uint32_t kXmoTagBits = 16 + 32 + 24;
inline constexpr uint32_t kXmoPacketBytes = 2048;

bool HasXmoSuffix(std::string_view name);
bool HasXmopSuffix(std::string_view name);
bool ReadXmoSize(const std::filesystem::path& path, uint64_t* out_size);
bool ReadXmopSize(const std::filesystem::path& path, uint64_t* out_size);
std::unique_ptr<FileHandle> OpenXmo(std::unique_ptr<FileHandle> packed);
std::unique_ptr<FileHandle> OpenXmop(std::unique_ptr<FileHandle> packed);

struct XmoSound {
  uint32_t id = 0;
  uint32_t sample_rate = 48000;
  uint32_t opus_rate = 48000;
  uint16_t channels = 0;
  uint16_t pre_skip = 0;
  std::vector<uint32_t> frame_pos;
  std::vector<uint8_t> opus;
  std::vector<uint32_t> opus_offset;
};
bool XmoSoundKnown(uint32_t id);
bool AnyXmoSound();
std::shared_ptr<const XmoSound> FindXmoSound(uint32_t id);
int64_t FindXmoFrame(const XmoSound& sound, uint64_t bit_pos);

uint32_t XmoTagBits(const uint8_t* packet, uint16_t* bits, uint32_t max);
bool ReadXmoPacketTag(const uint8_t* packet, uint32_t* id, uint32_t* packet_index);

}
