// Drawing one connected graph in layers (see layout_placement.hh).
//
// Wires against the flow are set aside, each node gets a layer, wires that
// pass a layer get a point in it, the order in each layer is the one with the
// fewest crossings found, and the positions across the flow are those that
// bend the wires least (a network simplex).
#include <algorithm>
#include <climits>
#include <cmath>
#include <cstddef>
#include <limits>
#include <map>
#include <utility>

#include "host/layout_placement.hh"

namespace tsugumi::layout::placement {
namespace {

// How much a straight wire counts: a long wire bending is the worst to read.
constexpr int kWeightFeedback = 1;
constexpr int kWeightNear = 4;
// A long edge has one real pair of ports. Keep them near each other while
// giving its intermediate lane room to pass an intervening Card on either side.
constexpr int kWeightLongPorts = 8;
constexpr int kWeightLongEnd = 2;
constexpr int kWeightLong = 32;
// Sweeps of the ordering.
constexpr int kOrderSweeps = 24;

// One piece of a wire, between neighbouring layers.
struct Piece {
  int from = 0;
  double from_at = 0;
  int to = 0;
  double to_at = 0;
  int weight = 0;
};

// For each wire, the nodes it passes (its two ends and the points between).
struct Chain {
  int edge = 0;
  std::vector<int> path;
};

// One connected graph: layers, the order in them, and the coordinates.
class Layered {
 public:
  Layered(std::vector<Node>& nodes, std::vector<Edge> edges,
          std::vector<int>& list, double grid, bool snap)
      : n_(nodes),
        edges_(std::move(edges)),
        list_(list),
        grid_(grid),
        snap_(snap) {}

  // Lays the graph out, and says where its wires run.
  auto run() -> std::vector<Line> {
    remove_cycles();
    assign_ranks();
    add_lanes();
    order_layers();
    assign_across();
    assign_along();
    return wire_lines();
  }

 private:
  // Wires against the flow: those that close a cycle, seen from the sources.
  auto remove_cycles() -> void {
    std::vector<char> state(n_.size(), 0);
    std::vector<char> has_in(n_.size(), 0);
    for (const auto& e : edges_) has_in[e.to] = 1;
    struct Frame {
      int node;
      size_t next;
    };
    auto visit = [&](int root) {
      std::vector<Frame> stack = {{root, 0}};
      state[root] = 1;
      while (!stack.empty()) {
        const size_t top = stack.size() - 1;
        bool pushed = false;
        while (stack[top].next < edges_.size()) {
          auto& e = edges_[stack[top].next++];
          if (e.from != stack[top].node || e.feedback) continue;
          const char s = state[e.to];
          if (s == 1) {
            e.feedback = true;
          } else if (s == 0) {
            state[e.to] = 1;
            stack.push_back({e.to, 0});
            pushed = true;
            break;
          }
        }
        if (!pushed) {
          state[stack[top].node] = 2;
          stack.pop_back();
        }
      }
    };
    for (const int i : list_)
      if (!has_in[i] && state[i] == 0) visit(i);
    for (const int i : list_)
      if (state[i] == 0) visit(i);
  }

  [[nodiscard]] static auto before(const Edge& e) -> int {
    return e.feedback ? e.to : e.from;
  }
  [[nodiscard]] static auto after(const Edge& e) -> int {
    return e.feedback ? e.from : e.to;
  }

  // The layer of each node: after everything before it, and sources (or
  // nodes that give to more than they take) as late as their wires allow.
  auto assign_ranks() -> void {
    for (const int i : list_) n_[i].rank = 0;
    for (size_t pass = 0; pass <= list_.size(); pass++) {
      bool changed = false;
      for (const auto& e : edges_) {
        if (n_[after(e)].rank < n_[before(e)].rank + 1) {
          n_[after(e)].rank = n_[before(e)].rank + 1;
          changed = true;
        }
      }
      if (!changed) break;
    }
    for (size_t pass = 0; pass < list_.size(); pass++) {
      bool changed = false;
      for (size_t k = list_.size(); k-- > 0;) {
        const int i = list_[k];
        if (n_[i].bar) continue;
        int outs = 0;
        int ins = 0;
        int room = INT_MAX;
        for (const auto& e : edges_) {
          if (before(e) == i) {
            outs++;
            room = std::min(room, n_[after(e)].rank - 1);
          }
          if (after(e) == i) ins++;
        }
        if (outs == 0 || ins >= outs) continue;
        if (room > n_[i].rank) {
          n_[i].rank = room;
          changed = true;
        }
      }
      if (!changed) break;
    }
    // The bars stay outside the inner Cards.
    int lo = INT_MAX;
    int hi = INT_MIN;
    for (const int i : list_) {
      if (n_[i].bar) continue;
      lo = std::min(lo, n_[i].rank);
      hi = std::max(hi, n_[i].rank);
    }
    for (const int i : list_) {
      if (n_[i].bar) n_[i].rank = n_[i].inputs.empty() ? lo - 1 : hi + 1;
    }
    int first = INT_MAX;
    for (const int i : list_) first = std::min(first, n_[i].rank);
    for (const int i : list_) n_[i].rank -= first;
  }

  // Points on the wires that pass a layer, so they have a lane through it.
  auto add_lanes() -> void {
    int last = 0;
    for (const int i : list_) last = std::max(last, n_[i].rank);
    layers_.assign(static_cast<size_t>(last) + 1, {});
    for (const int i : list_) layers_[n_[i].rank].push_back(i);
    for (size_t k = 0; k < edges_.size(); k++) {
      const auto& e = edges_[k];
      if (e.feedback) {
        chains_.push_back({static_cast<int>(k), {e.from, e.to}});
        continue;
      }
      std::vector<int> path = {e.from};
      for (int r = n_[e.from].rank + 1; r < n_[e.to].rank; r++) {
        const int d = static_cast<int>(n_.size());
        Node lane;
        lane.rank = r;
        n_.push_back(std::move(lane));
        list_.push_back(d);
        layers_[r].push_back(d);
        path.push_back(d);
      }
      path.push_back(e.to);
      chains_.push_back({static_cast<int>(k), std::move(path)});
    }
    renumber();
  }

  auto renumber() -> void {
    for (const auto& l : layers_)
      for (size_t k = 0; k < l.size(); k++)
        n_[l[k]].order = static_cast<int>(k);
  }

  // Where on its node (0 to 1 across it) a piece of a chain starts and ends.
  [[nodiscard]] auto start_port(const Chain& c, size_t k) const -> double {
    const auto& e = edges_[c.edge];
    return k == 0 ? (e.from_slot + 0.5) / static_cast<double>(std::max<size_t>(
                                              n_[c.path[k]].outputs.size(), 1))
                  : 0.5;
  }
  [[nodiscard]] auto end_port(const Chain& c, size_t k) const -> double {
    const auto& e = edges_[c.edge];
    return k + 2 == c.path.size()
               ? (e.to_slot + 0.5) / static_cast<double>(std::max<size_t>(
                                         n_[c.path[k + 1]].inputs.size(), 1))
               : 0.5;
  }

  struct Link {
    double top;
    double bottom;
  };

  // Position in the layer and on the port, at both ends of each piece between
  // two layers.
  [[nodiscard]] auto links(int rank) const -> std::vector<Link> {
    std::vector<Link> out;
    for (const auto& c : chains_) {
      if (edges_[c.edge].feedback) continue;
      for (size_t k = 0; k + 1 < c.path.size(); k++) {
        const int a = c.path[k];
        const int b = c.path[k + 1];
        if (n_[a].rank != rank) continue;
        out.push_back(
            {n_[a].order + start_port(c, k), n_[b].order + end_port(c, k)});
      }
    }
    return out;
  }

  [[nodiscard]] auto crossings() const -> int {
    int total = 0;
    for (size_t r = 0; r + 1 < layers_.size(); r++) {
      const auto l = links(static_cast<int>(r));
      for (size_t i = 0; i < l.size(); i++) {
        for (size_t j = i + 1; j < l.size(); j++) {
          const double top = l[i].top - l[j].top;
          const double bottom = l[i].bottom - l[j].bottom;
          if ((top < 0 && bottom > 0) || (top > 0 && bottom < 0)) total++;
        }
      }
    }
    return total;
  }

  // Barycentres, sweeping down and up, keeping the order with the fewest
  // crossings.
  auto order_layers() -> void {
    auto best = layers_;
    int best_count = crossings();
    for (int sweep = 0; sweep < kOrderSweeps && best_count > 0; sweep++) {
      const bool down = sweep % 2 == 0;
      const size_t count = layers_.size();
      for (size_t k = 1; k < count; k++)
        sort_layer(down ? k : count - 1 - k, down);
      const int c = crossings();
      if (c < best_count) {
        best_count = c;
        best = layers_;
      }
    }
    layers_ = best;
    renumber();
    // Neighbours that are better the other way round.
    for (int pass = 0; pass < 8 && best_count > 0; pass++) {
      bool improved = false;
      for (auto& l : layers_) {
        for (size_t k = 0; k + 1 < l.size(); k++) {
          const int a = l[k];
          const int b = l[k + 1];
          l[k] = b;
          l[k + 1] = a;
          n_[a].order = static_cast<int>(k) + 1;
          n_[b].order = static_cast<int>(k);
          const int c = crossings();
          if (c < best_count) {
            best_count = c;
            improved = true;
          } else {
            l[k] = a;
            l[k + 1] = b;
            n_[a].order = static_cast<int>(k);
            n_[b].order = static_cast<int>(k) + 1;
          }
        }
      }
      if (!improved) break;
    }
  }

  auto sort_layer(size_t r, bool down) -> void {
    struct Keyed {
      int id;
      double v;
    };
    std::vector<Keyed> keyed;
    auto& l = layers_[r];
    for (size_t position = 0; position < l.size(); position++) {
      const int id = l[position];
      double sum = 0;
      int count = 0;
      for (const auto& c : chains_) {
        if (edges_[c.edge].feedback) continue;
        for (size_t k = 0; k + 1 < c.path.size(); k++) {
          const int a = c.path[k];
          const int b = c.path[k + 1];
          if (down && b == id) {
            sum += n_[a].order + start_port(c, k);
            count++;
          } else if (!down && a == id) {
            sum += n_[b].order + end_port(c, k);
            count++;
          }
        }
      }
      keyed.push_back({id, count > 0 ? sum / count : n_[id].order + 0.5});
    }
    std::stable_sort(keyed.begin(), keyed.end(),
                     [](const Keyed& a, const Keyed& b) { return a.v < b.v; });
    for (size_t k = 0; k < keyed.size(); k++) {
      l[k] = keyed[k].id;
      n_[keyed[k].id].order = static_cast<int>(k);
    }
  }

  [[nodiscard]] auto port(int id, const std::vector<double>& list,
                          int slot) const -> double {
    return static_cast<size_t>(slot) < list.size() ? list[slot]
                                                   : n_[id].across / 2;
  }

  // Positions across the flow: the least (weighted) bending of the wires that
  // keeps the order and the room in each layer.
  auto assign_across() -> void {
    pieces_.clear();
    for (const auto& c : chains_) {
      const auto& e = edges_[c.edge];
      const size_t last = c.path.size() - 1;
      if (last > 1) {
        pieces_.push_back(
            {e.from, port(e.from, n_[e.from].outputs, e.from_slot), e.to,
             port(e.to, n_[e.to].inputs, e.to_slot), kWeightLongPorts});
      }
      for (size_t k = 0; k < last; k++) {
        const int a = c.path[k];
        const int b = c.path[k + 1];
        const double from_at = k == 0 ? port(a, n_[a].outputs, e.from_slot) : 0;
        const double to_at =
            k + 1 == last ? port(b, n_[b].inputs, e.to_slot) : 0;
        const bool lane_a = k > 0;
        const bool lane_b = k + 1 < last;
        const int weight = e.feedback         ? kWeightFeedback
                           : lane_a && lane_b ? kWeightLong
                           : lane_a || lane_b ? kWeightLongEnd
                                              : kWeightNear;
        pieces_.push_back({a, from_at, b, to_at, weight});
      }
    }
    // The network: one variable per node, one more per piece of wire, in whole
    // grids when Cards are on it (a wire whose ports are not a whole number of
    // grids apart stays as near as it can).
    const double unit = snap_ ? grid_ : 1;
    const std::vector<int> vars = list_;
    std::vector<int> index(n_.size(), -1);
    for (size_t i = 0; i < vars.size(); i++)
      index[vars[i]] = static_cast<int>(i);
    std::vector<Arc> arcs;
    for (const auto& l : layers_) {
      for (size_t k = 0; k + 1 < l.size(); k++) {
        const auto& a = n_[l[k]];
        const auto& b = n_[l[k + 1]];
        const bool lane = a.across == 0 || b.across == 0;
        const double room =
            std::ceil((a.across + (lane ? kLaneGap : kSideGap)) / unit - 1e-9);
        arcs.push_back(
            {index[l[k]], index[l[k + 1]], static_cast<long long>(room), 0});
      }
    }
    int count = static_cast<int>(vars.size());
    for (const auto& p : pieces_) {
      const auto apart =
          static_cast<long long>(round_near((p.from_at - p.to_at) / unit));
      const int aux = count++;
      arcs.push_back({aux, index[p.from], apart >= 0 ? 0 : -apart, p.weight});
      arcs.push_back({aux, index[p.to], apart >= 0 ? apart : 0, p.weight});
    }
    const auto solved = solve_network(count, arcs);
    for (size_t i = 0; i < vars.size(); i++)
      n_[vars[i]].at = static_cast<double>(solved[i]) * unit;
    if (!snap_) settle_straight(index);
    center_branches();
  }

  // With an even fan, every position between the two middle port offsets
  // costs the same total bend. Prefer the midpoint, moving consecutive
  // single-Card layers together so their internal wires stay straight.
  auto center_branches() -> void {
    struct Run {
      std::vector<int> cards;
      std::vector<double> shifts;
      bool fixed = false;
      size_t outgoing = 0;
    };
    std::vector<Run> runs;
    std::vector<int> membership(layers_.size(), -1);
    for (size_t i = 0; i < layers_.size(); ++i) {
      const auto& layer = layers_[i];
      if (layer.size() != 1 || n_[layer.front()].card < 0) continue;
      if (i == 0 || membership[i - 1] < 0) runs.emplace_back();
      membership[i] = static_cast<int>(runs.size() - 1);
      runs.back().cards.push_back(layer.front());
    }
    for (const auto& p : pieces_) {
      const int from = membership[n_[p.from].rank];
      const int to = membership[n_[p.to].rank];
      if (from == to) continue;
      // Leave long lanes and feedback paths to the weighted solver.
      if (p.weight != kWeightNear) {
        if (from >= 0) runs[from].fixed = true;
        if (to >= 0) runs[to].fixed = true;
        continue;
      }
      const auto delta = (n_[p.to].at + p.to_at) - (n_[p.from].at + p.from_at);
      if (from >= 0) {
        runs[from].shifts.push_back(delta);
        ++runs[from].outgoing;
      }
      if (to >= 0) runs[to].shifts.push_back(-delta);
    }
    for (auto& run : runs) {
      auto& shifts = run.shifts;
      if (run.fixed || shifts.empty() || shifts.size() % 2 != 0) continue;
      if (shifts.size() == 2 && run.outgoing == 1) continue;
      std::sort(shifts.begin(), shifts.end());
      const auto mid = shifts.size() / 2;
      const double shift = (shifts[mid - 1] + shifts[mid]) / 2;
      for (const int id : run.cards)
        n_[id].at += snap_ ? near_to(shift, grid_) : shift;
    }
  }

  // Without the grid: wires that came out straight stay exactly straight (ports
  // are not whole numbers), and each straight run moves as one, most of its
  // Cards on the lines of the grid.
  auto settle_straight(const std::vector<int>& index) -> void {
    std::vector<Piece> straight;
    for (const auto& p : pieces_) {
      if (p.weight != kWeightFeedback &&
          n_[p.to].at - n_[p.from].at == round_near(p.from_at - p.to_at))
        straight.push_back(p);
    }
    Components runs(list_.size());
    for (const auto& p : straight) runs.join(index[p.from], index[p.to]);
    for (const auto& members : runs.groups()) {
      std::vector<int> group;
      for (const int i : members) group.push_back(list_[i]);
      // Exact positions from the first member, following its straight wires.
      std::vector<char> seen(n_.size(), 0);
      seen[group[0]] = 1;
      std::vector<int> queue = {group[0]};
      for (size_t head = 0; head < queue.size(); head++) {
        const int u = queue[head];
        for (const auto& p : straight) {
          if (p.from == u && !seen[p.to]) {
            n_[p.to].at = n_[u].at + p.from_at - p.to_at;
            seen[p.to] = 1;
            queue.push_back(p.to);
          } else if (p.to == u && !seen[p.from]) {
            n_[p.from].at = n_[u].at + p.to_at - p.from_at;
            seen[p.from] = 1;
            queue.push_back(p.from);
          }
        }
      }
      // The shift that puts the most Cards on the grid, the smallest of those.
      double best_shift = 0;
      double best_score = -1;
      std::vector<int> cards;
      for (const int id : group)
        if (n_[id].card >= 0) cards.push_back(id);
      for (const int id : cards.empty() ? group : cards) {
        const double shift = near_to(n_[id].at, grid_) - n_[id].at;
        double score = 0;
        for (const int o : cards) {
          const double v = (n_[o].at + shift) / grid_;
          if (std::abs(v - round_near(v)) < 1e-6) score += n_[o].across;
        }
        if (score > best_score + 1e-9 ||
            (std::abs(score - best_score) <= 1e-9 &&
             std::abs(shift) < std::abs(best_shift) - 1e-9)) {
          best_score = score;
          best_shift = shift;
        }
      }
      for (const int id : group) n_[id].at += best_shift;
    }
  }

  // Keep rows aligned at their shortest Card's height. Taller Cards only
  // delay their successors and the columns they actually occupy.
  auto assign_along() -> void {
    std::map<int, std::vector<int>> parents;
    for (const auto& chain : chains_) {
      const auto& edge = edges_[chain.edge];
      if (edge.feedback) {
        parents[edge.from].push_back(edge.to);
      } else {
        for (size_t k = 1; k < chain.path.size(); ++k)
          parents[chain.path[k]].push_back(chain.path[k - 1]);
      }
    }
    std::vector<int> protruding;
    double row = 0;
    for (const auto& layer : layers_) {
      double shortest = std::numeric_limits<double>::infinity();
      for (const int id : layer) {
        auto& node = n_[id];
        double top = row;
        for (const int p : parents[id]) {
          const auto& parent = n_[p];
          const double gap = parent.card >= 0 ? kLayerGap : 0;
          top = std::max(top, parent.layer_at + parent.along + gap);
        }
        for (const int obstacle : protruding) {
          const auto& other = n_[obstacle];
          if (node.at + node.across + kLaneGap > other.at &&
              other.at + other.across + kLaneGap > node.at)
            top = std::max(top, other.layer_at + other.along + kLayerGap);
        }
        node.layer_at = ceil_to(top, grid_);
        if (node.card >= 0) shortest = std::min(shortest, node.along);
      }
      if (std::isfinite(shortest))
        row = ceil_to(row + shortest + kLayerGap, grid_);
      auto extends = [&](int id) {
        return n_[id].layer_at + n_[id].along + kLayerGap > row;
      };
      std::erase_if(protruding, [&](int id) { return !extends(id); });
      for (const int id : layer)
        if (n_[id].card >= 0 && extends(id)) protruding.push_back(id);
    }
  }

  [[nodiscard]] auto wire_lines() const -> std::vector<Line> {
    std::vector<Line> lines;
    struct At {
      double across;
      double along;
    };
    auto point = [&](const Chain& c, size_t k) -> At {
      const auto& e = edges_[c.edge];
      const int id = c.path[k];
      const auto& v = n_[id];
      if (k == 0)
        return {v.at + port(id, v.outputs, e.from_slot), v.layer_at + v.along};
      if (k == c.path.size() - 1)
        return {v.at + port(id, v.inputs, e.to_slot), v.layer_at};
      return {v.at, v.layer_at};
    };
    for (const auto& c : chains_) {
      if (edges_[c.edge].feedback) continue;
      for (size_t k = 0; k + 1 < c.path.size(); k++) {
        const At a = point(c, k);
        const At b = point(c, k + 1);
        lines.push_back({a.across, a.along, b.across, b.along});
      }
    }
    return lines;
  }

  std::vector<Node>& n_;
  std::vector<Edge> edges_;
  std::vector<int>& list_;
  double grid_;
  bool snap_;
  std::vector<std::vector<int>> layers_;
  std::vector<Piece> pieces_;
  std::vector<Chain> chains_;
};

}  // namespace

auto lay_out(std::vector<Node>& nodes, std::vector<Edge> edges,
             std::vector<int>& list, double grid, bool snap)
    -> std::vector<Line> {
  return Layered(nodes, std::move(edges), list, grid, snap).run();
}

}  // namespace tsugumi::layout::placement
