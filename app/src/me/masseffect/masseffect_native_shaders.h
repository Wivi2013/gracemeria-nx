#pragma once

#include <array>
#include <atomic>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <span>
#include <vector>

namespace masseffect::native {
struct Shader;
struct StatsPreload;
}

namespace masseffect::native {

struct ElementVertex {
  uint16_t instruction = 0;
  uint8_t usage = 0;
  uint8_t usage_index = 0;
};

struct SamplerShader {
  uint16_t register_value = 0;
  uint16_t type = 0;
};

struct ShaderEntry {
  const masseffect::native::Shader* shader = nullptr;
  bool vertices = false;
  bool binding_per_register = false;
  uint32_t number = 0;
  std::vector<uint32_t> microcode;
  uint64_t fingerprint = 0;
  std::vector<ElementVertex> elements;
  std::vector<SamplerShader> samplers;
  std::array<uint16_t, 32> tfetch_filters{};
  bool filters_override = false;
  bool filters_conflict = false;
  std::array<int8_t, 32> tfetch_lod_bias{};
  uint32_t tfetch_register_lod = 0;
  uint32_t tfetch_no_computed_lod = 0;
  uint32_t tfetch_register_gradients = 0;
  uint32_t outputs = 0;
  std::vector<uint8_t> indexed_constants;
  bool reads_r0 = true;
  bool memexport = false;
  std::vector<uint8_t> memexport_constants;
  uint32_t kills = 0;
  bool discards = false;
  uint32_t constants_bytes = 256 * 16;
  struct Literal {
    uint16_t reg = 0;
    uint8_t mask = 0;
    std::array<uint32_t, 4> words{};
  };
  std::vector<Literal> literals;
  bool literals_known = false;
};

struct StatsShaders {
  uint64_t loads = 0;
  uint64_t distinct = 0;
  uint64_t identified = 0;
  uint64_t swizzle_variants = 0;
  uint64_t no_identify = 0;
  uint64_t ambiguous = 0;
};

class ShadersNative {
 public:
  ShadersNative();
  ~ShadersNative();

  bool Load(const std::filesystem::path& file, bool use_index = true);
  bool loaded() const;
  bool is_indexed() const;

  masseffect::native::StatsPreload PreloadSpirv(std::span<const uint64_t> fingerprints,
                                                     const std::atomic<bool>* stop) const;

  const ShaderEntry* IdentifyContainer(std::span<const uint8_t> container) const;

  const ShaderEntry* PerNumber(uint32_t number) const;

  const ShaderEntry* PerFingerprint(uint64_t fingerprint) const;

  const ShaderEntry* Identify(bool vertices, std::span<const uint32_t> microcode);

  StatsShaders Stats() const;

 private:
  struct Data;
  std::unique_ptr<Data> data_;
};

const char* UsageName(uint8_t usage);

bool FetchCoherent(const ShaderEntry& vs, std::span<const uint32_t> patched);

}
