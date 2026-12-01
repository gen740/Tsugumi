#pragma once

#include "tsugumi/protocol/host_generated.h"

namespace tsugumi::host {
// The permissions a Card can ask the host for. Each UI names and draws them.
auto PermissionKinds() -> Tsugumi::Host::PermissionKindsT;
}  // namespace tsugumi::host
