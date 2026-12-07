#include "host/project_operations.hh"

#include <algorithm>
#include <cmath>
#include <limits>
#include <map>
#include <set>

#include "agent/provider.hh"
#include "agent/save_policy.hh"
#include "host/document_edits.hh"
#include "host/failure.hh"
#include "host/layout_file.hh"
#include "host/layout_service.hh"
#include "host/projects.hh"
#include "host/templates.hh"
#include "tsugumi/document/document.hh"
#include "tsugumi/document/graph.hh"
#include "tsugumi/util/crypto.hh"
#include "tsugumi/util/fs.hh"

namespace tsugumi::host {
namespace {
namespace H = Tsugumi::Host;
namespace json = ::tsugumi::json;
auto Value(const OperationReply& reply) -> json::Members {
  const auto envelope = json::Object(reply.json);
  const auto value = json::Object(json::Get(envelope, "value", "{}"));
  if (json::Text(envelope, "reply") == "Failure")
    throw Failure(host::FailureCodeNamed(json::Text(value, "kind")),
                  json::Text(value, "diagnostic"));
  return value;
}
auto DecodeFilePageBytes(const std::string& value) -> std::string {
  if (value.starts_with('"')) return json::String(value);
  std::string decoded;
  if (!crypto::base64_decode(json::Text(json::Object(value), "base64"),
                             decoded))
    throw Failure(FailureCode::invalid_request, "invalid file bytes");
  return decoded;
}

auto Prefix(const std::string& path) -> std::string {
  if (path.empty()) return {};
  if (!fs::valid_relative_path(path) ||
      !IsExternalDocument(path + "/tsugumi.json", "tsugumi.json"))
    throw Failure(FailureCode::invalid_path,
                  "project_path must name an external project");
  return path + '/';
}
auto ReadLayouts(TemplateFiles files) -> TemplateFiles {
  std::map<std::string, LayoutFiles> layouts;
  std::erase_if(files, [&](const auto& entry) {
    const auto& [path, bytes] = entry;
    if (path == "layout.bin" || IsExternalDocument(path, "layout.bin")) {
      layouts[path.substr(0, path.size() - 10)].layout = bytes;
      return true;
    }
    if (!Document::is_note_file(path)) return false;
    const auto prefix = path.substr(0, path.rfind("notes/"));
    if (const auto id = NoteId(prefix, path))
      layouts[prefix].notes[*id] = bytes;
    return true;
  });
  for (const auto& [prefix, layout] : layouts)
    files.emplace(prefix + "layout.bin",
                  LayoutView(layout.layout, layout.notes));
  return files;
}
// Read only the selected definition and, for a subgraph, its contained project.
auto ReadVersionCard(const std::string& commit, const std::string& id,
                     const OperationCall& call,
                     const std::function<void(const std::string&)>& authorize)
    -> TemplateFiles {
  TemplateFiles files{{"tsugumi.json", "{}"}};
  const auto read = [&](const std::string& path, uint64_t offset = 0) {
    return Value(call("version_source", {{"commit", json::Quote(commit)},
                                         {"path", json::Quote(path)},
                                         {"offset", std::to_string(offset)}}));
  };
  size_t total = 0;
  const auto directory = [&](const std::string& path) {
    if (authorize) authorize(path);
    const auto listing = read(path);
    if (!listing.contains("entries"))
      throw Failure(FailureCode::invalid_path,
                    "Expected a version directory: " + path);
    for (const auto& entry : json::Array(listing.at("entries"))) {
      const auto file = json::Text(json::Object(entry), "path");
      if (authorize) authorize(file);
      // Copy source blobs by reference in the save. Only structural documents
      // need to reach the host to remap the Card and its contained canvas.
      auto& bytes = files[file];
      if (files.size() > 65536)
        throw Failure(FailureCode::project_too_large,
                      "The Card exceeds the import limit");
      if (!Document::is_document_file(file) &&
          !Document::is_external_document_file(file) &&
          !Document::is_note_file(file))
        continue;
      for (;;) {
        const auto page = read(file, bytes.size());
        const auto chunk = DecodeFilePageBytes(page.at("bytes"));
        total += chunk.size();
        if (total > (64u << 20))
          throw Failure(FailureCode::project_too_large,
                        "The Card exceeds the import limit");
        bytes += chunk;
        if (json::Bool(json::Get(page, "eof"))) break;
        if (chunk.empty())
          throw Failure(FailureCode::unavailable,
                        "Incomplete version file: " + file);
      }
    }
  };
  const auto definition = "definitions/" + id;
  directory(definition);
  const auto card = files.find(definition + "/_card.json");
  if (card == files.end())
    throw Failure(FailureCode::not_found, "Card not found: " + id);
  if (json::Text(json::Object(card->second), "type") == "subgraph")
    directory("externals/" + id);
  return ReadLayouts(std::move(files));
}

auto Intent(const H::ProjectOperateRequestT& operation,
            const std::string& origin) -> std::string {
  auto semantic = operation;
  semantic.op_id.clear();
  flatbuffers::FlatBufferBuilder builder;
  builder.Finish(H::ProjectOperateRequest::Pack(builder, &semantic));
  crypto::Sha256 hash;
  hash.update(origin + '\n');
  hash.update(builder.GetBufferPointer(), builder.GetSize());
  return hash.finish_hex();
}
auto NixPath(std::string_view document) -> json::Members {
  json::Members entries;
  for (const auto& raw :
       json::Array(json::Get(json::Object(document), "nixPath", "[]")))
    entries.emplace(json::Text(json::Object(raw), "name"), raw);
  return entries;
}

// A name that cannot be locked keeps its previous entry and its failure.
using LockFailures = std::vector<std::pair<std::string, Failure>>;

auto LockFailureText(const LockFailures& failures) -> std::string {
  std::string text;
  for (const auto& [name, failure] : failures)
    text += (text.empty() ? "" : "\n") + std::string("nixPath ") +
            json::Quote(name) + ": " + failure.what();
  return text;
}

// Each name resolves on its own: the entries that resolved are written even
// when others fail, and every failure is reported with its name.
auto UpdatedLock(const std::string& path, const std::string& project,
                 const std::optional<std::string>& old, const std::string& name,
                 const OperationCall& call, LockFailures& failures)
    -> std::string {
  const auto declarations = NixPath(project);
  if (!name.empty() && !declarations.contains(name))
    throw Failure(FailureCode::not_found, "Undeclared nixPath name " + name);
  std::map<std::string, std::string> locked;
  if (old) {
    for (auto& raw : json::Array(json::Object(*old).at("entries"))) {
      const auto key = json::Text(json::Object(raw), "name");
      if (declarations.contains(key)) locked.emplace(key, std::move(raw));
    }
  }
  size_t resolved = 0;
  for (const auto& [key, entry] : declarations) {
    if (!name.empty() && name != key) continue;
    // An explicit update re-resolves the URL even when it is unchanged.
    const auto url = json::Object(entry).at("url");
    try {
      auto source = Value(call("nix_path_lock_source", {{"url", url}}));
      source.emplace("name", json::Quote(key));
      source.emplace("url", url);
      locked[key] = json::Encode(source);
      ++resolved;
    } catch (const Failure& failure) {
      failures.emplace_back(key, failure);
    }
  }
  if (resolved == 0 && !failures.empty())
    throw Failure(failures.front().second.code, LockFailureText(failures));
  std::vector<std::string> entries;
  for (auto& [_, entry] : locked) entries.push_back(std::move(entry));
  return parse_project_lock(path, "{\"entries\":" + json::Encode(entries) + "}")
      .text;
}

// Expand transformations into guarded file edits against this inspection only.
auto Prepare(const H::ProjectOperationBodyUnion& body, const SaveBase& base,
             const EditFileRead& read,
             const std::function<void(const std::string&)>& authorize,
             const OperationContext& context, const OperationCall& call,
             LockFailures& lock_failures) -> SavePlan {
  if (const auto* edits = body.AsProjectEdits())
    return PrepareProjectEdits(*edits, base, read, authorize);
  if (const auto* replacement = body.AsProjectReplaceDocuments()) {
    if (replacement->expected_rev != base.revision)
      throw Failure(FailureCode::revision_conflict,
                    "Raw document revision changed; reload before applying");
    H::ProjectEditsT edits;
    for (const auto& document : replacement->documents) {
      if (authorize) authorize(document->path);
      const auto old = base.files.contains(document->path)
                           ? std::optional(base.files.at(document->path))
                           : read(document->path);
      auto entry = std::make_unique<H::ProjectEditT>();
      if (document->present) {
        H::ProjectFilePutT put;
        put.file_path = document->path;
        put.expect_missing = !old;
        if (old) put.expected_hash = crypto::sha256_hex(*old);
        // A README.md is Markdown, given as a JSON string.
        const auto bytes = document->path.ends_with("/README.md")
                               ? json::String(document->json)
                               : document->json;
        put.bytes.assign(bytes.begin(), bytes.end());
        entry->value.Set(std::move(put));
      } else if (old) {
        H::ProjectFileRemoveT remove;
        remove.file_path = document->path;
        remove.expected_hash = crypto::sha256_hex(*old);
        entry->value.Set(std::move(remove));
      } else
        continue;
      edits.edits.push_back(std::move(entry));
    }
    if (edits.edits.empty()) return NewSavePlan(base.revision);
    return PrepareProjectEdits(edits, base, read, authorize);
  }
  EditFiles staged, originals;
  decltype(SavePlan::transfers) transfers;
  const auto paths = ProjectPaths(base);
  auto original =
      [&](const std::string& path) -> const std::optional<std::string>& {
    if (const auto found = originals.find(path); found != originals.end())
      return found->second;
    if (authorize) authorize(path);
    const auto found = base.files.find(path);
    return originals
        .emplace(path, found == base.files.end() ? read(path)
                                                 : std::optional(found->second))
        .first->second;
  };
  auto get = [&](const std::string& path) -> std::optional<std::string> {
    if (staged.contains(path)) return staged.at(path);
    return original(path);
  };
  auto put = [&](const std::string& path, std::string bytes) {
    staged[path] = std::move(bytes);
  };
  auto remove = [&](const std::string& path) { staged[path] = std::nullopt; };
  auto empty = [&](const std::string& prefix) {
    for (const auto& path : paths)
      if (path.starts_with(prefix))
        throw Failure(FailureCode::value_conflict,
                      "destination already exists: " + path);
    for (const auto& [path, value] : staged)
      if (value && path.starts_with(prefix))
        throw Failure(FailureCode::value_conflict,
                      "destination already exists: " + path);
  };
  auto required = [&](const std::string& path) {
    const auto bytes = get(path);
    if (!bytes) throw Failure(FailureCode::not_found, path);
    return *bytes;
  };
  std::string prefix;
  if (const auto* selection = body.AsProjectSelection())
    prefix = Prefix(selection->project_path);
  else if (const auto* connect = body.AsProjectConnect())
    prefix = Prefix(connect->project_path);
  else if (const auto* subgraph = body.AsProjectMakeSubgraph())
    prefix = Prefix(subgraph->project_path);
  else if (const auto* layout = body.AsProjectLayout())
    prefix = Prefix(layout->project_path);
  else if (const auto* move = body.AsProjectMove())
    prefix = Prefix(move->project_path);
  else if (const auto* copy = body.AsProjectCopy())
    prefix = Prefix(copy->project_path);
  else if (const auto* imported = body.AsProjectImport())
    prefix = Prefix(imported->project_path);
  else if (const auto* create = body.AsProjectCreateCard())
    prefix = Prefix(create->project_path);
  else if (const auto* copy = body.AsProjectTemplateCopy())
    prefix = Prefix(copy->project_path);
  else if (const auto* update = body.AsProjectUpdateNixPathLock())
    prefix = Prefix(update->project_path);
  else if (const auto* parameter = body.AsProjectRewriteParamLiteral()) {
    const auto at_rev = json::Quote(std::to_string(base.revision));
    if (!parameter->expected_rev || *parameter->expected_rev != base.revision)
      throw Failure(FailureCode::revision_conflict,
                    "Card settings revision changed");
    if (!parameter->card || parameter->card->segments.empty())
      throw Failure(FailureCode::invalid_request, "Choose a Card");
    std::vector<std::string> segments;
    for (const auto& segment : parameter->card->segments) {
      if (!valid_name(segment))
        throw Failure(FailureCode::invalid_request, "Invalid Card id");
      segments.push_back(json::Quote(segment));
    }
    const auto card =
        json::Encode(json::Members{{"segments", json::Encode(segments)}});
    const auto rewritten = Value(call(
        "rewrite_param_literal", {{"card", card},
                                  {"name", json::Quote(parameter->name)},
                                  {"literal", json::Quote(parameter->literal)},
                                  {"at_rev", at_rev}}));
    const auto file = json::Text(rewritten, "path");
    if (authorize) authorize(file);
    const auto hash = json::Text(rewritten, "base_hash");
    const auto found = base.sources.find(file);
    if (hash.empty() || found == base.sources.end() ||
        found->second.hash != hash)
      throw Failure(FailureCode::source_changed,
                    file + " changed during the edit");
    const auto replacement = json::Text(rewritten, "text");
    auto plan = NewSavePlan(base.revision);
    if (crypto::sha256_hex(replacement) != hash)
      EditSource(plan, file, hash, replacement);
    return plan;
  } else if (const auto* add = body.AsTemplateAdd()) {
    if (!TemplateName(add->name) || !context.read_template_source)
      throw Failure(FailureCode::invalid_request, "Cannot add this template");
    const auto destination = "templates/" + add->name + '/';
    empty(destination);
    const auto contents = context.read_template_source(*add);
    for (const auto& [path, bytes] : contents.files)
      put(destination + path, bytes);
  } else
    throw Failure(FailureCode::invalid_request, "missing operation body");
  const auto project = required(prefix + "tsugumi.json");
  if (const auto* update = body.AsProjectUpdateNixPathLock()) {
    const auto path = prefix + "tsugumi.lock";
    const auto previous = get(path);
    put(path, UpdatedLock(path, project, previous, update->name, call,
                          lock_failures));
    return ProjectSaveChanges(base, originals, staged, {}, LockWrite::UpdatePins);
  }
  const auto layout_path = prefix + "layout.bin";
  auto read_layout = [&] { return get(layout_path).value_or("{}"); };
  auto read_geometry =
      [&](const std::string& relative) -> std::optional<LayoutFile> {
    const auto bytes = get(prefix + relative);
    if (!bytes) return std::nullopt;
    return LayoutFile{*bytes, {}};
  };
  auto displayed_positions = [&](const std::string& layout) {
    return json::Object(
        json::Get(json::Object(CompleteLayout(project, layout, read_geometry)),
                  "cards", "{}"));
  };
  auto external_tree = [&](const std::string& card) -> std::string {
    const auto raw = get(prefix + "definitions/" + card + "/_card.json");
    if (!raw || json::Text(json::Object(*raw), "type") != "subgraph") return {};
    return prefix + "externals/" + card + '/';
  };
  auto write_position = [&](const std::string& id, const std::string& x,
                            const std::string& y, json::Members entry = {}) {
    auto layout = json::Object(read_layout(), layout_path);
    auto positions = json::Object(json::Get(layout, "cards", "{}"));
    entry["x"] = x;
    entry["y"] = y;
    positions[id] = json::Encode(entry);
    layout["cards"] = json::Encode(positions);
    put(layout_path, json::Encode(layout));
  };
  auto place = [&](const std::string& id, double x, double y,
                   bool automatic = false) {
    if (!valid_name(id))
      throw Failure(FailureCode::invalid_request, "invalid Card id: " + id);
    auto root = json::Object(required(prefix + "tsugumi.json"),
                             prefix + "tsugumi.json");
    auto graph = json::Object(json::Get(root, "canvas", "{}"),
                              prefix + "tsugumi.json.canvas");
    auto cards = json::Array(json::Get(graph, "cards", "[]"),
                             prefix + "tsugumi.json.canvas.cards");
    for (const auto& raw : cards)
      if (json::Text(json::Object(raw), "id") == id)
        throw Failure(FailureCode::value_conflict,
                      "Card already exists: " + id);
    cards.push_back(json::Encode(json::Members{{"id", json::Quote(id)}}));
    graph["cards"] = json::Encode(cards);
    root["canvas"] = json::Encode(graph);
    put(prefix + "tsugumi.json", json::Encode(root));
    auto layout = json::Object(get(prefix + "layout.bin").value_or("{}"),
                               prefix + "layout.bin");
    if (layout.contains("boundaries")) {
      auto entries = json::Object(layout.at("boundaries"),
                                  prefix + "layout.bin.boundaries");
      std::erase_if(entries, [&](const auto& entry) {
        return entry.first == id || entry.first.starts_with(id + '/');
      });
      layout["boundaries"] = json::Encode(entries);
      put(prefix + "layout.bin", json::Encode(layout));
    }
    if (!automatic) write_position(id, std::to_string(x), std::to_string(y));
  };
  // A definition in a document state: {"card": _card.json, "readme":
  // README.md text, "comments": _comments.json}.
  auto definition = [&](const std::string& dir, const std::string& raw) {
    const auto parts = json::Object(raw);
    if (parts.contains("card")) put(dir + "_card.json", parts.at("card"));
    if (parts.contains("readme"))
      put(dir + "README.md", json::String(parts.at("readme")));
    if (parts.contains("comments"))
      put(dir + "_comments.json", parts.at("comments"));
  };
  auto external = [&](const std::string& to, const std::string& raw) {
    const auto state = json::Object(raw);
    put(to + "tsugumi.json", json::Get(state, "project", "{}"));
    put(to + "layout.bin", json::Get(state, "layout", "{}"));
    for (const auto& [id, d] :
         json::Object(json::Get(state, "definitions", "{}")))
      definition(to + "definitions/" + id + '/', d);
  };
  auto link = [&](const std::string& id) {
    const auto dir = prefix + "definitions/" + id + '/';
    put(dir + "_card.json", R"({"type":"subgraph","symbol":"none"})");
    put(dir + "README.md", CardReadme(id));
  };
  auto document_state = [&](const auto& files) {
    auto scope = [&](const std::string& at) {
      json::Members state{{"project", files.at(at + "tsugumi.json")},
                          {"layout", files.contains(at + "layout.bin")
                                         ? files.at(at + "layout.bin")
                                         : "{}"}};
      json::Members definitions;
      for (const auto& [path, bytes] : files) {
        if (!path.starts_with(at + "definitions/")) continue;
        const auto rest = path.substr(at.size() + 12);
        const auto slash = rest.find('/');
        if (slash == std::string::npos ||
            rest.find('/', slash + 1) != std::string::npos)
          continue;
        const auto file = rest.substr(slash + 1), id = rest.substr(0, slash);
        std::string key = file == "_card.json"       ? "card"
                          : file == "README.md"      ? "readme"
                          : file == "_comments.json" ? "comments"
                                                     : "";
        if (key.empty()) continue;
        auto d = json::Object(json::Get(definitions, id, "{}"));
        d[key] = key == "readme" ? json::Quote(bytes) : bytes;
        definitions[id] = json::Encode(d);
      }
      state["definitions"] = json::Encode(definitions);
      return json::Encode(state);
    };
    auto state = json::Object(scope(""));
    json::Members externals;
    for (const auto& [path, ignored] : files) {
      (void)ignored;
      if (IsExternalDocument(path, "tsugumi.json")) {
        const auto at = path.substr(0, path.size() - 12);
        externals[at] = scope(at);
      }
    }
    state["externals"] = json::Encode(externals);
    return json::Encode(state);
  };
  auto copy_wires = [&](const std::vector<std::string>& source_wires,
                        const std::map<std::string, std::string>& copied_ids) {
    auto root = json::Object(required(prefix + "tsugumi.json"),
                             prefix + "tsugumi.json");
    auto graph = json::Object(json::Get(root, "canvas", "{}"),
                              prefix + "tsugumi.json.canvas");
    auto wires = json::Array(json::Get(graph, "connections", "[]"),
                             prefix + "tsugumi.json.canvas.connections");
    for (const auto& raw : source_wires) {
      auto wire = json::Object(raw);
      auto from = json::Object(json::Get(wire, "from", "{}")),
           to = json::Object(json::Get(wire, "to", "{}"));
      const auto f = json::Text(from, "card"), t = json::Text(to, "card");
      if (!copied_ids.contains(f) || !copied_ids.contains(t)) continue;
      from["card"] = json::Quote(copied_ids.at(f));
      to["card"] = json::Quote(copied_ids.at(t));
      wire["from"] = json::Encode(from);
      wire["to"] = json::Encode(to);
      wires.push_back(json::Encode(wire));
    }
    graph["connections"] = json::Encode(wires);
    root["canvas"] = json::Encode(graph);
    put(prefix + "tsugumi.json", json::Encode(root));
  };
  if (const auto* selection = body.AsProjectSelection()) {
    if (selection->action == H::ProjectSelectionAction::Place) {
      for (const auto& id : selection->cards) {
        if (!valid_name(id))
          throw Failure(FailureCode::invalid_request, "Invalid Card id");
        if (!get(prefix + "definitions/" + id + "/_card.json"))
          throw Failure(FailureCode::target_missing, "Definition: " + id);
        place(id, selection->x, selection->y);
      }
    } else {
      const std::set<std::string> ids(selection->cards.begin(),
                                      selection->cards.end());
      for (const auto& id : ids)
        if (!valid_name(id))
          throw Failure(FailureCode::invalid_request, "invalid Card id: " + id);
      auto root = json::Object(project, prefix + "tsugumi.json");
      auto graph = json::Object(json::Get(root, "canvas", "{}"),
                                prefix + "tsugumi.json.canvas");
      auto cards = json::Array(json::Get(graph, "cards", "[]"),
                               prefix + "tsugumi.json.canvas.cards");
      const bool deleting =
          selection->action == H::ProjectSelectionAction::Delete;
      const bool definitions =
          selection->action == H::ProjectSelectionAction::DeleteDefinitions;
      if (definitions) {
        for (const auto& raw : cards)
          if (ids.contains(json::Text(json::Object(raw), "id")))
            throw Failure(FailureCode::value_conflict,
                          "Cannot delete a placed definition");
      }
      if (deleting || definitions) {
        for (const auto& id : ids) {
          const auto dir = prefix + "definitions/" + id + '/';
          std::vector<std::string> roots{dir};
          const auto external = external_tree(id);
          if (!external.empty()) roots.push_back(external);
          for (const auto& path : paths)
            for (const auto& at : roots)
              if (path.starts_with(at)) remove(path);
        }
      }
      if (!definitions) {
        if (deleting) {
          std::erase_if(cards, [&](const auto& raw) {
            return ids.contains(json::Text(json::Object(raw), "id"));
          });
          graph["cards"] = json::Encode(cards);
        }
        auto wires = json::Array(json::Get(graph, "connections", "[]"),
                                 prefix + "tsugumi.json.canvas.connections");
        std::vector<std::string> selected_wires;
        for (const auto& wire : selection->connections)
          selected_wires.push_back(StructuredText(*wire));
        for (const auto& raw : selected_wires) {
          const auto wire = json::Object(raw);
          for (const auto* side : {"from", "to"}) {
            const auto end = json::Object(wire.at(side));
            const auto port = json::Text(end, "port");
            if (!valid_name(json::Text(end, "card")) ||
                (!port.empty() && !valid_name(port)))
              throw Failure(FailureCode::invalid_request,
                            "Invalid wire endpoint");
          }
        }
        std::erase_if(wires, [&](const auto& raw) {
          const auto wire = json::Object(raw);
          const auto from =
              json::Text(json::Object(json::Get(wire, "from", "{}")), "card");
          const auto to =
              json::Text(json::Object(json::Get(wire, "to", "{}")), "card");
          if (deleting) return ids.contains(from) || ids.contains(to);
          if (selection->action == H::ProjectSelectionAction::DisconnectInputs)
            return ids.contains(to);
          if (selection->action == H::ProjectSelectionAction::DisconnectOutputs)
            return ids.contains(from);
          return std::any_of(selected_wires.begin(), selected_wires.end(),
                             [&](const auto& selected) {
                               return DocumentsEqual(raw, selected);
                             });
        });
        graph["connections"] = json::Encode(wires);
        root["canvas"] = json::Encode(graph);
        if (deleting) {
          auto boundary = json::Object(json::Get(root, "boundary", "{}"),
                                       prefix + "tsugumi.json.boundary");
          for (const auto& side : {"inputs", "outputs"}) {
            if (!boundary.contains(side)) continue;
            auto ends = json::Array(boundary.at(side),
                                     prefix + "tsugumi.json.boundary." + side);
            std::erase_if(ends, [&](const auto& item) {
              return ids.contains(
                  json::Text(json::Object(item), "card"));
            });
            boundary[side] = json::Encode(ends);
          }
          if (root.contains("boundary"))
            root["boundary"] = json::Encode(boundary);
          auto layout = json::Object(get(prefix + "layout.bin").value_or("{}"),
                                     prefix + "layout.bin");
          for (const auto& field : {"cards", "boundaries"}) {
            if (!layout.contains(field)) continue;
            auto values =
                json::Object(layout.at(field), prefix + "layout.bin." + field);
            std::erase_if(values, [&](const auto& item) {
              return std::any_of(ids.begin(), ids.end(), [&](const auto& id) {
                return item.first == id || item.first.starts_with(id + '/');
              });
            });
            layout[field] = json::Encode(values);
          }
          if (layout.contains("notes")) {
            auto notes =
                json::Array(layout.at("notes"), prefix + "layout.bin.notes");
            size_t note_index = 0;
            std::erase_if(notes, [&](const auto& raw) {
              const auto id = json::Text(
                  json::Object(raw, prefix + "layout.bin.notes[" +
                                        std::to_string(note_index++) + "]"),
                  "id");
              return std::ranges::contains(selection->notes, id);
            });
            layout["notes"] = json::Encode(notes);
          }
          if (layout.contains("groups")) {
            auto groups =
                json::Array(layout.at("groups"), prefix + "layout.bin.groups");
            size_t group_index = 0;
            for (auto& raw : groups) {
              const auto at = prefix + "layout.bin.groups[" +
                              std::to_string(group_index++) + "]";
              auto group = json::Object(raw, at);
              for (const auto& field : {"cards", "outputs"}) {
                if (!group.contains(field)) continue;
                auto members = json::Array(group.at(field), at + "." + field);
                size_t member_index = 0;
                std::erase_if(members, [&](const auto& member) {
                  return ids.contains(
                      std::string(field) == "cards"
                          ? json::String(member)
                          : json::Text(
                                json::Object(
                                    member, at + ".outputs[" +
                                                std::to_string(member_index++) +
                                                "]"),
                                "card"));
                });
                group[field] = json::Encode(members);
              }
              raw = json::Encode(group);
            }
            layout["groups"] = json::Encode(groups);
          }
          put(prefix + "layout.bin", json::Encode(layout));
        }
        put(prefix + "tsugumi.json", json::Encode(root));
      }
    }
  } else if (const auto* connect = body.AsProjectConnect()) {
    json::Members definitions;
    for (const auto& id : {connect->from_card, connect->to_card}) {
      if (!valid_name(id))
        throw Failure(FailureCode::invalid_request, "Invalid Card id");
      const auto path = prefix + "definitions/" + id + "/_card.json";
      if (base.files.contains(path))
        definitions[id] =
            json::Encode(json::Members{{"card", base.files.at(path)}});
    }
    const auto connected = ConnectDocuments(
        json::Encode(json::Members{{"project", project},
                                   {"definitions", json::Encode(definitions)}}),
        connect->from_card, connect->from_port, connect->to_card,
        connect->to_port);
    put(prefix + "tsugumi.json", json::Object(connected).at("project"));
  } else if (const auto* create = body.AsProjectCreateCard()) {
    auto files = BuiltinCard(create->kind, create->id);
    empty(prefix + "definitions/" + create->id + '/');
    const auto dir = prefix + "definitions/" + create->id + '/';
    for (const auto& [path, bytes] : files) put(dir + path, bytes);
    place(create->id, create->x, create->y, create->automatic_placement);
  } else if (const auto* copy = body.AsProjectTemplateCopy()) {
    if (!TemplateName(copy->name) || !std::isfinite(copy->x) ||
        !std::isfinite(copy->y))
      throw Failure(FailureCode::invalid_request,
                    "Invalid template selection or position");
    DocumentTemplate contents;
    if (copy->store == H::TemplateStore::Host) {
      contents =
          ReadHostTemplate(context.host_templates, copy->name, authorize);
    } else if (copy->store == H::TemplateStore::Project) {
      const auto source = "templates/" + copy->name + '/';
      if (authorize) authorize(source);
      size_t count = 0;
      uint64_t size = 0;
      for (const auto& [path, info] : base.sources) {
        if (!path.starts_with(source)) continue;
        const auto length = info.size_bytes.value_or(0);
        if (length > kTemplateBytes - size || ++count > kTemplateEntries)
          throw Failure(FailureCode::resource_limit,
                        "Template exceeds the copy limit");
        size += length;
      }
      TemplateFiles files;
      for (auto it = paths.lower_bound(source);
           it != paths.end() && it->starts_with(source); ++it)
        files.emplace(it->substr(source.size()), required(*it));
      if (files.empty())
        throw Failure(FailureCode::not_found, "Project template not found");
      contents = CheckTemplate(std::move(files));
    } else {
      throw Failure(FailureCode::invalid_request, "Unknown template store");
    }

    const auto layout =
        json::Object(LayoutView(json::Get(contents.files, "layout.bin", "")));
    const auto positions = json::Object(json::Get(layout, "cards", "{}"));
    auto offset_x = std::numeric_limits<double>::infinity();
    auto offset_y = std::numeric_limits<double>::infinity();
    auto right = -std::numeric_limits<double>::infinity();
    for (const auto& [id, raw] : positions) {
      (void)id;
      const auto position = json::Object(raw);
      const auto x = std::stod(json::Get(position, "x", "0"));
      const auto y = std::stod(json::Get(position, "y", "0"));
      offset_x = std::min(offset_x, x);
      offset_y = std::min(offset_y, y);
      right = std::max(right, x);
    }
    double next_x = positions.empty() ? 0 : right - offset_x + 250;
    std::map<std::string, std::string> copied_ids;
    for (const auto& old : contents.cards) {
      auto allocate = [&] {
        const auto result =
            Value(call("card_id", {{"stem", json::Quote(CardStem(old))},
                                   {"project_path", json::Quote(prefix)}}));
        const auto id = json::Text(result, "id");
        if (!valid_name(id))
          throw Failure(FailureCode::unavailable, "No Card id was allocated");
        return id;
      };
      const auto id = context.reserve_template_id
                          ? context.reserve_template_id(old, allocate)
                          : allocate();
      copied_ids.emplace(old, id);
      const auto to = prefix + "definitions/" + id + '/';
      if (!valid_name(id))
        throw Failure(FailureCode::invalid_request, "Invalid Card id");
      empty(to);
      empty(prefix + "externals/" + id + '/');
      for (auto it = contents.files.lower_bound(old + '/');
           it != contents.files.end() && it->first.starts_with(old + '/'); ++it)
        put(to + it->first.substr(old.size() + 1), it->second);
      auto position = json::Object(json::Get(positions, old, "{}"));
      double x = next_x, y = 0;
      if (positions.contains(old)) {
        x = std::stod(json::Get(position, "x", "0")) - offset_x;
        y = std::stod(json::Get(position, "y", "0")) - offset_y;
      } else {
        next_x += 250;
      }
      x += copy->x;
      y += copy->y;
      if (!std::isfinite(x) || !std::isfinite(y))
        throw Failure(FailureCode::invalid_document,
                      "Template placement is out of range");
      place(id, x, y, true);
      write_position(id, std::to_string(x), std::to_string(y), std::move(position));
    }
    const auto fragment = json::Object(json::Get(contents.files, "tsugumi.json", "{}"));
    const auto canvas = json::Object(json::Get(fragment, "canvas", "{}"));
    const auto wires = json::Array(json::Get(canvas, "connections", "[]"));
    if (!wires.empty()) copy_wires(wires, copied_ids);
  } else if (const auto* imported = body.AsProjectImport()) {
    if (!valid_name(imported->id))
      throw Failure(FailureCode::invalid_request, "Invalid Card id");
    empty(prefix + "definitions/" + imported->id + '/');
    const auto destination = prefix + "externals/" + imported->id + '/';
    empty(destination);
    for (const auto& [path, bytes] :
         ReadLayouts(ReadProjectFiles(imported->path, authorize)))
      put(destination + path, bytes);
    link(imported->id);
    place(imported->id, imported->x, imported->y);
  } else if (const auto* copy = body.AsProjectCopy()) {
    if (copy->expected_rev && *copy->expected_rev != base.revision)
      throw Failure(FailureCode::revision_conflict,
                    "The destination revision changed");
    if (copy->items.empty())
      throw Failure(FailureCode::invalid_request, "choose Cards to copy");
    const auto state = document_state(base.files);
    const auto layout = copy->copy_connections ? read_layout() : "{}";
    const auto positions = copy->copy_connections ? displayed_positions(layout)
                                                   : json::Members{};
    const auto saved = json::Object(
        json::Get(json::Object(layout), "cards", "{}"));
    std::map<std::string, std::string> copied_ids;
    for (const auto& item : copy->items) {
      if (!valid_name(item->id))
        throw Failure(FailureCode::invalid_request, "invalid copy item");
      const auto to = prefix + "definitions/" + item->id + '/';
      empty(to);
      empty(prefix + "externals/" + item->id + '/');
      const bool is_external =
          IsExternalDocument(item->from + "tsugumi.json", "tsugumi.json");
      const auto destination =
          is_external ? prefix + "externals/" + item->id + '/' : to;
      auto source_state = state;
      auto source_paths = std::vector<std::string>(paths.begin(), paths.end());
      std::map<std::string, std::string> imported_files;
      std::filesystem::path source_root;
      auto from = item->from;
      const bool version = !item->from_commit.empty();
      const bool imported =
          version || !item->demo.empty() || !item->folder.empty();
      if (imported) {
        if ((!item->demo.empty() && (!context.demo || !item->folder.empty())) ||
            copy->copy_connections || !valid_name(item->from))
          throw Failure(FailureCode::invalid_request,
                        "Choose a source project and a Card id");
        if (version) {
          if (!item->folder.empty() || !item->demo.empty())
            throw Failure(FailureCode::invalid_request,
                          "Choose one Card source");
          imported_files =
              ReadVersionCard(item->from_commit, item->from, call, authorize);
        } else {
          source_root = item->demo.empty() ? std::filesystem::path(item->folder)
                                           : context.demo(item->demo);
          imported_files = ReadLayouts(
              ReadProjectFiles(source_root.string(),
                               item->folder.empty() ? nullptr : authorize));
        }
        source_paths.clear();
        for (const auto& [path, bytes] : imported_files) {
          (void)bytes;
          source_paths.push_back(path);
        }
        source_state = document_state(imported_files);
        from = "definitions/" + item->from + '/';
      }
      const auto& source_files = imported ? imported_files : base.files;
      if (!source_files.contains(from + "_card.json") && !is_external)
        throw Failure(FailureCode::not_found, "Card not found");
      std::vector<std::string> closure{from};
      if (!is_external) {
        if (json::Text(json::Object(source_files.at(from + "_card.json")),
                       "type") == "subgraph") {
          const auto at = from.rfind("definitions/");
          closure.push_back(from.substr(0, at) + "externals/" +
                            from.substr(at + 12));
        }
      }
      for (const auto& path : source_paths)
        for (const auto& dir : closure)
          if (!version && path.starts_with(dir) && authorize)
            authorize(imported ? (source_root / path).string() : path);
      const auto patch = CopyDocuments(source_state, source_paths, from,
                                       destination);
      const auto values = json::Object(patch.edits_json);
      for (const auto& [dir, raw] :
           json::Object(json::Get(values, "definitions", "{}")))
        definition(dir, raw);
      for (const auto& [dir, raw] :
           json::Object(json::Get(values, "externals", "{}"))) {
        empty(dir);
        external(dir, raw);
      }
      for (const auto& file : patch.files) {
        if (version && !Document::is_lock_file(file.from)) {
          auto transfer = std::make_unique<Tsugumi::RPC::SourceTransferT>();
          transfer->from = file.from;
          transfer->from_commit = item->from_commit;
          transfer->path = file.to;
          transfers.push_back(std::move(transfer));
        } else {
          put(file.to,
              imported ? imported_files.at(file.from) : required(file.from));
        }
      }
      if (is_external)
        link(item->id);
      double x = item->x, y = item->y;
      if (copy->copy_connections) {
        if (!item->from.starts_with(prefix + "definitions/"))
          throw Failure(FailureCode::invalid_request,
                        "duplicate Cards in the same scope");
        const auto old = item->from.substr(
            prefix.size() + 12, item->from.size() - prefix.size() - 13);
        copied_ids[old] = item->id;
        if (!positions.contains(old))
          throw Failure(FailureCode::not_found,
                        "Card is missing from the canvas: " + old);
        const auto position = json::Object(positions.at(old));
        auto previous = json::Object(json::Get(saved, old, "{}"));
        if (!previous.contains("x") || !previous.contains("y"))
          write_position(old, position.at("x"), position.at("y"), std::move(previous));
        x = std::stod(position.at("x")) + 30;
        y = std::stod(position.at("y")) + 30;
      }
      place(item->id, x, y);
    }
    if (copy->copy_connections) {
      const auto canvas = json::Object(json::Get(json::Object(project), "canvas", "{}"));
      copy_wires(json::Array(json::Get(canvas, "connections", "[]")), copied_ids);
    }
  } else if (const auto* subgraph = body.AsProjectMakeSubgraph()) {
    const auto nested = MakeSubgraph(project, subgraph->cards, subgraph->id);
    const auto destination = prefix + "externals/" + subgraph->id + '/';
    empty(destination);
    empty(prefix + "definitions/" + subgraph->id + '/');
    put(prefix + "tsugumi.json", nested.project_json);
    put(destination + "tsugumi.json",
        PreserveProjectBytes(project, nested.external_json));
    if (const auto lock = get(prefix + "tsugumi.lock"))
      put(destination + "tsugumi.lock", *lock);
    link(subgraph->id);
    auto outer_layout = json::Object(read_layout(), layout_path);
    const auto positions = displayed_positions(json::Encode(outer_layout));
    json::Members inner_positions;
    std::set<std::string> copied;
    for (const auto& id : subgraph->cards) {
      const auto definition = prefix + "definitions/" + id + '/';
      const auto external = external_tree(id);
      for (const auto& path : paths) {
        if (!path.starts_with(definition) &&
            (external.empty() || !path.starts_with(external)))
          continue;
        if (!copied.insert(path).second) continue;
        put(destination + path.substr(prefix.size()), required(path));
        // Root definition removal includes its sources. External files and
        // nested definitions use the ordinary concrete source removals.
        remove(path);
      }
      inner_positions[id] = positions.at(id);
    }
    double cx = 0, cy = 0;
    for (const auto& id : subgraph->cards) {
      const auto pos = json::Object(positions.at(id));
      cx += std::stod(pos.at("x"));
      cy += std::stod(pos.at("y"));
    }
    cx /= subgraph->cards.size();
    cy /= subgraph->cards.size();
    for (auto& [id, raw] : inner_positions) {
      auto pos = json::Object(raw, prefix + "layout.bin.cards." + id);
      pos["x"] = std::to_string(std::stod(pos.at("x")) - cx);
      pos["y"] = std::to_string(std::stod(pos.at("y")) - cy);
      raw = json::Encode(pos);
    }
    put(destination + "layout.bin",
        json::Encode(json::Members{{"cards", json::Encode(inner_positions)}}));
    auto selected = [&](const std::string& id) {
      return std::ranges::contains(subgraph->cards, id);
    };
    for (const auto& field : {"cards", "boundaries"}) {
      auto entries = json::Object(json::Get(outer_layout, field, "{}"),
                                  prefix + "layout.bin." + field);
      std::erase_if(entries, [&](const auto& entry) {
        const auto slash = entry.first.find('/');
        return selected(entry.first.substr(0, slash));
      });
      if (field == std::string("cards"))
        entries[subgraph->id] = json::Encode(json::Members{
            {"x", std::to_string(cx)}, {"y", std::to_string(cy)}});
      if (outer_layout.contains(field) || !entries.empty())
        outer_layout[field] = json::Encode(entries);
    }
    auto groups = json::Array(json::Get(outer_layout, "groups", "[]"),
                              prefix + "layout.bin.groups");
    size_t group_index = 0;
    for (auto& raw : groups) {
      const auto at =
          prefix + "layout.bin.groups[" + std::to_string(group_index++) + "]";
      auto group = json::Object(raw, at);
      auto members =
          json::Array(json::Get(group, "cards", "[]"), at + ".cards");
      std::erase_if(members,
                    [&](const auto& id) { return selected(json::String(id)); });
      group["cards"] = json::Encode(members);
      if (group.contains("outputs")) {
        auto outputs = json::Array(group.at("outputs"), at + ".outputs");
        size_t output_index = 0;
        std::erase_if(outputs, [&](const auto& output) {
          return selected(json::Text(
              json::Object(output, at + ".outputs[" +
                                       std::to_string(output_index++) + "]"),
              "card"));
        });
        group["outputs"] = json::Encode(outputs);
      }
      raw = json::Encode(group);
    }
    if (outer_layout.contains("groups"))
      outer_layout["groups"] = json::Encode(groups);
    put(prefix + "layout.bin", json::Encode(outer_layout));
  } else if (const auto* move = body.AsProjectMove()) {
    if (!std::ranges::all_of(move->cards, valid_name))
      throw Failure(FailureCode::invalid_request, "Invalid Card id");
    put(layout_path,
        MoveProjectLayout(project, read_layout(), read_geometry, *move));
  } else if (const auto* layout = body.AsProjectLayout()) {
    if (layout->action != H::ProjectLayoutAction::Arrange &&
        layout->action != H::ProjectLayoutAction::Untangle)
      throw Failure(FailureCode::invalid_request, "unknown layout action");
    put(layout_path,
        ArrangeProjectLayout(project, read_layout(), read_geometry,
                             layout->action == H::ProjectLayoutAction::Untangle,
                             layout->scene.get()));
  }
  std::set<std::string> removed_definitions;
  for (auto& [path, after] : staged) {
    const auto& before = original(path);
    if (before && after && before != after && base.files.contains(path))
      after = PreserveProjectBytes(*before, *after);
    if (!before || after || !path.starts_with("definitions/") ||
        !path.ends_with("/_card.json") ||
        std::count(path.begin(), path.end(), '/') != 2)
      continue;
    const auto dir = path.substr(0, path.size() - 10);
    // RemoveDefinition deletes the entire confirmed closure. Every member
    // of that closure must have been selected and authorized for removal.
    for (auto it = paths.lower_bound(dir);
         it != paths.end() && it->starts_with(dir); ++it) {
      original(*it);
      if (!staged.contains(*it) || staged.at(*it))
        throw Failure(FailureCode::invalid_request,
                      dir + ": definition root is required");
    }
    removed_definitions.insert(dir.substr(12, dir.size() - 13));
  }
  auto plan = ProjectSaveChanges(base, originals, staged, removed_definitions);
  plan.transfers = std::move(transfers);
  return plan;
}
// Preserve policy/placement changes relative to the bytes explicitly authored
// by this operation, so even an exact whitespace replacement is retained.
auto Authored(const SavePlan& plan, SaveBase base) -> SaveBase {
  for (const auto& change : plan.changes) {
    const auto& value = change->value;
    if (auto project = value.AsSetProject())
      base.files["tsugumi.json"] = project->json;
    else if (auto def = value.AsPutDefinition()) {
      const auto dir = "definitions/" + def->id + '/';
      const auto set = [&](const char* file, const std::string& text) {
        if (text.empty())
          base.files.erase(dir + file);
        else
          base.files[dir + file] = text;
      };
      set("_card.json", def->card_json);
      if (def->readme) set("README.md", def->readme->text);
      if (def->comments) set("_comments.json", def->comments->text);
    } else if (auto put = value.AsPutSource();
               put && base.files.contains(put->path))
      base.files[put->path].assign(put->bytes.begin(), put->bytes.end());
  }
  return base;
}

void Preserve(SavePlan& plan, const SaveBase& base) {
  for (auto& change : plan.changes) {
    auto& value = change->value;
    auto preserve = [&](const std::string& path, std::string& text) {
      if (auto it = base.files.find(path); it != base.files.end())
        text = PreserveProjectBytes(it->second, text);
    };
    if (auto project = value.AsSetProject())
      preserve("tsugumi.json", project->json);
    else if (auto def = value.AsPutDefinition()) {
      const auto dir = "definitions/" + def->id + '/';
      preserve(dir + "_card.json", def->card_json);
      if (def->comments) preserve(dir + "_comments.json", def->comments->text);
    } else if (auto put = value.AsPutSource();
               put && base.files.contains(put->path) &&
               !IsExternalDocument(put->path, "layout.bin")) {
      auto text = std::string(put->bytes.begin(), put->bytes.end());
      preserve(put->path, text);
      put->bytes.assign(text.begin(), text.end());
    }
  }
}
}  // namespace

auto SubmitProjectSave(SavePlan plan, const SaveBase& base,
                       const SourcePatches& patches, const OperationCall& call,
                       const SaveCall& save, const SavePreparation& preparation)
    -> SubmittedSave {
  std::vector<comments::Change> comments;
  if (preparation.stamp_agent) {
    auto stamped = agent::PrepareAgentSave(
        std::move(plan), base,
        [&](const auto& method, const auto& args) {
          return Value(call(method, args));
        },
        preparation.reserve_comment, patches);
    plan = std::move(stamped.plan);
    comments = std::move(stamped.comments);
  }
  PrepareLayoutSave(
      plan,
      [&](const std::string& path) -> std::optional<LayoutFile> {
        const auto file = base.files.find(path);
        if (file == base.files.end()) return std::nullopt;
        if (const auto found = base.sources.find(path);
            found != base.sources.end())
          return LayoutFile{file->second, found->second.hash};
        return LayoutFile{file->second, std::nullopt};
      },
      patches);
  preparation.finish(plan);
  return {save(plan), std::move(comments)};
}

auto ProjectOperations::ReadSaveBase(const OperationReply& result) -> SaveBase {
  namespace R = Tsugumi::RPC;
  flatbuffers::Verifier verifier(
      reinterpret_cast<const uint8_t*>(result.wire.data()), result.wire.size());
  if (R::VerifyMessageBuffer(verifier)) {
    if (const auto* reply =
            R::GetMessage(result.wire.data())->payload_as_Reply()) {
      if (const auto* snapshot = reply->value_as_ProjectSnapshot())
        return CaptureSaveBase(*snapshot);
      if (const auto* failure = reply->value_as_Failure())
        throw Failure(FailureCodeOf(failure->kind()),
                      flatbuffers::GetString(failure->diagnostic()));
    }
  }
  throw Failure(FailureCode::unavailable,
                "Project inspection returned no snapshot");
}

auto ProjectOperations::Execute(const H::ProjectOperateRequestT& operation,
                                const OperationContext& context,
                                const OperationCall& call, const SaveCall& save,
                                BaseReader* read_base) -> OperationReply {
  if (const auto* reload = operation.body.AsProjectReload()) {
    if (context.origin != "ui")
      throw Failure(FailureCode::invalid_request,
                    "External reload is a human action");
    std::vector<std::string> approved;
    for (const auto& permission : reload->approved_permissions)
      approved.push_back(json::Quote(permission));
    return call("project_reload",
                {{"base_rev", std::to_string(reload->expected_rev)},
                 {"op_id", json::Quote(operation.op_id)},
                 {"origin", json::Quote(context.origin)},
                 {"check_permissions", "true"},
                 {"approved_permissions", json::Encode(approved)}});
  }
  const auto intent = Intent(operation, context.origin);
  // Reuse the core's existing save receipt, before interpreting old values that
  // a successful first application has already changed.
  const auto status =
      Value(call("operation_get", {{"op_id", json::Quote(operation.op_id)},
                                   {"save_intent", json::Quote(intent)}}));
  if (json::Text(status, "state") == "completed") {
    auto replay = NewSavePlan(0);
    replay.op_id = operation.op_id;
    replay.save_intent = intent;
    replay.origin = context.origin;
    return save(replay);
  }
  try {
    const auto base = read_base(call("project_inspect", {}));
    auto read = [&](const std::string& path) -> std::optional<std::string> {
      const auto info = base.sources.find(path);
      if (info == base.sources.end()) return std::nullopt;
      const auto& hash = info->second.hash;
      if (hash.empty()) return std::nullopt;
      std::string bytes;
      uint64_t offset = 0;
      for (;;) {
        const auto page =
            Value(call("project_file_read",
                       {{"path", json::Quote(path)},
                        {"at_rev", json::Quote(std::to_string(base.revision))},
                        {"if_hash", json::Quote(hash)},
                        {"offset", std::to_string(offset)},
                        {"limit_bytes", "1048576"}}));
        const auto chunk = DecodeFilePageBytes(json::Get(page, "bytes"));
        bytes += chunk;
        if (json::Bool(json::Get(page, "eof"))) break;
        const auto next = json::Get(page, "next_offset");
        offset = json::UInt(json::String(next, next));
      }
      return bytes;
    };
    LockFailures lock_failures;
    auto edits = Prepare(
        operation.body, base, read,
        [&](const auto& path) {
          if (context.authorize_file) context.authorize_file(path, base);
        },
        context, call, lock_failures);
    if (edits.changes.empty()) {
      Tsugumi::HostSave::SaveProjectT project;
      project.json = base.files.at("tsugumi.json");
      AddChange(edits, std::move(project));
    }
    const auto authored = Authored(edits, base);
    edits.op_id = operation.op_id;
    edits.origin = context.origin;
    const SourcePatches patches;
    const SavePreparation preparation{
        .stamp_agent =
            context.origin == "agent" && operation.body.AsProjectEdits(),
        .reserve_comment = {},
        .finish = [&](SavePlan& changes) {
          Preserve(changes, authored);
          if (context.authorize) context.authorize(changes, base);
          changes.check_permissions = context.origin == "agent";
          changes.save_intent = intent;
          if (context.origin == "ui" &&
              !operation.body.AsProjectUpdateNixPathLock()) {
            // Opaque to the core, carried in its save reply and replay.
            const auto inverse = ReverseProjectChanges(changes, base, read);
            flatbuffers::FlatBufferBuilder undo;
            undo.Finish(H::ProjectEdits::Pack(undo, &inverse));
            changes.operation_data.assign(
                undo.GetBufferPointer(),
                undo.GetBufferPointer() + undo.GetSize());
          }
        }};
    auto reply = SubmitProjectSave(std::move(edits), base, patches, call, save,
                                   preparation)
                     .reply;
    // The resolved pins are saved; the names that failed are reported.
    if (!lock_failures.empty())
      throw Failure(lock_failures.front().second.code,
                    "tsugumi.lock was updated except for:\n" +
                        LockFailureText(lock_failures));
    return reply;
  } catch (const Failure& failure) {
    if (context.origin == "ui" &&
        (failure.code == FailureCode::value_conflict ||
         failure.code == FailureCode::source_changed)) {
      // Host guards fail before a core save. UIs receive the same typed
      // operation outcome as a conflict returned by core.
      Tsugumi::Data::FailureT value;
      value.kind = failure.code == FailureCode::value_conflict
                       ? Tsugumi::Data::FailureKind::value_conflict
                       : Tsugumi::Data::FailureKind::source_changed;
      value.diagnostic = failure.what();
      Tsugumi::RPC::ReplyT reply;
      reply.value.Set(std::move(value));
      Tsugumi::RPC::MessageT message;
      message.payload.Set(std::move(reply));
      flatbuffers::FlatBufferBuilder builder;
      Tsugumi::RPC::FinishMessageBuffer(
          builder, Tsugumi::RPC::Message::Pack(builder, &message));
      return {
          json::Encode(json::Members{
              {"reply", json::Quote("Failure")},
              {"value", json::Encode(json::Members{
                            {"kind", json::Quote(FailureName(failure.code))},
                            {"diagnostic", json::Quote(failure.what())}})}}),
          std::string(reinterpret_cast<const char*>(builder.GetBufferPointer()),
                      builder.GetSize())};
    }
    throw;
  } catch (const agent::Cancelled&) {
    throw;
  } catch (const ProjectFailure& failure) {
    throw Failure(failure.code, failure.what());
  } catch (const DocumentError& failure) {
    throw Failure(FailureCode::invalid_document, failure.what());
  } catch (const LayoutFailure& failure) {
    throw Failure(FailureCode::invalid_document, failure.what());
  } catch (const std::exception& failure) {
    throw Failure(FailureCode::validation_failed, failure.what());
  }
}
}  // namespace tsugumi::host
