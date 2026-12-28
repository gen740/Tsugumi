#pragma once

#include <functional>
#include <map>
#include <string>
#include <utility>
#include <vector>

#include "tsugumi/protocol/tsugumi_generated.h"
#include "tsugumi/util/json_object.hh"

namespace tsugumi::host {
// One save may inspect the same patch in policy, exclusions and layout.
class SourcePatches {
 public:
  auto Project(std::string_view source,
               const Tsugumi::RPC::PatchSourceT& patch) const
      -> const std::string&;

 private:
  mutable std::map<std::pair<std::string, std::string>, std::string> projected_;
};

auto DecodeSourceBytes(const std::string& raw) -> std::string;
// Keep only the Cards, wires and boundary ports visible to the caller.
auto FilterProjectGraph(::tsugumi::json::Members project,
                        const std::function<bool(const std::string&)>& visible)
    -> ::tsugumi::json::Members;
auto CardStem(const std::string& name) -> std::string;
// Only definition documents and source hashes; never execution records.
struct SaveBase {
  uint64_t revision{};
  std::map<std::string, Tsugumi::RPC::SourceInfoT> sources;
  std::map<std::string, std::string> files;
  // Project inspection as exposed to model tools, including resolution.
  ::tsugumi::json::Members tool_view;
};
using SaveRead = std::function<::tsugumi::json::Members(
    const std::string&, const ::tsugumi::json::Members&)>;
auto ReadProjectSource(const SaveRead& read, const SaveBase& base,
                       const std::string& path) -> std::string;
auto CaptureSaveBase(const Tsugumi::RPC::ProjectSnapshot& snapshot) -> SaveBase;
auto CaptureSaveBase(const ::tsugumi::json::Members& snapshot) -> SaveBase;
}  // namespace tsugumi::host
