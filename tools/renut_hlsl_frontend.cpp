#include "shader_recompiler.h"

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <stdexcept>
#include <string>
#include <vector>

namespace {

std::vector<uint8_t> ReadAll(const std::filesystem::path& path) {
  std::vector<uint8_t> data;
  FILE* f = std::fopen(path.string().c_str(), "rb");
  if (!f) return data;
  std::fseek(f, 0, SEEK_END);
  const long n = std::ftell(f);
  std::fseek(f, 0, SEEK_SET);
  if (n > 0) {
    data.resize(static_cast<size_t>(n));
    if (std::fread(data.data(), 1, data.size(), f) != data.size()) data.clear();
  }
  std::fclose(f);
  return data;
}

bool WriteAll(const std::filesystem::path& path, const std::string& text) {
  FILE* f = std::fopen(path.string().c_str(), "wb");
  if (!f) return false;
  const bool complete = std::fwrite(text.data(), 1, text.size(), f) == text.size();
  return std::fclose(f) == 0 && complete;
}

}

int main(int argc, char** argv) try {
  if (argc < 4) {
    std::printf("usage: renut_hlsl <input folder> <output folder> <shader_common.h>\n");
    return 1;
  }
  const std::filesystem::path input = argv[1];
  const std::filesystem::path output = argv[2];
  const std::vector<uint8_t> common = ReadAll(argv[3]);
  if (common.empty()) {
    std::printf("cannot read %s\n", argv[3]);
    return 1;
  }
  const std::string_view include(reinterpret_cast<const char*>(common.data()), common.size());
  std::error_code ec;
  if (std::filesystem::exists(output) && !std::filesystem::is_empty(output)) {
    std::fprintf(stderr, "the output folder must be empty so old results are not mixed in\n");
    return 1;
  }
  std::filesystem::create_directories(output, ec);
  if (ec) throw std::runtime_error("cannot create the output folder");

  size_t total = 0, ok = 0;
  for (const auto& e : std::filesystem::directory_iterator(input)) {
    if (!e.is_regular_file() || e.path().extension() != ".bin") continue;
    ++total;
    const std::vector<uint8_t> data = ReadAll(e.path());
    if (data.size() < sizeof(ShaderContainer)) {
      std::printf("  %s: truncated\n", e.path().filename().string().c_str());
      continue;
    }
    const auto* container = reinterpret_cast<const ShaderContainer*>(data.data());
    const size_t extent = container->virtualSize + container->physicalSize;
    if ((container->flags & 0xFFFFFF00) != 0x102A1100 || extent > data.size()) {
      std::printf("  %s: not a shader container\n", e.path().filename().string().c_str());
      continue;
    }
    const uint64_t hash = XXH3_64bits(container, extent);

    ShaderRecompiler recompiler;
    try {
      recompiler.recompile(data.data(), include);
    } catch (const std::exception& error) {
      std::printf("  %s: translation rejected: %s\n", e.path().filename().string().c_str(), error.what());
      continue;
    }
    if (recompiler.out.empty()) {
      std::printf("  %s: produced nothing\n", e.path().filename().string().c_str());
      continue;
    }
    const std::string stem = fmt::format("{}_{:016X}", recompiler.isPixelShader ? "ps" : "vs", hash);

    std::string numbers = fmt::format("hash 0x{:X}\nspecConstantsMask 0x{:X}\nvertexFetchMemoryMask 0x{:X}\n"
                                      "textureFetchMask 0x{:X}\nshaderFlags 0x{:X}\nmemExportConstants",
                                      hash, recompiler.specConstantsMask, recompiler.vertexFetchMemoryMask,
                                      recompiler.textureFetchMask, recompiler.shaderFlags);
    for (uint32_t m : recompiler.memExportConstants) numbers += fmt::format(" 0x{:X}", m);
    numbers += "\nfloatConstants";
    for (uint32_t m : recompiler.floatConstants) numbers += fmt::format(" 0x{:X}", m);
    numbers += "\n";
    for (const auto& input : recompiler.vertexInputs)
      numbers += fmt::format("vertexInput {} {} {} {} {} {} {}\n", input.usage, input.usageIndex, input.fetchIndex,
                             input.format, input.flags, input.strideDwords, input.offsetDwords);
    for (const auto& l : recompiler.cbufLiterals)
      numbers += fmt::format("literal {} 0x{:X} 0x{:X} 0x{:X} 0x{:X}\n", l[0], l[1], l[2], l[3], l[4]);

    if (WriteAll(output / (stem + ".hlsl"), recompiler.out) && WriteAll(output / (stem + ".txt"), numbers)) {
      std::printf("  %s -> %s\n", e.path().filename().string().c_str(), stem.c_str());
      ++ok;
    }
  }
  std::printf("%zu containers: %zu translated\n", total, ok);
  return total > 0 && ok == total ? 0 : 2;
} catch (const std::exception& error) {
  std::fprintf(stderr, "error: %s\n", error.what());
  return 1;
}
