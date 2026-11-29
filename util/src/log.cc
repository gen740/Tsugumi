#include "tsugumi/util/log.hh"

#include <chrono>
#include <cstdio>
#include <mutex>
#include <print>

namespace tsugumi::log {

namespace {
std::mutex mu;

void write(const char* level, const std::string& msg) {
  const auto now = std::chrono::floor<std::chrono::milliseconds>(
      std::chrono::system_clock::now());
  std::lock_guard<std::mutex> l(mu);
  std::println(stderr, "{:%FT%T}Z tsugumid {} {}", now, level, msg);
}
}  // namespace

void info(const std::string& msg) { write("info", msg); }
void warn(const std::string& msg) { write("warn", msg); }
void error(const std::string& msg) { write("error", msg); }

}  // namespace tsugumi::log
