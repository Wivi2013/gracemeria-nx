#include "renut_engine/gpu/banjo_renut_select.h"

#include <algorithm>
#include <string>

#include <rex/cvar.h>
#include <rex/logging/macros.h>

REXCVAR_DEFINE_STRING(banjo_renderer, "native", "Banjo",
                      "Renderer, chosen at boot. native = banjo-nx's own native renderer (the default; the exact "
                      "reference, with every banjo_* GPU and ring key). renut = Renut's Direct3D-level renderer "
                      "(github.com/masterspike52/reNut): N&B's Direct3D runs natively through plume, with no PM4 and no "
                      "EDRAM tile model; its own renut_* keys apply. emulated (katamari-nx, PC only) = the SDK's "
                      "emulated Xbox 360 GPU (gpu_plugin = \"xenos\"): the game's own command stream, the reference "
                      "image for a picture question (slow)")
    .allowed({"native", "renut", "emulated"})
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);

#if defined(RENUT_HOOK_BISECT)
REXCVAR_DEFINE_STRING(renut_hooks_off, "", "Renut",
                      "A RENUT_HOOK_BISECT build: the hooks left to the game's own functions, as "
                      "\"sub_XXXXXXXX,sub_YYYYYYYY\". Empty: none")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_STRING(renut_hooks_only, "", "Renut",
                      "A RENUT_HOOK_BISECT build: when set, only these hooks run. Empty: all but renut_hooks_off's")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
#endif

namespace banjo::renut_gpu {

#if defined(RENUT_HOOK_BISECT)
namespace {
bool ListHas(const std::string &list, const std::string &name) {
  size_t at = 0;
  while (at < list.size()) {
    const size_t comma = std::min(list.find(',', at), list.size());
    const size_t first = list.find_first_not_of(' ', at);
    if (first < comma) {
      const size_t last = list.find_last_not_of(' ', comma - 1);
      if (list.compare(first, last + 1 - first, name) == 0)
        return true;
    }
    at = comma + 1;
  }
  return false;
}
}
bool HookEnabled(const char *name) {
  const std::string only = REXCVAR_GET(renut_hooks_only), off = REXCVAR_GET(renut_hooks_off);
  const bool on = (only.empty() || ListHas(only, name)) && !ListHas(off, name);
  if (!on)
    REXLOG_INFO("[renut] hook {} off: the game's own function runs (renut_hooks_off / renut_hooks_only)", name);
  return on;
}
#endif

namespace detail {
int8_t g_active = 0;
bool LatchActive() {
#if BANJO_SWITCH_NO_VULKAN
  static const bool active = [] {
    if (REXCVAR_GET(banjo_renderer) != "renut")
      REXLOG_WARN("banjo_renderer = \"{}\" needs Vulkan, which this build does not have: Renut's renderer on deko3d "
                  "instead", REXCVAR_GET(banjo_renderer));
    return true;
  }();
#else
  static const bool active = [] {
    if (REXCVAR_GET(banjo_renderer) == "emulated") {
      REXLOG_WARN("banjo_renderer = \"emulated\": the SDK's emulated Xbox 360 GPU (gpu_plugin), Renut's renderer off");
      return false;
    }
    if (REXCVAR_GET(banjo_renderer) != "renut")
      REXLOG_WARN("banjo_renderer = \"{}\": the native renderer reads the base game's Direct3D device layout, not "
                  "title update 3's: Renut's renderer instead", REXCVAR_GET(banjo_renderer));
    return true;
  }();
#endif
  g_active = active ? 1 : -1;
  return active;
}
}

}
