#pragma once

#include <memory>

namespace rex::system {
template <typename T>
using object_ref = std::shared_ptr<T>;
}
