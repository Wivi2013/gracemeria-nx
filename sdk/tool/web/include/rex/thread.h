// Only the logger includes this here, to name a writer thread the recompiler never starts.
#pragma once

#include <string_view>

namespace rex::thread {
inline void set_current_thread_name(std::string_view) {}
}  // namespace rex::thread
