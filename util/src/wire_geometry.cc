// Shared by port ordering and Qt. Keep the costs and tie breaking aligned
// with SwiftUI and the web client (tests/fixtures/wire-routes.json).
#include "tsugumi/util/wire_geometry.hh"

#include <algorithm>
#include <cmath>
#include <limits>
#include <numeric>
#include <queue>
#include <tuple>
#include <utility>

namespace tsugumi::layout {
auto sorted_unique(std::vector<double> list) -> std::vector<double> {
  std::sort(list.begin(), list.end());
  list.erase(std::unique(list.begin(), list.end()), list.end());
  return list;
}

namespace {
constexpr double kClearance = 20;
constexpr double kLane = 12;
constexpr double kTurn = 30;
constexpr double kCrossing = 80;
constexpr double kOverlap = 3;
constexpr double kNear = 0.25;
constexpr double kPortDepth = 44;
constexpr double kInfinity = std::numeric_limits<double>::infinity();

auto equal(Point a, Point b) -> bool { return a.x == b.x && a.y == b.y; }
auto bounds(const std::vector<Point>& ps) -> Rect {
  double x = kInfinity, y = kInfinity, right = -kInfinity, bottom = -kInfinity;
  for (auto p : ps) {
    x = std::min(x, p.x);
    y = std::min(y, p.y);
    right = std::max(right, p.x);
    bottom = std::max(bottom, p.y);
  }
  return {x, y, right - x, bottom - y};
}
auto bezier(Point a, Point c1, Point c2, Point b, double t) -> Point {
  const double u = 1 - t;
  return {u * u * u * a.x + 3 * u * u * t * c1.x + 3 * u * t * t * c2.x +
              t * t * t * b.x,
          u * u * u * a.y + 3 * u * u * t * c1.y + 3 * u * t * t * c2.y +
              t * t * t * b.y};
}
auto segment_enters(Point p, Point q, Rect o) -> bool {
  double t0 = 0, t1 = 1;
  auto axis = [&](double from, double to, double lo, double hi) {
    const double d = to - from;
    if (d == 0) return from > lo && from < hi;
    const double ta = (lo - from) / d, tb = (hi - from) / d;
    t0 = std::max(t0, std::min(ta, tb));
    t1 = std::min(t1, std::max(ta, tb));
    return t0 <= t1;
  };
  return axis(p.x, q.x, o.x + 2, o.x + o.width - 2) &&
         axis(p.y, q.y, o.y + 2, o.y + o.height - 2);
}
auto straightened(const std::vector<Point>& ps) -> std::vector<Point> {
  std::vector<Point> out;
  for (auto p : ps) {
    if (!out.empty() && equal(out.back(), p)) continue;
    const auto n = out.size();
    if (n >= 2 && ((out[n - 2].x == out[n - 1].x && out[n - 1].x == p.x) ||
                   (out[n - 2].y == out[n - 1].y && out[n - 1].y == p.y)))
      out.back() = p;
    else
      out.push_back(p);
  }
  return out;
}
struct Run {
  std::vector<Point> pts;
  Rect box;
  bool curved;
};
struct Near {
  std::vector<Rect> cards;
  std::vector<const Run*> wires;
};
class Router {
 public:
  explicit Router(const std::vector<Rect>& obstacles) : obstacles_(obstacles) {}
  auto route(const std::vector<WireEnds>& wires) -> std::vector<WirePath> {
    std::vector<WirePath> out(wires.size());
    std::vector<size_t> order;
    for (size_t i = 0; i < wires.size(); ++i) {
      auto [a, b] = wires[i];
      out[i].ends = wires[i];
      if ((b.y >= a.y && !crosses_card(a, b)) || under_cards(a, b)) {
        const auto [c1, c2] = controls(a, b);
        out[i].controls = WireEnds{c1, c2};
        std::vector<Point> sampled;
        sampled.reserve(9);
        for (int k = 0; k <= 8; ++k)
          sampled.push_back(bezier(a, c1, c2, b, k / 8.0));
        remember(std::move(sampled), true);
      } else {
        order.push_back(i);
      }
    }
    auto key = [&](size_t i) {
      auto [a, b] = wires[i];
      return std::tuple{std::abs(b.x - a.x) + std::abs(b.y - a.y), a.x, a.y,
                        b.x, b.y};
    };
    std::stable_sort(order.begin(), order.end(),
                     [&](size_t a, size_t b) { return key(a) < key(b); });
    for (auto i : order) {
      auto [a, b] = wires[i];
      auto ps = search(a, b);
      if (ps.empty()) {
        const auto [c1, c2] = controls(a, b);
        out[i].controls = WireEnds{c1, c2};
        continue;
      }
      out[i].bends = smooth(ps);
      remember(std::move(ps), false);
    }
    return out;
  }

 private:
  // A quadratic stays in the rectangle between the trimmed endpoints.
  // Shorten both tangents just enough that the bend stays clear of each box.
  auto smooth(const std::vector<Point>& corners) const
      -> std::vector<WireBend> {
    std::vector<WireBend> out;
    for (size_t i = 1; i + 1 < corners.size(); ++i) {
      const auto a = corners[i - 1], c = corners[i], b = corners[i + 1];
      const double dx = a.x - c.x + (b.x - c.x);
      const double dy = a.y - c.y + (b.y - c.y);
      // Leave the middle third of the searched lane straight.
      double scale = 1.0 / 3;
      for (const auto& r : obstacles_) {
        const double x = c.x + dx * scale, y = c.y + dy * scale;
        if (std::min(x, c.x) >= r.x + r.width || std::max(x, c.x) <= r.x ||
            std::min(y, c.y) >= r.y + r.height || std::max(y, c.y) <= r.y)
          continue;
        const double tx = ((dx > 0 ? r.x : r.x + r.width) - c.x) / dx;
        const double ty = ((dy > 0 ? r.y : r.y + r.height) - c.y) / dy;
        scale = std::max({0.0, tx, ty});
      }
      const Point p{c.x + (a.x - c.x) * scale, c.y + (a.y - c.y) * scale};
      const Point q{c.x + (b.x - c.x) * scale, c.y + (b.y - c.y) * scale};
      out.push_back({p, c, q});
    }
    return out;
  }
  auto controls(Point a, Point b) const -> std::pair<Point, Point> {
    const double half = std::abs(b.y - a.y) / 2;
    const double d =
        b.y > a.y ? half
                  : std::max(half, std::min(30.0, std::abs(b.x - a.x) / 2));
    return {{a.x, a.y + d}, {b.x, b.y - d}};
  }
  auto crosses_card(Point a, Point b) const -> bool {
    auto [c1, c2] = controls(a, b);
    const double x0 = std::min({a.x, b.x, c1.x, c2.x}),
                 x1 = std::max({a.x, b.x, c1.x, c2.x});
    const double y0 = std::min({a.y, b.y, c1.y, c2.y}),
                 y1 = std::max({a.y, b.y, c1.y, c2.y});
    auto inside = [](Rect o, Point p) {
      return p.x > o.x + 2 && p.x < o.x + o.width - 2 && p.y > o.y + 2 &&
             p.y < o.y + o.height - 2;
    };
    std::vector<Rect> near;
    for (auto o : obstacles_) {
      // Keep a through wire visibly separate from an intermediate Card's
      // border.
      if (o.y > a.y && o.y + o.height < b.y) {
        o.x -= kLane / 2;
        o.width += kLane;
      }
      if (x0 < o.x + o.width && x1 > o.x && y0 < o.y + o.height && y1 > o.y &&
          !inside(o, a) && !inside(o, b))
        near.push_back(o);
    }
    if (near.empty()) return false;
    Point p = a;
    for (int i = 1; i <= 32; ++i) {
      const auto q = bezier(a, c1, c2, b, static_cast<double>(i) / 32);
      for (auto o : near)
        if (segment_enters(p, q, o)) return true;
      p = q;
    }
    return false;
  }
  auto under_cards(Point a, Point b) const -> bool {
    auto inside = [](Rect o, Point p) {
      return p.x > o.x && p.x < o.x + o.width && p.y > o.y &&
             p.y < o.y + o.height;
    };
    auto touches = [](Rect o, Point p) {
      return p.x >= o.x && p.x <= o.x + o.width && p.y >= o.y &&
             p.y <= o.y + o.height;
    };
    bool ab = false, ba = false;
    for (auto o : obstacles_) {
      ab = ab || (inside(o, a) && touches(o, b));
      ba = ba || (inside(o, b) && touches(o, a));
    }
    return ab && ba;
  }
  auto remember(std::vector<Point> ps, bool curved) -> void {
    auto box = bounds(ps);
    routed_.push_back({std::move(ps), box, curved});
  }
  static auto depth(Rect o, Point p, int dir) -> double {
    if (p.x <= o.x || p.x >= o.x + o.width || p.y <= o.y ||
        p.y >= o.y + o.height)
      return 0;
    return dir > 0 ? o.y + o.height - p.y : p.y - o.y;
  }
  static auto clear(Point p, int dir, const std::vector<Rect>& cards) -> Point {
    bool moved = true;
    while (moved) {
      moved = false;
      for (auto o : cards) {
        const double d = depth(o, p, dir);
        if (d > 0) {
          p.y += dir * d;
          moved = true;
        }
      }
    }
    return p;
  }
  static auto stub(Point p, int dir, double along,
                   const std::vector<Rect>& cards) -> double {
    double s = along > 0 ? std::min(kClearance, along / 2) : kClearance;
    for (auto o : cards) {
      if (p.x <= o.x || p.x >= o.x + o.width) continue;
      const double d = dir > 0 ? o.y - p.y : p.y - o.y - o.height;
      if (d >= 0) s = std::min(s, d / 2);
    }
    return s;
  }
  auto near_line(double v, bool horizontal, const std::vector<Rect>& cards,
                 const std::vector<const Run*>& wires) const -> Near {
    Near near;
    for (auto o : cards) {
      const double lo = horizontal ? o.y : o.x,
                   hi = lo + (horizontal ? o.height : o.width);
      if (v > lo - kClearance && v < hi + kClearance) near.cards.push_back(o);
    }
    for (auto w : wires) {
      const double lo = horizontal ? w->box.y : w->box.x,
                   hi = lo + (horizontal ? w->box.height : w->box.width);
      if (v >= lo - kLane && v <= hi + kLane) near.wires.push_back(w);
    }
    return near;
  }
  static auto run_cost(double u0, double u1, double v, bool horizontal,
                       const Near& near, double crossing = kCrossing)
      -> double {
    double cost = u1 - u0;
    for (auto o : near.cards) {
      const double lo = horizontal ? o.x : o.y,
                   hi = lo + (horizontal ? o.width : o.height);
      const double vlo = horizontal ? o.y : o.x,
                   vhi = vlo + (horizontal ? o.height : o.width);
      if (u0 < hi && u1 > lo && v > vlo && v < vhi) return kInfinity;
      // Closer costs more: along a Card's edge a wire pays the most.
      const double gap = std::max({0.0, vlo - v, v - vhi});
      cost += kNear * (kClearance - gap) *
              std::max(0.0, std::min(u1, hi + kClearance) -
                                std::max(u0, lo - kClearance));
    }
    for (auto w : near.wires) {
      const double lo = horizontal ? w->box.x : w->box.y,
                   hi = lo + (horizontal ? w->box.width : w->box.height);
      if (u1 < lo || u0 > hi) continue;
      for (size_t i = 1; i < w->pts.size(); ++i) {
        const auto s = w->pts[i - 1], t = w->pts[i];
        const double su = horizontal ? s.x : s.y, sv = horizontal ? s.y : s.x,
                     tu = horizontal ? t.x : t.y, tv = horizontal ? t.y : t.x;
        if ((sv <= v) != (tv <= v)) {
          const double at = su + ((v - sv) * (tu - su)) / (tv - sv);
          if (at >= u0 && at < u1) cost += crossing;
        } else if (std::abs(sv - v) < kLane / 2 &&
                   std::abs(tv - v) < kLane / 2) {
          cost += kOverlap * std::max(0.0, std::min(u1, std::max(su, tu)) -
                                               std::max(u0, std::min(su, tu)));
        }
      }
    }
    return cost;
  }
  auto search(Point a, Point b) -> std::vector<Point> {
    std::vector<Rect> obstacles;
    for (auto o : obstacles_)
      if (depth(o, a, 1) <= kPortDepth && depth(o, b, -1) <= kPortDepth)
        obstacles.push_back(o);
    const auto out = clear(a, 1, obstacles), into = clear(b, -1, obstacles);
    const double along = into.y - out.y;
    const Point first{out.x, out.y + stub(out, 1, along, obstacles)},
        last{into.x, into.y - stub(into, -1, along, obstacles)};
    std::vector<double> xs, ys, xe, ye;
    for (auto o : obstacles_) {
      xs.insert(xs.end(), {o.x - kClearance, o.x + o.width + kClearance});
      ys.insert(ys.end(), {o.y - kClearance, o.y + o.height + kClearance});
      xe.insert(xe.end(), {o.x, o.x + o.width});
      ye.insert(ye.end(), {o.y, o.y + o.height});
    }
    auto gaps = [](std::vector<double> edges, std::vector<double>& lines) {
      std::sort(edges.begin(), edges.end());
      for (size_t i = 1; i < edges.size(); ++i)
        if (edges[i] > edges[i - 1] && edges[i] - edges[i - 1] < 2 * kClearance)
          lines.push_back((edges[i] + edges[i - 1]) / 2);
    };
    gaps(xe, xs);
    gaps(ye, ys);
    xs.insert(xs.end(), {first.x, last.x, (first.x + last.x) / 2});
    ys.insert(ys.end(), {first.y, last.y, (first.y + last.y) / 2});
    std::vector<const Run*> others;
    // Sibling wires may share the port, but a crossing farther along still
    // obscures which input each branch reaches.
    for (const auto& w : routed_) others.push_back(&w);
    std::vector<Point> lane_path;
    double lane_cost = kInfinity;
    // Use a clear single lane as an upper bound for the grid search.
    if (first.y < last.y &&
        std::ranges::any_of(
            obstacles,
            [&](Rect r) { return r.y > a.y && r.y + r.height < b.y; })) {
      const auto top = near_line(first.y, true, obstacles, others);
      const auto bottom = near_line(last.y, true, obstacles, others);
      auto distance = [&](double x) {
        return std::abs(x - first.x) + std::abs(x - last.x);
      };
      auto lanes = sorted_unique(xs);
      const auto limit = std::abs(first.x - last.x) + along;
      std::erase_if(lanes, [&](double x) { return distance(x) > limit; });
      std::ranges::sort(lanes, {},
                        [&](double x) { return std::pair{distance(x), x}; });
      auto clear_run = [](double lo, double hi, double v, bool horizontal,
                          const Near& near) {
        return lo == hi || run_cost(std::min(lo, hi), std::max(lo, hi), v,
                                    horizontal, near) <= std::abs(hi - lo);
      };
      for (double x : lanes) {
        if (clear_run(first.x, x, first.y, true, top) &&
            clear_run(x, last.x, last.y, true, bottom) &&
            clear_run(first.y, last.y, x, false,
                      near_line(x, false, obstacles, others))) {
          lane_path =
              straightened({a, first, {x, first.y}, {x, last.y}, last, b});
          const int bends = (x == first.x ? 0 : 2) + (x == last.x ? 0 : 2);
          lane_cost = last.y - first.y + distance(x) + bends * kTurn;
          if (distance(x) <= std::abs(first.x - last.x) + kClearance)
            return lane_path;
          break;
        }
      }
    }
    const double crossing = lane_path.empty() ? kCrossing : lane_cost;
    for (const Run* run : others) {
      const auto& w = *run;
      if (w.curved) continue;
      for (size_t i = 1; i < w.pts.size(); ++i) {
        auto p = w.pts[i];
        if (p.x == w.pts[i - 1].x)
          xs.insert(xs.end(), {p.x - kLane, p.x + kLane});
        else
          ys.insert(ys.end(), {p.y - kLane, p.y + kLane});
      }
    }
    xs = sorted_unique(std::move(xs));
    ys = sorted_unique(std::move(ys));
    const int nx = static_cast<int>(xs.size()),
              ny = static_cast<int>(ys.size());
    auto index = [](const std::vector<double>& vs, double v) {
      return static_cast<int>(std::find(vs.begin(), vs.end(), v) - vs.begin());
    };
    const int start = index(xs, first.x) + index(ys, first.y) * nx,
              goal = index(xs, last.x) + index(ys, last.y) * nx;
    std::vector<double> best(static_cast<size_t>(nx) * ny * 4, kInfinity),
        stretch(static_cast<size_t>(nx) * ny * 2, -1);
    std::vector<int> from(best.size(), -1);
    std::vector<std::optional<Near>> near_y(ny), near_x(nx);
    auto cost = [&](int n, bool horizontal) {
      const int k = n * 2 + (horizontal ? 1 : 0), ix = n % nx, iy = n / nx;
      if (stretch[k] < 0) {
        auto& near = horizontal ? near_y[iy] : near_x[ix];
        const double v = horizontal ? ys[iy] : xs[ix];
        if (!near) near = near_line(v, horizontal, obstacles, others);
        stretch[k] =
            horizontal
                ? run_cost(xs[ix], xs[ix + 1], v, true, *near, crossing)
                : run_cost(ys[iy], ys[iy + 1], v, false, *near, crossing);
      }
      return stretch[k];
    };
    auto h = [&](int n, int dir) {
      const double dx = std::abs(xs[n % nx] - last.x),
                   dy = std::abs(ys[n / nx] - last.y);
      return dx + dy + ((dir & 1 ? dy : dx) > 0 ? kTurn : 0);
    };
    using Item = std::pair<double, int>;
    std::priority_queue<Item, std::vector<Item>, std::greater<>> open;
    best[start * 4] = 0;
    open.emplace(h(start, 0), start * 4);
    int end = -1;
    while (!open.empty()) {
      const auto [f, id] = open.top();
      open.pop();
      const int n = id >> 2, dir = id & 3, ix = n % nx, iy = n / nx;
      const double g = best[id];
      if (f >= lane_cost) break;
      if (f > g + h(n, dir)) continue;
      if (n == goal) {
        end = id;
        break;
      }
      for (int d = 0; d < 4; ++d) {
        if (d == ((dir + 2) & 3)) continue;
        if (d == 0   ? iy + 1 >= ny
            : d == 1 ? ix + 1 >= nx
            : d == 2 ? iy == 0
                     : ix == 0)
          continue;
        const int m = d == 0   ? n + nx
                      : d == 1 ? n + 1
                      : d == 2 ? n - nx
                               : n - 1;
        double g2 = g + cost(d == 0 || d == 1 ? n : m, d == 1 || d == 3);
        if (g2 == kInfinity) continue;
        if (d != dir) g2 += kTurn;
        if (m == goal) {
          if (d == 2) continue;
          if (d != 0) g2 += kTurn;
        }
        const int next = m * 4 + d;
        if (g2 < best[next]) {
          best[next] = g2;
          from[next] = id;
          open.emplace(g2 + h(m, d), next);
        }
      }
    }
    if (end < 0) return lane_path;
    std::vector<Point> corners{b, into, last};
    for (int id = from[end]; id >= 0; id = from[id]) {
      const int n = id >> 2;
      corners.push_back({xs[n % nx], ys[n / nx]});
    }
    corners.insert(corners.end(), {first, out, a});
    std::reverse(corners.begin(), corners.end());
    return straightened(corners);
  }
  const std::vector<Rect>& obstacles_;
  std::vector<Run> routed_;
};
}  // namespace

auto wire_paths(const std::vector<Rect>& obstacles,
                const std::vector<WireEnds>& wires) -> std::vector<WirePath> {
  return Router(obstacles).route(wires);
}

auto route_wires(const std::vector<Rect>& obstacles,
                 const std::vector<WireEnds>& wires)
    -> std::vector<std::vector<Point>> {
  std::vector<std::vector<Point>> routes;
  routes.reserve(wires.size());
  for (const auto& path : wire_paths(obstacles, wires)) {
    const auto [a, b] = path.ends;
    auto& out = routes.emplace_back();
    if (path.controls) {
      auto [c1, c2] = *path.controls;
      out.reserve(33);
      for (int i = 0; i <= 32; ++i)
        out.push_back(bezier(a, c1, c2, b, i / 32.0));
      continue;
    }
    out.reserve(2 + path.bends.size() * 9);
    out.push_back(a);
    for (auto [p, c, q] : path.bends) {
      if (!equal(out.back(), p)) out.push_back(p);
      if (equal(p, c) && equal(q, c)) continue;
      for (int j = 1; j <= 8; ++j) {
        const double t = j / 8.0, u = 1 - t;
        out.push_back({u * u * p.x + 2 * u * t * c.x + t * t * q.x,
                       u * u * p.y + 2 * u * t * c.y + t * t * q.y});
      }
    }
    out.push_back(b);
  }
  return routes;
}

auto crossing_pairs(const std::vector<std::vector<Point>>& paths,
                    const std::vector<WireEnds>& ends) -> int {
  std::vector<Rect> boxes;
  for (const auto& ps : paths) boxes.push_back(bounds(ps));
  auto hit = [](Point p, Point q, Point r, Point s) {
    const double dx = q.x - p.x, dy = q.y - p.y, ex = s.x - r.x, ey = s.y - r.y,
                 d = dx * ey - dy * ex;
    if (std::abs(d) < 1e-9) return false;
    const double t = ((r.x - p.x) * ey - (r.y - p.y) * ex) / d,
                 u = ((r.x - p.x) * dy - (r.y - p.y) * dx) / d;
    return t >= -1e-9 && t < 1 - 1e-9 && u >= -1e-9 && u < 1 - 1e-9;
  };
  int count = 0;
  for (size_t i = 0; i < paths.size(); ++i)
    for (size_t j = i + 1; j < paths.size(); ++j) {
      if (equal(ends[i].a, ends[j].a) || equal(ends[i].b, ends[j].b)) continue;
      const auto a = boxes[i], b = boxes[j];
      if (a.x + a.width < b.x || b.x + b.width < a.x || a.y + a.height < b.y ||
          b.y + b.height < a.y)
        continue;
      bool crossed = false;
      for (size_t x = 1; x < paths[i].size() && !crossed; ++x)
        for (size_t y = 1; y < paths[j].size(); ++y) {
          if (hit(paths[i][x - 1], paths[i][x], paths[j][y - 1], paths[j][y])) {
            crossed = true;
            break;
          }
        }
      if (crossed) ++count;
    }
  return count;
}
}  // namespace tsugumi::layout
