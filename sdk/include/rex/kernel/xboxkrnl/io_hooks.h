#pragma once

#include <cstdint>
#include <string_view>

namespace rex::kernel::xboxkrnl {

using BeforeOpenHook = void (*)(std::string_view path);
void SetBeforeOpenHook(BeforeOpenHook hook);

uint64_t WaitAsyncReadsOver(uint32_t physical_first, uint32_t length, uint32_t max_ms);

using BeforeReadHook = void (*)(uint32_t guest_buffer, uint32_t bytes);
void SetBeforeReadHook(BeforeReadHook hook);

}
