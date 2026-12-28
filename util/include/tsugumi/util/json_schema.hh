// Typed JSON. Decoded strings and arrays borrow storage from their document.
#pragma once

#include <concepts>
#include <hosq/format/json/reader.hh>
#include <hosq/format/json/writer.hh>
#include <hosq/hosq.hh>
#include <stdexcept>

#include "tsugumi/util/json.hh"

namespace tsugumi::schema {
namespace v = hosq::types;
using Reader =
    hosq::json::Reader<hosq::json::ReaderOptions{.check_duplication = true}>;

namespace detail {
std::string describe(const hosq::Error& e);

template <class S>
constexpr auto type_name() -> std::string_view {
  constexpr std::string_view signature = __PRETTY_FUNCTION__;
  constexpr auto begin = signature.find("S = ") + 4;
  return signature.substr(begin, signature.find_first_of(";]", begin) - begin);
}
}  // namespace detail

template <class S>
std::optional<DecodeError> decode(std::string_view text,
                                  hosq::Document<S>& doc) {
  doc.assign(text);
  if (auto e = hosq::parse<Reader>(doc))
    return DecodeError{detail::describe(e), e.offset};
  return std::nullopt;
}

template <class S>
std::string encode(const S& value) {
  std::string out;
  // A quoted string needs at least the input and two delimiters.
  if constexpr (std::same_as<S, v::String>)
    out.reserve(value.value().size() + 2);
  if (auto e = hosq::dump<hosq::json::Writer<>>(value, out))
    throw std::runtime_error(
        "JSON encoding failed: " + std::string(detail::type_name<S>()) +
        " at " + hosq::format_encode_error(e, hosq::MappingKeyDisplay::name));
  return out;
}
}  // namespace tsugumi::schema
