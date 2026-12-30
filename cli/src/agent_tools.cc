#include "agent_tools.hh"

#include <algorithm>
#include <charconv>

#include "rpc.hh"
#include "tsugumi/util/json_object.hh"
#include "tsugumi/util/process.hh"

namespace tsugumi::cli {
namespace A = Tsugumi::Agent;
namespace C = tsugumi::client;

namespace {
// `open -g -a <app> <folder>`: the app opens the project in a window of its
// own (behind the frontmost app) and reaches the same host.
auto OpenApp(const std::filesystem::path& app, const std::string& folder) -> bool {
#ifdef __APPLE__
  proc::Spec spec;
  spec.argv = {"/usr/bin/open", "-g", "-a", app.string(), folder};
  spec.env = proc::inherited_env();
  try {
    return proc::exited_ok(proc::wait(proc::spawn(spec)));
  } catch (const std::exception&) {
    return false;
  }
#else
  (void)app;
  (void)folder;
  return false;
#endif
}
}  // namespace

// A failed tool call keeps the shape of a project reply, so that a caller
// parsing every result as JSON can read its kind.
auto FailureContent(const std::string& kind, const std::string& diagnostic) -> Content {
  return {json::Encode(json::Members{
              {"reply", json::Quote("Failure")},
              {"value", json::Encode(json::Members{{"kind", json::Quote(kind)},
                                                   {"diagnostic", json::Quote(diagnostic)}})}}),
          true,
          {}};
}

AgentTools::AgentTools(Launch launch) : launch_(std::move(launch)) {}

// Starting waits on connect_ alone: callers that only read state go on.
auto AgentTools::Agent() -> std::shared_ptr<C::Connection> {
  std::lock_guard connecting(connect_);
  {
    std::lock_guard lock(mutex_);
    if (agent_ && !stale_->load()) return agent_;
  }
  // A new host (after a restart) or a closed socket: connect again.
  auto ready = EnsureHost(launch_);
  auto stale = std::make_shared<std::atomic<bool>>(false);
  auto agent = std::shared_ptr<C::Connection>(ConnectAgent(ready, false));
  agent->OnClosed([stale](C::Error) { *stale = true; });
  std::optional<Shown> current;
  {
    std::lock_guard lock(mutex_);
    agent_ = agent;
    stale_ = stale;
    current = current_;
  }
  // A new connection holds nothing. Restore the project's environment
  // without asking any window to show it.
  if (current) {
    A::ShowRequestT again;
    again.path = current->path;
    again.hold_only = true;
    try {
      AgentCall<A::Shown>(*agent, std::move(again));
    } catch (const std::exception&) {
    }
  }
  return agent;
}

auto AgentTools::Catalog(bool scoped) -> std::vector<ToolInfo> {
  std::vector<ToolInfo> tools;
  A::ToolCatalogRequestT request;
  request.scoped = scoped;
  const auto catalog = AgentCall<A::ToolCatalog>(*Agent(), std::move(request));
  if (catalog.view->tools())
    for (const auto* tool : *catalog.view->tools()) {
      tools.push_back({tool->name()->str(), tool->description() ? tool->description()->str() : "",
                       tool->input_schema_json() ? tool->input_schema_json()->str() : "{}"});
    }
  if (!scoped)
    tools.push_back({
        std::string(kDecisionList),
        "Check approval using the arguments from decision_required. "
        "Pass next_cursor back with the same filters to continue.",
        R"({"type":"object","properties":{"conversation_id":{"type":"string"},)"
        R"("request_id":{"type":"string"},"project_id":{"type":"string"},)"
        R"("pending_only":{"type":"boolean"},"cursor":{"type":"string","pattern":"^[0-9]+$"}},)"
        R"("required":["conversation_id"],"additionalProperties":false})"});
  return tools;
}

auto AgentTools::Show(const std::string& path, bool create, Display display) -> Shown {
  A::ShowRequestT request;
  request.path = path;
  request.create = create;
  request.hold_only = display == Display::Hold;
  request.browser = display == Display::Open && launch_.app.empty();
  const auto reply = AgentCall<A::Shown>(*Agent(), std::move(request));
  const auto* o = reply.view;
  Shown shown{o->path() ? o->path()->str() : "", o->project_id() ? o->project_id()->str() : "",
              o->shown(), o->opened()};
  if (display == Display::Open && !shown.shown && !launch_.app.empty() && !shown.path.empty()) {
    shown.opened = OpenApp(launch_.app, shown.path);
    shown.app = shown.opened;
  }
  std::lock_guard lock(mutex_);
  if (!shown.project_id.empty()) current_ = shown;
  return shown;
}

auto AgentTools::Projects() -> std::vector<Project> {
  namespace H = Tsugumi::Host;
  auto host = ConnectUserHost(EnsureHost(launch_));
  std::vector<Project> projects;
  const auto environments = HostCall<H::EnvironmentList>(*host, H::EnvironmentListRequestT{});
  if (const auto* list = environments.view->environments())
    for (const auto* entry : *list)
      if (entry->state()->phase() != H::EnvironmentPhase::Stopped)
        projects.push_back({entry->name()->str(), entry->state()->project()->str(), true});
  const auto recent = HostCall<H::RecentList>(*host, H::HostRecentListRequestT{});
  if (const auto* list = recent.view->projects())
    for (const auto* entry : *list)
      if (std::ranges::none_of(projects, [&](const auto& p) { return p.path == entry->path()->str(); }))
        projects.push_back({entry->name()->str(), entry->path()->str(), false});
  return projects;
}

auto AgentTools::Current() -> std::optional<Shown> {
  std::lock_guard lock(mutex_);
  return current_;
}

auto AgentTools::Handoffs(const std::string& project, std::optional<uint64_t> after)
    -> A::HandoffPageT {
  A::HandoffReadRequestT request;
  request.project_id = project;
  request.after = after;
  auto reply = AgentCall<A::HandoffPage>(*Agent(), std::move(request));
  A::HandoffPageT page;
  reply.view->UnPackTo(&page);
  return page;
}

auto AgentTools::Close() -> std::optional<Closed> {
  const auto project = Current();
  if (!project) return std::nullopt;
  A::CloseRequestT request;
  request.path = project->path;
  const auto reply = AgentCall<A::Closed>(*Agent(), std::move(request));
  std::lock_guard lock(mutex_);
  if (current_ && current_->path == project->path) current_.reset();
  return Closed{project->path, reply.view->stopped(), reply.view->held_by()};
}

auto AgentTools::Call(const std::string& name, const std::string& arguments,
                      const Track& track, const A::HelperScopeT* scope,
                      const std::string& session) -> Content {
  if (!scope && name == kDecisionList)
    return {Decisions(arguments, track), false, {}};
  if (name.starts_with("agent_")) {
    throw std::runtime_error("Unknown Agent operation: " + name);
  }
  const auto project = Current();
  if (!project)
    throw RpcFailure(
        FailureCode::not_found,
        "No Tsugumi project is open: call tsugumi_open with its folder first.",
        "");
  const auto connection = Agent();
  auto& agent = *connection;
  const auto conversation =
      "external-" + project->project_id + (scope ? "-helper-" + session : "");
  A::ToolCallRequestT call;
  call.conversation_id = conversation;
  call.project_id = project->project_id;
  call.name = name;
  call.arguments_json = arguments;
  if (scope) call.scope = std::make_unique<A::HelperScopeT>(*scope);
  try {
    const auto result = AgentCall<A::ToolResult>(agent, std::move(call), [&](uint64_t request) {
      if (track) track(connection, request);
    });
    Content out{result.view->text() ? result.view->text()->str() : "", result.view->is_error(), {}};
    if (result.view->images())
      for (const auto* image : *result.view->images())
        out.images.emplace_back(image->media_type()->str(), image->data()->str());
    return out;
  } catch (const RpcFailure& e) {
    // A decision waits for the person in the Tsugumi app or Web UI.
    if (e.code != FailureCode::decision_required || e.request_id.empty()) throw;
    // The status call tells when the person has answered.
    const auto status = json::Encode(json::Members{
        {"tool", json::Quote(kDecisionList)},
        {"arguments", json::Encode(json::Members{{"conversation_id", json::Quote(conversation)},
                                                 {"request_id", json::Quote(e.request_id)}})},
        {"answered", json::Quote("its state is allowed or denied; after allowed, the same call with the same "
                                 "arguments applies the change")}});
    return {
        json::Encode(json::Members{{"code", json::Quote(FailureName(e.code))},
                                   {"message", json::Quote(e.what())},
                                   {"request_id", json::Quote(e.request_id)},
                                   {"status", status}}),
        true,
        {}};
  }
}

auto AgentTools::Decisions(const std::string& arguments, const Track& track)
    -> std::string {
  A::DecisionListRequestT request;
  for (const auto& [key, raw] : json::Object(arguments)) {
    if (key == "cursor") {
      const auto value = json::String(raw, raw);
      const auto end = value.data() + value.size();
      const auto [pos, error] = std::from_chars(value.data(), end, request.cursor);
      if (error == std::errc{} && pos == end && request.cursor >= 0) continue;
    } else if (key == "pending_only" && (raw == "true" || raw == "false")) {
      request.pending_only = raw == "true";
      continue;
    } else if (raw.starts_with('"')) {
      if (key == "conversation_id") request.conversation_id = json::String(raw);
      else if (key == "request_id") request.request_id = json::String(raw);
      else if (key == "project_id") request.project_id = json::String(raw);
      else throw std::runtime_error("Unknown field: " + key);
      continue;
    }
    throw std::runtime_error("Invalid decision filter: " + key);
  }
  const auto connection = Agent();
  const auto page = AgentCall<A::DecisionList>(*connection, std::move(request),
      [&](uint64_t id) { if (track) track(connection, id); });
  std::vector<std::string> rows;
  if (const auto* entries = page.view->decisions()) {
    for (const auto* item : *entries) {
      auto text = [](auto* field) { return json::Quote(flatbuffers::GetString(field)); };
      json::Members row{{"id", text(item->id())},
                        {"project_id", text(item->project_id())},
                        {"conversation_id", text(item->conversation_id())},
                        {"call_id", text(item->call_id())},
                        {"state", json::Quote(A::EnumNameDecisionState(item->state()))}};
      if (item->project_path()) row["project_path"] = text(item->project_path());
      if (item->unavailable_reason()) row["unavailable_reason"] = text(item->unavailable_reason());
      std::vector<std::string> asked;
      if (item->asked())
        for (auto* line : *item->asked()) asked.push_back(text(line));
      row["asked"] = json::Encode(asked);
      rows.push_back(json::Encode(row));
    }
  }
  return json::Encode(json::Members{
      {"decisions", json::Encode(rows)},
      {"next_cursor", std::to_string(page.view->next_cursor())}});
}

auto AgentTools::Cancel(const std::weak_ptr<C::Connection>& weak, uint64_t request) -> void {
  const auto agent = weak.lock();
  if (!agent) return;
  A::ToolCallCancelRequestT cancel;
  cancel.request_id = request;
  agent->Call(
      [cancel](uint64_t id) {
        A::RequestT value;
        value.value.Set(A::ToolCallCancelRequestT(cancel));
        A::MessageT message;
        message.request_id = id;
        message.payload.Set(std::move(value));
        flatbuffers::FlatBufferBuilder b;
        A::FinishMessageBuffer(b, A::Message::Pack(b, &message));
        return C::Bytes(b.GetBufferPointer(), b.GetBufferPointer() + b.GetSize());
      },
      [](C::Result) {});
}

}  // namespace tsugumi::cli
