// The conversation's side of tool calls: roles, conversation-local tools,
// receipts, helper delegation and the hooks a model turn uses. Project tools
// run in the host and are reached only through ToolHost.
#pragma once

#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <stop_token>
#include <string>
#include <utility>
#include <vector>

#include "agent/catalog.hh"
#include "agent/helper_scope.hh"
#include "agent/runtime.hh"
#include "agent/store.hh"
#include "agent/tools.hh"
#include "host/state_gate.hh"
#include "tsugumi/protocol/agent_generated.h"
#include "tsugumi/rpc/transport.hh"

namespace tsugumi::agent {
struct Turns;
// What the conversation's side needs from the host's tool executor.
struct ToolHost {
  std::function<ProjectToolOutcome(const ProjectToolCall&, const CallRecord&,
                                   std::stop_token)>
      run_project_tool;
  std::function<void(const std::string& conversation,
                     const std::string& project, const std::string& identity,
                     const Tsugumi::Agent::HelperTaskT& task, bool direct,
                     const std::vector<std::string>& completed)>
      open_scope;
  std::function<void(const std::string& conversation,
                     const std::string& identity)>
      close_scope;
  std::function<std::optional<ToolResult>(
      const std::string& conversation, const std::string& project,
      const std::string& identity, const ToolCall& call,
      std::optional<ToolResult> stored)>
      scoped_reconcile;
  // Whether the conversation's call awaits or has the person's approval.
  std::function<bool(const std::string& conversation, const std::string& call)>
      pending_approval;
  std::function<bool()> allow_unscoped;
};
struct ToolDispatch {
  using Conversation = ConversationStore::Conversation;
  struct Dependencies {
    std::function<std::string(std::string)> scrub;
    std::function<void(const std::string&, Tsugumi::Agent::EventT)> event;
    std::function<std::string(const std::string&, const std::string&, size_t,
                              const Tsugumi::Agent::HelperTaskT&,
                              std::stop_token, bool)>
        run_helper;
    // conversation, project, tool name, result envelope of a model turn's
    // run or run_status call.
    std::function<void(const std::string&, const std::string&,
                       const std::string&, const std::string&)>
        run_result = {};
  };
  ToolDispatch(host::StateGate& gate, ConversationStore& conversations,
               Turns& turns, std::stop_source& shutdown, ToolHost host,
               Dependencies dependencies);
  auto Specs(bool guide = false) -> std::vector<ToolSpec>;
  auto ExecuteTool(const std::string& conversation,
                   const std::string& requested_project, const ToolCall& call,
                   bool wait, std::stop_token stop, bool helper = false,
                   HelperScope* boundary = nullptr) -> ToolResult;
  auto AllocateCall(const std::string& conversation,
                    const std::string& scope = {}) -> std::string;
  auto Hooks(const std::string& id, bool helper = false,
             std::shared_ptr<HelperScope> boundary = {}) -> RuntimeHooks;
  /** The model's view of a call's result (tool_views.hh). */
  auto ForModel(ModelRole role, const ToolCall& call, ToolResult result)
      -> ToolResult;
  auto ToolResources(const std::string& conversation,
                     const HelperScope* boundary) -> std::vector<std::string>;
  auto ProjectOf(const std::string& conversation) -> std::string;
  // Completes a call's open receipt with the failure its model saw.
  auto CompleteReceipt(const std::string& conversation, const std::string& call,
                       const std::string& result) -> void;
  auto RequireHelperPermission(const HelperScope& boundary) -> void;
  auto Handle(const RequestIn& request, bool human,
              std::unique_lock<std::recursive_mutex>& lock) -> std::string;
  // Stops the external calls registered for a conversation, or for a project.
  auto StopCalls(const std::string& conversation) -> void;
  auto StopProjectCalls(const std::string& project) -> void;
  auto ForgetCalls(const std::string& conversation) -> void;

  std::recursive_mutex& mutex;
  ConversationStore* conversations;
  Turns* turns;
  std::stop_source& shutdown;
  ToolHost host;
  Dependencies dependencies;
  Catalog catalog;
  struct FileCall {
    std::string project;
    std::shared_ptr<std::stop_source> stop;
  };
  std::map<std::pair<std::string, std::string>, FileCall> file_calls;
};
}  // namespace tsugumi::agent
