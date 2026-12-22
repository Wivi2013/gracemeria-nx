#pragma once

#include <cstdint>

#include <rex/system/kernel_state.h>
#include <rex/system/xmemory.h>

#define REX_PPC_MEMBASE_PTR(name) \
  uint8_t* const name = ::rex::system::kernel_state()->memory()->virtual_membase()
