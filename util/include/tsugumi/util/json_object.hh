#pragma once

#include <concepts>
#include <map>
#include <ranges>
#include <string>
#include <string_view>
#include <vector>

#include "tsugumi/util/json.hh"

namespace tsugumi::json {

using Members = std::map<std::string, std::string>;

inline auto Quote(std::string_view value) -> std::string {
  schema::v::String v;
  v.value() = value;
  return schema::encode(v);
}

inline auto String(std::string_view raw, std::string fallback = {})
    -> std::string {
  schema::v::String v;
  if (schema::decode(raw, v)) return fallback;
  return v.value();
}

struct DecodeFailure : std::runtime_error {
  DecodeFailure(std::string field, std::string expected, std::string detail)
      : std::runtime_error(field + ": expected " + expected + "; " + detail),
        path(std::move(field)),
        expected_type(std::move(expected)) {}
  std::string path;
  std::string expected_type;
};

inline auto Object(std::string_view raw, std::string path = "$") -> Members {
  schema::v::Mapping<schema::v::String, schema::Json> v;
  if (auto error = schema::decode(raw, v))
    throw DecodeFailure(std::move(path), "object", error->message);
  Members out;
  for (const auto& [key, value] : v.value())
    out.emplace(key, schema::text(value));
  return out;
}

inline auto Array(std::string_view raw, std::string path = "$")
    -> std::vector<std::string> {
  schema::v::Array<schema::Json> v;
  if (auto error = schema::decode(raw, v))
    throw DecodeFailure(std::move(path), "array", error->message);
  std::vector<std::string> out;
  for (const auto& value : v.value()) out.push_back(schema::text(value));
  return out;
}

inline auto Encode(const Members& values) -> std::string {
  std::string out = "{";
  for (const auto& [key, value] : values) {
    if (out.size() > 1) out += ',';
    out += Quote(key) + ':' + value;
  }
  return out + '}';
}

// An array of already encoded JSON values, such as
// `Encode(names | std::views::transform(Quote))`.
template <std::ranges::input_range R>
  requires std::convertible_to<std::ranges::range_reference_t<R>,
                               std::string_view>
auto Encode(R&& values) -> std::string {
  return "[" +
         (values | std::views::join_with(',') |
          std::ranges::to<std::string>()) +
         "]";
}

inline auto Get(const Members& values, std::string_view key,
                std::string fallback = "null") -> std::string {
  auto found = values.find(std::string(key));
  return found == values.end() ? fallback : found->second;
}

inline auto Text(const Members& values, std::string_view key,
                 std::string fallback = {}) -> std::string {
  return String(Get(values, key), std::move(fallback));
}

inline auto Bool(std::string_view raw, bool fallback = false) -> bool {
  schema::v::Bool value;
  return schema::decode(raw, value) ? fallback : value.value();
}

inline auto UInt(std::string_view raw, uint64_t fallback = 0) -> uint64_t {
  schema::v::Uint64 value;
  return schema::decode(raw, value) ? fallback : value.value();
}

}  // namespace tsugumi::json
