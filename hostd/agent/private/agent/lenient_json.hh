#pragma once

#include <optional>
#include <string_view>

#include "tsugumi/util/json_object.hh"

namespace tsugumi::agent {
// Text that need not be a JSON object, read as one: the arguments a model
// wrote for a tool, or a tool's text, which is prose when the host or a
// failure wrote it. nullopt when it is not an object. Core replies and the
// records this code writes are read with json::Object, which throws.
inline auto LenientObject(std::string_view text)
    -> std::optional<json::Members> {
  try {
    return json::Object(text);
  } catch (const json::DecodeFailure&) {
    return std::nullopt;
  }
}
}  // namespace tsugumi::agent
