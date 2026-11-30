#pragma once

#include <functional>
#include <string>

#include "agent/provider.hh"
#include "host/state_gate.hh"
#include "tsugumi/protocol/service_common_generated.h"

namespace tsugumi::agent {
// What the Agent needs from the host about models: a conversation's provider
// selection, which the host keeps, and the provider configuration a selection
// resolves to now, keys included.
struct ProviderHost {
  std::function<Tsugumi::Service::ProviderSelectionT(const std::string&)>
      selection;
  std::function<void(const std::string&,
                     const Tsugumi::Service::ProviderSelectionT&)>
      configure;
  std::function<ProviderConfig(const Tsugumi::Service::ProviderSelectionT&)>
      resolve;
};
// Conversation selections contain no credentials. Resolve against current
// host Settings when a turn, helper or summary needs a provider.
struct Providers {
  Providers(host::StateGate& gate, ProviderHost host);
  // Called under the shared state gate, including during turn acceptance.
  auto Configure(const std::string& id, const Tsugumi::Service::ProviderSelectionT& selection) -> void;
  auto Selection(const std::string& id) -> Tsugumi::Service::ProviderSelectionT;
  auto Resolve(const Tsugumi::Service::ProviderSelectionT& selection)
      -> ProviderConfig;
  auto ForConversation(const std::string& id) -> ProviderConfig;
  auto Profile(const std::string& conversation) -> std::string;

  host::StateGate& gate;
  ProviderHost host_access;
};
}  // namespace tsugumi::agent
