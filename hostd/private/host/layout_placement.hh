// The steps behind layout::place and layout::place_missing (layout.hh),
// shared by the files that make them up:
//
// - layout_room.cc: rectangles in the frame of the flow and the free room
//   for a box among them.
// - layout_layers.cc: one connected graph drawn in layers along the flow.
// - layout_network.cc: the network simplex for positions across the flow.
//
// Like the rest of the layout, this is arithmetic on doubles in a fixed
// order, built without floating point contraction.
#pragma once

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <vector>

namespace tsugumi::layout::placement {

// Space between Cards side by side, and more than this between layers.
inline constexpr double kSideGap = 40;
inline constexpr double kLayerGap = 30;
// Room a wire passing a layer keeps from the Cards and wires beside it.
inline constexpr double kLaneGap = 30;
// Room around notes.
inline constexpr double kBoxGap = 20;

inline auto round_near(double v) -> double { return std::floor(v + 0.5); }
inline auto ceil_to(double v, double g) -> double {
  return std::ceil(v / g - 1e-9) * g;
}
inline auto floor_to(double v, double g) -> double {
  return std::floor(v / g + 1e-9) * g;
}
inline auto near_to(double v, double g) -> double {
  return round_near(v / g) * g;
}

// The numbers 0 to count - 1 in sets that are joined a pair at a time
// (union-find): the graphs of a scene, the straight runs of a graph.
class Components {
 public:
  explicit Components(size_t count) : parent_(count) {
    for (size_t i = 0; i < count; i++) parent_[i] = static_cast<int>(i);
  }

  // The smallest number of the set of `i`.
  auto find(int i) -> int {
    while (parent_[i] != i) {
      parent_[i] = parent_[parent_[i]];
      i = parent_[i];
    }
    return i;
  }

  auto join(int a, int b) -> void {
    const int ra = find(a);
    const int rb = find(b);
    if (ra != rb) parent_[std::max(ra, rb)] = std::min(ra, rb);
  }

  // The sets in increasing order, the one with the smallest number first.
  auto groups() -> std::vector<std::vector<int>> {
    std::vector<std::vector<int>> out;
    std::vector<int> slot(parent_.size(), -1);
    for (size_t i = 0; i < parent_.size(); i++) {
      const int r = find(static_cast<int>(i));
      if (slot[r] < 0) {
        slot[r] = static_cast<int>(out.size());
        out.emplace_back();
      }
      out[slot[r]].push_back(static_cast<int>(i));
    }
    return out;
  }

 private:
  std::vector<int> parent_;
};

// In the frame of the flow: `across` it and `along` it.
struct FlowRect {
  double across = 0;
  double along = 0;
  double across_size = 0;
  double along_size = 0;
};

// From (a, b) to (c, d): across, along.
struct Line {
  double a = 0;
  double b = 0;
  double c = 0;
  double d = 0;
};

auto union_rect(const FlowRect& r, const FlowRect& o) -> FlowRect;
// What covers all the rectangles: the first joined with each of them in turn
// (itself included), or an empty one at the origin when there are none.
auto cover(const std::vector<FlowRect>& rects) -> FlowRect;

// Whether the rectangles come within `gap` of each other.
auto hits(const FlowRect& r, const FlowRect& o, double gap) -> bool;

auto clear_box(const FlowRect& r, const std::vector<FlowRect>& obstacles,
               const std::vector<Line>& lines) -> bool;

// The free place for a box nearest `near` that grows the drawing the least.
auto place_box(double across_size, double along_size, const FlowRect& near,
               const std::vector<FlowRect>& obstacles,
               const std::vector<Line>& lines, double grid) -> FlowRect;

// A Card, a bar of a Card in Card, or a point of a wire passing a layer.
struct Node {
  int card = -1;  // index in the scene, -1 otherwise
  bool bar = false;
  double across = 0;           // size across the flow
  double along = 0;            // size along it
  std::vector<double> inputs;  // where its ports are across the flow
  std::vector<double> outputs;
  int rank = 0;
  int order = 0;
  double at = 0;        // position across the flow
  double layer_at = 0;  // position along it
};

// A wire in flow direction. `feedback`: it runs against the flow.
struct Edge {
  int from = 0;
  int from_slot = 0;
  int to = 0;
  int to_slot = 0;
  bool feedback = false;
};

// Lays out the graph of the nodes in `list` (its wires are `edges`): the
// layer of each node (`rank`, `layer_at`), its order and its position across
// the flow (`at`). The points of wires passing a layer are added to `nodes`
// and `list`. Says where the graph's wires run.
auto lay_out(std::vector<Node>& nodes, std::vector<Edge> edges,
             std::vector<int>& list, double grid, bool snap)
    -> std::vector<Line>;

struct Arc {
  int from = 0;
  int to = 0;
  long long min = 0;
  int weight = 0;
};

// Network simplex: minimises the sum of weight * (x[to] - x[from]) with
// x[to] - x[from] >= min, over whole numbers.
auto solve_network(int count, const std::vector<Arc>& arcs)
    -> std::vector<long long>;

}  // namespace tsugumi::layout::placement
