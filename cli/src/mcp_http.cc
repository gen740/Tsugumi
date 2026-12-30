#include <curl/curl.h>
#include <fcntl.h>
#include <sys/file.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <future>
#include <mutex>
#include <ranges>
#include <regex>
#include <thread>

#include "mcp.hh"
#include "mcp_http_io.hh"
#include "rpc.hh"
#include "tsugumi/util/crypto.hh"

namespace tsugumi::cli {
namespace {
namespace H = Tsugumi::Host;
using json::Encode;
using json::Quote;
using Fields = std::map<std::string, std::string>;
using Clock = std::chrono::steady_clock;
constexpr auto kScope = "tsugumi.external";

auto Error(unsigned status, std::string_view code) -> HttpResponse {
  return {status, Encode(Fields{{"error", Quote(code)}})};
}
auto Json(Fields fields, unsigned status = 200) -> HttpResponse {
  return {status, Encode(fields)};
}
auto Escape(std::string_view s) -> std::string {
  constexpr char hex[] = "0123456789ABCDEF";
  std::string out;
  for (unsigned char c : s) {
    if ((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
        (c >= '0' && c <= '9') || c == '-' || c == '.' || c == '_' || c == '~')
      out += static_cast<char>(c);
    else {
      out += '%';
      out += hex[c >> 4];
      out += hex[c & 15];
    }
  }
  return out;
}
auto Decode(std::string_view s) -> std::string {
  auto nibble = [](char c) -> int {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    throw std::invalid_argument("percent encoding");
  };
  std::string out;
  for (size_t i = 0; i < s.size(); ++i) {
    char c = s[i];
    if (c == '%') {
      if (s.size() - i < 3) throw std::invalid_argument("percent encoding");
      c = static_cast<char>(16 * nibble(s[i + 1]) + nibble(s[i + 2]));
      i += 2;
    } else if (c == '+')
      c = ' ';
    if (static_cast<unsigned char>(c) < 32 || c == 127)
      throw std::invalid_argument("control character");
    out += c;
  }
  return out;
}
auto Form(std::string_view s) -> Fields {
  Fields out;
  while (!s.empty()) {
    auto end = s.find('&');
    auto pair = s.substr(0, end);
    auto eq = pair.find('=');
    if (eq == pair.npos) throw std::invalid_argument("invalid form");
    auto key = Decode(pair.substr(0, eq));
    auto value = Decode(pair.substr(eq + 1));
    auto [it, inserted] = out.try_emplace(key, value);
    // RFC 8707 allows repeated resource parameters. This issuer serves one
    // audience; never discard a different requested resource.
    if (!inserted && (key != "resource" || it->second != value))
      throw std::invalid_argument("conflicting form parameters");
    if (end == s.npos) break;
    s.remove_prefix(end + 1);
  }
  return out;
}
auto Str(const flatbuffers::String* s) -> std::string {
  return s ? s->str() : "";
}

// Parse without fetching. Preserve the exact registered spelling for OAuth.
// Reject characters interpreted differently by browsers and URI parsers.
auto ValidOAuthUrl(const std::string& uri) -> bool {
  if (uri.empty() || uri.size() > 2048 ||
      !std::ranges::all_of(uri, [](unsigned char c) {
        return c > 32 && c < 127 && c != '\\' && c != '#';
      }))
    return false;
  const bool native = uri.starts_with("http://");
  if (!native && !uri.starts_with("https://")) return false;
  const auto start = native ? 7u : 8u;
  auto authority = std::string_view(uri).substr(start);
  authority = authority.substr(0, authority.find_first_of("/?"));
  if (authority.empty() || authority.find_first_of("@%") != authority.npos)
    return false;
  const auto parsed = std::unique_ptr<CURLU, decltype(&curl_url_cleanup)>(
      curl_url(), curl_url_cleanup);
  if (!parsed || curl_url_set(parsed.get(), CURLUPART_URL, uri.c_str(),
                              CURLU_DISALLOW_USER) != CURLUE_OK)
    return false;
  if (!native) return true;
  const auto port = authority.find(':', authority.starts_with("[::1]") ? 5 : 0);
  const auto host = authority.substr(0, port);
  return host == "127.0.0.1" || host == "[::1]" || host == "localhost";
}

struct Session {
  std::shared_ptr<McpSession> dispatch;
  std::string grant, version;
  Clock::time_point used;
};
class Edge {
 public:
  Edge(Launch launch, const Ready& ready, std::string base, unsigned short port)
      : launch_(std::move(launch)),
        base_(std::move(base)),
        local_("127.0.0.1:" + std::to_string(port)) {
    // Use the configured origin and prefix for all routing and discovery.
    // A proxy may rewrite Host, but forwarded headers never define an issuer.
    if (!base_.starts_with("https://") || !ValidOAuthUrl(base_))
      throw std::invalid_argument("expected a canonical HTTPS base URL");
    const auto path = base_.find('/', 8);
    origin_ = base_.substr(0, path);
    authority_ = origin_.substr(8);
    prefix_ = path == base_.npos ? "" : base_.substr(path);
    static const std::regex prefix(R"((/[A-Za-z0-9._~-]+)*)");
    if (base_.find('?') != base_.npos || authority_.ends_with(":443") ||
        !std::regex_match(prefix_, prefix) ||
        std::ranges::any_of(std::views::split(prefix_, '/'), [](auto segment) {
          auto name = std::string_view(segment);
          return name == "." || name == "..";
        }))
      throw std::invalid_argument("expected a canonical HTTPS base URL and path");
    resource_ = base_ + "/mcp";
    resource_metadata_ =
        "/.well-known/oauth-protected-resource" + prefix_ + "/mcp";
    Connect(ready);
    expiry_ = std::jthread([this](std::stop_token stop) {
      std::unique_lock lock(sessions_mutex_);
      std::condition_variable_any wake;
      while (!stop.stop_requested()) {
        wake.wait_for(lock, stop, std::chrono::minutes(1),
                      [] { return false; });
        const auto oldest = Clock::now() - std::chrono::minutes(30);
        std::erase_if(sessions_, [&](const auto& entry) {
          return entry.second.used < oldest &&
                 entry.second.dispatch.use_count() == 1;
        });
      }
    });
  }

  auto Route(const HttpRequest& r) -> HttpResponse {
    if (r.Header("host") != authority_ && r.Header("host") != local_)
      return Error(403, "invalid_host");
    if (r.headers.contains("origin") && r.Header("origin") != origin_)
      return Error(403, "invalid_origin");
    const auto query = r.target.find('?');
    const auto path = r.target.substr(0, query);
    const auto get = r.method == "GET";
    const auto post = r.method == "POST";
    try {
      if (get && path == resource_metadata_)
        return Json(
            {{"resource", Quote(resource_)},
             {"authorization_servers", Encode(std::vector{Quote(base_)})},
             {"scopes_supported", R"(["tsugumi.external"])"},
             {"bearer_methods_supported", R"(["header"])"}});
      if (get && path == "/.well-known/oauth-authorization-server" + prefix_)
        return Json(
            {{"issuer", Quote(base_)},
             {"authorization_endpoint", Quote(base_ + "/authorize")},
             {"token_endpoint", Quote(base_ + "/token")},
             {"registration_endpoint", Quote(base_ + "/register")},
             {"authorization_response_iss_parameter_supported", "true"},
             {"response_types_supported", R"(["code"])"},
             {"grant_types_supported",
              R"(["authorization_code","refresh_token"])"},
             {"code_challenge_methods_supported", R"(["S256"])"},
             {"scopes_supported", R"(["tsugumi.external"])"},
             {"token_endpoint_auth_methods_supported",
              R"(["none","client_secret_basic","client_secret_post"])"}});
      if (path == prefix_ + "/mcp") return Mcp(r);
      const auto content = r.Header("content-type");
      const auto media = content.substr(0, content.find(';'));
      if (r.body.size() > 65536) return Error(413, "invalid_request");
      if (post && path == prefix_ + "/register" && media == "application/json")
        return Register(json::Object(r.body));
      if (get && path == prefix_ + "/authorize" && query != r.target.npos)
        return Authorize(Form(r.target.substr(query + 1)));
      if (get && path.starts_with(prefix_ + "/wait/"))
        return Poll(r, path.substr(prefix_.size() + 6));
      if (post && path == prefix_ + "/token" &&
          media == "application/x-www-form-urlencoded")
        return Token(r, Form(r.body));
      return Error(404, "not_found");
    } catch (const RpcFailure& failure) {
      if (failure.code == FailureCode::invalid_client)
        return {401,
                R"({"error":"invalid_client"})",
                {{"WWW-Authenticate", "Basic realm=\"MCP\""}}};
      if (failure.code == FailureCode::temporarily_unavailable)
        return Error(429, FailureName(failure.code));
      return Error(400, FailureName(failure.code));
    } catch (const std::invalid_argument&) {
      return Error(400, "invalid_request");
    } catch (const json::DecodeFailure&) {
      return Error(400, "invalid_request");
    }
  }

 private:
  auto Connect(const Ready& ready) -> void {
    client::Options options;
    options.protocol = client::Protocol::Host;
    options.endpoint = "unix:" + ready.host_socket;
    auto connection = std::make_shared<client::Connection>(options);
    auto closed = std::make_shared<std::atomic<bool>>(false);
    connection->OnClosed([closed](client::Error) { closed->store(true); });
    if (auto error = connection->Start().get())
      throw std::runtime_error(error.message);
    Tsugumi::Service::HelloRequestT hello;
    hello.token = ready.user_token;
    HostCall<Tsugumi::Service::HelloResult>(*connection, std::move(hello));
    host_ = std::move(connection);
    closed_ = std::move(closed);
  }

  // A host restart preserves grants in its database. Reconnect before the next
  // operation. Never replay an exchange whose reply was lost.
  auto Host() -> std::shared_ptr<client::Connection> {
    std::lock_guard lock(connect_mutex_);
    if (closed_->load()) Connect(EnsureHost(launch_));
    return host_;
  }

  auto Register(const Fields& input) -> HttpResponse {
    auto redirects = json::Array(json::Get(input, "redirect_uris", "[]"));
    if (redirects.empty() || redirects.size() > 32)
      return Error(400, "invalid_redirect_uri");
    H::McpRegisterRequestT req;
    req.resource = resource_;
    for (const auto& raw : redirects) {
      auto uri = json::String(raw);
      if (!ValidOAuthUrl(uri)) return Error(400, "invalid_redirect_uri");
      req.redirect_uris.push_back(std::move(uri));
    }
    req.auth_method =
        json::Text(input, "token_endpoint_auth_method", "client_secret_basic");
    auto reply = HostCall<H::McpRegistration>(*Host(), req);
    Fields out{{"client_id", Quote(Str(reply.view->client_id()))},
               {"redirect_uris", Encode(redirects)},
               {"token_endpoint_auth_method", Quote(req.auth_method)},
               {"grant_types", R"(["authorization_code","refresh_token"])"},
               {"response_types", R"(["code"])"},
               {"scope", Quote(kScope)}};
    if (reply.view->secret()) {
      out["client_secret"] = Quote(Str(reply.view->secret()));
      out["client_secret_expires_at"] = "0";
    }
    return Json(out, 201);
  }
  auto Authorize(Fields f) -> HttpResponse {
    if (f["resource"] != resource_) return Error(400, "invalid_target");
    if (!f["scope"].empty() && f["scope"] != kScope)
      return Error(400, "invalid_scope");
    if (f["response_type"] != "code" || f["code_challenge_method"] != "S256" ||
        !std::regex_match(f["code_challenge"], std::regex("[A-Za-z0-9_-]{43}")))
      return Error(400, "invalid_request");
    if (!ValidOAuthUrl(f["redirect_uri"])) return Error(400, "invalid_request");
    H::McpAuthorizeRequestT req;
    req.resource = resource_;
    req.client_id = f["client_id"];
    req.redirect_uri = f["redirect_uri"];
    req.challenge = f["code_challenge"];
    req.state = f["state"];
    auto reply = HostCall<H::McpWaiting>(*Host(), std::move(req));
    auto path = prefix_ + "/wait/" + Str(reply.view->match_code());
    return {303,
            "",
            {{"Location", origin_ + path},
             {"Set-Cookie",
              "__Secure-tsugumi-mcp=" + Str(reply.view->handle()) + "; Path=" +
                  path + "; Secure; HttpOnly; SameSite=Lax; Max-Age=300"}}};
  }
  auto Poll(const HttpRequest& r, const std::string& match) -> HttpResponse {
    if (!std::regex_match(match, std::regex("[0-9a-f]{8}")))
      return Error(404, "not_found");
    static const std::regex cookie(
        R"((^|; *)__Secure-tsugumi-mcp=([0-9a-f]{64})($|;))");
    std::smatch found;
    const auto cookies = r.Header("cookie");
    if (!std::regex_search(cookies, found, cookie))
      return Error(400, "invalid_request");
    H::McpPollRequestT req;
    req.match_code = match;
    req.handle = found[2];
    req.resource = resource_;
    auto reply = HostCall<H::McpAuthorization>(*Host(), std::move(req));
    const auto status = reply.view->status();
    if (status == H::McpAuthorizationStatus::pending)
      return {
          200,
          "<!doctype html><html lang=ja><meta charset=utf-8><meta "
          "http-equiv=refresh content=2>"
          "<title>Tsugumi</title><h1>Tsugumi で承認を待っています</h1><p>設定 "
          "→ 外部接続で確認コードを照合してください。</p>"
          "<p>In Tsugumi, open Settings → External Connections and match this "
          "code.</p><strong>" +
              match + "</strong></html>",
          {{"Content-Type", "text/html; charset=utf-8"}}};
    auto location = Str(reply.view->redirect_uri());
    location += (location.find('?') == location.npos ? "?iss=" : "&iss=") +
                Escape(base_);
    if (reply.view->state())
      location += "&state=" + Escape(Str(reply.view->state()));
    location += status == H::McpAuthorizationStatus::approved
                    ? "&code=" + Escape(Str(reply.view->code()))
                    : "&error=access_denied";
    return {303, "", {{"Location", location}}};
  }
  auto Token(const HttpRequest& r, Fields f) -> HttpResponse {
    if (f["resource"] != resource_) return Error(400, "invalid_target");
    if (!f["scope"].empty() && f["scope"] != kScope)
      return Error(400, "invalid_scope");
    const auto type = f["grant_type"];
    if (type != "authorization_code" && type != "refresh_token")
      return Error(400, "unsupported_grant_type");
    H::McpTokenRequestT req;
    req.refresh = type == "refresh_token";
    req.resource = resource_;
    req.client_id = f["client_id"];
    req.auth_method =
        f.contains("client_secret") ? "client_secret_post" : "none";
    req.secret = f["client_secret"];
    if (r.headers.contains("authorization")) {
      const auto basic = r.Header("authorization");
      std::string decoded;
      if (!basic.starts_with("Basic ") || req.auth_method != "none" ||
          !crypto::base64_decode(basic.substr(6), decoded))
        return Error(400, "invalid_request");
      auto split = decoded.find(':');
      if (split == decoded.npos) return Error(400, "invalid_request");
      auto id = Decode(decoded.substr(0, split));
      if (!req.client_id.empty() && req.client_id != id)
        return Error(400, "invalid_request");
      req.client_id = id;
      req.secret = Decode(decoded.substr(split + 1));
      req.auth_method = "client_secret_basic";
    }
    req.credential = f[req.refresh ? "refresh_token" : "code"];
    req.redirect_uri = f["redirect_uri"];
    req.code_verifier = f["code_verifier"];
    auto reply = HostCall<H::McpTokens>(*Host(), std::move(req));
    return Json({{"access_token", Quote(Str(reply.view->access_token()))},
                 {"refresh_token", Quote(Str(reply.view->refresh_token()))},
                 {"expires_in", std::to_string(reply.view->expires_in())},
                 {"token_type", Quote("Bearer")},
                 {"scope", Quote(kScope)}});
  }

  auto Mcp(const HttpRequest& r) -> HttpResponse {
    H::McpInspectRequestT req;
    const auto auth = r.Header("authorization");
    std::string grant;
    if (auth.starts_with("Bearer ") && auth.size() == 71) {
      req.token = auth.substr(7);
      req.resource = resource_;
      auto validated = HostCall<H::McpIdentity>(*Host(), std::move(req));
      grant = Str(validated.view->grant_id());
    }
    if (grant.empty())
      return {401,
              "",
              {{"WWW-Authenticate",
                "Bearer resource_metadata=\"" + origin_ + resource_metadata_ +
                    "\", scope=\"tsugumi.external\"" +
                    (auth.empty() ? "" : ", error=\"invalid_token\"")}}};
    if (r.method != "POST" && r.method != "DELETE")
      return {405, "", {{"Allow", "POST, DELETE"}}};
    auto sid = r.Header("mcp-session-id");
    Fields message;
    std::string method;
    if (r.method == "POST") {
      if (r.Header("content-type")
              .substr(0, r.Header("content-type").find(';')) !=
          "application/json")
        return {415, ""};
      message = json::Object(r.body);
      method = json::Text(message, "method");
      if (json::Text(message, "jsonrpc") != "2.0" || method.empty() ||
          (method.starts_with("notifications/") != !message.contains("id")) ||
          json::Get(message, "id", "0") == "null")
        return Error(400, "invalid_request");
    }
    const auto version = r.Header("mcp-protocol-version");
    std::shared_ptr<McpSession> dispatch;
    {
      std::lock_guard guard(sessions_mutex_);
      auto now = Clock::now();
      if (method == "initialize") {
        if (!sid.empty()) return Error(400, "invalid_request");
        auto params = json::Object(json::Get(message, "params"));
        auto selected = json::Text(params, "protocolVersion");
        if (selected != "2025-03-26" && selected != "2025-06-18")
          selected = "2025-11-25";
        params["protocolVersion"] = Quote(selected);
        message["params"] = Encode(params);
        if (sessions_.size() >= 128) return Error(429, "too_many_sessions");
        sid = crypto::random_token(32);
        dispatch = NewMcpSession(launch_, grant);
        sessions_.emplace(sid, Session{dispatch, grant, selected, now});
      } else {
        if (sid.empty()) return Error(400, "missing_session");
        auto it = sessions_.find(sid);
        if (it == sessions_.end() || it->second.grant != grant)
          return Error(404, "unknown_session");
        if (!version.empty() && version != it->second.version)
          return Error(400, "unsupported_protocol_version");
        if (r.method == "DELETE") {
          sessions_.erase(it);
          return {200, ""};
        }
        it->second.used = now;
        dispatch = it->second.dispatch;
      }
    }
    if (method.starts_with("notifications/")) {
      dispatch->Submit(std::move(message), [](std::string) {});
      return {202, ""};
    }
    auto reply = std::make_shared<std::promise<std::string>>();
    auto result = reply->get_future();
    dispatch->Submit(std::move(message), [reply](std::string body) {
      reply->set_value(std::move(body));
    });
    HttpResponse response{200, result.get()};
    if (method == "initialize") response.headers["Mcp-Session-Id"] = sid;
    return response;
  }
  Launch launch_;
  std::string base_, local_, authority_, prefix_, origin_, resource_,
      resource_metadata_;
  std::mutex connect_mutex_;
  std::shared_ptr<client::Connection> host_;
  std::shared_ptr<std::atomic<bool>> closed_;
  std::mutex sessions_mutex_;
  std::map<std::string, Session> sessions_;
  std::jthread expiry_;
};
}  // namespace

auto RunMcpHttp(const std::filesystem::path& executable, unsigned short port,
                std::string base) -> int {
  auto launch = LaunchFromEnvironment(executable, "tsugumi mcp");
  auto ready = EnsureHost(launch);
  const auto fd = ::open((launch.state / "mcp-http.lock").c_str(),
                         O_RDWR | O_CREAT | O_CLOEXEC | O_NOFOLLOW, 0600);
  if (fd < 0 || ::flock(fd, LOCK_EX | LOCK_NB) != 0)
    throw std::runtime_error(
        "cannot acquire this host's MCP HTTP listener lock");
  Edge edge(launch, ready, std::move(base), port);
  return ServeLoopback(port,
                       [&](const HttpRequest& r) { return edge.Route(r); });
}
}  // namespace tsugumi::cli
