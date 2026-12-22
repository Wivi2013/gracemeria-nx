#pragma once

#include <string_view>

#include <rex/runtime.h>
#include <rex/system/user_module.h>

namespace rex::system {

class KernelState {
 public:
  explicit KernelState(Runtime* runtime) : runtime_(runtime) {}
  Runtime* emulator() const { return runtime_; }
  object_ref<UserModule> GetExecutableModule() const { return executable_; }
  void SetExecutableModule(object_ref<UserModule> module) { executable_ = std::move(module); }
  object_ref<UserModule> LoadUserModule(std::string_view path, bool call_entry);

 private:
  Runtime* runtime_;
  object_ref<UserModule> executable_;
};

}  // namespace rex::system
