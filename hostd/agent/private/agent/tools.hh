#pragma once

#include "tsugumi/protocol/agent_generated.h"

#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <stop_token>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "agent/catalog.hh"
#include "agent/helper_scope.hh"
#include "agent/runtime.hh"
#include "agent/store.hh"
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
}  // namespace tsugumi::host
namespace tsugumi::host {
struct Decisions;
}
namespace tsugumi::agent {
struct Providers;
struct Turns;
// A run or run_status call waits at most this long for the run to end.
inline constexpr uint64_t kMaxRunWaitSeconds = 1800;
// A failed run's result names this many failed Cards with their log tails.
inline constexpr size_t kFailedCardsShown = 5;
inline constexpr size_t kFinishedCardsShown = 32;
inline constexpr uint32_t kFailedLogTailBytes = 2048;
// What a project tool call needs from the conversation that made it: its
// receipt, read before and written as the call proceeds, and the resources it
// reached. The host's executor reaches the conversation only through these.
struct CallRecord {
  std::function<std::optional<StoredReceipt>()> receipt;
  std::function<void(const StoredReceipt&)> put;
  std::function<void(const std::string&)> remember;
};
struct ProjectToolCall {
  std::string conversation;
  std::string project;
  ModelRole role = ModelRole::Main;
  ToolCall call;  // resolved for the role
  json::Members args;
  bool wait = false;
  // A helper's scope, opened with Tools::OpenScope; empty for none.
  std::string scope;
};
struct ProjectToolOutcome {
  ToolResult output;
  std::string result;     // the reply before the model's projection
  bool receipt = false;   // complete the call's receipt with this result
  bool cached = false;    // the receipt already held the result
};
struct Tools {
  using Conversation = ConversationStore::Conversation;
  using Project = host::ProjectRegistry::Project;
  struct Dependencies {
    std::filesystem::path host_templates = {};
    std::function<std::string(std::string)> scrub;
    std::function<void(const std::string&, Tsugumi::Agent::EventT)> event;
    std::function<std::string(const std::string&, const std::string&, size_t,
                              const Tsugumi::Agent::HelperTaskT&,
                              std::stop_token, bool)>
        run_helper;
    std::function<Tsugumi::Host::ViewWindowsT(const std::string&)> view_windows;
    std::function<Tsugumi::Host::ViewActionResultT(
        const Tsugumi::Host::ViewActionRequestT&, std::stop_token)>
        view_action;
    // conversation, project, tool name, result envelope of a model turn's
    // run or run_status call.
    std::function<void(const std::string&, const std::string&,
                       const std::string&, const std::string&)>
        run_result = {};
  };
  Tools(host::StateGate& gate, sql::Db& db, ConversationStore& conversations,
        Providers& providers, host::Settings& settings,
        host::DemoReferences& demos, Turns& turns, std::stop_source& shutdown,
        host::Decisions& decisions, Dependencies dependencies);
  auto SaveProject(const std::string& project, host::SavePlan plan,
                   std::stop_token stop,
                   const std::function<void(const host::SaveBase&)>& check = {})
      -> std::string;
  std::recursive_mutex save_mutex;
  host::ProjectOperations operations;
  auto EditProjectTool(const std::string& project, const ToolCall& call,
                       const json::Members& args, const std::string& operation,
                       HelperScope* boundary, bool recovering,
                       std::stop_token stop) -> std::string;
  auto OperateProject(const Tsugumi::Host::ProjectOperateRequestT& operation,
                      const host::OperationContext& context,
                      std::stop_token stop) -> host::OperationReply;
  auto ListTemplates(const std::string& project, bool agent, std::stop_token stop)
      -> Tsugumi::Host::TemplateListT;
  auto AddHostTemplate(const Tsugumi::Host::TemplateAddT& request,
                       std::stop_token stop,
                       const host::TemplatePathCheck& check = {}) -> void;
  auto Specs(bool guide = false) -> std::vector<ToolSpec>;
  auto ValidationFrame(const std::string& project, const std::string& args,
                       std::stop_token stop) -> std::string;
  auto InspectProject(const std::string& project, std::stop_token stop)
      -> json::Members;
  auto OutsideProjectFiles(const std::string& project, const std::string& path,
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
  auto FileOperation(const std::string& conversation,
                     const std::string& project, const std::string& name,
                     json::Members& args, const std::string& operation,
                     HelperScope* boundary, std::stop_token stop,
                     std::vector<std::string>& resources) -> std::string;
  auto InputTypesQuery(const std::string& project, json::Members args,
                       std::stop_token stop = {}) -> Tsugumi::Host::InputTypesT;
  auto RawProjectCall(const std::string& project, const std::string& name,
                      const std::string& arguments, std::stop_token stop = {},
                      std::string* raw = nullptr,
                      const host::SavePlan* save = nullptr) -> std::string;
  auto ApproveOperation(const std::string& project,
                        const std::string& conversation, const ToolCall& call,
                        const std::string& digest, bool wait,
                        std::stop_token stop,
                        const std::vector<std::string>& permissions,
                        const CallRecord& record) -> void;
  auto ToolResources(const std::string& conversation,
                     const HelperScope* boundary) -> std::vector<std::string>;
  auto HelperReader(const std::string& project, std::stop_token stop,
                    const std::string& revision = {},
                    const host::SaveBase* inspected = nullptr)
      -> HelperScope::Reader;
  auto ScopedResult(HelperScope& scope, const ToolCall& call, ToolResult result,
                    const HelperScope::Reader& read) -> ToolResult;
  /** The model's view of a call's result (tool_views.hh). */
  auto ForModel(ModelRole role, const ToolCall& call, ToolResult result) -> ToolResult;
  /** A failed run's result with its failed Cards and their log tails. */
  auto WithRunCards(const std::string& project, std::string result,
                       std::stop_token stop) -> std::string;
  auto ExecuteTool(const std::string& conversation,
                   const std::string& requested_project, const ToolCall& call,
                   bool wait, std::stop_token stop, bool helper = false,
                   HelperScope* boundary = nullptr) -> ToolResult;
  // A helper's Card scope is the host's: opened when the helper starts, with
  // the results of its completed receipts, and closed when it ends.
  auto OpenScope(const std::string& conversation, const std::string& project,
                 const std::string& identity,
                 const Tsugumi::Agent::HelperTaskT& task, bool direct,
                 const std::vector<std::string>& completed)
      -> std::shared_ptr<HelperScope>;
  auto CloseScope(const std::string& conversation,
                  const std::string& identity) -> void;
  auto FindScope(const std::string& conversation, const std::string& identity)
      -> std::shared_ptr<HelperScope>;
  // A helper's stored call result as its scope allows it, after checking the
  // call against the scope. nullopt when there is no stored result.
  auto ScopedReconcile(const std::string& conversation,
                       const std::string& project,
                       const std::string& identity, const ToolCall& call,
                       std::optional<ToolResult> stored)
      -> std::optional<ToolResult>;
  // Runs a project tool in the host. Touches no conversation records.
  auto RunProjectTool(const ProjectToolCall& request, const CallRecord& record,
                      std::stop_token stop) -> ProjectToolOutcome;
  auto ProjectOf(const std::string& conversation) -> std::string;
  auto AllocateCall(const std::string& conversation,
                    const std::string& scope = {}) -> std::string;
  auto Hooks(const std::string& id, bool helper = false,
             std::shared_ptr<HelperScope> boundary = {}) -> RuntimeHooks;
  auto RequireHelperPermission(const HelperScope& boundary) -> void;
  auto Handle(const RequestIn& request, bool human,
              std::unique_lock<std::recursive_mutex>& lock) -> std::string;

  std::recursive_mutex& mutex;
  sql::Db& db;
  ConversationStore* conversations;
  Providers* providers;
  host::Settings* host_settings;
  host::DemoReferences& demo_references;
  host::ProjectRegistry& registry;
  Turns* turns;
  std::stop_source& shutdown;
  host::Decisions& decisions;
  Dependencies dependencies;
  Catalog catalog;
  struct FileCall {
    std::string project;
    std::shared_ptr<std::stop_source> stop;
  };
  std::map<std::pair<std::string, std::string>, FileCall> file_calls;
  std::map<std::pair<std::string, std::string>, std::shared_ptr<HelperScope>>
      scopes;
};
}  // namespace tsugumi::agent
