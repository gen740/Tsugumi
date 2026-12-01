#include "host/mcp_oauth.hh"

#include <algorithm>
#include <stdexcept>

#include "agent/wire.hh"
#include "host/enum_names.hh"
#include "host/failure.hh"
#include "tsugumi/util/crypto.hh"
#include "tsugumi/util/json_object.hh"

namespace tsugumi::host {
namespace H = Tsugumi::Host;
namespace {
using crypto::sha256_hex;
auto Text(const flatbuffers::String* s) -> std::string {
  return s ? s->str() : "";
}

// The OAuth error name is both the code and the message.
auto Fail(uint64_t id, FailureCode code) -> std::string {
  Tsugumi::Service::FailureT failure;
  failure.code = code;
  failure.message = FailureName(code);
  return agent::wire::HostReply(id, std::move(failure));
}

auto Challenge(const std::string& verifier) -> std::string {
  if (verifier.size() < 43 || verifier.size() > 128 ||
      verifier.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRS"
                                 "TUVWXYZ0123456789-._~") != std::string::npos)
    return {};
  crypto::Sha256 hash;
  hash.update(verifier);
  const auto digest = hash.finish();
  auto out = crypto::base64(digest.data(), digest.size());
  std::replace(out.begin(), out.end(), '+', '-');
  std::replace(out.begin(), out.end(), '/', '_');
  out.pop_back();
  return out;
}

// The HTTP edge validates the URI before calling the Host. RFC 8252 lets
// native clients choose a fresh loopback port. Store the exact URI selected
// at authorization on the grant for the callback and code exchange.
auto RedirectKey(std::string uri) -> std::string {
  for (std::string_view prefix :
       {"http://127.0.0.1:", "http://localhost:", "http://[::1]:"}) {
    if (uri.starts_with(prefix)) {
      const auto suffix = uri.find_first_of("/?", prefix.size());
      uri.erase(prefix.size() - 1, suffix - (prefix.size() - 1));
      break;
    }
  }
  return uri;
}

auto Connections(sql::Db& db) -> H::McpConnectionsT {
  H::McpConnectionsT out;
  auto rows = db.prepare(
      "SELECT g.id,client,g.redirect,match_code,status FROM mcp_grants g "
      "JOIN mcp_clients c ON c.id=g.client WHERE expires>unixepoch() "
      "AND status IN ('pending','approved','code','connected') ORDER BY "
      "g.rowid DESC");
  while (rows.step()) {
    auto row = std::make_unique<H::McpConnectionT>();
    row->id = rows.text(0);
    row->client_id = rows.text(1);
    row->redirect_uri = rows.text(2);
    row->pending = rows.text(4) == "pending";
    if (row->pending) row->match_code = rows.text(3);
    out.connections.push_back(std::move(row));
  }
  return out;
}
}  // namespace

auto HandlesMcpOAuth(H::RequestPayload type) -> bool {
  return type >= H::RequestPayload::McpRegisterRequest &&
         type <= H::RequestPayload::McpConnectionActionRequest;
}

auto McpOAuth(sql::Db& db, const H::Request& request, uint64_t id)
    -> std::string {
  if (auto p = request.value_as_McpInspectRequest()) {
    H::McpIdentityT out;
    auto row = db.prepare(
        "SELECT g.id FROM mcp_grants g JOIN mcp_clients c ON c.id=g.client "
        "WHERE resource=? AND status='connected' AND access=? AND "
        "access_until>unixepoch() AND expires>unixepoch()");
    row.bind(1, Text(p->resource())).bind(2, sha256_hex(Text(p->token())));
    if (row.step()) out.grant_id = row.text(0);
    return agent::wire::HostReply(id, std::move(out));
  }
  if (request.value_as_McpConnectionsRequest())
    return agent::wire::HostReply(id, Connections(db));
  sql::Transaction tx(db);
  auto reply = [&](auto value) {
    tx.commit();
    return agent::wire::HostReply(id, std::move(value));
  };
  if (auto p = request.value_as_McpConnectionActionRequest()) {
    const auto grant = Text(p->id());
    if (p->action() == H::McpAction::Revoke) {
      // Disconnect this registered client, including its other sessions and
      // pending approvals.
      db.prepare(
            "DELETE FROM mcp_grants WHERE client=(SELECT client FROM "
            "mcp_grants WHERE id=?)")
          .bind(1, grant)
          .run();
    } else {
      db.prepare(
            "UPDATE mcp_grants SET status=? WHERE id=? AND status='pending' "
            "AND expires>unixepoch()")
          .bind(1, p->action() == H::McpAction::Approve ? "approved" : "denied")
          .bind(2, grant)
          .run();
    }
    return reply(Connections(db));
  }
  if (auto p = request.value_as_McpRegisterRequest()) {
    db.exec(
        "DELETE FROM mcp_grants WHERE expires<=unixepoch();"
        "DELETE FROM mcp_spent WHERE grant_id NOT IN (SELECT id FROM "
        "mcp_grants);"
        "DELETE FROM mcp_clients WHERE used<unixepoch()-2592000 AND id NOT IN "
        "(SELECT client FROM mcp_grants)");
    const auto method = Text(p->auth_method());
    if (method != "none" && method != "client_secret_basic" &&
        method != "client_secret_post")
      return Fail(id, FailureCode::invalid_client_metadata);
    // A burst of anonymous registrations must not reserve the client table
    // for a month. At capacity, recycle the oldest unused registration.
    db.exec(
        "DELETE FROM mcp_clients WHERE id=(SELECT id FROM mcp_clients "
        "WHERE id NOT IN (SELECT client FROM mcp_grants) "
        "ORDER BY used,rowid LIMIT 1) AND (SELECT count(*) FROM "
        "mcp_clients)>=4096");
    std::vector<std::string> keys;
    for (auto uri : *p->redirect_uris())
      keys.push_back(json::Quote(RedirectKey(uri->str())));
    H::McpRegistrationT out;
    out.client_id = crypto::uuid4();
    if (method != "none") out.secret = crypto::random_token(32);
    db.prepare(
          "INSERT INTO mcp_clients SELECT ?,?,?,?,?,unixepoch() WHERE (SELECT "
          "count(*) FROM mcp_clients)<4096")
        .bind(1, out.client_id)
        .bind(2, Text(p->resource()))
        .bind(3, json::Encode(keys))
        .bind(4, method)
        .bind(5, sha256_hex(out.secret))
        .run();
    if (!db.changes()) return Fail(id, FailureCode::temporarily_unavailable);
    return reply(std::move(out));
  }
  if (auto p = request.value_as_McpAuthorizeRequest()) {
    db.exec("DELETE FROM mcp_grants WHERE expires<=unixepoch()");
    auto client = Text(p->client_id());
    db.prepare(
          "UPDATE mcp_clients SET used=unixepoch() WHERE id=? AND resource=? "
          "AND EXISTS (SELECT 1 FROM json_each(redirects) WHERE value=?)")
        .bind(1, client)
        .bind(2, Text(p->resource()))
        .bind(3, RedirectKey(Text(p->redirect_uri())))
        .run();
    if (!db.changes()) return Fail(id, FailureCode::invalid_request);
    H::McpWaitingT out;
    out.handle = crypto::random_token(32);
    out.match_code = crypto::random_token(4);
    db.prepare(
          "INSERT INTO "
          "mcp_grants(id,client,redirect,match_code,handle,state,challenge,"
          "status,"
          "expires) "
          "SELECT ?,?,?,?,?,?,?,'pending',unixepoch()+300 WHERE (SELECT "
          "count(*) "
          "FROM mcp_grants)<512")
        .bind(1, crypto::uuid4())
        .bind(2, client)
        .bind(3, Text(p->redirect_uri()))
        .bind(4, out.match_code)
        .bind(5, sha256_hex(out.handle))
        .bind(6, Text(p->state()))
        .bind(7, Text(p->challenge()))
        .run();
    if (!db.changes()) return Fail(id, FailureCode::temporarily_unavailable);
    return reply(std::move(out));
  }
  if (auto p = request.value_as_McpPollRequest()) {
    auto row = db.prepare(
        "SELECT g.id,status,redirect,state FROM mcp_grants g JOIN mcp_clients "
        "c ON c.id=g.client "
        "WHERE resource=? AND handle=? AND match_code=? AND "
        "expires>unixepoch()");
    row.bind(1, Text(p->resource()))
        .bind(2, sha256_hex(Text(p->handle())))
        .bind(3, Text(p->match_code()));
    if (!row.step()) return Fail(id, FailureCode::invalid_request);
    H::McpAuthorizationT out;
    // A grant found by its handle holds one of the enum's names: the handle
    // is cleared when it moves on to "code" or "connected".
    out.status = host::EnumNamed(H::EnumValuesMcpAuthorizationStatus(),
                                 H::EnumNameMcpAuthorizationStatus, row.text(1));
    if (out.status != H::McpAuthorizationStatus::pending) {
      out.redirect_uri = row.text(2);
      out.state = row.text(3);
      if (out.status == H::McpAuthorizationStatus::approved) out.code = crypto::random_token(32);
      db.prepare(
            "UPDATE mcp_grants SET "
            "status=?,code=NULLIF(?,''),state=NULL,handle=NULL,match_code=NULL,"
            "expires=unixepoch()+60 WHERE id=?")
          .bind(1, out.code.empty() ? "denied" : "code")
          .bind(2, out.code.empty() ? "" : sha256_hex(out.code))
          .bind(3, row.text(0))
          .run();
    }
    return reply(std::move(out));
  }
  const auto& p = *request.value_as_McpTokenRequest();
  const auto client = Text(p.client_id());
  auto registered = db.prepare(
      "SELECT method,secret FROM mcp_clients WHERE id=? AND "
      "resource=?");
  registered.bind(1, client).bind(2, Text(p.resource()));
  if (!registered.step() || registered.text(0) != Text(p.auth_method()) ||
      !crypto::equal_secret(registered.text(1), sha256_hex(Text(p.secret()))))
    return Fail(id, FailureCode::invalid_client);
  const auto digest = sha256_hex(Text(p.credential()));
  auto grant = db.prepare(
      p.refresh()
          ? "SELECT id,challenge,redirect FROM mcp_grants WHERE client=? AND "
            "refresh=? AND status='connected' AND expires>unixepoch()"
          : "SELECT id,challenge,redirect FROM mcp_grants WHERE client=? AND "
            "code=? AND status='code' AND expires>unixepoch()");
  grant.bind(1, client).bind(2, digest);
  if (!grant.step()) {
    if (p.refresh()) {
      db.prepare(
            "DELETE FROM mcp_grants WHERE client=? AND id=(SELECT grant_id "
            "FROM mcp_spent WHERE token=?)")
          .bind(1, client)
          .bind(2, digest)
          .run();
      tx.commit();
    }
    return Fail(id, FailureCode::invalid_grant);
  }
  if (!p.refresh() && (grant.text(2) != Text(p.redirect_uri()) ||
                       !crypto::equal_secret(
                           grant.text(1), Challenge(Text(p.code_verifier())))))
    return Fail(id, FailureCode::invalid_grant);
  const auto grant_id = grant.text(0);
  if (p.refresh())
    db.prepare("INSERT INTO mcp_spent VALUES(?,?)")
        .bind(1, digest)
        .bind(2, grant_id)
        .run();
  H::McpTokensT out;
  out.access_token = crypto::random_token(32);
  out.refresh_token = crypto::random_token(32);
  out.expires_in = 3600;
  db.prepare(
        "UPDATE mcp_grants SET "
        "code=NULL,challenge=NULL,status='connected',access=?,refresh=?,"
        "access_until=unixepoch()+?,expires=unixepoch()+2592000 WHERE id=?")
      .bind(1, sha256_hex(out.access_token))
      .bind(2, sha256_hex(out.refresh_token))
      .bind(3, static_cast<int>(out.expires_in))
      .bind(4, grant_id)
      .run();
  return reply(std::move(out));
}
}  // namespace tsugumi::host
