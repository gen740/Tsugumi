// Pure geometry shared by the host's port ordering and the Qt canvas.
// Coordinates are in canvas units. Keep floating point contraction off.
#pragma once

#include <optional>
#include <vector>

namespace tsugumi::layout {

struct Point {
  double x = 0;
  double y = 0;
};

struct Rect {
  double x = 0;
  double y = 0;
  double width = 0;
  double height = 0;
};

struct WireEnds {
  Point a;
  Point b;
};

struct WireBend {
  Point entry, corner, exit;
};

// A direct cubic has both controls. A detour has straight runs joined by
// quadratic bends, clipped to stay clear of the obstacles.
struct WirePath {
  WireEnds ends;
  std::optional<WireEnds> controls;
  std::vector<WireBend> bends;
};

auto wire_paths(const std::vector<Rect>& obstacles,
                const std::vector<WireEnds>& wires) -> std::vector<WirePath>;

auto sorted_unique(std::vector<double> coordinates) -> std::vector<double>;

// Sample the same paths for crossing counts and
// tests/fixtures/wire-routes.json.
auto route_wires(const std::vector<Rect>& obstacles,
                 const std::vector<WireEnds>& wires)
    -> std::vector<std::vector<Point>>;

// Pairs of wires that cross, each counted once.
auto crossing_pairs(const std::vector<std::vector<Point>>& paths,
                    const std::vector<WireEnds>& ends) -> int;

}  // namespace tsugumi::layout
