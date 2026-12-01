#pragma once

#include <cstddef>
#include <stdexcept>
#include <string>
#include <string_view>

namespace tsugumi::host {
// The FlatBuffers enum value spelled `name` (EnumValuesX, EnumNameX). Text
// stored or sent by name is read back here; this code wrote it, so a name no
// value has is a broken record and throws.
template <class E, std::size_t N>
auto EnumNamed(const E (&values)[N], const char* (*name_of)(E),
               std::string_view name) -> E {
  for (const auto value : values)
    if (name == name_of(value)) return value;
  throw std::invalid_argument("no enum value is named \"" + std::string(name) +
                              "\"");
}
}  // namespace tsugumi::host
