#include "host/binary_caches.hh"

#include <curl/curl.h>
#include <sys/stat.h>

#ifdef __APPLE__
#include <CoreFoundation/CoreFoundation.h>
#else
#include <unicode/ubrk.h>
#include <unicode/uchar.h>
#include <unicode/ustring.h>
#endif

#include <algorithm>
#include <cctype>
#include <map>
#include <set>
#include <stdexcept>

#include "tsugumi/protocol/binary_caches_generated.h"
#include "tsugumi/util/crypto.hh"
#include "tsugumi/util/fs.hh"

namespace tsugumi::host {
namespace {
namespace B = Tsugumi::BinaryCaches;
namespace H = Tsugumi::Host;
constexpr auto kFile = "binary-caches.bin";
constexpr auto kUnreadable = "binary-caches.bin cannot be read";
// A stored entry with the URL parts its checks and the netrc use.
struct Cache {
  B::CacheT stored;
  std::string host, scheme;
};
struct CacheInvalid : std::runtime_error {
  using std::runtime_error::runtime_error;
};
auto Invalid(const char* message) -> void { throw CacheInvalid(message); }
auto NameValid(const std::string& name) -> bool {
#ifdef __APPLE__
  auto string = CFStringCreateWithBytes(
      nullptr, reinterpret_cast<const UInt8*>(name.data()), name.size(),
      kCFStringEncodingUTF8, false);
  if (!string) return false;
  auto whitespace =
      CFCharacterSetGetPredefined(kCFCharacterSetWhitespaceAndNewline);
  bool nonempty = false;
  size_t count = 0;
  for (CFIndex offset = 0; offset < CFStringGetLength(string);) {
    nonempty |= !CFCharacterSetIsCharacterMember(
        whitespace, CFStringGetCharacterAtIndex(string, offset));
    const auto range =
        CFStringGetRangeOfComposedCharactersAtIndex(string, offset);
    offset = range.location + range.length;
    ++count;
  }
  CFRelease(string);
#else
  UErrorCode error = U_ZERO_ERROR;
  int32_t length = 0;
  u_strFromUTF8(nullptr, 0, &length, name.data(), name.size(), &error);
  error = U_ZERO_ERROR;
  std::vector<UChar> text(length + 1);
  u_strFromUTF8(text.data(), text.size(), nullptr, name.data(), name.size(),
                &error);
  if (U_FAILURE(error)) return false;
  bool nonempty = std::any_of(text.begin(), text.begin() + length,
                              [](UChar c) { return !u_isUWhiteSpace(c); });
  auto* iterator = ubrk_open(UBRK_CHARACTER, "", text.data(), length, &error);
  if (U_FAILURE(error)) return false;
  size_t count = 0;
  ubrk_first(iterator);
  while (ubrk_next(iterator) != UBRK_DONE) ++count;
  ubrk_close(iterator);
#endif
  return nonempty && count <= 80;
}
auto Lower(std::string text) -> std::string {
  std::ranges::transform(text, text.begin(),
                         [](unsigned char c) { return std::tolower(c); });
  return text;
}
// Every check of one list; a failure names the rule, never a value.
auto Check(std::vector<B::CacheT> entries) -> std::vector<Cache> {
  std::vector<Cache> caches;
  std::set<std::string> ids, urls;
  std::map<std::string, std::string> credentials;
  if (entries.size() > 32)
    Invalid("At most 32 binary caches may be configured.");
  for (auto& entry : entries) {
    Cache cache{std::move(entry), {}, {}};
    auto& stored = cache.stored;
    stored.id = Lower(std::move(stored.id));
    if (stored.id.size() != 36 || !std::ranges::all_of(stored.id, [](char c) {
          return c == '-' || (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f');
        }))
      Invalid("Each cache needs a UUID as its identity.");
    if (!ids.insert(stored.id).second)
      Invalid("Each cache must have a distinct identity.");
    if (!NameValid(stored.name))
      Invalid("Each cache needs a name of at most 80 characters.");
    auto* url = curl_url();
    bool valid = url && curl_url_set(url, CURLUPART_URL, stored.url.c_str(),
                                     0) == CURLUE_OK;
    auto part = [&](CURLUPart which) {
      char* value = nullptr;
      if (url) curl_url_get(url, which, &value, 0);
      std::string result = value ? value : "";
      curl_free(value);
      return result;
    };
    cache.host = part(CURLUPART_HOST);
    cache.scheme = part(CURLUPART_SCHEME);
    valid =
        valid && !cache.host.empty() &&
        (cache.scheme == "https" || cache.scheme == "http") &&
        part(CURLUPART_USER).empty() && part(CURLUPART_PASSWORD).empty() &&
        stored.url.find_first_of("?#") == std::string::npos &&
        std::ranges::all_of(
            stored.url, [](unsigned char c) { return c > 32 && c != 127; }) &&
        urls.insert(stored.url).second;
    curl_url_cleanup(url);
    if (!valid)
      Invalid(
          "Use distinct HTTP(S) cache endpoints without credentials, query "
          "strings or whitespace.");
    const auto& key = stored.public_key;
    const auto colon = key.find(':');
    std::string decoded;
    if (colon == 0 || colon == key.npos ||
        !std::all_of(key.begin(), key.begin() + colon,
                     [](unsigned char c) {
                       return c < 128 && (std::isalnum(c) ||
                                          std::string_view("._+-").find(c) !=
                                              std::string_view::npos);
                     }) ||
        !crypto::base64_decode(key.substr(colon + 1), decoded) ||
        decoded.size() != 32)
      Invalid(
          "Each cache needs its complete Nix signing public key "
          "(name:base64).");
    if (stored.username.empty() != stored.password.empty())
      Invalid(
          "Provide both an authentication username and password, or leave "
          "both empty.");
    if (!stored.password.empty()) {
      auto printable = [](const std::string& text) {
        return std::ranges::all_of(text, [](unsigned char c) {
          return c > 32 && c < 127 && c != 34 && c != 92 && c != 35;
        });
      };
      if (cache.scheme != "https" || !printable(stored.username) ||
          !printable(stored.password) || !printable(cache.host))
        Invalid(
            "Cache credentials require HTTPS and printable values without "
            "whitespace, quotes or backslashes.");
      const auto secret = stored.username + '\n' + stored.password;
      if (credentials.contains(cache.host) &&
          credentials.at(cache.host) != secret)
        Invalid(
            "Caches on the same host must use the same authentication "
            "credentials.");
      credentials[cache.host] = secret;
    }
    caches.push_back(std::move(cache));
  }
  return caches;
}
// The stored list, checked; no file is an empty list.
auto Read(const std::filesystem::path& support) -> std::vector<Cache> {
  const auto bytes = fs::read_file(support / kFile);
  if (!bytes) return {};
  flatbuffers::Verifier verifier(
      reinterpret_cast<const uint8_t*>(bytes->data()), bytes->size());
  if (!B::VerifyCachesBuffer(verifier)) throw std::runtime_error(kUnreadable);
  B::CachesT file;
  B::GetCaches(bytes->data())->UnPackTo(&file);
  std::vector<B::CacheT> entries;
  for (auto& entry : file.caches) entries.push_back(std::move(*entry));
  return Check(std::move(entries));
}
auto Presented(const std::vector<Cache>& caches) -> H::BinaryCachesT {
  H::BinaryCachesT out;
  for (const auto& cache : caches) {
    auto entry = std::make_unique<H::BinaryCacheT>();
    entry->id = cache.stored.id;
    entry->name = cache.stored.name;
    entry->url = cache.stored.url;
    entry->public_key = cache.stored.public_key;
    entry->username = cache.stored.username;
    entry->has_password = !cache.stored.password.empty();
    out.caches.push_back(std::move(entry));
  }
  return out;
}
}  // namespace
auto LoadBinaryCaches(const std::filesystem::path& support)
    -> H::BinaryCachesT {
  return Presented(Read(support));
}
auto LoadBinaryCachePulls(const std::filesystem::path& support)
    -> std::vector<BinaryCachePull> {
  std::vector<BinaryCachePull> out;
  for (auto& cache : Read(support))
    out.push_back({std::move(cache.stored.url),
                   std::move(cache.stored.public_key), std::move(cache.host),
                   std::move(cache.stored.username),
                   std::move(cache.stored.password)});
  return out;
}
auto SaveBinaryCaches(const std::filesystem::path& support,
                      const H::BinaryCachesPutRequestT& request)
    -> H::BinaryCachesT {
  // Passwords the screens do not resend stay as stored, by entry identity. A
  // file that cannot be read keeps none: they must be entered again.
  std::map<std::string, std::string> passwords;
  try {
    for (auto& cache : Read(support))
      passwords[cache.stored.id] = std::move(cache.stored.password);
  } catch (const std::exception&) {
  }
  std::vector<B::CacheT> entries;
  for (const auto& edit : request.caches) {
    B::CacheT entry;
    entry.id = Lower(edit->id);
    entry.name = edit->name;
    entry.url = edit->url;
    entry.public_key = edit->public_key;
    entry.username = edit->username;
    entry.password = edit->password;
    if (!entry.username.empty() && entry.password.empty())
      if (auto kept = passwords.find(entry.id); kept != passwords.end())
        entry.password = kept->second;
    entries.push_back(std::move(entry));
  }
  auto caches = Check(std::move(entries));
  B::CachesT file;
  for (const auto& cache : caches)
    file.caches.push_back(std::make_unique<B::CacheT>(cache.stored));
  flatbuffers::FlatBufferBuilder builder;
  B::FinishCachesBuffer(builder, B::Caches::Pack(builder, &file));
  std::filesystem::create_directories(support);
  ::chmod(support.c_str(), 0700);
  fs::write_atomic(support / kFile,
                   {reinterpret_cast<const char*>(builder.GetBufferPointer()),
                    builder.GetSize()},
                   0600);
  return Presented(caches);
}
auto PrepareBinaryCaches(const std::filesystem::path& support)
    -> BinaryCacheSnapshot {
  BinaryCacheSnapshot result;
  std::vector<Cache> caches;
  try {
    caches = Read(support);
  } catch (const std::exception& error) {
    // Parsing/validation diagnostics never include the submitted credentials.
    result.problem =
        std::string("The binary cache settings were not applied: ") +
        (dynamic_cast<const CacheInvalid*>(&error) ? error.what()
                                                   : kUnreadable) +
        std::string(
            " Only the default caches are used until they are saved "
            "again in Settings.");
    return result;
  }
  if (caches.empty()) return result;
  result.configuration = "extra-substituters =";
  for (const auto& cache : caches)
    result.configuration += ' ' + cache.stored.url;
  result.configuration += "\nextra-trusted-public-keys =";
  for (const auto& cache : caches)
    result.configuration += ' ' + cache.stored.public_key;
  result.configuration += "\nnetrc-file = /run/tsugumi/binary-caches/netrc\n";
  std::set<std::string> hosts;
  for (const auto& cache : caches)
    if (!cache.stored.password.empty() && hosts.insert(cache.host).second)
      result.netrc += "machine " + cache.host + " login " +
                      cache.stored.username + " password " +
                      cache.stored.password + '\n';
  return result;
}
}  // namespace tsugumi::host
