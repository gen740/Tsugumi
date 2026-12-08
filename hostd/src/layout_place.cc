// Placing a scope's Cards and notes (see layout.hh).
//
// Each graph is drawn in layers along the flow (layout_layers.cc). Graphs that
// have nothing to do with each other are laid out apart, with room for the
// notes attached to each Card. Free notes keep their place when it is clear.
#include <algorithm>
#include <cmath>
#include <cstddef>
#include <map>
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

// Draw each visual group locally, then lay out its enclosing frame as one
// node with the original external wires. Membership never changes a wire in
// the project. Groups sharing a Card must share space, so pack them together.
auto place_groups(const Scene& scene) -> Proposal {
  std::map<std::string, int> index;
  for (size_t i = 0; i < scene.cards.size(); ++i)
    index.emplace(scene.cards[i].id, static_cast<int>(i));
  Components membership(scene.cards.size());
  std::vector<bool> grouped(scene.cards.size());
  for (const auto& group : scene.groups) {
    int first = -1;
    for (const auto& id : group) {
      const auto found = index.find(id);
      if (found == index.end()) continue;
      const int i = found->second;
      grouped[i] = true;
      if (first < 0) first = i;
      membership.join(first, i);
    }
  }

  Scene outer;
  outer.grid = scene.grid;
  outer.snap = scene.snap;
  std::map<std::string, Proposal> contents;
  const double grid = scene.snap && scene.grid > 0 ? scene.grid : 1;
  // Both canvases draw an 18-unit border and a 22-unit title above it.
  const double margin = ceil_to(18, grid);
  const double top = ceil_to(40, grid);
  for (const auto& members : membership.groups()) {
    const auto& first = scene.cards[members.front()];
    if (!grouped[members.front()]) {
      outer.cards.push_back(first);
      continue;
    }
    Scene inner;
    inner.grid = scene.grid;
    inner.snap = scene.snap;
    auto inside = [&](const std::string& id) {
      const auto it = index.find(id);
      return it != index.end() &&
             membership.find(it->second) == members.front();
    };
    for (int i : members) inner.cards.push_back(scene.cards[i]);
    for (const auto& w : scene.wires)
      if (inside(w.from) && inside(w.to)) inner.wires.push_back(w);
    for (const auto& n : scene.notes)
      if (inside(n.card)) inner.notes.push_back(n);
    auto local = place(inner);
    Card frame;
    frame.id = first.id;
    for (auto& p : local.cards) {
      p.x += margin;
      p.y += top;
      const auto& c = scene.cards[index.at(p.id)];
      frame.width = std::max(frame.width, p.x + c.width + margin);
      frame.height = std::max(frame.height, p.y + c.height + margin);
      auto expose = [&](const auto& ports, auto& edge) {
        for (const auto& port : ports)
          edge.push_back({c.id + "/" + port.name, p.x + port.x, 0});
      };
      expose(c.inputs, frame.inputs);
      expose(c.outputs, frame.outputs);
    }
    for (auto& p : local.notes) {
      p.x += margin;
      p.y += top;
      const auto& n = *std::ranges::find(inner.notes, p.id, &Box::id);
      frame.width = std::max(frame.width, p.x + n.width + margin);
      frame.height = std::max(frame.height, p.y + n.height + margin);
    }
    // The enclosing graph sees the ports across the frame, irrespective of
    // the order in which its member Cards were declared.
    std::ranges::stable_sort(frame.inputs, {}, &Port::x);
    std::ranges::stable_sort(frame.outputs, {}, &Port::x);
    contents.emplace(frame.id, std::move(local));
    outer.cards.push_back(std::move(frame));
  }

  auto project_end = [&](std::string& card, std::string& port) {
    const auto it = index.find(card);
    if (it == index.end() || !grouped[it->second]) return;
    port = card + "/" + port;
    card = scene.cards[membership.find(it->second)].id;
  };
  for (auto w : scene.wires) {
    project_end(w.from, w.from_port);
    project_end(w.to, w.to_port);
    if (w.from != w.to) outer.wires.push_back(std::move(w));
  }
  outer.inputs = scene.inputs;
  outer.outputs = scene.outputs;
  for (auto* bar : {&outer.inputs, &outer.outputs})
    for (auto& end : bar->ends) project_end(end.card, end.port);
  for (const auto& n : scene.notes) {
    const auto it = index.find(n.card);
    if (it == index.end() || !grouped[it->second]) outer.notes.push_back(n);
  }
  auto packed = place(outer);
  Proposal result;
  result.notes = std::move(packed.notes);
  for (const auto& p : packed.cards) {
    const auto it = contents.find(p.id);
    if (it == contents.end()) {
      result.cards.push_back(p);
      continue;
    }
    auto translate = [&](const auto& local, auto& out) {
      for (const auto& item : local)
        out.push_back({item.id, tenth(p.x + item.x), tenth(p.y + item.y)});
    };
    translate(it->second.cards, result.cards);
    translate(it->second.notes, result.notes);
  }
  return result;
}

}  // namespace

auto place(const Scene& scene) -> Proposal {
  if (!scene.groups.empty()) return place_groups(scene);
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

  // Reserve space for each Card's notes before assigning columns and layers.
  struct AttachedNote {
    const Box* note;
    double x, y;
  };
  std::vector<std::vector<AttachedNote>> attached(nodes.size());
  std::vector<const Box*> free_notes;
  for (const auto& note : scene.notes) {
    const int i = card_index(note.card);
    if (i < 0) {
      free_notes.push_back(&note);
      continue;
    }
    attached[i].push_back({&note, 0, 0});
  }
  // Fold long runs of notes into columns beside their Card. Use measured
  // area so that a single tall note does not force every column to be tall.
  for (size_t i = 0; i < attached.size(); ++i) {
    double area = 0;
    for (const auto& entry : attached[i])
      area += (entry.note->width + kBoxGap) * (entry.note->height + kBoxGap);
    const double height = std::max(scene.cards[i].height, std::sqrt(area));
    double x = ceil_to(scene.cards[i].width + kBoxGap, grid);
    double y = 0, width = 0;
    for (auto& entry : attached[i]) {
      if (y > 0 && y + entry.note->height > height) {
        x = ceil_to(x + width + kBoxGap, grid);
        y = width = 0;
      }
      entry.x = x;
      entry.y = y;
      width = std::max(width, entry.note->width);
      nodes[i].across = std::max(nodes[i].across, x + entry.note->width);
      nodes[i].along = std::max(nodes[i].along, y + entry.note->height);
      y = ceil_to(y + entry.note->height + kBoxGap, grid);
    }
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

  // Pack the tallest components first. Later, smaller components can use the
  // free end of any earlier row, including rows occupied by a group frame.
  auto row_height = [&](const Block& b) {
    return b.box.along + b.box.along_size - floor_to(b.box.along, grid);
  };
  std::stable_sort(blocks.begin(), blocks.end(),
                   [&](const Block& a, const Block& b) {
                     return row_height(a) > row_height(b);
                   });
  double area = 0;
  double shelf = kShelfMin;
  for (const auto& b : blocks) {
    area += (b.box.across_size + kSideGap) * (b.box.along_size + kLayerGap);
    shelf = std::max(shelf, b.box.across_size);
  }
  shelf = std::max(shelf, std::sqrt(area) * 1.4);
  struct Row {
    double top, next;
  };
  std::vector<Row> rows;
  double bottom = 0;
  std::vector<FlowRect> room;
  std::vector<Line> lines;
  for (auto& b : blocks) {
    const double left = floor_to(b.box.across, grid);
    const double top = floor_to(b.box.along, grid);
    const double width = b.box.across + b.box.across_size - left;
    auto row = std::ranges::find_if(
        rows, [&](const Row& r) { return r.next + width <= shelf; });
    if (row == rows.end()) {
      rows.push_back({bottom, 0});
      bottom = ceil_to(bottom + row_height(b) + kSideGap, grid);
      row = std::prev(rows.end());
    }
    const double dc = row->next - left;
    const double da = row->top - top;
    row->next = ceil_to(row->next + width + kSideGap, grid);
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
  }

  auto at = [&](const std::string& id, double across, double along) {
    return Place{id, tenth(across), tenth(along)};
  };
  Proposal out;
  // Free notes have a canvas position of their own. Keep that position when
  // possible, and resolve collisions one note at a time at its measured size.
  for (const auto* note : free_notes) {
    FlowRect r{note->x, note->y, note->width, note->height};
    if (!placement::clear_box(r, room, lines))
      r = place_box(r.across_size, r.along_size, r, room, lines, grid);
    room.push_back(r);
    out.notes.push_back(at(note->id, r.across, r.along));
  }
  for (const auto& n : nodes) {
    if (n.card < 0) continue;
    out.cards.push_back(at(scene.cards[n.card].id, n.at, n.layer_at));
    for (const auto& entry : attached[n.card])
      out.notes.push_back(
          at(entry.note->id, n.at + entry.x, n.layer_at + entry.y));
  }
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
