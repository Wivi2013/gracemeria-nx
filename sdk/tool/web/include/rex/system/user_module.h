#pragma once

#include <memory>

#include <rex/system/xex_module.h>
#include <rex/system/xmodule.h>

namespace rex::system {

class UserModule {
 public:
  explicit UserModule(std::unique_ptr<runtime::XexModule> module) : module_(std::move(module)) {}
  runtime::XexModule* xex_module() const { return module_.get(); }

 private:
  std::unique_ptr<runtime::XexModule> module_;
};

}  // namespace rex::system

#include <rex/system/kernel_state.h>  // the full header brings it too
