#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <mutex>

#include "native/nfsmw_nativo_sistema.h"

namespace nfsmw::nativo {
namespace {

std::mutex g_progreso_mutex;
std::condition_variable g_progreso_cv;
std::atomic<uint32_t> g_progreso{0};
std::atomic<int> g_esperando{0};

}

uint32_t ProgresoAnillo() {
  return g_progreso.load(std::memory_order_acquire);
}

void AvisarProgresoAnillo() {
  g_progreso.fetch_add(1, std::memory_order_acq_rel);
  bool avisar;
  {
    std::lock_guard<std::mutex> cerrojo(g_progreso_mutex);
    avisar = g_esperando.load(std::memory_order_acquire) > 0;
  }
  if (avisar) {
    g_progreso_cv.notify_all();
  }
}

bool EsperarProgresoAnillo(uint32_t visto, std::chrono::microseconds limite) {
  bool avanzo = false;
  {
    std::unique_lock<std::mutex> cerrojo(g_progreso_mutex);
    g_esperando.fetch_add(1, std::memory_order_acq_rel);
    avanzo = g_progreso_cv.wait_for(cerrojo, limite, [visto] {
      return g_progreso.load(std::memory_order_acquire) != visto;
    });
    g_esperando.fetch_sub(1, std::memory_order_acq_rel);
  }
  return avanzo;
}

}
