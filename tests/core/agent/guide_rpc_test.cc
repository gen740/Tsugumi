// Guide policy is exercised through the public Host socket without a provider.
#include <flatbuffers/idl.h>

#include <algorithm>
#include <hosq/hosq.hh>
#include <hosq/json/dom.hh>
#include <map>
#include <regex>
#include <set>

#include "fixture.hh"
#include "host/enum_names.hh"
#include "tsugumi/protocol/guide_script_generated.h"

namespace tsugumi::test {
namespace {
using Dom = hosq::json::GenericDom<>;
using Json = hosq::Elem<hosq::decode::json_dom<> | hosq::store::assign,
                        hosq::encode::json_dom>;
namespace v = hosq::types::value;
namespace G = Tsugumi::GuideScript;
auto Parse(std::string_view raw) -> Dom {
  Dom d;
  if (auto e = d.assign(raw)) throw std::runtime_error(std::string(e.detail));
  return d;
}
auto Array(const Dom& d, std::string_view path) -> std::vector<Dom> {
  v::Array<Json> value;
  if (!d[path].exists()) return {};
  if (auto e = d[path].decode_into(value))
    throw std::runtime_error(std::string(e.detail));
  return value.value();
}
auto String(const Dom& d, std::string_view path = "") -> std::string {
  return d[path].exists() ? JsonString(d.source(), path) : "";
}
auto State(const Reply& r) -> H::GuideStateT {
  if (!r.Code().empty())
    throw std::runtime_error(r.Code() + ": " + r.Failure()->message()->str());
  const auto* s = r.HostValue()->value_as_GuideState();
  if (!s) throw std::runtime_error("Missing guide state");
  return *std::unique_ptr<H::GuideStateT>(s->UnPack());
}
auto Lang(const std::string& language) -> H::Language {
  return language == "en" ? H::Language::En : H::Language::Ja;
}
auto GuideGet(client::Connection& c, std::string session = "desktop",
              H::Language language = H::Language::Ja) -> H::GuideStateT {
  return State(Call(c, H::RequestPayload::GuideGetRequest, [&](Builder& b) {
    return H::CreateGuideGetRequest(b, b.CreateString(session),
                                    language)
        .Union();
  }));
}
auto Advance(client::Connection& c, H::GuideInputT e,
             std::string session = "desktop", H::Language language = H::Language::Ja)
    -> H::GuideStateT {
  return State(Call(c, H::RequestPayload::GuideAdvanceRequest, [&](Builder& b) {
    const auto event = H::GuideInput::Pack(b, &e);
    return H::CreateGuideAdvanceRequest(b, b.CreateString(session),
                                        language, event)
        .Union();
  }));
}
auto Event(std::string_view kind, std::string text = "") -> H::GuideInputT {
  H::GuideInputT e;
  e.kind = host::EnumNamed(H::EnumValuesGuideInputKind(),
                           H::EnumNameGuideInputKind, kind);
  EXPECT_NE(e.kind, H::GuideInputKind::unspecified) << kind;
  e.text = std::move(text);
  return e;
}
const std::filesystem::path root = TSUGUMI_GUIDE_TEST_ROOT;
const std::filesystem::path guide = root / "hostd/agent/Shared";
const std::filesystem::path demos = TSUGUMI_DEMOS_DIR;
auto ReadResource(const std::filesystem::path& path) -> std::string {
  if (!std::filesystem::is_regular_file(path))
    throw std::runtime_error("Missing guide test resource: " + path.string());
  return Read(path);
}

// The script as hostd embeds it: its text parsed against guide_script.fbs.
auto ReadScript(std::string_view language) -> G::ScriptT {
  flatbuffers::Parser parser;
  const auto schema = ReadResource(root / "protocol/guide_script.fbs");
  if (!parser.Parse(schema.c_str()))
    throw std::runtime_error("guide script schema: " + parser.error_);
  const auto text =
      ReadResource(guide / (language == "en" ? "guide-script.en.json"
                                             : "guide-script.json"));
  if (!parser.ParseJson(text.c_str()))
    throw std::runtime_error("guide script: " + parser.error_);
  G::ScriptT script;
  G::GetScript(parser.builder_.GetBufferPointer())->UnPackTo(&script);
  return script;
}

TEST(GuideScript, BothLanguagesHaveCompleteTransitionsAndRealDemoTargets) {
  for (const std::string language : {"ja", "en"}) {
    const auto script = ReadScript(language);
    std::set<std::string> tours;
    std::map<std::string, const G::StepT*> steps;
    for (const auto& tour : script.tours) {
      EXPECT_TRUE(tours.insert(tour->id).second);
      for (const auto* group : {&tour->home, &tour->steps})
        for (const auto& step : *group)
          EXPECT_TRUE(
              steps.emplace(tour->id + "/" + step->id, step.get()).second);
    }
    const auto index = Parse(ReadResource(demos / language / "index.json"));
    for (const auto& demo : tours) {
      std::string folder;
      for (const auto& entry : Array(index, "/demos"))
        if (String(entry, "/id") == demo) folder = String(entry, "/path");
      ASSERT_FALSE(folder.empty());
      const auto dir = demos / language / folder;
      const auto project = Parse(ReadResource(dir / "tsugumi.json"));
      std::set<std::string> cards;
      for (const auto& card : Array(project, "/canvas/cards"))
        cards.insert(String(card, "/id"));
      for (const auto& [id, step] : steps) {
        if (!id.starts_with(demo + "/")) continue;
        SCOPED_TRACE(language + ":" + id);
        const G::ShowT empty;
        const auto& show = step->show ? *step->show : empty;
        std::set<std::string> choices(show.choices.begin(), show.choices.end()),
            next;
        auto resolve = [&](const std::string& target) {
          return !target.contains('/') ? demo + "/" + target : target;
        };
        for (const auto& n : step->next) {
          next.insert(n->choice);
          EXPECT_TRUE(steps.contains(resolve(n->step)));
        }
        EXPECT_EQ(choices, next);
        if (!step->finished.empty()) {
          EXPECT_TRUE(steps.contains(resolve(step->finished)));
          EXPECT_TRUE(steps.contains(demo + "/failed"));
          EXPECT_TRUE(std::ranges::any_of(show.actions, [](const auto& action) {
            return action->kind == G::ActionKind::run;
          }));
        }
        for (const auto& action : show.actions)
          if (!action->demo.empty()) EXPECT_TRUE(tours.contains(action->demo));
        const auto& h = show.highlight;
        if (h.starts_with("card:"))
          EXPECT_TRUE(cards.contains(h.substr(5, h.find('/', 5) - 5)));
        if (h.starts_with("demo:")) EXPECT_EQ(h, "demo:" + demo);
        if (h.starts_with("param:")) {
          ASSERT_TRUE(show.open.starts_with("card:"));
          const auto params = ReadResource(dir / "definitions" /
                                           show.open.substr(5) / "params.nix");
          const std::regex assignment("(^|[;{])\\s*" + h.substr(6) + "\\s*=");
          EXPECT_TRUE(std::regex_search(params, assignment));
        }
      }
      ASSERT_TRUE(steps.contains(demo + "/farewell"));
      ASSERT_TRUE(steps.at(demo + "/farewell")->show);
      EXPECT_TRUE(steps.at(demo + "/farewell")->show->end_tour);
    }
    ASSERT_TRUE(script.no_connection->show);
    const auto& actions = script.no_connection->show->actions;
    for (const auto kind :
         {G::ActionKind::open_settings, G::ActionKind::open_demo})
      EXPECT_TRUE(std::ranges::any_of(
          actions, [&](const auto& action) { return action->kind == kind; }));
    if (script.other_project->show)
      for (const auto& action : script.other_project->show->actions)
        EXPECT_TRUE(tours.contains(action->demo));
  }
}

class GuideFixture : public AgentFixture {
 protected:
  auto SetUp() -> void override {
    // hostd resolves $demo against its installed catalog, never a client list.
    for (const auto& language : {"ja", "en"})
      Write(directory.path / "demos" / language / "index.json",
            ReadResource(demos / language / "index.json"));
    AgentFixture::SetUp();
  }
  auto Choose(const H::GuideStateT& s, const std::string& choice,
              const std::string& lang = "ja", client::Connection* c = nullptr)
      -> H::GuideStateT {
    auto e = Event("message", choice);
    e.expected_step = s.step;
    e.project = s.project;
    return Advance(c ? *c : *host, e, "desktop", Lang(lang));
  }
  auto Observe(const std::string& run, const std::string& state, bool active,
               const std::string& lang = "ja") -> H::GuideStateT {
    auto e = Event("observe");
    e.project = "/copy";
    e.connected = true;
    e.run = run;
    e.state = host::EnumNamed(Tsugumi::Data::EnumValuesRunState(),
                              Tsugumi::Data::EnumNameRunState, state);
    e.active = active;
    return Advance(*host, e, "desktop", Lang(lang));
  }
  auto Start(const std::string& demo, const std::string& lang = "ja")
      -> H::GuideStateT {
    auto e = Event("start");
    e.demo = demo;
    e.title = demo;
    e.project = "/copy";
    Advance(*host, e, "desktop", Lang(lang));
    return Observe("-", "none", false, lang);
  }
};
TEST_F(GuideFixture,
       InterestChoicesFallbackAndLanguageShareOneStateWithoutAModel) {
  auto s = Advance(*host, Event("interest", "集計"));
  EXPECT_EQ(s.step, "report/pick");
  EXPECT_EQ(s.highlight, "demo:report");
  s = Choose(s, "もっと詳しく");
  EXPECT_EQ(s.step, "report/about");
  const auto english = GuideGet(*host, "desktop", H::Language::En);
  EXPECT_EQ(english.step, s.step);
  EXPECT_NE(english.say, s.say);
  for (const auto* interest : {"Aggregating data and reports", "Anything"})
    EXPECT_EQ(Advance(*host, Event("interest", interest), "desktop", H::Language::En).step,
              "report/pick");
}
TEST_F(GuideFixture,
       TourRunsWithoutConfirmationsThroughFailureRetryChangeAndFarewell) {
  const std::string lang = "ja";
  const std::string demo = "report";
  const auto script = ReadScript(lang);
  const auto tour = std::ranges::find_if(
      script.tours, [&](const auto& t) { return t->id == demo; });
  ASSERT_NE(tour, script.tours.end());
  const auto result = std::ranges::find_if(
      (*tour)->steps, [](const auto& s) { return s->id == "result"; });
  ASSERT_NE(result, (*tour)->steps.end());
  const auto& next = (*result)->next;
  const auto choose_destination = [&](const H::GuideStateT& state,
                                      std::string_view destination) {
    for (const auto& n : next)
      if (n->step == destination) return Choose(state, n->choice, lang);
    throw std::runtime_error("Missing tour transition");
  };
  auto s = Start(demo, lang);
  ASSERT_EQ(s.step, demo + "/start");
  EXPECT_EQ(s.highlight, "run");
  EXPECT_TRUE(s.choices.empty());
  EXPECT_TRUE(std::ranges::any_of(
      s.actions, [](const auto& action) { return action->kind == G::ActionKind::run; }));
  // A completed client action is not a completed run or an acknowledgement
  // the person has to send. Only the observed terminal state advances.
  auto action = Event("action_finished");
  action.project = "/copy";
  EXPECT_EQ(Advance(*host, action, "desktop", Lang(lang)).step, s.step);
  EXPECT_FALSE(Observe("r1", "running", true, lang).present);
  s = Observe("r1", "failed", false, lang);
  ASSERT_EQ(s.step, demo + "/failed");
  EXPECT_EQ(s.highlight, "logs");
  EXPECT_TRUE(std::ranges::any_of(
      s.actions, [](const auto& action) { return action->kind == G::ActionKind::run; }));
  Observe("r2", "running", true, lang);
  s = Observe("r2", "succeeded", false, lang);
  ASSERT_EQ(s.step, demo + "/result");
  // An unchanged rerun stays on the results step.
  Observe("same-settings", "running", true, lang);
  s = Observe("same-settings", "succeeded", false, lang);
  EXPECT_EQ(s.step, demo + "/result");
  s = choose_destination(s, "change");
  ASSERT_EQ(s.step, demo + "/change");
  EXPECT_TRUE(s.highlight.starts_with("param:"));
  EXPECT_TRUE(s.choices.empty());
  EXPECT_TRUE(std::ranges::any_of(
      s.actions, [](const auto& action) { return action->kind == G::ActionKind::run; }));
  Observe("r3", "running", true, lang);
  s = Observe("r3", "cancelled", false, lang);
  EXPECT_EQ(s.step, demo + "/failed");
  Observe("r4", "running", true, lang);
  s = Observe("r4", "succeeded", false, lang);
  ASSERT_EQ(s.step, demo + "/result");
  s = choose_destination(s, "farewell");
  EXPECT_TRUE(s.end_tour);
  EXPECT_EQ(s.tour, nullptr);
  EXPECT_TRUE(s.present);
  EXPECT_FALSE(Observe("r5", "succeeded", false, lang).present);
}
TEST_F(GuideFixture, LateRunDuplicateRunAndTwoWindowsDoNotAdvanceTwice) {
  auto window = ConnectHost(true);
  auto s = Start("report");
  Observe("late", "running", true);
  Observe("current", "running", true);
  const auto late = Observe("late", "failed", false);
  EXPECT_FALSE(late.present);
  EXPECT_EQ(late.step, s.step);
  s = Observe("current", "succeeded", false);
  ASSERT_EQ(s.step, "report/result");
  EXPECT_FALSE(Observe("current", "succeeded", false).present);
  EXPECT_FALSE(Observe("late", "failed", false).present);
  const auto old = s;
  const auto choice = s.choices.front();
  auto first =
      std::async(std::launch::async, [&] { return Choose(old, choice); });
  auto second = std::async(std::launch::async, [&] {
    return Choose(old, choice, "ja", window.get());
  });
  s = first.get();
  const auto stale = second.get();
  EXPECT_EQ(s.step, "report/change");
  EXPECT_EQ(stale.step, s.step);
  EXPECT_EQ(GuideGet(*window).step, s.step);
  // A new tour ignores the old project's delayed terminal observation.
  auto start = Event("start");
  start.demo = "report";
  start.project = "/other-copy";
  Advance(*host, start);
  EXPECT_FALSE(Observe("current", "succeeded", false).present);
}
TEST_F(GuideFixture, ProgressScopePersistsAndLiveStepResumesAfterRestart) {
  Advance(*host, Event("setup"));
  Advance(*host, Event("offered"));
  auto s = Start("report");
  Observe("before-resume", "running", true);
  s = Observe("before-resume", "succeeded", false);
  s = Choose(s, s.choices.front());
  ASSERT_EQ(s.step, "report/change");
  auto e = Event("resume");
  e.project = "/copy";
  e.connected = true;
  e.run = "before-resume";
  e.state = Tsugumi::Data::RunState::succeeded;
  EXPECT_EQ(Advance(*host, e).step, s.step);
  EXPECT_FALSE(GuideGet(*host, "web:one").setup_done);
  EXPECT_FALSE(GuideGet(*host, "web:two").tour);
  Advance(*host, Event("setup"), "web:one");
  EXPECT_FALSE(GuideGet(*host, "web:two").setup_done);
  host.reset();
  human.reset();
  external.reset();
  service.Stop();
  StartHost();
  s = GuideGet(*host);
  EXPECT_TRUE(s.setup_done);
  EXPECT_TRUE(s.demo_answered);
  ASSERT_NE(s.tour, nullptr);
  EXPECT_TRUE(s.step.empty());
  EXPECT_EQ(Advance(*host, e).step, "report/start");
  EXPECT_TRUE(GuideGet(*host, "web:one").setup_done);
  EXPECT_FALSE(GuideGet(*host, "web:two").setup_done);
}
TEST_F(GuideFixture, DemoCommandDistinguishesUnknownProjectsAndBundledCopies) {
  auto e = Event("message", "$demo");
  e.project = "/copy";
  e.title = "My analysis";
  auto s = Advance(*host, e);
  EXPECT_EQ(s.step, "otherProject");
  const auto index = Parse(ReadResource(demos / "en/index.json"));
  for (const auto& demo : Array(index, "/demos"))
    if (String(demo, "/id") == "report") e.title = String(demo, "/title");
  s = Advance(*host, e, "desktop", H::Language::En);
  ASSERT_EQ(s.step, "report/start");
  ASSERT_NE(s.tour, nullptr);
  EXPECT_EQ(s.tour->path, "/copy");
}
}  // namespace
}  // namespace tsugumi::test
