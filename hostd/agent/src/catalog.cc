#include "agent/catalog.hh"

#include <flatbuffers/reflection.h>
#include <flatbuffers/util.h>

#include <algorithm>
#include <cctype>
#include <concepts>
#include <map>
#include <optional>
#include <set>

#include "agent/runtime.hh"
#include "agent/shared_catalog.hh"
#include "host/agent_policy.hh"
#include "host/failure.hh"
#include "tsugumi/document/document.hh"
#include "tsugumi/document/graph.hh"
#include "tsugumi/protocol/host_generated.h"
#include "tsugumi/protocol/log_range.hh"
#include "tsugumi/protocol/tsugumi_generated.h"
#include "tsugumi/util/crypto.hh"
#include "tsugumi/util/json_object.hh"
#include "tsugumi/util/text.hh"

extern const unsigned char tsugumi_rpc_bfbs[];

extern const unsigned char tsugumi_host_bfbs[];

extern const unsigned char tsugumi_agent_settings[];
extern const unsigned long tsugumi_agent_settings_size;

namespace tsugumi::agent {
namespace {
namespace C = Tsugumi::AgentCatalog;

thread_local bool host_schema = false;
struct SchemaScope {
  bool previous = host_schema;
  explicit SchemaScope(bool host) { host_schema = host; }
  ~SchemaScope() { host_schema = previous; }
};
auto Namespace() -> std::string {
  return host_schema ? "Tsugumi.Host." : "Tsugumi.RPC.";
}
auto Schema() -> const reflection::Schema& {
  return *reflection::GetSchema(host_schema ? tsugumi_host_bfbs
                                            : tsugumi_rpc_bfbs);
}

auto Name(std::string name) -> std::string {
  if (name.ends_with("Request")) name.resize(name.size() - 7);
  std::string out;
  for (char c : name) {
    if (std::isupper(static_cast<unsigned char>(c)) && !out.empty()) out += '_';
    out += static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
  }
  return out;
}

// Shared JSON keeps readable indentation on disk. Provider request builders
// embed schemas verbatim, so remove formatting outside JSON strings once here.
auto CompactSchema(std::string_view raw) -> std::string {
  std::string out;
  bool quoted = false, escaped = false;
  for (const char c : raw) {
    if (quoted || !std::isspace(static_cast<unsigned char>(c))) out += c;
    if (escaped)
      escaped = false;
    else if (quoted && c == '\\')
      escaped = true;
    else if (c == '"')
      quoted = !quoted;
  }
  return out;
}

auto Docs(
    const flatbuffers::Vector<flatbuffers::Offset<flatbuffers::String>>* docs)
    -> std::string {
  std::string out;
  if (docs)
    for (const auto* line : *docs)
      out += (out.empty() ? "" : " ") + line->str();
  return out;
}

// A request's documentation without its reply type ("-> RunStatus."), which
// says nothing to a model, and without the spaces left by "/// " lines.
auto ToolDescription(std::string docs) -> std::string {
  const auto trim = [](std::string& s) {
    s.erase(0, std::min(s.size(), s.find_first_not_of(' ')));
    while (!s.empty() && s.back() == ' ') s.pop_back();
  };
  trim(docs);
  if (const auto arrow = docs.find("-> ");
      arrow != std::string::npos && arrow < 40) {
    if (const auto end = docs.find_first_of(".,", arrow);
        end != std::string::npos) {
      docs.erase(0, end + 1);
      trim(docs);
      if (!docs.empty())
        docs[0] = static_cast<char>(
            std::toupper(static_cast<unsigned char>(docs[0])));
    }
  }
  for (auto at = docs.find("  "); at != std::string::npos;
       at = docs.find("  ", at))
    docs.erase(at, 1);
  return docs;
}

auto OwnOperationId(const reflection::Object& object) -> bool {
  const auto name = object.name()->str();
  return object.fields()->LookupByKey("op_id") &&
         !name.ends_with(".OperationGetRequest");
}

auto ObjectSchema(const reflection::Object& object, int depth, bool top)
    -> std::string;

// The editing tools accept the same document text that a person edits on disk.
auto EditorField(std::string_view owner, std::string_view field) -> std::string_view {
  if (owner == "Tsugumi.RPC.SetProject" && field == "project") return "json";
  if (owner == "Tsugumi.RPC.PutDefinition" || owner == "Tsugumi.RPC.Definition") {
    if (field == "card") return "card_json";
    if (field == "comments") return "comments_json";
  }
  if ((owner == "Tsugumi.RPC.ProjectSnapshot" || owner == "Tsugumi.RPC.DocumentDelta") &&
      field == "project") return "project_json";
  return {};
}

auto TypeSchema(reflection::BaseType type, reflection::BaseType element,
                int index, int depth) -> std::string {
  using namespace reflection;
  if (type == String) return R"({"type":"string"})";
  if (type == Bool) return R"({"type":"boolean"})";
  if (type == Obj)
    return ObjectSchema(*Schema().objects()->Get(index), depth + 1, false);
  if (type == Vector) {
    if (element == UByte || element == Byte)
      return R"({"oneOf":[{"type":"string"},{"type":"object","properties":{"base64":{"type":"string"}},"required":["base64"],"additionalProperties":false}]})";
    return json::Encode(
        json::Members{{"type", json::Quote("array")},
                      {"items", TypeSchema(element, None, index, depth)}});
  }
  if (type == Union) {
    std::vector<std::string> alternatives;
    for (const auto* value : *Schema().enums()->Get(index)->values()) {
      if (value->union_type() && value->union_type()->base_type() == Obj)
        alternatives.push_back(
            ObjectSchema(*Schema().objects()->Get(value->union_type()->index()),
                         depth + 1, false));
    }
    return json::Encode(json::Members{{"anyOf", json::Encode(alternatives)}});
  }
  if (index >= 0) {
    std::vector<std::string> names;
    for (const auto* value : *Schema().enums()->Get(index)->values())
      names.push_back(json::Quote(value->name()->str()));
    return json::Encode(json::Members{{"type", json::Quote("string")},
                                      {"enum", json::Encode(names)}});
  }
  if (type == Float || type == Double) return R"({"type":"number"})";
  // FlatBuffers parses 64-bit decimal strings without rounding through JS.
  if (type == Long || type == ULong)
    return R"({"type":"string","pattern":"^-?[0-9]+$"})";
  return R"({"type":"integer"})";
}

auto ObjectSchema(const reflection::Object& object, int depth, bool top)
    -> std::string {
  if (depth >= 12) return R"({"type":"object"})";
  json::Members properties;
  std::vector<std::string> required;
  for (const auto* field : *object.fields()) {
    const auto editor_field = EditorField(object.name()->string_view(), field->name()->string_view());
    const auto name = editor_field.empty() ? field->name()->str() : std::string(editor_field);
    if (top && host::OwnedFields.contains(name) &&
        (name != "op_id" || OwnOperationId(object)))
      continue;
    const auto owner = object.name()->string_view();
    const bool needed_for_read =
        (owner == "Tsugumi.RPC.ArtifactReadRequest" && name == "member") ||
        (owner == "Tsugumi.RPC.RunValueReadRequest" &&
         (name == "invocation" || name == "side")) ||
        (owner == "Tsugumi.RPC.LogRangeRequest" && name == "stream");
    const auto& type = *field->type();
    if (type.base_type() == reflection::UType) {
      std::vector<std::string> values;
      for (const auto* value : *Schema().enums()->Get(type.index())->values())
        if (value->value()) values.push_back(json::Quote(value->name()->str()));
      properties[name] = json::Encode(json::Members{
          {"type", json::Quote("string")}, {"enum", json::Encode(values)}});
    } else {
      auto schema = json::Object(
          editor_field.empty() ? TypeSchema(type.base_type(), type.element(), type.index(), depth) : R"({"type":"string"})");
      if (needed_for_read && schema.contains("enum")) {
        auto names = json::Array(schema.at("enum"));
        std::erase(names, json::Quote("unspecified"));
        schema["enum"] = json::Encode(names);
      }
      auto docs = Docs(field->documentation());
      if (editor_field == "comments_json") docs += " Empty keeps it.";
      if (object.name()->string_view() == "Tsugumi.RPC.LogRangeRequest" &&
          name == "limit_bytes") {
        schema["minimum"] = std::to_string(protocol::kMinLogRangeBytes);
        schema["maximum"] = std::to_string(protocol::kMaxLogRangeBytes);
      }
      docs = ToolDescription(docs);
      if (!docs.empty()) schema["description"] = json::Quote(docs);
      properties[name] = json::Encode(schema);
    }
    if (field->required() || needed_for_read) required.push_back(json::Quote(name));
  }
  if (object.name()->string_view() == "Tsugumi.Data.CardPath")
    properties["segments"] =
        R"({"type":"array","items":{"type":"string","pattern":"^[a-z][a-z0-9_]{0,63}$"}})";
  // Direct lock changes are denied to Agents. Keep their published tool input
  // unchanged; authorized host operations construct the union themselves.
  if (object.name()->string_view() == "Tsugumi.RPC.SetProjectLock") {
    properties.erase("content_type");
    properties.erase("content");
    properties["json"] = R"({"type":"string"})";
  }
  // Agent save conveniences belong to hostd, not the project protocol.
  if (object.name()->str() == "Tsugumi.RPC.PutDefinition") {
    properties["fill_description"] =
        R"({"type":"string","description":"Fill an empty README.md description, preserving existing text."})";
  }
  // How much of the snapshot a model reads (tool_views.hh).
  if (object.name()->str() == "Tsugumi.RPC.ProjectInspectRequest")
    properties["sections"] =
        R"({"type":"array","items":{"type":"string","enum":["cards","wires","files","settings","notes","diagnostics","run","layout","definitions"]},"description":"Default: first seven."})";
  if (object.name()->str() == "Tsugumi.RPC.CardIdRequest") {
    properties.erase("stem");
    properties["name"] =
        R"({"type":"string","description":"Human name; the host derives the identifier stem."})";
    required = {json::Quote("name")};
  }
  json::Members schema{{"type", json::Quote("object")},
                       {"properties", json::Encode(properties)},
                       {"additionalProperties", "false"}};
  if (!required.empty()) schema["required"] = json::Encode(required);
  return json::Encode(schema);
}

// The model's JSON dialect represents 64-bit integers as decimal strings
// and byte vectors as UTF-8 strings or base64. The reflected field supplies
// the exact wire type at this boundary, including inside nested unions.
namespace F = flatbuffers;
using Dom = hosq::json::GenericDom<>;

template <class Shape>
auto Decode(const Dom& value, std::string_view field) {
  Shape shape;
  if (const auto error = schema::decode(value, shape))
    throw host::Failure(FailureCode::invalid_request,
                        std::string(field) + ": " + error->message);
  return std::move(shape.value());
}

template <class Visit>
auto Scalar(reflection::BaseType type, Visit visit) -> decltype(auto) {
  switch (type) {
    case reflection::Bool:
    case reflection::UType:
    case reflection::UByte:
      return visit.template operator()<uint8_t>();
    case reflection::Byte:
      return visit.template operator()<int8_t>();
    case reflection::Short:
      return visit.template operator()<int16_t>();
    case reflection::UShort:
      return visit.template operator()<uint16_t>();
    case reflection::Int:
      return visit.template operator()<int32_t>();
    case reflection::UInt:
      return visit.template operator()<uint32_t>();
    case reflection::Long:
      return visit.template operator()<int64_t>();
    case reflection::ULong:
      return visit.template operator()<uint64_t>();
    case reflection::Float:
      return visit.template operator()<float>();
    case reflection::Double:
      return visit.template operator()<double>();
    default:
      throw std::logic_error("Expected a FlatBuffers scalar");
  }
}

template <class T>
auto Number(const Dom& value, reflection::BaseType type, int enum_index,
            const reflection::Field& field) -> T {
  const auto raw = value[""].source();
  const bool quoted = raw.starts_with('"');
  const auto text =
      quoted ? Decode<schema::v::String>(value, field.name()->string_view())
             : std::string(raw);
  if (enum_index >= 0 && quoted) {
    std::string choices;
    for (const auto* entry : *Schema().enums()->Get(enum_index)->values()) {
      if (!entry->value()) continue;
      if (entry->name()->string_view() == text)
        return static_cast<T>(entry->value());
      if (!choices.empty()) choices += ", ";
      choices += entry->name()->str();
    }
    throw host::Failure(FailureCode::invalid_request,
                        field.name()->str() + " must be one of " + choices +
                            " (got \"" + text + "\")");
  }
  if (type == reflection::Bool && (text == "true" || text == "false"))
    return static_cast<T>(text == "true");
  T number{};
  if (text.contains('\0') || !F::StringToNumber(text.c_str(), &number))
    throw host::Failure(FailureCode::invalid_request,
                        "Invalid scalar for " + field.name()->str());
  return number;
}

auto WriteTable(F::FlatBufferBuilder& builder, const reflection::Object& object,
                const Dom& input, std::string_view input_name)
    -> F::Offset<void>;

auto WriteVector(F::FlatBufferBuilder& builder, const reflection::Field& field,
                 const Dom& input) -> F::Offset<void> {
  const auto& type = *field.type();
  const auto name = field.name()->string_view();
  if ((type.element() == reflection::UByte ||
       type.element() == reflection::Byte) &&
      !input[""].source().starts_with('[')) {
    std::string bytes;
    if (input[""].source().starts_with('"'))
      bytes = Decode<schema::v::String>(input, name);
    else {
      schema::v::String encoded;
      if (input["/base64"].decode_into(encoded) ||
          !crypto::base64_decode(encoded.value(), bytes))
        throw host::Failure(FailureCode::invalid_request,
                            field.name()->str() + ": invalid base64");
    }
    return builder
        .CreateVector(reinterpret_cast<const uint8_t*>(bytes.data()),
                      bytes.size())
        .Union();
  }
  const auto items = Decode<schema::v::Array<schema::Json>>(input, name);
  if (type.element() == reflection::String ||
      type.element() == reflection::Obj) {
    std::vector<F::Offset<void>> offsets;
    for (const auto& item : items) {
      if (type.element() == reflection::String)
        offsets.push_back(
            builder.CreateString(Decode<schema::v::String>(item, name))
                .Union());
      else
        offsets.push_back(WriteTable(
            builder, *Schema().objects()->Get(type.index()), item, name));
    }
    return builder.CreateVector(offsets).Union();
  }
  return Scalar(type.element(), [&]<class T> {
    std::vector<T> values;
    for (const auto& item : items)
      values.push_back(Number<T>(item, type.element(), type.index(), field));
    return builder.CreateVector(values).Union();
  });
}

// Copy the validated editor document itself. Repacking a native object would
// collapse present empty vectors, which are significant in document files.
auto WriteEditorDocument(F::FlatBufferBuilder& builder,
                         const reflection::Object& object,
                         std::string_view field, const std::string& text,
                         const std::string& id) -> F::Offset<void> try {
  std::string buffer;
  if (field == "project") {
    buffer = parse_project_json(text).buffer;
  } else if (field == "card") {
    // Validation fills runtime defaults. The edit carries the authored fields.
    const auto path = "definitions/" + id + "/_card.json";
    parse_card_json(id, text, path);
    buffer = document_text::parse(document_text::Schema::Card, path, text);
  } else {
    buffer = parse_comments_json("definitions/" + id + "/_comments.json", text)
                 .buffer;
  }
  return F::CopyTable(builder, Schema(), object,
                      *F::GetRoot<F::Table>(buffer.data()))
      .Union();
} catch (const DocumentError& error) {
  throw host::Failure(host::FailureCodeNamed(error.code), error.what());
}

auto WriteTable(F::FlatBufferBuilder& builder, const reflection::Object& object,
                const Dom& input, std::string_view input_name)
    -> F::Offset<void> {
  const auto fields =
      Decode<schema::v::Mapping<schema::v::String, schema::Json>>(input,
                                                                  input_name);
  std::map<std::string, const Dom*> members;
  const auto owner = object.name()->string_view();
  for (const auto& [key, value] : fields) {
    const auto* field = key.contains('\0')
                            ? nullptr
                            : object.fields()->LookupByKey(key.c_str());
    if (field) {
      const auto editor = EditorField(owner, key);
      if (!editor.empty())
        throw host::Failure(FailureCode::invalid_request,
                            "Expected " + std::string(editor));
    } else {
      const auto found =
          std::ranges::find_if(*object.fields(), [&](const auto* candidate) {
            return !key.empty() &&
                   EditorField(owner, candidate->name()->string_view()) == key;
          });
      if (found == object.fields()->end())
        throw host::Failure(FailureCode::invalid_request,
                            "Unknown field: " + key);
      field = *found;
    }
    if (value[""].source() != "null")
      members.emplace(field->name()->str(), &value);
  }
  bool keep_comments = false;
  std::vector<std::pair<F::voffset_t, F::Offset<void>>> offsets;
  for (const auto* field : *object.fields()) {
    const auto name = field->name()->str();
    const auto editor = EditorField(owner, name);
    const auto it = members.find(name);
    if (it == members.end()) {
      if (field->required())
        throw host::Failure(FailureCode::invalid_request,
                            "Missing required field: " +
                                (editor.empty() ? name : std::string(editor)));
      continue;
    }
    const auto& type = *field->type();
    const auto& value = *it->second;
    F::Offset<void> offset;
    switch (type.base_type()) {
      case reflection::String:
        offset = builder.CreateString(Decode<schema::v::String>(value, name))
                     .Union();
        break;
      case reflection::Vector:
        offset = WriteVector(builder, *field, value);
        break;
      case reflection::Obj: {
        const auto& child = *Schema().objects()->Get(type.index());
        if (editor.empty()) {
          offset = WriteTable(builder, child, value, name);
          break;
        }
        const auto text = Decode<schema::v::String>(value, editor);
        if (name == "comments" && text.empty() &&
            object.fields()->LookupByKey("keep_comments")) {
          keep_comments = true;
          continue;
        }
        const auto id = members.find("id");
        offset = WriteEditorDocument(
            builder, child, name, text,
            id == members.end() ? ""
                                : Decode<schema::v::String>(*id->second, "id"));
        break;
      }
      case reflection::Union: {
        const auto key = name + "_type";
        const auto tag = members.find(key);
        if (tag == members.end())
          throw host::Failure(FailureCode::invalid_request, "Missing " + key);
        const auto n =
            Number<uint8_t>(*tag->second, reflection::UType, type.index(),
                            *object.fields()->LookupByKey(key.c_str()));
        const auto* member =
            Schema().enums()->Get(type.index())->values()->LookupByKey(n);
        if (!member || !n)
          throw host::Failure(FailureCode::invalid_request, "Invalid " + key);
        offset = WriteTable(
            builder, *Schema().objects()->Get(member->union_type()->index()),
            value, name);
        break;
      }
      default:
        continue;
    }
    offsets.emplace_back(field->offset(), offset);
  }
  const auto start = builder.StartTable();
  for (const auto& [field, offset] : offsets) builder.AddOffset(field, offset);
  for (const auto& [name, value] : members) {
    const auto& field = *object.fields()->LookupByKey(name.c_str());
    const auto& type = *field.type();
    if (keep_comments && name == "keep_comments") continue;
    if (F::IsScalar(type.base_type()))
      Scalar(type.base_type(), [&]<class T> {
        const T number =
            Number<T>(*value, type.base_type(), type.index(), field);
        if (type.base_type() == reflection::UType && number != 0 &&
            !members.contains(
                name.substr(0, name.size() - std::string_view("_type").size())))
          throw host::Failure(FailureCode::invalid_request,
                              "Missing union value for " + name);
        if (field.optional())
          builder.AddElement(field.offset(), number);
        else if constexpr (std::floating_point<T>)
          builder.AddElement(field.offset(), number,
                             static_cast<T>(field.default_real()));
        else
          builder.AddElement(field.offset(), number,
                             static_cast<T>(field.default_integer()));
      });
  }
  if (keep_comments)
    builder.AddElement<uint8_t>(
        object.fields()->LookupByKey("keep_comments")->offset(), 1);
  return F::Offset<void>(builder.EndTable(start));
}

template <class T>
auto ScalarText(T number, reflection::BaseType type, int enum_index)
    -> std::string {
  if (type == reflection::Bool) return number ? "true" : "false";
  if (enum_index >= 0)
    if (const auto* value = Schema()
                                .enums()
                                ->Get(enum_index)
                                ->values()
                                ->LookupByKey(static_cast<int64_t>(number)))
      return json::Quote(value->name()->string_view());
  const auto text = F::NumToString(number);
  return type == reflection::Long || type == reflection::ULong
             ? json::Quote(text)
             : text;
}

auto ReadTable(const reflection::Object& object, const F::Table& table)
    -> std::string;

auto ReadVector(const reflection::Type& type, const F::VectorOfAny& items)
    -> std::string {
  if (type.element() == reflection::Byte ||
      type.element() == reflection::UByte) {
    const std::string_view bytes(reinterpret_cast<const char*>(items.Data()),
                                 items.size());
    return text::valid_utf8(bytes) && !bytes.contains('\0')
               ? json::Quote(bytes)
               : json::Encode(json::Members{
                     {"base64", json::Quote(crypto::base64(bytes))}});
  }
  std::vector<std::string> values;
  for (F::uoffset_t i = 0; i < items.size(); ++i) {
    if (type.element() == reflection::String)
      values.push_back(
          json::Quote(F::GetAnyVectorElemPointer<const F::String>(&items, i)
                          ->string_view()));
    else if (type.element() == reflection::Obj)
      values.push_back(
          ReadTable(*Schema().objects()->Get(type.index()),
                    *F::GetAnyVectorElemPointer<const F::Table>(&items, i)));
    else
      values.push_back(Scalar(type.element(), [&]<class T> {
        return ScalarText(F::ReadScalar<T>(items.Data() + i * sizeof(T)),
                          type.element(), type.index());
      }));
  }
  return json::Encode(values);
}

auto ReadTable(const reflection::Object& object, const F::Table& table)
    -> std::string {
  if (object.name()->string_view() == "Tsugumi.RPC.CardParameter") {
    Tsugumi::RPC::CardParameterT parameter;
    reinterpret_cast<const Tsugumi::RPC::CardParameter&>(table).UnPackTo(&parameter);
    return json::Encode(json::Members{
        {"name", json::Quote(parameter.name)},
        {"type", json::Quote(parameter_type(parameter.value.type))},
        {"value", parameter_text(parameter)}});
  }
  json::Members values;
  for (const auto* field : *object.fields()) {
    const auto& type = *field->type();
    const auto key = field->name()->str();
    const auto present = table.CheckField(field->offset());
    if (const auto editor_field = EditorField(object.name()->string_view(), key); !editor_field.empty()) {
      if (!present) continue;
      const auto* doc = F::GetFieldT(table, *field);
      namespace D = Tsugumi::Document;
      auto file_text = key == "card" ? document_text::print(reinterpret_cast<const D::Card&>(*doc))
                     : key == "comments" ? document_text::print(reinterpret_cast<const D::Comments&>(*doc))
                                         : document_text::print(reinterpret_cast<const D::Project&>(*doc));
      values[std::string(editor_field)] = json::Quote(file_text);
    } else if (F::IsScalar(type.base_type())) {
      values[key] = !present && field->optional()
                        ? "null"
                        : Scalar(type.base_type(), [&]<class T> {
                            T fallback;
                            if constexpr (std::floating_point<T>)
                              fallback = static_cast<T>(field->default_real());
                            else
                              fallback =
                                  static_cast<T>(field->default_integer());
                            return ScalarText(
                                table.GetField<T>(field->offset(), fallback),
                                type.base_type(), type.index());
                          });
    } else if (present) {
      switch (type.base_type()) {
        case reflection::String:
          values[key] = json::Quote(F::GetFieldS(table, *field)->string_view());
          break;
        case reflection::Vector:
          values[key] = ReadVector(type, *F::GetFieldAnyV(table, *field));
          break;
        case reflection::Obj:
          values[key] = ReadTable(*Schema().objects()->Get(type.index()),
                                  *F::GetFieldT(table, *field));
          break;
        case reflection::Union: {
          const auto* tag =
              object.fields()->LookupByKey((key + "_type").c_str());
          const auto* member =
              Schema()
                  .enums()
                  ->Get(type.index())
                  ->values()
                  ->LookupByKey(F::GetFieldI<uint8_t>(table, *tag));
          if (!member || !member->union_type() ||
              member->union_type()->index() < 0)
            throw std::runtime_error("Unknown RPC union value");
          values[key] =
              ReadTable(*Schema().objects()->Get(member->union_type()->index()),
                        *F::GetFieldT(table, *field));
          break;
        }
        default:
          throw std::logic_error("Unsupported RPC field type");
      }
    }
  }
  return json::Encode(values);
}

}  // namespace

auto SharedCatalog() -> const C::Catalog& {
  // Copied once: the embedded bytes carry no alignment.
  static const std::string bytes = [] {
    std::string out(reinterpret_cast<const char*>(tsugumi_agent_settings),
                    tsugumi_agent_settings_size);
    flatbuffers::Verifier verifier(
        reinterpret_cast<const uint8_t*>(out.data()), out.size());
    if (!C::VerifyCatalogBuffer(verifier))
      throw std::logic_error("the embedded Agent catalog does not verify");
    return out;
  }();
  return *C::GetCatalog(bytes.data());
}

auto SharedToolSchema(std::string_view name) -> std::string {
  const auto& schemas = SharedToolSchemas();
  const auto found = schemas.find(name);
  if (found == schemas.end())
    throw std::runtime_error(
        "missing tool schema: hostd/agent/Shared/tool-schemas/" +
        std::string(name) + ".json");
  return std::string(found->second);
}

Catalog::Catalog() {
  tools_.push_back(
      {{"project_file_format",
        "Format supplied editor text for a .json or .nix path.",
        R"({"type":"object","properties":{"path":{"type":"string"},"text":{"type":"string"}},"required":["path","text"],"additionalProperties":false})"},
       "FileFormatRequest",
       false,
       false,
       false});
  const auto& settings = SharedCatalog();
  std::set<std::string> seen;
  for (const auto host : {false, true}) {
    SchemaScope scope(host);
    const auto* requests =
        Schema().enums()->LookupByKey((Namespace() + "RequestPayload").c_str());
    const auto* list = host ? settings.hostRequests() : settings.requests();
    if (!list) continue;
    for (const auto* entry : *list) {
      const auto name = entry->str();
      const auto found = std::find_if(
          requests->values()->begin(), requests->values()->end(),
          [&](const auto* value) { return value->name()->str() == name; });
      if (found == requests->values()->end() || !(*found)->value() ||
          !seen.insert(name).second)
        throw std::runtime_error("invalid Agent request allow list entry: " +
                                 name);
      const auto& object =
          *Schema().objects()->Get((*found)->union_type()->index());
      CatalogTool tool{{Name(name), ToolDescription(Docs(object.documentation())),
                        ObjectSchema(object, 0, true)},
                       name,
                       false};
      tool.host = host_schema;
      // Client-only RPC fields are not model arguments.
      if (settings.notForModels())
        for (const auto* hidden : *settings.notForModels()) {
          if (hidden->request()->str() != name || !hidden->fields()) continue;
          auto schema = json::Object(tool.spec.input_schema);
          auto properties = json::Object(json::Get(schema, "properties"));
          for (const auto* field : *hidden->fields())
            properties.erase(field->str());
          schema["properties"] = json::Encode(properties);
          tool.spec.input_schema = json::Encode(schema);
        }
      if (tool.spec.name == "project_shell")
        tool.spec.description =
            "Run bash in the project VM (staged copy; exit 0 saves atomically; "
            "trackedPaths files are read-only and not saved). "
            "Attached: attached/<sha256[:16]>/; scratch/ persists. "
            "Extra tools: `nix shell nixpkgs#<pkg> -c <cmd>`.";
      if (tool.spec.name == "card_id")
        tool.spec.description =
            "Reserve a new permanent Card id derived from name; returns id. "
            "project_path: externals/<id>; omitted means the root.";
      if (tool.spec.name == "project_inspect")
        tool.spec.description =
            "Read project revision and selected sections.";
      if (tool.spec.name == "run_record")
        tool.spec.description +=
            " Values are decoded to JSON.";
      if (tool.spec.name == "run_value_read" ||
          tool.spec.name == "artifact_read")
        tool.spec.description +=
            " Pages default to 2048 bytes.";
      if (tool.spec.name == "run_value_read")
        tool.spec.description +=
            " The bytes are the value's FlatBuffer; read "
            "run:<id>/<card>#<invocation> shows recorded values as JSON.";
      if (tool.spec.name == "log_range")
        tool.spec.description += " Pages default to 2048 bytes.";
      if (tool.spec.name == "run_history" ||
          tool.spec.name == "run_invocations" ||
          tool.spec.name == "artifact_list")
        tool.spec.description += " Pages default to 8 rows.";
      if (tool.spec.name == "project_save")
        tool.spec.description +=
            " " + (settings.saveNote() ? settings.saveNote()->str() : "");
      if (tool.spec.name == "probe") {
        auto schema = json::Object(tool.spec.input_schema);
        auto fields = json::Object(schema.at("properties"));
        fields["card"] = R"({"type":"string"})";
        fields["code"] =
            R"json({"type":"string","description":"Python with input.require('port'), params and show_png(bytes). Print diagnostics. The script enters the Nix store, so omit secrets."})json";
        schema["properties"] = json::Encode(fields);
        schema["required"] = R"(["base_rev","card","run_id","code"])";
        tool.spec.input_schema = json::Encode(schema);
      }
      if (tool.spec.name == "run" || tool.spec.name == "run_status") {
        auto schema = json::Object(tool.spec.input_schema);
        auto properties = json::Object(json::Get(schema, "properties"));
        properties["wait_seconds"] = SharedToolSchema("wait_seconds");
        if (tool.spec.name == "run") {
          properties["card"] =
              R"({"type":"string","description":"Code Card path, e.g. fit or group/fit. Experiment only."})";
          properties["propagate"] =
              R"({"type":"boolean","description":"Continue downstream from card (default false)."})";
          properties.erase("reuse_recorded");
          properties.erase("inputs");
          properties["mode"] = R"({"type":"string","enum":["workflow","experiment"]})";
          schema["required"] = R"(["mode","base_rev"])";
        }
        schema["properties"] = json::Encode(properties);
        tool.spec.input_schema = json::Encode(schema);
        tool.spec.description =
            (tool.spec.name == "run"
                 ? "workflow runs fresh from the root trigger. experiment "
                   "reuses matching outputs, "
                   "or runs card fresh on saved inputs (from_run defaults to "
                   "latest, invocation to last). "
                   "Only propagate:true continues downstream."
                 : "Get status of run_id, active run, or latest run.") +
            std::string(" ") + settings.runWait()->description()->str();
      }
      tool.mutating = OwnOperationId(object);
      tool.has_origin = object.fields()->LookupByKey("origin") != nullptr;
      tools_.push_back(std::move(tool));
    }
  }
  if (settings.hostTools())
    for (const auto* tool : *settings.hostTools()) {
      const auto name = tool->name()->str();
      if (Find(name)) throw std::runtime_error("duplicate host tool: " + name);
      tools_.push_back({{name, tool->description()->str(),
                         CompactSchema(SharedToolSchema(name))},
                        name,
                        false,
                        tool->mutating(),
                        false});
    }
  for (auto& tool : tools_)
    tool.spec.input_schema = CompactSchema(tool.spec.input_schema);
  const std::vector<std::string> editing{
      "project_edit",         "project_connect", "project_make_subgraph",
      "project_layout",       "project_delete_cards", "project_copy",
      "project_save"};
  auto rank = [&](const CatalogTool& tool) {
    return std::find(editing.begin(), editing.end(), tool.spec.name) -
           editing.begin();
  };
  std::stable_sort(tools_.begin(), tools_.end(),
                   [&](const auto& a, const auto& b) {
                     const auto ar = rank(a), br = rank(b);
                     if (ar == static_cast<decltype(ar)>(editing.size()))
                       return br != static_cast<decltype(br)>(editing.size());
                     if (br == static_cast<decltype(br)>(editing.size()))
                       return false;
                     return ar < br;
                   });
}

auto Catalog::AllSpecs() const -> std::vector<ToolSpec> {
  std::vector<ToolSpec> specs;
  for (const auto& tool : tools()) specs.push_back(tool.spec);
  specs.push_back(
      {"demo_list",
       "List bundled demos with their paths, names and descriptions.",
       R"({"type":"object","properties":{},"additionalProperties":false})"});
  specs.push_back(
      {"demo_read",
       "Read a bundled demo file by its path relative to the demos folder.",
       R"({"type":"object","properties":{"path":{"type":"string"}},"required":["path"],"additionalProperties":false})"});
  specs.push_back(
      {"reference_read",
       "Read a bundled reference by file name.",
       R"({"type":"object","properties":{"path":{"type":"string"}},"required":["path"],"additionalProperties":false})"});
  {
    const auto* definition = SharedCatalog().guide()->showTool();
    specs.push_back({definition->name()->str(),
                     definition->description()->str(),
                     SharedToolSchema(definition->name()->str())});
  }
  {
    const auto* definition = SharedCatalog().delegateTool();
    specs.push_back({"delegate", definition->description()->str(),
                     SharedToolSchema(definition->name()->str())});
  }
  for (auto& spec : specs) spec.input_schema = CompactSchema(spec.input_schema);
  return specs;
}

namespace {
auto ContainsName(
    const flatbuffers::Vector<flatbuffers::Offset<flatbuffers::String>>* names,
    std::string_view name) -> bool {
  if (names)
    for (const auto* value : *names)
      if (value->string_view() == name) return true;
  return false;
}
// The families by name, as the model sees them: sorted, with their actions
// sorted.
auto Families() -> std::map<std::string, std::map<std::string, std::string>> {
  std::map<std::string, std::map<std::string, std::string>> out;
  if (const auto* families = SharedCatalog().modelTools()->families())
    for (const auto* family : *families) {
      auto& actions = out[family->name()->str()];
      if (family->actions())
        for (const auto* action : *family->actions())
          actions[action->name()->str()] = action->tool()->str();
    }
  return out;
}
}  // namespace

auto Catalog::Allows(std::string_view name, ModelRole role) const -> bool {
  if (role == ModelRole::Guide) {
    return name == "guide_show" || name == "demo_list" || name == "demo_read" ||
           name == "reference_read" || name == "tool_result_read" ||
           ContainsName(SharedCatalog().guide()->tools(), name);
  }
  if (name == "guide_show") return false;
  if (role == ModelRole::ScopedHelper)
    return ContainsName(SharedCatalog().modelTools()->scoped(), name);
  return true;
}

auto Catalog::FamilySpecs(std::string_view family, ModelRole role) const
    -> std::vector<ToolSpec> {
  const auto families = Families();
  const auto found = families.find(std::string(family));
  if (found == families.end())
    throw host::Failure(FailureCode::invalid_request, "Unknown tool family");
  const auto all = AllSpecs();
  std::vector<ToolSpec> result;
  for (const auto& [action, name] : found->second) {
    if (!Allows(name, role)) continue;
    const auto spec =
        std::find_if(all.begin(), all.end(),
                     [&](const auto& tool) { return tool.name == name; });
    if (spec == all.end())
      throw std::runtime_error("Unknown family tool: " + name);
    result.push_back({action, spec->description, spec->input_schema});
  }
  return result;
}

auto Catalog::FamilyTool(std::string_view family, std::string_view action,
                         ModelRole role) const -> std::string {
  const auto families = Families();
  const auto actions = families.find(std::string(family));
  if (actions == families.end())
    throw host::Failure(FailureCode::invalid_request,
                        "No tool family " + std::string(family));
  const auto tool = actions->second.find(std::string(action));
  if (tool == actions->second.end()) {
    std::string valid;
    for (const auto& [name, target] : actions->second)
      if (Allows(target, role)) valid += (valid.empty() ? "" : ", ") + name;
    throw host::Failure(FailureCode::invalid_request,
                        "Tool family " + std::string(family) +
                            " has no action " + std::string(action) +
                            "; its actions: " + valid);
  }
  if (!Allows(tool->second, role))
    throw host::Failure(FailureCode::permission_denied,
                        "Tool action " + std::string(family) + "." +
                            std::string(action) +
                            " is unavailable for this role");
  return tool->second;
}

namespace {
// "outer/inner" as the RPC's CardPath object.
auto CardPathObject(std::string_view path) -> std::string {
  std::vector<std::string> segments;
  for (size_t at = 0;;) {
    const auto slash = path.find('/', at);
    const auto segment = path.substr(at, slash - at);
    if (!valid_name(segment))
      throw host::Failure(FailureCode::invalid_path,
                          "Invalid Card path: " + std::string(path));
    segments.push_back(json::Quote(segment));
    if (slash == std::string_view::npos) break;
    at = slash + 1;
  }
  return json::Encode(json::Members{{"segments", json::Encode(segments)}});
}

// read's path forms, as the internal call each one reads.
auto ReadCall(const json::Members& args) -> std::pair<std::string, json::Members> {
  const auto path = json::Text(args, "path");
  const auto rest = [&](std::string_view scheme) {
    return path.substr(scheme.size());
  };
  if (path.starts_with("reference:"))
    return {"reference_read", {{"path", json::Quote(rest("reference:"))}}};
  if (path.starts_with("demo:")) {
    if (rest("demo:").empty()) return {"demo_list", {}};
    return {"demo_read", {{"path", json::Quote(rest("demo:"))}}};
  }
  if (path.starts_with("result:"))
    return {"tool_result_read", {{"call_id", json::Quote(rest("result:"))}}};
  if (path.starts_with("artifact:")) {
    const auto id = rest("artifact:");
    const auto slash = id.find('/');
    if (slash == std::string::npos)
      return {"artifact_list",
              {{"artifact_ids",
                json::Encode(std::vector<std::string>{json::Quote(id)})}}};
    return {"artifact_read",
            {{"artifact_id", json::Quote(id.substr(0, slash))},
             {"member", json::Quote(id.substr(slash + 1))},
             {"limit_bytes", std::to_string(protocol::kMaxLogRangeBytes)}}};
  }
  if (path.starts_with("run:")) {
    auto run = rest("run:");
    if (run.empty()) return {"run_history", {{"limit", "20"}}};
    std::string stream;
    for (const auto* suffix : {".log", ".build"})
      if (run.ends_with(suffix)) {
        stream = std::string_view(suffix) == ".log" ? "output" : "build";
        run.resize(run.size() - std::string_view(suffix).size());
      }
    const auto slash = run.find('/');
    json::Members query{{"run_id", json::Quote(run.substr(0, slash))}};
    if (slash == std::string::npos) {
      if (stream.empty()) return {"run_status", query};
      query["stream"] = json::Quote("journal");
    } else {
      auto card = run.substr(slash + 1);
      if (const auto at = card.find('#'); at != std::string::npos) {
        // #<n>/<side>/<port> reads one value of the record (ToolDispatch).
        const auto number = card.substr(at + 1);
        query["invocation"] = json::Quote(number.substr(0, number.find('/')));
        card.resize(at);
      } else if (stream.empty()) {
        query["follow_latest"] = "true";
      }
      query["card"] = CardPathObject(card);
      if (stream.empty()) return {"run_record", query};
      query["stream"] = json::Quote(stream);
    }
    query["tail"] = "true";
    query["limit_bytes"] = std::to_string(protocol::kMaxLogRangeBytes);
    return {"log_range", query};
  }
  if (path.starts_with('/'))
    return {"attached_folder_read",
            {{"folder", json::Quote("")},
             {"path", json::Quote(path)},
             {"limit_bytes", "1048576"}}};
  return {"project_file_read",
          {{"path", json::Quote(path)}, {"limit_bytes", "1048576"}}};
}
}  // namespace

auto Catalog::ResolveCall(const ToolCall& call, ModelRole role) const
    -> ToolCall {
  if (call.name == "read") {
    auto [name, args] = ReadCall(json::Object(call.arguments));
    return {call.id, name, json::Encode(args)};
  }
  if (call.name == "edit") {
    const auto args = json::Object(call.arguments);
    json::Members edit{{"file_path", json::Get(args, "path", "\"\"")},
                       {"old_string", json::Get(args, "old_string", "\"\"")},
                       {"new_string", json::Get(args, "new_string", "\"\"")}};
    return {call.id, "project_edit",
            json::Encode(json::Members{
                {"edits", json::Encode(std::vector{json::Encode(edit)})}})};
  }
  if (call.name == "run" || call.name == "probe") {
    auto args = json::Object(call.arguments);
    if (const auto card = json::Get(args, "card"); card.starts_with('"'))
      args["card"] = CardPathObject(json::String(card));
    return {call.id, call.name, json::Encode(args)};
  }
  if (call.name != "tools") return call;
  const auto args = json::Object(call.arguments);
  const auto action = json::Text(args, "action");
  if (action.empty()) return call;
  const auto tool = FamilyTool(json::Text(args, "family"), action, role);
  auto arguments = json::Get(args, "arguments", "{}");
  // A Card path written as "outer/inner" where the action
  // takes the CardPath object.
  if (const auto* found = Find(tool); found && arguments.starts_with('{')) {
    auto object = json::Object(arguments);
    const auto properties = json::Object(
        json::Get(json::Object(found->spec.input_schema), "properties", "{}"));
    const auto card = json::Get(object, "card");
    if (card.starts_with('"') &&
        json::Text(json::Object(json::Get(properties, "card", "{}")), "type") ==
            "object") {
      object["card"] = CardPathObject(json::String(card));
      arguments = json::Encode(object);
    }
  }
  return {call.id, tool, arguments};
}

auto Catalog::ModelSpecs(ModelRole role, bool can_delegate) const
    -> std::vector<ToolSpec> {
  const auto all = AllSpecs();
  std::vector<ToolSpec> result;
  for (const auto* entry : *SharedCatalog().modelTools()->core()) {
    const auto name = entry->str();
    if (!Allows(name, role) || (name == "delegate" && !can_delegate)) continue;
    const auto found =
        std::find_if(all.begin(), all.end(),
                     [&](const auto& tool) { return tool.name == name; });
    if (found == all.end())
      throw std::runtime_error("Unknown core tool: " + name);
    result.push_back(*found);
  }
  std::vector<std::string> families;
  std::string family_index;
  for (const auto& [family, actions] : Families()) {
    (void)actions;
    const auto specs = FamilySpecs(family, role);
    if (specs.empty()) continue;
    families.push_back(json::Quote(family));
    if (!family_index.empty()) family_index += ' ';
    family_index += family + "(";
    for (size_t i = 0; i < specs.size(); ++i) {
      if (i) family_index += ',';
      family_index += specs[i].name;
    }
    family_index += ")";
  }
  const auto schema = json::Encode(json::Members{
      {"type", json::Quote("object")},
      {"additionalProperties", "false"},
      {"required", R"(["family"])"},
      {"properties",
       json::Encode(json::Members{
           {"family",
            json::Encode(json::Members{{"type", json::Quote("string")},
                                       {"enum", json::Encode(families)}})},
           {"action", R"({"type":"string"})"},
           {"arguments",
            R"({"type":"object","additionalProperties":true})"}})}});
  const ToolSpec index{
      "tools",
      "Call grouped actions (omit action for schemas): " + family_index,
      schema};
  if (!families.empty()) result.push_back(index);
  if (role == ModelRole::Guide)
    for (const auto& tool : all)
      if (tool.name == "guide_show") result.push_back(tool);
  return result;
}

auto Catalog::Offered(std::string_view name, ModelRole role) const -> bool {
  return std::ranges::any_of(ModelSpecs(role, true), [&](const ToolSpec& spec) {
    return spec.name == name;
  });
}

auto Catalog::Find(std::string_view name) const -> const CatalogTool* {
  auto found =
      std::find_if(tools_.begin(), tools_.end(),
                   [&](const auto& tool) { return tool.spec.name == name; });
  return found == tools_.end() ? nullptr : &*found;
}

auto Catalog::Request(std::string_view name, std::string_view arguments,
                      uint64_t id) const -> std::string {
  const auto* tool = Find(name);
  if (!tool) throw std::runtime_error("unknown project operation");
  return tool->host ? HostRequest(name, arguments, id)
                    : EncodeProjectRequest(name, arguments, id);
}

auto IsReadOnlyProjectRequest(std::string_view name) -> bool {
  // Some internal requests are absent from the catalog, and some mutations
  // (such as cancelling a run) do not allocate an operation ID.
  constexpr std::string_view reads[] = {
      "project_inspect", "project_validate", "operation_get", "project_file_list",
      "project_file_stat", "project_file_read", "run_plan", "run_status",
      "run_history", "run_invocations", "run_record", "run_value_read",
      "artifact_list", "artifact_read", "log_range", "input_types", "output_types",
      "version_graph", "version_canvas", "version_diff", "version_comments", "version_source",
      "version_note", "nix_path_lock_source", "rewrite_param_literal", "run_latest_invocations",
      "project_cache_usage", "project_host_requirements", "project_activity",
      "run_definition_paths", "card_view_read", "run_view_pictures",
      "run_view_picture_read", "run_checkpoints", "card_dependencies"};
  return std::ranges::contains(reads, name);
}

auto EncodeProjectRequest(std::string_view name, std::string_view arguments,
                          uint64_t id) -> std::string {
  const auto* requests =
      Schema().enums()->LookupByKey((Namespace() + "RequestPayload").c_str());
  const auto found = std::find_if(
      requests->values()->begin(), requests->values()->end(),
      [&](const auto* value) {
        return value->value() && Name(value->name()->str()) == name;
      });
  if (found == requests->values()->end())
    throw std::runtime_error("unknown project operation");
  const auto tag = (*found)->value();
  const auto& object =
      *Schema().objects()->Get((*found)->union_type()->index());
  F::FlatBufferBuilder builder;
  Dom input;
  if (const auto error = input.assign(arguments))
    throw host::Failure(
        FailureCode::invalid_request,
        std::string(name) + ": " + schema::detail::describe(error));
  const auto value = WriteTable(builder, object, input, name);
  namespace H = Tsugumi::Host;
  namespace R = Tsugumi::RPC;
  if (host_schema) {
    const auto request =
        H::CreateRequest(builder, static_cast<H::RequestPayload>(tag), value);
    H::FinishMessageBuffer(
        builder,
        H::CreateMessage(builder, id, H::Payload::Request, request.Union()));
  } else {
    const auto request =
        R::CreateRequest(builder, static_cast<R::RequestPayload>(tag), value);
    R::FinishMessageBuffer(
        builder,
        R::CreateMessage(builder, id, R::Payload::Request, request.Union()));
  }
  return {reinterpret_cast<const char*>(builder.GetBufferPointer()),
          builder.GetSize()};
}

auto Catalog::HostRequest(std::string_view name, std::string_view arguments,
                          uint64_t id) const -> std::string {
  SchemaScope scope(true);
  return EncodeProjectRequest(name, arguments, id);
}
auto Catalog::HostReply(std::string_view bytes) const -> std::string {
  SchemaScope scope(true);
  return Reply(bytes);
}
auto Catalog::Reply(std::string_view bytes) const -> std::string {
  namespace H = Tsugumi::Host;
  namespace R = Tsugumi::RPC;
  const auto encode = [&](const auto* reply) {
    if (!reply || !reply->value())
      throw std::runtime_error("Missing RPC reply");
    const auto* tags =
        Schema().enums()->LookupByKey((Namespace() + "ReplyPayload").c_str());
    const auto* tag =
        tags->values()->LookupByKey(static_cast<int64_t>(reply->value_type()));
    if (!tag) throw std::runtime_error("Unknown RPC reply");
    return json::Encode(json::Members{
        {"reply", json::Quote(tag->name()->string_view())},
        {"value",
         ReadTable(*Schema().objects()->Get(tag->union_type()->index()),
                   *static_cast<const F::Table*>(reply->value()))}});
  };
  F::Verifier verifier(reinterpret_cast<const uint8_t*>(bytes.data()),
                       bytes.size());
  if (host_schema && H::VerifyMessageBuffer(verifier))
    return encode(H::GetMessage(bytes.data())->payload_as_Reply());
  if (!host_schema && R::VerifyMessageBuffer(verifier))
    return encode(R::GetMessage(bytes.data())->payload_as_Reply());
  throw std::runtime_error("Invalid RPC reply");
}

}  // namespace tsugumi::agent
