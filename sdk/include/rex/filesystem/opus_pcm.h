#pragma once

#include <cstdint>
#include <filesystem>
#include <memory>
#include <string_view>

#include <rex/filesystem.h>

namespace rex::filesystem {

inline constexpr std::string_view kOpusPcmSuffix = ".opcm";

bool HasOpusPcmSuffix(std::string_view name);

bool ReadOpusPcmSize(const std::filesystem::path& path, uint64_t* out_size);

std::unique_ptr<FileHandle> OpenOpusPcm(std::unique_ptr<FileHandle> packed);

}
