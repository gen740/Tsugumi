// An owned file descriptor of the remote worker, closed when it goes away.
#pragma once

#include <unistd.h>

#include <utility>

namespace tsugumi::workerd {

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

}  // namespace tsugumi::workerd
