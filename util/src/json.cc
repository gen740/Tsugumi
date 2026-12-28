#include "tsugumi/util/json.hh"

#include <charconv>
#include <cmath>
#include <stdexcept>

#include "tsugumi/util/json_schema.hh"
#include "tsugumi/util/json_spans.hh"

namespace tsugumi::schema {

namespace detail {

std::string describe(const hosq::Error& e) {
  if (e.code == hosq::ErrorCode::unknown_member && !e.path.empty() &&
      e.path.back().has_name) {
    v::String member;
    member.value() = e.path.back().name;
    std::string parent;
    for (size_t i = 0; i + 1 < e.path.size(); ++i) {
      const auto& segment = e.path[i];
      if (segment.has_name)
        parent += (parent.empty() ? "" : ".") + segment.name;
      else
        parent += "[" + std::to_string(segment.index) + "]";
    }
    return (parent.empty() ? "" : parent + ": ") + "unknown setting " +
           encode(member) + " (not in this version): remove it";
  }
  std::string msg(e.detail);
  if (msg.empty()) msg = "invalid value";
  std::string path;
  for (const auto& seg : e.path) {
    if (seg.has_name)
      path += "." + std::string(seg.name);
    else
      path += "[" + std::to_string(seg.index) + "]";
  }
  if (!path.empty()) msg = path.substr(path[0] == '.' ? 1 : 0) + ": " + msg;
  if (e.code == hosq::ErrorCode::type_mismatch && !path.empty())
    msg += "; correct this setting's value";
  return msg;
}

}  // namespace detail

auto validate(std::string_view text) -> std::optional<DecodeError> {
  hosq::Document<> doc;
  return decode(text, doc);
}

auto parse(std::string_view text, hosq::Dom& out)
    -> std::optional<DecodeError> {
  hosq::Document<> doc;
  if (auto error = decode(text, doc)) return error;
  out = std::move(*doc);
  return std::nullopt;
}

auto capture(std::string_view text) -> hosq::Dom {
  hosq::Dom dom;
  if (auto error = parse(text, dom))
    throw std::runtime_error("invalid JSON value: " + error->message);
  return dom;
}

auto lookup(hosq::DomView node, std::string_view pointer) -> hosq::DomView {
  while (!pointer.empty() && node.exists()) {
    if (pointer.front() != '/') return {};
    pointer.remove_prefix(1);
    const auto part = pointer.substr(0, pointer.find('/'));
    pointer.remove_prefix(part.size());
    if (node.is<hosq::DomKind::Array>()) {
      if (part.empty() || (part.size() > 1 && part.front() == '0')) return {};
      size_t index;
      const auto end = part.data() + part.size();
      auto [next, ec] = std::from_chars(part.data(), end, index);
      if (ec != std::errc() || next != end) return {};
      node = node[index];
    } else if (!part.contains('~')) {
      node = node[part];
    } else {
      std::string key;
      for (size_t i = 0; i < part.size(); ++i) {
        if (part[i] != '~')
          key += part[i];
        else if (++i == part.size())
          return {};
        else if (part[i] == '0')
          key += '~';
        else if (part[i] == '1')
          key += '/';
        else
          return {};
      }
      node = node[key];
    }
  }
  return node;
}

auto text(hosq::DomView value) -> std::string { return encode(value); }

auto canonical_text(hosq::DomView value) -> std::string {
  if (value.is<hosq::DomKind::Object>()) {
    json::Members sorted;
    value.for_each_pair([&](hosq::DomView key, hosq::DomView child) {
      sorted.emplace(*key.as<std::string>(), canonical_text(child));
    });
    return json::Encode(sorted);
  }
  if (auto array = value.as<hosq::DomKind::Array>()) {
    std::vector<std::string> items;
    items.reserve(array->size());
    for (auto child : *array) items.push_back(canonical_text(child));
    return json::Encode(items);
  }
  // Normalize 20.0 and 2e1 to 20. Never round integer nodes through double.
  if (auto n = value.as<hosq::DomKind::Double>(); n && std::isfinite(*n)) {
    if (std::trunc(*n) == *n && std::abs(*n) < 9007199254740992.0)
      return std::to_string(static_cast<int64_t>(*n));
    char buffer[64];
    auto [end, error] = std::to_chars(buffer, buffer + sizeof buffer, *n);
    if (error == std::errc()) return std::string(buffer, end);
  }
  return text(value);
}

std::string pretty_text(std::string_view compact) {
  std::string out;
  size_t depth = 0;
  auto line = [&] {
    out += '\n';
    out.append(depth * 2, ' ');
  };
  for (size_t i = 0; i < compact.size(); ++i) {
    char c = compact[i];
    switch (c) {
      case '"': {
        size_t end = i + 1;
        while (compact[end] != '"') end += compact[end] == '\\' ? 2 : 1;
        out.append(compact, i, end - i + 1);
        i = end;
        break;
      }
      case '{':
      case '[':
        out += c;
        if (compact[i + 1] == '}' || compact[i + 1] == ']') {
          out += compact[++i];
        } else {
          ++depth;
          line();
        }
        break;
      case '}':
      case ']':
        --depth;
        line();
        out += c;
        break;
      case ',':
        out += c;
        line();
        break;
      case ':':
        out += ": ";
        break;
      default:
        out += c;
    }
  }
  out += '\n';
  return out;
}

}  // namespace tsugumi::schema

namespace tsugumi::json {

auto Quote(std::string_view value) -> std::string {
  schema::v::String v;
  v.value() = value;
  return schema::encode(v);
}

auto String(std::string_view raw, std::string fallback) -> std::string {
  hosq::Document<schema::v::String> doc;
  if (schema::decode(raw, doc)) return fallback;
  return std::string(doc->value());
}

auto Bool(std::string_view raw, bool fallback) -> bool {
  hosq::Document<schema::v::Bool> doc;
  return schema::decode(raw, doc) ? fallback : doc->value();
}

auto UInt(std::string_view raw, uint64_t fallback) -> uint64_t {
  hosq::Document<schema::v::Uint64> doc;
  return schema::decode(raw, doc) ? fallback : doc->value();
}

namespace {
auto Children(std::string_view raw, std::string path, char kind)
    -> std::vector<Span> {
  const auto expected = kind == '{' ? "object" : "array";
  if (auto error = schema::validate(raw))
    throw DecodeFailure(std::move(path), expected, error->message);
  auto node = Spans(raw).Value(1);
  if (node.kind != kind)
    throw DecodeFailure(std::move(path), expected, "wrong JSON type");
  return std::move(node.children);
}
}  // namespace

auto Object(std::string_view raw, std::string path) -> Members {
  Members out;
  for (auto& item : Children(raw, std::move(path), '{'))
    out.emplace(std::move(item.key),
                raw.substr(item.start, item.end - item.start));
  return out;
}

auto Array(std::string_view raw, std::string path) -> std::vector<std::string> {
  auto items = Children(raw, std::move(path), '[');
  std::vector<std::string> out;
  out.reserve(items.size());
  for (auto& item : items)
    out.emplace_back(raw.substr(item.start, item.end - item.start));
  return out;
}

}  // namespace tsugumi::json
