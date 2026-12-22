#pragma once
#include <cstdlib>
#include <cstring>

namespace rex::cvar {
enum class Lifecycle { kInitOnly, kRequiresRestart };
struct StubBool {
  bool value;
  StubBool &lifecycle(Lifecycle) { return *this; }
};
inline bool FromEnv(const char *name, bool fallback) {
  const char *v = std::getenv(name);
  return v ? std::strcmp(v, "0") != 0 : fallback;
}
}

#define REXCVAR_DEFINE_BOOL(name, def, cat, desc) \
  static rex::cvar::StubBool cvar_##name = rex::cvar::StubBool{rex::cvar::FromEnv("LZ4B_" #name, def)}
#define REXCVAR_GET(name) (cvar_##name.value)
