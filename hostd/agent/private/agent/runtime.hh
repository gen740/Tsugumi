// A model/tool loop, with all effects mediated by the owning core service.
#pragma once

#include <cstddef>
#include <functional>
#include <optional>
#include <stop_token>
#include <string>
#include <vector>

#include "agent/context.hh"
#include "agent/provider.hh"

namespace tsugumi::agent {

struct ToolCall {
  std::string id;
  std::string name;
  std::string arguments;
};

struct ToolResult {
  std::string text;
  bool is_error = false;
  std::vector<Image> images;
  std::vector<std::string> resource_ids;
};

// Why a turn failed: a service failure code, and the model provider's own
// code when that is provider_error.
struct RuntimeError {
  Tsugumi::Service::FailureCode code{};
  std::string provider_code{};
};

struct RuntimeEvent {
  // text, toolInput, toolStarted, toolFinished, retrying, discardText,
  // compacting, compacted, error, finished, cancelled.
  Tsugumi::Agent::EventKind kind{};
  std::string text;
  std::string id;
  std::string name;
  bool ok = true;
  uint32_t index = 0;
  Usage usage;
  RuntimeError error{};
};

auto RuntimeErrorCode(const std::exception& error) -> RuntimeError;

struct RuntimeHooks {
  // Durable service-owned sequence, including across transcript compaction.
  std::function<std::string()> allocate_call;
  std::function<ToolResult(const ToolCall&, std::stop_token)> execute_tool;
  std::function<void(const RuntimeEvent&)> event;
  // Persist complete messages before executing any tool, and after each
  // result. This callback must throw on a failed commit.
  std::function<void(const std::vector<Message>&)> checkpoint;
  // An interrupted tool is reconciled by stable call ID, never sent blindly.
  // Return a completed receipt; return nullopt if it was never dispatched.
  std::function<std::optional<ToolResult>(const ToolCall&)> reconcile_tool;
};

struct RuntimeOptions {
  // Bound the tokens spent continuing replies that hit the output limit.
  uint32_t max_cut_replies = 3;
  bool compact = true;
};

enum class RunOutcome { Finished, Cancelled, Failed };

struct RunResult {
  RunOutcome outcome = RunOutcome::Finished;
  Usage usage;
  std::string error;
};

// The provider's count for the last reply in one conversation: its input and
// output tokens, and the request and messages (that reply included) they
// cover. Messages after them are estimated. Restarts fall back to estimating
// everything, never cumulative UI usage.
struct ContextUsage {
  uint64_t tokens = 0;
  size_t message_count = 0;
  std::string prefix_hash;
  std::string request_hash;
};

// Characters / 4, counting characters as UTF-16 code units like opencode and
// pi do.
auto EstimateTextTokens(std::string_view text) -> uint64_t;
auto EstimateMessageTokens(const Message& message) -> uint64_t;
// The request size at which compaction runs before sending: the window less
// max(15% of it, 16000), the 16000 only for windows of 32000 or more.
auto CompactionCeiling(uint64_t window) -> uint64_t;

class Runtime {
 public:
  explicit Runtime(RuntimeOptions options = {}) : options_(options) {}
  auto Run(const ProviderConfig& config, std::string_view system,
           std::vector<Message>& messages, const std::vector<ToolSpec>& tools,
           std::stop_token stop, const RuntimeHooks& hooks,
           ContextUsage* context = nullptr) const -> RunResult;
  // Replaces the older messages with one summary and returns true, or returns
  // false when no message can be summarized: there are none, or every one
  // belongs to an unanswered tool call.
  [[nodiscard]] auto Compact(const ProviderConfig& config,
                             std::string_view system,
                             std::vector<Message>& messages,
                             const std::vector<ToolSpec>& tools,
                             std::stop_token stop, const RuntimeHooks& hooks,
                             ContextUsage* context = nullptr,
                             std::string_view focus = {}) const -> bool;

 private:
  RuntimeOptions options_;
};

}  // namespace tsugumi::agent
