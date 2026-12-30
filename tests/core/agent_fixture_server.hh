// External processes used by the public Agent RPC scenarios.
#pragma once

#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <filesystem>
#include <functional>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace tsugumi::test {

class ChildProcess {
 public:
  ChildProcess() = default;
  ~ChildProcess();
  ChildProcess(const ChildProcess&) = delete;
  auto operator=(const ChildProcess&) -> ChildProcess& = delete;
  auto Start(const std::vector<std::string>& arguments,
             const std::filesystem::path& log) -> void;
  auto Stop(bool crash = false) -> void;
  auto Alive() -> bool;
  auto Pid() const -> int { return pid_; }

 private:
  int pid_ = -1;
};

class TemporaryDirectory {
 public:
  TemporaryDirectory();
  ~TemporaryDirectory();
  std::filesystem::path path;
};

auto Write(const std::filesystem::path& path, std::string_view text) -> void;
auto Read(const std::filesystem::path& path) -> std::string;
// Wait for a file publication or a change to its parent directory.
auto WaitForPath(const std::filesystem::path& path,
                 const std::function<bool()>& ready, int pid = -1) -> bool;
// Wait until the process pid, which need not be a child, has exited; false
// after timeout milliseconds.
auto WaitForExit(int pid, int timeout) -> bool;
auto Readiness(ChildProcess& process, const std::filesystem::path& path,
               const std::filesystem::path& log) -> std::string;

auto Quote(std::string_view text) -> std::string;
auto JsonString(std::string_view json, std::string_view pointer) -> std::string;
auto JsonBool(std::string_view json, std::string_view pointer) -> bool;
auto JsonUInt(std::string_view json, std::string_view pointer) -> uint64_t;

}  // namespace tsugumi::test
