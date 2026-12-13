#include "host/layout.hh"

#include <gtest/gtest.h>

#include <algorithm>
#include <cmath>
#include <fstream>
#include <iterator>
#include <map>

#include "tsugumi/util/json.hh"

namespace tsugumi::layout {
namespace {
using Json = hosq::json::GenericDom<>;
template <class T>
auto decode(const Json& j) -> T {
  T v;
  if (auto e = schema::decode(j, v)) throw std::runtime_error(e->message);
  return v;
}
auto object(const Json& j) -> std::map<std::string, Json> {
  const auto v = decode<schema::v::Mapping<schema::v::String, schema::Json>>(j);
  return {v.value().begin(), v.value().end()};
}
auto array(const Json& j) -> std::vector<Json> {
  return decode<schema::v::Array<schema::Json>>(j).value();
}
auto text(const Json& j) -> std::string {
  return decode<schema::v::String>(j).value();
}
auto number(const Json& j) -> double {
  return decode<schema::Number>(j).value();
}
auto list(const std::map<std::string, Json>& o, const std::string& key)
    -> std::vector<Json> {
  return o.contains(key) ? array(o.at(key)) : std::vector<Json>{};
}
auto fixture(const char* name) -> std::vector<Json> {
  std::ifstream f(std::string(TSUGUMI_LAYOUT_FIXTURES) + "/" + name);
  if (!f) throw std::runtime_error(std::string("missing fixture: ") + name);
  return array(
      schema::capture(std::string(std::istreambuf_iterator<char>(f), {})));
}
TEST(Layout, ArrangeReservesMeasuredNotesBesideTheirCards) {
  Scene scene;
  scene.snap = true;
  for (int i = 0; i < 35; ++i) {
    const auto id = std::to_string(i);
    scene.cards.push_back(
        {id, 0, 0, 240, 80, {{"in", 120, 0}}, {{"out", 120, 80}}});
    if (i % 7) scene.wires.push_back({std::to_string(i - 1), "out", id, "in"});
  }
  for (int i = 0; i < 20; ++i)
    scene.notes.push_back({"note-" + std::to_string(i), 0, 0,
                           180.0 + (i % 4) * 100, 110.0 + (i % 3) * 215,
                           std::to_string(i / 2)});
  scene.notes.push_back({"free", -800, -800, 170, 120});
  scene.notes.push_back({"overlap", -800, -800, 250, 400});
  const auto result = arrange(scene);
  ASSERT_EQ(result.notes.size(), scene.notes.size());
  std::map<std::string, Place> positions;
  for (const auto& p : result.cards) positions[p.id] = p;
  for (const auto& p : result.notes) positions[p.id] = p;
  std::vector<Rect> occupied;
  for (const auto& p : result.cards) occupied.push_back({p.x, p.y, 240, 80});
  for (const auto& n : scene.notes) {
    const auto& p = positions.at(n.id);
    if (!n.card.empty()) {
      const auto& card = positions.at(n.card);
      EXPECT_GE(p.x, card.x + 260);
      EXPECT_GE(p.y, card.y);
    }
    for (const auto& r : occupied)
      EXPECT_FALSE(p.x < r.x + r.width && r.x < p.x + n.width &&
                   p.y < r.y + r.height && r.y < p.y + n.height)
          << n.id;
    occupied.push_back({p.x, p.y, n.width, n.height});
  }
  // Card 0's two notes wrap into adjacent columns aligned with its top.
  const auto& card = positions.at("0");
  const auto& first = positions.at("note-0");
  const auto& second = positions.at("note-1");
  EXPECT_EQ(first.x, card.x + 260);
  EXPECT_EQ(first.y, card.y);
  EXPECT_EQ(second.x, first.x + 200);  // 180-wide note and a 20-unit gap.
  EXPECT_EQ(second.y, card.y);
  EXPECT_EQ(positions.at("free").x, -800);
  EXPECT_EQ(positions.at("free").y, -800);
  for (auto& n : scene.notes) {
    n.x = positions.at(n.id).x;
    n.y = positions.at(n.id).y;
  }
  for (const auto& p : arrange(scene).notes) {
    EXPECT_EQ(p.x, positions.at(p.id).x);
    EXPECT_EQ(p.y, positions.at(p.id).y);
  }
}

TEST(Layout, AShortBranchCanContinueBesideATallGroup) {
  Scene scene;
  for (const auto id :
       {"start", "first", "middle", "last", "side", "end", "join"})
    scene.cards.push_back(
        {id, 0, 0, 120, 60, {{"in", 60, 0}}, {{"out", 60, 60}}});
  scene.groups = {{"first", "middle", "last"}};
  scene.wires = {
      {"start", "out", "first", "in"}, {"first", "out", "middle", "in"},
      {"middle", "out", "last", "in"}, {"start", "out", "side", "in"},
      {"side", "out", "end", "in"},    {"last", "out", "join", "in"}};
  for (const bool snap : {false, true}) {
    scene.snap = snap;
    std::map<std::string, Place> at;
    for (const auto& card : arrange(scene).cards) at[card.id] = card;
    EXPECT_GT(at.at("end").y, at.at("side").y + 60);
    EXPECT_LT(at.at("end").y, at.at("last").y);
    EXPECT_TRUE(at.at("end").x + 120 < at.at("last").x - 18 ||
                at.at("end").x > at.at("last").x + 120 + 18);
    EXPECT_GT(at.at("join").y, at.at("last").y + 60 + 18);
  }
}

TEST(Layout, ExternalBranchesFollowThePhysicalOrderOfGroupPorts) {
  Scene scene;
  for (const auto id : {"upRight", "upLeft", "root", "right", "left"})
    scene.cards.push_back(
        {id, 0, 0, 120, 60, {{"in", 60, 0}}, {{"out", 60, 60}}});
  scene.cards[2].outputs = {{"left", 30, 60}, {"right", 90, 60}};
  for (size_t i : {3, 4})
    scene.cards[i].inputs = {{"in", 40, 0}, {"external", 80, 0}};
  scene.groups = {{"root", "right", "left"}};
  scene.wires = {{"root", "left", "left", "in"},
                 {"root", "right", "right", "in"},
                 {"upRight", "out", "right", "external"},
                 {"upLeft", "out", "left", "external"}};
  std::map<std::string, Place> at;
  for (const auto& card : arrange(scene).cards) at[card.id] = card;
  EXPECT_LT(at.at("left").x, at.at("right").x);
  EXPECT_LT(at.at("upLeft").x, at.at("upRight").x);
}

TEST(Layout, EvenBranchesCenterTheSplitAndTheJoinedChain) {
  for (const auto& [count, snap] : {std::pair{2, false}, std::pair{2, true},
                                   std::pair{4, false}, std::pair{4, true}}) {
    Scene scene;
    scene.snap = snap;
    scene.cards.push_back({"start", 0, 0, 120, 40, {}, {{"out", 60, 40}}});
    Card join{"compare", 0, 0, 240, 80, {}, {{"out", 120, 80}}};
    for (int i = 0; i < count; ++i) {
      const auto id = std::to_string(i);
      scene.cards.push_back(
          {id, 0, 0, 240, 80, {{"in", 120, 0}}, {{"out", 120, 80}}});
      join.inputs.push_back({id, 240.0 * (i + 1) / (count + 1), 0});
      scene.wires.push_back({"start", "out", id, "in"});
      scene.wires.push_back({id, "out", "compare", id});
    }
    scene.cards.push_back(join);
    scene.cards.push_back({"record", 0, 0, 240, 80, {{"in", 120, 0}}, {}});
    scene.wires.push_back({"compare", "out", "record", "in"});

    const auto result = arrange(scene);
    std::map<std::string, double> x;
    for (const auto& p : result.cards) x[p.id] = p.x;
    // The branch point follows the two middle input ports. Off-grid
    // placement can leave different gaps at the outer edges.
    const auto left = x.at(std::to_string(count / 2 - 1));
    const auto right = x.at(std::to_string(count / 2));
    const double middle = (left + right) / 2 + 120;
    EXPECT_DOUBLE_EQ(x.at("start") + 60, middle);
    EXPECT_DOUBLE_EQ(x.at("compare") + 120, middle);
    EXPECT_DOUBLE_EQ(x.at("record") + 120, middle);
    if (count == 2) continue;
    const auto forks = junctions(scene, result);
    ASSERT_EQ(forks.size(), 1u);
    EXPECT_DOUBLE_EQ(forks.front().x, middle);
  }
}

TEST(Layout, ALongBranchStaysNearItsDestination) {
  Scene scene;
  scene.snap = true;
  for (const auto id : {"start", "table", "map", "model", "view", "out"})
    scene.cards.push_back({id, 0, 0, 200, 70, {}, {{"out", 100, 70}}});
  auto connect = [&](size_t from, size_t to) {
    const auto& source = scene.cards[from].id;
    scene.cards[to].inputs.push_back({source, 0, 0});
    scene.wires.push_back({source, "out", scene.cards[to].id, source});
  };
  connect(0, 1);
  connect(1, 2);
  connect(2, 3);
  connect(0, 4);
  connect(3, 5);
  connect(1, 3);
  connect(2, 4);
  connect(1, 5);
  for (auto& card : scene.cards)
    for (size_t i = 0; i < card.inputs.size(); ++i)
      card.inputs[i].x = card.width * (i + 1) / (card.inputs.size() + 1);
  std::map<std::string, double> x;
  for (const auto& p : arrange(scene).cards) x[p.id] = p.x;
  EXPECT_NEAR(x.at("start") + 100,
              x.at("view") + scene.cards[4].inputs.front().x, scene.grid);
}

TEST(Layout, AThroughWireCurvesIntoAClearLaneBesideACard) {
  const Rect card{0, 120, 120, 80};
  const auto path = route_wires({card}, {{{120, 0}, {120, 320}}}).front();
  bool bends = false;
  bool clearLane = false;
  for (size_t i = 1; i < path.size(); ++i) {
    const auto p = path[i - 1], q = path[i];
    if (p.x != q.x && p.y != q.y) bends = true;
    if (p.y <= 160 && q.y >= 160) {
      clearLane = p.x >= 140 && q.x >= 140;
    }
  }
  EXPECT_TRUE(bends);
  EXPECT_TRUE(clearLane);
}

TEST(Layout, BypassUsesTheClearOutsideLaneAtAThreeInputJoin) {
  const std::vector<Rect> boxes{{120, 37, 106, 36},  {120, 124, 106, 36},
                                {50, 220, 106, 36},  {203, 220, 106, 36},
                                {124, 347, 106, 36}, {345, 62, 225, 141},
                                {250, 316, 123, 74}};
  const std::vector<WireEnds> wires{
      {{173, 73}, {173, 124}},  {{173, 73}, {150.5, 347}},
      {{173, 160}, {103, 220}}, {{173, 160}, {256, 220}},
      {{103, 256}, {177, 347}}, {{256, 256}, {203.5, 347}}};
  const auto paths = route_wires(boxes, wires);
  EXPECT_EQ(crossing_pairs(paths, wires), 0);
  EXPECT_TRUE(std::ranges::any_of(paths[1], [](Point p) { return p.x < 50; }));
}

TEST(Layout, ArrangeMovesTheBypassInputOutsideTheTwoBranches) {
  Scene scene;
  for (const auto id : {"read", "prep", "left", "right", "join"}) {
    Card card;
    card.id = id;
    card.width = 106;
    card.height = 36;
    card.reorderable = true;
    card.inputs = {{"in", 53, 0}};
    if (card.id == "join")
      card.inputs = {{"left", 26.5, 0}, {"bypass", 53, 0}, {"right", 79.5, 0}};
    card.outputs = {{"out", 53, 36}};
    scene.cards.push_back(card);
  }
  scene.wires = {
      {"read", "out", "prep", "in"},     {"prep", "out", "left", "in"},
      {"prep", "out", "right", "in"},    {"left", "out", "join", "left"},
      {"read", "out", "join", "bypass"}, {"right", "out", "join", "right"}};
  const auto result = arrange(scene);
  const auto it = std::ranges::find(result.port_orders, "join", &PortOrder::id);
  ASSERT_NE(it, result.port_orders.end());
  ASSERT_EQ(it->inputs.size(), 3u);
  EXPECT_TRUE(it->inputs.front() == "bypass" || it->inputs.back() == "bypass");
}
TEST(Layout, RouterMatchesPresentationPaths) {
  for (const auto& j : fixture("wire-routes.json")) {
    const auto c = object(j);
    SCOPED_TRACE(text(c.at("name")));
    std::vector<Rect> obstacles;
    for (const auto& o : list(c, "obstacles")) {
      const auto r = object(o);
      obstacles.push_back({number(r.at("x")), number(r.at("y")),
                           number(r.at("width")), number(r.at("height"))});
    }
    auto point = [](const Json& j) {
      const auto p = object(j);
      return Point{number(p.at("x")), number(p.at("y"))};
    };
    std::vector<WireEnds> wires;
    for (const auto& j : list(c, "wires")) {
      const auto w = object(j);
      wires.push_back({point(w.at("a")), point(w.at("b"))});
    }
    const auto paths = route_wires(obstacles, wires);
    ASSERT_EQ(paths.size(), wires.size());
    for (size_t i = 0; i < paths.size(); ++i) {
      const auto& ps = paths[i];
      ASSERT_FALSE(ps.empty());
      EXPECT_NEAR(ps.front().x, wires[i].a.x, 1e-6);
      EXPECT_NEAR(ps.front().y, wires[i].a.y, 1e-6);
      EXPECT_NEAR(ps.back().x, wires[i].b.x, 1e-6);
      EXPECT_NEAR(ps.back().y, wires[i].b.y, 1e-6);
      for (const auto p : ps)
        EXPECT_TRUE(std::isfinite(p.x) && std::isfinite(p.y));
      for (const auto& box : obstacles) {
        const auto inside = [&](auto p) {
          return p.x > box.x + 2 && p.x < box.x + box.width - 2 &&
                 p.y > box.y + 2 && p.y < box.y + box.height - 2;
        };
        if (inside(ps.front()) || inside(ps.back())) continue;
        for (size_t k = 1; k < ps.size(); ++k)
          for (int sample = 0; sample <= 20; ++sample) {
            const auto t = sample / 20.0;
            EXPECT_FALSE(
                inside(Point{ps[k - 1].x + t * (ps[k].x - ps[k - 1].x),
                             ps[k - 1].y + t * (ps[k].y - ps[k - 1].y)}));
          }
      }
    }
  }
}

// A junction sits in the free lane below the output, across the flow at the
// median of its inputs, and clear of the Cards.
// A Card 20 to the left above another puts its clearance line on the lower
// Card's edge (Cards on a 20 grid are 240 wide). A wire looping back from the
// lower Card to the upper one keeps the full clearance beside the lower Card
// instead of running along that edge.
TEST(Layout, LoopKeepsClearOfTheCardBesideIt) {
  const Rect upper{0, 0, 240, 76}, lower{20, 200, 240, 76};
  const auto paths = route_wires({upper, lower}, {{{200, 276}, {180, 0}}});
  ASSERT_EQ(paths.size(), 1u);
  for (size_t k = 1; k < paths[0].size(); ++k) {
    const auto p = paths[0][k - 1], q = paths[0][k];
    if (p.x != q.x || std::max(p.y, q.y) <= lower.y ||
        std::min(p.y, q.y) >= lower.y + lower.height)
      continue;
    EXPECT_GE(p.x, lower.x + lower.width + 20 - 1e-6) << "at x " << p.x;
  }
}

TEST(Layout, JunctionGoesToTheLaneAtTheMedianOfItsInputs) {
  Scene scene;
  auto card = [&](const std::string& id, double x, double y, double height) {
    Card c;
    c.id = id;
    c.x = x;
    c.y = y;
    c.width = 160;
    c.height = height;
    c.inputs.push_back({"in", 80, 0});
    c.outputs.push_back({"out", 80, height});
    scene.cards.push_back(c);
  };
  card("s", 0, 0, 120);
  // Beside the source and taller: the lane starts below it.
  card("tall", 200, 0, 200);
  for (const auto* id : {"a", "b", "c"}) {
    card(id, (id[0] - 'a') * 200.0, 400, 120);
    scene.wires.push_back({"s", "out", id, "in"});
  }
  auto only = [&] {
    const auto list = junctions(scene, {});
    EXPECT_EQ(list.size(), 1U);
    return list.empty() ? Junction{} : list.front();
  };
  const auto j = only();
  EXPECT_DOUBLE_EQ(j.y, 300);  // the middle of 200..400
  EXPECT_DOUBLE_EQ(j.x, 280);  // the median of 80, 280, 480

  // A Card in the lane where the median falls: to its nearer side, half a
  // grid clear of it.
  card("m", 220, 250, 100);
  const auto clear = only();
  EXPECT_DOUBLE_EQ(clear.y, 300);
  EXPECT_DOUBLE_EQ(clear.x, 210);
}
}  // namespace
}  // namespace tsugumi::layout
