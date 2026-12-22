#pragma once

#include <rex/system/xmemory.h>

namespace rex::runtime {

class FunctionDispatcher {
 public:
  explicit FunctionDispatcher(memory::Memory* memory) : memory_(memory) {}
  memory::Memory* memory() const { return memory_; }

 private:
  memory::Memory* memory_;
};

}  // namespace rex::runtime
