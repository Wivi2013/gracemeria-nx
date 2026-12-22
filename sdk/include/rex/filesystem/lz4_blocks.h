#pragma once

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <string_view>

#include <rex/filesystem.h>

namespace rex::filesystem {

inline constexpr std::string_view kLz4BlocksSuffix = ".lz4b";

bool HasLz4BlocksSuffix(std::string_view name);

bool ReadLz4BlocksSize(const std::filesystem::path& path, uint64_t* out_size);

std::unique_ptr<FileHandle> OpenLz4Blocks(std::unique_ptr<FileHandle> packed);

}
