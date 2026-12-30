#include <thread>
#include "host/settings.hh"

#include <curl/curl.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <cctype>
#include <charconv>
#include <map>
#include <mutex>
#include <string>
#include <vector>

#include "agent/shared_catalog.hh"
#include "agent/wire.hh"
#include "host/descriptor.hh"
#include "host/mcp_oauth.hh"
#include "host/skills.hh"
#include "host/structured_value.hh"
#include "tsugumi/util/c_handle.hh"
#include "tsugumi/util/crypto.hh"
#include "tsugumi/util/devices.hh"
#include "tsugumi/util/flat_file.hh"
#include "tsugumi/util/sqlite.hh"
#include "tsugumi/util/text.hh"
#include "tsugumi/util/time.hh"

namespace tsugumi::host {
namespace H = Tsugumi::Host;
namespace S = Tsugumi::Service;
namespace j = ::tsugumi::json;
namespace {
class SqlSecrets final : public SecretStore {
 public:
  explicit SqlSecrets(sql::Db& db) : db_(db) {}
  auto Get(const std::string& key) -> std::string override {
    auto q = db_.prepare("SELECT value FROM secrets WHERE id=?");
    q.bind(1, key);
    return q.step() ? q.text(0) : "";
  }
  auto Put(const std::string& key, const std::string& value) -> void override {
    auto q = db_.prepare("INSERT OR REPLACE INTO secrets VALUES(?,?)");
    q.bind(1, key).bind(2, value).run();
  }
  auto Erase(const std::string& key) -> void override {
    auto q = db_.prepare("DELETE FROM secrets WHERE id=?");
    q.bind(1, key).run();
  }
  auto Keys(const std::string& prefix) -> std::vector<std::string> override {
    auto q = db_.prepare(
        "SELECT id FROM secrets WHERE substr(id,1,length(?1))=?1 ORDER BY id");
    q.bind(1, prefix);
    std::vector<std::string> keys;
    while (q.step()) keys.push_back(q.text(0));
    return keys;
  }

 private:
  sql::Db& db_;
};
using SettingValues = std::map<std::string, H::StructuredValueT>;
auto Setting(H::ValueKind kind, std::string text = {}) -> H::StructuredValueT {
  H::StructuredValueT value;
  value.kind = kind;
  value.text = std::move(text);
  return value;
}
// A scalar has no children, and only object members carry keys. Enforce
// these invariants before applying the size limit to the visible value.
auto HasSettingShape(const H::StructuredValueT& value, bool member = false)
    -> bool {
  using enum H::ValueKind;
  if ((!member && !value.key.empty()) ||
      (value.kind != String && value.kind != Number && !value.text.empty()))
    return false;
  if (value.kind != Array && value.kind != Object)
    return value.children.empty();
  return std::ranges::all_of(value.children, [&](const auto& child) {
    return child && HasSettingShape(*child, value.kind == Object);
  });
}
// A text setting of Values(): Defaults() holds every key, and updates keep
// each key's kind.
auto TextSetting(const SettingValues& values, const std::string& key)
    -> std::string {
  const auto& value = values.at(key);
  if (value.kind != H::ValueKind::String)
    throw std::runtime_error("Expected a text setting");
  return value.text;
}
auto UIntSetting(const H::StructuredValueT& value, uint64_t fallback = 0)
    -> uint64_t {
  if (value.kind != H::ValueKind::Number) return fallback;
  uint64_t result;
  const auto end = value.text.data() + value.text.size();
  const auto [ptr, error] = std::from_chars(value.text.data(), end, result);
  return error == std::errc{} && ptr == end ? result : fallback;
}
auto Defaults() -> const SettingValues& {
  static const SettingValues defaults{
      {"agent.animateWork", Setting(H::ValueKind::BooleanTrue)},
      {"agent.skillFolders", Setting(H::ValueKind::Array)},
      {"agent.trustedFolders", Setting(H::ValueKind::Array)},
      {"vm.cpus", Setting(H::ValueKind::Number, "0")},
      {"vm.memoryGiB", Setting(H::ValueKind::Number, "0")},
      {"vm.storeGiB", Setting(H::ValueKind::Number, "0")},
      {"app.language", Setting(H::ValueKind::String, "ja")}};
  return defaults;
}
constexpr std::string_view kCardSecret = "card-secret/";
constexpr char kCachePushTarget[] = "cache.pushTarget";
constexpr char kCachePushUser[] = "cache-push/user";
constexpr char kCachePushSecret[] = "cache-push/secret";

auto ValidateCachePushTarget(const H::CachePushTargetT& target) -> void {
  using Kind = H::CachePushKind;
  const auto& endpoint = target.endpoint;
  const auto& name = target.cache_name;
  if (target.kind == Kind::Own) {
    if (endpoint.empty() && name.empty()) return;
    throw std::runtime_error("The built-in cache needs no endpoint or name");
  }
  if (target.kind == Kind::Attic || target.kind == Kind::Cachix) {
    if (name.empty() || name.size() > 128 || name.front() == '-' ||
        !std::ranges::all_of(name, [](unsigned char c) {
          return c < 128 && (std::isalnum(c) || c == '-' || c == '_');
        }))
      throw std::runtime_error("Invalid cache name");
  } else if (target.kind != Kind::NixCopy || !name.empty()) {
    throw std::runtime_error("Invalid cache push target");
  }
  if (target.kind == Kind::Cachix) {
    if (endpoint.empty()) return;
    throw std::runtime_error("Cachix needs only the cache name");
  }
  if (endpoint.size() > 2048 || endpoint.find_first_of("?#") != endpoint.npos ||
      !std::ranges::all_of(endpoint, [](unsigned char c) {
        return c > 32 && c < 127 && c != '\\' && c != '"';
      }))
    throw std::runtime_error("Invalid cache endpoint");

  const auto url = std::unique_ptr<CURLU, decltype(&curl_url_cleanup)>(
      curl_url(), curl_url_cleanup);
  if (!url || endpoint.find("://") == endpoint.npos ||
      curl_url_set(url.get(), CURLUPART_URL, endpoint.c_str(),
                   CURLU_NON_SUPPORT_SCHEME | CURLU_DISALLOW_USER))
    throw std::runtime_error("Invalid cache endpoint");
  if (endpoint.starts_with("https://")) return;
  if (target.kind == Kind::NixCopy &&
      (endpoint.starts_with("http://") || endpoint.starts_with("s3://") ||
       endpoint.starts_with("file:///")))
    return;
  throw std::runtime_error("Unsupported cache endpoint scheme");
}

auto ValidateCachePushCredentials(const H::CachePushTargetT& target,
                                  const std::string& user,
                                  const std::string& secret) -> void {
  if (user.empty() && secret.empty()) return;
  using Kind = H::CachePushKind;
  const auto printable = [](const auto& value) {
    return value.size() <= 4096 &&
           std::ranges::all_of(value, [](unsigned char c) {
             return c > 32 && c < 127 && c != '"' && c != '\\' && c != '#';
           });
  };
  if (secret.empty() || !printable(user) || !printable(secret))
    throw std::runtime_error("Invalid cache credentials");
  if ((target.kind == Kind::Attic || target.kind == Kind::Cachix) &&
      user.empty())
    return;
  if (target.kind == Kind::NixCopy && !user.empty() &&
      (target.endpoint.starts_with("https://") ||
       target.endpoint.starts_with("s3://")))
    return;
  throw std::runtime_error("Credentials do not match the cache push target");
}
// One project's Card secrets: card-secret/<project id>/<name>. A project id
// is a short identifier, so it never contains '/'.
auto CardSecretPrefix(const std::string& project) -> std::string {
  if (!crypto::is_short_id(project))
    throw std::runtime_error("Invalid project id");
  return std::string(kCardSecret) + project + "/";
}
// The same rule as a Card's `secrets` entries: [a-z][a-z0-9_]{0,63}.
auto ValidBindingName(std::string_view name) -> bool {
  return !name.empty() && name.size() <= 64 && name[0] >= 'a' &&
         name[0] <= 'z' && std::ranges::all_of(name, [](char c) {
           return (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_';
         });
}
auto ValidHostPathScope(std::string_view scope) -> bool {
  while (!scope.empty()) {
    if (!scope.starts_with("externals/")) return false;
    scope.remove_prefix(std::string_view("externals/").size());
    const auto end = scope.find('/');
    if (end == std::string_view::npos ||
        !ValidBindingName(scope.substr(0, end)))
      return false;
    scope.remove_prefix(end + 1);
  }
  return true;
}
auto IsSetting(const SettingValues& defaults, const std::string& key) -> bool {
  return defaults.contains(key);
}
}  // namespace
struct Settings::State {
  std::filesystem::path directory;
  sql::Db& db;
  std::recursive_mutex& mutex;
  std::unique_ptr<SecretStore> secrets;
  std::function<void(std::string)> publish;
  State(const std::filesystem::path& dir, StateGate& gate, sql::Db& database,
        std::unique_ptr<SecretStore> store,
        std::function<void(std::string)> event_sink)
      : directory(dir),
        db(database),
        mutex(gate.mutex),
        secrets(std::move(store)),
        publish(std::move(event_sink)) {
    if (!secrets) secrets = std::make_unique<SqlSecrets>(db);
  }
  auto Revision() -> std::string {
    auto query = db.prepare(
        "SELECT store || ':' || printf('%019lld',revision) FROM "
        "settings_revision");
    query.step();
    return query.text(0);
  }
  auto CachePushTarget() -> H::CachePushTargetT {
    H::CachePushTargetT target;
    auto query = db.prepare(
        "SELECT value FROM setting_values WHERE scope='' AND key=?");
    query.bind(1, kCachePushTarget);
    if (query.step()) {
      target = flat::decode<H::CachePushTarget>(query.blob(0)).value();
    }
    target.has_credentials = !secrets->Get(kCachePushSecret).empty();
    return target;
  }
  auto SetCachePushTarget(const H::CachePushTargetPutRequest& input)
      -> H::CachePushTargetT {
    H::CachePushTargetT target;
    target.kind = input.kind();
    target.endpoint = flatbuffers::GetString(input.endpoint());
    target.cache_name = flatbuffers::GetString(input.cache_name());
    ValidateCachePushTarget(target);
    auto user = flatbuffers::GetString(input.credential_user());
    auto secret = flatbuffers::GetString(input.credential_secret());
    ValidateCachePushCredentials(target, user, secret);
    if (input.clear_credentials() && !secret.empty())
      throw std::runtime_error("Choose whether to replace or clear credentials");
    const auto previous = CachePushTarget();
    const bool same = previous.kind == target.kind &&
                      previous.endpoint == target.endpoint &&
                      previous.cache_name == target.cache_name;
    sql::Transaction transaction(db);
    if (!secret.empty()) {
      if (user.empty())
        secrets->Erase(kCachePushUser);
      else
        secrets->Put(kCachePushUser, user);
      secrets->Put(kCachePushSecret, secret);
    } else if (!same || input.clear_credentials()) {
      secrets->Erase(kCachePushUser);
      secrets->Erase(kCachePushSecret);
    }
    db.prepare("INSERT OR REPLACE INTO setting_values VALUES('',?,?)")
        .bind(1, kCachePushTarget)
        .bind_blob(2, flat::encode<H::CachePushTarget>(target))
        .run();
    transaction.commit();
    target.has_credentials =
        !secret.empty() || (same && !input.clear_credentials() &&
                            previous.has_credentials);
    return target;
  }
  auto Values(const std::string& surface = {}) -> SettingValues {
    auto values = Defaults();
    auto query = db.prepare(
        "SELECT key,value FROM setting_values WHERE scope IN ('',?)");
    query.bind(1, surface);
    const auto& defaults = Defaults();
    while (query.step())
      if (IsSetting(defaults, query.text(0)))
        values[query.text(0)] =
            flat::decode<H::StructuredValue>(query.blob(1)).value();
    return values;
  }
  auto Get(const std::string& surface) -> H::SettingsT {
    auto values = Values(surface);
    auto& roots = values.at("agent.trustedFolders");
    roots.children.clear();
    for (const auto& path : host::TrustedFolders(db))
      roots.children.push_back(std::make_unique<H::StructuredValueT>(
          Setting(H::ValueKind::String, path)));
    H::SettingsT out;
    out.revision = Revision();
    for (const auto& [k, v] : values) {
      auto item = std::make_unique<H::SettingT>();
      item->key = k;
      const auto bytes = flat::encode<H::StructuredValue>(v);
      item->value.assign(bytes.begin(), bytes.end());
      out.values.push_back(std::move(item));
    }
    return out;
  }
  template <typename Event>
  auto Publish(const std::string& profile) -> void {
    if (!publish) return;
    Event event;
    event.profile = profile;
    publish(agent::wire::HostEvent(std::move(event)));
  }
  auto CardSecretList(const std::string& project) -> H::CardSecretListT {
    const auto prefix = CardSecretPrefix(project);
    H::CardSecretListT out;
    for (const auto& key : secrets->Keys(prefix))
      out.names.push_back(key.substr(prefix.size()));
    return out;
  }
};
Settings::Settings(const std::filesystem::path& d, StateGate& gate, sql::Db& db,
                   std::unique_ptr<SecretStore> store,
                   std::function<void(std::string)> publish)
    : state_(std::make_unique<State>(d, gate, db, std::move(store),
                                     std::move(publish))) {}
Settings::~Settings() = default;
auto Settings::Handles(H::RequestPayload type) -> bool {
  if (HandlesMcpOAuth(type)) return true;
  switch (type) {
    case H::RequestPayload::SettingsGetRequest:
    case H::RequestPayload::SettingsUpdateRequest:
    case H::RequestPayload::CachePushTargetGetRequest:
    case H::RequestPayload::CachePushTargetPutRequest:
    case H::RequestPayload::HostPathListRequest:
    case H::RequestPayload::HostPathSetRequest:
    case H::RequestPayload::HostDeviceListRequest:
    case H::RequestPayload::HostDeviceSetRequest:
    case H::RequestPayload::CardSecretListRequest:
    case H::RequestPayload::CardSecretSetRequest:
      return true;
    default:
      return false;
  }
}
auto Settings::Handle(const H::Request& request, uint64_t id) -> std::string {
  auto& s = *state_;
  std::unique_lock lock(s.mutex);
  try {
    if (HandlesMcpOAuth(request.value_type())) return McpOAuth(s.db, request, id);
    switch (request.value_type()) {
      case H::RequestPayload::SettingsGetRequest:
        return agent::wire::HostReply(
            id, s.Get(request.value_as_SettingsGetRequest()->profile()->str()));
      case H::RequestPayload::CachePushTargetGetRequest:
        return agent::wire::HostReply(id, s.CachePushTarget());
      case H::RequestPayload::CachePushTargetPutRequest:
        return agent::wire::HostReply(
            id,
            s.SetCachePushTarget(*request.value_as_CachePushTargetPutRequest()));
      case H::RequestPayload::SettingsUpdateRequest: {
        const auto& p = *request.value_as_SettingsUpdateRequest();
        sql::Transaction tx(s.db);
        const auto surface = p.profile()->str();
        if (surface.empty()) throw std::runtime_error("Missing settings surface");
        if (s.Revision() != p.revision()->string_view()) {
          S::FailureT f;
          f.code = S::FailureCode::conflict;
          f.message = "Settings changed; read the latest revision";
          return agent::wire::HostReply(id, std::move(f));
        }
        const auto& defaults = Defaults();
        if (p.changes())
          for (const auto* item : *p.changes()) {
            const auto key = item->key()->str();
            const auto* bytes = item->value();
            auto decoded = flat::decode<H::StructuredValue>(
                {reinterpret_cast<const char*>(bytes->data()), bytes->size()});
            if (!decoded || !HasSettingShape(*decoded))
              throw std::runtime_error("Invalid setting");
            auto& value = *decoded;
            // The existing limit counts bytes in the setting's text form. It
            // also applies to settings with an open-ended value.
            const auto encoded = StructuredText(value);
            if (encoded.size() > 65536 || !text::valid_utf8(encoded) ||
                !(key.starts_with("agent.") || key.starts_with("vm.") ||
                  key == "app.language"))
              throw std::runtime_error("Invalid setting");
            const auto entries = [&]() -> auto& {
              if (value.kind != H::ValueKind::Array)
                throw std::runtime_error("Expected an array");
              return value.children;
            };
            if (!IsSetting(defaults, key))
              throw std::runtime_error("Unknown setting");
            if (key == "app.language" &&
                (value.kind != H::ValueKind::String ||
                 (value.text != "ja" && value.text != "en")))
              throw std::runtime_error("Unknown language");
            if (key == "agent.trustedFolders") {
              std::vector<std::string> folders;
              for (const auto& entry : entries())
                folders.push_back(
                    entry->kind == H::ValueKind::String ? entry->text : "");
              host::SetTrustedFolders(s.db, folders);
              continue;
            }
            if (key.starts_with("vm.")) {
              const auto limits = VMResourceLimits();
              const auto [low, high] =
                  key == "vm.cpus"        ? std::pair{1u, limits.cpus}
                  : key == "vm.memoryGiB" ? std::pair{2u, limits.memory_gib}
                                          : std::pair{16u, limits.store_gib};
              const auto n = UIntSetting(value, UINT64_MAX);
              if (n != 0 && (n < low || n > high))
                throw std::runtime_error("VM size out of range");
              value.text = std::to_string(n);
            }
            if (key == "agent.skillFolders")
              for (const auto& folder : entries()) {
                if (folder->kind != H::ValueKind::Object)
                  throw std::runtime_error("Invalid skill folder");
                const auto member =
                    [&](std::string_view name) -> const H::StructuredValueT* {
                  const auto found = std::ranges::find(
                      folder->children, name,
                      [](const auto& child) -> std::string_view {
                        return child->key;
                      });
                  return found == folder->children.end() ? nullptr
                                                         : found->get();
                };
                const auto* path = member("path");
                const auto* enabled = member("enabled");
                if (!path || path->kind != H::ValueKind::String ||
                    path->text.empty() || !enabled ||
                    (enabled->kind != H::ValueKind::BooleanTrue &&
                     enabled->kind != H::ValueKind::BooleanFalse))
                  throw std::runtime_error("Invalid skill folder");
              }
            if (key == "agent.animateWork" &&
                value.kind != H::ValueKind::BooleanTrue &&
                value.kind != H::ValueKind::BooleanFalse)
              throw std::runtime_error("Expected a boolean setting");
            if (key.find("secret") != key.npos ||
                key.find("token") != key.npos ||
                key.find("credential") != key.npos ||
                key.find("key") != key.npos)
              throw std::runtime_error("Secrets are not settings");
            auto write = s.db.prepare(
                "INSERT OR REPLACE INTO setting_values VALUES(?,?,?)");
            write.bind(1, key == "agent.skillFolders" ? surface : "")
                .bind(2, key)
                .bind_blob(3, flat::encode<H::StructuredValue>(value))
                .run();
          }
        s.db.exec("UPDATE settings_revision SET revision=revision+1");
        tx.commit();
        return agent::wire::HostReply(id, s.Get(surface));
      }
      case H::RequestPayload::HostPathListRequest:
        return agent::wire::HostReply(
            id,
            HostPaths(
                request.value_as_HostPathListRequest()->project_id()->str()));
      case H::RequestPayload::HostPathSetRequest: {
        const auto& p = *request.value_as_HostPathSetRequest();
        const auto project = p.project_id()->str();
        const auto scope = flatbuffers::GetString(p.scope());
        const auto name = p.name()->str();
        if (!crypto::is_short_id(project))
          throw std::runtime_error("Invalid project id");
        if (!ValidHostPathScope(scope) || !ValidBindingName(name))
          throw std::runtime_error("Invalid host path scope or name");
        if (p.remove()) {
          s.db.prepare(
                  "DELETE FROM host_path_bindings "
                  "WHERE project=? AND scope=? AND name=?")
              .bind(1, project)
              .bind(2, scope)
              .bind(3, name)
              .run();
        } else {
          const auto input = flatbuffers::GetString(p.path());
          if (input.contains('\0') ||
              !std::filesystem::path(input).is_absolute())
            throw std::runtime_error("Choose an absolute folder on this host");
          std::error_code ec;
          const auto path = std::filesystem::canonical(input, ec);
          if (ec || !std::filesystem::is_directory(path, ec))
            throw std::runtime_error("The selected host folder is unavailable");
          s.db.prepare(
                  "INSERT INTO host_path_bindings VALUES(?,?,?,?) "
                  "ON CONFLICT(project,scope,name) DO UPDATE SET "
                  "path=excluded.path")
              .bind(1, project)
              .bind(2, scope)
              .bind(3, name)
              .bind(4, path.string())
              .run();
        }
        return agent::wire::HostReply(id, HostPaths(project));
      }
      case H::RequestPayload::HostDeviceListRequest:
        lock.unlock();
        return agent::wire::HostReply(
            id, HostDevices(
                    request.value_as_HostDeviceListRequest()->project_id()->str(),
                    true));
      case H::RequestPayload::HostDeviceSetRequest: {
        const auto& p = *request.value_as_HostDeviceSetRequest();
        const auto project = p.project_id()->str();
        const auto scope = flatbuffers::GetString(p.scope());
        const auto name = p.name()->str();
        if (!crypto::is_short_id(project))
          throw std::runtime_error("Invalid project id");
        if (!ValidHostPathScope(scope) || !ValidBindingName(name))
          throw std::runtime_error("Invalid device scope or name");
        if (p.remove()) {
          s.db.prepare(
                  "DELETE FROM host_device_bindings "
                  "WHERE project=? AND scope=? AND name=?")
              .bind(1, project)
              .bind(2, scope)
              .bind(3, name)
              .run();
        } else {
          const bool usb = p.kind() == Tsugumi::Document::DeviceKind::usb;
          auto device = flatbuffers::GetString(p.device());
          if (usb) {
            const auto selector = devices::parse_usb_selector(device);
            if (!selector)
              throw std::runtime_error(
                  "A USB device is vvvv:pppp or vvvv:pppp:serial");
            device = selector->text();
          } else {
            struct stat info{};
            if (device.contains('\0') ||
                !std::filesystem::path(device).is_absolute())
              throw std::runtime_error("A serial device is an absolute path");
            if (::stat(device.c_str(), &info) != 0 || !S_ISCHR(info.st_mode))
              throw std::runtime_error(device +
                                       " is not a character device on this host");
          }
          s.db.prepare(
                  "INSERT INTO host_device_bindings VALUES(?,?,?,?,?) "
                  "ON CONFLICT(project,scope,name) DO UPDATE SET "
                  "kind=excluded.kind, device=excluded.device")
              .bind(1, project)
              .bind(2, scope)
              .bind(3, name)
              .bind(4, std::string(usb ? "usb" : "serial"))
              .bind(5, device)
              .run();
        }
        lock.unlock();
        return agent::wire::HostReply(id, HostDevices(project, true));
      }
      case H::RequestPayload::CardSecretSetRequest: {
        const auto& p = *request.value_as_CardSecretSetRequest();
        const auto project = p.project_id()->str(), name = p.name()->str();
        const auto prefix = CardSecretPrefix(project);
        if (!ValidBindingName(name))
          throw std::runtime_error("Invalid Card secret name");
        if (p.remove()) {
          s.secrets->Erase(prefix + name);
        } else {
          const auto value = flatbuffers::GetString(p.value());
          if (value.empty() || value.size() > 65536 ||
              value.find('\0') != value.npos)
            throw std::runtime_error("Invalid Card secret value");
          s.secrets->Put(prefix + name, value);
        }
        return agent::wire::HostReply(id, s.CardSecretList(project));
      }
      case H::RequestPayload::CardSecretListRequest:
        return agent::wire::HostReply(
            id,
            s.CardSecretList(
                request.value_as_CardSecretListRequest()->project_id()->str()));
      default:
        throw std::runtime_error("Unknown settings request");
    }
  } catch (...) {
    S::FailureT f;
    f.code = S::FailureCode::invalid_request;
    f.message = "Host settings operation failed";
    return agent::wire::HostReply(id, std::move(f));
  }
}
auto Settings::RedactionStrings() -> std::vector<std::string> {
  auto& s = *state_;
  std::lock_guard lock(s.mutex);
  std::vector<std::string> secrets;
  // Do not echo legacy secrets if they remain on disk. Card and cache
  // values are broker-only, with no colon in the storage key.
  for (const auto& key : s.secrets->Keys("")) {
    if (!key.contains(':')) continue;
    auto secret = s.secrets->Get(key);
    if (secret.empty()) continue;
    const auto encoded = j::Quote(secret);
    auto escaped = encoded.substr(1, encoded.size() - 2);
    const bool differs = escaped != secret;
    secrets.push_back(std::move(secret));
    if (differs) secrets.push_back(std::move(escaped));
  }
  return secrets;
}
auto Settings::Redact(std::string text, const std::vector<std::string>& secrets)
    -> std::string {
  constexpr std::string_view replacement = "[redacted]";
  for (const auto& value : secrets) {
    if (value.empty()) continue;
    for (size_t i = 0; (i = text.find(value, i)) != text.npos;) {
      text.replace(i, value.size(), replacement);
      i += replacement.size();
    }
  }
  return text;
}
auto Settings::HostPaths(const std::string& project) -> H::HostPathBindingsT {
  if (!crypto::is_short_id(project))
    throw std::runtime_error("Invalid project id");
  auto& s = *state_;
  std::lock_guard lock(s.mutex);
  H::HostPathBindingsT out;
  auto rows = s.db.prepare(
      "SELECT scope,name,path FROM host_path_bindings WHERE project=? "
      "ORDER BY scope,name");
  rows.bind(1, project);
  while (rows.step()) {
    auto binding = std::make_unique<H::HostPathBindingT>();
    binding->scope = rows.text(0);
    binding->name = rows.text(1);
    binding->path = rows.text(2);
    out.bindings.push_back(std::move(binding));
  }
  return out;
}

auto Settings::HostDevices(const std::string& project, bool available)
    -> H::HostDevicesT {
  if (!crypto::is_short_id(project))
    throw std::runtime_error("Invalid project id");
  using Kind = Tsugumi::Document::DeviceKind;
  H::HostDevicesT out;
  {
    auto& s = *state_;
    std::lock_guard lock(s.mutex);
    auto rows = s.db.prepare(
        "SELECT scope,name,kind,device FROM host_device_bindings "
        "WHERE project=? ORDER BY scope,name");
    rows.bind(1, project);
    while (rows.step()) {
      auto binding = std::make_unique<H::HostDeviceBindingT>();
      binding->scope = rows.text(0);
      binding->name = rows.text(1);
      binding->kind = rows.text(2) == "usb" ? Kind::usb : Kind::serial;
      binding->device = rows.text(3);
      out.bindings.push_back(std::move(binding));
    }
  }
  if (!available) return out;
  for (auto& port : devices::serial_ports()) {
    auto device = std::make_unique<H::HostDeviceT>();
    device->kind = Kind::serial;
    device->device = std::move(port.path);
    device->label = std::move(port.label);
    out.available.push_back(std::move(device));
  }
#ifdef __linux__
  for (const auto& usb : devices::usb_devices()) {
    auto device = std::make_unique<H::HostDeviceT>();
    device->kind = Kind::usb;
    device->device = usb.selector().text();
    device->label = usb.label();
    out.available.push_back(std::move(device));
  }
#endif
  return out;
}

auto Settings::CardSecretValues(const std::string& project,
                                const std::vector<std::string>& names)
    -> std::vector<std::pair<std::string, std::string>> {
  auto& s = *state_;
  std::lock_guard lock(s.mutex);
  const auto prefix = CardSecretPrefix(project);
  std::vector<std::pair<std::string, std::string>> out;
  for (const auto& name : names) {
    if (!ValidBindingName(name)) continue;
    auto value = s.secrets->Get(prefix + name);
    if (!value.empty()) out.emplace_back(name, std::move(value));
  }
  return out;
}
auto Settings::CachePushSettings()
    -> Tsugumi::RemoteWorker::CachePushSettingsT {
  auto& s = *state_;
  std::lock_guard lock(s.mutex);
  const auto stored = s.CachePushTarget();
  using Kind = Tsugumi::RemoteWorker::CacheTargetKind;
  Tsugumi::RemoteWorker::CachePushSettingsT result;
  switch (stored.kind) {
    case H::CachePushKind::Own:
      result.kind = Kind::Own;
      break;
    case H::CachePushKind::Attic:
      result.kind = Kind::Attic;
      break;
    case H::CachePushKind::Cachix:
      result.kind = Kind::Cachix;
      break;
    case H::CachePushKind::NixCopy:
      result.kind = Kind::NixCopy;
      break;
  }
  result.endpoint = stored.endpoint;
  result.cache_name = stored.cache_name;
  if (stored.has_credentials) {
    result.user = s.secrets->Get(kCachePushUser);
    result.secret = s.secrets->Get(kCachePushSecret);
  }
  return result;
}
namespace {
auto MemoryGiB() -> uint32_t {
  const auto pages = ::sysconf(_SC_PHYS_PAGES);
  const auto page = ::sysconf(_SC_PAGESIZE);
  return pages > 0 && page > 0
             ? static_cast<uint32_t>((uint64_t(pages) * uint64_t(page)) >> 30)
             : 8;
}
auto Cores() -> uint32_t {
  return std::max(1u, std::thread::hardware_concurrency());
}
}  // namespace
auto VMDefaultResources() -> H::VMResourcesT {
  H::VMResourcesT out;
  out.cpus = std::clamp(Cores() > 2 ? Cores() - 2 : 0u, 2u, 8u);
  out.memory_gib = std::clamp(MemoryGiB() / 2, 4u, 16u);
  out.store_gib = 64;
  return out;
}
auto VMResourceLimits() -> H::VMResourcesT {
  H::VMResourcesT out;
  out.cpus = Cores();
  out.memory_gib = std::max(2u, MemoryGiB() > 2 ? MemoryGiB() - 2 : 0u);
  out.store_gib = 2048;
  return out;
}
auto Settings::VMResources() -> H::VMResourcesT {
  std::lock_guard lock(state_->mutex);
  const auto values = state_->Values();
  auto out = VMDefaultResources();
  const auto pick = [&](const char* key, uint32_t& field) {
    if (const auto n = UIntSetting(values.at(key)))
      field = static_cast<uint32_t>(n);
  };
  pick("vm.cpus", out.cpus);
  pick("vm.memoryGiB", out.memory_gib);
  pick("vm.storeGiB", out.store_gib);
  return out;
}
auto Settings::Language() -> std::string {
  std::lock_guard lock(state_->mutex);
  return TextSetting(state_->Values(), "app.language");
}

}  // namespace tsugumi::host
