// `tsugumi trace FILE`: prints a saved RPC trace for people.
#pragma once

#include <string>
#include <vector>

namespace tsugumi::cli {
auto PrintTrace(const std::vector<std::string>& args) -> int;
}  // namespace tsugumi::cli
