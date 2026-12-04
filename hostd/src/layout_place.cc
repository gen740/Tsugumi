// Placing a scope's Cards and notes (see layout.hh).
//
// Each graph is drawn in layers along the flow (layout_layers.cc). Graphs that
// have nothing to do with each other are laid out apart, then notes are packed in reading order
// in the free room next to the graphs.
#include <algorithm>
#include <cmath>
#include <cstddef>
#include <optional>

#include "host/layout.hh"
#include "host/layout_placement.hh"

namespace tsugumi::layout {
namespace {

using placement::ceil_to;
using placement::Components;
using placement::cover;
using placement::Edge;
using placement::floor_to;
using placement::FlowRect;
using placement::hits;
using placement::kBoxGap;
using placement::kLaneGap;
using placement::kLayerGap;
using placement::kSideGap;
using placement::lay_out;
using placement::Line;
using placement::Node;
using placement::place_box;
using placement::round_near;
using placement::union_rect;

// A row of unconnected graphs is at least this wide before it wraps.
constexpr double kShelfMin = 1200;

auto tenth(double v) -> double { return round_near(v * 10) / 10 + 0; }

// How wide a Card in Card draws a bar with this many ports.
auto bar_width(size_t ports) -> double {
  return static_cast<double>(ports) * 110 + 40;
}

struct Block {
  std::vector<int> list;
  std::vector<FlowRect> room;
  std::vector<Line> lines;
  FlowRect box;
};

}  // namespace

auto place(const Scene& scene) -> Proposal {
  const double grid = scene.grid > 0 ? scene.grid : 20;
  auto card_index = [&](const std::string& id) {
    for (size_t i = 0; i < scene.cards.size(); i++)
      if (scene.cards[i].id == id) return static_cast<int>(i);
    return -1;
  };
  auto slot = [](const std::vector<Port>& list, const std::string& name) {
    for (size_t i = 0; i < list.size(); i++)
      if (list[i].name == name) return static_cast<int>(i);
    return 0;
  };
  std::vector<Node> nodes;
  for (size_t i = 0; i < scene.cards.size(); i++) {
    const auto& c = scene.cards[i];
    Node n;
    n.card = static_cast<int>(i);
    n.across = c.width;
    n.along = c.height;
    for (const auto& p : c.inputs) n.inputs.push_back(p.x);
    for (const auto& p : c.outputs) n.outputs.push_back(p.x);
    nodes.push_back(std::move(n));
  }

  std::vector<Edge> edges;
  for (const auto& w : scene.wires) {
    const int f = card_index(w.from);
    const int t = card_index(w.to);
    if (f < 0 || t < 0 || f == t) continue;
    edges.push_back({f, slot(scene.cards[f].outputs, w.from_port), t,
                     slot(scene.cards[t].inputs, w.to_port), false});
  }

  // Bars are drawn above and below the inner Cards: they take part in the
  // order, and wires from them get a lane.
  auto add_bar = [&](const std::vector<BarEnd>& list, bool top) {
    if (std::none_of(list.begin(), list.end(),
                     [&](const BarEnd& e) { return card_index(e.card) >= 0; }))
      return;
    const double width = bar_width(list.size());
    std::vector<double> slots;
    for (size_t k = 0; k < list.size(); k++)
      slots.push_back((width * static_cast<double>(k + 1)) /
                      static_cast<double>(list.size() + 1));
    const int bar = static_cast<int>(nodes.size());
    Node n;
    n.bar = true;
    n.across = width;
    (top ? n.outputs : n.inputs) = slots;
    nodes.push_back(std::move(n));
    for (size_t k = 0; k < list.size(); k++) {
      const int c = card_index(list[k].card);
      if (c < 0) continue;
      if (top) {
        edges.push_back({bar, static_cast<int>(k), c,
                         slot(scene.cards[c].inputs, list[k].port), false});
      } else {
        edges.push_back({c, slot(scene.cards[c].outputs, list[k].port), bar,
                         static_cast<int>(k), false});
      }
    }
  };
  add_bar(scene.inputs.ends, true);
  add_bar(scene.outputs.ends, false);

  // Graphs that have nothing to do with each other are laid out apart.
  Components graphs(nodes.size());
  for (const auto& e : edges) graphs.join(e.from, e.to);
  auto members = graphs.groups();

  // What a Card in Card draws above and below these Cards.
  auto bar_rects =
      [&](const std::vector<FlowRect>& cards) -> std::vector<FlowRect> {
    const size_t inputs = scene.inputs.ends.size();
    const size_t outputs = scene.outputs.ends.size();
    if ((inputs == 0 && outputs == 0) || cards.empty()) return {};
    const FlowRect box = cover(cards);
    const double x = box.across;
    const double y = box.along;
    const double w = box.across_size;
    const double h = box.along_size;
    const double width = std::max(w, bar_width(std::max(inputs, outputs)));
    const double left = x + w / 2 - width / 2;
    return {FlowRect{left, y - 96, width, 40},
            FlowRect{left, y + h + 56, width, 40}};
  };

  // Each graph, nearest the start of the flow first.
  std::vector<Block> blocks;
  for (auto& list : members) {
    std::vector<Edge> graph_edges;
    for (const auto& e : edges)
      if (std::ranges::contains(list, e.from)) graph_edges.push_back(e);
    Block b;
    b.lines = lay_out(nodes, std::move(graph_edges), list, grid, scene.snap);
    for (const int i : list) {
      const auto& n = nodes[i];
      if (n.card >= 0) b.room.push_back({n.at, n.layer_at, n.across, n.along});
    }
    const auto bars = bar_rects(b.room);
    b.room.insert(b.room.end(), bars.begin(), bars.end());
    b.box = cover(b.room);
    b.list = list;
    blocks.push_back(std::move(b));
  }

  // The biggest graph first, the others in rows beside it.
  std::vector<size_t> block_order(blocks.size());
  for (size_t i = 0; i < block_order.size(); i++) block_order[i] = i;
  std::stable_sort(block_order.begin(), block_order.end(),
                   [&](size_t a, size_t b) {
                     return blocks[a].list.size() > blocks[b].list.size();
                   });
  double area = 0;
  double shelf = kShelfMin;
  for (const auto& b : blocks) {
    area += (b.box.across_size + kSideGap) * (b.box.along_size + kLayerGap);
    shelf = std::max(shelf, b.box.across_size);
  }
  shelf = std::max(shelf, std::sqrt(area) * 1.4);
  double row_across = 0;
  double row_along = 0;
  double row_end = 0;
  std::vector<FlowRect> room;
  std::vector<Line> lines;
  for (const size_t k : block_order) {
    auto& b = blocks[k];
    if (row_across > 0 && row_across + b.box.across_size > shelf) {
      row_across = 0;
      row_along = ceil_to(row_end + kLayerGap + kSideGap, grid);
    }
    const double dc = row_across - floor_to(b.box.across, grid);
    const double da = row_along - floor_to(b.box.along, grid);
    for (const int i : b.list) {
      nodes[i].at += dc;
      nodes[i].layer_at += da;
    }
    for (auto& r : b.room) {
      r.across += dc;
      r.along += da;
      room.push_back(r);
    }
    for (const auto& l : b.lines)
      lines.push_back({l.a + dc, l.b + da, l.c + dc, l.d + da});
    row_across = ceil_to(row_across + b.box.across_size + kSideGap * 2, grid);
    row_end = std::max(row_end, b.box.along + da + b.box.along_size);
  }

  auto at = [&](const std::string& id, double across, double along) {
    return Place{id, tenth(across), tenth(along)};
  };
  Proposal out;
  // Keep the notes in document order, with a common left edge on each row.
  // Find free room for the whole set once, so later notes do not fill holes
  // between the Cards or separate the notes that precede them.
  if (!scene.notes.empty()) {
    double note_area = 0;
    for (const auto& n : scene.notes)
      note_area += (n.width + kBoxGap) * (n.height + kBoxGap);
    const double wrap = ceil_to(std::sqrt(note_area) * 1.4, grid);
    double x = 0, y = 0, right = 0, bottom = 0;
    for (const auto& n : scene.notes) {
      if (x > 0 && x + n.width > wrap) {
        x = 0;
        y = ceil_to(bottom + kBoxGap, grid);
      }
      out.notes.push_back({n.id, x, y});
      right = std::max(right, x + n.width);
      bottom = std::max(bottom, y + n.height);
      x = ceil_to(x + n.width + kBoxGap, grid);
    }
    const auto block =
        room.empty() ? FlowRect{}
                     : place_box(right, bottom, cover(room), room, lines, grid);
    for (auto& p : out.notes) {
      p.x = tenth(p.x + block.across);
      p.y = tenth(p.y + block.along);
    }
  }
  for (const auto& n : nodes)
    if (n.card >= 0)
      out.cards.push_back(at(scene.cards[n.card].id, n.at, n.layer_at));
  return out;
}

auto place_missing(const Scene& scene, const std::vector<std::string>& missing)
    -> Proposal {
  const double grid = scene.snap ? scene.grid : 1;
  std::vector<FlowRect> room;
  std::vector<std::pair<std::string, FlowRect>> placed;
  std::vector<const Card*> fresh;
  for (const auto& c : scene.cards) {
    if (std::ranges::contains(missing, c.id)) {
      fresh.push_back(&c);
      continue;
    }
    const FlowRect r{c.x, c.y, c.width, c.height};
    room.push_back(r);
    placed.emplace_back(c.id, r);
  }
  for (const auto& b : scene.notes)
    room.push_back({b.x, b.y, b.width, b.height});

  // New Cards wired to each other are one group, drawn by data flow the way
  // Arrange draws a graph; Cards that already have a place stay where they are.
  auto fresh_index = [&](const std::string& id) {
    for (size_t i = 0; i < fresh.size(); i++)
      if (fresh[i]->id == id) return static_cast<int>(i);
    return -1;
  };
  Components wired(fresh.size());
  for (const auto& w : scene.wires) {
    const int a = fresh_index(w.from);
    const int b = fresh_index(w.to);
    if (a >= 0 && b >= 0) wired.join(a, b);
  }
  const auto groups = wired.groups();
  // The placed Cards that feed a group and those it feeds.
  auto neighbours = [&](const std::vector<int>& group, bool upstream) {
    std::optional<FlowRect> box;
    for (const auto& w : scene.wires) {
      const auto& inside = upstream ? w.to : w.from;
      const auto& outside = upstream ? w.from : w.to;
      const int i = fresh_index(inside);
      if (i < 0 || !std::ranges::contains(group, i)) continue;
      for (const auto& [id, r] : placed)
        if (id == outside) box = box ? union_rect(*box, r) : r;
    }
    return box;
  };
  // Groups wired to placed Cards go next to them, one by one; the others are
  // laid out together, apart from each other as Arrange lays out unrelated
  // graphs, and that block goes beside the drawing.
  std::vector<std::vector<int>> blocks;
  std::vector<int> loose;
  for (const auto& group : groups) {
    if (neighbours(group, true) || neighbours(group, false))
      blocks.push_back(group);
    else
      loose.insert(loose.end(), group.begin(), group.end());
  }
  std::sort(loose.begin(), loose.end());
  if (!loose.empty()) blocks.push_back(loose);

  Proposal out;
  for (const auto& block : blocks) {
    Scene sub;
    sub.grid = scene.grid;
    sub.snap = scene.snap;
    for (const int i : block) sub.cards.push_back(*fresh[i]);
    for (const auto& w : scene.wires)
      if (fresh_index(w.from) >= 0 && fresh_index(w.to) >= 0 &&
          std::ranges::contains(block, fresh_index(w.from)))
        sub.wires.push_back(w);
    const auto laid = place(sub).cards;
    std::vector<std::pair<std::string, FlowRect>> rects;
    std::optional<FlowRect> box;
    for (const auto& p : laid) {
      const int i = fresh_index(p.id);
      const FlowRect r{p.x, p.y, fresh[i]->width, fresh[i]->height};
      rects.emplace_back(p.id, r);
      box = box ? union_rect(*box, r) : r;
    }
    if (!box) continue;
    std::optional<FlowRect> target;
    if (room.empty()) {
      target = *box;
    } else {
      const auto up = neighbours(block, true);
      const auto down = neighbours(block, false);
      auto free = [&](const FlowRect& r) {
        return std::none_of(room.begin(), room.end(), [&](const FlowRect& o) {
          return hits(r, o, kBoxGap - 1e-6);
        });
      };
      // Further along the flow than what feeds it, or before what it feeds.
      const double gap = kLayerGap + kLaneGap;
      if (up) {
        const FlowRect r{ceil_to(up->across, grid),
                         ceil_to(up->along + up->along_size + gap, grid),
                         box->across_size, box->along_size};
        if (free(r)) target = r;
      } else if (down) {
        const FlowRect r{ceil_to(down->across, grid),
                         floor_to(down->along - gap - box->along_size, grid),
                         box->across_size, box->along_size};
        if (free(r)) target = r;
      }
      if (!target) {
        const auto near = up ? *up : down ? *down : cover(room);
        target =
            place_box(box->across_size, box->along_size, near, room, {}, grid);
      }
    }
    const double dc = target->across - box->across;
    const double da = target->along - box->along;
    for (auto [id, r] : rects) {
      r.across += dc;
      r.along += da;
      room.push_back(r);
      placed.emplace_back(id, r);
      out.cards.push_back({id, tenth(r.across), tenth(r.along)});
    }
  }
  return out;
}

}  // namespace tsugumi::layout
