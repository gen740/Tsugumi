#include "tsugumi/document/checkpoint.hh"

#include <flatbuffers/idl.h>
#include <flatbuffers/reflection.h>

#include <algorithm>
#include <cstdint>
#include <span>

#include "tsugumi/util/fs.hh"
#include "tsugumi/util/json_object.hh"
#include "tsugumi/util/text.hh"

namespace tsugumi::checkpoint {
namespace {

auto identifier(std::string_view name) -> bool {
  const auto letter = [](char c) {
    return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || c == '_';
  };
  return !name.empty() && letter(name.front()) &&
         std::ranges::all_of(name, [&](char c) {
           return letter(c) || (c >= '0' && c <= '9');
         });
}

// `${input}` or `${input.a.b}` starting at `at` (which is the '$'): the field
// and the length of the reference, or nullopt for literal text.
auto reference_at(std::string_view text, size_t at)
    -> std::optional<std::pair<std::vector<std::string>, size_t>> {
  constexpr std::string_view kOpen = "${input";
  if (text.substr(at, kOpen.size()) != kOpen) return std::nullopt;
  const auto close = text.find('}', at);
  if (close == std::string_view::npos) return std::nullopt;
  auto rest = text.substr(at + kOpen.size(), close - at - kOpen.size());
  std::vector<std::string> field;
  while (!rest.empty()) {
    if (rest.front() != '.') return std::nullopt;
    rest.remove_prefix(1);
    const auto dot = rest.find('.');
    const auto name = rest.substr(0, dot);
    if (!identifier(name)) return std::nullopt;
    field.emplace_back(name);
    rest = dot == std::string_view::npos ? std::string_view{}
                                         : rest.substr(dot);
  }
  return std::pair{std::move(field), close - at + 1};
}

auto has_field(const reflection::Schema& schema, const reflection::Object& object,
               std::span<const std::string> path, int depth = 0) -> bool {
  if (path.empty()) return true;
  if (depth > 64) return false;
  const auto* field = object.fields()->LookupByKey(path.front().c_str());
  if (!field) {
    // A union's discriminator appears as <name>_type in the value's text.
    constexpr std::string_view kType = "_type";
    const std::string_view name = path.front();
    if (path.size() == 1 && name.ends_with(kType)) {
      const auto base = std::string(name.substr(0, name.size() - kType.size()));
      const auto* member = object.fields()->LookupByKey(base.c_str());
      return member && member->type()->base_type() == reflection::Union;
    }
    return false;
  }
  if (path.size() == 1) return true;
  const auto rest = path.subspan(1);
  const auto& type = *field->type();
  if (type.base_type() == reflection::Obj)
    return has_field(schema, *schema.objects()->Get(type.index()), rest,
                     depth + 1);
  if (type.base_type() == reflection::Union) {
    const auto* values = schema.enums()->Get(type.index())->values();
    for (const auto* value : *values) {
      const auto* member = value->union_type();
      if (member && member->base_type() == reflection::Obj &&
          has_field(schema, *schema.objects()->Get(member->index()), rest,
                    depth + 1))
        return true;
    }
  }
  return false;
}

// The short text of one JSON value: a string as its text, anything else as
// its compact JSON.
auto short_text(const std::string& raw) -> std::string {
  if (!raw.empty() && raw.front() == '"')
    return shorten(json::String(raw), kFieldTextMax);
  return shorten(raw, kFieldTextMax);
}

auto lookup(const std::string& value, const std::vector<std::string>& field)
    -> std::string {
  std::string raw = value;
  for (const auto& name : field) {
    if (raw.empty() || raw.front() != '{') return {};
    try {
      const auto object = json::Object(raw);
      const auto found = object.find(name);
      if (found == object.end()) return {};
      raw = found->second;
    } catch (const json::DecodeFailure&) {
      return {};
    }
  }
  return short_text(raw);
}

}  // namespace

auto shorten(std::string text, size_t limit) -> std::string {
  if (text.size() <= limit) return text;
  size_t end = limit;
  while (end > 0 &&
         text::is_utf8_continuation(static_cast<unsigned char>(text[end])))
    --end;
  text.resize(end);
  return text + "…";
}

auto preset_sound(std::string_view name) -> bool {
  return std::ranges::find(kPresetSounds, name) != std::end(kPresetSounds);
}

auto sound_path(std::string_view path) -> bool {
  if (!fs::valid_relative_path(path)) return false;
  const auto dot = path.rfind('.');
  if (dot == std::string_view::npos) return false;
  auto extension = std::string(path.substr(dot + 1));
  extension = text::lowercase(std::move(extension));
  for (const auto* known : {"wav", "aif", "aiff", "caf", "mp3", "m4a"})
    if (extension == known) return true;
  return false;
}

auto project_sound(std::string_view path) -> bool {
  return path.starts_with(kSoundsFolder) && sound_path(path);
}

auto references(std::string_view text) -> std::vector<Reference> {
  std::vector<Reference> out;
  for (size_t at = text.find("${"); at != std::string_view::npos;
       at = text.find("${", at + 1)) {
    if (auto found = reference_at(text, at)) {
      out.push_back({std::string(text.substr(at, found->second)),
                     std::move(found->first)});
      at += found->second - 1;
    }
  }
  return out;
}

auto unknown_references(std::string_view text,
                        const std::vector<types::TypeRef>& candidates)
    -> std::vector<std::string> {
  std::vector<std::string> unknown;
  if (candidates.empty()) return unknown;
  for (const auto& reference : references(text)) {
    if (reference.field.empty()) continue;
    const bool found = std::ranges::any_of(candidates, [&](const auto& type) {
      return type && type->schema() && type->root() &&
             has_field(*type->schema(), *type->root(), reference.field);
    });
    if (!found && std::ranges::find(unknown, reference.text) == unknown.end())
      unknown.push_back(reference.text);
  }
  return unknown;
}

auto value_json(const types::Type& type, std::string_view bytes)
    -> std::optional<std::string> {
  if (bytes.size() > kDecodeMax || !type.schema() || !type.root())
    return std::nullopt;
  // The verifier and the printer read the buffer at its own alignment.
  std::vector<uint8_t> data(bytes.begin(), bytes.end());
  if (!flatbuffers::Verify(*type.schema(), *type.root(), data.data(),
                           data.size()))
    return std::nullopt;
  flatbuffers::Parser parser;
  parser.opts.strict_json = true;
  parser.opts.natural_utf8 = true;
  parser.opts.output_default_scalars_in_json = true;
  parser.opts.indent_step = -1;
  if (!parser.Deserialize(reinterpret_cast<const uint8_t*>(type.bfbs.data()),
                          type.bfbs.size()) ||
      !parser.SetRootType(type.root_type.c_str()))
    return std::nullopt;
  std::string text;
  if (flatbuffers::GenerateText(parser, data.data(), &text)) return std::nullopt;
  while (!text.empty() && (text.back() == '\n' || text.back() == ' '))
    text.pop_back();
  return text;
}

auto expand(std::string_view text, const std::optional<std::string>& value)
    -> std::string {
  std::string out;
  size_t from = 0;
  for (size_t at = text.find("${"); at != std::string_view::npos;
       at = text.find("${", at + 1)) {
    const auto found = reference_at(text, at);
    if (!found) continue;
    out += text.substr(from, at - from);
    if (value) out += lookup(*value, found->first);
    from = at + found->second;
    at = from - 1;
  }
  out += text.substr(from);
  return shorten(text::replace_invalid_utf8(std::move(out)), kBodyMax);
}

}  // namespace tsugumi::checkpoint
