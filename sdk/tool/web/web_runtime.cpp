#include <algorithm>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

#include <rex/cvar.h>
#include <rex/kernel/init.h>
#include <rex/logging.h>
#include <rex/platform/console.h>
#include <rex/runtime.h>
#include <rex/system/kernel_state.h>
#include <rex/system/xex_module.h>

#include "rexglue/commands/init_command.h"
#include "rexglue/commands/test_recompiler.h"

namespace {

std::vector<uint8_t> ReadFile(const std::filesystem::path& path) {
  std::ifstream file(path, std::ios::binary);
  return {std::istreambuf_iterator<char>(file), {}};
}

std::unique_ptr<rex::runtime::XexModule> OpenXex(rex::Runtime& runtime, const std::filesystem::path& path) {
  const std::vector<uint8_t> data = ReadFile(path);
  auto module = std::make_unique<rex::runtime::XexModule>(runtime.function_dispatcher(), runtime.kernel_state());
  if (data.size() < sizeof(rex::xex2_header) ||
      !module->Load(path.filename().string(), path.string(), data.data(), data.size())) {
    REXLOG_ERROR("{} ({} bytes) is not a XEX that can be read", path.string(), data.size());
    return nullptr;
  }
  return module;
}

template <size_t N>
void RegisterTable(rex::runtime::ExportResolver* resolver, const char* name, rex::runtime::Export (&table)[N]) {
  auto* exports = new std::vector<rex::runtime::Export*>(4096);  // the resolver keeps it for the whole run
  for (auto& entry : table) {
    if (!exports->at(entry.ordinal)) {
      exports->at(entry.ordinal) = &entry;
    }
  }
  resolver->RegisterTable(name, exports);
}

}  // namespace

namespace rex {

Runtime::Runtime(const std::filesystem::path& game_data_root) : root_(game_data_root) {}
Runtime::~Runtime() = default;

X_STATUS Runtime::Setup(RuntimeConfig config) {
  kernel_state_ = std::make_unique<system::KernelState>(this);
  if (config.kernel_init) {
    config.kernel_init(this, kernel_state_.get());
  }
  return X_STATUS_SUCCESS;
}

std::filesystem::path Runtime::HostPath(std::string_view module_path) const {
  std::string relative(module_path.substr(module_path.find('\\') + 1));  // after "game:\"
  std::replace(relative.begin(), relative.end(), '\\', '/');
  return root_ / relative;
}

X_STATUS Runtime::LoadXexImage(std::string_view module_path) {
  auto module = kernel_state_->LoadUserModule(module_path, false);
  if (!module) {
    return X_STATUS_UNSUCCESSFUL;
  }
  kernel_state_->SetExecutableModule(std::move(module));
  return X_STATUS_SUCCESS;
}

namespace system {

object_ref<UserModule> KernelState::LoadUserModule(std::string_view module_path, bool) {
  const std::filesystem::path path = runtime_->HostPath(module_path);
  auto module = OpenXex(*runtime_, path);
  if (!module) {
    return nullptr;
  }
  std::filesystem::path update = path;
  update += "p";
  if (std::filesystem::exists(update)) {
    auto patch = OpenXex(*runtime_, update);
    if (!patch || patch->ApplyPatch(module.get())) {
      REXLOG_ERROR("The title update {} could not be applied", update.string());
      return nullptr;
    }
  }
  if (!module->LoadContinue()) {
    return nullptr;
  }
  return std::make_shared<UserModule>(std::move(module));
}

}  // namespace system

namespace kernel {

void InitializeKernel(Runtime* emulator, system::KernelState*) {
#include "kernel/export_table_pre.inc"
  static runtime::Export xboxkrnl[] = {
#include "kernel/xboxkrnl/export_table.inc"
  };
  static runtime::Export xam[] = {
#include "kernel/xam/export_table.inc"
  };
  static runtime::Export xbdm[] = {
#include "kernel/xbdm/export_table.inc"
  };
#include "kernel/export_table_post.inc"
  RegisterTable(emulator->export_resolver(), "xboxkrnl.exe", xboxkrnl);
  RegisterTable(emulator->export_resolver(), "xam.xex", xam);
  RegisterTable(emulator->export_resolver(), "xbdm.xex", xbdm);
}

}  // namespace kernel
}  // namespace rex

#if defined(__EMSCRIPTEN__)
// Emscripten calls the browser's log a terminal; the progress display would start a thread for it.
namespace rex::platform::console {
bool is_tty(FILE*) { return false; }
bool enable_ansi_escapes(FILE*) { return false; }
void set_utf8_output_codepage() {}
}  // namespace rex::platform::console
#endif

// The runtime's event counters stay out of this program.
namespace rex::syscount {
void Census(unsigned, uint64_t) {}
}  // namespace rex::syscount

// This program only recompiles; `init` and `recompile-tests` stay in the full tool.
namespace rexglue::cli {
void RegisterInit(CLI::App&, const CliContext&, DeferredAction&) {
  REXCVAR_SET(log_flush_interval, 0);  // main starts the logger after this; its periodic flush needs a thread
}
void RegisterRecompileTests(CLI::App&, const CliContext&, DeferredAction&) {}
}  // namespace rexglue::cli
