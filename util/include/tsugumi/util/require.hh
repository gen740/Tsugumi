#pragma once

#include <stdexcept>

namespace tsugumi::util {
inline auto Require(bool condition, const char* message) -> void {
  if (!condition) throw std::runtime_error(message);
}
}  // namespace tsugumi::util
