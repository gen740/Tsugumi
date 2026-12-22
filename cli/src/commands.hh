#pragma once

#include <filesystem>
#include <string>
#include <vector>

namespace tsugumi::cli {
/** Invoke one published Agent tool as the external principal. */
auto RunTool(const std::filesystem::path& executable, const std::vector<std::string>& args) -> int;
auto RunDesktop(const std::filesystem::path& executable, const std::vector<std::string>& args) -> int;
}  // namespace tsugumi::cli
