// The Agent tools a local client reaches as hostd's external principal: the
// project tools of hostd's catalog and the agent_* operations of agent.bfbs.
// The MCP server and the command's tool entry point share this catalog.
#pragma once

#include <flatbuffers/idl.h>

#include <atomic>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "launch.hh"
#include "tsugumi/protocol/agent_generated.h"

namespace tsugumi::cli {

inline constexpr std::string_view kAgentReads[] = {
    "agent_decision_list"};

struct ToolInfo {
  std::string name;
  std::string description;
  std::string input_schema;  // JSON Schema
};

struct Content {
  std::string text;
  bool error = false;
  std::vector<std::pair<std::string, std::string>> images;  // media type, base64
};

auto FailureContent(const std::string& kind, const std::string& diagnostic) -> Content;

class AgentTools {
 public:
  /** Receives the Agent request a call is waiting on (to cancel it). */
  using Track = std::function<void(const std::shared_ptr<client::Connection>&, uint64_t)>;

  explicit AgentTools(Launch launch);

  /** Tools published to external clients, including approval status. */
  auto Catalog() -> std::vector<ToolInfo>;

  struct Shown {
    std::string path, project_id;
    bool shown = false, opened = false;
    bool app = false;  // opened in the Mac app (the command bundled in it)
  };
  // Background calls only hold the project. An explicit open may raise
  // an existing page or also open a new window.
  enum class Display { Hold, Existing, Open };
  auto Show(const std::string& path, bool create, Display display) -> Shown;
  auto Current() -> std::optional<Shown>;
  auto Handoffs(const std::string& project, std::optional<uint64_t> after)
      -> Tsugumi::Agent::HandoffPageT;
  struct Closed {
    std::string path;
    bool stopped = false;
    Tsugumi::Service::Holder held_by{};  // what keeps it running
  };
  /** CloseRequest on the current project: the tools no longer work on it. */
  auto Close() -> std::optional<Closed>;

  struct Project {
    std::string name, path;
    bool open = false;  // its environment runs (a window, session or run holds it)
  };
  /** The open projects, then the recent ones, by path. */
  auto Projects() -> std::vector<Project>;

  /** A project tool (on the current project) or an agent_* operation. */
  auto Call(const std::string& name, const std::string& arguments,
            const Track& track = {},
            const Tsugumi::Agent::HelperScopeT* scope = nullptr,
            const std::string& session = {}) -> Content;
  /** Stops a tool call's wait in hostd (not the project run it may have started). */
  static auto Cancel(const std::weak_ptr<client::Connection>& agent, uint64_t request) -> void;

 private:
  auto Agent() -> std::shared_ptr<client::Connection>;
  auto Request(const std::string& request, const std::string& arguments, const Track& track) -> std::string;

  Launch launch_;
  std::mutex mutex_;
  std::mutex connect_;
  std::mutex codec_;
  flatbuffers::Parser encoder_;
  flatbuffers::Parser decoder_;
  std::shared_ptr<client::Connection> agent_;
  std::shared_ptr<std::atomic<bool>> stale_ = std::make_shared<std::atomic<bool>>(false);
  std::optional<Shown> current_;
};

}  // namespace tsugumi::cli
