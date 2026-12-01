#pragma once

#include <span>

#include "host/structured_value.hh"
#include "tsugumi/util/flat_file.hh"

namespace tsugumi::test {
inline auto SettingBytes(const std::string& text) -> std::vector<uint8_t> {
  const auto bytes = flat::encode<Tsugumi::Host::StructuredValue>(
      *host::ParseStructuredValue(text));
  return {bytes.begin(), bytes.end()};
}

inline auto SettingText(std::span<const uint8_t> bytes) -> std::string {
  const auto value = flat::decode<Tsugumi::Host::StructuredValue>(
      {reinterpret_cast<const char*>(bytes.data()), bytes.size()});
  if (!value)
    throw host::Failure(Tsugumi::Service::FailureCode::invalid_request,
                        "Invalid setting value");
  return host::StructuredText(*value);
}

}  // namespace tsugumi::test
