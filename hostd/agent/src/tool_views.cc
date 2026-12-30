#include "agent/tool_views.hh"

#include <flatbuffers/idl.h>
#include <flatbuffers/reflection.h>

#include <algorithm>
#include <cmath>
#include <expected>
#include <map>
#include <optional>
#include <set>

#include "agent/lenient_json.hh"
#include "agent/tool_images.hh"
#include "host/agent_policy.hh"
#include "host/save.hh"

namespace tsugumi::agent {
auto ToolFailure(FailureCode kind, const std::string& message) -> std::string {
  return json::Encode(json::Members{
      {"reply", json::Quote("Failure")},
      {"value", json::Encode(json::Members{
                    {"kind", json::Quote(host::FailureName(kind))},
                    {"diagnostic", json::Quote(message)},
                    {"args", "[]"}})}});
}

auto ToolOutput(std::string_view raw, bool error,
                std::vector<std::string> resources) -> ToolResult {
  auto split = SplitToolImages(raw);
  split.text = host::AgentReferences(split.text);
  return {std::move(split.text), error, std::move(split.images),
          std::move(resources)};
}

namespace {
// What these views read is the core's reply: it is read as JSON directly.

auto CardName(const std::string& card) -> std::string {
  std::string out;
  for (const auto& segment :
       json::Array(json::Get(json::Object(card), "segments", "[]")))
    out += (out.empty() ? "" : "/") + json::String(segment);
  return out;
}

// Add navigation only to the bounded pages the caller can see. A whole
// graph's latest-invocation snapshot can contain thousands of rows.
void LinkInvocations(json::Members& page, const char* field,
                     const std::string& run) {
  if (!page.contains(field) || run.empty()) return;
  auto rows = json::Array(page.at(field));
  for (auto& raw : rows) {
    auto row = json::Object(raw);
    const auto n = json::Get(row, "invocation");
    if (n == "null") continue;
    const auto path = "run:" + run + "/" + CardName(row.at("card")) + "#" +
                      json::String(n, n);
    row["read_path"] = json::Quote(path);
    if (row.contains("log_stream"))
      row["log_path"] = json::Quote(
          path + (json::Text(row, "log_stream") == "build" ? ".build" : ".log"));
    raw = json::Encode(row);
  }
  page[field] = json::Encode(rows);
}

// A decoded value longer than this shows its beginning in a run record; read
// takes the whole value by lines (RecordValueRead).
constexpr size_t kValueBytes = 4096;

auto DecodeValue(const std::string& schema, const std::string& root,
                 const std::string& bytes, int indent = -1)
    -> std::expected<std::string, std::string> {
  const auto* schema_data = reinterpret_cast<const uint8_t*>(schema.data());
  flatbuffers::Verifier verifier(schema_data, schema.size());
  if (!reflection::VerifySchemaBuffer(verifier))
    return std::unexpected("invalid schema");
  const auto* reflected = reflection::GetSchema(schema_data);
  const auto* object = reflected->objects()->LookupByKey(root.c_str());
  if (!object) return std::unexpected("the schema has no " + root);
  const auto* data = reinterpret_cast<const uint8_t*>(bytes.data());
  if (!flatbuffers::Verify(*reflected, *object, data, bytes.size()))
    return std::unexpected("the bytes are not a valid " + root);
  flatbuffers::Parser parser;
  parser.opts.strict_json = true;
  parser.opts.output_default_scalars_in_json = true;
  parser.opts.indent_step = indent;
  if (!parser.Deserialize(schema_data, schema.size()) ||
      !parser.SetRootType(root.c_str()))
    return std::unexpected(parser.error_.empty() ? "cannot load the schema"
                                                 : parser.error_);
  std::string text;
  if (const auto* failed = flatbuffers::GenerateText(parser, data, &text))
    return std::unexpected(failed);
  return text;
}

// A value (inline_bytes) or a port (schema only): the binary schema is of no
// use to a model, the decoded value is.
auto ReadableValue(json::Members value) -> std::string {
  const auto inline_bytes = json::Get(value, "inline_bytes");
  if (inline_bytes != "null") {
    std::expected<std::string, std::string> decoded;
    try {
      decoded = DecodeValue(host::DecodeSourceBytes(value.at("schema_bfbs")),
                            json::Text(value, "root_type"),
                            host::DecodeSourceBytes(inline_bytes));
    } catch (const std::exception& e) {
      decoded = std::unexpected(e.what());
    }
    // GenerateText writes nan and inf as they are, which JSON has not.
    if (decoded && LenientObject(*decoded)) {
      value["value"] = *std::move(decoded);
      value.erase("inline_bytes");
    } else {
      value["decode_error"] =
          json::Quote(decoded ? "not JSON" : decoded.error());
    }
  } else if (json::Get(value, "content_hash") != "null" &&
             !value.contains("value_note") && !value.contains("read")) {
    value["value_note"] = json::Quote("Value is not inline.");
  }
  value.erase("schema_bfbs");
  value.erase("content_hash");
  return json::Encode(value);
}

auto Walk(const std::string& raw) -> std::string {
  if (raw.starts_with('[')) {
    auto items = json::Array(raw);
    for (auto& item : items) item = Walk(item);
    return json::Encode(items);
  }
  if (!raw.starts_with('{')) return raw;
  auto object = json::Object(raw);
  if (object.contains("schema_bfbs") && object.contains("root_type"))
    return ReadableValue(std::move(object));
  for (auto& [key, value] : object) value = Walk(value);
  return json::Encode(object);
}

auto PortList(const std::string& raw) -> std::string {
  std::vector<std::string> out;
  for (const auto& item : json::Array(raw)) {
    const auto port = json::Object(item);
    auto text = json::Text(port, "name");
    if (const auto type = json::Text(port, "root_type"); !type.empty())
      text += ": " + type;
    out.push_back(json::Quote(text));
  }
  return json::Encode(out);
}

auto FrontMatter(const std::string& readme, std::string_view field)
    -> std::string {
  if (!readme.starts_with("---\n")) return {};
  const auto end = readme.find("\n---", 3);
  if (end == std::string::npos) return {};
  const auto head = readme.substr(3, end - 3);  // starts with a newline
  const auto key = "\n" + std::string(field) + ":";
  const auto at = head.find(key);
  if (at == std::string::npos) return {};
  auto line = head.substr(at + key.size());
  line = line.substr(0, line.find('\n'));
  const auto first = line.find_first_not_of(' ');
  return first == std::string::npos ? std::string{} : line.substr(first);
}

// One resolved Card: its ports, params and diagnostics.
auto CardSummary(const json::Members& resolved,
                 const json::Members* definition) -> std::string {
  json::Members card{{"card", json::Quote(CardName(json::Get(resolved, "card")))}};
  if (definition) {
    if (definition->contains("card_json"))
      card["type"] = json::Get(
          json::Object(json::Text(*definition, "card_json")), "type", "null");
    const auto readme = json::Text(*definition, "readme");
    for (const auto* field : {"title", "description"})
      if (auto text = FrontMatter(readme, field); !text.empty())
        card[field] = json::Quote(text);
  }
  card["inputs"] = PortList(json::Get(resolved, "inputs", "[]"));
  card["outputs"] = PortList(json::Get(resolved, "outputs", "[]"));
  json::Members params;
  for (const auto& item : json::Array(json::Get(resolved, "parameters", "[]"))) {
    const auto param = json::Object(item);
    params[json::Text(param, "name")] = json::Get(param, "value");
  }
  if (!params.empty()) card["params"] = json::Encode(params);
  if (const auto diagnostics = json::Get(resolved, "diagnostics", "[]");
      !json::Array(diagnostics).empty())
    card["diagnostics"] = diagnostics;
  return json::Encode(card);
}

auto WireEnd(const std::string& raw) -> std::string {
  const auto end = json::Object(raw);
  const auto port = json::Text(end, "port");
  return json::Text(end, "card") + (port.empty() ? "" : "." + port);
}

auto RunSummary(const std::string& raw) -> std::string {
  const auto run = json::Object(raw);
  json::Members out;
  for (const auto* field : {"run_id", "state", "failure", "commit"})
    if (const auto value = json::Get(run, field); value != "null" && value != "\"\"")
      out[field] = value;
  for (const auto* field : {"partial_run", "uses_partial_result"})
    if (json::Bool(json::Get(run, field))) out[field] = "true";
  return json::Encode(out);
}

}  // namespace

auto DecodeRecordedValues(std::string reply) -> std::string {
  if (!reply.contains("\"schema_bfbs\"")) return reply;
  return Walk(reply);
}

auto InspectSummary(const json::Members& snapshot,
                    const std::set<std::string>& sections) -> json::Members {
  const auto wanted = [&](std::string_view section) {
    return sections.empty() ? section != "layout" && section != "definitions"
                            : sections.contains(std::string(section));
  };
  json::Members out;
  for (const auto* field : {"project_id", "rev", "execution_rev"})
    out[field] = json::Get(snapshot, field);
  {
    auto project = json::Object(json::Text(snapshot, "project_json"));
    const auto canvas = json::Object(json::Get(project, "canvas", "{}"));
    std::vector<std::string> wires;
    for (const auto& raw : json::Array(json::Get(canvas, "connections", "[]"))) {
      const auto wire = json::Object(raw);
      wires.push_back(json::Quote(WireEnd(json::Get(wire, "from")) + " -> " +
                                  WireEnd(json::Get(wire, "to"))));
    }
    project.erase("canvas");
    if (wanted("settings")) out["settings"] = json::Encode(project);
    if (wanted("wires")) out["wires"] = json::Encode(wires);
  }
  std::map<std::string, json::Members> definitions;
  for (const auto& raw : json::Array(json::Get(snapshot, "definitions", "[]"))) {
    auto definition = json::Object(raw);
    definitions[json::Text(definition, "id")] = std::move(definition);
  }
  if (wanted("cards")) {
    std::vector<std::string> cards;
    std::set<std::string> listed;
    for (const auto& raw : json::Array(json::Get(snapshot, "resolution", "[]"))) {
      const auto resolved = json::Object(raw);
      const auto name = CardName(json::Get(resolved, "card"));
      const auto found = definitions.find(name);
      cards.push_back(CardSummary(
          resolved, found == definitions.end() ? nullptr : &found->second));
      listed.insert(name);
    }
    for (const auto& [id, definition] : definitions)
      if (!listed.contains(id))
        cards.push_back(CardSummary(
            {{"card", json::Encode(json::Members{
                          {"segments", json::Encode(std::vector<std::string>{
                                           json::Quote(id)})}})}},
            &definition));
    out["cards"] = json::Encode(cards);
  }
  if (wanted("definitions")) {
    // Each definition's _card.json as an object and its README.md text.
    json::Members documents;
    for (const auto& [id, definition] : definitions) {
      json::Members document;
      if (const auto card = json::Text(definition, "card_json"); !card.empty())
        document["card"] = card;
      document["readme"] = json::Get(definition, "readme", "\"\"");
      documents[id] = json::Encode(document);
    }
    out["definitions"] = json::Encode(documents);
  }
  if (wanted("files")) {
    std::vector<std::string> files;
    for (const auto& raw : json::Array(json::Get(snapshot, "sources", "[]")))
      if (const auto source = json::Object(raw);
          json::Get(source, "exists", "true") != "false")
        files.push_back(json::Get(source, "path"));
    out["files"] = json::Encode(files);
  }
  // The layout's bytes: a string when they are text, else base64 in an object.
  const auto layout = json::Get(snapshot, "layout", "\"\"");
  const auto view = layout.starts_with('"') ? json::String(layout) : layout;
  const auto layout_view = view.empty() ? json::Members{} : json::Object(view);
  if (wanted("notes")) {
    // Prefer the saved Card relation; free notes have only a canvas position.
    const auto places = json::Object(json::Get(layout_view, "cards", "{}"));
    std::vector<std::string> notes;
    for (const auto& raw : json::Array(json::Get(layout_view, "notes", "[]"))) {
      const auto place = json::Object(raw);
      json::Members note{{"id", json::Get(place, "id")},
                         {"text", json::Get(place, "text", "\"\"")}};
      const auto x = json::Get(place, "x"), y = json::Get(place, "y");
      if (place.contains("card")) {
        note["near"] = place.at("card");
      } else if (x != "null" && y != "null") {
        const auto nx = std::stod(x), ny = std::stod(y);
        double best = 0;
        std::string near;
        for (const auto& [key, raw_card] : places) {
          const auto card = json::Object(raw_card);
          const auto cx = json::Get(card, "x"), cy = json::Get(card, "y");
          if (cx == "null" || cy == "null") continue;
          const auto d = std::hypot(std::stod(cx) - nx, std::stod(cy) - ny);
          if (near.empty() || d < best) {
            best = d;
            near = key;
          }
        }
        if (!near.empty()) note["near"] = json::Quote(near);
      }
      notes.push_back(json::Encode(note));
    }
    out["notes"] = json::Encode(notes);
  }
  if (wanted("layout")) out["layout"] = json::Encode(layout_view);
  if (wanted("diagnostics"))
    out["diagnostics"] = json::Get(snapshot, "diagnostics", "[]");
  if (wanted("run")) out["run"] = RunSummary(json::Get(snapshot, "run", "{}"));
  return out;
}

auto SaveSummary(const json::Members& save) -> json::Members {
  json::Members out;
  for (const auto& [key, value] : save)
    if (key != "delta" && key != "operation_data") out[key] = value;
  if (json::Get(out, "replayed") != "true") out.erase("replayed");
  if (json::Array(json::Get(out, "comments", "[]")).empty()) out.erase("comments");
  const auto raw_delta = json::Get(save, "delta");
  if (raw_delta == "null") {
    out["changed"] = json::Quote("nothing");
    return out;
  }
  const auto delta = json::Object(raw_delta);
  if (const auto origin = json::Get(delta, "origin"); origin != "null")
    out["origin"] = origin;
  json::Members changed;
  std::set<std::string> touched;
  std::vector<std::string> ids;
  for (const auto& raw : json::Array(json::Get(delta, "definitions_upsert", "[]"))) {
    const auto definition = json::Object(raw);
    ids.push_back(json::Get(definition, "id"));
    touched.insert(json::Text(definition, "id"));
  }
  if (!ids.empty()) changed["definitions"] = json::Encode(ids);
  std::vector<std::string> paths;
  for (const auto& raw : json::Array(json::Get(delta, "sources_upsert", "[]"))) {
    const auto path = json::Text(json::Object(raw), "path");
    paths.push_back(json::Quote(path));
    for (const auto* prefix : {"definitions/", "externals/"})
      if (path.starts_with(prefix)) {
        const auto rest = path.substr(std::string_view(prefix).size());
        touched.insert(rest.substr(0, rest.find('/')));
      }
  }
  if (!paths.empty()) changed["sources"] = json::Encode(paths);
  for (const auto* field : {"definitions_removed", "sources_removed"})
    if (const auto removed = json::Get(delta, field, "[]");
        !json::Array(removed).empty())
      changed[field] = removed;
  if (json::Get(delta, "project_json") != "null")
    changed["tsugumi.json"] = "true";
  if (json::Bool(json::Get(delta, "layout_changed"))) changed["layout"] = "true";
  out["changed"] = changed.empty() ? json::Quote("nothing") : json::Encode(changed);
  auto diagnostics = json::Array(json::Get(delta, "diagnostics", "[]"));
  std::vector<std::string> cards;
  for (const auto& raw : json::Array(json::Get(delta, "resolution", "[]"))) {
    const auto resolved = json::Object(raw);
    const auto name = CardName(json::Get(resolved, "card"));
    for (const auto& item : json::Array(json::Get(resolved, "diagnostics", "[]"))) {
      auto diagnostic = json::Object(item);
      diagnostic["card"] = json::Quote(name);
      diagnostics.push_back(json::Encode(diagnostic));
    }
    if (touched.contains(name.substr(0, name.find('/'))))
      cards.push_back(CardSummary(resolved, nullptr));
  }
  out["diagnostics"] = json::Encode(diagnostics);
  if (!cards.empty()) out["cards"] = json::Encode(cards);
  return out;
}

auto RecordValueRead(std::string_view path)
    -> std::optional<std::pair<std::string, std::string>> {
  if (!path.starts_with("run:")) return std::nullopt;
  const auto hash = path.find('#');
  if (hash == std::string_view::npos) return std::nullopt;
  const auto slash = path.find('/', hash);
  if (slash == std::string_view::npos) return std::nullopt;
  const auto rest = path.substr(slash + 1);
  const auto split = rest.find('/');
  if (split == std::string_view::npos) return std::pair{std::string(rest), std::string()};
  return std::pair{std::string(rest.substr(0, split)), std::string(rest.substr(split + 1))};
}

auto RecordValueText(std::string_view reply, const std::string& side,
                     const std::string& port)
    -> std::expected<std::string, std::string> {
  if (side != "input" && side != "output")
    return std::unexpected("The side is input or output, not " + side);
  const auto record = json::Object(json::Get(
      json::Object(json::Get(json::Object(reply), "value", "{}")), "record", "{}"));
  for (const auto& raw : json::Array(json::Get(record, side + "s", "[]"))) {
    auto value = json::Object(raw);
    if (json::Text(value, "name") != port) continue;
    if (json::Get(value, "inline_bytes") == "null")
      break;
    try {
      return DecodeValue(host::DecodeSourceBytes(value.at("schema_bfbs")),
                         json::Text(value, "root_type"),
                         host::DecodeSourceBytes(value.at("inline_bytes")), 2);
    } catch (const std::exception& error) {
      return std::unexpected(std::string(error.what()));
    }
  }
  return std::unexpected("The record holds no value for " + side + " " + port);
}

auto ModelView(std::string_view tool, const json::Members& arguments,
               std::string text, bool can_read_values) -> std::string {
  // A tool's text is the core's reply, or prose from the host or a failure.
  auto envelope = LenientObject(text);
  if (!envelope) return text;
  if (!envelope->contains("reply")) return DecodeRecordedValues(std::move(text));
  const auto reply = json::Text(*envelope, "reply");
  auto value = json::Object(json::Get(*envelope, "value", "{}"));
  if (tool == "project_inspect" && reply == "ProjectSnapshot") {
    std::set<std::string> sections;
    for (const auto& raw : json::Array(json::Get(arguments, "sections", "[]")))
      sections.insert(json::String(raw));
    value = InspectSummary(value, sections);
  }
  else if (reply == "SaveResult")
    value = SaveSummary(value);
  if (const auto save = json::Get(value, "save"); save != "null")
    value["save"] = json::Encode(SaveSummary(json::Object(save)));
  if (reply == "RunPage") {
    auto runs = json::Array(json::Get(value, "runs", "[]"));
    for (auto& raw : runs) {
      auto row = json::Object(raw);
      const auto id = json::Text(json::Object(row.at("status")), "run_id");
      row["read_path"] = json::Quote("run:" + id);
      raw = json::Encode(row);
    }
    value["runs"] = json::Encode(runs);
  } else if (reply == "InvocationPage" && tool == "run_invocations") {
    LinkInvocations(value, "records", json::Text(arguments, "run_id"));
  } else if (reply == "RunAccepted" || reply == "RunStatus") {
    const auto id = reply == "RunAccepted"
                        ? json::Text(json::Object(json::Get(value, "run", "{}")), "run_id")
                        : json::Text(value, "run_id");
    LinkInvocations(*envelope, "finished_cards", id);
    LinkInvocations(*envelope, "failed_cards", id);
  }
  if (reply == "RecordResult" && value.contains("record")) {
    auto record = json::Object(value.at("record"));
    const auto summary = json::Object(json::Get(record, "summary", "{}"));
    const auto run_id = json::Get(summary, "run_id", json::Get(arguments, "run_id"));
    const auto card = json::Get(summary, "card", json::Get(arguments, "card"));
    const auto invocation =
        json::Get(summary, "invocation", json::Get(value, "selected_invocation"));
    for (const auto* field : {"inputs", "outputs"}) {
      if (!record.contains(field)) continue;
      const std::string side = std::string_view(field) == "inputs" ? "input" : "output";
      auto ports = json::Array(record.at(field));
      for (auto& raw : ports) {
        auto port = json::Object(raw);
        if (json::Get(port, "inline_bytes") != "null") {
          // A large value: its beginning, and the read that pages all of it.
          port = json::Object(ReadableValue(std::move(port)));
          const auto decoded = json::Get(port, "value");
          if (decoded.size() <= kValueBytes || invocation == "null") {
            raw = json::Encode(port);
            continue;
          }
          auto head = kValueBytes;
          while (head && (static_cast<unsigned char>(decoded[head]) & 0xc0) == 0x80)
            --head;
          const auto path = "run:" + json::String(run_id, run_id) + "/" + CardName(card) +
                            "#" + json::String(invocation, invocation) + "/" + side + "/" +
                            json::Text(port, "name");
          port.erase("value");
          port["value_head"] = json::Quote(decoded.substr(0, head));
          port["value_note"] = json::Quote(
              "The first " + std::to_string(head) + " of " + std::to_string(decoded.size()) +
              " bytes of the decoded value; read " +
              json::Encode(json::Members{{"path", json::Quote(path)}}) +
              " gives all of it by lines.");
          raw = json::Encode(port);
          continue;
        }
        if (!can_read_values || json::Get(port, "content_hash") == "null") continue;
        json::Members query{{"run_id", run_id},
                            {"card", card},
                            {"side", json::Quote(side)},
                            {"port", port.at("name")}};
        if (invocation == "null") {
          port["value_note"] = json::Quote("The runs family's invocations action lists the invocation numbers.");
        } else {
          query["invocation"] = invocation;
          port["read"] = json::Encode(json::Members{
              {"tool", json::Quote("tools")},
              {"arguments", json::Encode(json::Members{
                  {"family", json::Quote("runs")}, {"action", json::Quote("value")},
                  {"arguments", json::Encode(query)}})}});
        }
        raw = json::Encode(port);
      }
      record[field] = json::Encode(ports);
    }
    value["record"] = json::Encode(record);
  }
  // A run accepted without a wait still goes on: say so and how to wait.
  if (tool == "run" && reply == "RunAccepted" &&
      !envelope->contains("still_running")) {
    const auto state =
        json::Text(json::Object(json::Get(value, "run", "{}")), "state");
    if (state == "queued" || state == "preparing" || state == "running" ||
        state == "cancelling")
      (*envelope)["still_running"] = "true";
  }
  if (json::Get(*envelope, "still_running") == "true") {
    const auto status = tool == "run"
                            ? json::Object(json::Get(value, "run", "{}"))
                            : value;
    (*envelope)["continue"] = json::Encode(json::Members{
        {"tool", json::Quote("run_status")},
        {"arguments",
         json::Encode(json::Members{
             {"run_id", json::Get(status, "run_id")},
             {"wait_seconds", "300"}})}});
  }
  (*envelope)["value"] = json::Encode(value);
  return DecodeRecordedValues(json::Encode(*envelope));
}

}  // namespace tsugumi::agent
