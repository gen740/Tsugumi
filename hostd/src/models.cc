#include "host/models.hh"

#include <algorithm>

#include "agent/wire.hh"
#include "host/failure.hh"
#include "host/settings.hh"
#include "host/wire_helpers.hh"
#include "tsugumi/protocol/host_state_generated.h"
#include "tsugumi/util/flat_file.hh"

namespace tsugumi::host {
namespace H = Tsugumi::Host;
namespace HS = Tsugumi::HostState;
namespace wire = agent::wire;
namespace {
struct CatalogKey {
  std::string_view provider;
  std::string_view profile;
  std::string_view account_profile;

  // The profile owns the endpoint and keys; a ChatGPT plan can use another
  // profile's credentials.
  CatalogKey(std::string_view provider, std::string_view profile,
             std::string_view account)
      : provider(provider),
        profile(profile.empty() ? "desktop" : profile),
        account_profile(provider == "chatgpt" && !account.empty()
                            ? account
                            : this->profile) {}

  auto Bind(sql::Stmt& q) const -> sql::Stmt& {
    return q.bind(1, provider).bind(2, profile).bind(3, account_profile);
  }
};

auto ReadCatalog(sql::Db& db, CatalogKey key) -> HS::ModelCatalogT {
  auto q = db.prepare(
      "SELECT models FROM model_lists WHERE id=? AND "
      "profile=? AND account_profile=?");
  if (key.Bind(q).step())
    return flat::decode<HS::ModelCatalog>(q.blob(0)).value();
  return {};
}
}  // namespace

Models::Models(sql::Db& db, Settings& settings, std::stop_token stop,
               std::function<std::vector<std::string>()> redaction_strings)
    : db(db),
      host_settings(&settings),
      stop(stop),
      redaction_strings(std::move(redaction_strings)) {}

auto Models::StoredChatGPTModels(sql::Db& db) -> std::vector<std::string> {
  std::vector<std::string> models;
  auto q = db.prepare("SELECT models FROM model_lists WHERE id='chatgpt'");
  while (q.step()) {
    const auto catalog = flat::decode<HS::ModelCatalog>(q.blob(0)).value();
    for (const auto& model : catalog.models)
      if (!std::ranges::contains(models, model->id))
        models.push_back(model->id);
  }
  return models;
}

auto Models::ContextWindowTokens(sql::Db& db, std::string_view provider,
                                 std::string_view model,
                                 std::string_view profile,
                                 std::string_view account_profile) -> uint32_t {
  for (const auto& entry :
       ReadCatalog(db, {provider, profile, account_profile}).models)
    if (entry->id == model && entry->context_window_tokens)
      return entry->context_window_tokens;
  // Exact IDs offered in agent/Shared/agent.json. Unknown models deliberately
  // use 128K; the provider's context refusal remains the final safety net.
  // Sources: platform.claude.com/docs/en/build-with-claude/context-windows
  // and developers.openai.com/api/docs/models/<model-id>.
  for (const auto* id :
       {"claude-fable-5-1", "claude-mythos-5-1", "claude-fable-5",
        "claude-mythos-5", "claude-opus-5-5", "claude-opus-5",
        "claude-opus-4-8", "claude-opus-4-7", "claude-opus-4-6",
        "claude-sonnet-5-5", "claude-sonnet-5", "claude-sonnet-4-6",
        "claude-haiku-5-5", "claude-mythos-preview"})
    if (model == id) return 1000000;
  if (model == "claude-opus-4-5-20251101") return 200000;
  for (const auto* id : {"gpt-6.1-sol", "gpt-6.1-terra", "gpt-6-astra",
                         "gpt-6-sol", "gpt-6-luna", "gpt-5.6-sol",
                         "gpt-5.6-terra", "gpt-5.6-luna", "gpt-5.5"})
    if (model == id) return 1050000;
  return 128000;
}

auto Models::Handle(const RequestIn& request, bool human,
                    std::unique_lock<std::recursive_mutex>& lock)
    -> std::string {
  const auto* r = H::GetMessage(request.frame->data())->payload_as_Request();
  Human(human);
  const auto* p = r->value_as_ModelsListRequest();
  const auto key = p->provider_id()->str();
  if (key.empty())
    throw Failure(FailureCode::invalid_request,
                  "A model catalog needs a provider ID");
  const CatalogKey connection{key, flatbuffers::GetStringView(p->profile()),
                              flatbuffers::GetStringView(p->account_profile())};
  if (p->refresh()) {
    Tsugumi::Service::ProviderSelectionT selection;
    selection.profile = Text(p->profile());
    selection.provider_id = key;
    selection.account_profile = Text(p->account_profile());
    auto config = host_settings->Resolve(selection);
    lock.unlock();
    const auto fresh = agent::ListModels(config, stop);
    lock.lock();
    if (!fresh.empty()) {
      HS::ModelCatalogT catalog;
      const auto secrets = redaction_strings();
      for (const auto& model : fresh) {
        auto& entry =
            catalog.models.emplace_back(std::make_unique<HS::CatalogModelT>());
        entry->id = Settings::Redact(model.id, secrets);
        entry->name = Settings::Redact(model.name, secrets);
        entry->context_window_tokens = model.context_window_tokens;
      }
      auto q = db.prepare("INSERT OR REPLACE INTO model_lists VALUES(?,?,?,?)");
      connection.Bind(q)
          .bind_blob(4, flat::encode<HS::ModelCatalog>(catalog))
          .run();
    }
  }
  H::ModelListT result;
  for (auto& entry : ReadCatalog(db, connection).models) {
    auto& model = result.models.emplace_back(std::make_unique<H::ModelT>());
    model->id = std::move(entry->id);
    model->name = std::move(entry->name);
  }
  return wire::HostReply(request.request_id, std::move(result));
}
}  // namespace tsugumi::host
