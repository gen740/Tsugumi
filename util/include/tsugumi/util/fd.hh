// Owns a POSIX descriptor. Moving transfers responsibility for closing it.
#pragma once

#include <unistd.h>

#include <utility>

namespace tsugumi {

struct Fd {
  int value = -1;
  Fd() = default;
  explicit Fd(int fd) : value(fd) {}
  Fd(const Fd&) = delete;
  Fd(Fd&& other) noexcept : value(std::exchange(other.value, -1)) {}
  auto operator=(const Fd&) -> Fd& = delete;
  ~Fd() {
    if (value >= 0) ::close(value);
  }
};

}  // namespace tsugumi
