#pragma once

#include <functional>
#include <string>
#include <string_view>

#include "host/registry.hh"
#include "tsugumi/protocol/agent_generated.h"
#include "tsugumi/protocol/host_state_generated.h"
#include "tsugumi/rpc/transport.hh"
#include "tsugumi/util/sqlite.hh"

namespace tsugumi::host {
// The prefix of a decision's description, before the call's preview.
inline constexpr std::string_view kDecisionMark = "operation_approval\n";

// The caller holds the host state gate. Approval is single-use and bound to
// the exact request. A pending call returns its ID for a later retry.
struct Decisions {
  sql::Db& db;
  ProjectRegistry& registry;
  std::function<void(const std::string&, Tsugumi::Agent::EventT)> event;

  auto Request(const std::string& session, const std::string& call,
               const Tsugumi::HostState::OperationApprovalT& approval)
      -> std::string;
  auto Claim(const std::string& id) -> void;
  [[noreturn]] static void Pending(
      const std::string& id,
      const Tsugumi::HostState::OperationApprovalT& approval);
  auto Handle(const RequestIn& request, bool human) -> std::string;
  // What waits, in one line, for a tool result and the logs.
  static auto Summary(const Tsugumi::HostState::OperationApprovalT& approval)
      -> std::string;
  static auto Preview(const Tsugumi::HostState::OperationApprovalT& approval)
      -> std::string;
  static auto ReadApproval(std::string_view bytes)
      -> Tsugumi::HostState::OperationApprovalT;
};
}  // namespace tsugumi::host
