#pragma once

#include <array>
#include <atomic>
#include <cstdint>
#include <filesystem>
#include <string>

namespace tsugumi::shell {
struct Output {
  std::array<std::string, 2> streams;
  std::array<bool, 2> truncated{};
  int status = 0;
  bool cancelled = false;
  bool timed_out = false;
};

// Runs `command` with bash in `cwd` as this process's user. Full stdout and
// stderr go to `output_prefix`.stdout/.stderr when it is given.
auto Execute(const std::string& command, const std::string& cwd,
             uint32_t timeout, const std::atomic<bool>& cancelled,
             const std::filesystem::path& output_prefix = {}) -> Output;
}  // namespace tsugumi::shell
