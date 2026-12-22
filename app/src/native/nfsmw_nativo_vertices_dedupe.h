#pragma once

#include <array>
#include <cstdint>

namespace nfsmw::nativo {

class DedupeVertices {
 public:
  static constexpr size_t kRanuras = 16384;

  void NuevoFotograma(uint64_t fotograma) {
    fotograma_ = fotograma == kVacia ? 0 : fotograma;
  }

  void Olvidar() {
    ++generacion_;
    ++olvidos_;
  }

  bool Buscar(uint64_t direccion, uint32_t bytes, uint32_t orden, uint64_t& offset,
              uint64_t huella = 0) {
    ++consultas_;
    const uint64_t clave = Clave(direccion, orden);
    const Entrada& e = tabla_[Indice(clave, bytes)];
    if (e.fotograma != fotograma_ || e.generacion != generacion_ || e.clave != clave ||
        e.bytes != bytes) {
      return false;
    }
    if (huella != 0 && e.huella != huella) {
      ++discrepancias_;
      return false;
    }
    ++aciertos_;
    bytes_ahorrados_ += bytes;
    offset = e.offset;
    return true;
  }

  void Anotar(uint64_t direccion, uint32_t bytes, uint32_t orden, uint64_t offset,
              uint64_t huella = 0) {
    const uint64_t clave = Clave(direccion, orden);
    Entrada& e = tabla_[Indice(clave, bytes)];
    if (e.fotograma == fotograma_ && e.generacion == generacion_ &&
        (e.clave != clave || e.bytes != bytes)) {
      ++colisiones_;
    }
    e.clave = clave;
    e.bytes = bytes;
    e.offset = offset;
    e.huella = huella;
    e.fotograma = fotograma_;
    e.generacion = generacion_;
  }

  uint64_t consultas() const { return consultas_; }
  uint64_t aciertos() const { return aciertos_; }
  uint64_t bytes_ahorrados() const { return bytes_ahorrados_; }
  uint64_t colisiones() const { return colisiones_; }
  uint64_t olvidos() const { return olvidos_; }
  uint64_t discrepancias() const { return discrepancias_; }

 private:
  static constexpr uint64_t kVacia = ~uint64_t(0);

  struct Entrada {
    uint64_t clave = 0;
    uint64_t offset = 0;
    uint64_t huella = 0;
    uint64_t fotograma = kVacia;
    uint32_t bytes = 0;
    uint32_t generacion = 0;
  };
  static_assert(sizeof(Entrada) == 40, "la entrada tiene que caber en 40 bytes");

  static uint64_t Clave(uint64_t direccion, uint32_t orden) {
    return (direccion << 2) | (uint64_t(orden) & 0x3);
  }

  static size_t Indice(uint64_t clave, uint32_t bytes) {
    uint64_t x = clave ^ (uint64_t(bytes) * 0x9E3779B97F4A7C15ull);
    x ^= x >> 30;
    x *= 0xBF58476D1CE4E5B9ull;
    x ^= x >> 27;
    return size_t(x) & (kRanuras - 1);
  }

  std::array<Entrada, kRanuras> tabla_{};
  uint64_t fotograma_ = 0;
  uint32_t generacion_ = 0;

  uint64_t consultas_ = 0;
  uint64_t aciertos_ = 0;
  uint64_t bytes_ahorrados_ = 0;
  uint64_t colisiones_ = 0;
  uint64_t olvidos_ = 0;
  uint64_t discrepancias_ = 0;
};

}
