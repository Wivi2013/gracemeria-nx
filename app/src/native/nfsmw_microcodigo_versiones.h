#pragma once

#include <atomic>
#include <cstdint>
#include <cstring>

#include <rex/platform.h>

namespace nfsmw::nativo::microcodigo {

constexpr uint32_t kBitsRanura = 12;
constexpr uint32_t kRanuras = uint32_t(1) << kBitsRanura;

struct Ranura {
  std::atomic<uint32_t> inicio{0};
  std::atomic<uint32_t> fin{0};
};
inline Ranura g_ranuras[kRanuras];
inline std::atomic<uint32_t> g_global{0};

inline std::atomic<uint64_t> g_parches_en_su_sitio{0};
inline std::atomic<uint64_t> g_parches_en_copia{0};
inline std::atomic<uint64_t> g_creaciones{0};
inline std::atomic<uint64_t> g_parches_otros{0};
inline std::atomic<uint32_t> g_otro_retorno{0};
inline std::atomic<uint32_t> g_otro_destino{0};

#if defined(NFSMW_NATIVE_SHADER_LIBRARY)
inline constexpr bool kCreacionesVigiladas = false;
#else
inline constexpr bool kCreacionesVigiladas = true;
#endif

inline uint32_t Fisica(uint32_t direccion) {
  return (direccion & 0x1FFFFFFFu) + ((((direccion >> 20) & 0xFFFu) + 0x200u) & 0x1000u);
}

inline uint32_t RanuraDe(uint32_t fisica) {
  return ((fisica >> 2) * 0x9E3779B1u) >> (32 - kBitsRanura);
}

inline uint32_t LeerInvitado32(const uint8_t* base, uint32_t direccion) {
#if REX_PLATFORM_WIN32
  const uint32_t desplazamiento = direccion >= 0xE0000000u ? 0x1000u : 0u;
#else
  const uint32_t desplazamiento = 0u;
#endif
  uint32_t valor;
  std::memcpy(&valor, base + direccion + desplazamiento, 4);
  return __builtin_bswap32(valor);
}

inline void Contar(std::atomic<uint64_t>& cuenta) {
  cuenta.store(cuenta.load(std::memory_order_relaxed) + 1, std::memory_order_relaxed);
}

inline void EmpezarEscritura(uint32_t ranura) {
  g_ranuras[ranura].inicio.fetch_add(1, std::memory_order_relaxed);
  std::atomic_thread_fence(std::memory_order_seq_cst);
}

inline void TerminarEscritura(uint32_t ranura) {
  g_ranuras[ranura].fin.fetch_add(1, std::memory_order_release);
  g_global.fetch_add(1, std::memory_order_release);
}

inline void AvisarCreacion(const uint8_t* base, uint32_t objeto, bool vertices) {
  if (!objeto) {
    return;
  }
  const uint32_t direccion = LeerInvitado32(base, objeto + (vertices ? 40u : 12u));
  if (!direccion) {
    return;
  }
  const uint32_t ranura = RanuraDe(Fisica(direccion) & ~uint32_t(3));
  EmpezarEscritura(ranura);
  Contar(g_creaciones);
  TerminarEscritura(ranura);
}

inline uint32_t GlobalRelajado() {
  return g_global.load(std::memory_order_relaxed);
}

inline uint32_t InicioTrasGlobal(uint32_t ranura) {
  std::atomic_thread_fence(std::memory_order_acquire);
  return g_ranuras[ranura].inicio.load(std::memory_order_relaxed);
}

struct Lectura {
  uint32_t global = 0;
  uint32_t inicio = 0;
  uint32_t fin = 0;
};

inline Lectura AntesDeLeer(uint32_t ranura) {
  Lectura l;
  l.global = g_global.load(std::memory_order_acquire);
  l.inicio = g_ranuras[ranura].inicio.load(std::memory_order_acquire);
  l.fin = g_ranuras[ranura].fin.load(std::memory_order_acquire);
  return l;
}

inline bool DespuesDeLeer(uint32_t ranura, const Lectura& l) {
  std::atomic_thread_fence(std::memory_order_acquire);
  return l.inicio == l.fin && g_ranuras[ranura].inicio.load(std::memory_order_relaxed) == l.inicio;
}

}
