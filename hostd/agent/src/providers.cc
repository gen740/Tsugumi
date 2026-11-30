#include "agent/providers.hh"

namespace tsugumi::agent {
namespace S = Tsugumi::Service;
Providers::Providers(host::StateGate& g, ProviderHost h)
    : gate(g), host_access(std::move(h)) {}

auto Providers::Configure(const std::string& id,
                          const S::ProviderSelectionT& selection) -> void {
  host_access.configure(id, selection);
}
auto Providers::Selection(const std::string& id) -> S::ProviderSelectionT {
  return host_access.selection(id);
}
auto Providers::Resolve(const S::ProviderSelectionT& selection)
    -> ProviderConfig {
  return host_access.resolve(selection);
}
auto Providers::ForConversation(const std::string& id) -> ProviderConfig {
  return Resolve(Selection(id));
}
auto Providers::Profile(const std::string& conversation) -> std::string {
  std::lock_guard lock(gate.mutex);
  const auto profile = Selection(conversation).profile;
  return profile.empty() ? "desktop" : profile;
}
}  // namespace tsugumi::agent
