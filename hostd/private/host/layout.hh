// Arrange and Untangle Wires: the two operations that rewrite where a
// project's Cards sit (layout.bin) are worked out here, once, for every
// client (LayoutArrange / LayoutUntangle of protocol/host.fbs).
//
// Both are functions of a Scene, what a canvas draws in one scope: a Card's
// size and the places of its ports depend on how the window draws them and on
// its grid, so the client measures and the core decides. Nothing here reads or
// writes a document: the answer is a proposal the client saves as one edit.
//
// Everything is plain arithmetic on doubles in a fixed order (no map or set is
// iterated, sorts are total orders, and the files are built without floating
// point contraction), so the same scene gives the same answer on every machine.
#pragma once

#include <optional>
#include <set>
#include <string>
#include <utility>
#include <vector>

namespace tsugumi::layout {

struct Port {
  std::string name;
  // Where the port is on its Card, from the Card's top-left corner.
  double x = 0;
  double y = 0;
};

struct Card {
  std::string id;
  // Where the Card is drawn now.
  double x = 0;
  double y = 0;
  double width = 0;
  double height = 0;
  // In the order drawn.
  std::vector<Port> inputs;
  std::vector<Port> outputs;
  // Its ports may be drawn in another order.
  bool reorderable = false;
};

struct Wire {
  std::string from;
  std::string from_port;
  std::string to;
  std::string to_port;
};

// An output frame (`id` is its Card's) or a note.
struct Box {
  std::string id;
  double x = 0;
  double y = 0;
  double width = 0;
  double height = 0;
  std::string card{};
};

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

// One port of a Card in Card and the inner Card it goes to or comes from.
struct BarEnd {
  std::string name;
  std::string card;
  std::string port;
};

// A bar of a Card in Card's inner canvas; `at` when it was put there by hand.
struct Bar {
  std::vector<BarEnd> ends;
  std::optional<Point> at;
};

struct Scene {
  double grid = 20;
  // The grid is on: Cards are placed on it.
  bool snap = false;
  std::vector<Card> cards;
  std::vector<Wire> wires;
  std::vector<Box> notes;
  Bar inputs;
  Bar outputs;
  std::vector<std::vector<std::string>> groups{};
};

struct Place {
  std::string id;
  double x = 0;
  double y = 0;
};

struct PortOrder {
  std::string id;
  std::vector<std::string> inputs;
  std::vector<std::string> outputs;
};

struct Proposal {
  std::vector<Place> cards;
  std::vector<Place> notes;
  // Only the Cards whose order changes.
  std::vector<PortOrder> port_orders;
};

// Places the Cards and notes, gives ports the order that
// crosses fewer wires, and places the Cards once more for that order. The bars
// are taken to follow the Cards.
auto arrange(const Scene& scene) -> Proposal;

// A display-only branch point where the wires of one output split
// (layout.bin's CardPlace.junctions): it never changes a connection.
struct Junction {
  std::string card;
  std::string port;
  double x = 0;
  double y = 0;
};

// The outputs with at least this many connected inputs get a junction when
// arranged.
inline constexpr size_t junction_fan = 3;
// An output with at least this many connected inputs can have a junction: a
// person may place one by hand, and Arrange keeps it.
inline constexpr size_t junction_inputs = 2;

// An output's (card, port).
using OutputKey = std::pair<std::string, std::string>;

// Where Arrange puts the junctions of the scene's outputs once the Cards and
// port orders of `arranged` apply: of the outputs with junction_fan inputs,
// and of those in `kept` (outputs that had a junction) with junction_inputs.
// Along the flow in the middle of the free lane between the output and its
// nearest input (past the Cards spanning the inputs' width that reach into
// it; two grids past the output when no input is further along), on the grid
// when snapping. Across it at the median of the inputs, moved to the nearer
// side of a Card it would fall on (half a grid clear). The trunk then carries
// the wire to where the inputs are and the branches are short. The UIs place
// one added by hand by the same rule.
auto junctions(const Scene& scene, const Proposal& arranged,
               const std::set<OutputKey>& kept = {}) -> std::vector<Junction>;

// Reorders ports where the wires then cross less; no Card moves. With `around`
// (the Cards a drag just moved) only they and the Cards wired to them may
// change.
auto untangle(const Scene& scene, const std::vector<std::string>& around)
    -> Proposal;

// The steps of Arrange and Untangle Wires (layout_place.cc, layout_wires.cc).

auto sorted_unique(std::vector<double> coordinates) -> std::vector<double>;

// A layered drawing of the graph, the way a person lays one out by hand: wires
// that can be straight are, what comes after a split in the graph stays in its
// own column, gaps follow the real size of each Card, and notes go in free room
// near what they belong to. Free notes retain their position where possible.
auto place(const Scene& scene) -> Proposal;

// Fill only missing places. Scene cards with an id in missing have no saved
// position; all others stay put. New Cards wired to each other are drawn by
// data flow as `place` draws them, and each such group goes after the placed
// Cards that feed it (or before those it feeds), else in the free room beside
// the drawing, as notes do.
auto place_missing(const Scene& scene, const std::vector<std::string>& missing)
    -> Proposal;

// Where the canvas draws each wire (its points), given the Cards in
// its way: a wire going along the flow whose curve touches no Card stays that
// curve (sampled), any other takes the cheapest path on a grid of lines beside
// the Cards. The same search as the clients' WireRouter, whose routes it must
// give (tests/fixtures/wire-routes.json).
struct WireEnds {
  Point a;
  Point b;
};
auto route_wires(const std::vector<Rect>& obstacles,
                 const std::vector<WireEnds>& wires)
    -> std::vector<std::vector<Point>>;

// Pairs of wires that cross, each counted once.
auto crossing_pairs(const std::vector<std::vector<Point>>& paths,
                    const std::vector<WireEnds>& ends) -> int;

}  // namespace tsugumi::layout
