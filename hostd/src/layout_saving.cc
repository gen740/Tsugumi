#include "host/layout_saving.hh"

#include <algorithm>
#include <cmath>
#include <map>
#include <set>

#include "host/layout.hh"
#include "host/layout_file.hh"
#include "host/layout_service.hh"
#include "host/save.hh"
#include "tsugumi/document/document.hh"
#include "tsugumi/util/crypto.hh"
#include "tsugumi/util/json_object.hh"
#include "tsugumi/util/text.hh"

namespace tsugumi::host {
namespace {
namespace json = ::tsugumi::json;
auto Patched(const LayoutFile& file, const Tsugumi::RPC::PatchSourceT& value,
             const SourcePatches& patches) -> std::string {
  if (!file.hash || *file.hash != value.base_hash)
    throw LayoutFailure("layout source hash changed");
  if (value.patches.empty())
    throw LayoutFailure("layout source patches must not be empty");
  try {
    return patches.Project(file.text, value);
  } catch (const text::PatchRangeError& error) {
    throw LayoutFailure(error.what());
  }
}
auto CardIds(const std::string& text, const std::string& path)
    -> std::set<std::string> {
  std::set<std::string> out;
  const auto graph = json::Object(
      json::Get(json::Object(text, path), "canvas", "{}"), path + ".canvas");
  size_t index = 0;
  for (const auto& card :
       json::Array(json::Get(graph, "cards", "[]"), path + ".canvas.cards"))
    out.insert(json::Text(json::Object(card, path + ".canvas.cards[" +
                                                 std::to_string(index++) + "]"),
                          "id"));
  return out;
}
}  // namespace

auto IsExternalDocument(std::string_view path, std::string_view name) -> bool {
  bool external = false;
  while (path.starts_with("externals/")) {
    const auto slash = path.find('/', 10);
    if (slash == std::string_view::npos ||
        !valid_name(path.substr(10, slash - 10)))
      return false;
    path.remove_prefix(slash + 1);
    external = true;
  }
  return external && path == name;
}

namespace {
auto PlacementScene(const json::Members& graph, const LayoutRead& read,
                    bool order_ports, std::vector<std::string>& missing,
                    const auto& position) -> layout::Scene {
  layout::Scene scene;
  for (const auto& raw : json::Array(json::Get(graph, "cards", "[]"))) {
    const auto id = json::Text(json::Object(raw), "id");
    const auto [x, y] = position(id);
    if (!x || !y) missing.push_back(id);
    // A host reservation is independent of a window's zoom and grid. Leave
    // room for the normal expanded Card; Arrange uses measured UI geometry.
    size_t ports = 0;
    bool merge = false;
    if (read)
      if (const auto file = read("definitions/" + id + "/_card.json")) {
        const auto definition =
            json::Object(file->text, "definitions/" + id + "/_card.json");
        merge = json::Text(definition, "type") == "merge";
        for (const auto* side : {"inputs", "outputs"})
          ports = std::max(
              ports, json::Array(json::Get(definition, side, "[]")).size());
      }
    std::set<std::string> incoming, outgoing;
    for (const auto& raw_wire :
         json::Array(json::Get(graph, "connections", "[]"))) {
      const auto wire = json::Object(raw_wire);
      for (const auto* side : {"from", "to"}) {
        const auto end = json::Object(json::Get(wire, side, "{}"));
        if (json::Text(end, "card") == id)
          (std::string_view(side) == "from" ? outgoing : incoming)
              .insert(json::Text(end, "port"));
      }
    }
    ports = std::max({ports, incoming.size(), outgoing.size()});
    // Ports run across a Card. Only a Merge grows taller with its fan.
    const double width = std::max(
        240.0, (merge ? 30.0 : 12.0) * static_cast<double>(ports) + 24);
    const double height = merge ? std::max(100.0, width / 4 + 30) : 100;
    scene.cards.push_back(
        {id, x.value_or(0), y.value_or(0), width, height, {}, {}, order_ports});
    if (order_ports) {
      auto add_ports = [&](const auto& names, auto& destination, bool output) {
        size_t n = 0;
        for (const auto& name : names) {
          const auto along =
              width * static_cast<double>(++n) / (names.size() + 1);
          destination.push_back({name, along, output ? height : 0});
        }
      };
      add_ports(incoming, scene.cards.back().inputs, false);
      add_ports(outgoing, scene.cards.back().outputs, true);
    }
  }
  if (missing.empty() && !order_ports) return scene;
  for (const auto& raw : json::Array(json::Get(graph, "connections", "[]"))) {
    const auto w = json::Object(raw);
    const auto from = json::Object(json::Get(w, "from", "{}"));
    const auto to = json::Object(json::Get(w, "to", "{}"));
    scene.wires.push_back({json::Text(from, "card"), json::Text(from, "port"),
                           json::Text(to, "card"), json::Text(to, "port")});
  }
  return scene;
}
}  // namespace

auto CompletePositions(const Tsugumi::Host::LayoutCompleteRequest& request)
    -> Tsugumi::Host::LayoutCompletedT {
  namespace H = Tsugumi::Host;
  std::map<std::string, std::string> definitions;
  for (const auto* def : *request.definitions())
    definitions.emplace("definitions/" + def->id()->str() + "/_card.json",
                        def->document()->str());
  using Position = std::pair<std::optional<double>, std::optional<double>>;
  std::map<std::string, Position> positions;
  if (request.positions())
    for (const auto* p : *request.positions())
      positions.emplace(p->id()->str(), Position{p->x(), p->y()});
  std::vector<std::string> missing;
  const auto graph = json::Object(
      json::Get(json::Object(request.project_json()->str()), "canvas", "{}"));
  auto scene = PlacementScene(
      graph,
      [&](const std::string& path) -> std::optional<LayoutFile> {
        const auto found = definitions.find(path);
        if (found == definitions.end()) return std::nullopt;
        return LayoutFile{found->second, {}};
      },
      false, missing,
      [&](const std::string& id) {
        const auto found = positions.find(id);
        return found == positions.end() ? Position{} : found->second;
      });
  H::LayoutCompletedT result;
  if (missing.empty()) return result;
  if (request.notes())
    for (const auto* n : *request.notes())
      scene.notes.push_back(
          {n->id()->str(), n->x(), n->y(), n->width(), n->height()});
  for (const auto& p : layout::place_missing(scene, missing).cards) {
    auto place = std::make_unique<H::CardPositionT>();
    place->id = p.id;
    place->x = p.x;
    place->y = p.y;
    result.positions.push_back(std::move(place));
  }
  return result;
}

static auto TransformLayout(
    const std::string& project, const std::string& text, const LayoutRead& read,
    int action, const Tsugumi::Host::LayoutSceneT* measurements = nullptr,
    const Tsugumi::Host::ProjectMoveT* move = nullptr) -> std::string {
  auto doc = json::Object(text);
  auto positions = json::Object(json::Get(doc, "cards", "{}"));
  const auto graph =
      json::Object(json::Get(json::Object(project), "canvas", "{}"));
  std::vector<std::string> missing;
  auto number = [](const json::Members& value, const std::string& key,
                   double fallback) {
    return value.contains(key) ? std::stod(value.at(key)) : fallback;
  };
  auto scene = PlacementScene(
      graph, read, action >= 0, missing, [&](const std::string& id) {
        const auto place = json::Object(json::Get(positions, id, "{}"));
        const auto coord = [&](const char* key) -> std::optional<double> {
          if (place.contains(key)) return std::stod(place.at(key));
          return std::nullopt;
        };
        return std::pair{coord("x"), coord("y")};
      });
  if (missing.empty() && action < 0) return text;
  for (const auto& raw : json::Array(json::Get(doc, "notes", "[]"))) {
    const auto b = json::Object(raw);
    scene.notes.push_back({json::Text(b, "id"), number(b, "x", 0),
                           number(b, "y", 0), number(b, "width", 240),
                           number(b, "height", 120), json::Text(b, "card")});
  }
  if (action == 0) {
    for (const auto& raw : json::Array(json::Get(doc, "groups", "[]"))) {
      const auto group = json::Object(raw);
      if (!json::Text(group, "scope").empty()) continue;
      auto& members = scene.groups.emplace_back();
      for (const auto& id : json::Array(json::Get(group, "cards", "[]")))
        members.push_back(json::String(id));
    }
  }
  if (action == 1) {
    // Moves and port sorting use the same positions as the displayed canvas.
    for (const auto& placed : layout::place_missing(scene, missing).cards)
      for (auto& card : scene.cards)
        if (card.id == placed.id) {
          card.x = placed.x;
          card.y = placed.y;
          break;
        }
  }
  if (measurements) {
    const auto measured = MeasuredScene(*measurements);
    scene.grid = measured.grid;
    scene.snap = measured.snap;
    for (auto& card : scene.cards) {
      const auto found =
          std::find_if(measured.cards.begin(), measured.cards.end(),
                       [&](const auto& value) { return value.id == card.id; });
      if (found == measured.cards.end()) continue;
      auto covers = [](const auto& required, const auto& ports) {
        return std::all_of(
            required.begin(), required.end(), [&](const auto& port) {
              return std::any_of(
                  ports.begin(), ports.end(),
                  [&](const auto& p) { return p.name == port.name; });
            });
      };
      if (!covers(card.inputs, found->inputs) ||
          !covers(card.outputs, found->outputs))
        continue;
      const auto x = card.x, y = card.y;
      card = *found;
      card.x = x;
      card.y = y;
      auto saved_order = [&](auto& ports, const std::string& key) {
        if (!positions.contains(card.id)) return;
        const auto entry = json::Object(positions.at(card.id));
        if (!entry.contains(key)) return;
        std::vector<std::string> names;
        for (const auto& raw : json::Array(entry.at(key))) {
          const auto name = json::String(raw);
          if (!std::ranges::contains(names, name) &&
              std::any_of(ports.begin(), ports.end(),
                          [&](const auto& p) { return p.name == name; }))
            names.push_back(name);
        }
        for (const auto& port : ports)
          if (!std::ranges::contains(names, port.name))
            names.push_back(port.name);
        for (size_t i = 0; i < ports.size(); ++i) ports[i].name = names[i];
      };
      saved_order(card.inputs, "inputOrder");
      saved_order(card.outputs, "outputOrder");
    }
    for (auto& note : scene.notes)
      for (const auto& size : measured.notes)
        if (size.id == note.id) {
          note.width = size.width;
          note.height = size.height;
        }
    const auto boundary =
        json::Object(json::Get(json::Object(project), "boundary", "{}"));
    const auto places = json::Object(json::Get(doc, "boundary", "{}"));
    auto bar = [&](const std::string& side, auto& destination) {
      for (const auto& raw : json::Array(json::Get(boundary, side, "[]"))) {
        const auto end = json::Object(raw);
        destination.ends.push_back({json::Text(end, "name"),
                                    json::Text(end, "card"),
                                    json::Text(end, "port")});
      }
      if (places.contains(side)) {
        const auto at = json::Object(places.at(side));
        destination.at = layout::Point{number(at, "x", 0), number(at, "y", 0)};
      }
    };
    bar("inputs", scene.inputs);
    bar("outputs", scene.outputs);
  }
  if (move) {
    if (!std::isfinite(move->dx) || !std::isfinite(move->dy) ||
        !std::isfinite(move->snap) || move->snap < 0)
      throw LayoutFailure("move coordinates and grid must be finite");
    auto has = [](const auto& ids, const std::string& id) {
      return std::ranges::contains(ids, id);
    };
    auto snap = [&](double value) {
      return move->snap > 0 ? std::floor(value / move->snap + 0.5) * move->snap
                            : value;
    };
    const auto dx = move->cards.empty() ? move->dx : snap(move->dx);
    const auto dy = move->cards.empty() ? move->dy : snap(move->dy);
    for (const auto& id : move->cards) {
      auto card =
          std::find_if(scene.cards.begin(), scene.cards.end(),
                       [&](const auto& value) { return value.id == id; });
      if (card == scene.cards.end())
        throw LayoutFailure("moved Card is missing: " + id);
      const auto from_x = card->x, from_y = card->y;
      card->x = snap(card->x) + dx;
      card->y = snap(card->y) + dy;
      auto entry = json::Object(json::Get(positions, id, "{}"));
      entry["x"] = std::to_string(card->x);
      entry["y"] = std::to_string(card->y);
      // Its junctions go with the Card.
      if (entry.contains("junctions")) {
        auto junctions = json::Array(entry.at("junctions"));
        for (auto& raw : junctions) {
          auto junction = json::Object(raw);
          junction["x"] =
              std::to_string(number(junction, "x", 0) + card->x - from_x);
          junction["y"] =
              std::to_string(number(junction, "y", 0) + card->y - from_y);
          raw = json::Encode(junction);
        }
        entry["junctions"] = json::Encode(junctions);
      }
      positions[id] = json::Encode(entry);
    }
    auto notes = json::Array(json::Get(doc, "notes", "[]"));
    for (auto& raw : notes) {
      auto note = json::Object(raw);
      if (!has(move->notes, json::Text(note, "id"))) continue;
      note["x"] = std::to_string(std::round(number(note, "x", 0) + dx));
      note["y"] = std::to_string(std::round(number(note, "y", 0) + dy));
      raw = json::Encode(note);
    }
    if (!move->notes.empty()) doc["notes"] = json::Encode(notes);
  }
  const auto proposal =
      action < 0 ? layout::place_missing(scene, missing)
      : action == 0
          ? layout::arrange(scene)
          : layout::untangle(scene,
                             move ? move->cards : std::vector<std::string>{});
  for (const auto& p : proposal.cards) {
    auto position = json::Object(json::Get(positions, p.id, "{}"));
    position["x"] = std::to_string(p.x);
    position["y"] = std::to_string(p.y);
    positions[p.id] = json::Encode(position);
  }
  for (const auto& order : proposal.port_orders) {
    if (move && move->cards.empty()) break;
    auto position = json::Object(json::Get(positions, order.id, "{}"));
    std::vector<std::string> inputs, outputs;
    for (const auto& name : order.inputs) inputs.push_back(json::Quote(name));
    for (const auto& name : order.outputs) outputs.push_back(json::Quote(name));
    position["inputOrder"] = json::Encode(inputs);
    position["outputOrder"] = json::Encode(outputs);
    positions[order.id] = json::Encode(position);
  }
  if (action == 0) {
    // Arrange places the junctions anew: those of outputs with enough inputs,
    // and those a person placed on outputs with fewer, which it keeps.
    std::set<layout::OutputKey> kept;
    for (const auto& card : scene.cards) {
      if (!positions.contains(card.id)) continue;
      auto position = json::Object(positions.at(card.id));
      for (const auto& raw :
           json::Array(json::Get(position, "junctions", "[]")))
        kept.insert({card.id, json::Text(json::Object(raw), "port")});
      if (position.erase("junctions"))
        positions[card.id] = json::Encode(position);
    }
    std::map<std::string, std::vector<std::string>> placed;
    for (const auto& j : layout::junctions(scene, proposal, kept))
      placed[j.card].push_back(
          json::Encode(json::Members{{"port", json::Quote(j.port)},
                                     {"x", std::to_string(j.x)},
                                     {"y", std::to_string(j.y)}}));
    for (const auto& [id, list] : placed) {
      auto position = json::Object(json::Get(positions, id, "{}"));
      position["junctions"] = json::Encode(list);
      positions[id] = json::Encode(position);
    }
  }
  if (action >= 0) {
    auto notes = json::Array(json::Get(doc, "notes", "[]"));
    for (auto& raw : notes) {
      auto note = json::Object(raw);
      for (const auto& p : proposal.notes)
        if (p.id == json::Text(note, "id")) {
          note["x"] = std::to_string(p.x);
          note["y"] = std::to_string(p.y);
        }
      raw = json::Encode(note);
    }
    if (!proposal.notes.empty()) doc["notes"] = json::Encode(notes);
  }
  doc["cards"] = json::Encode(positions);
  if (action == 0) doc.erase("boundary");
  return json::Encode(doc);
}

auto CompleteLayout(const std::string& project, const std::string& text,
                    const LayoutRead& read) -> std::string {
  return TransformLayout(project, text, read, -1);
}
auto ArrangeProjectLayout(const std::string& project, const std::string& text,
                          const LayoutRead& read, bool untangle,
                          const Tsugumi::Host::LayoutSceneT* measurements)
    -> std::string {
  return TransformLayout(project, text, read, untangle ? 1 : 0, measurements);
}

auto MoveProjectLayout(const std::string& project, const std::string& text,
                       const LayoutRead& read,
                       const Tsugumi::Host::ProjectMoveT& move) -> std::string {
  return TransformLayout(project, text, read, 1, move.scene.get(), &move);
}

auto PrepareLayoutSave(SavePlan& plan, const LayoutRead& read,
                       const SourcePatches& patches) -> void {
  auto& changes = plan.changes;
  // A layout in a change: layout.bin bytes, or its JSON view (a model writes
  // the view; it is saved as layout.bin and the notes' Markdown files).
  struct Edit {
    size_t index;
    std::string view;
    bool source;
    bool written = false;  // given as a JSON view, with the notes' text
    bool validated = false;
  };
  struct Project {
    size_t index;
    std::string text;
    bool source;
  };
  std::map<std::string, Project> projects;
  std::map<std::string, Edit> layouts;
  std::set<std::string> deleted_projects;
  const auto current_view = [&](const std::string& prefix) {
    const auto file = read(prefix + "layout.bin");
    return file ? file->text : std::string("{}");
  };
  const auto view_of = [&](const std::string& prefix, const std::string& bytes,
                           bool& written) {
    written = bytes.starts_with('{');
    if (written) return bytes;
    return LayoutView(bytes, SplitLayoutView(current_view(prefix)).notes);
  };
  for (size_t i = 0; i < changes.size(); ++i) {
    const auto& value = changes[i]->value;
    if (auto project = value.AsSetProject())
      projects[""] = {i, project->json, false};
    if (auto layout = value.AsSetLayout()) {
      bool written = false;
      auto view =
          view_of("", std::string(layout->layout.begin(), layout->layout.end()),
                  written);
      layouts[""] = {i, std::move(view), false, written};
    }
    const auto* put = value.AsPutSource();
    const auto* patch = value.AsPatchSource();
    const auto* remove = value.AsRemoveSource();
    if (!put && !patch && !remove) continue;
    const auto& path = put ? put->path : patch ? patch->path : remove->path;
    const bool layout = IsExternalDocument(path, "layout.bin");
    const bool project = IsExternalDocument(path, "tsugumi.json");
    if (!layout && !project) continue;
    const auto prefix = path.substr(0, path.size() - (layout ? 10 : 12));
    if (remove) {
      if (project) deleted_projects.insert(prefix);
      if (layout) layouts[prefix] = {i, "{}", true};
      continue;
    }
    if (patch && layout)
      throw LayoutFailure("layout.bin is binary; save its JSON view instead");
    std::string text;
    if (put)
      text.assign(put->bytes.begin(), put->bytes.end());
    else {
      const auto file = read(path);
      if (!file) throw LayoutFailure("missing project source for patch");
      text = Patched(*file, *patch, patches);
    }
    if (layout) {
      bool written = false;
      auto view = view_of(prefix, text, written);
      layouts[prefix] = {i, std::move(view), true, written};
    } else {
      projects[prefix] = {i, std::move(text), true};
    }
  }
  for (const auto& prefix : deleted_projects) layouts.erase(prefix);
  for (const auto& [prefix, project] : projects) {
    if (deleted_projects.contains(prefix)) continue;
    const auto layout_path = prefix + "layout.bin";
    const auto previous = read(prefix + "tsugumi.json");
    const auto before = previous
                            ? CardIds(previous->text, prefix + "tsugumi.json")
                            : std::set<std::string>{};
    const auto after = CardIds(project.text, prefix + "tsugumi.json");
    std::set<std::string> removed;
    for (const auto& id : before)
      if (!after.contains(id)) removed.insert(id);
    if (removed.empty()) continue;
    const auto file = read(layout_path);
    const auto old = layouts.contains(prefix) ? layouts.at(prefix).view
                     : file                   ? file->text
                                              : "{}";
    const auto cleaned = ValidateLayout(old, removed);
    if (layouts.contains(prefix)) {
      layouts.at(prefix).view = cleaned;
      layouts.at(prefix).validated = true;
    } else if (cleaned != old) {
      const auto i = changes.size();
      if (project.source)
        EditSource(plan, layout_path, file ? file->hash.value_or("") : "",
                   std::string{});
      else
        AddChange(plan, Tsugumi::RPC::SetLayoutT{});
      layouts[prefix] = {i, cleaned, project.source, false, true};
    }
  }
  for (const auto& [prefix, layout] : layouts) {
    auto& value = changes.at(layout.index)->value;
    if (value.AsRemoveSource() && layout.view == "{}") continue;
    const auto view =
        layout.validated ? layout.view : ValidateLayout(layout.view);
    const auto split = SplitLayoutView(view);
    if (layout.source) {
      Tsugumi::RPC::PutSourceT put;
      put.path = prefix + "layout.bin";
      if (auto previous = value.AsPutSource())
        put.base_hash = previous->base_hash;
      else if (auto remove = value.AsRemoveSource())
        put.base_hash = remove->base_hash;
      put.bytes.assign(split.layout.begin(), split.layout.end());
      value.Set(std::move(put));
    } else {
      value.AsSetLayout()->layout.assign(split.layout.begin(),
                                         split.layout.end());
    }
    if (!layout.written) continue;
    // A written view also says what its notes read.
    const auto before = SplitLayoutView(current_view(prefix)).notes;
    for (const auto& [id, text] : split.notes) {
      const auto was = before.find(id);
      if (was != before.end() && was->second == text) continue;
      EditSource(plan, NotePath(prefix, id),
                 was == before.end() ? "" : crypto::sha256_hex(was->second),
                 text);
    }
    for (const auto& [id, text] : before)
      if (!split.notes.contains(id))
        EditSource(plan, NotePath(prefix, id), crypto::sha256_hex(text),
                   std::nullopt);
  }
}
}  // namespace tsugumi::host
