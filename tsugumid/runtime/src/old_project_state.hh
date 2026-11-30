#pragma once

#include <filesystem>
#include <stdexcept>
#include <string>

namespace tsugumi {
class OldProjectState : public std::runtime_error {
 public:
  using std::runtime_error::runtime_error;
};

// Called under the project lock, before either store runs recovery.
auto check_project_stores(const std::filesystem::path& state, bool move_aside,
                          const std::string& fault) -> std::string;
auto pending_project_move(const std::filesystem::path& state) -> std::string;
auto acknowledge_project_move(const std::filesystem::path& state) -> void;
}  // namespace tsugumi
