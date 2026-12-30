#include "host/service.hh"

#include "host/enum_names.hh"

#include <flatbuffers/flatbuffers.h>

#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <mutex>
#include <set>
#include <stop_token>
#include <thread>
#include <vector>

#include "agent/dispatch.hh"
#include "agent/scrub.hh"
#include "agent/tools.hh"
#include "agent/wire.hh"
#include "host/agent_exclude.hh"
#include "host/decisions.hh"
#include "host/binary_caches.hh"
#include "host/debug_trace.hh"
#include "host/demo_references.hh"
#include "host/document_edits.hh"
#include "host/environment.hh"
#include "host/events.hh"
#include "host/execution_broker.hh"
#include "host/failure.hh"
#include "host/format.hh"
#include "host/guide.hh"
#include "host/identifiers.hh"
#include "host/layout_service.hh"
#include "host/permission_kinds.hh"
#include "host/projects.hh"
#include "host/registry.hh"
#include "host/project_session.hh"
#include "host/settings.hh"
#include "host/skills_service.hh"
#include "host/state_gate.hh"
#include "host/store.hh"
#include "host/templates.hh"
#include "host/versions.hh"
#include "host/view_relay.hh"
#include "host/web_pages.hh"
#include "host/wire_helpers.hh"
#include "tsugumi/rpc/lanes.hh"
#include "tsugumi/util/crypto.hh"
#include "tsugumi/util/log.hh"

namespace tsugumi::host {
namespace A = Tsugumi::Agent;
namespace H = Tsugumi::Host;
namespace S = Tsugumi::Service;
namespace R = Tsugumi::RPC;
namespace json = ::tsugumi::json;
namespace wire = agent::wire;
using agent::Cancelled;
using agent::Tools;
namespace {

using host::Failure;
auto Failed(uint64_t id, FailureCode code, std::string_view message,
            std::string_view request = {}) -> std::string {
  S::FailureT failure;
  failure.code = code;
  failure.message = message;
  failure.request_id = request;
  return wire::AgentReply(id, std::move(failure));
}
auto HostFailed(uint64_t id, FailureCode code, std::string_view message,
                std::string_view request = {}) -> std::string {
  S::FailureT failure;
  failure.code = code;
  failure.message = message;
  failure.request_id = request;
  return wire::HostReply(id, std::move(failure));
}

}  // namespace

struct Service::State {
  using Project = host::ProjectRegistry::Project;
  explicit State(HostOptions o)
      : options(std::move(o)),
        host_store(options.state_dir, HostStore::Open::DeferSchemaCheck),
        db(host_store.db),
        registry(state_gate, db),
        host_projects(options.state_dir, options.demos_dir, &db),
        demo_references(options.demos_dir),
        host_templates((options.vm.support.empty()
                            ? options.state_dir.parent_path()
                            : options.vm.support) /
                       "templates"),
        guide(options.state_dir, options.demos_dir),
        requests(4),
        trace_requests(1),
        tool_requests(4),
        wait_requests(4),
        terminal_requests(1),
        terminal_closes(1),
        environment_stops(2),
        view_requests(4),
        view_updates(1) {
    events = std::make_unique<host::HostEvents>(
        state_gate, terminal_closes, [this](uint64_t session) {
          H::HostTerminalRequestT close;
          close.action = H::TerminalAction::Close;
          close.session = session;
          environments->Terminal(close);
        });
    OpenStores();
  }

  auto OpenStores(const S::SavedStateRequestT& confirmed = {}) -> void {
    const std::vector<std::string> keep;
    try {
      host_store.Initialize(
          confirmed.database == "host.sqlite" ? confirmed.discard : keep);
      if (!options.broker_socket.empty())
        ExecutionBroker::InitializeStore(
            options.state_dir, confirmed.database == "execution.sqlite"
                                   ? confirmed.discard
                                   : keep);
    } catch (const sql::StaleSchema& error) {
      stale = error;
      return;
    }
    stale.reset();
    try {
      StartServices();
    } catch (...) {
      startup_failed = true;
      throw;
    }
  }

  auto StartServices() -> void {
    host_settings = std::make_unique<host::Settings>(
        options.state_dir, state_gate, db, nullptr,
        [this](std::string event) {
          requests.submit([this, event = std::move(event)]() {
            std::lock_guard lock(mutex);
            events->Publish(event);
          });
        });
    decisions = std::make_unique<host::Decisions>(
        state_gate, db, registry, stopping,
        host::Decisions::Dependencies{
            .event = [this](const auto& id, A::EventT event) {
              Event(id, std::move(event));
            }});
    tools = std::make_unique<Tools>(
        state_gate, db, *host_settings, demo_references, shutdown, *decisions,
        Tools::Dependencies{
            .host_templates = host_templates,
            .view_windows =
                [this](const auto& project) { return views.List(project); },
            .view_action =
                [this](const auto& request, auto stop) {
                  return ExecuteViewAction(request, stop);
                }});
    dispatch = std::make_unique<agent::ToolDispatch>(
        *tools, [this](auto text) { return Scrub(std::move(text)); },
        [this](const auto& id, A::EventT event) { Event(id, std::move(event)); });
    skills_service = std::make_unique<host::SkillsService>(db);
    if (!options.broker_socket.empty())
      execution_broker = std::make_unique<host::ExecutionBroker>(
          options.state_dir, options.broker_socket,
          [this](const std::string& project,
                 const std::vector<std::string>& names) {
            return host_settings->CardSecretValues(project, names);
          },
          [this](const std::string& project,
                 const std::vector<std::string>& card,
                 const std::string& worker, const std::string& key) {
            std::vector<std::string> segments;
            for (const auto& segment : card)
              segments.push_back(json::Quote(segment));
            const json::Members args{
                {"card", json::Encode(json::Members{
                             {"segments", json::Encode(segments)}})},
                {"worker", json::Quote(worker)},
                {"key", json::Quote(key)}};
            auto measured =
                ProjectSession(registry, project, shutdown.get_token())
                    .Query<R::WorkerProbeMeasurement>("worker_probe_measure",
                                                      args);
            return std::move(*measured->result);
          },
          [this] {
            const auto support = options.vm.support.empty()
                                     ? options.state_dir.parent_path()
                                     : options.vm.support;
            Tsugumi::RemoteWorker::CacheSettingsT out;
            out.push =
                std::make_unique<Tsugumi::RemoteWorker::CachePushSettingsT>(
                    host_settings->CachePushSettings());
            auto builtin =
                std::make_unique<Tsugumi::RemoteWorker::CachePullSettingsT>();
            builtin->endpoint = "https://tsugumi.cachix.org";
            builtin->public_key =
                "tsugumi.cachix.org-1:am26Q4VFWYLyJ+t+"
                "O5j03MmMVmZ2Ifw6cbNUoLhlrhI=";
            out.pull.push_back(std::move(builtin));
            for (auto& pull : host::LoadBinaryCachePulls(support)) {
              auto entry =
                  std::make_unique<Tsugumi::RemoteWorker::CachePullSettingsT>();
              entry->endpoint = std::move(pull.endpoint);
              entry->public_key = std::move(pull.public_key);
              entry->host = std::move(pull.host);
              entry->user = std::move(pull.user);
              entry->secret = std::move(pull.secret);
              out.pull.push_back(std::move(entry));
            }
            return out;
          },
          options.cache_executable);
    if (!options.vm.binary.empty()) {
      options.vm.broker_socket = execution_broker->socket_path();
      options.vm.resources = [this] { return host_settings->VMResources(); };
      options.vm.progress = [this](const Tsugumi::VMHost::ProgressT& value) {
        H::EnvironmentProgressT progress;
        progress.project = "";
        progress.key = value.key;
        progress.stage = value.stage;
        progress.fraction = value.fraction;
        progress.preparing = value.preparing;
        std::lock_guard lock(mutex);
        events->Publish(wire::HostEvent(std::move(progress)));
      };
      options.vm.runtime = [this](const H::HostRuntimeT& value) {
        std::lock_guard lock(mutex);
        events->Publish(wire::HostEvent(value));
      };
      options.vm.terminal = [this](const H::HostTerminalDataT& value) {
        std::lock_guard lock(mutex);
        events->Publish(wire::HostEvent(value));
      };
      options.environment.process = host::VMEnvironmentProcess(options.vm);
    }
    if (!options.environment.process)
      options.environment.process = host::NativeEnvironmentProcess(
          [this](const H::HostTerminalDataT& value) {
            std::lock_guard lock(mutex);
            events->Publish(wire::HostEvent(value));
          });
    options.environment.host_paths = [this](const std::string& project) {
      return host_settings->HostPaths(project);
    };
    options.environment.host_devices = [this](const std::string& project) {
      return host_settings->HostDevices(project);
    };
    options.environment.reserve_project_identity =
        [this](const std::filesystem::path& root) {
          std::lock_guard lock(mutex);
          const auto file = root / ".tsugumi/project-id";
          if (const auto id = fs::read_file(file);
              id && crypto::is_short_id(*id)) {
            db.prepare("INSERT OR IGNORE INTO identifiers VALUES('project',?)")
                .bind(1, *id)
                .run();
            return registry.ReserveLocation(*id, root);
          }
          std::string id;
          for (;;) {
            id = host::AllocateId(db, "project");
            auto known = db.prepare("SELECT 1 FROM projects WHERE id=?");
            known.bind(1, id);
            if (!known.step()) break;
          }
          auto release = registry.ReserveLocation(id, root);
          try {
            fs::write_atomic(file, id, 0600);
          } catch (...) {
            release();
            throw;
          }
          return release;
        };
    // A page that shows the project, or an Agent client that showed it last.
    options.environment.holder = [this](const std::string& project) {
      return Holder(project);
    };
    if (execution_broker)
      environments = std::make_unique<host::Environments>(
          options.environment,
          host::EnvironmentAuthorization{
              [this](const std::string& key, const std::filesystem::path& path,
                     const std::filesystem::path& control) {
                return execution_broker->Authorize(
                    key, path, control,
                    options.environment.process &&
                        options.environment.process->Guest());
              },
              [this](const std::string& key) {
                execution_broker->Revoke(key);
              }},
          [this](const H::EnvironmentStateT& state) {
            EnvironmentChanged(state);
          },
          [this](const H::EnvironmentProgressT& progress) {
            std::lock_guard lock(mutex);
            events->Publish(wire::HostEvent(progress));
          });
    // Resume observing resident native daemons even before a UI reconnects.
    // This restores process capabilities, never cached run data.
    if (environments) {
      std::vector<std::pair<std::string, std::string>> resident;
      {
        std::lock_guard lock(mutex);
        auto q = db.prepare(
            "SELECT e.key,p.path FROM environment_projects e JOIN "
            "project_paths p ON p.id=e.project");
        while (q.step()) resident.emplace_back(q.text(0), q.text(1));
      }
      for (const auto& [key, path] : resident) {
        try {
          H::EnvironmentRequestT request;
          request.project = path;
          environments->Handle(request);
        } catch (const std::exception&) {
          execution_broker->Revoke(key);
          H::EnvironmentStateT stopped;
          stopped.key = key;
          stopped.project = path;
          EnvironmentChanged(stopped);
        }
      }
    }
  }

  HostOptions options;
  host::StateGate state_gate;
  host::HostStore host_store;
  std::optional<sql::StaleSchema> stale;
  bool startup_failed = false;
  sql::Db& db;
  std::stop_source shutdown;
  host::ProjectRegistry registry;
  host::Projects host_projects;
  host::DemoReferences demo_references;
  const std::filesystem::path host_templates;
  host::Guide guide;
  std::unique_ptr<host::Settings> host_settings;
  std::unique_ptr<Tools> tools;
  std::unique_ptr<agent::ToolDispatch> dispatch;
  std::unique_ptr<host::Decisions> decisions;
  std::unique_ptr<host::SkillsService> skills_service;
  std::unique_ptr<host::HostEvents> events;
  std::unique_ptr<host::WebPages> web;
  // The project each Agent client connection showed last (ShowRequest),
  // until it closes it (CloseRequest) or disconnects.
  std::mutex holds_mutex;
  std::map<ConnId, std::string> agent_holds;
  std::unique_ptr<host::ExecutionBroker> execution_broker;
  std::unique_ptr<host::Environments> environments;
  TransportServer* server = nullptr;
  std::recursive_mutex& mutex = state_gate.mutex;
  bool stopping = false;
  Lane requests;
  Lane trace_requests;
  DebugTrace debug_trace{trace_requests};
  Lane tool_requests;
  Lane wait_requests;
  std::map<ConnId, std::stop_source> connection_stops;
  std::map<std::pair<ConnId, uint64_t>, std::shared_ptr<std::stop_source>>
      tool_stops;
  Lane terminal_requests;
  // A close must wake an input blocked by terminal backpressure.
  Lane terminal_closes;
  Lane environment_stops;
  ViewRelay views;
  Lane view_requests;
  Lane view_updates;
  std::map<ConnId, std::stop_source> host_connection_stops;
  // The Mac app's Quit releases the host instead of stopping it: clients that
  // still use it keep their projects, environments and runs. The released
  // connections' pages do not count; the watcher ends hostd once nobody else
  // uses it. Declared last: the watcher uses the members above.
  std::mutex release_mutex;
  std::condition_variable_any release_changed;
  std::set<ConnId> released;
  bool stop_when_unused = false;
  std::jthread release_watch;

  // Another client or work in flight. Connections alone are not a use; an
  // Agent connection's held project (ShowRequest) and a page are.
  auto InUse() -> bool {
    host::Environments* active;
    {
      std::lock_guard lock(mutex);
      active = environments.get();
      if (!requests.idle() ||
          !tool_requests.idle() || !wait_requests.idle() ||
          !terminal_requests.idle())
        return true;
    }
    {
      std::lock_guard guard(holds_mutex);
      if (!agent_holds.empty()) return true;
    }
    std::set<ConnId> except;
    {
      std::lock_guard guard(release_mutex);
      except = released;
    }
    if (web && web->OpenExcept(except)) return true;
    return active && active->Busy();
  }
  auto WatchRelease(std::stop_token stop) -> void {
    std::unique_lock lock(release_mutex);
    while (!stop.stop_requested()) {
      if (!release_changed.wait(lock, stop, [&] { return stop_when_unused; }))
        return;
      // Let the releasing app finish its requests and disconnect first.
      if (release_changed.wait_for(lock, stop, options.release_poll,
                                   [&] { return !stop_when_unused; }) ||
          stop.stop_requested())
        continue;
      lock.unlock();
      bool exit = false;
      options.check_release([&] {
        const bool used = InUse();
        {
          std::lock_guard guard(release_mutex);
          if (used || !stop_when_unused) return;
          stop_when_unused = false;
        }
        exit = true;
        log::info("No client uses the host after the app released it; stopping");
        if (options.request_exit) options.request_exit();
      });
      if (exit) return;
      lock.lock();
    }
  }
  auto Release(ConnId connection) -> void {
    {
      std::lock_guard lock(mutex);
      if (stopping)
        throw Failure(FailureCode::unavailable, "Host service is stopping");
      std::lock_guard guard(release_mutex);
      released.insert(connection);
      stop_when_unused = true;
      if (!release_watch.joinable())
        release_watch =
            std::jthread([this](std::stop_token stop) { WatchRelease(stop); });
    }
    release_changed.notify_all();
  }

  auto ExecuteViewAction(const H::ViewActionRequestT& request,
                         std::stop_token stop) -> H::ViewActionResultT {
    std::stop_source delivery;
    std::stop_callback cancelled(stop, [&] { delivery.request_stop(); });
    std::stop_callback closing(shutdown.get_token(),
                               [&] { delivery.request_stop(); });
    return views.Execute(
        request,
        [this](ConnId owner, H::ViewActionDispatchT event) {
          events->host_server->reply(owner, wire::HostEvent(std::move(event)));
        },
        delivery.get_token());
  }

  auto TraceTargets() -> DebugTrace::Targets {
    DebugTrace::Targets targets;
    auto query = db.prepare(
        "SELECT p.id,p.endpoint,p.token,e.key FROM projects p "
        "LEFT JOIN environment_projects e ON e.project=p.id");
    while (query.step()) {
      auto endpoint = query.text(1);
      std::string capability;
      if (!endpoint.starts_with("unix:")) {
        // Only the managed guest route may carry a capture snapshot over
        // WebSocket. Its broker capability is absent from the project RPC
        // credentials given to browser clients.
        const auto key = query.text(3);
        if (options.vm.binary.empty() || key.empty()) continue;
        capability = fs::read_file(options.environment.directory / key /
                                   "execution-broker-capability")
                         .value_or("");
        if (capability.empty()) continue;
      }
      targets.emplace(query.text(0),
                      DebugTrace::Target{std::move(endpoint), query.text(2),
                                         std::move(capability)});
    }
    return targets;
  }

  auto TraceProjectsChanged() -> void {
    if (!trace::LaunchEnabled()) return;
    trace_requests.submit([this] {
      DebugTrace::Targets targets;
      {
        std::lock_guard lock(mutex);
        if (stopping) return;
        targets = TraceTargets();
      }
      debug_trace.Reconcile(std::move(targets));
      debug_trace.CatalogChanged();
    });
  }

  auto EnvironmentChanged(const H::EnvironmentStateT& state) -> void {
    std::lock_guard lock(mutex);
    if (state.phase == H::EnvironmentPhase::Ready) {
      registry.RegisterReady(state);
    } else if (state.phase == H::EnvironmentPhase::Stopped ||
               state.phase == H::EnvironmentPhase::Failed) {
      registry.UnregisterEnvironment(state.key);
    }
    TraceProjectsChanged();
    events->Publish(wire::HostEvent(state));
    if (state.phase == H::EnvironmentPhase::Stopped ||
        state.phase == H::EnvironmentPhase::Failed) {
      H::EnvironmentStoppedT stopped;
      stopped.state = std::make_unique<H::EnvironmentStateT>(state);
      events->Publish(wire::HostEvent(std::move(stopped)));
    }
  }
  auto Scrub(std::string raw) -> std::string {
    std::lock_guard guard(mutex);
    if (!host_settings) return raw;
    return agent::ScrubSecrets(std::move(raw), host_settings->RedactionStrings());
  }
  // Decisions and visible MCP activity share the existing UI event cursor.
  auto Event(const std::string& id, A::EventT event) -> void {
    std::lock_guard lock(mutex);
    H::ConversationChangedT notification;
    notification.conversation_id = id;
    if (event.kind == A::EventKind::decisionAnswered)
      notification.answered_decision = event.id;
    dispatch->Record(id, std::move(event));
    events->Publish(wire::HostEvent(std::move(notification)));
  }

  static auto SameFolder(const std::string& a, const std::string& b) -> bool {
    std::error_code error;
    return std::filesystem::weakly_canonical(a, error) ==
           std::filesystem::weakly_canonical(b, error);
  }
  auto Holder(const std::string& project) -> Tsugumi::Service::Holder {
    if (web && web->Shows(project)) return Tsugumi::Service::Holder::page;
    std::lock_guard guard(holds_mutex);
    for (const auto& [_, held] : agent_holds)
      if (SameFolder(held, project)) return Tsugumi::Service::Holder::session;
    return Tsugumi::Service::Holder::none;
  }
  auto Close(const RequestIn& request, const A::CloseRequest& p,
             std::unique_lock<std::recursive_mutex>& lock) -> std::string {
    const auto path = p.path()->str();
    {
      std::lock_guard guard(holds_mutex);
      const auto held = agent_holds.find(request.conn);
      if (held != agent_holds.end() && SameFolder(held->second, path))
        agent_holds.erase(held);
    }
    lock.unlock();
    A::ClosedT result;
    result.held_by = Holder(path);
    if (result.held_by == Tsugumi::Service::Holder::none && environments) {
      result.stopped = environments->StopUnused(path);
      if (!result.stopped) result.held_by = Tsugumi::Service::Holder::busy;
    }
    return wire::AgentReply(request.request_id, std::move(result));
  }
  auto Show(const RequestIn& request, const A::ShowRequest& p, bool human,
            std::unique_lock<std::recursive_mutex>& lock) -> std::string {
    A::ShownT result;
    const auto card = p.card() ? p.card()->str() : "";
    if (p.path() && p.path()->size()) {
      const std::filesystem::path folder = p.path()->str();
      if (!folder.is_absolute())
        throw Failure(FailureCode::invalid_request,
                      "The project folder must be absolute");
      try {
        result.path = host_projects.Remember(folder.string()).path;
      } catch (const host::ProjectFailure& e) {
        if (e.code != FailureCode::invalid_project || !p.create()) throw;
        auto location = host_projects.Create(folder.parent_path().string(),
                                             folder.filename().string());
        result.path = host_projects.Remember(location.path).path;
      }
    } else if (!card.empty()) {
      throw Failure(FailureCode::invalid_request,
                    "A Card is shown in a project");
    }
    lock.unlock();
    const auto url = web->Url();
    if (!result.path.empty() && !human) {
      // Held before the start, so that it does not give its own slot away.
      std::lock_guard guard(holds_mutex);
      agent_holds[request.conn] = result.path;
    }
    if (!result.path.empty()) {
      if (!environments)
        throw Failure(FailureCode::unavailable,
                      "Environment service is not running");
      // The page's origin may connect to the project core.
      H::EnvironmentRequestT start;
      start.project = result.path;
      start.action = H::EnvironmentAction::Start;
      if (!url.empty()) {
        const auto origin = url.substr(0, url.size() - 1);
        start.origins = {origin, "http://localhost" + origin.substr(origin.rfind(':'))};
      }
      const auto state = environments->Handle(start);
      if (state.startup_error &&
          state.startup_error->kind ==
              Tsugumi::State::StartupErrorKind::stale_project_state) {
        result.stale_project_state = true;
        if (!human)
          throw Failure(FailureCode::stale_project_state,
                        state.startup_error->message +
                            ". Ask the person to move the old state aside and "
                            "open this project.");
      } else if (state.phase != H::EnvironmentPhase::Ready ||
                 state.project_id.empty())
        throw Failure(FailureCode::unavailable,
                      state.message.empty() ? "Project core is not ready"
                                            : state.message);
      result.project_id = state.project_id;
    }
    if (!p.hold_only()) {
      const auto shown = web->Show(result.path, card, p.browser());
      result.shown = shown.shown;
      result.opened = shown.opened;
    }
    // The page key answers approvals: only the user gets a URL carrying it.
    result.url = human ? web->PageUrl(result.path) : url;
    return wire::AgentReply(request.request_id, std::move(result));
  }
  struct RecoveryFailure : Failure {
    using Failure::Failure;
  };

  auto SavedState(const S::SavedStateRequest& request, bool human)
      -> S::SavedStateT {
    if ((request.discard() && request.discard()->size()) ||
        (request.database() && request.database()->size())) {
      if (!human)
        throw RecoveryFailure(FailureCode::permission_denied,
                              "Only the user may discard saved state");
      std::unique_ptr<S::SavedStateRequestT> confirmed(request.UnPack());
      if (!stale || confirmed->database != stale->database ||
          confirmed->discard != stale->tables)
        throw RecoveryFailure(
            FailureCode::conflict,
            "Check the saved state again before discarding it");
      OpenStores(*confirmed);
    }
    S::SavedStateT result;
    if (stale) {
      result.database = stale->database;
      result.tables = stale->tables;
    }
    if (startup_failed) CheckStores();
    return result;
  }

  auto CheckStores() const -> void {
    if (stale) throw *stale;
    if (startup_failed)
      throw Failure(
          FailureCode::unavailable,
          "Host startup failed after resetting saved state. Restart the host.");
  }

  auto Handle(const RequestIn& request, bool human) -> std::string {
    const auto* r = A::GetMessage(request.frame->data())->payload_as_Request();
    std::unique_lock lock(mutex);
    if (stopping)
      throw Failure(FailureCode::unavailable, "Host service is stopping");
    if (const auto* recovery = r->value_as_SavedStateRequest())
      return wire::AgentReply(request.request_id, SavedState(*recovery, human));
    const auto* show = r->value_as_ShowRequest();
    if (!(show && (!show->path() || !show->path()->size()))) CheckStores();
    switch (r->value_type()) {
      case A::RequestPayload::HandoffRequest:
      case A::RequestPayload::HandoffReadRequest:
      case A::RequestPayload::EventsRequest:
      case A::RequestPayload::CallIdRequest:
      case A::RequestPayload::ToolCatalogRequest:
      case A::RequestPayload::ToolCallRequest:
        return dispatch->Handle(request, human, lock);
      case A::RequestPayload::ShowRequest:
        return Show(request, *r->value_as_ShowRequest(), human, lock);
      case A::RequestPayload::CloseRequest:
        return Close(request, *r->value_as_CloseRequest(), lock);
      case A::RequestPayload::DecisionResolveRequest:
      case A::RequestPayload::DecisionListRequest:
        if (const auto* list = r->value_as_DecisionListRequest(); !human && list &&
            (!list->conversation_id() || !list->conversation_id()->string_view().starts_with("external-")))
          throw Failure(FailureCode::permission_denied, "Expected an external session");
        return decisions->Handle(request, human);
      default:
        throw Failure(FailureCode::invalid_request,
                      "Unsupported Agent request");
    }
  }
  auto HandleHost(const RequestIn& request) -> std::string {
    const bool human = true;
    const auto* r = H::GetMessage(request.frame->data())->payload_as_Request();
    std::unique_lock lock(mutex);
    if (stopping)
      throw Failure(FailureCode::unavailable, "Host service is stopping");
    if (const auto* recovery = r->value_as_SavedStateRequest())
      return wire::HostReply(request.request_id, SavedState(*recovery, human));
    if (host::WebPages::Handles(r->value_type())) {
      lock.unlock();
      return web->Handle(request, *r);
    }
    if (r->value_as_HostReleaseRequest()) {
      lock.unlock();
      Release(request.conn);
      return wire::HostReply(request.request_id, S::AcknowledgementT{});
    }
    if (r->value_as_HostActivityRequest()) {
      H::HostActivityT activity;
      activity.busy = requests.pending() > 1 || !tool_requests.idle() ||
                      !wait_requests.idle() || !terminal_requests.idle();
      auto* active = environments.get();
      lock.unlock();
      if (!activity.busy && active) activity.busy = active->Busy();
      return wire::HostReply(request.request_id, activity);
    }
    CheckStores();
    auto present = [&](const auto* report) {
      if (!events->host_connections.contains(request.conn))
        throw Failure(FailureCode::disconnected,
                      "View presentation connection closed");
      if (!report->closed()) registry.Root(report->project_id()->str());
      views.Report(request.conn, *report);
      return wire::HostReply(request.request_id, S::AcknowledgementT{});
    };
    if (const auto* report = r->value_as_ViewPresentationRequest())
      return present(report);
    if (const auto* report = r->value_as_CanvasPresentationRequest())
      return present(report);
    if (const auto* complete = r->value_as_ViewActionCompleteRequest()) {
      views.Complete(request.conn, *complete);
      return wire::HostReply(request.request_id, S::AcknowledgementT{});
    }
    if (const auto* windows = r->value_as_ViewWindowsRequest()) {
      registry.Root(windows->project_id()->str());
      lock.unlock();
      return wire::HostReply(request.request_id,
                             views.List(windows->project_id()->str()));
    }
    if (const auto* action = r->value_as_ViewActionRequest()) {
      registry.Root(action->project_id()->str());
      const auto input = std::unique_ptr<H::ViewActionRequestT>(action->UnPack());
      lock.unlock();
      return wire::HostReply(
          request.request_id,
          ExecuteViewAction(*input, request.connection_stop));
    }
    if (const auto* debug = r->value_as_HostTraceRequest()) {
      if (!trace::LaunchEnabled())
        throw Failure(FailureCode::permission_denied,
                      "Host was started without RPC tracing");
      if (request.websocket)
        throw Failure(FailureCode::permission_denied,
                      "RPC capture requires local host access");
      lock.unlock();
      auto result = debug_trace.Handle(request.conn, *debug, [this] {
        std::lock_guard lock(mutex);
        return TraceTargets();
      });
      return wire::HostReply(request.request_id, std::move(result));
    }
    if (const auto* format = r->value_as_FileFormatRequest()) {
      auto input = std::unique_ptr<H::FileFormatRequestT>(format->UnPack());
      lock.unlock();
      return wire::HostReply(request.request_id, host::Format(*input));
    }
    if (const auto* input = r->value_as_InputTypesRequest()) {
      const auto project = input->project()->str();
      std::vector<std::string> segments;
      for (const auto* part : *input->card()->segments())
        segments.push_back(json::Quote(part->str()));
      json::Members args{{"card", json::Encode(json::Members{
                                      {"segments", json::Encode(segments)}})}};
      if (input->output_port())
        args["output_port"] = json::Quote(input->output_port()->str());
      if (input->at_rev())
        args["at_rev"] = json::Quote(std::to_string(*input->at_rev()));
      lock.unlock();
      return wire::HostReply(
          request.request_id,
          ProjectSession(registry, project, shutdown.get_token())
              .InputTypes(args));
    }
    if (r->value_as_HostVersionGraphRequest())
      return HandleVersions(registry, request, human, lock);
    if (const auto* attach = r->value_as_AttachFoldersRequest()) {
      Human(human);
      auto input = std::unique_ptr<H::AttachFoldersRequestT>(attach->UnPack());
      lock.unlock();
      if (!environments)
        throw Failure(FailureCode::unavailable,
                      "Environment service is not running");
      H::AttachedFoldersT result;
      auto state = environments->Attach(
          *input, [&](const auto& ready, const auto& folders) {
            std::lock_guard registration_lock(mutex);
            sql::Transaction transaction(db);
            for (const auto& folder : folders) {
              auto item = std::make_unique<H::FolderAttachmentT>();
              item->folder = folder;
              item->resource = "folder:" + ready.project_id + ":" +
                               crypto::sha256_hex(folder);
              // Attaching a folder is the person giving the Agent read
              // access to it.
              registry.AttachFolder(
                  ready.project_id, item->resource, folder,
                  std::filesystem::path(folder).filename().string());
              result.folders.push_back(std::move(item));
            }
            transaction.commit();
          });
      result.state = std::make_unique<H::EnvironmentStateT>(std::move(state));
      return wire::HostReply(request.request_id, result);
    }
    if (r->value_as_EnvironmentListRequest()) {
      if (!environments)
        throw Failure(FailureCode::unavailable,
                      "Environment service is not running");
      lock.unlock();
      return wire::HostReply(request.request_id, environments->List());
    }
    if (const auto* environment = r->value_as_EnvironmentRequest()) {
      if (environment->action() == H::EnvironmentAction::RemoveFolders &&
          environment->folders()) {
        // A removed folder is no longer offered to the Agent, even before
        // the environment drops the share.
        for (const auto* folder : *environment->folders()) {
          auto forget = db.prepare(
              "DELETE FROM folders WHERE path=?2 AND project IN (SELECT id "
              "FROM project_paths WHERE path=?1) RETURNING project");
          forget
              .bind(1, std::filesystem::canonical(environment->project()->str())
                           .string())
              .bind(2, folder->str());
          while (forget.step()) dispatch->StopProjectCalls(forget.text(0));
        }
      }
      auto input =
          std::unique_ptr<H::EnvironmentRequestT>(environment->UnPack());
      lock.unlock();
      if (!environments)
        throw Failure(FailureCode::unavailable,
                      "Environment service is not running");
      return wire::HostReply(request.request_id, environments->Handle(*input));
    }
    if (r->value_as_HostRuntimeRequest()) {
      lock.unlock();
      if (!environments)
        throw Failure(FailureCode::unavailable,
                      "Environment service is not running");
      auto input = std::unique_ptr<H::HostRuntimeRequestT>(
          r->value_as_HostRuntimeRequest()->UnPack());
      auto result = environments->Runtime(*input);
      if (!options.vm.binary.empty()) {
        result.vm_default_resources =
            std::make_unique<H::VMResourcesT>(host::VMDefaultResources());
        result.vm_limits =
            std::make_unique<H::VMResourcesT>(host::VMResourceLimits());
      }
      return wire::HostReply(request.request_id, std::move(result));
    }
    if (const auto* terminal = r->value_as_HostTerminalRequest()) {
      if (!environments)
        throw Failure(FailureCode::unavailable,
                      "Environment service is not running");
      auto input = std::unique_ptr<H::HostTerminalRequestT>(terminal->UnPack());
      if (input->action != H::TerminalAction::Open &&
          (!events->terminals.contains(input->session) ||
           events->terminals.at(input->session) != request.conn))
        throw Failure(FailureCode::permission_denied,
                      "This terminal belongs to another connection");
      lock.unlock();
      auto result = environments->Terminal(*input);
      lock.lock();
      if (input->action == H::TerminalAction::Open) {
        if (!events->host_connections.contains(request.conn)) {
          lock.unlock();
          H::HostTerminalRequestT close;
          close.action = H::TerminalAction::Close;
          close.session = result.session;
          environments->Terminal(close);
          throw Cancelled();
        }
        events->terminals[result.session] = request.conn;
      } else if (input->action == H::TerminalAction::Close) {
        events->terminals.erase(input->session);
      }
      return wire::HostReply(request.request_id, std::move(result));
    }
    if (host::ExecutionBroker::Handles(r->value_type())) {
      Human(human);
      auto* broker = execution_broker.get();
      lock.unlock();
      if (!broker)
        throw Failure(FailureCode::unavailable,
                      "Execution broker is not running");
      return broker->Handle(*r, request.request_id);
    }
    if (r->value_type() == H::RequestPayload::BinaryCachesGetRequest ||
        r->value_type() == H::RequestPayload::BinaryCachesPutRequest) {
      Human(human);
      const auto support = options.vm.support.empty()
                               ? options.state_dir.parent_path()
                               : options.vm.support;
      if (const auto* put = r->value_as_BinaryCachesPutRequest()) {
        H::BinaryCachesPutRequestT edits;
        put->UnPackTo(&edits);
        return wire::HostReply(request.request_id,
                               host::SaveBinaryCaches(support, edits));
      }
      return wire::HostReply(request.request_id,
                             host::LoadBinaryCaches(support));
    }
    if (host::Settings::Handles(r->value_type())) {
      Human(human);
      std::optional<std::filesystem::path> host_path_project, device_project;
      if (const auto* binding = r->value_as_HostPathSetRequest())
        host_path_project = registry.Location(binding->project_id()->str());
      if (const auto* binding = r->value_as_HostDeviceSetRequest())
        device_project = registry.Location(binding->project_id()->str());
      lock.unlock();
      if (host_path_project && environments)
        return environments->ChangeHostPaths(host_path_project->string(), [&] {
          return host_settings->Handle(*r, request.request_id);
        });
      if (device_project && environments) {
        auto reply = host_settings->Handle(*r, request.request_id);
        const auto* result = H::GetMessage(reply.data())->payload_as_Reply();
        if (result && result->value_as_HostDevices()) try {
            environments->ChangeHostDevices(device_project->string());
          } catch (const std::exception&) {
            // The binding is saved; a project that is not running reads it
            // when it starts.
          }
        return reply;
      }
      auto reply = host_settings->Handle(*r, request.request_id);
      if (r->value_type() == H::RequestPayload::SettingsUpdateRequest) {
        const auto* result = H::GetMessage(reply.data())->payload_as_Reply();
        const auto* snapshot = result ? result->value_as_Settings() : nullptr;
        lock.lock();
        if (snapshot) {
          H::SettingsChangedT changed;
          changed.revision = snapshot->revision()->str();
          events->Publish(wire::HostEvent(std::move(changed)));
        }
      }
      return reply;
    }
    if (host::Guide::Handles(r->value_type()))
      return guide.Handle(*r, request.request_id);
    if (host::LayoutHandles(r->value_type())) {
      try {
        return host::LayoutHandle(*r, request.request_id);
      } catch (const host::LayoutFailure& error) {
        throw Failure(FailureCode::invalid_request, error.what());
      }
    }
    if (host::Projects::Handles(r->value_type()))
      return host_projects.Handle(*r, request.request_id);
    switch (r->value_type()) {
      case H::RequestPayload::IdentifierReserveRequest: {
        const auto* input = r->value_as_IdentifierReserveRequest();
        const auto project = input->project_id()->str();
        registry.Lookup(project);
        if (input->kind() == H::IdentifierKind::unspecified ||
            !H::EnumNameIdentifierKind(input->kind())[0])
          throw Failure(FailureCode::invalid_request,
                        "Unknown annotation kind");
        // The kind's name is part of the reservation key and the id prefix.
        const std::string kind = H::EnumNameIdentifierKind(input->kind());
        const bool comment = input->kind() == H::IdentifierKind::comment;
        const auto scope = input->scope() ? input->scope()->str() : "";
        if (comment != !scope.empty())
          throw Failure(FailureCode::invalid_request,
                        "Only comments require a Card scope");
        std::vector<std::string> occupied;
        if (input->occupied())
          for (const auto* id : *input->occupied())
            occupied.push_back(id->str());
        H::IdentifierT result;
        result.id = host::ReserveOrdinal(
            db, "annotation:" + project + ":" + kind + ":" + scope,
            comment ? "" : kind + "-", occupied);
        return wire::HostReply(request.request_id, std::move(result));
      }
      case H::RequestPayload::DemoListRequest: {
        H::DemoPathsT result;
        for (const auto& path : json::Array(demo_references.ListFiles()))
          result.paths.push_back(json::String(path));
        return wire::HostReply(request.request_id, std::move(result));
      }
      case H::RequestPayload::DemoReadRequest: {
        Tsugumi::Service::TextResultT result;
        result.text =
            demo_references.Read(r->value_as_DemoReadRequest()->path()->str());
        return wire::HostReply(request.request_id, std::move(result));
      }
      case H::RequestPayload::VersionNoteRequest:
        return HandleVersions(registry, request, human, lock);
      case H::RequestPayload::PermissionKindsRequest:
        return wire::HostReply(request.request_id, host::PermissionKinds());

      case H::RequestPayload::TemplateListRequest: {
        Human(human);
        const auto project =
            r->value_as_TemplateListRequest()->project_id()->str();
        lock.unlock();
        ProjectSession session(registry, project, shutdown.get_token());
        const auto base = session.Inspect();
        return wire::HostReply(request.request_id,
                               ListTemplates(host_templates, base));
      }
      case H::RequestPayload::HostTemplateAddRequest: {
        Human(human);
        const auto input = std::unique_ptr<H::TemplateAddT>(
            r->value_as_HostTemplateAddRequest()->addition()->UnPack());
        lock.unlock();
        AddHostTemplate(host_templates, input->name,
                        ReadTemplateSource(*input, shutdown.get_token()));
        return wire::HostReply(request.request_id, S::AcknowledgementT{});
      }
      case H::RequestPayload::RunCategoryDeleteRequest: {
        Human(human);
        const auto* deletion = r->value_as_RunCategoryDeleteRequest();
        const auto project = deletion->project_id()->str();
        const auto* category = R::EnumNameRunRecordCategory(deletion->category());
        if (!*category)
          throw Failure(FailureCode::invalid_request,
                        "Unknown run record category");
        json::Members args{{"run_id", json::Quote(deletion->run_id()->str())},
                           {"category", json::Quote(category)},
                           {"op_id", json::Quote(deletion->op_id()->str())}};
        lock.unlock();
        auto result =
            ProjectSession(registry, project, shutdown.get_token())
                .Query<R::RunCategoryDeleteResult>("run_category_delete", args);
        return wire::HostReply(request.request_id, std::move(*result));
      }
      case H::RequestPayload::ProjectOperateRequest: {
        Human(human);
        const auto operation = std::unique_ptr<H::ProjectOperateRequestT>(
            r->value_as_ProjectOperateRequest()->UnPack());
        lock.unlock();
        const auto writer = registry.SaveMutex(operation->project_id);
        std::lock_guard writing(*writer);
        OperationContext context{"ui", {}, {}, {}};
        context.host_templates = host_templates;
        context.read_template_source = [&](const auto& source) {
          return ReadTemplateSource(source, shutdown.get_token());
        };
        context.demo = [&](const auto& name) {
          return demo_references.Project(name);
        };
        const auto reply = ProjectSession(registry, operation->project_id,
                                          shutdown.get_token())
                               .Operate(*operation, context);
        if (reply.wire.empty())
          throw Failure(FailureCode::unavailable,
                        "operation returned no typed outcome");
        H::ProjectOperationResultT result;
        result.reply.reset(Tsugumi::RPC::GetMessage(reply.wire.data())
                               ->payload_as_Reply()
                               ->UnPack());
        return wire::HostReply(request.request_id, std::move(result));
      }

      case H::RequestPayload::VersionCommentsRequest:
        return HandleVersions(registry, request, human, lock);
      case H::RequestPayload::RegisterProjectRequest: {
        Human(human);
        registry.RegisterProject(*r->value_as_RegisterProjectRequest());
        TraceProjectsChanged();
        return wire::HostReply(request.request_id, S::AcknowledgementT{});
      }
      case H::RequestPayload::RegisterFolderRequest: {
        Human(human);
        registry.RegisterFolder(*r->value_as_RegisterFolderRequest());
        return wire::HostReply(request.request_id, S::AcknowledgementT{});
      }
      case H::RequestPayload::ProjectTrustRequest:
      case H::RequestPayload::SkillsListRequest:
        return skills_service->Handle(request, human, lock);
      default:
        throw Failure(FailureCode::invalid_request, "Unsupported Host request");
    }
  }
};

Service::Service(HostOptions options)
    : state_(std::make_unique<State>(std::move(options))) {}
Service::~Service() { Shutdown(); }
auto Service::Attach(TransportServer* server, TransportServer* host_server)
    -> void {
  state_->server = server;
  state_->events->host_server = host_server;
  state_->debug_trace.Attach(*host_server);
  state_->web = std::make_unique<host::WebPages>(
      host_server, server, state_->options.user_token,
      [state = state_.get()](const std::string& bytes) {
        std::lock_guard lock(state->mutex);
        state->events->Publish(bytes);
      },
      host::WebHome{state_->options.environment.tsugumid,
                    state_->options.environment.worker,
                    state_->options.environment.nix_dir,
                    state_->options.repo_root,
                    !state_->options.vm.binary.empty()});
}
auto Service::web() -> host::WebPages& { return *state_->web; }
auto Service::Shutdown() -> void {
  if (!state_) return;
  {
    std::lock_guard lock(state_->mutex);
    if (state_->stopping) return;
    state_->stopping = true;
    state_->shutdown.request_stop();
  }

  // No Release creates a watcher once stopping is set.
  state_->release_watch.request_stop();
  if (state_->release_watch.joinable()) state_->release_watch.join();
  if (state_->decisions) state_->decisions->changed.notify_all();
  if (state_->web) state_->web->Stop();
  if (state_->environments) state_->environments->Shutdown();
  if (state_->execution_broker) state_->execution_broker->Stop();
  state_->requests.stop();
  state_->trace_requests.stop();
  state_->debug_trace.Stop();
  trace::SetMode(trace::Mode::Off);
  state_->tool_requests.stop();
  state_->wait_requests.stop();
  state_->terminal_requests.stop();
  state_->terminal_closes.stop();
  state_->environment_stops.stop();
  state_->view_requests.stop();
  state_->view_updates.stop();
  state_->host_settings.reset();
}
auto Service::hello(const RequestIn& request) -> std::pair<std::string, bool> {
  const bool host = H::MessageBufferHasIdentifier(request.frame->data());
  const auto* p = host ? H::GetMessage(request.frame->data())
                             ->payload_as_Request()
                             ->value_as_HelloRequest()
                       : A::GetMessage(request.frame->data())
                             ->payload_as_Request()
                             ->value_as_HelloRequest();
  const auto fail = host ? HostFailed : Failed;
  const bool human =
      crypto::equal_secret(p->token()->str(), state_->options.user_token);
  const bool external =
      !host &&
      crypto::equal_secret(p->token()->str(), state_->options.external_token);
  if (!human && !external)
    return {fail(request.request_id,
                 host ? FailureCode::permission_denied
                      : FailureCode::unauthenticated,
                 "Invalid service credential", {}),
            false};
  {
    std::lock_guard lock(state_->mutex);
    if (host) {
      if (p->client() != Tsugumi::Trace::Client::Trace) {
        state_->events->host_connections.insert(request.conn);
        // A host client arriving after a release (a relaunched app, a Web UI
        // page) uses the host: it stays until stopped or released again.
        std::lock_guard guard(state_->release_mutex);
        state_->stop_when_unused = false;
      }
      state_->host_connection_stops.try_emplace(request.conn);
    } else {
      state_->events->principals[request.conn] = human;
      state_->connection_stops.try_emplace(request.conn);
    }
  }
  S::HelloResultT result;
  result.server_id = state_->options.server_id;
  result.principal =
      human ? S::Principal::user : S::Principal::external_agent;
  return {host ? wire::HostReply(request.request_id, std::move(result))
               : wire::AgentReply(request.request_id, std::move(result)),
          true};
}
auto Service::dispatch(RequestIn request) -> void {
  const bool host = H::MessageBufferHasIdentifier(request.frame->data());
  bool human = true;
  std::shared_ptr<std::stop_source> tool_stop;
  bool tool = false, waiting = false;
  if (!host) {
    std::unique_lock lock(state_->mutex);
    human = state_->events->principals.at(request.conn);
    request.connection_stop =
        state_->connection_stops.at(request.conn).get_token();
    const auto* payload =
        A::GetMessage(request.frame->data())->payload_as_Request();
    if (payload->value_type() == A::RequestPayload::ToolCallCancelRequest) {
      const auto key = std::make_pair(
          request.conn,
          payload->value_as_ToolCallCancelRequest()->request_id());
      if (auto found = state_->tool_stops.find(key);
          found != state_->tool_stops.end())
        found->second->request_stop();
      state_->server->reply(
          request.conn,
          wire::AgentReply(request.request_id, S::AcknowledgementT{}));
      return;
    }
    tool = payload->value_type() == A::RequestPayload::ToolCallRequest;
    if (tool) {
      tool_stop = std::make_shared<std::stop_source>();
      state_->tool_stops.emplace(
          std::make_pair(request.conn, request.request_id), tool_stop);
      lock.unlock();
      const auto* call = payload->value_as_ToolCallRequest();
      const auto name = call->name()->string_view();
      waiting = name == "run" || name == "run_status" || name == "probe";
      if (name == "tools") {
        // Long-running trials share the wait lane so reads stay responsive.
        try {
          const auto args = json::Object(call->arguments_json()->string_view());
          waiting = json::Text(args, "family") == "runs" &&
                    json::Text(args, "action") == "probe";
        } catch (const json::DecodeFailure&) {
          // Dispatch reports invalid arguments.
        }
      }
    }
  }
  const auto* host_request =
      host ? H::GetMessage(request.frame->data())->payload_as_Request()
           : nullptr;
  if (host_request && host_request->value_as_ViewActionRequest()) {
    std::lock_guard lock(state_->mutex);
    request.connection_stop =
        state_->host_connection_stops.at(request.conn).get_token();
  }
  auto* server = host ? state_->events->host_server : state_->server;
  const auto fail = host ? HostFailed : Failed;
  auto task = [this, request, human, host, server, fail, tool_stop]() {
    auto cleanup = [&](void*) {
      if (!tool_stop) return;
      std::lock_guard lock(state_->mutex);
      state_->tool_stops.erase({request.conn, request.request_id});
    };
    std::unique_ptr<void, decltype(cleanup)> guard(this, cleanup);
    std::stop_callback disconnected(request.connection_stop, [tool_stop] {
      if (tool_stop) tool_stop->request_stop();
    });
    auto invocation = request;
    if (tool_stop) invocation.connection_stop = tool_stop->get_token();
    std::string bytes;
    try {
      if (tool_stop && tool_stop->stop_requested()) throw Cancelled();
      bytes = host ? state_->HandleHost(invocation)
                   : state_->Handle(invocation, human);
    } catch (const Cancelled&) {
      bytes = fail(request.request_id, FailureCode::cancelled,
                   "The operation was cancelled", {});
    } catch (const State::RecoveryFailure& e) {
      bytes = fail(request.request_id, e.code, e.what(), {});
    } catch (const sql::StaleSchema& e) {
      // Contains only application-owned schema names. Redaction itself reads
      // the credential store, which may be the table awaiting recovery.
      bytes = fail(request.request_id, FailureCode::stale_state,
                   std::string(e.what()) +
                       ". Open Settings or run tsugumi state to review it.",
                   {});
    } catch (const host::ProjectFailure& e) {
      bytes = fail(request.request_id, e.code, state_->Scrub(e.what()), {});
    } catch (const Failure& e) {
      bytes = fail(request.request_id, e.code, state_->Scrub(e.what()),
                   e.request_id);
    } catch (const std::exception& e) {
      bytes = fail(request.request_id, FailureCode::invalid_request,
                   state_->Scrub(e.what()), {});
    }
    server->reply(request.conn, std::move(bytes));
  };
  const auto* terminal =
      host_request ? host_request->value_as_HostTerminalRequest() : nullptr;
  const auto* environment =
      host_request ? host_request->value_as_EnvironmentRequest() : nullptr;
  auto& lane =
      host_request && host_request->value_as_ViewActionRequest()
          ? state_->view_requests
      : host_request && (host_request->value_as_ViewPresentationRequest() ||
                         host_request->value_as_CanvasPresentationRequest() ||
                         host_request->value_as_ViewActionCompleteRequest() ||
                         host_request->value_as_ViewWindowsRequest())
          ? state_->view_updates
      : host_request && host_request->value_as_HostTraceRequest()
          ? state_->trace_requests
      : environment && environment->action() == H::EnvironmentAction::Stop
          ? state_->environment_stops
      : terminal && terminal->action() == H::TerminalAction::Close
          ? state_->terminal_closes
      : terminal ? state_->terminal_requests
      : waiting  ? state_->wait_requests
      : tool     ? state_->tool_requests
                 : state_->requests;
  if (!request.submit(lane, std::move(task))) {
    if (tool_stop) {
      std::lock_guard lock(state_->mutex);
      state_->tool_stops.erase({request.conn, request.request_id});
    }
    server->reply(request.conn, fail(request.request_id, FailureCode::busy,
                                     "Service request queue is full", {}));
  }
}
auto Service::disconnected(ConnId connection) -> void {
  {
    std::lock_guard holds(state_->holds_mutex);
    state_->agent_holds.erase(connection);
  }
  std::lock_guard lock(state_->mutex);
  if (auto stop = state_->connection_stops.find(connection);
      stop != state_->connection_stops.end()) {
    stop->second.request_stop();
    state_->connection_stops.erase(stop);
  }
  state_->events->Disconnected(connection);
}
auto Service::host_disconnected(ConnId connection) -> void {
  {
    std::lock_guard lock(state_->mutex);
    state_->events->HostDisconnected(connection);
    if (auto stop = state_->host_connection_stops.find(connection);
        stop != state_->host_connection_stops.end()) {
      stop->second.request_stop();
      state_->host_connection_stops.erase(stop);
    }
    state_->views.Disconnect(connection);
  }
  if (state_->web) state_->web->Disconnected(connection);
  {
    std::lock_guard guard(state_->release_mutex);
    state_->released.erase(connection);
  }
  if (trace::LaunchEnabled())
    state_->trace_requests.submit(
        [this, connection] { state_->debug_trace.Disconnect(connection); });
}

}  // namespace tsugumi::host
