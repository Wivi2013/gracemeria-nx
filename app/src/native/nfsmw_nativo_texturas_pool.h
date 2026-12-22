#pragma once

#include <rex/ui/vulkan/device.h>

#include <cstdint>
#include <string>
#include <vector>

namespace nfsmw::nativo {

inline constexpr uint32_t kBloquePoolInvalido = UINT32_MAX;

inline constexpr uint64_t kUnidadPoolBytes = 64ull * 1024ull;

struct EstadoPoolTexturas {
  bool activo = false;
  uint32_t tipo_memoria = UINT32_MAX;
  uint32_t slabs = 0;
  uint64_t bytes_reservados = 0;
  uint64_t bytes_en_uso = 0;
  uint64_t bytes_libres = 0;
  uint64_t bytes_mayor_hueco = 0;
  uint64_t texturas_vivas = 0;
  uint64_t texturas_colocadas = 0;
  uint64_t texturas_dedicadas = 0;
  uint64_t huecos_fallados = 0;
  uint64_t slabs_en_caliente = 0;
  uint64_t slabs_fallados = 0;
};

class PoolTexturas {
 public:
  PoolTexturas() = default;
  ~PoolTexturas();

  PoolTexturas(const PoolTexturas&) = delete;
  PoolTexturas& operator=(const PoolTexturas&) = delete;

  bool Iniciar(const rex::ui::vulkan::VulkanDevice* dispositivo, int32_t mb_cache_max);

  void Terminar();

  bool Activo() const { return activo_; }

  bool Reservar(const VkMemoryRequirements& requisitos, VkDeviceMemory& memoria_out,
                VkDeviceSize& offset_out, uint32_t& bloque_out);

  void Liberar(uint32_t bloque);

  void PorFotograma(uint64_t fotograma);

  void AnotarDedicada() { ++texturas_dedicadas_; }

  EstadoPoolTexturas Estado() const;

  std::string Resumen() const;

 private:
  struct Slab {
    VkDeviceMemory memoria = VK_NULL_HANDLE;
    uint32_t unidades = 0;
    uint32_t unidades_en_uso = 0;
    std::vector<uint64_t> ocupadas;
    std::vector<uint32_t> largo;
  };

  static constexpr uint64_t kHolguraBytes = 8ull << 20;
  static constexpr uint64_t kFotogramasEntreSlabs = 120;
  static constexpr uint32_t kMaxSlabs = 255;

  bool CrearSlab(bool en_caliente);
  bool ElegirTipoDeMemoria(uint32_t& tipo_out, uint64_t& alineacion_vista_out) const;

  const rex::ui::vulkan::VulkanDevice* dispositivo_ = nullptr;
  VkDevice device_ = VK_NULL_HANDLE;
  bool activo_ = false;
  uint32_t tipo_memoria_ = UINT32_MAX;
  uint64_t slab_bytes_ = 0;
  uint32_t slab_unidades_ = 0;
  uint32_t slabs_tope_ = 0;
  uint64_t ultimo_crecimiento_ = 0;
  std::vector<Slab> slabs_;

  uint64_t texturas_vivas_ = 0;
  uint64_t texturas_colocadas_ = 0;
  uint64_t texturas_dedicadas_ = 0;
  uint64_t huecos_fallados_ = 0;
  uint64_t slabs_en_caliente_ = 0;
  uint64_t slabs_fallados_ = 0;
};

}
