#pragma once

#include <filesystem>
#include <stdexcept>
#include <string>

#include "tsugumi/protocol/service_common_generated.h"
#include "tsugumi/util/json_object.hh"

namespace tsugumi::host {

class AgentExclude;
using FailureCode = Tsugumi::Service::FailureCode;
struct FolderReadFailure : std::runtime_error {
  FolderReadFailure(FailureCode kind, std::string message)
      : std::runtime_error(std::move(message)), code(kind) {}
  FailureCode code;
};

// The caller must authorize this registered root and recheck the grant before
// releasing the result. Opens components without following symbolic links.
auto ReadAttachedFolder(const std::filesystem::path& root,
                        const ::tsugumi::json::Members& arguments,
                        const AgentExclude* policy = nullptr) -> std::string;

}  // namespace tsugumi::host
