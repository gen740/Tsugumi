#pragma once
#include "tsugumi/protocol/host_generated.h"
#include "tsugumi/util/sqlite.hh"

namespace tsugumi::host {
auto HandlesMcpOAuth(Tsugumi::Host::RequestPayload type) -> bool;
// Called under the Host state gate, after the user Hello.
auto McpOAuth(sql::Db& db, const Tsugumi::Host::Request& request, uint64_t id)
    -> std::string;
}  // namespace tsugumi::host
