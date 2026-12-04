// Free room for notes and new Cards (see layout_placement.hh).
#include <algorithm>
#include <limits>
#include <optional>

#include "host/layout.hh"
#include "host/layout_placement.hh"

namespace tsugumi::layout::placement {
namespace {

// Room around wires notes sit next to.
constexpr double kWireRoom = 12;
constexpr double kInfinity = std::numeric_limits<double>::infinity();

// Whether a segment comes within `room` of a rectangle.
auto line_hits(const Line& l, const FlowRect& r, double room) -> bool {
  const double lo = r.across - room;
  const double hi = r.across + r.across_size + room;
  const double top = r.along - room;
  const double bottom = r.along + r.along_size + room;
  // Clipped to the rectangle along its length (Liang-Barsky).
  double t0 = 0;
  double t1 = 1;
  const double dx = l.c - l.a;
  const double dy = l.d - l.b;
  auto clip = [&](double p, double q) {
    if (p == 0) return q >= 0;
    const double t = q / p;
    if (p < 0) {
      if (t > t1) return false;
      if (t > t0) t0 = t;
    } else {
      if (t < t0) return false;
      if (t < t1) t1 = t;
    }
    return true;
  };
  return clip(-dx, l.a - lo) && clip(dx, hi - l.a) && clip(-dy, l.b - top) &&
         clip(dy, bottom - l.b);
}

}  // namespace

auto union_rect(const FlowRect& r, const FlowRect& o) -> FlowRect {
  const double lo = std::min(r.across, o.across);
  const double top = std::min(r.along, o.along);
  return {lo, top,
          std::max(r.across + r.across_size, o.across + o.across_size) - lo,
          std::max(r.along + r.along_size, o.along + o.along_size) - top};
}

auto cover(const std::vector<FlowRect>& rects) -> FlowRect {
  FlowRect box = rects.empty() ? FlowRect{} : rects[0];
  for (const auto& r : rects) box = union_rect(box, r);
  return box;
}

auto hits(const FlowRect& r, const FlowRect& o, double gap) -> bool {
  return r.across < o.across + o.across_size + gap &&
         o.across < r.across + r.across_size + gap &&
         r.along < o.along + o.along_size + gap &&
         o.along < r.along + r.along_size + gap;
}

auto clear_box(const FlowRect& r, const std::vector<FlowRect>& obstacles,
               const std::vector<Line>& lines) -> bool {
  return std::ranges::none_of(
             obstacles,
             [&](const FlowRect& o) { return hits(r, o, kBoxGap - 1e-6); }) &&
         std::ranges::none_of(
             lines, [&](const Line& l) { return line_hits(l, r, kWireRoom); });
}

auto place_box(double across_size, double along_size, const FlowRect& near,
               const std::vector<FlowRect>& obstacles,
               const std::vector<Line>& lines, double grid) -> FlowRect {
  std::vector<double> across_at = {
      ceil_to(near.across + near.across_size + kBoxGap, grid),
      floor_to(near.across - across_size - kBoxGap, grid)};
  std::vector<double> along_at = {
      near_to(near.along, grid),
      near_to(near.along + near.along_size - along_size, grid)};
  for (const auto& o : obstacles) {
    across_at.push_back(ceil_to(o.across + o.across_size + kBoxGap, grid));
    across_at.push_back(floor_to(o.across - across_size - kBoxGap, grid));
    along_at.push_back(near_to(o.along, grid));
    along_at.push_back(near_to(o.along + o.along_size - along_size, grid));
    along_at.push_back(ceil_to(o.along + o.along_size + kBoxGap, grid));
    along_at.push_back(floor_to(o.along - along_size - kBoxGap, grid));
  }
  for (const auto& l : lines) {
    across_at.push_back(ceil_to(std::max(l.a, l.c) + kWireRoom, grid));
    across_at.push_back(
        floor_to(std::min(l.a, l.c) - across_size - kWireRoom, grid));
  }
  const auto across = sorted_unique(std::move(across_at));
  const auto along = sorted_unique(std::move(along_at));
  std::optional<FlowRect> box;
  for (const auto& o : obstacles) box = box ? union_rect(*box, o) : o;
  std::optional<FlowRect> best;
  double best_cost = kInfinity;
  for (const double a : along) {
    for (const double c : across) {
      const FlowRect r{c, a, across_size, along_size};
      if (!clear_box(r, obstacles, lines)) continue;
      const double gap_across =
          std::max({0.0, near.across - (c + across_size),
                    c - (near.across + near.across_size)});
      const double gap_along = std::max({0.0, near.along - (a + along_size),
                                         a - (near.along + near.along_size)});
      double growth = 0;
      if (box) {
        const auto u = union_rect(*box, r);
        growth =
            u.across_size - box->across_size + (u.along_size - box->along_size);
      }
      const double cost =
          2 * (gap_across + gap_along) + growth - 0.01 * a + 0.001 * c;
      if (cost < best_cost - 1e-9) {
        best_cost = cost;
        best = r;
      }
    }
  }
  // (Past everything there is always room.)
  return best ? *best
              : FlowRect{across.back(), along.front(), across_size, along_size};
}

}  // namespace tsugumi::layout::placement
