#pragma once

#include <cstdint>
#include <filesystem>
#include <span>
#include <vector>

namespace nfsmw::native {

struct Shader {
  std::vector<uint8_t> original;
  std::vector<uint32_t> spirv;
  uint64_t huella = 0;
  bool vertices = false;
};

class BibliotecaShaders {
 public:
  void Cargar(std::span<const uint8_t> archivo);
  void Cargar(const std::filesystem::path& archivo);
  const Shader* Buscar(std::span<const uint8_t> original) const;
  const std::vector<Shader>& shaders() const { return shaders_; }

 private:
  std::vector<Shader> shaders_;
};

std::vector<uint8_t> EmpaquetarShaders(std::vector<Shader> shaders);

}
