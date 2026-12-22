#include <string>

#include <rex/logging.h>

#include "masseffect_native_hooks.h"
#include "masseffect_native_shaders.h"

namespace masseffect::native {
void DeferredReport(std::string line) { REXLOG_INFO("{}", line); }

const ShadersNative* g_active_library = nullptr;
const ShadersNative* ActiveLibrary() { return g_active_library; }
}
