#include "host/layout_service.hh"

#include <algorithm>
#include <cmath>
#include <map>
#include <set>

#include "agent/wire.hh"
#include "host/layout.hh"
#include "host/layout_file.hh"
#include "host/layout_saving.hh"
#include "tsugumi/document/document.hh"
#include "tsugumi/document/text.hh"
#include "tsugumi/util/json_object.hh"

namespace tsugumi::host {
namespace R = Tsugumi::Host;
namespace {
[[noreturn]] auto invalid_layout(const std::string& message) -> void {
  throw LayoutFailure(message);
}
// Reject non-finite/unbounded geometry before sorting or converting to integer
// grid constraints. The transport already validates all required
// vectors/tables.
auto measured(double v, const std::string& field) -> double {
  if (!std::isfinite(v) || std::abs(v) > 1e7)
    throw LayoutFailure(field +
                        ": must be finite and within [-10000000, 10000000]");
  return v;
}
auto size(double v, const std::string& field) -> double {
  if (measured(v, field) < 0)
    throw LayoutFailure(field + ": must be nonnegative");
  return v;
}
auto scene_of(const R::LayoutScene& in) -> layout::Scene {
  layout::Scene s;
  s.grid = in.grid() == 0 ? 20 : measured(in.grid(), "scene.grid");
  if (s.grid < 1) throw LayoutFailure("layout grid must be at least 1");
  s.snap = in.snap();
  auto ports = [](const auto* ps, const std::string& field) {
    std::vector<layout::Port> out;
    std::set<std::string> names;
    if (ps)
      for (const auto* p : *ps) {
        const auto name = p->name()->string_view();
        // Drafts have an unnamed visual anchor.
        if ((!name.empty() && !valid_name(name)) ||
            !names.insert(std::string(name)).second)
          throw LayoutFailure("invalid or duplicate layout port");
        const auto at = field + "[" + std::to_string(out.size()) + "]";
        out.push_back({p->name()->str(), measured(p->x(), at + ".x"),
                       measured(p->y(), at + ".y")});
      }
    return out;
  };
  std::set<std::string> ids;
  if (in.cards())
    for (const auto* c : *in.cards()) {
      const auto id = c->id()->str();
      if (!valid_name(id) || !ids.insert(id).second)
        throw LayoutFailure("invalid or duplicate layout Card id");
      const auto at = "scene.cards[" + std::to_string(s.cards.size()) + "]";
      s.cards.push_back(
          {id, measured(c->x(), at + ".x"), measured(c->y(), at + ".y"),
           size(c->width(), at + ".width"), size(c->height(), at + ".height"),
           ports(c->inputs(), at + ".inputs"),
           ports(c->outputs(), at + ".outputs"), c->reorderable()});
    }
  if (in.wires())
    for (const auto* w : *in.wires()) {
      if (!valid_name(w->from()->string_view()) ||
          !valid_name(w->to()->string_view()) ||
          (!w->from_port()->str().empty() &&
           !valid_name(w->from_port()->string_view())) ||
          (!w->to_port()->str().empty() &&
           !valid_name(w->to_port()->string_view())))
        throw LayoutFailure("invalid layout wire endpoint");
      s.wires.push_back({w->from()->str(), w->from_port()->str(),
                         w->to()->str(), w->to_port()->str()});
    }
  auto boxes = [](const auto* bs, const std::string& field) {
    std::vector<layout::Box> out;
    if (bs)
      for (const auto* b : *bs) {
        const auto at = field + "[" + std::to_string(out.size()) + "]";
        out.push_back({b->id()->str(), measured(b->x(), at + ".x"),
                       measured(b->y(), at + ".y"),
                       size(b->width(), at + ".width"),
                       size(b->height(), at + ".height")});
      }
    return out;
  };
  s.notes = boxes(in.notes(), "scene.notes");
  auto bar = [](const R::LayoutBar* b, const std::string& field) {
    layout::Bar out;
    if (!b) return out;
    if (b->ends())
      for (const auto* e : *b->ends()) {
        if (!valid_name(e->name()->string_view()) ||
            !valid_name(e->card()->string_view()) ||
            (!e->port()->str().empty() &&
             !valid_name(e->port()->string_view())))
          throw LayoutFailure("invalid layout boundary endpoint");
        out.ends.push_back(
            {e->name()->str(), e->card()->str(), e->port()->str()});
      }
    if (b->x().has_value() != b->y().has_value())
      throw LayoutFailure("layout bar needs both coordinates");
    if (b->x())
      out.at = layout::Point{measured(*b->x(), field + ".x"),
                             measured(*b->y(), field + ".y")};
    return out;
  };
  s.inputs = bar(in.inputs(), "scene.inputs");
  s.outputs = bar(in.outputs(), "scene.outputs");
  return s;
}
}  // namespace

auto MeasuredScene(const R::LayoutSceneT& scene) -> layout::Scene {
  flatbuffers::FlatBufferBuilder builder;
  builder.Finish(R::LayoutScene::Pack(builder, &scene));
  return scene_of(
      *flatbuffers::GetRoot<R::LayoutScene>(builder.GetBufferPointer()));
}

auto layout_without_cards(const std::string& text,
                          const std::set<std::string>& gone) -> std::string {
  auto root = schema::capture(text);
  auto object = [](hosq::DomView value) {
    if (!value.is<hosq::DomKind::Object>())
      invalid_layout("layout: expected object");
  };
  auto array = [](hosq::DomRef value) -> hosq::DomArrayRef {
    if (!value.exists()) return {};
    if (auto items = value.as<hosq::DomKind::Array>()) return *items;
    invalid_layout("layout: expected array");
  };
  auto string = [](hosq::DomView value) {
    if (auto id = value.as<std::string>()) return *id;
    invalid_layout("layout: expected string");
  };
  auto removed = [&](const std::string& key) {
    return gone.contains(key.substr(0, key.find('/')));
  };
  bool changed = false;
  object(root);
  for (const auto* name : {"cards", "boundaries"}) {
    auto cards = root[name];
    if (!cards.exists()) continue;
    object(cards);
    std::vector<std::string> keys;
    cards.view().for_each_pair([&](hosq::DomView key, hosq::DomView) {
      auto id = string(key);
      if (removed(id)) keys.push_back(std::move(id));
    });
    for (const auto& key : keys) changed |= cards.erase(key);
  }
  for (auto note : array(root["notes"])) {
    object(note);
    const auto scope = note.contains("scope") ? string(note["scope"]) : "";
    if (note.contains("card")) {
      const auto id = string(note["card"]);
      if (removed(scope.empty() ? id : scope + "/" + id))
        changed |= note.erase("card");
    }
  }
  for (auto group : array(root["groups"])) {
    object(group);
    for (const auto* name : {"cards", "outputs"}) {
      auto list = group[name];
      std::vector<size_t> indices;
      size_t i = 0;
      for (auto item : array(list)) {
        if (std::string_view(name) == "cards") {
          if (removed(string(item))) indices.push_back(i);
        } else {
          object(item);
          if (item.contains("card") && removed(string(item["card"])))
            indices.push_back(i);
        }
        ++i;
      }
      for (auto it = indices.rbegin(); it != indices.rend(); ++it)
        changed |= list.erase(*it);
    }
  }
  return changed ? schema::pretty_text(schema::text(root)) : text;
}

auto ValidateLayout(const std::string& text,
                    const std::set<std::string>& removed) -> std::string {
  if (text.size() > 8 * 1024 * 1024) invalid_layout("layout exceeds 8 MiB");
  SplitLayoutView(text);
  return layout_without_cards(text, removed);
}

auto VersionCanvas(const R::VersionCanvasRequest& in) -> R::VersionCanvasT {
  R::VersionCanvasT result;
  // A version's layout.bin; nothing is placed when it cannot be read.
  Tsugumi::Layout::LayoutT saved;
  if (const auto* bytes = in.layout(); bytes && bytes->size()) {
    const std::string layout(reinterpret_cast<const char*>(bytes->data()),
                             bytes->size());
    if (document_text::verify(document_text::Schema::Layout, layout))
      document_text::root<Tsugumi::Layout::Layout>(layout).UnPackTo(&saved);
  }
  std::map<std::string, const Tsugumi::Layout::CardPlaceT*> positions;
  for (const auto& place : saved.cards)
    positions.emplace(place->key, place.get());
  layout::Scene scene;
  std::vector<std::string> missing;
  std::map<std::string, size_t> index;
  if (in.cards())
    for (const auto* entry : *in.cards()) {
      auto card = std::make_unique<R::VersionCanvasCardT>();
      card->id = entry->id()->str();
      card->kind = entry->kind();
      card->fan = entry->fan();
      const auto at = positions.find(card->id);
      const auto* position = at != positions.end() ? at->second : nullptr;
      const auto x = position ? position->x : std::nullopt;
      const auto y = position ? position->y : std::nullopt;
      if (x && y) {
        card->x = *x;
        card->y = *y;
      } else {
        missing.push_back(card->id);
      }
      index[card->id] = result.cards.size();
      result.cards.push_back(std::move(card));
    }
  if (in.wires())
    for (const auto* entry : *in.wires()) {
      const auto from = entry->from()->str(), to = entry->to()->str();
      if (!index.contains(from) || !index.contains(to)) continue;
      auto wire = std::make_unique<R::VersionCanvasWireT>();
      wire->from = from;
      wire->to = to;
      result.wires.push_back(std::move(wire));
      scene.wires.push_back({from, {}, to, {}});
    }
  if (!missing.empty()) {
    // Reserve room for the preview's Card and any ports shown on its outline.
    for (const auto& card : result.cards) {
      const double port_span = 64.0 * card->fan + 24;
      scene.cards.push_back({card->id,
                             card->x,
                             card->y,
                             std::max(320.0, port_span),
                             120.0,
                             {},
                             {},
                             false});
    }
    for (const auto& p : layout::place_missing(scene, missing).cards) {
      auto& card = *result.cards[index.at(p.id)];
      card.x = p.x;
      card.y = p.y;
    }
  }
  return result;
}

auto LayoutHandles(R::RequestPayload type) -> bool {
  return type == R::RequestPayload::LayoutValidateRequest ||
         type == R::RequestPayload::LayoutCompleteRequest ||
         type == R::RequestPayload::VersionCanvasRequest;
}
auto LayoutHandle(const R::Request& req, uint64_t id) -> std::string {
  if (const auto* v = req.value_as_LayoutCompleteRequest())
    return agent::wire::HostReply(id, CompletePositions(*v));
  if (const auto* v = req.value_as_LayoutValidateRequest()) {
    std::set<std::string> removed;
    if (v->removed_cards())
      for (const auto* card : *v->removed_cards()) removed.insert(card->str());
    R::LayoutValidatedT result;
    result.json = ValidateLayout(v->json()->str(), removed);
    return agent::wire::HostReply(id, std::move(result));
  }
  if (const auto* v = req.value_as_VersionCanvasRequest())
    return agent::wire::HostReply(id, VersionCanvas(*v));
  throw LayoutFailure("Unknown layout query");
}
}  // namespace tsugumi::host
