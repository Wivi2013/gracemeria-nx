#include <string>

#include <rex/cvar.h>
#include <rex/logging.h>
#include <rex/platform.h>
#include <rex/platform/dynlib.h>

#include "static_module_registry.h"

static_assert(REX_PLATFORM_SWITCH, "This file is Nintendo Switch-only");

REXCVAR_DEFINE_BOOL(dmc_static_modules, true, "Kernel",
                    "dmc_devil-nx: a game module the app linked into the NRO and registered "
                    "(RexSwitchRegisterStaticModule) is found by DynamicLibrary::Load under its library name. false: "
                    "every Load fails, as before (the module's functions do not run). Nothing changes for a game that "
                    "registers none")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);

extern "C" void RexSwitchRegisterStaticModule(const char* name, void* register_fn, void* image_info_fn) {
  namespace sm = rex::platform::static_modules;
  switch (sm::Add(sm::Get(), name, register_fn, image_info_fn)) {
    case sm::AddResult::kAdded:
      REXLOG_INFO("Static module '{}' registered", name);
      break;
    case sm::AddResult::kUpdated:
      REXLOG_INFO("Static module '{}' registered again (its functions replaced)", name);
      break;
    case sm::AddResult::kBadName:
      REXLOG_WARN("RexSwitchRegisterStaticModule: a missing, empty or too long name (63 bytes at most); not registered");
      break;
    case sm::AddResult::kNoFunction:
      REXLOG_WARN("RexSwitchRegisterStaticModule: '{}' without its two functions; not registered", name);
      break;
    case sm::AddResult::kFull:
      REXLOG_WARN("RexSwitchRegisterStaticModule: '{}' not registered: the table holds {} modules", name,
                  sm::kMaxEntries);
      break;
  }
}

namespace rex::platform {

DynamicLibrary::~DynamicLibrary() {
  Close();
}

DynamicLibrary::DynamicLibrary(DynamicLibrary&& other) noexcept : handle_(other.handle_) {
  other.handle_ = nullptr;
}

DynamicLibrary& DynamicLibrary::operator=(DynamicLibrary&& other) noexcept {
  if (this != &other) {
    Close();
    handle_ = other.handle_;
    other.handle_ = nullptr;
  }
  return *this;
}

bool DynamicLibrary::Load(const std::filesystem::path& path, SymbolResolution mode) {
  (void)path;
  (void)mode;
  Close();
  static const bool static_modules_on = REXCVAR_GET(dmc_static_modules);
  if (static_modules_on) {
    const std::string file_name = path.filename().string();
    if (const auto* entry = static_modules::Find(static_modules::Get(), file_name)) {
      handle_ = const_cast<static_modules::Entry*>(entry);
      return true;
    }
  }
  return false;
}

void DynamicLibrary::Close() {
  handle_ = nullptr;
}

void* DynamicLibrary::GetRawSymbol(const char* name) const {
  (void)name;
  if (handle_ && name) {
    return static_modules::Symbol(static_cast<const static_modules::Entry*>(handle_), name);
  }
  return nullptr;
}

}
