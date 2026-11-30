#pragma once

#include <cstddef>
#include <string_view>

namespace tsugumi::host {
// The FlatBuffers enum value spelled `name` (EnumValuesX, EnumNameX), or
// `fallback` when no value is. Text stored or sent by name is read back here.
template <class E, std::size_t N>
auto EnumNamed(const E (&values)[N], const char* (*name_of)(E),
               std::string_view name, E fallback = E{}) -> E {
  for (const auto value : values)
    if (name == name_of(value)) return value;
  return fallback;
}
}  // namespace tsugumi::host
