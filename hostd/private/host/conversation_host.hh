// The host side of the conversation store: project folders, conversation
// IDs, approvals and the host's per-conversation records in host.sqlite.
#pragma once

#include "agent/providers.hh"
#include "agent/store.hh"
#include "agent/turns.hh"
#include "host/registry.hh"
#include "tsugumi/util/sqlite.hh"

namespace tsugumi::host {
auto ConversationHostFor(sql::Db& db, ProjectRegistry& registry)
    -> agent::ConversationHost;
class Settings;
auto ProviderHostFor(sql::Db& db, Settings& settings) -> agent::ProviderHost;
auto TurnHostFor(sql::Db& db) -> agent::TurnHost;
}  // namespace tsugumi::host
