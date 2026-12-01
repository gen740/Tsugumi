#pragma once

#include <chrono>
#include <cstdint>

namespace tsugumi {
inline auto now_ms() -> int64_t {
  return std::chrono::duration_cast<std::chrono::milliseconds>(
             std::chrono::system_clock::now().time_since_epoch())
      .count();
}
}  // namespace tsugumi
