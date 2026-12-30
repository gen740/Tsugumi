#include "agent/scrub.hh"

#include <functional>

#include "host/settings.hh"
#include "tsugumi/util/json_object.hh"

namespace tsugumi::agent {
auto ScrubSecrets(std::string raw, const std::vector<std::string>& secrets)
    -> std::string {
  if (secrets.empty()) return raw;
  auto plain = [&](std::string text) {
    return host::Settings::Redact(std::move(text), secrets);
  };
  // Replacing bytes in a serialized envelope corrupts it when a deliberately
  // short test key coincides with a field name.
  std::function<std::string(std::string_view)> scrub =
      [&](std::string_view value) -> std::string {
    if (value.starts_with('{')) {
      auto fields = json::Object(value);
      for (auto& [key, data] : fields)
        if (key != "kind" && key != "role" && key != "type")
          data = scrub(data);
      return json::Encode(fields);
    }
    if (value.starts_with('[')) {
      auto rows = json::Array(value);
      for (auto& row : rows) row = scrub(row);
      return json::Encode(rows);
    }
    if (value.starts_with('"'))
      return json::Quote(plain(json::String(value)));
    return std::string(value);
  };
  try {
    if (raw.starts_with('{') || raw.starts_with('[')) return scrub(raw);
  } catch (...) {
  }
  return plain(std::move(raw));
}
}  // namespace tsugumi::agent
