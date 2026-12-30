// Shared MCP dispatcher for stdio and authenticated HTTP sessions.
// It forwards calls to hostd's Agent socket as the external principal. The
// host owns the tool catalog, execution and the person's decisions.
// Project listing and local stdio worker management use fixed Host requests.
#include "mcp.hh"
#include "mcp_runs.hh"

#include <algorithm>
#include <atomic>
#include <future>
#include <iostream>
#include <map>
#include <mutex>
#include <optional>
#include <shared_mutex>
#include <stop_token>
#include <string_view>

#include "agent_tools.hh"
#include "launch.hh"
#include "mcp_instructions.hh"
#include "rpc.hh"
#include "tsugumi/util/crypto.hh"
#include "tsugumi/util/json_object.hh"

namespace tsugumi::cli {
namespace {
namespace C = tsugumi::client;

constexpr const char* kVersions[] = {"2025-06-18", "2025-11-25", "2025-03-26", "2024-11-05"};

// Only listed operations carry MCP hints. The two write-specific hints
// have no meaning for a read-only tool.
constexpr auto kReadOnly = R"({"readOnlyHint":true,"openWorldHint":false})";
constexpr auto kExternalWrite =
    R"({"readOnlyHint":false,"destructiveHint":true,"idempotentHint":false,"openWorldHint":true})";
auto CatalogAnnotations(std::string_view name) -> const char* {
  if (name == "read" || name == "project_inspect" || name == "run_status" ||
      name == kDecisionList)
    return kReadOnly;
  if (name == "edit")
    return R"({"readOnlyHint":false,"destructiveHint":true,"idempotentHint":false,"openWorldHint":false})";
  // Runs can have side effects and project_shell can delete files. The
  // combined tools entry includes checkout, history deletion and Nix updates.
  // Treat new operations conservatively until classified.
  return kExternalWrite;
}

auto OpenTool() -> std::string {
  return json::Encode(json::Members{
      {"name", json::Quote("tsugumi_open")},
      {"annotations",
       R"({"readOnlyHint":false,"destructiveHint":false,"idempotentHint":false,"openWorldHint":true})"},
      {"description",
       json::Quote("Open a Tsugumi project folder (starts host if needed). "
                   "First call returns working rules.")},
      {"inputSchema",
       json::Encode(json::Members{
           {"type", json::Quote("object")},
           {"properties",
            json::Encode(json::Members{
                {"folder",
                 json::Encode(json::Members{
                     {"type", json::Quote("string")},
                     {"description",
                      json::Quote(
                          "Absolute or CLAUDE_PROJECT_DIR-relative path.")}})},
                {"create",
                 json::Encode(json::Members{
                     {"type", json::Quote("boolean")},
                     {"description",
                      json::Quote("Create a new project if empty/missing.")}})},
                {"scope",
                 R"({"type":"object","description":"Bind this fresh MCP session to these Card paths in one project. Empty lists grant nothing. Use separate sessions for helpers.","properties":{"read_cards":{"type":"array","items":{"type":"string"}},"write_cards":{"type":"array","items":{"type":"string"}},"run_cards":{"type":"array","items":{"type":"string"}}},"required":["read_cards","write_cards","run_cards"],"additionalProperties":false})"},
                {"browser", json::Encode(json::Members{
                                {"type", json::Quote("boolean")},
                                {"description",
                                 json::Quote("Open app/browser window if none "
                                             "is free (default true).")}})}})},
           {"required",
            json::Encode(std::vector<std::string>{json::Quote("folder")})},
           {"additionalProperties", "false"}})}});
}

auto CloseTool() -> std::string {
  return json::Encode(json::Members{
      {"name", json::Quote("tsugumi_close")},
      {"annotations", R"({"readOnlyHint":false,"destructiveHint":true,"idempotentHint":true,"openWorldHint":false})"},
      {"description",
       json::Quote("Close the active Tsugumi project.")},
      {"inputSchema", R"({"type":"object","properties":{},"additionalProperties":false})"}});
}

auto ProjectsTool() -> std::string {
  return json::Encode(json::Members{
      {"name", json::Quote("tsugumi_projects")},
      {"annotations", kReadOnly},
      {"description",
       json::Quote("List open and recent Tsugumi projects.")},
      {"inputSchema", R"({"type":"object","properties":{},"additionalProperties":false})"}});
}

auto Workers(const Launch& launch, bool put, const json::Members& args) -> Content {
  namespace H = Tsugumi::Host;
  H::ExecutionServicePutRequestT request;
  if (put) {
    request.id = json::Text(args, "id");
    request.name = json::Text(args, "name");
    request.endpoint = json::Text(args, "endpoint");
    request.worker_public_key = json::Text(args, "worker_public_key");
    request.verify = true;
    if (args.size() != 4 || request.id.empty() || request.id == "local" || request.name.empty() ||
        !request.endpoint.starts_with("tls://") || !request.worker_public_key.starts_with("ed25519:"))
      return {"Expected remote id, name, tls:// endpoint and ed25519: worker_public_key only", true, {}};
  } else if (!args.empty()) {
    return {"tsugumi_workers takes no arguments", true, {}};
  }
  auto host = ConnectUserHost(EnsureHost(launch));
  const auto reply = put ? HostCall<H::ExecutionServices>(*host, std::move(request))
                         : HostCall<H::ExecutionServices>(*host, H::ExecutionServicesRequestT{});
  std::vector<std::string> workers;
  if (const auto* services = reply.view->services()) {
    for (const auto* service : *services) {
      if (service->id()->str() == "local") continue;
      const auto* caps = service->capabilities();
      workers.push_back(json::Encode(json::Members{
          {"id", json::Quote(service->id()->str())}, {"name", json::Quote(service->name()->str())},
          {"endpoint", json::Quote(service->endpoint()->str())},
          {"worker_public_key", json::Quote(service->worker_public_key()->str())},
          {"server_id", json::Quote(caps->server_id()->str())},
          {"native_system", json::Quote(caps->native_system()->str())},
          {"worker_contract", std::to_string(caps->worker_contract())},
          {"outdated", service->outdated() ? "true" : "false"},
          {"record_error", json::Quote(flatbuffers::GetString(service->record_error()))}}));
    }
  }
  return {json::Encode(json::Members{
              {"host_public_key", json::Quote(reply.view->host_public_key()->str())},
              {"worker_contract", std::to_string(reply.view->worker_contract())},
              {"workers", json::Encode(workers)}}), false, {}};
}

}  // namespace

auto McpContent(const Content& c) -> std::string {
  std::vector<std::string> content = {
      json::Encode(json::Members{{"type", json::Quote("text")}, {"text", json::Quote(c.text)}})};
  for (const auto& [type, data] : c.images)
    content.push_back(json::Encode(
        json::Members{{"type", json::Quote("image")}, {"data", json::Quote(data)}, {"mimeType", json::Quote(type)}}));
  json::Members out{{"content", json::Encode(content)}};
  if (c.error) out["isError"] = "true";
  return json::Encode(out);
}

namespace {
class Server final : public McpSession {
 public:
  explicit Server(Launch launch, std::string grant)
      : state_(launch.state), grant_(std::move(grant)),
        worker_host_(grant_.empty() ? std::optional(launch) : std::nullopt),
        tools_(std::move(launch)) {}

  auto Submit(json::Members message, McpReply send) -> void override {
    std::lock_guard guard(submit_);
    std::erase_if(workers_, [](auto& worker) {
      return worker.wait_for(std::chrono::seconds(0)) == std::future_status::ready;
    });
    Handle(std::move(message), std::move(send));
  }

  ~Server() override {
    {
      std::lock_guard lock(mutex_);
      for (auto& [_, call] : calls_) call.stop.request_stop();
    }
    for (auto& worker : workers_) worker.get();
  }

 private:
  static auto Reply(const McpReply& send, const std::string& id, const std::string& result, const std::string& error = {}) -> void {
    json::Members out{{"jsonrpc", json::Quote("2.0")}, {"id", id}};
    if (!error.empty())
      out["error"] = error;
    else
      out["result"] = result;
    send(json::Encode(out));
  }

  auto Failure(int code, const std::string& message) -> std::string {
    return json::Encode(json::Members{{"code", std::to_string(code)}, {"message", json::Quote(message)}});
  }

  auto Handle(json::Members m, McpReply send) -> void {
    const auto id = json::Get(m, "id");
    const bool request = id != "null";
    try {
      Dispatch(m, id, request, send);
    } catch (const std::exception& e) {
      // Malformed params: an error for a request, nothing for a notification.
      if (request) Reply(send, id, {}, Failure(-32602, std::string("invalid params: ") + e.what()));
    }
  }

  auto Dispatch(const json::Members& m, const std::string& id, bool request, const McpReply& send) -> void {
    const auto method = json::Text(m, "method");
    const auto params = json::Get(m, "params", "{}");
    if (method == "notifications/cancelled") {
      const auto cancelled = json::Get(json::Object(params), "requestId");
      std::lock_guard lock(mutex_);
      if (auto found = calls_.find(cancelled); found != calls_.end())
        found->second.stop.request_stop();
      return;
    }
    static constexpr auto extensions =
        R"({"io.modelcontextprotocol/tasks":{},"io.modelcontextprotocol/events":{}})";
    const auto p = json::Object(params);
    const auto meta = json::Object(json::Get(p, "_meta", "{}"));
    const bool modern = json::Text(meta, "io.modelcontextprotocol/protocolVersion") == "2026-07-28";
    if (method == "server/discover") {
      return Reply(send, id, json::Encode(json::Members{
          {"resultType", R"("complete")"},
          {"supportedVersions", R"(["2026-07-28","2025-11-25","2025-06-18","2025-03-26","2024-11-05"])"},
          {"capabilities", json::Encode(json::Members{{"tools", "{}"}, {"extensions", extensions}})},
          {"_meta", R"({"io.modelcontextprotocol/serverInfo":{"name":"tsugumi","version":"1"}})"},
          {"instructions", json::Quote(kInitialInstructions)}}));
    }
    if (method == "initialize") {
      const auto asked = json::Text(json::Object(params), "protocolVersion");
      std::string version = kVersions[0];
      for (const auto* v : kVersions)
        if (asked == v) version = v;
      tasks_ = version == "2025-11-25";
      json::Members capabilities{{"tools", "{}"}, {"extensions", extensions}};
      if (tasks_) capabilities["tasks"] = R"({"requests":{"tools":{"call":{}}},"cancel":{}})";
      return Reply(send, id, json::Encode(json::Members{
                           {"protocolVersion", json::Quote(version)},
                           {"capabilities", json::Encode(capabilities)},
                           {"serverInfo", R"({"name":"tsugumi","version":"0"})"},
                           {"instructions", json::Quote(kInitialInstructions)}}));
    }
    if (!request) return;
    auto finish = [send, id, modern](const std::string& body) {
      auto result = json::Object(body);
      if (modern) result.try_emplace("resultType", R"("complete")");
      Reply(send, id, json::Encode(result));
    };
    if (method == "ping") return finish("{}");
    if (method == "events/list") return finish(RunEvents(grant_.empty()));
    const bool legacy = tasks_ && !modern;
    if (method == "tools/list") {
      // Listing may start the host; the stdin loop keeps reading meanwhile.
      workers_.push_back(std::async(std::launch::async, [this, id, send, finish, legacy] {
        try {
          finish(json::Encode(json::Members{{"tools", Tools(legacy)}}));
        } catch (const std::exception& e) {
          Reply(send, id, {}, Failure(-32603, e.what()));
        }
      }));
      return;
    }
    const bool task_method = method == "tasks/get" || method == "tasks/cancel" ||
                             (method == "tasks/result" && legacy);
    if (task_method && !modern && !legacy)
      return Reply(send, id, {}, Failure(-32601, "Task support was not negotiated"));
    const bool subscribe = method == "events/poll" || method == "events/stream";
    if (method == "events/stream" && !grant_.empty())
      return Reply(send, id, {}, Failure(-32026, "Use events/poll over HTTP"));
    const auto name = json::Text(p, "name");
    const bool create_task = method == "tools/call" &&
        (p.contains("task") || (modern && TaskClient(p) && name == "run"));
    if (create_task && (name != "run" || (!legacy && !(modern && TaskClient(p)))))
      return Reply(send, id, {}, Failure(-32601, "Task mode unavailable for this call"));
    if (p.contains("task")) {
      const auto options = json::Object(p.at("task"));
      if (options.contains("ttl") && (options.at("ttl").starts_with('"') ||
          json::UInt(options.at("ttl"), UINT64_MAX) == UINT64_MAX))
        return Reply(send, id, {}, Failure(-32602, "Invalid task ttl"));
    }
    if (method == "tools/call" || task_method || subscribe) {
      // Each call runs on its own; a run that waits must not hold the others.
      std::stop_source stop;
      {
        std::lock_guard lock(mutex_);
        // A project switch must not wait on a long-lived subscription or
        // result poll. Stop the waiter only. Its Run belongs to the host.
        if (method == "tools/call" && (name == "tsugumi_open" || name == "tsugumi_close")) {
          for (auto& [_, call] : calls_)
            if (call.waiter) call.stop.request_stop();
        }
        if (!calls_.emplace(id, ActiveCall{stop, subscribe || method == "tasks/result"}).second)
          throw std::runtime_error("duplicate active request ID");
      }
      workers_.push_back(std::async(std::launch::async, [=, this] {
        std::string response, error;
        try {
          const auto args = json::Get(p, "arguments", "{}");
          if (!create_task && !task_method && !subscribe) {
            response = McpContent(Call(stop.get_token(), name, args));
          } else {
            if (stop.stop_requested()) throw McpError(-32800, "Request cancelled");
            const auto owner = Owner();
            RunExtensions runs{state_, owner, modern, stop.get_token(),
                [&](const auto& tool, const auto& arguments) {
                  return Call(stop.get_token(), tool, arguments, owner);
                },
                [&](std::optional<uint64_t> after) {
                  std::shared_lock lock(session_mutex_);
                  if (owner != OwnerLocked() || scope_)
                    throw McpError(-32602, "Handoffs require the original unrestricted project");
                  return tools_.Handoffs(tools_.Current()->project_id, after);
                }};
            if (create_task) response = runs.Start(json::Object(args));
            else if (task_method) response = runs.Task(method, p);
            else response = runs.Events(p, id, method == "events/stream" ? send : McpReply{});
          }
        } catch (const McpError& e) {
          error = Failure(e.code, e.what());
        } catch (const RpcFailure& e) {
          if (task_method || subscribe) error = Failure(-32602, e.what());
          else response = McpContent(FailureContent(FailureName(e.code), e.what()));
        } catch (const std::exception& e) {
          if (task_method || subscribe) error = Failure(-32602, e.what());
          else response = McpContent(FailureContent("unavailable", e.what()));
        }
        if ((subscribe || method == "tasks/result") && stop.stop_requested())
          error = Failure(-32800, "Request cancelled");
        {
          std::lock_guard lock(mutex_);
          calls_.erase(id);
        }
        if (!error.empty()) Reply(send, id, {}, error);
        else finish(response);
      }));
      return;
    }
    // Other notifications need no answer.
    if (request) Reply(send, id, {}, Failure(-32601, "method not found: " + method));
  }

  auto Tools(bool legacy) -> std::string {
    std::shared_lock lock(session_mutex_);
    const bool scoped = scope_.has_value();
    lock.unlock();
    std::vector<std::string> tools;
    if (!scoped) tools.push_back(OpenTool());
    tools.push_back(CloseTool());
    if (!scoped) tools.push_back(ProjectsTool());
    if (worker_host_ && !scoped) {
      tools.push_back(json::Encode(json::Members{
          {"name", json::Quote("tsugumi_workers")},
          {"annotations", kReadOnly},
          {"description", json::Quote("List host-wide remote registrations and the host public key for "
                                      "worker authorized_keys. Cached status, no live probe.")},
          {"inputSchema", R"({"type":"object","properties":{},"additionalProperties":false})"}}));
      tools.push_back(json::Encode(json::Members{
          {"name", json::Quote("tsugumi_worker_put")},
          {"annotations", kExternalWrite},
          {"description", json::Quote("Verify then add or replace a remote worker by ID for all projects. "
                                      "Confirm the endpoint and public key with the user first. Saves even if outdated.")},
          {"inputSchema", R"({"type":"object","properties":{)"
                          R"("id":{"type":"string","pattern":"^[a-z][a-z0-9-]{0,31}$"},)"
                          R"("name":{"type":"string","minLength":1,"maxLength":80},)"
                          R"("endpoint":{"type":"string","description":"tls://host:port"},)"
                          R"("worker_public_key":{"type":"string","description":"Verified ed25519: SPKI public key"})"
                          R"(},"required":["id","name","endpoint","worker_public_key"],"additionalProperties":false})"}}));
    }
    for (const auto& tool : tools_.Catalog(scoped)) {
      json::Members spec{{"name", json::Quote(tool.name)},
                         {"annotations", CatalogAnnotations(tool.name)},
                         {"description", json::Quote(tool.description)},
                         {"inputSchema", tool.input_schema}};
      if (legacy && tool.name == "run") spec["execution"] = R"({"taskSupport":"optional"})";
      tools.push_back(json::Encode(spec));
    }
    return json::Encode(tools);
  }

  auto Open(const std::string& args) -> Content {
    const auto a = json::Object(args);
    const auto folder = json::Text(a, "folder");
    if (folder.find_first_not_of(" \t") == std::string::npos) return {"folder is required", true, {}};
    const auto* base = std::getenv("CLAUDE_PROJECT_DIR");
    const auto dir = (std::filesystem::path(base ? base : std::filesystem::current_path().string()) / folder)
                         .lexically_normal();
    std::unique_lock lock(session_mutex_);
    if (scope_)
      return {
          "This helper session is bound to one project. Start a new session to "
          "reopen.",
          true,
          {}};
    const bool create = json::Bool(json::Get(a, "create"));
    std::optional<Tsugumi::Agent::HelperScopeT> scope;
    if (a.contains("scope")) {
      if (create || opened_)
        return {
            "Set scope on the first open of an existing project.", true, {}};
      const auto fields = json::Object(a.at("scope"));
      if (fields.size() != 3 || !fields.contains("read_cards") ||
          !fields.contains("write_cards") || !fields.contains("run_cards"))
        return {
            "Supply exactly read_cards, write_cards and run_cards.", true, {}};
      auto cards = [&](const char* key) {
        auto result = std::make_unique<Tsugumi::Agent::HelperCardsT>();
        for (const auto& value : json::Array(fields.at(key))) {
          const auto path = json::String(value);
          if (path.empty())
            throw std::runtime_error("Invalid helper Card path");
          result->cards.push_back(path);
        }
        return result;
      };
      scope.emplace();
      scope->read_cards = cards("read_cards");
      scope->write_cards = cards("write_cards");
      scope->run_cards = cards("run_cards");
      session_ = crypto::sha256_hex(crypto::uuid4());
    }
    const bool browser = json::Bool(json::Get(a, "browser"), true);
    AgentTools::Shown o;
    try {
      o = tools_.Show(dir.string(), create,
                      browser ? AgentTools::Display::Open : AgentTools::Display::Existing);
    } catch (const RpcFailure& e) {
      if (e.code == FailureCode::invalid_project && !create)
        return FailureContent(FailureName(e.code),
                              std::string(e.what()) +
                                  ". To create a project, choose a new or "
                                  "empty folder and pass create: true.");
      throw;
    }
    opened_ = true;
    scope_ = std::move(scope);
    // No page URL: it opens only with the key the host gives the page it opens itself.
    const auto open_it = "the person can watch it in the Tsugumi app or open it with `tsugumi web " + o.path + "`.";
    std::string where = "An open Tsugumi window or page shows it now; " + open_it;
    if (!o.shown)
      where = o.app      ? "The Tsugumi app opens it in a window."
              : o.opened ? "A browser window opens it; " + open_it
              : !browser ? "No Tsugumi window or page shows it (one on another project keeps that project, "
                           "and browser: false opens none); " + open_it + " The project tools work on it either way."
                         : "No Tsugumi window or page is free to show it (one on another project keeps that "
                           "project); " + open_it + " The project tools work on it either way.";
    auto text = "Opened " + o.path + " in Tsugumi. " + where;
    if (scope_) text += "\nHelper scope for this session: " + a.at("scope");
    if (!rules_sent_.exchange(true)) text += "\n\n" + std::string(kInstructions);
    return {text, false, {}};
  }

  auto Projects() -> Content {
    std::vector<std::string> rows;
    for (const auto& project : tools_.Projects())
      rows.push_back(json::Encode(json::Members{{"name", json::Quote(project.name)},
                                                {"path", json::Quote(project.path)},
                                                {"open", project.open ? "true" : "false"}}));
    return {json::Encode(json::Members{{"projects", json::Encode(rows)}}), false, {}};
  }

  auto Close() -> Content {
    const auto closed = tools_.Close();
    if (!closed) return {"No project is open.", false, {}};
    const auto& by = closed->held_by;
    return {"Closed " + closed->path + (closed->stopped ? "; its environment stopped." :
                                        by == Tsugumi::Service::Holder::page    ? "; a Tsugumi window or page still shows it." :
                                        by == Tsugumi::Service::Holder::session ? "; another session still has it open." :
                                                          "; its environment keeps running until its run ends."),
            false,
            {}};
  }

  auto OwnerLocked() -> std::string {
    auto current = tools_.Current();
    if (!current) throw McpError(-32602, "Open the task's project first");
    return grant_ + "\n" + current->project_id + "\n" + session_;
  }

  auto Owner() -> std::string {
    std::shared_lock lock(session_mutex_);
    return OwnerLocked();
  }

  auto Call(std::stop_token stop, const std::string& name, const std::string& args,
            const std::string& owner = {}) -> Content {
    if (name == "tsugumi_open") return Open(args);
    if (name == "tsugumi_close") {
      std::unique_lock lock(session_mutex_);
      return Close();
    }
    std::shared_lock session_lock(session_mutex_);
    if (!owner.empty() && owner != OwnerLocked()) throw McpError(-32602, "The project changed");
    if (scope_ && (name.starts_with("agent_") || name == "tsugumi_projects" ||
                   name == "tsugumi_workers" || name == "tsugumi_worker_put"))
      return {"This operation is outside the helper's Card scope.", true, {}};
    if (name == "tsugumi_workers" || name == "tsugumi_worker_put") {
      if (!worker_host_) return {"Worker management requires local stdio MCP", true, {}};
      return Workers(*worker_host_, name == "tsugumi_worker_put", json::Object(args));
    }
    if (name == "tsugumi_projects") return Projects();
    std::optional<std::stop_callback<std::function<void()>>> cancel;
    return tools_.Call(
        name, args,
        [&](const std::shared_ptr<C::Connection>& agent, uint64_t request) {
          cancel.emplace(
              stop, [agent, request] { AgentTools::Cancel(agent, request); });
        },
        scope_ ? &*scope_ : nullptr, session_);
  }

  const std::filesystem::path state_;
  const std::string grant_;
  bool tasks_ = false;
  std::shared_mutex session_mutex_;
  bool opened_ = false;
  std::string session_;
  std::optional<Tsugumi::Agent::HelperScopeT> scope_;
  const std::optional<Launch> worker_host_;
  AgentTools tools_;
  std::mutex mutex_;
  std::mutex submit_;
  std::atomic<bool> rules_sent_{false};
  struct ActiveCall {
    std::stop_source stop;
    bool waiter;
  };
  std::map<std::string, ActiveCall> calls_;
  std::vector<std::future<void>> workers_;
};

}  // namespace

auto NewMcpSession(Launch launch, std::string grant) -> std::unique_ptr<McpSession> {
  return std::make_unique<Server>(std::move(launch), std::move(grant));
}

auto RunMcp(const std::filesystem::path& executable) -> int {
  std::mutex output;
  auto write = [&](std::string bytes) {
    std::lock_guard guard(output);
    std::cout << bytes << '\n' << std::flush;
  };
  auto server = std::make_unique<Server>(LaunchFromEnvironment(executable, "tsugumi mcp"), "");
  std::string line;
  while (std::getline(std::cin, line)) {
    if (line.find_first_not_of(" \t\r") == std::string::npos) continue;
    try {
      server->Submit(json::Object(line), write);
    } catch (const json::DecodeFailure&) {
      write(R"({"jsonrpc":"2.0","id":null,"error":{"code":-32700,"message":"parse error"}})");
    }
  }
  return 0;
}

}  // namespace tsugumi::cli
