#ifndef REX_UI_SWITCH_SALTYNX_H_
#define REX_UI_SWITCH_SALTYNX_H_

#include <cstdint>

#include "rex/platform.h"

namespace rex::ui::switch_saltynx {

#if REX_PLATFORM_SWITCH

void Start();

void Update(double fps_second, double fps_average, uint32_t width, uint32_t height, uint64_t frames);

void Beat(uint32_t width, uint32_t height);

void Enable(bool enabled);

bool BaseMode(bool real);

struct ReverseStateNx {
  bool has;
  bool in_base;
  bool by_default;
  bool plugin_active;
};
ReverseStateNx ReverseState();

#else

inline void Start() {}
inline void Update(double, double, uint32_t, uint32_t, uint64_t) {}
inline void Beat(uint32_t, uint32_t) {}
inline void Enable(bool) {}
inline bool BaseMode(bool real) { return real; }
struct ReverseStateNx {
  bool has;
  bool in_base;
  bool by_default;
  bool plugin_active;
};
inline ReverseStateNx ReverseState() { return {false, false, false, false}; }

#endif

}

#endif
