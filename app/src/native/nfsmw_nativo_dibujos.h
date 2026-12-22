#pragma once

#include <rex/ui/vulkan/device.h>

#include <array>
#include <atomic>
#include <cstdint>
#include <memory>
#include <span>
#include <string>
#include <utility>
#include <vector>

namespace rex::memory {
class Memory;
}

namespace nfsmw::nativo {

struct EntradaShader;

struct ImagenNativa {
  VkImage imagen = VK_NULL_HANDLE;
  VkDeviceMemory memoria = VK_NULL_HANDLE;
  uint32_t pool_bloque = 0xFFFFFFFFu;
  VkImageView vista = VK_NULL_HANDLE;
  uint32_t ancho = 0;
  uint32_t alto = 0;
  uint32_t ancho_guest = 0;
  uint32_t alto_guest = 0;
  bool admite_destino_de_copia = true;
  VkFormat formato = VK_FORMAT_UNDEFINED;
  bool preparada = false;
  bool intercambio_rb = false;
  bool contenido_invalido = false;
  uint32_t resuelta_base = 0;
};

inline constexpr uint32_t kGpuOtros = 0;
inline constexpr uint32_t kGpuSombras = 1;
inline constexpr uint32_t kGpuEscena = 2;
inline constexpr uint32_t kGpuReflejo = 3;
inline constexpr uint32_t kGpu320 = 4;
inline constexpr uint32_t kGpuMenores = 5;
inline constexpr uint32_t kGpuCopias = 6;
inline constexpr uint32_t kGpuBorrados = 7;
inline constexpr uint32_t kGpuEscenaSinProfundidad = 8;
inline constexpr uint32_t kGpuHuecoEntreTrabajos = 9;
inline constexpr uint32_t kGpuCategorias = 10;
inline constexpr uint32_t kCubetasSwap = 11;

inline constexpr uint32_t kEtapasDibujo = 12;

class ContextoDestinos {
 public:
  virtual ~ContextoDestinos() = default;
  virtual VkCommandBuffer ComandosTrabajo() = 0;
  virtual VkCommandBuffer ComandosSubida() = 0;
  virtual uint64_t GeneracionComandos() const = 0;
  virtual ImagenNativa* DestinoColor(uint32_t base, uint32_t formato, uint32_t pitch) = 0;
  virtual ImagenNativa* DestinoProfundidad(uint32_t base, uint32_t formato, uint32_t pitch) = 0;
  virtual const ImagenNativa* TexturaResuelta(uint32_t direccion) = 0;
  virtual void LecturasDeProfundidadMuertas(bool muertas) { (void)muertas; }
  virtual void AnotarAreaDePase(const ImagenNativa* imagen, uint32_t ancho, uint32_t alto) {
    (void)imagen;
    (void)ancho;
    (void)alto;
  }
  virtual bool PaseDeCochesSombra(const ImagenNativa* profundidad, bool solo_profundidad) {
    (void)profundidad;
    (void)solo_profundidad;
    return false;
  }
  virtual void DibujoDeCochesSombra(bool exacto, uint32_t control_z) {
    (void)exacto;
    (void)control_z;
  }
  virtual uint32_t DireccionSombraCoches() const { return 0; }
  virtual const ImagenNativa* CompaneraSombraCoches(bool capaz, uint32_t ps) {
    (void)capaz;
    (void)ps;
    return nullptr;
  }
  virtual bool EnviarYEsperar() = 0;
  virtual bool EsperarGpuDelTodo() = 0;
  virtual void MarcarGpu(uint32_t categoria) = 0;
  virtual uint32_t EmpezarConsultaOclusion() = 0;
  virtual void TerminarConsultaOclusion(uint32_t indice) = 0;

  virtual uint32_t EmpezarConsultaVisibilidad(bool testigo) {
    (void)testigo;
    return UINT32_MAX;
  }
  virtual void TerminarConsultaVisibilidad(uint32_t indice) { (void)indice; }

  virtual uint32_t EmpezarEstadisticas(uint32_t categoria) = 0;
  virtual void TerminarEstadisticas(uint32_t indice) = 0;

  virtual uint32_t EmpezarEstadisticasDibujo(uint32_t etiqueta, uint32_t categoria) = 0;
  virtual void TerminarEstadisticasDibujo(uint32_t indice) = 0;
};

struct PeticionDibujo {
  const uint32_t* registros = nullptr;
  const EntradaShader* vs = nullptr;
  const EntradaShader* ps = nullptr;
  std::span<const uint32_t> vs_microcodigo;
  uint64_t generacion_vs = 0;
  uint64_t generacion_constantes_vs = 0;
  uint64_t generacion_constantes_ps = 0;
  uint64_t generacion_fetch = 0;
  uint64_t generacion_encuadre = 0;
  uint16_t vegetacion_juego = 0;
};

struct EstadisticasDibujos {
  uint64_t dibujados = 0;
  uint64_t rechazados = 0;
  uint64_t pipelines = 0;
  uint64_t texturas = 0;
  uint64_t subidas_textura = 0;
  uint64_t megas_subidos = 0;
  uint64_t megas_texturas = 0;
  uint64_t ms_pipelines = 0;
  uint64_t pases = 0;
  uint64_t envios_llenos = 0;
  uint64_t ns_envios_llenos = 0;
  uint64_t bytes_vertices = 0;
  uint64_t dedupe_aciertos = 0;
  uint64_t dedupe_bytes = 0;
  uint64_t dedupe_colisiones = 0;
  uint64_t bytes_indices = 0;
  uint64_t samplers = 0;
  uint64_t samplers_cache = 0;
  uint64_t ns_pases = 0;
  uint64_t ns_vertices = 0;
  uint64_t entradas_calculadas = 0;
  uint64_t ns_entradas = 0;
  uint64_t entradas_reutilizadas = 0;
  uint64_t pases_por_generacion = 0;
  uint64_t pases_por_destino = 0;
  uint64_t pases_reanudados = 0;
  uint64_t ns_render_pass = 0;
  uint64_t texels_pases = 0;
  std::array<uint64_t, kGpuCategorias> texels_por_categoria{};
  std::array<uint64_t, kGpuCategorias> pases_por_categoria{};
  std::array<uint64_t, kGpuCategorias> dibujos_por_categoria{};
  uint64_t dibujos_ps_inutil = 0;
  uint64_t dibujos_ps_necesario = 0;
  uint64_t sombras_alfa_activa = 0;
  uint64_t sombras_alfa_apagada = 0;
  std::array<uint64_t, kGpuCategorias> triangulos_por_categoria{};
  uint64_t envios_ubo = 0;
  uint64_t envios = 0;
  uint64_t compartidas_miradas = 0;
  uint64_t compartidas_cambiadas = 0;
  uint64_t bytes_repetidos_fotograma = 0;
  uint64_t bytes_iguales_anterior = 0;
  uint64_t ns_hash_vertices = 0;
  std::vector<std::pair<uint32_t, uint64_t>> causas;
  std::array<uint64_t, kEtapasDibujo> etapas_ns{};
  uint64_t escena_con_descarte = 0;
  uint64_t escena_sin_descarte = 0;
  uint64_t dibujados_cronometrados = 0;
  uint64_t vegetacion_pronto = 0;
};

class DibujosVulkan {
 public:
  static std::unique_ptr<DibujosVulkan> Crear(const rex::ui::vulkan::VulkanDevice* dispositivo,
                                              rex::memory::Memory* memoria,
                                              ContextoDestinos* contexto);
  virtual ~DibujosVulkan() = default;

  virtual bool Dibujar(const PeticionDibujo& peticion) = 0;
  virtual void TerminarPase() = 0;
  virtual bool BorrarProfundidadEnPase(VkCommandBuffer comandos, const ImagenNativa& imagen,
                                       float profundidad, uint32_t stencil) = 0;
  virtual bool BorrarColorEnPase(VkCommandBuffer comandos, const ImagenNativa& imagen, const VkClearColorValue& color,
                                 const VkRect2D& area) {
    (void)comandos;
    (void)imagen;
    (void)color;
    (void)area;
    return false;
  }
  virtual void AntesDeEnviar() = 0;
  virtual void UsarRanura(uint32_t ranura) = 0;
  virtual void OlvidarImagen(VkImage imagen) = 0;
  virtual void OlvidarVista(VkImageView vista) { (void)vista; }
  virtual bool SoltarTexturasPorFaltaDeMemoria() = 0;
  virtual void InvalidarTexturas() = 0;

  virtual void InvalidarImagenes(VkImage a, VkImage b) = 0;
  virtual EstadisticasDibujos Estadisticas() const = 0;
  virtual uint64_t Dibujados() const = 0;
  virtual void EsperarSubidas() = 0;
  virtual size_t CopiasPendientes() const { return 0; }
  virtual void OclusionAbierta(bool abierta) = 0;
};

extern std::atomic<uint32_t> g_sincronizaciones_anillo;

void InformeDiferido(std::string linea);

#define NFSMW_INFORME_ANILLO(...) ::nfsmw::nativo::InformeDiferido(fmt::format(__VA_ARGS__))

}
