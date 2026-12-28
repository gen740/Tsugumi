// Strict, schema-independent JSON values and encoding.
#pragma once

#include <cstdint>
#include <hosq/dom.hh>
#include <optional>
#include <string>
#include <string_view>

namespace tsugumi::schema {

struct DecodeError {
  std::string message;
  uint64_t offset = 0;
};

auto validate(std::string_view text) -> std::optional<DecodeError>;
auto parse(std::string_view text, hosq::Dom& out) -> std::optional<DecodeError>;
auto capture(std::string_view text) -> hosq::Dom;
// The referenced document must outlive the result.
auto lookup(hosq::DomView root, std::string_view pointer) -> hosq::DomView;
auto text(hosq::DomView value) -> std::string;
// Compact JSON from a captured value. Sorts object keys recursively and
// normalizes string escapes and number spellings (20, 20.0 and 2e1 are one
// value) while preserving array order.
auto canonical_text(hosq::DomView value) -> std::string;
// The form the clients write document files in: two spaces, a final newline.
// `compact` is validated JSON without whitespace between its tokens.
std::string pretty_text(std::string_view compact);

}  // namespace tsugumi::schema
