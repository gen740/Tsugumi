#pragma once

#include <string>

#include "tsugumi/protocol/host_generated.h"

namespace tsugumi::host {
auto PermissionKinds(Tsugumi::Host::Language language)
    -> Tsugumi::Host::PermissionKindsT;
}  // namespace tsugumi::host
