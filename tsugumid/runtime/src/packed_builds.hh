// Exported build plans. All package and view paths are relative to Resources.
#pragma once

#include <filesystem>
#include <map>
#include <set>
#include <string>
#include <vector>

#include "nix.hh"

namespace tsugumi {

struct PackedBuilds {
  bool in_process = false;
  bool debug = false;
  std::filesystem::path resources;
  std::set<std::string> host_paths;
  std::map<std::string, CardBuildPlan> cards;

  static auto read(const std::filesystem::path& manifest,
                   const Resolution& resolution) -> PackedBuilds;
  // The in-process libraries an in-process pack loads together.
  auto libraries() const -> std::vector<std::string>;
  auto build(const BuildRequest& request) const -> CardBuildPlan;
};

}  // namespace tsugumi
