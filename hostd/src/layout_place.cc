// Placing a scope's Cards and notes (see layout.hh).
//
// Each graph is drawn in layers along the flow (layout_layers.cc). Graphs that
// have nothing to do with each other are laid out apart, then notes take the
// free room nearest to what they belong to.
#include <algorithm>
#include <climits>
#include <cmath>
#include <cstddef>
#include <limits>
#include <optional>

#include "host/layout.hh"
#include "host/layout_placement.hh"

namespace tsugumi::layout {
namespace {

using placement::ceil_to;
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
    const double width = static_cast<double>(list.size()) * 110 + 40;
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
  std::vector<int> parent(nodes.size());
  for (size_t i = 0; i < parent.size(); i++) parent[i] = static_cast<int>(i);
  auto find = [&](int i) {
    while (parent[i] != i) {
      parent[i] = parent[parent[i]];
      i = parent[i];
    }
    return i;
  };
  for (const auto& e : edges) {
    const int a = find(e.from);
    const int b = find(e.to);
    if (a != b) parent[std::max(a, b)] = std::min(a, b);
  }
  std::vector<int> roots;
  std::vector<std::vector<int>> members;
  for (size_t i = 0; i < nodes.size(); i++) {
    const int r = find(static_cast<int>(i));
    auto k = static_cast<size_t>(std::find(roots.begin(), roots.end(), r) -
                                 roots.begin());
    if (k == roots.size()) {
      roots.push_back(r);
      members.emplace_back();
    }
    members[k].push_back(static_cast<int>(i));
  }

  // What a Card in Card draws above and below these Cards.
  auto bar_rects =
      [&](const std::vector<FlowRect>& cards) -> std::vector<FlowRect> {
    const size_t inputs = scene.inputs.ends.size();
    const size_t outputs = scene.outputs.ends.size();
    if ((inputs == 0 && outputs == 0) || cards.empty()) return {};
    FlowRect box = cards[0];
    for (const auto& r : cards) box = union_rect(box, r);
    const double x = box.across;
    const double y = box.along;
    const double w = box.across_size;
    const double h = box.along_size;
    const double width =
        std::max(w, static_cast<double>(std::max(inputs, outputs)) * 110 + 40);
    const double left = x + w / 2 - width / 2;
    return {FlowRect{left, y - 96, width, 40},
            FlowRect{left, y + h + 56, width, 40}};
  };
  auto card_rect = [&](int i) {
    return FlowRect{nodes[i].at, nodes[i].layer_at, nodes[i].across,
                    nodes[i].along};
  };

  // Each graph, nearest the start of the flow first.
  std::vector<Block> blocks;
  for (auto& list : members) {
    std::vector<Edge> graph_edges;
    for (const auto& e : edges)
      if (std::ranges::contains(list, e.from)) graph_edges.push_back(e);
    Block b;
    b.lines = lay_out(nodes, std::move(graph_edges), list, grid, scene.snap);
    std::vector<int> cards;
    for (const int i : list)
      if (nodes[i].card >= 0) cards.push_back(i);
    for (const int i : cards) b.room.push_back(card_rect(i));
    const auto bars = bar_rects(b.room);
    b.room.insert(b.room.end(), bars.begin(), bars.end());
    b.box = b.room[0];
    for (const auto& r : b.room) b.box = union_rect(b.box, r);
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
  // Notes: free room next to everything else.
  for (const auto& note : scene.notes) {
    FlowRect box = room.empty() ? FlowRect{} : room[0];
    for (const auto& r : room) box = union_rect(box, r);
    const auto r = place_box(note.width, note.height, box, room, lines, grid);
    room.push_back(r);
    out.notes.push_back(at(note.id, r.across, r.along));
  }
  for (const auto& n : nodes)
    if (n.card >= 0)
      out.cards.push_back(at(scene.cards[n.card].id, n.at, n.layer_at));
  return out;
}

auto place_missing(const Scene& scene, const std::vector<std::string>& missing)
    -> Proposal {
  const double grid = scene.snap ? scene.grid : 1;
  auto rect = [](double x, double y, double w, double h) {
    return FlowRect{x, y, w, h};
  };
  auto wanted = [&](const std::string& id) {
    return std::ranges::contains(missing, id);
  };
  std::vector<FlowRect> room;
  std::vector<std::pair<std::string, FlowRect>> placed;
  std::vector<const Card*> fresh;
  for (const auto& c : scene.cards) {
    if (wanted(c.id)) {
      fresh.push_back(&c);
      continue;
    }
    const auto r = rect(c.x, c.y, c.width, c.height);
    room.push_back(r);
    placed.emplace_back(c.id, r);
  }
  for (const auto& b : scene.notes)
    room.push_back(rect(b.x, b.y, b.width, b.height));

  // New Cards wired to each other are one group, drawn by data flow the way
  // Arrange draws a graph; Cards that already have a place stay where they are.
  auto fresh_index = [&](const std::string& id) {
    for (size_t i = 0; i < fresh.size(); i++)
      if (fresh[i]->id == id) return static_cast<int>(i);
    return -1;
  };
  std::vector<int> parent(fresh.size());
  for (size_t i = 0; i < parent.size(); i++) parent[i] = static_cast<int>(i);
  auto find = [&](int i) {
    while (parent[i] != i) {
      parent[i] = parent[parent[i]];
      i = parent[i];
    }
    return i;
  };
  for (const auto& w : scene.wires) {
    const int a = fresh_index(w.from);
    const int b = fresh_index(w.to);
    if (a < 0 || b < 0) continue;
    const int ra = find(a);
    const int rb = find(b);
    if (ra != rb) parent[std::max(ra, rb)] = std::min(ra, rb);
  }
  std::vector<int> roots;
  std::vector<std::vector<int>> groups;
  for (size_t i = 0; i < fresh.size(); i++) {
    const int r = find(static_cast<int>(i));
    const auto k = static_cast<size_t>(
        std::find(roots.begin(), roots.end(), r) - roots.begin());
    if (k == roots.size()) {
      roots.push_back(r);
      groups.emplace_back();
    }
    groups[k].push_back(static_cast<int>(i));
  }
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
      const auto r = rect(p.x, p.y, fresh[i]->width, fresh[i]->height);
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
        auto near = up ? *up : down ? *down : room.front();
        if (!up && !down)
          for (const auto& r : room) near = union_rect(near, r);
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
