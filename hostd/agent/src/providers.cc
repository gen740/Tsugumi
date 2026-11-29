#include "agent/providers.hh"

#include "host/settings.hh"
#include "tsugumi/util/flat_file.hh"

namespace tsugumi::agent {
namespace S = Tsugumi::Service;
Providers::Providers(host::StateGate& g, sql::Db& database,
                     host::Settings& host_settings)
    : gate(g), db(database), settings(host_settings) {}

auto Providers::Configure(const std::string& id, const S::ProviderSelectionT& selection)
    -> void {
  auto q = db.prepare("INSERT OR REPLACE INTO providers VALUES(?,?)");
  q.bind(1, id).bind_blob(2, flat::encode<S::ProviderSelection>(selection)).run();
}
auto Providers::Selection(const std::string& id) -> S::ProviderSelectionT {
  auto q = db.prepare("SELECT record FROM providers WHERE conversation=?");
  q.bind(1, id);
  if (!q.step()) return {};
  return flat::decode<S::ProviderSelection>(q.blob(0)).value();
}
auto Providers::ForConversation(const std::string& id) -> ProviderConfig {
  return settings.Resolve(Selection(id));
}
auto Providers::Profile(const std::string& conversation) -> std::string {
  std::lock_guard lock(gate.mutex);
  const auto profile = Selection(conversation).profile;
  return profile.empty() ? "desktop" : profile;
}
}  // namespace tsugumi::agent
