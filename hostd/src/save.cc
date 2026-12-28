#include "host/save.hh"

#include <algorithm>
#include <set>

#include "host/failure.hh"
#include "host/layout_file.hh"
#include "tsugumi/document/document.hh"
#include "tsugumi/document/text.hh"
#include "tsugumi/util/crypto.hh"
#include "tsugumi/util/flat_file.hh"
#include "tsugumi/util/text.hh"

namespace tsugumi::host {
auto CardStem(const std::string& name) -> std::string {
  if (valid_name(name)) return name;
  std::string stem;
  for (const unsigned char c : text::lowercase(name)) {
    if ((c >= 'a' && c <= 'z') || (!stem.empty() && c >= '0' && c <= '9'))
      stem += static_cast<char>(c);
    else if (!stem.empty() && stem.back() != '_')
      stem += '_';
    if (stem.size() == 64) break;
  }
  if (!stem.empty() && stem.back() == '_') stem.pop_back();
  return stem.empty() ? "card" : stem;
}

namespace json = ::tsugumi::json;

auto FilterProjectGraph(json::Members project,
                        const std::function<bool(const std::string&)>& visible)
    -> json::Members {
  if (project.contains("canvas")) {
    auto canvas = json::Object(project.at("canvas"));
    auto cards = json::Array(json::Get(canvas, "cards", "[]"));
    std::erase_if(cards, [&](const auto& card) {
      return !visible(json::Text(json::Object(card), "id"));
    });
    auto wires = json::Array(json::Get(canvas, "connections", "[]"));
    std::erase_if(wires, [&](const auto& raw) {
      const auto wire = json::Object(raw);
      for (const auto* end : {"from", "to"})
        if (!visible(
                json::Text(json::Object(json::Get(wire, end, "{}")), "card")))
          return true;
      return false;
    });
    canvas["cards"] = json::Encode(cards);
    canvas["connections"] = json::Encode(wires);
    project["canvas"] = json::Encode(canvas);
  }
  if (project.contains("boundary")) {
    auto boundary = json::Object(project.at("boundary"));
    for (auto& [side, raw] : boundary) {
      (void)side;
      auto ports = json::Array(raw);
      std::erase_if(ports, [&](const auto& port) {
        return !visible(json::Text(json::Object(port), "card"));
      });
      raw = json::Encode(ports);
    }
    project["boundary"] = json::Encode(boundary);
  }
  return project;
}

auto DecodeSourceBytes(const std::string& raw) -> std::string {
  if (raw.starts_with('"')) return json::String(raw);
  if (raw.starts_with('{')) {
    std::string out;
    if (!crypto::base64_decode(json::Text(json::Object(raw), "base64"), out))
      throw std::runtime_error("Invalid source encoding");
    return out;
  }
  std::string out;
  for (const auto& n : json::Array(raw))
    out += static_cast<char>(json::UInt(n));
  return out;
}
// A source used to project an edit must come from one snapshot, including
// when the daemon returns a short page in the middle of the file.
auto ReadProjectSource(const SaveRead& read, const SaveBase& base,
                       const std::string& path) -> std::string {
  json::Members args{{"path", json::Quote(path)},
                     {"at_rev", json::Quote(std::to_string(base.revision))},
                     {"limit_bytes", "1048576"}};
  if (const auto info = base.sources.find(path);
      info != base.sources.end() && !info->second.hash.empty())
    args["if_hash"] = json::Quote(info->second.hash);
  std::string bytes;
  for (;;) {
    args["offset"] = std::to_string(bytes.size());
    const auto page = read("project_file_read", args);
    if (!page.contains("bytes"))
      throw Failure(FailureCode::internal_error, "Expected a file page");
    const auto chunk = DecodeSourceBytes(page.at("bytes"));
    bytes += chunk;
    if (json::Bool(json::Get(page, "eof"), true)) return bytes;
    const auto next = json::Get(page, "next_offset");
    if (chunk.empty() ||
        (!next.empty() && json::UInt(json::String(next, next)) != bytes.size()))
      throw Failure(FailureCode::unavailable, "Invalid file page offset");
  }
}

auto SourcePatches::Project(std::string_view source,
                            const Tsugumi::RPC::PatchSourceT& patch) const
    -> const std::string& {
  auto key = std::pair{crypto::sha256_hex(source),
                       flat::encode<Tsugumi::RPC::PatchSource>(patch)};
  if (const auto found = projected_.find(key); found != projected_.end())
    return found->second;
  text::PatchApplier apply(source);
  for (const auto& p : patch.patches)
    apply.append(p->offset.value_or(UINT64_MAX), p->remove.value_or(UINT64_MAX),
                 p->text);
  return projected_.emplace(std::move(key), std::move(apply).finish())
      .first->second;
}

namespace {
using Layouts = std::map<std::string, LayoutFiles>;

auto CaptureDocument(SaveBase& base, Layouts& layouts, const std::string& path,
                     std::string bytes) -> void {
  if (Document::is_note_file(path)) {
    const auto prefix = path.substr(0, path.rfind("notes/"));
    if (const auto id = NoteId(prefix, path))
      layouts[prefix].notes[*id] = std::move(bytes);
  } else if (path.ends_with("layout.bin") &&
             Document::is_external_document_file(path)) {
    layouts[path.substr(0, path.size() - 10)].layout = std::move(bytes);
  } else {
    base.files[path] = std::move(bytes);
  }
}

auto CaptureLayouts(SaveBase& base, const Layouts& layouts) -> void {
  for (const auto& [prefix, files] : layouts) {
    if (!prefix.empty() && files.layout.empty() && files.notes.empty())
      continue;
    try {
      base.files[prefix + "layout.bin"] = LayoutView(files.layout, files.notes);
    } catch (const std::exception&) {
      base.files[prefix + "layout.bin"] = "{}";
    }
  }
}
}  // namespace

auto CaptureSaveBase(const Tsugumi::RPC::ProjectSnapshot& snapshot)
    -> SaveBase {
  SaveBase base;
  base.revision = snapshot.rev().value_or(0);
  base.files["tsugumi.json"] = document_text::print(*snapshot.project());
  for (const auto* def : *snapshot.definitions()) {
    const auto dir = "definitions/" + def->id()->str() + '/';
    base.files[dir + "_card.json"] = document_text::print(*def->card());
    if (const auto* readme = def->readme(); readme && readme->size())
      base.files[dir + "README.md"] = readme->str();
    if (const auto* comments = def->comments())
      base.files[dir + "_comments.json"] = document_text::print(*comments);
  }
  Layouts layouts;
  layouts[""].layout.assign(snapshot.layout()->begin(),
                            snapshot.layout()->end());
  for (const auto* source : *snapshot.sources()) {
    const auto path = source->path()->str();
    auto& info = base.sources[path];
    info.path = path;
    info.hash = flatbuffers::GetString(source->hash());
    info.size_bytes = source->size_bytes();
    if (const auto* doc = source->document())
      CaptureDocument(base, layouts, path, {doc->begin(), doc->end()});
  }
  CaptureLayouts(base, layouts);
  return base;
}

// Agent tool callers supply the snapshot as it was exposed to the model.
auto CaptureSaveBase(const json::Members& snapshot) -> SaveBase {
  SaveBase base;
  const auto revision = json::Get(snapshot, "rev");
  base.revision = json::UInt(json::String(revision, revision));
  for (const auto* key : {"rev", "project_json", "layout", "definitions",
                          "sources", "resolution"})
    if (snapshot.contains(key)) base.tool_view[key] = snapshot.at(key);
  base.files["tsugumi.json"] = json::Text(snapshot, "project_json", "{}");
  for (const auto& raw :
       json::Array(json::Get(snapshot, "definitions", "[]"))) {
    const auto definition = json::Object(raw);
    for (const auto& [key, file] : {std::pair{"card_json", "_card.json"},
                                    {"readme", "README.md"},
                                    {"comments_json", "_comments.json"}}) {
      const auto text = json::Text(definition, key);
      if (!text.empty())
        base.files["definitions/" + json::Text(definition, "id") + '/' + file] =
            text;
    }
  }
  Layouts layouts;
  layouts[""].layout = DecodeSourceBytes(json::Get(snapshot, "layout", "\"\""));
  for (const auto& raw : json::Array(json::Get(snapshot, "sources", "[]"))) {
    const auto source = json::Object(raw);
    const auto path = json::Text(source, "path");
    auto& info = base.sources[path];
    info.path = path;
    info.hash = json::Text(source, "hash");
    const auto length = json::Get(source, "size_bytes");
    if (!length.empty())
      info.size_bytes = json::UInt(json::String(length, length));
    if (source.contains("document"))
      CaptureDocument(base, layouts, path,
                      DecodeSourceBytes(source.at("document")));
  }
  CaptureLayouts(base, layouts);
  return base;
}

}  // namespace tsugumi::host
