#include "host/guide.hh"

#include <algorithm>
#include <map>
#include <set>
#include <sstream>

#include "agent/wire.hh"
#include "host/demo_index.hh"
#include "host/state_file.hh"
#include "tsugumi/protocol/guide_script_generated.h"
#include "tsugumi/protocol/host_state_generated.h"
#include "tsugumi/util/crypto.hh"
#include "tsugumi/util/fs.hh"
#include "tsugumi/util/text.hh"

extern const unsigned char tsugumi_guide_script_ja[];
extern const unsigned long tsugumi_guide_script_ja_size;
extern const unsigned char tsugumi_guide_script_en[];
extern const unsigned long tsugumi_guide_script_en_size;

namespace tsugumi::host {
namespace {
namespace H = Tsugumi::Host;
namespace S = Tsugumi::HostState;
namespace G = Tsugumi::GuideScript;
auto Path(const std::string& s) -> std::string {
  if (s.empty()) return {};
  return std::filesystem::weakly_canonical(s).string();
}
struct Step {
  H::GuideStateT show;
  std::map<std::string, std::string> next;
  std::string finished;
  bool home = false;
};
struct Script {
  std::map<std::string, Step> steps;
  std::vector<std::pair<std::string, std::vector<std::string>>> tours;
  // The binary flatc compiled from guide-script{,.en}.json at build time.
  Script(const unsigned char* data, unsigned long size) {
    const std::string bytes(reinterpret_cast<const char*>(data), size);
    flatbuffers::Verifier verifier(
        reinterpret_cast<const uint8_t*>(bytes.data()), bytes.size());
    if (!G::VerifyScriptBuffer(verifier))
      throw std::logic_error("the embedded guide script does not verify");
    const auto script =
        std::unique_ptr<G::ScriptT>(G::GetScript(bytes.data())->UnPack());
    auto add = [&](const std::string& id, const G::StepT& r,
                   const std::string& demo, bool home) {
      auto resolve = [&](std::string target) {
        return target.empty() || demo.empty() || target.contains('/')
                   ? target
                   : demo + "/" + target;
      };
      Step s;
      s.home = home;
      s.show.step = id;
      if (r.show) {
        s.show.say = r.show->say;
        s.show.highlight = r.show->highlight;
        s.show.open = r.show->open;
        s.show.end_tour = r.show->end_tour;
        s.show.choices = r.show->choices;
        for (const auto& a : r.show->actions) {
          auto action = std::make_unique<H::GuideActionT>();
          action->kind = a->kind;
          action->label =
              a->label.empty() ? G::EnumNameActionKind(a->kind) : a->label;
          action->demo = a->demo;
          action->card = a->card;
          s.show.actions.push_back(std::move(action));
        }
      }
      s.show.text = r.text.empty() ? s.show.say : r.text;
      for (const auto& next : r.next)
        s.next[next->choice] = resolve(next->step);
      s.finished = resolve(r.finished);
      steps.emplace(id, std::move(s));
    };
    for (const auto& tour : script->tours) {
      std::vector<std::string> keywords;
      for (const auto& k : tour->keywords) keywords.push_back(text::lowercase(k));
      tours.emplace_back(tour->id, std::move(keywords));
      for (const auto& step : tour->home)
        add(tour->id + "/" + step->id, *step, tour->id, true);
      for (const auto& step : tour->steps)
        add(tour->id + "/" + step->id, *step, tour->id, false);
    }
    add("noConnection", *script->no_connection, "", false);
    add("otherProject", *script->other_project, "", false);
  }
  auto Start(const std::string& demo) const -> std::string {
    return steps.contains(demo + "/start") ? demo + "/start" : "otherProject";
  }
  auto Demo(const std::string& interest) const -> std::string {
    const auto text = text::lowercase(interest);
    for (const auto& [demo, keywords] : tours)
      for (const auto& k : keywords)
        if (text.contains(k)) return demo;
    return tours.front().first;
  }
};
struct Progress {
  bool setup = false, offered = false;
  std::unique_ptr<H::GuideTourT> tour;
  std::string step, shown = "noConnection", seen, active_run, project;
  bool active = false, fallback = false, fallback_here = false, in_chat = false;
  std::set<std::string> finished;
  uint64_t revision = 0, answer_revision = 0;
};
}  // namespace

struct Guide::State {
  std::filesystem::path directory, demos;
  Script ja{tsugumi_guide_script_ja, tsugumi_guide_script_ja_size};
  Script en{tsugumi_guide_script_en, tsugumi_guide_script_en_size};
  std::map<std::string, Progress> sessions;
  auto File(const std::string& session) const -> std::filesystem::path {
    return directory / "guides" / (crypto::sha256_hex(session) + ".bin");
  }
  auto Get(const std::string& session) -> Progress& {
    if (session.empty())
      throw std::runtime_error("A guide session is required");
    auto [it, added] = sessions.try_emplace(session);
    if (added) {
      const auto bytes = fs::read_file(File(session));
      auto stored = state_file::Unpack<S::GuideProgress>(bytes);
      it->second.setup = stored.setup;
      it->second.offered = stored.offered;
      it->second.tour = std::move(stored.tour);
    }
    return it->second;
  }
  auto Save(const std::string& session, const Progress& p) -> void {
    std::filesystem::create_directories(File(session).parent_path());
    fs::write_atomic(File(session), Persistent(p), 0600);
  }
  static auto Persistent(const Progress& p) -> std::string {
    S::GuideProgressT stored;
    stored.setup = p.setup;
    stored.offered = p.offered;
    if (p.tour) stored.tour = std::make_unique<H::GuideTourT>(*p.tour);
    return state_file::Pack<S::GuideProgress>(stored);
  }
  auto Show(const std::string& session, const Progress& p,
            const Script& script) const -> H::GuideStateT {
    auto out = script.steps.at(p.shown).show;
    out.step = p.step;
    if (p.fallback) {
      const auto current = script.steps.find(p.step);
      out.highlight = p.fallback_here && current != script.steps.end()
                          ? current->second.show.highlight
                          : "";
      out.choices = p.fallback_here && current != script.steps.end()
                        ? current->second.show.choices
                        : std::vector<std::string>{};
      if (p.in_chat && p.fallback_here && current != script.steps.end())
        std::erase_if(out.actions,
                      [](const auto& a) {
                        return a->kind == G::ActionKind::open_demo;
                      });
    }
    out.project = p.project;
    out.session_id = session;
    out.revision = p.revision;
    out.answer_revision = p.answer_revision;
    out.setup_done = p.setup;
    out.demo_answered = p.offered;
    if (p.tour) out.tour = std::make_unique<H::GuideTourT>(*p.tour);
    return out;
  }
  auto Advance(const std::string& session, H::Language language,
               const H::GuideInputT& e) -> H::GuideStateT {
    auto& p = Get(session);
    const auto before_persistent = Persistent(p);
    const bool english = language == H::Language::En;
    const auto& script = english ? en : ja;
    using Kind = H::GuideInputKind;
    using Note = H::GuideNote;
    using Run = Tsugumi::Data::RunState;
    if (e.kind == Kind::action_finished) return Show(session, p, script);
    bool present = false;
    Note note = Note::none;
    std::string asked;
    // What the client sees of the project: its latest run and that run's
    // state, or offline.
    const auto observed =
        e.connected
            ? e.run + ":" + Tsugumi::Data::EnumNameRunState(e.state)
            : std::string("offline");
    auto play = [&](const std::string& id) {
      if (!script.steps.contains(id)) return;
      p.step = p.shown = id;
      p.fallback = false;
      p.project = e.project;
      present = true;
      if (script.steps.at(id).show.end_tour) p.tour.reset();
    };
    auto baseline = [&] {
      p.seen = observed;
      p.active = e.active;
      p.active_run = e.active ? e.run : "";
    };
    auto begin = [&](const std::string& demo, bool started) {
      p.offered = true;
      p.tour = std::make_unique<H::GuideTourT>();
      p.tour->demo = demo;
      p.tour->title = e.title;
      p.tour->path = Path(e.project);
      p.tour->started = started;
      p.seen.clear();
      p.active_run.clear();
      p.active = false;
      p.finished.clear();
    };
    if (e.kind == Kind::connection) {
      if (e.connected) p.setup = true;
    } else if (e.kind == Kind::setup)
      p.setup = true;
    else if (e.kind == Kind::introduction) {
      p.setup = false;
      p.offered = false;
    } else if (e.kind == Kind::offered)
      p.offered = true;
    else if (e.kind == Kind::start)
      begin(e.demo, false);
    else if (e.kind == Kind::end) {
      p.tour.reset();
      p.seen.clear();
    } else if (e.kind == Kind::interest) {
      p.offered = true;
      play(script.Demo(e.text) + "/pick");
    } else if (e.kind == Kind::resume && p.tour) {
      baseline();
      note = Note::resume;
      if (e.scripted)
        play(p.step.starts_with(p.tour->demo + "/")
                 ? p.step
                 : script.Start(p.tour->demo));
    } else if (e.kind == Kind::message) {
      std::istringstream words(e.text);
      std::string word;
      bool demo_command = false;
      while (words >> word)
        if (word == "$demo") demo_command = true;
      if (!e.project.empty() && demo_command) {
        // Titles are presentation facts; which bundled demos have tours is core
        // policy.
        std::string demo;
        const auto index =
            demos / (english ? "en" : "ja") / "index.json";
        if (const auto catalog = demo_index::Read(index))
          for (const auto& entry : catalog->demos)
            if (entry->title == e.title &&
                script.Start(entry->id) != "otherProject") {
              demo = entry->id;
              break;
            }
        if (demo.empty())
          play("otherProject");
        else {
          begin(demo, true);
          baseline();
          play(script.Start(demo));
        }
      } else {
        const auto current = script.steps.find(p.step);
        const bool here =
            !e.project.empty()
                ? p.tour && p.tour->path == Path(e.project)
                : current != script.steps.end() && current->second.home;
        if (here && e.expected_step != p.step) {
          auto out = Show(session, p, script);
          out.present = true;
          return out;
        }
        if (here && current != script.steps.end() &&
            current->second.next.contains(e.text))
          play(current->second.next.at(e.text));
        else {
          p.shown = "noConnection";
          p.fallback = true;
          p.in_chat = !e.project.empty();
          p.fallback_here = here;
          p.project = e.project;
          present = true;
        }
      }
    } else if (e.kind == Kind::observe && p.tour &&
               p.tour->path == Path(e.project)) {
      if (!p.tour->started && e.connected) {
        p.tour->started = true;
        baseline();
        note = Note::start;
        if (e.scripted) play(script.Start(p.tour->demo));
      } else {
        const auto& now = observed;
        const auto before = p.seen;
        if (before.empty())
          baseline();
        else if (before != now) {
          if (!e.connected) {
            if (p.active) note = Note::disconnected;
            p.seen = now;
          } else if (before == "offline") {
            if (p.active) note = Note::reconnected;
            baseline();
          } else if (e.active) {
            if (!p.finished.contains(e.run)) {
              if (!p.active_run.empty() && p.active_run != e.run)
                p.finished.insert(p.active_run);
              baseline();
            }
          } else if (!p.active_run.empty() && p.active_run != e.run)
            p.finished.insert(e.run);
          else if (e.state != Run::unspecified &&
                   !p.finished.contains(e.run) &&
                   (p.active_run.empty() || p.active_run == e.run) &&
                   (p.active || !before.starts_with(e.run + ":"))) {
            p.finished.insert(e.run);
            baseline();
            note = Note::run;
            const auto current = script.steps.find(p.step);
            if (e.scripted && current != script.steps.end() &&
                !current->second.finished.empty())
              play(e.state == Run::succeeded ? current->second.finished
                                          : p.tour->demo + "/failed");
          }
        }
      }
    } else if (e.kind != Kind::observe && e.kind != Kind::resume) {
      throw std::runtime_error("Unknown guide event: " +
                               std::string(H::EnumNameGuideInputKind(e.kind)));
    }
    ++p.revision;
    if (present && e.scripted) p.answer_revision = p.revision;
    if (Persistent(p) != before_persistent) Save(session, p);
    auto out = Show(session, p, script);
    out.present = present && e.scripted;
    out.note = note;
    // Display strings match the clients' run labels in both languages.
    if (note == Note::start)
      asked = english ? "Starting the tour of the demo “" + e.title + "”"
                      : "デモ「" + e.title + "」の案内を始めます";
    if (note == Note::resume)
      asked = english ? "Continuing the demo tour" : "デモの案内を続けます";
    if (note == Note::disconnected)
      asked = english ? "Lost the connection to the environment"
                      : "実行環境との接続が切れました";
    if (note == Note::reconnected)
      asked = english ? "Reconnected to the environment"
                      : "実行環境に再接続しました";
    if (note == Note::run) {
      const std::map<Run, std::pair<std::string, std::string>> labels{
          {Run::succeeded, {"成功", "Succeeded"}},
          {Run::failed, {"失敗", "Failed"}},
          {Run::cancelled, {"停止済み", "Stopped"}}};
      const auto label =
          labels.contains(e.state)
              ? (english ? labels.at(e.state).second : labels.at(e.state).first)
              : std::string(Tsugumi::Data::EnumNameRunState(e.state));
      asked = english ? "The run ended (" + label + ")"
                      : "実行が終わりました（" + label + "）";
    }
    out.asked = asked;
    return out;
  }
};
Guide::Guide(std::filesystem::path directory, std::filesystem::path demos)
    : state_(std::make_unique<State>()) {
  state_->directory = std::move(directory);
  state_->demos = std::move(demos);
}
Guide::~Guide() = default;
auto Guide::Handles(H::RequestPayload type) -> bool {
  return type == H::RequestPayload::GuideGetRequest ||
         type == H::RequestPayload::GuideAdvanceRequest;
}
auto Guide::Handle(const H::Request& request, uint64_t id) -> std::string {
  if (const auto* r = request.value_as_GuideGetRequest()) {
    const auto session = flatbuffers::GetString(r->session_id());
    return agent::wire::HostReply(
        id,
        state_->Show(session, state_->Get(session),
                     r->language() == H::Language::En ? state_->en : state_->ja));
  }
  const auto* r = request.value_as_GuideAdvanceRequest();
  const auto event = std::unique_ptr<H::GuideInputT>(r->event()->UnPack());
  return agent::wire::HostReply(
      id, state_->Advance(flatbuffers::GetString(r->session_id()), r->language(), *event));
}
}  // namespace tsugumi::host
