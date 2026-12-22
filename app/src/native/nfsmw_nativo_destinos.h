#pragma once

#include "nfsmw_nativo_dibujos.h"

#include <array>
#include <cstdint>
#include <memory>
#include <vector>

namespace rex::memory {
class Memory;
}
namespace rex::ui {
class Presenter;
}
namespace rex::ui::vulkan {
class VulkanDevice;
}

namespace nfsmw::nativo {

struct RegistrosCopia {
  uint32_t rb_surface_info = 0;
  uint32_t rb_color_info[4] = {};
  uint32_t rb_depth_info = 0;
  uint32_t rb_copy_control = 0;
  uint32_t rb_copy_dest_base = 0;
  uint32_t rb_copy_dest_pitch = 0;
  uint32_t rb_copy_dest_info = 0;
  uint32_t rb_color_clear = 0;
  uint32_t rb_color_clear_lo = 0;
  uint32_t rb_depth_clear = 0;
  uint32_t pa_sc_window_offset = 0;
  uint32_t pa_sc_window_scissor_tl = 0;
  uint32_t pa_sc_window_scissor_br = 0;
  uint32_t pa_su_sc_mode_cntl = 0;
  uint32_t pa_su_vtx_cntl = 0;
  uint32_t fetch_vertices[2] = {};
};

struct TexturaSwap {
  uint32_t dword[6] = {};
};

class DestinosNativos {
 public:
  static std::unique_ptr<DestinosNativos> Crear(const rex::ui::vulkan::VulkanDevice* dispositivo,
                                                rex::memory::Memory* memoria);
  virtual ~DestinosNativos() = default;

  virtual bool Copiar(const RegistrosCopia& registros) = 0;

  virtual bool Presentar(rex::ui::Presenter* presentador, const TexturaSwap& swap, uint32_t ancho,
                         uint32_t alto) = 0;

  virtual void RampaGamma(const std::array<std::array<uint16_t, 3>, 256>& rampa) = 0;

  virtual void EmpezarOclusion(uint32_t base) = 0;
  virtual bool TerminarOclusion(uint32_t base, uint64_t& muestras) = 0;
  virtual void EstadisticasOclusion(uint64_t valores[5]) const = 0;

  virtual bool Dibujar(const PeticionDibujo& peticion) = 0;
  virtual EstadisticasDibujos EstadisticasDeDibujos() const = 0;
  virtual void EsperarSubidas() = 0;
  virtual size_t CopiasPendientes() const { return 0; }

  virtual uint64_t CopiasProfundidad() const = 0;
  virtual uint64_t BorradosProfundidad() const = 0;
  virtual void Estadisticas(uint64_t& copias, uint64_t& borrados, uint64_t& presentados,
                            uint64_t& rechazos) const = 0;
  virtual void TiempoGpu(uint64_t& nanosegundos, uint64_t& trabajos) const = 0;
  virtual uint64_t MarcaGpuFinalNs() const = 0;
  virtual uint64_t TrabajosMarcasPrecisas() const = 0;
  virtual void EsperasGpu(uint64_t& veces, uint64_t& nanosegundos) const = 0;
  virtual void DuracionTrabajosGpu(uint64_t& veces, uint64_t& nanosegundos) const = 0;
  virtual void CosteGrabar(uint64_t coste[6]) const = 0;
  virtual void TiempoGpuPorCategoria(
      std::array<uint64_t, kGpuCategorias>& nanosegundos) const = 0;
  virtual void EstadisticasPipeline(std::array<uint64_t, kGpuCategorias>& fragmentos,
                                    std::array<uint64_t, kGpuCategorias>& vertices,
                                    std::array<uint64_t, kGpuCategorias>& primitivas) const = 0;
  virtual void CopiasPorTamano(std::array<uint64_t, 4>& copias,
                               std::array<uint64_t, 4>& pixeles) const = 0;
  virtual void EstadisticasPorShader(std::vector<uint64_t>& fragmentos,
                                     std::vector<uint64_t>& dibujos,
                                     uint64_t& fotogramas) const = 0;
  virtual void IntervalosEntreSwaps(std::array<uint64_t, kCubetasSwap>& cubetas, uint64_t& solapes,
                                    double& peor_ms) const = 0;
  virtual void CostePresentar(uint64_t coste[12]) const = 0;
};

}
