// The host side of the conversation store: project folders, conversation
// IDs, approvals and the host's per-conversation records in host.sqlite.
#pragma once

#include "agent/dispatch.hh"
#include "agent/provider.hh"
#include "agent/store.hh"
#include "agent/turns.hh"
#include "host/registry.hh"
#include "tsugumi/util/sqlite.hh"

namespace tsugumi::host {
auto ConversationHostFor(sql::Db& db, ProjectRegistry& registry)
    -> agent::ConversationHost;
class Settings;
auto ConfigureProvider(sql::Db& db, const std::string& id,
                       const Tsugumi::Service::ProviderSelectionT& selection)
    -> void;
auto ProviderHostFor(sql::Db& db, Settings& settings) -> agent::ProviderHost;
auto TurnHostFor(sql::Db& db) -> agent::TurnHost;
auto ToolHostFor(sql::Db& db, agent::Tools& tools) -> agent::ToolHost;
}  // namespace tsugumi::host
