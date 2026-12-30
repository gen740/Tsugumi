#pragma once

#include "tsugumi/protocol/agent_generated.h"

#include <functional>
#include <memory>
#include <mutex>
#include <stop_token>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "agent/catalog.hh"
#include "agent/helper_scope.hh"
#include "agent/tool_types.hh"
#include "host/registry.hh"
#include "tsugumi/util/sqlite.hh"
#include "host/agent_exclude.hh"
#include "host/layout_saving.hh"
#include "host/project_operations.hh"
#include "host/save.hh"
#include "host/state_gate.hh"
#include "tsugumi/rpc/transport.hh"

namespace tsugumi::host {
class Settings;
struct DemoReferences;
struct Decisions;
}  // namespace tsugumi::host
namespace tsugumi::agent {
// The project's files tsugumi.json lists in trackedPaths, apart from the
// areas a shell command saves (tsugumi.json, definitions/, externals/) and
// the host's .tsugumi/: read reads them, project_shell sees read-only copies,
// and nothing saves them back.
auto TrackedDataPaths(const std::string& project_json)
    -> std::vector<std::string>;
// A run or run_status call waits at most this long for the run to end.
inline constexpr uint64_t kMaxRunWaitSeconds = 1800;
// A failed run's result names this many failed Cards with their log tails.
inline constexpr size_t kFailedCardsShown = 5;
inline constexpr size_t kFinishedCardsShown = 32;
inline constexpr uint32_t kFailedLogTailBytes = 2048;
// Borrowed for one synchronous call. The MCP session owns the Card scope.
struct ProjectToolCall {
  const std::string& session;
  const std::string& project;
  const ToolCall& call;
  json::Members& args;
  const std::string& digest;  // Empty for a read without a durable receipt.
};
struct Tools {
  struct Dependencies {
    std::function<std::string(std::string)> scrub;
    std::filesystem::path host_templates = {};
    std::function<Tsugumi::Host::ViewWindowsT(const std::string&)> view_windows;
    std::function<Tsugumi::Host::ViewActionResultT(
        const Tsugumi::Host::ViewActionRequestT&, std::stop_token)>
        view_action;
  };
  Tools(host::StateGate& gate, sql::Db& db, host::Settings& settings,
        host::DemoReferences& demos, std::stop_source& shutdown,
        host::Decisions& decisions, Dependencies dependencies);
  auto SaveProject(const std::string& project, host::SavePlan plan,
                   std::stop_token stop,
                   const std::function<void(const host::SaveBase&)>& check = {})
      -> std::string;
  auto EditProjectTool(const std::string& project, const ToolCall& call,
                       const json::Members& args, const std::string& operation,
                       HelperScope* boundary, bool recovering,
                       std::stop_token stop,
                       Tsugumi::Host::ProjectEditsT* edits = nullptr)
      -> std::string;
  auto OperateProject(const Tsugumi::Host::ProjectOperateRequestT& operation,
                      const host::OperationContext& context,
                      std::stop_token stop) -> host::OperationReply;
  auto InspectProject(const std::string& project, std::stop_token stop)
      -> json::Members;
  auto OutsideProjectFiles(const std::string& project, std::string_view tool,
                           const json::Members& args,
                           const std::string& result, std::stop_token stop)
      -> std::string;
  auto ExclusionsFor(const std::string& project, const host::SaveBase& base)
      -> host::AgentExclude;
  auto Exclusions(const std::string& project, std::stop_token stop = {})
      -> host::AgentExclude;
  auto UnfilteredProjectCall(const std::string& project,
                             const std::string& name,
                             const std::string& arguments, std::stop_token stop)
      -> std::string;
  auto BoundLogSlice(const std::string& project, json::Members args,
                     std::string result, std::stop_token stop) -> std::string;
  auto ProjectCall(const std::string& project, const std::string& name,
                   const std::string& arguments, std::stop_token stop = {},
                   const host::SaveBase* inspected = nullptr,
                   bool complete_graph = false) -> std::string;
  auto FileOperation(const std::string& session, const std::string& project,
                     const std::string& name, json::Members& args,
                     const std::string& operation, std::stop_token stop)
      -> std::string;
  auto RawProjectCall(const std::string& project, const std::string& name,
                      const std::string& arguments, std::stop_token stop = {},
                      std::string* raw = nullptr) -> std::string;
  auto Prefetch(const ProjectToolCall& request,
                const std::string& operation, std::stop_token stop) -> std::string;
  auto ApproveOperation(const ProjectToolCall& request,
                        const std::vector<std::string>& permissions,
                        std::stop_token stop) -> void;
  auto HelperReader(const std::string& project, std::stop_token stop,
                    const std::string& revision = {},
                    const host::SaveBase* inspected = nullptr)
      -> HelperScope::Reader;
  auto ScopedResult(HelperScope& scope, const ToolCall& call, ToolResult result,
                    const HelperScope::Reader& read) -> ToolResult;
  /** A failed run's result with its failed Cards and their log tails. */
  auto WithRunCards(const std::string& project, std::string result,
                       std::stop_token stop) -> std::string;
  auto RunProjectTool(const ProjectToolCall& request, HelperScope* boundary,
                      std::stop_token stop) -> ToolResult;

  std::recursive_mutex& mutex;
  sql::Db& db;
  host::Settings* host_settings;
  host::DemoReferences& demo_references;
  host::ProjectRegistry& registry;
  std::stop_source& shutdown;
  host::Decisions& decisions;
  Dependencies dependencies;
  Catalog catalog;
};
}  // namespace tsugumi::agent
