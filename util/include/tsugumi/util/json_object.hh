#pragma once

#include <concepts>
#include <map>
#include <ranges>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

#include "tsugumi/util/json.hh"

namespace tsugumi::json {

using Members = std::map<std::string, std::string>;

auto Quote(std::string_view value) -> std::string;
auto String(std::string_view raw, std::string fallback = {}) -> std::string;
auto Bool(std::string_view raw, bool fallback = false) -> bool;
auto UInt(std::string_view raw, uint64_t fallback = 0) -> uint64_t;

struct DecodeFailure : std::runtime_error {
  DecodeFailure(std::string field, std::string expected, std::string detail)
      : std::runtime_error(field + ": expected " + expected + "; " + detail),
        path(std::move(field)),
        expected_type(std::move(expected)) {}
  std::string path;
  std::string expected_type;
};

// Child values retain their source spelling, including large numbers.
auto Object(std::string_view raw, std::string path = "$") -> Members;
auto Array(std::string_view raw, std::string path = "$")
    -> std::vector<std::string>;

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

}  // namespace tsugumi::json
