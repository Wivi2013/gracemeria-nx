#include "nfsmw_nativo_ganchos.h"

#include "nfsmw_nativo_shaders.h"

#include <rex/cvar.h>
#include <rex/hook.h>
#include <rex/logging.h>
#include "nfsmw_informe_diferido.h"

#include <rex/filesystem.h>
#include <rex/system/kernel_state.h>
#include <rex/system/xmemory.h>

#include <atomic>
#include <chrono>
#include <cstdio>
#include <filesystem>
#include <mutex>
#include <unordered_set>
#include <vector>
#include <span>
#include <unordered_map>
#include <array>
#include <string>

REXCVAR_DEFINE_BOOL(banjo_volcar_shaders_en_sitio, false, "Nuts&Bolts/Graphics",
                    "Dump the in-place shader containers (objects the game builds from its bundles, which never go "
                    "through CreateVertexShader/CreatePixelShader) to a 'shaders' folder next to the exe, as "
                    "<v|p>_<hash>.bin, the first time each is bound. Feeds the native renderer's shader library.");

REXCVAR_DEFINE_BOOL(nfsmw_nativo_sombra_d3d, false, "NFSMW",
                    "Renderizador nativo (24/09, fase 1 del renderizador a nivel de Direct3D): en 1 de cada 64 "
                    "dibujos fotografia el espejo de registros del dispositivo y el anillo lo compara con lo que "
                    "lee de los paquetes (linea «sombra D3D»). No cambia lo que se dibuja")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);

REXCVAR_DEFINE_BOOL(nfsmw_d3d_marcador_registro, false, "NFSMW",
                    "Renderizador nativo (25/09, fase 2b del renderizador a nivel de Direct3D): el marcador del "
                    "FlushState de cada Draw* lleva su registro (VS, PS, argumentos) y el anillo lo usa sin la cola "
                    "ni la busqueda de EmparejarDibujo. Empieza comprobando contra la busqueda y se apaga solo al "
                    "primer desacuerdo. false = como antes")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);

REXCVAR_DEFINE_BOOL(nfsmw_d3d_vegetacion_juego, false, "NFSMW",
                    "Renderizador nativo (25/09, build 184): los DrawVertices y DrawIndexedVertices que el anillo "
                    "tiraria como vegetacion del mapa de sombras (sin color, con prueba de alfa o descarte) se saltan "
                    "enteros en el hilo del juego: sin FlushState, DRAW_INDX ni registro. Empieza mirando (el anillo "
                    "comprueba el veredicto de cada dibujo) y se apaga solo al primer desacuerdo. false = como antes")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DECLARE(bool, nfsmw_nativo_ps_solo_alfa);
REXCVAR_DECLARE(int32_t, nfsmw_nativo_ps_solo_alfa_alternar_s);
REXCVAR_DECLARE(bool, nfsmw_sombras_sin_vegetacion);

namespace nfsmw::nativo {
namespace {

constexpr uint32_t kDispositivoVs = 0x3198;
constexpr uint32_t kDispositivoPs = 0x3194;

constexpr uint32_t kTamanoCola = uint32_t(1) << 16;

std::atomic<ShadersNativos*> g_shaders{nullptr};

std::mutex g_mutex;
std::unordered_map<uint32_t, const EntradaShader*> g_objetos;
std::atomic<uint64_t> g_generacion{0};
std::atomic<uint64_t> g_creados_vs{0};
std::atomic<uint64_t> g_conocidos_vs{0};
std::atomic<uint64_t> g_creados_ps{0};
std::atomic<uint64_t> g_conocidos_ps{0};
std::atomic<uint32_t> g_avisos{0};

RegistroDibujo g_cola[kTamanoCola];
std::atomic<uint32_t> g_escritura{0};
std::atomic<uint32_t> g_lectura{0};
std::atomic<uint64_t> g_perdidos{0};

uint32_t LeerBE(const uint8_t* p) {
  return uint32_t(p[0]) << 24 | uint32_t(p[1]) << 16 | uint32_t(p[2]) << 8 | p[3];
}

constexpr uint32_t kFotoCada = 64;
constexpr uint32_t kFotos = 256;
constexpr uint32_t kDispositivoFetch = 0x480;
constexpr uint32_t kDispositivoConstantesVs = 0x780;
constexpr uint32_t kDispositivoConstantesPs = 0x1780;

std::atomic<uint64_t> g_mascara_grupo[kGruposEspejo];
std::atomic<uint32_t> g_desplazamiento_grupo[kGruposEspejo];

struct Foto {
  std::atomic<uint64_t> secuencia{0};
  InstantaneaEspejo datos;
};
Foto g_fotos[kFotos];
uint64_t g_siguiente_foto = 1;
uint32_t g_contador_fotos = 0;

int GrupoDe(uint32_t registro_base) {
  if (registro_base >= 0x2000 && registro_base < 0x2400 && (registro_base & 0x7F) == 0) {
    return int((registro_base - 0x2000) >> 7);
  }
  return registro_base == 0x4900 ? 8 : -1;
}

constexpr uint64_t kComprobacionesDibujo = 20000;
constexpr uint64_t kComprobarDibujoCada = 1024;
RegistroDibujo g_dibujo_en_curso;
bool g_dibujo_pendiente = false;
uint64_t g_turno_dibujo = 0;
std::atomic<bool> g_dibujo_apagado{false};
std::atomic<bool> g_dibujo_aplicando{false};
std::atomic<uint64_t> g_dibujo_iguales{0};
std::atomic<bool> g_dibujo_distinto{false};
uint32_t g_dibujo_que = 0;
RegistroDibujo g_dibujo_busqueda;
RegistroDibujo g_dibujo_marcador;
bool g_dibujo_hay_busqueda = false;
bool g_dibujo_hay_marcador = false;
uint64_t g_i_dibujos = 0;
uint64_t g_i_en_marcador = 0;
uint64_t g_i_comprobando = 0;
uint64_t g_i_por_cola = 0;
uint64_t g_i_sin_flushstate = 0;
int64_t g_i_siguiente_ms = 0;

bool DibujoEnMarcador() {
  static const bool activo = REXCVAR_GET(nfsmw_d3d_marcador_registro);
  return activo && !g_dibujo_apagado.load(std::memory_order_relaxed);
}

void EncolarDibujo(const RegistroDibujo& registro) {
  const uint32_t escritura = g_escritura.load(std::memory_order_relaxed);
  const uint32_t siguiente = (escritura + 1) & (kTamanoCola - 1);
  if (siguiente == g_lectura.load(std::memory_order_acquire)) {
    g_perdidos.fetch_add(1, std::memory_order_relaxed);
    return;
  }
  g_cola[escritura] = registro;
  g_escritura.store(siguiente, std::memory_order_release);
}

void ApagarDibujo() {
  if (g_dibujo_apagado.load(std::memory_order_relaxed)) {
    return;
  }
  g_dibujo_apagado.store(true, std::memory_order_relaxed);
  static constexpr const char* kQue[] = {
      "?", "los registros dan shaders distintos", "?",
      "la busqueda no encuentra registro y la identidad del anillo da otros shaders"};
  const RegistroDibujo& b = g_dibujo_busqueda;
  const RegistroDibujo& m = g_dibujo_marcador;
  REXLOG_ERROR("[d3d_marcador] registro de dibujo: DIFERENCIA con la busqueda del anillo ({}): busqueda {} (funcion "
               "{} tipo {} VS {:08X} PS {:08X}), marcador {} (funcion {} tipo {} VS {:08X} PS {:08X}). Fase 2b APAGADA "
               "para el resto de la sesion: los registros vuelven a la cola",
               kQue[g_dibujo_que < 4 ? g_dibujo_que : 0], g_dibujo_hay_busqueda ? "con registro" : "sin registro",
               int(b.funcion), b.args[0], b.vs, b.ps, g_dibujo_hay_marcador ? "con registro" : "sin registro",
               int(m.funcion), m.args[0], m.vs, m.ps);
}

void InformeDibujo() {
  const int64_t ahora = std::chrono::duration_cast<std::chrono::milliseconds>(
                            std::chrono::steady_clock::now().time_since_epoch())
                            .count();
  if (ahora < g_i_siguiente_ms) {
    return;
  }
  const bool primero = g_i_siguiente_ms == 0;
  g_i_siguiente_ms = ahora + 10000;
  if (!primero) {
    NFSMW_INFORME_DIFERIDO("[d3d_marcador] registro de dibujo (fase 2b), ultimos 10 s: {} en el marcador ({} comprobando), {} "
                "por la cola, {} sin FlushState | fase {} | comprobados en el anillo {} de {}",
                g_i_en_marcador, g_i_comprobando, g_i_por_cola, g_i_sin_flushstate,
                g_dibujo_apagado.load(std::memory_order_relaxed)     ? "APAGADA"
                : g_dibujo_aplicando.load(std::memory_order_relaxed) ? "aplicando"
                                                                     : "mirando",
                g_dibujo_iguales.load(std::memory_order_relaxed), kComprobacionesDibujo);
  }
  g_i_en_marcador = g_i_comprobando = g_i_por_cola = g_i_sin_flushstate = 0;
}

}


namespace ganchos_detalle {

const EntradaShader* IdentificarCreacion(const uint8_t* base, uint32_t direccion, bool vertices) {
  ShadersNativos* shaders = g_shaders.load(std::memory_order_acquire);
  if (!shaders || !direccion || direccion > UINT32_MAX - 24) {
    return nullptr;
  }
  const uint8_t* p = base + direccion;
  const uint32_t magia = LeerBE(p);
  if (magia != (vertices ? 0x102A1101u : 0x102A1100u) && magia != (vertices ? 0x102A0E01u : 0x102A0E00u)) {
    return nullptr;
  }
  const uint64_t total = uint64_t(LeerBE(p + 4)) + LeerBE(p + 8);
  if (total < 24 || total > 65536 || uint64_t(direccion) + total > (uint64_t(1) << 32)) {
    return nullptr;
  }
  return shaders->IdentificarContenedor(std::span<const uint8_t>(p, size_t(total)));
}

void RecordarCreacion(uint32_t objeto, const EntradaShader* entrada, bool vertices) {
  if (!g_shaders.load(std::memory_order_acquire)) {
    return;
  }
  (vertices ? g_creados_vs : g_creados_ps).fetch_add(1, std::memory_order_relaxed);
  if (entrada) {
    (vertices ? g_conocidos_vs : g_conocidos_ps).fetch_add(1, std::memory_order_relaxed);
  } else if (g_avisos.fetch_add(1, std::memory_order_relaxed) < 16) {
    REXLOG_WARN("[nativo] C5b: {} shader creado en {:08X} que no esta en la biblioteca",
                vertices ? "vertex" : "pixel", objeto);
  }
  if (!objeto) {
    return;
  }
  std::lock_guard<std::mutex> cerrojo(g_mutex);
  if (entrada) {
    g_objetos.insert_or_assign(objeto, entrada);
  } else {
    g_objetos.erase(objeto);
  }
  g_generacion.fetch_add(1, std::memory_order_acq_rel);
}

}

const ShadersNativos* BibliotecaActiva() {
  return g_shaders.load(std::memory_order_acquire);
}

void ActivarGanchos(ShadersNativos* shaders) {
  g_shaders.store(shaders, std::memory_order_release);
  if (!shaders) {
    std::lock_guard<std::mutex> cerrojo(g_mutex);
    g_objetos.clear();
    g_generacion.fetch_add(1, std::memory_order_acq_rel);
  }
}

namespace {

constexpr uint32_t kVirtualPs = 0x28, kVirtualVs = 0x368;
constexpr uint32_t kFisicaPs = 0x18, kFisicaVs = 0x20;

struct Reciente {
  uint32_t objeto = 0;
  uint64_t generacion = 0;
};
Reciente g_recientes[2][64];
std::unordered_map<uint32_t, uint64_t> g_desconocidos;
std::unordered_set<uint64_t> g_volcados;
std::atomic<uint32_t> g_en_sitio_conocidos{0}, g_en_sitio_desconocidos{0};

uint64_t EtiquetaCabecera(const uint8_t* p) {
  uint64_t h = 1469598103934665603ull;
  for (int i = 0; i < 48; ++i) h = (h ^ p[i]) * 1099511628211ull;
  return h;
}

void VolcarContenedor(const std::vector<uint8_t>& c, bool vertices) {
  uint64_t h = 1469598103934665603ull;
  for (uint8_t b : c) h = (h ^ b) * 1099511628211ull;
  if (!g_volcados.insert(h).second) return;
  const auto carpeta = rex::filesystem::GetExecutableFolder() / "shaders";
  std::error_code ec;
  std::filesystem::create_directories(carpeta, ec);
  char nombre[40];
  std::snprintf(nombre, sizeof(nombre), "%c_%016llx.bin", vertices ? 'v' : 'p', (unsigned long long)h);
  if (FILE* f = std::fopen((carpeta / nombre).string().c_str(), "wb")) {
    std::fwrite(c.data(), 1, c.size(), f);
    std::fclose(f);
  }
}

const EntradaShader* IdentificarEnSitio(const uint8_t* base, uint32_t objeto, bool vertices, uint64_t& etiqueta) {
  const uint32_t desplazamiento = vertices ? kVirtualVs : kVirtualPs;
  const uint8_t* v = base + objeto + desplazamiento;
  etiqueta = EtiquetaCabecera(v);
  if (LeerBE(v) != (vertices ? 0x102A1101u : 0x102A1100u)) return nullptr;
  const uint32_t virtuales = LeerBE(v + 4), fisicos = LeerBE(v + 8);
  if (virtuales < 36 || virtuales > 65536 || !fisicos || fisicos > 65536 || (fisicos & 3)) return nullptr;
  const uint32_t gpu = LeerBE(base + objeto + (vertices ? kFisicaVs : kFisicaPs));
  if (!gpu) return nullptr;
  const uint8_t* p = rex::system::kernel_state()->memory()->TranslateVirtual(gpu);
  std::vector<uint8_t> contenedor(size_t(virtuales) + fisicos);
  std::memcpy(contenedor.data(), v, virtuales);
  std::memcpy(contenedor.data() + virtuales, p, fisicos);
  static const bool volcar = REXCVAR_GET(banjo_volcar_shaders_en_sitio);
  if (volcar) VolcarContenedor(contenedor, vertices);
  ShadersNativos* shaders = g_shaders.load(std::memory_order_acquire);
  if (!shaders) return nullptr;
  const EntradaShader* e = shaders->IdentificarContenedor(contenedor);
  if (!e) e = shaders->IdentificarParteVirtual(std::span<const uint8_t>(contenedor.data(), virtuales), vertices);
  return e;
}

void AsegurarObjeto(const uint8_t* base, uint32_t objeto, bool vertices) {
  if (!objeto) return;
  Reciente& r = g_recientes[vertices ? 1 : 0][(objeto >> 4) & 63];
  const uint64_t generacion = g_generacion.load(std::memory_order_acquire);
  if (r.objeto == objeto && r.generacion == generacion) return;
  {
    std::lock_guard<std::mutex> cerrojo(g_mutex);
    if (g_objetos.count(objeto) == 0) {
      uint64_t etiqueta = 0;
      const auto it = g_desconocidos.find(objeto);
      const uint8_t* v = base + objeto + (vertices ? kVirtualVs : kVirtualPs);
      if (it == g_desconocidos.end() || it->second != EtiquetaCabecera(v)) {
        if (const EntradaShader* e = IdentificarEnSitio(base, objeto, vertices, etiqueta)) {
          g_objetos.insert_or_assign(objeto, e);
          g_desconocidos.erase(objeto);
          g_generacion.fetch_add(1, std::memory_order_acq_rel);
          g_en_sitio_conocidos.fetch_add(1, std::memory_order_relaxed);
        } else {
          g_desconocidos[objeto] = etiqueta;
          if (g_en_sitio_desconocidos.fetch_add(1, std::memory_order_relaxed) < 16) {
            REXLOG_WARN("[banjo] {} object {:08X} bound but not in the shader library (signature {:08X})",
                        vertices ? "VS" : "PS", objeto, LeerBE(v));
          }
        }
      }
    }
  }
  r.objeto = objeto;
  r.generacion = g_generacion.load(std::memory_order_acquire);
}

}

void AnotarDibujo(FuncionDibujo funcion, const uint8_t* base, uint32_t dispositivo, uint32_t r4,
                  uint32_t r5, uint32_t r6, uint32_t r7, uint16_t vegetacion) {
  if (!dispositivo) {
    return;
  }
  if (!g_shaders.load(std::memory_order_relaxed)) {
    static const bool volcar = REXCVAR_GET(banjo_volcar_shaders_en_sitio);
    if (volcar) {
      AsegurarObjeto(base, LeerBE(base + dispositivo + kDispositivoVs), true);
      AsegurarObjeto(base, LeerBE(base + dispositivo + kDispositivoPs), false);
    }
    return;
  }
  RegistroDibujo registro;
  registro.vs = LeerBE(base + dispositivo + kDispositivoVs);
  registro.ps = LeerBE(base + dispositivo + kDispositivoPs);
  AsegurarObjeto(base, registro.vs, true);
  AsegurarObjeto(base, registro.ps, false);
  registro.args[0] = r4;
  registro.args[1] = r5;
  registro.args[2] = r6;
  registro.args[3] = r7;
  registro.funcion = funcion;
  registro.sombra = 0;
  registro.vegetacion = vegetacion;
  static const bool sombra = REXCVAR_GET(nfsmw_nativo_sombra_d3d);
  if (sombra && ++g_contador_fotos % kFotoCada == 0) {
    const uint64_t secuencia = g_siguiente_foto++;
    Foto& foto = g_fotos[secuencia % kFotos];
    foto.secuencia.store(0, std::memory_order_release);
    InstantaneaEspejo& d = foto.datos;
    const uint8_t* disp = base + dispositivo;
    for (uint32_t g = 0; g < kGruposEspejo; ++g) {
      const uint32_t desp = g_desplazamiento_grupo[g].load(std::memory_order_relaxed);
      d.mascara[g] = desp ? g_mascara_grupo[g].load(std::memory_order_relaxed) : 0;
      d.base_registro[g] = g < 8 ? 0x2000 + g * 0x80 : 0x4900;
      if (!desp) {
        continue;
      }
      for (uint32_t i = 0; i < 64; ++i) {
        if ((d.mascara[g] >> (63 - i)) & 1) {
          d.estado[g][i] = LeerBE(disp + desp + i * 4);
        }
      }
    }
    for (uint32_t i = 0; i < 192; ++i) {
      d.fetch[i] = LeerBE(disp + kDispositivoFetch + i * 4);
    }
    for (uint32_t i = 0; i < 1024; ++i) {
      d.constantes[i] = LeerBE(disp + kDispositivoConstantesVs + i * 4);
      d.constantes[1024 + i] = LeerBE(disp + kDispositivoConstantesPs + i * 4);
    }
    foto.secuencia.store(secuencia, std::memory_order_release);
    registro.sombra = secuencia;
  }
  if (DibujoEnMarcador()) {
    if (g_dibujo_pendiente) {
      EncolarDibujo(g_dibujo_en_curso);
      ++g_i_sin_flushstate;
    }
    g_dibujo_en_curso = registro;
    g_dibujo_pendiente = true;
    if ((++g_i_dibujos & 4095) == 0) {
      InformeDibujo();
    }
    return;
  }
  EncolarDibujo(registro);
}

bool TomarDibujoEnCurso(RegistroDibujo& registro) {
  if (!g_dibujo_pendiente) {
    return false;
  }
  g_dibujo_pendiente = false;
  registro = g_dibujo_en_curso;
  return true;
}

uint32_t DecidirModoDibujo() {
  if (!DibujoEnMarcador()) {
    return 0;
  }
  if (g_dibujo_distinto.load(std::memory_order_relaxed)) {
    std::atomic_thread_fence(std::memory_order_acquire);
    ApagarDibujo();
    return 0;
  }
  if (!g_dibujo_aplicando.load(std::memory_order_relaxed)) {
    const uint64_t iguales = g_dibujo_iguales.load(std::memory_order_relaxed);
    if (iguales < kComprobacionesDibujo) {
      return kDibujoComprobar;
    }
    g_dibujo_aplicando.store(true, std::memory_order_relaxed);
    REXLOG_INFO("[d3d_marcador] registro de dibujo: {} dibujos comprobados contra la busqueda del anillo, 0 "
                "desacuerdos: el marcador lleva ya el registro y el anillo no busca (1 de cada {} se sigue "
                "comprobando)",
                iguales, kComprobarDibujoCada);
  }
  return (++g_turno_dibujo & (kComprobarDibujoCada - 1)) == 0 ? kDibujoComprobar : kDibujoAplicar;
}

void EntregarDibujo(const RegistroDibujo& registro, uint32_t modo, bool en_marcador) {
  if (!en_marcador) {
    ++g_i_por_cola;
    EncolarDibujo(registro);
    return;
  }
  ++g_i_en_marcador;
  if (modo == kDibujoComprobar) {
    ++g_i_comprobando;
    EncolarDibujo(registro);
  }
}

void TerminarDibujo() {
  if (!g_dibujo_pendiente) {
    return;
  }
  g_dibujo_pendiente = false;
  ++g_i_sin_flushstate;
  EncolarDibujo(g_dibujo_en_curso);
}

void AnotarComprobacionDibujo(bool igual, uint32_t que, const RegistroDibujo* busqueda,
                              const RegistroDibujo* marcador) {
  if (igual) {
    g_dibujo_iguales.store(g_dibujo_iguales.load(std::memory_order_relaxed) + 1, std::memory_order_relaxed);
    return;
  }
  if (g_dibujo_distinto.load(std::memory_order_relaxed)) {
    return;
  }
  g_dibujo_que = que;
  g_dibujo_hay_busqueda = busqueda != nullptr;
  if (busqueda) {
    g_dibujo_busqueda = *busqueda;
  }
  g_dibujo_hay_marcador = marcador != nullptr;
  if (marcador) {
    g_dibujo_marcador = *marcador;
  }
  g_dibujo_distinto.store(true, std::memory_order_release);
}

void AprenderGrupoEspejo(uint32_t registro_base, uint64_t mascara, uint32_t desplazamiento) {
  const int g = GrupoDe(registro_base);
  if (g < 0 || !desplazamiento) {
    return;
  }
  uint32_t esperado = 0;
  g_desplazamiento_grupo[g].compare_exchange_strong(esperado, desplazamiento, std::memory_order_relaxed);
  const uint64_t antes = g_mascara_grupo[g].load(std::memory_order_relaxed);
  if ((antes | mascara) != antes) {
    g_mascara_grupo[g].store(antes | mascara, std::memory_order_relaxed);
  }
}

bool LeerInstantanea(uint64_t secuencia, InstantaneaEspejo& salida) {
  const Foto& foto = g_fotos[secuencia % kFotos];
  if (foto.secuencia.load(std::memory_order_acquire) != secuencia) {
    return false;
  }
  salida = foto.datos;
  std::atomic_thread_fence(std::memory_order_acquire);
  return foto.secuencia.load(std::memory_order_relaxed) == secuencia;
}

bool SacarDibujo(RegistroDibujo& registro) {
  const uint32_t lectura = g_lectura.load(std::memory_order_relaxed);
  if (lectura == g_escritura.load(std::memory_order_acquire)) {
    return false;
  }
  registro = g_cola[lectura];
  g_lectura.store((lectura + 1) & (kTamanoCola - 1), std::memory_order_release);
  return true;
}

const EntradaShader* ShaderDeObjeto(uint32_t objeto) {
  std::lock_guard<std::mutex> cerrojo(g_mutex);
  const auto it = g_objetos.find(objeto);
  return it != g_objetos.end() ? it->second : nullptr;
}

uint64_t GeneracionObjetos() {
  return g_generacion.load(std::memory_order_acquire);
}

namespace {
namespace vegetacion {

constexpr uint64_t kComprobaciones = 200000;
constexpr uint64_t kMuestraCada = 4096;
constexpr uint32_t kModoEdram = 0x2D94;
constexpr uint32_t kMascaraColor = 0x2D1C;
constexpr uint32_t kControlColor = 0x2D7C;
constexpr uint32_t kIndiceBase = 0x2D14;
constexpr uint32_t kSucios20 = 0x20;
constexpr uint32_t kSucios28 = 0x28;
constexpr uint32_t kSucios30 = 0x30;
constexpr uint32_t kBloques = 0x28C0;
constexpr uint8_t kBloquesMascara = 0x3F;
constexpr uint32_t kTipoOclusion = 9;
constexpr uint32_t kMaxConsultas = 16;

enum Que : uint32_t { kQueNada, kQueJuegoSi, kQueAnilloSi, kQueOclusion, kQueSinIdentidad, kQueModelo, kQues };

int8_t g_activo = -1;
bool g_aplicando = false;
bool g_apagado = false;
bool g_ajustes = false;
uint64_t g_turno = 0;
uint64_t g_mirados_total = 0;
struct Memo {
  uint32_t objeto = 0;
  const EntradaShader* entrada = nullptr;
};
std::array<Memo, 32> g_memo{};
uint64_t g_memo_generacion = UINT64_MAX;
int64_t g_i_siguiente_ms = 0;
uint64_t g_i_mirados = 0;
uint64_t g_i_si = 0;
uint64_t g_i_saltados = 0;
uint64_t g_i_muestras = 0;
uint64_t g_i_bloque = 0;
uint64_t g_i_destinos = 0;
uint64_t g_i_oclusion = 0;
uint64_t g_i_ajustes = 0;
uint64_t g_i_cuenta = 0;
std::array<uint32_t, 64> g_i_bloques{};

std::mutex g_consultas_cerrojo;
std::array<uint32_t, kMaxConsultas> g_consultas{};
uint32_t g_n_consultas = 0;
std::atomic<uint32_t> g_consultas_abiertas{0};

enum Contador : uint32_t {
  kSiSi,
  kNoNo,
  kSiNo,
  kNoSi,
  kNoSiBloque,
  kNoSiDestinos,
  kNoSiOclusion,
  kNoSiAjustes,
  kNoSiCuenta,
  kAjustesDistintos,
  kSinComparar,
  kAcuerdos,
  kMuestrasBien,
  kContadores
};
alignas(64) std::atomic<uint64_t> g_contadores[kContadores];
alignas(64) std::array<uint64_t, kContadores> g_previos{};
alignas(64) std::atomic<bool> g_distinto{false};
uint32_t g_que = kQueNada;
uint16_t g_banderas = 0;
DetalleVegetacion g_detalle;

uint64_t LeerBE64(const uint8_t* p) {
  return (uint64_t(LeerBE(p)) << 32) | LeerBE(p + 4);
}

void EscribirBE(uint8_t* p, uint32_t valor) {
  p[0] = uint8_t(valor >> 24);
  p[1] = uint8_t(valor >> 16);
  p[2] = uint8_t(valor >> 8);
  p[3] = uint8_t(valor);
}

const char* SiNo(bool valor) {
  return valor ? "si" : "no";
}

inline void Contar(Contador c) {
  g_contadores[c].store(g_contadores[c].load(std::memory_order_relaxed) + 1, std::memory_order_relaxed);
}

void Desacuerdo(Que que, uint16_t banderas, const DetalleVegetacion& anillo) {
  if (g_distinto.load(std::memory_order_relaxed)) {
    return;
  }
  g_que = que;
  g_banderas = banderas;
  g_detalle = anillo;
  g_distinto.store(true, std::memory_order_release);
}

const EntradaShader* Entrada(uint32_t objeto) {
  const uint64_t generacion = g_generacion.load(std::memory_order_relaxed);
  if (generacion != g_memo_generacion) {
    g_memo.fill(Memo{});
    g_memo_generacion = generacion;
  }
  Memo& memo = g_memo[size_t((objeto * UINT32_C(2654435761)) >> 27)];
  if (memo.objeto != objeto) {
    memo.objeto = objeto;
    memo.entrada = ShaderDeObjeto(objeto);
  }
  return memo.entrada;
}

bool Estructura(const uint8_t* d, uint32_t& motivo) {
  const uint32_t objeto_ps = LeerBE(d + kDispositivoPs);
  const uint32_t objeto_vs = LeerBE(d + kDispositivoVs);
  if (!objeto_ps || !objeto_vs) {
    motivo = kVegMotivoSinShaders;
    return false;
  }
  uint32_t modo = LeerBE(d + kModoEdram) & 0x7;
  if (modo == 5 && (LeerBE64(d + kSucios30) & 0x100)) {
    modo = 4;
  }
  if (modo != 4) {
    motivo = kVegMotivoModo;
    return false;
  }
  const EntradaShader* ps = Entrada(objeto_ps);
  const EntradaShader* vs = Entrada(objeto_vs);
  if (!ps || !vs) {
    motivo = kVegMotivoDesconocidos;
    return false;
  }
  const uint32_t mascara = LeerBE(d + kMascaraColor);
  for (uint32_t i = 0; i < 4; ++i) {
    if (((mascara >> (i * 4)) & 0xF) && ((ps->salidas >> i) & 0x1)) {
      motivo = kVegMotivoColor;
      return false;
    }
  }
  const uint32_t control = LeerBE(d + kControlColor);
  const bool prueba_alfa = ((control >> 3) & 0x1) && (control & 0x7) != 7;
  if (!prueba_alfa && !ps->descarta && !(ps->salidas & 0x10)) {
    motivo = kVegMotivoSinDescarte;
    return false;
  }
  motivo = 0;
  return true;
}

void RefrescarAjustesVegetacion() {
  g_ajustes = REXCVAR_GET(nfsmw_nativo_ps_solo_alfa) && REXCVAR_GET(nfsmw_nativo_ps_solo_alfa_alternar_s) <= 0 &&
              REXCVAR_GET(nfsmw_sombras_sin_vegetacion);
}

void ApagarVegetacion() {
  if (g_apagado) {
    return;
  }
  g_apagado = true;
  static constexpr const char* kQueTexto[kQues] = {
      "?",
      "el juego ve vegetacion y el anillo no",
      "el anillo ve vegetacion y el juego no",
      "consulta de oclusion abierta en el anillo y no en el juego",
      "el juego ve vegetacion y el anillo no dibuja con los shaders de su registro",
      "el veredicto del anillo no es el descarte temprano de Dibujar"};
  const DetalleVegetacion& a = g_detalle;
  const uint16_t b = g_banderas;
  REXLOG_ERROR("[vegetacion] DIFERENCIA con el anillo ({}): juego {} (motivo {}, ajustes {}, oclusion {}, bloque {}, "
               "destinos {}, saltaria {}, muestra {}; fase {}); anillo: estructura {}, ajustes {}, oclusion {}, "
               "descarte temprano en Dibujar {}, RB_MODECONTROL {:08X}, RB_COLOR_MASK {:08X}, RB_COLORCONTROL {:08X}, "
               "PS n{} (salidas {:X}, descarta {}), VS n{}. Filtro de la vegetacion en el juego APAGADO para el resto "
               "de la sesion: todos los Draw* vuelven al anillo",
               kQueTexto[g_que < kQues ? g_que : 0], SiNo((b & kVegSi) != 0), (b >> kVegMotivo) & 0xF,
               SiNo((b & kVegAjustes) != 0), SiNo((b & kVegOclusion) != 0), SiNo((b & kVegBloque) != 0),
               SiNo((b & kVegDestinos) != 0), SiNo((b & kVegSaltaria) != 0), SiNo((b & kVegMuestra) != 0),
               g_aplicando ? "aplicando" : "mirando", SiNo(a.estructura), SiNo(a.ajustes), SiNo(a.oclusion),
               SiNo(a.temprana), a.modo, a.mascara, a.control, a.ps, a.salidas, SiNo(a.descarta), a.vs);
}

void InformeVegetacion() {
  const int64_t ahora = std::chrono::duration_cast<std::chrono::milliseconds>(
                            std::chrono::steady_clock::now().time_since_epoch())
                            .count();
  if (ahora < g_i_siguiente_ms) {
    return;
  }
  const bool primero = g_i_siguiente_ms == 0;
  g_i_siguiente_ms = ahora + 10000;
  std::array<uint64_t, kContadores> anillo{};
  for (uint32_t i = 0; i < kContadores; ++i) {
    anillo[i] = g_contadores[i].load(std::memory_order_relaxed);
  }
  if (primero) {
    REXLOG_INFO("[vegetacion] vegetacion del mapa de sombras filtrada en el juego (build 184): empieza mirando; salta "
                "cuando el anillo haya comprobado {} dibujos que saltaria sin ningun desacuerdo",
                kComprobaciones);
  } else {
    std::array<uint64_t, kContadores> d{};
    for (uint32_t i = 0; i < kContadores; ++i) {
      d[i] = anillo[i] - g_previos[i];
    }
    std::string bloques;
    for (uint32_t v = 1; v < 64; ++v) {
      if (g_i_bloques[v]) {
        bloques += fmt::format(" {:02X}:{}", v, g_i_bloques[v]);
      }
    }
    if (!bloques.empty()) {
      bloques = " (valores" + bloques + ")";
    }
    const bool perdida = g_consultas_abiertas.load(std::memory_order_relaxed) == UINT32_MAX;
    NFSMW_INFORME_DIFERIDO(
        "[vegetacion] Draw* (build 184), ultimos 10 s: {} mirados, {} de vegetacion para el juego: {} saltados y {} "
        "enviados para comprobar; no se saltan {} en bloques del D3D{}, {} con destinos por volcar, {} con una "
        "consulta de oclusion abierta, {} con los ajustes apagados o alternando, {} por la cuenta | anillo: si y si "
        "{}, no y no {}, juego si y anillo no {}, juego no y anillo si {} ({} por bloque, {} por destinos, {} por "
        "oclusion solo en el juego, {} por ajustes, {} por la cuenta), ajustes distintos {}, sin comparar {}, "
        "muestras bien {} | fase {} | comprobados {} de {}{}",
        g_i_mirados, g_i_si, g_i_saltados, g_i_muestras, g_i_bloque, bloques, g_i_destinos, g_i_oclusion, g_i_ajustes,
        g_i_cuenta, d[kSiSi], d[kNoNo], d[kSiNo], d[kNoSi], d[kNoSiBloque], d[kNoSiDestinos], d[kNoSiOclusion],
        d[kNoSiAjustes], d[kNoSiCuenta], d[kAjustesDistintos], d[kSinComparar], d[kMuestrasBien],
        g_aplicando ? "aplicando" : "mirando", anillo[kAcuerdos], kComprobaciones,
        perdida ? " | consultas de oclusion: SE PERDIO LA CUENTA, no se salta nada" : "");
  }
  g_previos = anillo;
  g_i_mirados = g_i_si = g_i_saltados = g_i_muestras = g_i_bloque = g_i_destinos = g_i_oclusion = g_i_ajustes =
      g_i_cuenta = 0;
  g_i_bloques.fill(0);
}

}
}

uint16_t DecidirVegetacion(FuncionDibujo funcion, uint8_t* base, uint32_t dispositivo, uint32_t r5, uint32_t r6,
                           uint32_t r7, bool& saltar) {
  using namespace vegetacion;
  saltar = false;
  if (g_activo < 0) {
    g_activo = REXCVAR_GET(nfsmw_d3d_vegetacion_juego) ? 1 : 0;
  }
  if (!g_activo || g_apagado || !dispositivo || !g_shaders.load(std::memory_order_relaxed) ||
      (funcion != FuncionDibujo::kVertices && funcion != FuncionDibujo::kIndexados)) {
    return 0;
  }
  if (g_distinto.load(std::memory_order_relaxed)) {
    std::atomic_thread_fence(std::memory_order_acquire);
    ApagarVegetacion();
    return 0;
  }
  if ((g_mirados_total++ & 1023) == 0) {
    RefrescarAjustesVegetacion();
    InformeVegetacion();
  }
  ++g_i_mirados;
  const uint8_t* d = base + dispositivo;
  uint32_t motivo = 0;
  const bool si = Estructura(d, motivo);
  const uint32_t abiertas = g_consultas_abiertas.load(std::memory_order_relaxed);
  const uint8_t bloques = uint8_t(d[kBloques] & kBloquesMascara);
  const bool destinos = (uint32_t(LeerBE64(d + kSucios20)) & 0x3FFFC000u) != 0;
  const uint32_t cuenta = funcion == FuncionDibujo::kVertices ? r6 : r7;
  uint16_t banderas = uint16_t(kVegHay | (motivo << kVegMotivo));
  if (si) {
    banderas = uint16_t(banderas | kVegSi);
  }
  if (abiertas) {
    banderas = uint16_t(banderas | kVegOclusion);
  }
  if (g_ajustes) {
    banderas = uint16_t(banderas | kVegAjustes);
  }
  if (bloques) {
    banderas = uint16_t(banderas | kVegBloque);
  }
  if (destinos) {
    banderas = uint16_t(banderas | kVegDestinos);
  }
  if (!si) {
    return banderas;
  }
  ++g_i_si;
  if (bloques) {
    ++g_i_bloque;
    ++g_i_bloques[bloques];
    return banderas;
  }
  if (destinos) {
    ++g_i_destinos;
    return banderas;
  }
  if (abiertas) {
    ++g_i_oclusion;
    return banderas;
  }
  if (!g_ajustes) {
    ++g_i_ajustes;
    return banderas;
  }
  if (cuenta == 0 || cuenta > 0xFFFF) {
    ++g_i_cuenta;
    return banderas;
  }
  banderas = uint16_t(banderas | kVegSaltaria);
  if (!g_aplicando) {
    const uint64_t comprobados = g_contadores[kAcuerdos].load(std::memory_order_relaxed);
    if (comprobados < kComprobaciones) {
      return banderas;
    }
    g_aplicando = true;
    REXLOG_INFO("[vegetacion] {} dibujos de vegetacion que el juego saltaria comprobados en el anillo, 0 desacuerdos: "
                "se saltan ya en el Draw* del D3D (1 de cada {} se sigue enviando para comprobarlo)",
                comprobados, kMuestraCada);
  }
  if ((++g_turno & (kMuestraCada - 1)) == 0) {
    ++g_i_muestras;
    return uint16_t(banderas | kVegMuestra);
  }
  uint8_t* espejo = base + dispositivo;
  const uint32_t indice = funcion == FuncionDibujo::kVertices ? r5 : 0u;
  if (LeerBE(espejo + kIndiceBase) != indice) {
    EscribirBE(espejo + kIndiceBase, indice);
    const uint64_t sucios = LeerBE64(espejo + kSucios28) | (uint64_t(1) << 61);
    EscribirBE(espejo + kSucios28, uint32_t(sucios >> 32));
    EscribirBE(espejo + kSucios28 + 4, uint32_t(sucios));
  }
  ++g_i_saltados;
  saltar = true;
  return banderas;
}

void AnotarConsultaD3D(const uint8_t* base, uint32_t consulta, uint32_t banderas) {
  using namespace vegetacion;
  if (!consulta || LeerBE(base + consulta + 4) != kTipoOclusion) {
    return;
  }
  const bool empieza = (banderas & 2) != 0;
  if (!empieza && !(banderas & 1)) {
    return;
  }
  std::lock_guard<std::mutex> cerrojo(g_consultas_cerrojo);
  uint32_t i = 0;
  while (i < g_n_consultas && g_consultas[i] != consulta) {
    ++i;
  }
  if (empieza) {
    if (i == g_n_consultas) {
      if (g_n_consultas == kMaxConsultas) {
        g_consultas_abiertas.store(UINT32_MAX, std::memory_order_relaxed);
        return;
      }
      g_consultas[g_n_consultas++] = consulta;
    }
  } else if (i < g_n_consultas) {
    g_consultas[i] = g_consultas[--g_n_consultas];
  }
  if (g_consultas_abiertas.load(std::memory_order_relaxed) != UINT32_MAX) {
    g_consultas_abiertas.store(g_n_consultas, std::memory_order_relaxed);
  }
}

uint16_t IdentidadParaVegetacion(uint16_t banderas, bool con_sus_shaders) {
  using namespace vegetacion;
  if (!(banderas & kVegHay)) {
    return 0;
  }
  if (con_sus_shaders) {
    return banderas;
  }
  Contar(kSinComparar);
  if (banderas & kVegSi) {
    Desacuerdo(kQueSinIdentidad, banderas, DetalleVegetacion{});
  }
  return 0;
}

void AnotarVegetacionAnillo(uint16_t banderas, const DetalleVegetacion& anillo) {
  using namespace vegetacion;
  const bool si = (banderas & kVegSi) != 0;
  const bool saltaria = (banderas & kVegSaltaria) != 0;
  const bool completo = anillo.estructura && anillo.ajustes && !anillo.oclusion;
  Contar(saltaria ? (completo ? kSiSi : kSiNo) : (completo ? kNoSi : kNoNo));
  if (si != anillo.estructura) {
    Desacuerdo(si ? kQueJuegoSi : kQueAnilloSi, banderas, anillo);
    return;
  }
  if (saltaria) {
    if (!anillo.ajustes) {
      Contar(kAjustesDistintos);
    } else if (anillo.oclusion) {
      Desacuerdo(kQueOclusion, banderas, anillo);
    } else {
      Contar(kAcuerdos);
      if (banderas & kVegMuestra) {
        Contar(kMuestrasBien);
      }
    }
    return;
  }
  if (completo) {
    Contar((banderas & kVegBloque)       ? kNoSiBloque
           : (banderas & kVegDestinos)   ? kNoSiDestinos
           : (banderas & kVegOclusion)   ? kNoSiOclusion
           : !(banderas & kVegAjustes)   ? kNoSiAjustes
                                         : kNoSiCuenta);
  }
}

void AnotarVegetacionModelo(uint16_t banderas, const DetalleVegetacion& anillo) {
  vegetacion::Desacuerdo(vegetacion::kQueModelo, banderas, anillo);
}

EstadisticasGanchos EstadisticasDeGanchos() {
  EstadisticasGanchos e;
  e.creados_vs = g_creados_vs.load(std::memory_order_relaxed);
  e.conocidos_vs = g_conocidos_vs.load(std::memory_order_relaxed);
  e.creados_ps = g_creados_ps.load(std::memory_order_relaxed);
  e.conocidos_ps = g_conocidos_ps.load(std::memory_order_relaxed);
  e.perdidos = g_perdidos.load(std::memory_order_relaxed);
  return e;
}

}
