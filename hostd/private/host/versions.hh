#pragma once

#include <mutex>
#include <string>

#include "tsugumi/rpc/transport.hh"

namespace tsugumi::host {
struct ProjectRegistry;
auto HandleVersions(ProjectRegistry& registry, const RequestIn& request,
                    bool human, std::unique_lock<std::recursive_mutex>& lock)
    -> std::string;
}  // namespace tsugumi::host
