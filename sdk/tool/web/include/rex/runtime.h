// The part of rex::Runtime the recompiler uses: load a XEX (with its title update beside it) and name kernel exports.
#pragma once

#include <filesystem>
#include <functional>
#include <memory>
#include <string_view>

#include <rex/system/export_resolver.h>
#include <rex/system/function_dispatcher.h>
#include <rex/system/xtypes.h>

namespace rex {

class Runtime;
namespace system {
class KernelState;
}

struct RuntimeConfig {
  std::function<void(Runtime*, system::KernelState*)> kernel_init;
  bool tool_mode = false;
};

class Runtime {
 public:
  explicit Runtime(const std::filesystem::path& game_data_root);
  ~Runtime();
  X_STATUS Setup(RuntimeConfig config);
  X_STATUS LoadXexImage(std::string_view module_path);
  std::filesystem::path HostPath(std::string_view module_path) const;

  memory::Memory* memory() { return &memory_; }
  runtime::FunctionDispatcher* function_dispatcher() { return &dispatcher_; }
  runtime::ExportResolver* export_resolver() { return &exports_; }
  system::KernelState* kernel_state() { return kernel_state_.get(); }

 private:
  std::filesystem::path root_;
  memory::Memory memory_;
  runtime::FunctionDispatcher dispatcher_{&memory_};
  runtime::ExportResolver exports_;
  std::unique_ptr<system::KernelState> kernel_state_;
};

}  // namespace rex
