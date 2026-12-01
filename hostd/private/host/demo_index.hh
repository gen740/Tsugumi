#pragma once

#include <filesystem>
#include <optional>
#include <string>
#include <string_view>

#include "tsugumi/protocol/demo_index_generated.h"

namespace tsugumi::host::demo_index {

// The catalog in a demos/<language>/index.json text (protocol/demo_index.fbs).
// Throws when the text does not match the schema.
auto Parse(std::string_view path, std::string_view text)
    -> Tsugumi::DemoIndex::IndexT;
// The catalog at index, or none when the file is absent.
auto Read(const std::filesystem::path& index)
    -> std::optional<Tsugumi::DemoIndex::IndexT>;
// The catalog as FlatBuffers JSON text, two-space indented.
auto Print(const Tsugumi::DemoIndex::IndexT& index) -> std::string;

}  // namespace tsugumi::host::demo_index
