#pragma once

#include <atomic>
#include <cstdint>

namespace nfsmw::esperas {

enum Tipo : uint32_t {
  kRelevoEjecutor,
  kRelevoPreparador,
  kSitioAnillo,
  kJuegoMedio,
  kAnilloSinTrabajo,
  kAnilloRegMem,
  kEjecutorSinOrdenes,
  kPreparadorLista,
  kPreparadorFuera,
  kPreparadorEscenario,
  kNumTipos
};

inline std::atomic<uint64_t> g_ns[kNumTipos];
inline std::atomic<uint64_t> g_veces[kNumTipos];
inline std::atomic<uint32_t> g_vtabla_medio{0};
inline std::atomic<uint32_t> g_llamante_medio{0};

inline std::atomic<uint64_t> g_bytes_huella{0};
inline std::atomic<uint64_t> g_huellas_aplazadas{0};

inline std::atomic<uint64_t> g_dibujos{0};
inline std::atomic<uint64_t> g_ns_anillo_trabajando{0};
inline std::atomic<uint64_t> g_ns_texturas{0};
inline std::atomic<uint64_t> g_texturas_subidas{0};
inline std::atomic<uint64_t> g_bytes_subidos{0};
inline std::atomic<uint64_t> g_texturas_creadas{0};
inline std::atomic<uint64_t> g_ns_huella_cruda{0};
inline std::atomic<uint64_t> g_ns_huella_datos{0};
inline std::atomic<uint64_t> g_ns_esperando_copias{0};
inline std::atomic<uint64_t> g_esperas_copias{0};
inline std::atomic<uint64_t> g_ns_ayudando_copias{0};
inline std::atomic<uint64_t> g_copias_ayudadas{0};
inline std::atomic<uint64_t> g_ns_crear_texturas{0};
inline std::atomic<uint64_t> g_ns_esperando_enlaces{0};
inline std::atomic<uint64_t> g_texturas_enlazadas_hilo{0};
inline std::atomic<uint64_t> g_ns_huella_instantanea{0};
inline std::atomic<uint64_t> g_texturas_huella_hilo{0};
inline std::atomic<uint64_t> g_ns_huella_hilo{0};
inline std::atomic<uint64_t> g_texturas_huella_anillo{0};
inline std::atomic<uint64_t> g_ns_huella_anillo{0};
inline std::atomic<uint64_t> g_ns_esperando_huellas{0};

inline void Sumar(Tipo tipo, uint64_t ns) {
  g_ns[tipo].fetch_add(ns, std::memory_order_relaxed);
  g_veces[tipo].fetch_add(1, std::memory_order_relaxed);
}

}
