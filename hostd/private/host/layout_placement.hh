// The steps behind layout::place and layout::place_missing (layout.hh),
// shared by the files that make them up:
//
// - layout_room.cc: rectangles in the frame of the flow and the free room
//   for a box among them.
// - layout_network.cc: the network simplex for positions across the flow.
//
// Like the rest of the layout, this is arithmetic on doubles in a fixed
// order, built without floating point contraction.
#pragma once

#include <cmath>
#include <vector>

namespace tsugumi::layout::placement {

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

// Whether the rectangles come within `gap` of each other.
auto hits(const FlowRect& r, const FlowRect& o, double gap) -> bool;

// The free place for a box nearest `near` that grows the drawing the least.
auto place_box(double across_size, double along_size, const FlowRect& near,
               const std::vector<FlowRect>& obstacles,
               const std::vector<Line>& lines, double grid) -> FlowRect;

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
