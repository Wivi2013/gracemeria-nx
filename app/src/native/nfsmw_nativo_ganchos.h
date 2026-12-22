#pragma once

#include <cstdint>

namespace nfsmw::nativo {

class ShadersNativos;
struct EntradaShader;

enum class FuncionDibujo : uint8_t {
  kVertices,
  kIndexados,
  kVerticesUP,
  kIndexadosUP,
};

struct RegistroDibujo {
  uint32_t vs = 0;
  uint32_t ps = 0;
  uint32_t args[4] = {};
  FuncionDibujo funcion = FuncionDibujo::kVertices;
  uint16_t vegetacion = 0;
  uint64_t sombra = 0;
};

constexpr uint32_t kGruposEspejo = 9;
struct InstantaneaEspejo {
  uint64_t mascara[kGruposEspejo] = {};
  uint32_t base_registro[kGruposEspejo] = {};
  uint32_t estado[kGruposEspejo][64] = {};
  uint32_t fetch[192] = {};
  uint32_t constantes[2048] = {};
};
void AprenderGrupoEspejo(uint32_t registro_base, uint64_t mascara, uint32_t desplazamiento);
bool LeerInstantanea(uint64_t secuencia, InstantaneaEspejo& salida);

constexpr uint32_t kMarcadorMagia = 0x4E465300;
constexpr uint32_t kMarcadorAplicar = 1;
constexpr uint32_t kMarcadorComprobar = 2;

inline bool TramoDeVolcado(uint32_t registro, uint32_t cuenta) {
  static constexpr uint8_t kTamano2000[8] = {16, 0, 21, 5, 12, 21, 38, 8};
  if (cuenta == 0) {
    return false;
  }
  if (registro >= 0x2000 && registro < 0x2400) {
    return (registro & 0x7Fu) + cuenta <= kTamano2000[(registro - 0x2000) >> 7];
  }
  if (registro >= 0x4000 && registro < 0x4800) {
    return registro + cuenta <= (registro < 0x4400 ? 0x4400u : 0x4800u);
  }
  if (registro >= 0x4800 && registro < 0x48C0) {
    return registro + cuenta <= 0x48C0;
  }
  if (registro >= 0x4900 && registro < 0x4928) {
    return registro + cuenta <= 0x4928;
  }
  return false;
}

void ActivarConsumidorMarcadores(bool activo);
void AnotarComprobacionMarcador(bool igual, uint32_t secuencia, uint32_t registro, uint32_t en_registros,
                                uint32_t en_marcador);

constexpr uint32_t kDibujoAplicar = 2;
constexpr uint32_t kDibujoComprobar = 3;
constexpr uint32_t kPalabrasDibujo = 9;
bool TomarDibujoEnCurso(RegistroDibujo& registro);
uint32_t DecidirModoDibujo();
void EntregarDibujo(const RegistroDibujo& registro, uint32_t modo, bool en_marcador);
void TerminarDibujo();
void AnotarComprobacionDibujo(bool igual, uint32_t que, const RegistroDibujo* busqueda, const RegistroDibujo* marcador);

constexpr uint16_t kVegHay = 1u << 0;
constexpr uint16_t kVegSi = 1u << 1;
constexpr uint16_t kVegOclusion = 1u << 2;
constexpr uint16_t kVegAjustes = 1u << 3;
constexpr uint16_t kVegBloque = 1u << 4;
constexpr uint16_t kVegDestinos = 1u << 5;
constexpr uint16_t kVegSaltaria = 1u << 6;
constexpr uint16_t kVegMuestra = 1u << 7;
constexpr uint32_t kVegMotivo = 8;
constexpr uint16_t kVegMotivoSinShaders = 1;
constexpr uint16_t kVegMotivoDesconocidos = 2;
constexpr uint16_t kVegMotivoModo = 3;
constexpr uint16_t kVegMotivoColor = 4;
constexpr uint16_t kVegMotivoSinDescarte = 5;

struct DetalleVegetacion {
  uint32_t modo = 0;
  uint32_t mascara = 0;
  uint32_t control = 0;
  int32_t vs = -1;
  int32_t ps = -1;
  uint32_t salidas = 0;
  bool descarta = false;
  bool estructura = false;
  bool ajustes = false;
  bool oclusion = false;
  bool temprana = false;
};

uint16_t DecidirVegetacion(FuncionDibujo funcion, uint8_t* base, uint32_t dispositivo, uint32_t r5, uint32_t r6,
                           uint32_t r7, bool& saltar);
void AnotarConsultaD3D(const uint8_t* base, uint32_t consulta, uint32_t banderas);
uint16_t IdentidadParaVegetacion(uint16_t banderas, bool con_sus_shaders);
void AnotarVegetacionAnillo(uint16_t banderas, const DetalleVegetacion& anillo);
void AnotarVegetacionModelo(uint16_t banderas, const DetalleVegetacion& anillo);

struct EstadisticasGanchos {
  uint64_t creados_vs = 0;
  uint64_t conocidos_vs = 0;
  uint64_t creados_ps = 0;
  uint64_t conocidos_ps = 0;
  uint64_t perdidos = 0;
};

void ActivarGanchos(ShadersNativos* shaders);
const ShadersNativos* BibliotecaActiva();

namespace ganchos_detalle {
const EntradaShader* IdentificarCreacion(const uint8_t* base, uint32_t direccion, bool vertices);
void RecordarCreacion(uint32_t objeto, const EntradaShader* entrada, bool vertices);
}

void AnotarDibujo(FuncionDibujo funcion, const uint8_t* base, uint32_t dispositivo, uint32_t r4,
                  uint32_t r5, uint32_t r6, uint32_t r7, uint16_t vegetacion = 0);

bool SacarDibujo(RegistroDibujo& registro);
const EntradaShader* ShaderDeObjeto(uint32_t objeto);
uint64_t GeneracionObjetos();
EstadisticasGanchos EstadisticasDeGanchos();

}
