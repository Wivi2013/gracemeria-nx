#pragma once

#include <cstdint>
#include <filesystem>
#include <memory>
#include <span>
#include <vector>

namespace nfsmw::native {
struct Shader;
}

namespace nfsmw::nativo {

struct ElementoVertice {
  uint16_t instruccion = 0;
  uint8_t uso = 0;
  uint8_t indice_uso = 0;
};

struct SamplerShader {
  uint16_t registro = 0;
  uint16_t tipo = 0;
  bool mapa_sombras = false;
};

struct EntradaShader {
  const nfsmw::native::Shader* shader = nullptr;
  bool vertices = false;
  uint32_t numero = 0;
  std::vector<uint32_t> microcodigo;
  uint64_t huella = 0;
  std::vector<ElementoVertice> elementos;
  std::vector<uint32_t> exportes;
  std::vector<SamplerShader> samplers;
  uint32_t salidas = 0;
  uint32_t kills = 0;
  bool descarta = false;
  bool sombra_minimo = false;
  uint32_t constantes_bytes = 256 * 16;
};

struct EstadisticasShaders {
  uint64_t cargas = 0;
  uint64_t distintos = 0;
  uint64_t identificados = 0;
  uint64_t sin_identificar = 0;
  uint64_t ambiguos = 0;
};

class ShadersNativos {
 public:
  ShadersNativos();
  ~ShadersNativos();

  bool Cargar(const std::filesystem::path& archivo);
  bool cargada() const;

  const EntradaShader* IdentificarContenedor(std::span<const uint8_t> contenedor) const;

  const EntradaShader* IdentificarParteVirtual(std::span<const uint8_t> parte_virtual, bool vertices) const;

  const EntradaShader* PorNumero(uint32_t numero) const;

  const EntradaShader* Identificar(bool vertices, std::span<const uint32_t> microcodigo);

  EstadisticasShaders Estadisticas() const;

 private:
  struct Datos;
  std::unique_ptr<Datos> datos_;
};

const char* NombreUso(uint8_t uso);

bool FetchCoherentes(const EntradaShader& vs, std::span<const uint32_t> parcheado);

}
