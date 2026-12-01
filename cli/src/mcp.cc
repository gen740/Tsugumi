// The Claude Code plugin's MCP server: newline-delimited JSON-RPC on stdio.
// It forwards calls to hostd's Agent socket as the external principal. The
// tool catalog, execution, conversations and the person's decisions are hostd's.
#include "mcp.hh"

#include <algorithm>
#include <atomic>
#include <future>
#include <iostream>
#include <map>
#include <mutex>
#include <optional>
#include <string_view>
#include <stop_token>

#include "agent_tools.hh"
#include "launch.hh"
#include "mcp_instructions.hh"
#include "rpc.hh"
#include "tsugumi/util/json_object.hh"

namespace tsugumi::cli {
namespace {
namespace C = tsugumi::client;

constexpr const char* kVersions[] = {"2025-06-18", "2025-11-25", "2025-03-26", "2024-11-05"};

auto OpenTool() -> std::string {
  return json::Encode(json::Members{
      {"name", json::Quote("tsugumi_open")},
      {"description",
       json::Quote("Opens a Tsugumi project (a folder with tsugumi.json) where the user watches it (a Tsugumi app "
                   "window or web UI page), starting the Tsugumi host when none runs, and makes it the project the "
                   "other tools work on. The first call also returns the rules for working with them.")},
      {"inputSchema",
       json::Encode(json::Members{
           {"type", json::Quote("object")},
           {"properties",
            json::Encode(json::Members{
                {"folder", json::Encode(json::Members{
                               {"type", json::Quote("string")},
                               {"description", json::Quote("The project folder (absolute, or relative to the Claude Code project).")}})},
                {"create", json::Encode(json::Members{
                               {"type", json::Quote("boolean")},
                               {"description", json::Quote("Create a project in a new or empty folder.")}})},
                {"browser", json::Encode(json::Members{
                                {"type", json::Quote("boolean")},
                                {"description", json::Quote("Open a window when none is free to show the project: the Tsugumi app for the command bundled in it, else a browser (default true).")}})}})},
           {"required", json::Encode(std::vector<std::string>{json::Quote("folder")})},
           {"additionalProperties", "false"}})}});
}

auto CloseTool() -> std::string {
  return json::Encode(json::Members{
      {"name", json::Quote("tsugumi_close")},
      {"description",
       json::Quote("Closes the project tsugumi_open opened. Its environment stops, freeing its place in the shared "
                   "VM, unless a window shows it or a run is going on.")},
      {"inputSchema", R"({"type":"object","properties":{},"additionalProperties":false})"}});
}

auto ProjectsTool() -> std::string {
  return json::Encode(json::Members{
      {"name", json::Quote("tsugumi_projects")},
      {"description",
       json::Quote("List the open projects, then the recently opened ones, each with its display name, folder path "
                   "and whether it is open.")},
      {"inputSchema", R"({"type":"object","properties":{},"additionalProperties":false})"}});
}

auto ResultJson(const Content& c) -> std::string {
  std::vector<std::string> content = {
      json::Encode(json::Members{{"type", json::Quote("text")}, {"text", json::Quote(c.text)}})};
  for (const auto& [type, data] : c.images)
    content.push_back(json::Encode(
        json::Members{{"type", json::Quote("image")}, {"data", json::Quote(data)}, {"mimeType", json::Quote(type)}}));
  json::Members out{{"content", json::Encode(content)}};
  if (c.error) out["isError"] = "true";
  return json::Encode(out);
}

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

class Server final : public McpSession {
 public:
  explicit Server(Launch launch) : tools_(std::move(launch)) {}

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
      for (auto& [_, stop] : calls_) stop.request_stop();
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
        found->second.request_stop();
      return;
    }
    if (method == "initialize") {
      const auto asked = json::Text(json::Object(params), "protocolVersion");
      std::string version = kVersions[0];
      for (const auto* v : kVersions)
        if (asked == v) version = v;
      return Reply(send, id, json::Encode(json::Members{
                           {"protocolVersion", json::Quote(version)},
                           {"capabilities", R"({"tools":{}})"},
                           {"serverInfo", R"({"name":"tsugumi","version":"0"})"},
                           {"instructions", json::Quote(kInitialInstructions)}}));
    }
    if (method == "ping") return Reply(send, id, "{}");
    if (method == "tools/list") {
      // Listing may start the host; the stdin loop keeps reading meanwhile.
      workers_.push_back(std::async(std::launch::async, [this, id, send] {
        try {
          Reply(send, id, json::Encode(json::Members{{"tools", Tools()}}));
        } catch (const std::exception& e) {
          Reply(send, id, {}, Failure(-32603, e.what()));
        }
      }));
      return;
    }
    if (method == "tools/call") {
      // Each call runs on its own; a run that waits must not hold the others.
      std::stop_source stop;
      {
        std::lock_guard lock(mutex_);
        if (!calls_.emplace(id, stop).second)
          throw std::runtime_error("duplicate active request ID");
      }
      workers_.push_back(std::async(std::launch::async, [this, id, params, stop, send] {
        Content result;
        try {
          const auto p = json::Object(params);
          result = Call(stop.get_token(), json::Text(p, "name"), json::Get(p, "arguments", "{}"));
        } catch (const RpcFailure& e) {
          result = FailureContent(FailureName(e.code), e.what());
        } catch (const std::exception& e) {
          // The host connection broke or the host restarted: the next call
          // connects again.
          result = FailureContent("unavailable", e.what());
        }
        {
          std::lock_guard lock(mutex_);
          calls_.erase(id);
        }
        Reply(send, id, ResultJson(result));
      }));
      return;
    }
    // Other notifications need no answer.
    if (request) Reply(send, id, {}, Failure(-32601, "method not found: " + method));
  }

  auto Tools() -> std::string {
    // A client resends this list every turn. Of the Agent operations it lists
    // what an outside agent reads about the person's side (decisions and
    // conversations); the others stay callable and are `tsugumi agent` commands.
    constexpr std::string_view kListed[] = {"agent_decision_list", "agent_conversation_list",
                                            "agent_conversation_get"};
    std::vector<std::string> tools = {OpenTool(), CloseTool(), ProjectsTool()};
    for (const auto& tool : tools_.Catalog())
      if (!tool.name.starts_with("agent_") ||
          std::ranges::contains(kListed, tool.name))
        tools.push_back(json::Encode(json::Members{{"name", json::Quote(tool.name)},
                                                 {"description", json::Quote(tool.description)},
                                                 {"inputSchema", tool.input_schema}}));
    return json::Encode(tools);
  }

  auto Open(const std::string& args) -> Content {
    const auto a = json::Object(args);
    const auto folder = json::Text(a, "folder");
    if (folder.find_first_not_of(" \t") == std::string::npos) return {"folder is required", true, {}};
    const auto* base = std::getenv("CLAUDE_PROJECT_DIR");
    const auto dir = (std::filesystem::path(base ? base : std::filesystem::current_path().string()) / folder)
                         .lexically_normal();
    const bool create = json::Bool(json::Get(a, "create"));
    const bool browser = json::Bool(json::Get(a, "browser"), true);
    AgentTools::Shown o;
    try {
      o = tools_.Show(dir.string(), create, browser);
    } catch (const RpcFailure& e) {
      if (e.code == FailureCode::invalid_project && !create)
        return FailureContent(FailureName(e.code),
                              std::string(e.what()) +
                                  ". To create a project, choose a new or "
                                  "empty folder and pass create: true.");
      throw;
    }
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

  auto Call(std::stop_token stop, const std::string& name, const std::string& args) -> Content {
    if (name == "tsugumi_open") return Open(args);
    if (name == "tsugumi_close") return Close();
    if (name == "tsugumi_projects") return Projects();
    std::optional<std::stop_callback<std::function<void()>>> cancel;
    return tools_.Call(name, args, [&](const std::shared_ptr<C::Connection>& agent, uint64_t request) {
      cancel.emplace(stop, [agent, request] { AgentTools::Cancel(agent, request); });
    });
  }

  AgentTools tools_;
  std::mutex mutex_;
  std::mutex submit_;
  std::atomic<bool> rules_sent_{false};
  std::map<std::string, std::stop_source> calls_;
  std::vector<std::future<void>> workers_;
};

}  // namespace

auto NewMcpSession(Launch launch) -> std::unique_ptr<McpSession> {
  return std::make_unique<Server>(std::move(launch));
}

auto RunMcp(const std::filesystem::path& executable) -> int {
  std::mutex output;
  auto write = [&](std::string bytes) {
    std::lock_guard guard(output);
    std::cout << bytes << '\n' << std::flush;
  };
  auto server = NewMcpSession(LaunchFromEnvironment(executable, "tsugumi mcp"));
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
