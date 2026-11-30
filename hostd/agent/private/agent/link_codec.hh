// JSON forms of the values that cross the private link between hostd and
// tsugumi-agentd (protocol/agent_link.fbs). Flatbuffer values travel as
// base64 of their bytes.
#pragma once

#include <optional>
#include <string>
#include <vector>

#include "agent/catalog.hh"
#include "agent/dispatch.hh"
#include "agent/provider.hh"
#include "agent/runtime.hh"
#include "agent/store.hh"
#include "agent/tools.hh"
#include "agent/turns.hh"
#include "tsugumi/protocol/agent_generated.h"
#include "tsugumi/protocol/service_common_generated.h"
#include "tsugumi/util/json_object.hh"

namespace tsugumi::agent::link {
auto Encode(const ProviderConfig& config) -> std::string;
// The configuration without its token refresh, which the caller supplies.
auto DecodeProviderConfig(std::string_view raw) -> ProviderConfig;

auto Encode(const Tsugumi::Service::ProviderSelectionT& selection)
    -> std::string;
auto DecodeSelection(std::string_view raw) -> Tsugumi::Service::ProviderSelectionT;
auto Encode(const Tsugumi::Agent::HelperTaskT& task) -> std::string;
auto DecodeTask(std::string_view raw) -> Tsugumi::Agent::HelperTaskT;
auto Encode(const Tsugumi::Agent::EventT& event) -> std::string;
auto DecodeEvent(std::string_view raw) -> Tsugumi::Agent::EventT;

auto Encode(const ToolCall& call) -> std::string;
auto DecodeCall(std::string_view raw) -> ToolCall;
auto Encode(const ToolResult& result) -> std::string;
auto DecodeResult(std::string_view raw) -> ToolResult;
auto Encode(const std::optional<ToolResult>& result) -> std::string;
auto DecodeOptionalResult(std::string_view raw) -> std::optional<ToolResult>;

auto Encode(const ProjectToolCall& call) -> std::string;
auto DecodeProjectCall(std::string_view raw) -> ProjectToolCall;
auto Encode(const ProjectToolOutcome& outcome) -> std::string;
auto DecodeOutcome(std::string_view raw) -> ProjectToolOutcome;

auto Encode(const StoredReceipt& receipt) -> std::string;
auto DecodeReceipt(std::string_view raw) -> StoredReceipt;

auto Encode(const TurnHost::SkillSources& sources) -> std::string;
auto DecodeSkillSources(std::string_view raw) -> TurnHost::SkillSources;
auto Encode(const std::vector<ConversationHost::Approval>& approvals)
    -> std::string;
auto DecodeApprovals(std::string_view raw)
    -> std::vector<ConversationHost::Approval>;

auto Strings(const std::vector<std::string>& values) -> std::string;
auto DecodeStrings(std::string_view raw) -> std::vector<std::string>;
auto OptionalString(const std::optional<std::string>& value) -> std::string;
auto DecodeOptionalString(std::string_view raw) -> std::optional<std::string>;
}  // namespace tsugumi::agent::link
