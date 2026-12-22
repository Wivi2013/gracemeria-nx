#pragma once

#include <atomic>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <span>
#include <vector>

namespace masseffect::native {

struct FileShaders;

struct Shader {
  std::vector<uint8_t> original;
  std::vector<uint32_t> spirv;
  uint64_t fingerprint = 0;
  bool vertices = false;

  FileShaders* file = nullptr;
  uint64_t displacement = 0;
  uint32_t words = 0;
  uint64_t spirv_fingerprint = 0;
  uint32_t kills = 0;
  bool indexed() const { return file != nullptr; }

  const std::vector<uint32_t>& Spirv() const;

  struct Flag {
    std::atomic<bool> v{false};
    Flag() = default;
    Flag(const Flag& o) : v(o.v.load(std::memory_order_acquire)) {}
    Flag& operator=(const Flag& o) {
      v.store(o.v.load(std::memory_order_acquire), std::memory_order_release);
      return *this;
    }
  };
  mutable Flag ready;
  mutable std::vector<uint32_t> spirv_lazy;
};

struct StatsPreload {
  uint32_t inputs = 0;
  uint32_t already_resident = 0;
  uint64_t bytes = 0;
  bool error = false;
};

class LibraryShaders {
 public:
  LibraryShaders();
  ~LibraryShaders();
  LibraryShaders(const LibraryShaders&) = delete;
  LibraryShaders& operator=(const LibraryShaders&) = delete;

  void Load(std::span<const uint8_t> file);
  void Load(const std::filesystem::path& file);
  void LoadIndexed(const std::filesystem::path& package, const std::filesystem::path& index);
  const Shader* Search(std::span<const uint8_t> original) const;
  const std::vector<Shader>& shaders() const { return shaders_; }
  bool is_indexed() const { return file_ != nullptr; }

  StatsPreload Preload(std::vector<const Shader*> shaders, const std::atomic<bool>* stop) const;

 private:
  std::vector<Shader> shaders_;
  std::unique_ptr<FileShaders> file_;
};

std::vector<uint8_t> PackShaders(std::vector<Shader> shaders);

std::vector<uint8_t> IndexShaders(std::span<const uint8_t> package);

uint32_t CountKillsSpirv(std::span<const uint32_t> spirv);

}
