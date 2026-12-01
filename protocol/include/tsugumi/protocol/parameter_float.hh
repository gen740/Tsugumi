#pragma once

#include <charconv>
#include <span>
#include <string_view>

namespace tsugumi::protocol {

// Preserve the spelling used for Nix literals, including -0.0.
inline auto parameter_float(double value, std::span<char> buffer)
    -> std::string_view {
  if (buffer.empty()) return {};
  auto [end, error] =
      std::to_chars(buffer.data(), buffer.data() + buffer.size(), value);
  if (error != std::errc{}) return {};
  if (std::string_view(buffer.data(), end).find_first_of(".eE") ==
      std::string_view::npos) {
    if (buffer.data() + buffer.size() - end < 2) return {};
    *end++ = '.';
    *end++ = '0';
  }
  return {buffer.data(), end};
}

}  // namespace tsugumi::protocol
