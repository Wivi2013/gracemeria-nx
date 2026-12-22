#include <atomic>
#include <cstdint>

#include <rex/cvar.h>

namespace ketsui::enhancements {

struct Native {
  const char* key;
  const char* what;
  bool (*own)();
  bool ring = false;
  bool gpu = false;
  bool active = false;
  std::atomic<uint64_t> uses{0};
  void Use(uint64_t n = 1) { uses.fetch_add(n, std::memory_order_relaxed); }
  std::atomic<uint32_t> sampled{0};
  void UseSampled() {
    const uint32_t n = sampled.load(std::memory_order_relaxed) + 1;
    sampled.store(n, std::memory_order_relaxed);
    if ((n & 255) == 0) Use(256);
  }
};
bool RegisterNative(Native* n);

void ResolveNatives();

bool VerifyMode();
inline bool g_verify_mode = false;
void VerifyCheck(uint64_t n = 1);
void VerifyDifference();
void CheckTime(uint64_t ns);

bool GuestCodeMatches(const uint8_t* base, uint32_t address, uint32_t bytes, uint64_t fnv, const char* what);

}

#define KETSUI_NATIVE(VAR, KEY, DESC)                                                     \
  REXCVAR_DEFINE_BOOL(KEY, true, "Ketsui natives", DESC);                                 \
  ::ketsui::enhancements::Native VAR{#KEY, DESC, [] { return REXCVAR_GET(KEY); }};       \
  [[maybe_unused]] static const bool VAR##_registered_ = ::ketsui::enhancements::RegisterNative(&VAR)
