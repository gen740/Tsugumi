// Placement and port ordering are pure operations on a measured document scope.
#include "host/layout.hh"

#include <algorithm>
#include <cmath>
#include <limits>
#include <set>
#include <utility>

namespace tsugumi::layout {
auto sorted_unique(std::vector<double> list) -> std::vector<double> {
  std::sort(list.begin(), list.end());
  list.erase(std::unique(list.begin(), list.end()), list.end());
  return list;
}

namespace {
auto card_of(std::vector<Card>& cards, const std::string& id) -> Card* {
  auto i = std::find_if(cards.begin(), cards.end(),
                        [&](const Card& c) { return c.id == id; });
  return i == cards.end() ? nullptr : &*i;
}
auto port_of(const std::vector<Port>& ports, const std::string& name)
    -> const Port* {
  auto i = std::find_if(ports.begin(), ports.end(),
                        [&](const Port& p) { return p.name == name; });
  return i == ports.end() ? nullptr : &*i;
}
auto names(const std::vector<Port>& ports) -> std::vector<std::string> {
  std::vector<std::string> out;
  for (const auto& p : ports) out.push_back(p.name);
  return out;
}
// Bars stay horizontal in both flow directions, as the inner canvas draws them.
auto with_bars(const Scene& scene, std::vector<Card>& cards,
               std::vector<Wire>& wires, bool placed) -> void {
  if (scene.inputs.ends.empty() && scene.outputs.ends.empty()) return;
  double left = 0, top = 0, right = 240, bottom = 120;
  if (!cards.empty()) {
    left = top = std::numeric_limits<double>::infinity();
    right = bottom = -std::numeric_limits<double>::infinity();
    for (const auto& c : cards) {
      left = std::min(left, c.x);
      top = std::min(top, c.y);
      right = std::max(right, c.x + c.width);
      bottom = std::max(bottom, c.y + c.height);
    }
  }
  const double width = std::max(
      right - left, static_cast<double>(std::max(scene.inputs.ends.size(),
                                                 scene.outputs.ends.size())) *
                            110 +
                        40);
  const double x = (left + right - width) / 2;
  for (bool output : {false, true}) {
    const auto& bar = output ? scene.outputs : scene.inputs;
    const std::string id =
        std::string(1, '\0') + (output ? "outputs" : "inputs");
    const auto at =
        placed && bar.at ? *bar.at : Point{x, output ? bottom + 56 : top - 96};
    Card c;
    c.id = id;
    c.x = at.x;
    c.y = at.y;
    c.width = width;
    c.height = 40;
    for (size_t i = 0; i < bar.ends.size(); ++i) {
      const auto& e = bar.ends[i];
      (output ? c.inputs : c.outputs)
          .push_back({e.name,
                      width * static_cast<double>(i + 1) /
                          static_cast<double>(bar.ends.size() + 1),
                      output ? 0.0 : 40.0});
      if (!e.card.empty())
        wires.push_back(output ? Wire{e.card, e.port, id, e.name}
                               : Wire{id, e.name, e.card, e.port});
    }
    cards.push_back(std::move(c));
  }
}
auto orders(std::vector<Card> cards, const std::vector<Wire>& wires,
            bool arrange) -> std::vector<PortOrder> {
  const auto original = cards;
  auto score = [&](std::vector<Card>& cs) {
    std::vector<WireEnds> ends;
    for (const auto& w : wires) {
      const auto* f = card_of(cs, w.from);
      const auto* t = card_of(cs, w.to);
      const auto* a = f ? port_of(f->outputs, w.from_port) : nullptr;
      const auto* b = t ? port_of(t->inputs, w.to_port) : nullptr;
      if (a && b)
        ends.push_back(
            {{f->x + a->x, f->y + a->y}, {t->x + b->x, t->y + b->y}});
    }
    std::vector<Rect> obstacles;
    for (const auto& c : cs) obstacles.push_back({c.x, c.y, c.width, c.height});
    const auto paths = route_wires(obstacles, ends);
    double length = 0;
    for (const auto& path : paths)
      for (size_t j = 1; j < path.size(); ++j)
        length +=
            std::hypot(path[j].x - path[j - 1].x, path[j].y - path[j - 1].y);
    return std::pair{crossing_pairs(paths, ends), length};
  };
  auto best = score(cards);
  int trials = 0;
  bool done = false;
  for (int pass = 0; pass < 4 && !done; ++pass) {
    bool improved = false;
    for (bool output : {true, false}) {
      if (done || (best.first == 0 && (output || !arrange))) continue;
      for (size_t i = 0; i < cards.size() && !done; ++i) {
        const auto& c = cards[i];
        if (!c.reorderable) continue;
        const auto& ports = output ? c.outputs : c.inputs;
        if (ports.size() < 2 || (best.first == 0 && ports.size() < 3)) continue;
        struct Attached {
          std::string name;
          size_t slot;
          double value;
          double source_y;
        };
        std::vector<Attached> attached;
        for (size_t slot = 0; slot < ports.size(); ++slot) {
          const auto& p = ports[slot];
          double sum = 0;
          size_t count = 0;
          double source_y = 0;
          for (const auto& w : wires) {
            if (output ? w.from != c.id || w.from_port != p.name
                       : w.to != c.id || w.to_port != p.name)
              continue;
            const auto* other = card_of(cards, output ? w.to : w.from);
            const auto* port =
                other ? port_of(output ? other->inputs : other->outputs,
                                output ? w.to_port : w.from_port)
                      : nullptr;
            if (port) {
              sum += other->x + port->x;
              source_y += other->y + port->y;
              ++count;
            }
          }
          if (count)
            attached.push_back({p.name, slot, sum / static_cast<double>(count),
                                source_y / static_cast<double>(count)});
        }
        auto sorted = attached;
        std::sort(sorted.begin(), sorted.end(),
                  [](const Attached& a, const Attached& b) {
                    return a.value != b.value ? a.value < b.value
                                              : a.slot < b.slot;
                  });
        auto consider = [&](const std::vector<Attached>& order) {
          const auto& current = output ? cards[i].outputs : cards[i].inputs;
          bool changed = false;
          for (size_t j = 0; j < order.size(); ++j) {
            const auto slot = attached[j].slot;
            changed |= current[slot].name != order[j].name;
          }
          if (!changed || trials >= 96) return;
          ++trials;
          auto proposed = cards;
          auto& moved = output ? proposed[i].outputs : proposed[i].inputs;
          for (size_t j = 0; j < order.size(); ++j)
            moved[attached[j].slot].name = order[j].name;
          const auto candidate = score(proposed);
          if (candidate.first > best.first ||
              (candidate.first == best.first &&
               (!arrange || candidate.second >= best.second - 0.01)))
            return;
          cards = std::move(proposed);
          best = candidate;
          improved = true;
        };
        // An input from above the nearest row of parents can bypass the
        // whole fan. Try its two outside slots as well as horizontal order.
        // Keep the connection names and the relative order of the other inputs.
        if (arrange && !output && sorted.size() >= 3) {
          const auto [early, late] =
              std::minmax_element(sorted.begin(), sorted.end(),
                                  [](const Attached& a, const Attached& b) {
                                    return a.source_y < b.source_y;
                                  });
          if (late->source_y - early->source_y > cards[i].height) {
            auto outside = sorted;
            std::rotate(outside.begin(),
                        outside.begin() + (early - sorted.begin()),
                        outside.begin() + (early - sorted.begin()) + 1);
            consider(outside);
            std::rotate(outside.begin(), outside.begin() + 1, outside.end());
            consider(outside);
          }
        }
        if (best.first > 0) consider(sorted);
        done = trials >= 96;
      }
    }
    if (!improved) break;
  }
  std::vector<PortOrder> out;
  for (size_t i = 0; i < cards.size(); ++i) {
    auto ins = names(cards[i].inputs), outs = names(cards[i].outputs);
    if (ins != names(original[i].inputs) || outs != names(original[i].outputs))
      out.push_back({cards[i].id, std::move(ins), std::move(outs)});
  }
  return out;
}
}  // namespace

auto untangle(const Scene& scene, const std::vector<std::string>& around)
    -> Proposal {
  auto cards = scene.cards;
  auto wires = scene.wires;
  with_bars(scene, cards, wires, true);
  if (!around.empty()) {
    const std::set<std::string> moved(around.begin(), around.end());
    if (std::none_of(wires.begin(), wires.end(), [&](const Wire& w) {
          return moved.contains(w.from) != moved.contains(w.to);
        }))
      return {};
    auto neighbors = moved;
    for (const auto& w : wires) {
      if (moved.contains(w.from)) neighbors.insert(w.to);
      if (moved.contains(w.to)) neighbors.insert(w.from);
    }
    for (auto& c : cards)
      c.reorderable = c.reorderable && neighbors.contains(c.id);
  }
  Proposal out;
  out.port_orders = orders(std::move(cards), wires, false);
  return out;
}
auto arrange(const Scene& scene) -> Proposal {
  const double grid = scene.grid > 0 ? scene.grid : 20;
  auto placed = place(scene);
  auto cards = scene.cards;
  auto wires = scene.wires;
  for (auto& c : cards) {
    const auto p = std::find_if(placed.cards.begin(), placed.cards.end(),
                                [&](const Place& p) { return p.id == c.id; });
    c.x = p->x;
    c.y = p->y;
    if (scene.snap) {
      c.x = std::floor(c.x / grid + 0.5) * grid;
      c.y = std::floor(c.y / grid + 0.5) * grid;
    }
  }
  with_bars(scene, cards, wires, false);
  auto reordered = orders(std::move(cards), wires, true);
  if (!reordered.empty()) {
    auto input = scene;
    for (const auto& o : reordered) {
      auto* c = card_of(input.cards, o.id);
      for (size_t i = 0; i < c->inputs.size(); ++i)
        c->inputs[i].name = o.inputs[i];
      for (size_t i = 0; i < c->outputs.size(); ++i)
        c->outputs[i].name = o.outputs[i];
    }
    placed = place(input);
  }
  placed.port_orders = std::move(reordered);
  return placed;
}
auto junctions(const Scene& scene, const Proposal& arranged,
               const std::set<OutputKey>& kept) -> std::vector<Junction> {
  const double grid = scene.grid > 0 ? scene.grid : 20;
  auto cards = scene.cards;
  for (auto& c : cards) {
    for (const auto& p : arranged.cards)
      if (p.id == c.id) {
        c.x = p.x;
        c.y = p.y;
      }
    for (const auto& o : arranged.port_orders)
      if (o.id == c.id) {
        for (size_t i = 0; i < c.inputs.size() && i < o.inputs.size(); ++i)
          c.inputs[i].name = o.inputs[i];
        for (size_t i = 0; i < c.outputs.size() && i < o.outputs.size(); ++i)
          c.outputs[i].name = o.outputs[i];
      }
  }
  auto at = [&](const std::string& id, const std::string& name,
                bool output) -> std::optional<Point> {
    auto* c = card_of(cards, id);
    if (!c) return std::nullopt;
    const auto* p = port_of(output ? c->outputs : c->inputs, name);
    if (!p) return std::nullopt;
    return Point{c->x + p->x, c->y + p->y};
  };
  std::vector<Junction> out;
  std::set<std::pair<std::string, std::string>> done;
  for (const auto& first : scene.wires) {
    // A Draft's unnamed anchor is no output of its own.
    if (first.from_port.empty() ||
        !done.insert({first.from, first.from_port}).second)
      continue;
    const auto source = at(first.from, first.from_port, true);
    if (!source) continue;
    std::set<std::pair<std::string, std::string>> seen;
    std::vector<Point> inputs;
    for (const auto& w : scene.wires)
      if (w.from == first.from && w.from_port == first.from_port &&
          seen.insert({w.to, w.to_port}).second)
        if (const auto p = at(w.to, w.to_port, false)) inputs.push_back(*p);
    if (inputs.size() < (kept.contains({first.from, first.from_port})
                             ? junction_inputs
                             : junction_fan))
      continue;
    const double along = source->y;
    const double across = source->x;
    double nearest = std::numeric_limits<double>::infinity();
    double low = across, high = across;
    std::vector<double> sides;
    for (const auto& p : inputs) {
      nearest = std::min(nearest, p.y);
      low = std::min(low, p.x);
      high = std::max(high, p.x);
      sides.push_back(p.x);
    }
    // Along the flow: in the middle of the free lane between the output and
    // its nearest input, past the Cards between them that reach into it.
    // An input level with or before the output: two grids past it.
    double lane_low = along, lane_high = nearest;
    if (nearest > along) {
      for (bool moved = true; moved;) {
        moved = false;
        for (const auto& card : cards) {
          if (card.x >= high || card.x + card.width <= low) continue;
          const double bottom = card.y + card.height;
          if (card.y <= lane_low && bottom > lane_low && bottom < lane_high) {
            lane_low = bottom;
            moved = true;
          }
          if (card.y < lane_high && bottom >= lane_high && card.y > lane_low) {
            lane_high = card.y;
            moved = true;
          }
        }
      }
    }
    double j_along = nearest > along ? lane_low + (lane_high - lane_low) / 2
                                     : along + 2 * grid;
    // On the grid along the flow only (across it the trunk follows the
    // inputs), when that keeps it inside the lane.
    if (scene.snap) {
      const double snapped = std::floor(j_along / grid + 0.5) * grid;
      if (snapped > lane_low && (nearest <= along || snapped < lane_high))
        j_along = snapped;
    }
    // Across the flow: at the median of the inputs, so the trunk carries the
    // wire to them and the branches are short; then clear of the Cards.
    std::sort(sides.begin(), sides.end());
    const size_t middle = sides.size() / 2;
    double j_across = sides.size() % 2
                          ? sides[middle]
                          : (sides[middle - 1] + sides[middle]) / 2;
    const double margin = grid / 2;
    for (size_t pass = 0; pass <= cards.size(); ++pass) {
      bool moved = false;
      for (const auto& card : cards) {
        const double left = card.x - margin;
        const double right = card.x + card.width + margin;
        if (j_along <= card.y || j_along >= card.y + card.height ||
            j_across <= left || j_across >= right)
          continue;
        j_across = j_across - left <= right - j_across ? left : right;
        moved = true;
      }
      if (!moved) break;
    }
    out.push_back({first.from, first.from_port, j_across, j_along});
  }
  return out;
}
}  // namespace tsugumi::layout
