#include "host/credentials.hh"

#include <chrono>

#include "agent/provider.hh"
#include "host/failure.hh"
#include "tsugumi/util/flat_file.hh"

namespace tsugumi::host {
namespace HS = Tsugumi::HostState;
namespace {
auto Now() -> int64_t {
  return std::chrono::duration_cast<std::chrono::milliseconds>(
             std::chrono::system_clock::now().time_since_epoch())
      .count();
}
}  // namespace

Credentials::Credentials(StateGate& g, sql::Db& database, std::stop_token token)
    : gate(g), db(database), stop(token) {}

auto Credentials::Get(const std::string& id) -> HS::CredentialT {
  std::lock_guard lock(gate.mutex);
  auto q = db.prepare("SELECT record FROM credentials WHERE id=?");
  q.bind(1, id);
  if (!q.step())
    throw Failure("not_configured",
                  "Sign in to the selected model account first");
  return flat::decode<HS::Credential>(q.blob(0)).value();
}
auto Credentials::Save(const std::string& id, const HS::CredentialT& value)
    -> void {
  std::lock_guard lock(gate.mutex);
  auto q = db.prepare("INSERT OR REPLACE INTO credentials VALUES(?,?)");
  q.bind(1, id).bind_blob(2, flat::encode<HS::Credential>(value)).run();
}
auto Credentials::AccessToken(
    const std::string& id, std::string_view stale,
    const std::function<void(const std::string&)>& changed) -> std::string {
  std::lock_guard credential_lock(credential_mutex);
  auto value = Get(id);
  const auto save = [&](bool HS::AccountT::* disabled_field = nullptr) {
    std::lock_guard lock(gate.mutex);
    sql::Transaction tx(db);
    Save(id, value);
    std::vector<std::string> profiles;
    if (disabled_field) {
      auto q = db.prepare("SELECT profile,record FROM accounts WHERE id=?");
      q.bind(1, id);
      std::vector<std::pair<std::string, HS::AccountT>> changes;
      while (q.step()) {
        auto account = flat::decode<HS::Account>(q.blob(1)).value();
        if (account.*disabled_field) {
          account.*disabled_field = false;
          changes.emplace_back(q.text(0), std::move(account));
        }
      }
      for (const auto& [profile, account] : changes) {
        db.prepare("UPDATE accounts SET record=? WHERE profile=? AND id=?")
            .bind_blob(1, flat::encode<HS::Account>(account))
            .bind(2, profile).bind(3, id).run();
        profiles.push_back(profile);
      }
    }
    tx.commit();
    if (changed)
      for (const auto& profile : profiles) changed(profile);
  };
  if (value.refresh_token.empty()) {
    agent::ProviderError failure("Sign in to ChatGPT again");
    failure.sign_in_required = true;
    throw failure;
  }
  const auto scopes = ' ' + value.scope + ' ';
  if (!scopes.contains(" chatgpt.tokens.use.direct "))
    throw agent::ProviderError(
        "The ChatGPT plan is not enabled for this registration", false, 0, {},
        "chatgpt_plan_disabled");
  const auto token = value.access_token;
  const auto expires = value.expires_at_ms;
  // Refresh before expiry so a token remains usable while issuing the request.
  if (!token.empty() &&
      ((!stale.empty() && token != stale) ||
       (stale.empty() && expires > static_cast<uint64_t>(Now() + 300000))))
    return token;
  agent::RefreshedCredential refreshed;
  try {
    refreshed = agent::RefreshCredential(
        {value.token_endpoint, id,
         value.refresh_token, value.resource},
        stop);
  } catch (const agent::ProviderError& error) {
    if (!error.retryable && (error.code == "invalid_grant" ||
                             error.code == "invalid_refresh_token" ||
                             error.code == "token_expired" ||
                             error.code == "refresh_token_expired" ||
                             error.code == "refresh_token_invalidated" ||
                             error.code == "refresh_token_reused" ||
                             error.code == "refresh_token_revoked")) {
      value.access_token.clear();
      value.refresh_token.clear();
      value.expires_at_ms = 0;
      save(&HS::AccountT::signed_in);
      agent::ProviderError failure("Sign in to ChatGPT again", false,
                                   error.status, error.retry_after, error.code,
                                   error.curl_code);
      failure.sign_in_required = true;
      throw failure;
    }
    throw;
  }
  value.access_token = refreshed.access_token;
  value.refresh_token = refreshed.refresh_token;
  value.expires_at_ms = Now() + static_cast<int64_t>(refreshed.expires_in) * 1000;
  if (!refreshed.id_token.empty())
    value.id_token = refreshed.id_token;
  if (refreshed.has_scope) value.scope = refreshed.scope;
  // A successful refresh consumes the old token even if permission narrowed.
  // Persist its replacement before deciding whether inference is allowed.
  const auto granted = ' ' + value.scope + ' ';
  const bool enabled = granted.contains(" chatgpt.tokens.use.direct ");
  save(enabled ? nullptr : &HS::AccountT::plan_enabled);
  if (!enabled)
    throw agent::ProviderError(
        "The ChatGPT plan is not enabled for this registration", false, 0, {},
        "chatgpt_plan_disabled");
  return refreshed.access_token;
}
auto Credentials::Revoke(const std::string& id) -> bool {
  try {
    const auto value = Get(id);
    const auto endpoint = value.revocation_endpoint;
    const auto token = value.refresh_token;
    if (endpoint.empty() || token.empty()) return false;
    agent::RevokeCredential(endpoint, id, token, stop);
    return true;
  } catch (const Failure&) {
    return false;
  } catch (const agent::ProviderError&) {
    return false;
  }
}

auto Credentials::Secrets() -> std::vector<std::string> {
  std::lock_guard lock(gate.mutex);
  std::vector<std::string> secrets;
  auto q = db.prepare("SELECT record FROM credentials");
  while (q.step()) {
    const auto record = flat::decode<HS::Credential>(q.blob(0)).value();
    for (const auto& value : {record.access_token, record.refresh_token, record.id_token}) {
      if (!value.empty()) secrets.push_back(value);
    }
  }
  return secrets;
}
}  // namespace tsugumi::host
