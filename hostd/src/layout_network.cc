// The network simplex that places Cards across the flow (see
// layout_placement.hh).
#include <algorithm>
#include <climits>
#include <cstddef>

#include "host/layout_placement.hh"

namespace tsugumi::layout::placement {
namespace {

// The longest search of the coordinates.
constexpr int kSimplexLimit = 4000;

}  // namespace

auto solve_network(int count, const std::vector<Arc>& arcs)
    -> std::vector<long long> {
  std::vector<long long> x(static_cast<size_t>(count), 0);
  if (count == 0) return x;
  // A first solution: every variable as low as its arcs allow.
  for (int pass = 0; pass <= count; pass++) {
    bool changed = false;
    for (const auto& a : arcs) {
      if (x[a.to] < x[a.from] + a.min) {
        x[a.to] = x[a.from] + a.min;
        changed = true;
      }
    }
    if (!changed) break;
  }
  auto slack = [&](const Arc& a) { return x[a.to] - x[a.from] - a.min; };
  // A spanning tree of tight arcs.
  std::vector<char> in_tree(static_cast<size_t>(count), 0);
  std::vector<int> tree;
  in_tree[0] = 1;
  int size = 1;
  while (size < count) {
    bool grew = false;
    for (size_t i = 0; i < arcs.size(); i++) {
      const auto& a = arcs[i];
      if (in_tree[a.from] != in_tree[a.to] && slack(a) == 0) {
        in_tree[a.from] = 1;
        in_tree[a.to] = 1;
        tree.push_back(static_cast<int>(i));
        size++;
        grew = true;
      }
    }
    if (grew) continue;
    int best = -1;
    long long best_slack = LLONG_MAX;
    for (size_t i = 0; i < arcs.size(); i++) {
      const auto& a = arcs[i];
      if (in_tree[a.from] != in_tree[a.to] && slack(a) < best_slack) {
        best = static_cast<int>(i);
        best_slack = slack(a);
      }
    }
    if (best < 0) {
      // Not connected (does not happen for one graph): carry on from the next
      // node.
      *std::find(in_tree.begin(), in_tree.end(), 0) = 1;
      size++;
      continue;
    }
    const long long delta = in_tree[arcs[best].from] ? best_slack : -best_slack;
    for (int v = 0; v < count; v++)
      if (in_tree[v]) x[v] += delta;
  }
  // Exchanges: an arc of the tree whose cut would gain from growing leaves it.
  std::vector<std::vector<int>> adjacent(static_cast<size_t>(count));
  auto rebuild = [&] {
    for (auto& l : adjacent) l.clear();
    for (const int t : tree) {
      adjacent[arcs[t].from].push_back(arcs[t].to);
      adjacent[arcs[t].to].push_back(arcs[t].from);
    }
  };
  rebuild();
  std::vector<char> side(static_cast<size_t>(count), 0);
  std::vector<int> stack;
  auto flood = [&](int start, const Arc& without) {
    std::fill(side.begin(), side.end(), 0);
    side[start] = 1;
    stack.assign(1, start);
    while (!stack.empty()) {
      const int v = stack.back();
      stack.pop_back();
      for (const int w : adjacent[v]) {
        if (side[w]) continue;
        if ((v == without.from && w == without.to) ||
            (v == without.to && w == without.from))
          continue;
        side[w] = 1;
        stack.push_back(w);
      }
    }
  };
  for (int step = 0; step < kSimplexLimit; step++) {
    int leaving = -1;
    for (size_t k = 0; k < tree.size() && leaving < 0; k++) {
      const Arc e = arcs[tree[k]];
      flood(e.from, e);  // `side`: the part with the arc's start
      long long cut = 0;
      for (const auto& a : arcs) {
        if (side[a.from] && !side[a.to]) {
          cut += a.weight;
        } else if (!side[a.from] && side[a.to]) {
          cut -= a.weight;
        }
      }
      if (cut < 0) leaving = static_cast<int>(k);
    }
    if (leaving < 0) break;
    int entering = -1;
    long long best_slack = LLONG_MAX;
    for (size_t i = 0; i < arcs.size(); i++) {
      const auto& a = arcs[i];
      if (!side[a.from] && side[a.to] && slack(a) < best_slack) {
        entering = static_cast<int>(i);
        best_slack = slack(a);
      }
    }
    if (entering < 0) break;
    for (int v = 0; v < count; v++)
      if (!side[v]) x[v] += best_slack;
    tree[leaving] = entering;
    rebuild();
  }
  const long long low = *std::min_element(x.begin(), x.end());
  for (auto& v : x) v -= low;
  return x;
}

}  // namespace tsugumi::layout::placement
