#include "agent/runtime.hh"

#include <algorithm>
#include <cctype>
#include <chrono>
#include <condition_variable>
#include <limits>
#include <map>
#include <mutex>
#include <set>
#include <span>
#include <utility>

#include "agent/context.hh"
#include "tsugumi/util/crypto.hh"
#include "tsugumi/util/json_object.hh"

extern const unsigned char tsugumi_agent_compaction_prompt[];
extern const unsigned long tsugumi_agent_compaction_prompt_size;

namespace tsugumi::agent {
namespace A = Tsugumi::Agent;
namespace {
// opencode util/token.ts CHARS_PER_TOKEN; pi compaction estimateTokens.
constexpr uint64_t kCharsPerToken = 4;
// opencode session/compaction.ts IMAGE_TOKEN_ESTIMATE.
constexpr uint64_t kImageTokens = 1500;
// opencode session/compaction.ts RESERVE_SHARE (0.15).
constexpr uint64_t kReservePercent = 15;
// opencode session/compaction.ts RESERVE_MIN.
constexpr uint64_t kReserveMin = 16000;
// opencode session/compaction.ts Settings.keep default.
constexpr uint64_t kKeepTokens = 15000;
// opencode session/compaction.ts SUMMARY_OUTPUT_FLOOR.
constexpr uint32_t kSummaryOutputFloor = 32000;
// opencode session/model-request.ts ESTIMATE_ERROR (0.15).
constexpr uint64_t kEstimateErrorPercent = 15;
// opencode session/model-request.ts OUTPUT_TOKEN_MIN.
constexpr int64_t kOutputTokenMin = 1024;
// opencode session/compaction.ts TRANSCRIPT_CLIP, in characters.
constexpr size_t kTranscriptClip = 2000;
}  // namespace

auto EstimateTextTokens(std::string_view text) -> uint64_t {
  uint64_t units = 0;
  for (const auto byte : text) {
    const auto value = static_cast<unsigned char>(byte);
    if ((value & 0xc0) != 0x80) ++units;  // A character starts here.
    if (value >= 0xf0) ++units;           // Outside the BMP: a UTF-16 pair.
  }
  return (units + kCharsPerToken - 1) / kCharsPerToken;
}

auto EstimateMessageTokens(const Message& message) -> uint64_t {
  uint64_t tokens = 0;
  for (const auto& block : message.content) {
    tokens += EstimateTextTokens(block.text) + EstimateTextTokens(block.name);
    if (block.type == "tool_use") tokens += EstimateTextTokens(block.input);
    tokens += kImageTokens * block.images.size();
    for (const auto& source : block.sources)
      tokens +=
          EstimateTextTokens(source.url) + EstimateTextTokens(source.title);
  }
  // Signed thinking and server-tool blocks are replayed too. They overlap
  // content; do not count a second copy of the assistant's visible text.
  return std::max(tokens, EstimateTextTokens(message.provider_content));
}

auto CompactionCeiling(uint64_t window) -> uint64_t {
  // With no window, only a provider refusal limits a request (opencode).
  if (!window) return std::numeric_limits<uint64_t>::max();
  return window - std::max(window * kReservePercent / 100,
                           window >= 2 * kReserveMin ? kReserveMin : 0);
}

namespace {
auto Snapshot(const ProviderConfig& config, std::string_view system,
              const std::vector<Message>& messages,
              const std::vector<ToolSpec>& tools) -> ContextUsage {
  std::string request = config.base_url + "\n" + config.model + "\n" +
                        std::to_string(static_cast<int>(config.api)) + "\n" +
                        std::to_string(config.web_search) + "\n" +
                        std::string(system);
  for (const auto& domain : config.search_allowed_domains)
    request += "\nallow " + domain;
  for (const auto& domain : config.search_blocked_domains)
    request += "\nblock " + domain;
  for (const auto& tool : tools)
    request +=
        "\n" + tool.name + "\n" + tool.description + "\n" + tool.input_schema;
  return {.tokens = 0,
          .message_count = messages.size(),
          .prefix_hash = crypto::sha256_hex(SerializeMessages(messages)),
          .request_hash = crypto::sha256_hex(request)};
}

// A request's size: what the provider counted for the last reply, and an
// estimate of everything it did not count.
struct Count {
  uint64_t measured = 0;
  uint64_t estimated = 0;
  auto Total() const -> uint64_t { return measured + estimated; }
};

auto FixedTokens(std::string_view system, const std::vector<ToolSpec>& tools)
    -> uint64_t {
  auto tokens = EstimateTextTokens(system);
  for (const auto& tool : tools)
    tokens += EstimateTextTokens(tool.name) +
              EstimateTextTokens(tool.description) +
              EstimateTextTokens(tool.input_schema);
  return tokens;
}

// `view` is RequestMessages(messages), the messages as they are sent.
auto Measure(const ProviderConfig& config, std::string_view system,
             const std::vector<Message>& messages,
             const std::vector<Message>& view,
             const std::vector<ToolSpec>& tools, const ContextUsage& context)
    -> Count {
  Count count;
  size_t from = 0;
  if (context.tokens && context.message_count <= messages.size()) {
    const std::vector<Message> prefix(
        messages.begin(),
        messages.begin() + static_cast<std::ptrdiff_t>(context.message_count));
    const auto snapshot = Snapshot(config, system, prefix, tools);
    if (snapshot.prefix_hash == context.prefix_hash &&
        snapshot.request_hash == context.request_hash) {
      count.measured = context.tokens;
      from = context.message_count;
    }
  }
  if (!count.measured) count.estimated = FixedTokens(system, tools);
  for (size_t i = from; i < view.size(); ++i)
    count.estimated += EstimateMessageTokens(view[i]);
  return count;
}

// The reply limit within the room the request leaves in the window, with the
// estimated part counted 15% higher (opencode SessionModelRequest.outputLimit;
// pi clampMaxTokensToContext).
auto OutputLimit(const ProviderConfig& config, uint64_t measured,
                 uint64_t estimated) -> uint32_t {
  if (!config.context_window_tokens) return config.max_tokens;
  const auto margin =
      (estimated * (100 + kEstimateErrorPercent) + 99) / 100;
  const auto room = int64_t{config.context_window_tokens} -
                    static_cast<int64_t>(measured) -
                    static_cast<int64_t>(margin);
  return static_cast<uint32_t>(std::min<int64_t>(
      config.max_tokens, std::max(kOutputTokenMin, room)));
}

// A summary keeps up to SUMMARY_OUTPUT_FLOOR of the room left without the
// margin (opencode fitOutput).
auto SummaryOutputLimit(const ProviderConfig& config, const Count& count)
    -> uint32_t {
  return std::max(OutputLimit(config, count.measured, count.estimated),
                  std::min<uint32_t>(kSummaryOutputFloor,
                                     OutputLimit(config, count.Total(), 0)));
}

auto CheckCancelled(std::stop_token stop) -> void {
  if (stop.stop_requested()) throw Cancelled();
}

auto Emit(const RuntimeHooks& hooks, RuntimeEvent event) -> void {
  if (hooks.event) hooks.event(event);
}

auto Save(const RuntimeHooks& hooks, const std::vector<Message>& messages)
    -> void {
  if (!hooks.checkpoint)
    throw std::runtime_error("Agent persistence is not configured");
  hooks.checkpoint(messages);
}

auto Sleep(std::chrono::milliseconds duration, std::stop_token stop) -> void {
  std::mutex mutex;
  std::condition_variable_any wake;
  std::unique_lock lock(mutex);
  wake.wait_for(lock, stop, duration, [] { return false; });
  CheckCancelled(stop);
}

auto AddUsage(Usage& total, const Usage& next) -> void {
  total.input_tokens += next.input_tokens;
  total.output_tokens += next.output_tokens;
  total.cache_read_tokens += next.cache_read_tokens;
  total.cache_write_tokens += next.cache_write_tokens;
}

auto ContextOverflow(std::string reason) -> bool {
  std::transform(reason.begin(), reason.end(), reason.begin(),
                 [](unsigned char c) { return std::tolower(c); });
  for (const auto* phrase :
       {"prompt is too long", "input is too long", "exceed context limit",
        "request_too_large", "context_length_exceeded",
        "exceeds the context window", "maximum context length"})
    if (reason.contains(phrase)) return true;
  return false;
}

auto IsResults(const Message& message) -> bool;

// The provider's or the runtime's own statement of why the conversation does
// not fit, reported with FailureCode::context_full.
class ContextFull final : public std::runtime_error {
 public:
  using std::runtime_error::runtime_error;
};

// Never split a tool exchange, or the provider-only thinking/signature blocks
// carried with its assistant message. Parallel calls may have separate results.
auto SummaryBoundaries(const std::vector<Message>& messages)
    -> std::vector<size_t> {
  std::set<std::string> pending;
  std::vector<size_t> boundaries;
  for (size_t i = 0; i < messages.size(); ++i) {
    for (const auto& block : messages[i].content) {
      if (block.type == "tool_use") pending.insert(block.id);
      if (block.type == "tool_result") pending.erase(block.id);
    }
    if (pending.empty()) boundaries.push_back(i + 1);
  }
  return boundaries;
}

auto TextMessage(std::string role, std::string text,
                 const std::vector<std::string>& resources = {}) -> Message {
  ContentBlock block;
  block.text = std::move(text);
  block.resource_ids = resources;
  Message message;
  message.role = std::move(role);
  message.content.push_back(std::move(block));
  return message;
}

auto ResultBlock(const ToolCall& call, ToolResult result) -> ContentBlock {
  ContentBlock block;
  block.type = "tool_result";
  block.id = call.id;
  block.text = std::move(result.text);
  block.is_error = result.is_error;
  block.images = std::move(result.images);
  block.resource_ids = std::move(result.resource_ids);
  return block;
}

auto IsResults(const Message& message) -> bool {
  return message.role == "user" && !message.content.empty() &&
         std::all_of(
             message.content.begin(), message.content.end(),
             [](const auto& block) { return block.type == "tool_result"; });
}

// A crash may occur after a tool was dispatched but before its output reached
// the conversation. The service's receipt resolves that ambiguity. Missing
// receipts are represented as interruptions; replaying mutations is unsafe.
auto Reconcile(std::vector<Message>& messages, const RuntimeHooks& hooks,
               std::stop_token stop) -> void {
  std::vector<Message> repaired;
  bool changed = false;
  for (size_t i = 0; i < messages.size(); ++i) {
    const auto& message = messages[i];
    repaired.push_back(message);
    if (message.role != "assistant") continue;
    std::vector<ToolCall> calls;
    for (const auto& block : message.content) {
      if (block.type == "tool_use")
        calls.push_back({block.id, block.name, block.input});
    }
    if (calls.empty()) continue;
    Message results;
    if (i + 1 < messages.size() && IsResults(messages[i + 1]))
      results = messages[++i];
    std::set<std::string> done;
    for (const auto& block : results.content) done.insert(block.id);
    for (const auto& call : calls) {
      if (done.contains(call.id)) continue;
      CheckCancelled(stop);
      auto receipt = hooks.reconcile_tool ? hooks.reconcile_tool(call)
                                          : std::optional<ToolResult>{};
      if (!receipt)
        receipt = ToolResult{
            "No result was recorded for this call; it was not run again.",
            true,
            {},
            {}};
      results.content.push_back(ResultBlock(call, std::move(*receipt)));
      changed = true;
    }
    repaired.push_back(std::move(results));
  }
  if (changed) {
    Save(hooks, repaired);
    messages = std::move(repaired);
  }
}

// `output`, when set, tells whether the last attempt streamed anything.
auto ModelTurn(const ProviderConfig& config, std::string_view system,
               std::vector<Message>& messages,
               const std::vector<ToolSpec>& tools, std::stop_token stop,
               const RuntimeHooks& hooks, bool* output = nullptr)
    -> ModelReply {
  bool ignored = false;
  if (!output) output = &ignored;
  for (uint32_t attempt = 0;; ++attempt) {
    CheckCancelled(stop);
    bool& streamed = *output;
    streamed = false;
    try {
      auto reply = StreamReply(
          config, system, messages, tools, stop,
          [&](const ModelEvent& model) {
            CheckCancelled(stop);
            RuntimeEvent event;
            event.kind = model.kind;
            event.text = model.text;
            event.id = model.id;
            event.name = model.name;
            event.index = model.index;
            streamed = true;
            Emit(hooks, std::move(event));
          },
          hooks.allocate_call);
      // Generated words and tool arguments can themselves contain private
      // context. Keep their provenance when this turn is saved or summarized.
      const auto resources = Resources(messages);
      for (auto& block : reply.message.content) block.resource_ids = resources;
      return reply;
    } catch (const ProviderError& error) {
      CheckCancelled(stop);
      std::string reason = error.what();
      std::transform(reason.begin(), reason.end(), reason.begin(),
                     [](unsigned char c) { return std::tolower(c); });
      if (error.status == 400 && reason.contains("image")) {
        bool removed = false;
        for (auto& message : messages) {
          for (auto& block : message.content) {
            if (block.images.empty()) continue;
            block.images.clear();
            block.text += "\n[The model rejected this image; it is omitted.]";
            removed = true;
          }
        }
        if (removed) {
          if (streamed) Emit(hooks, {A::EventKind::discardText, {}, {}, {}, true, 0, {}});
          Emit(hooks, {A::EventKind::retrying,
                       "The model rejected a tool image; continuing without it",
                       {},
                       {},
                       true,
                       0,
                       {}});
          continue;
        }
      }
      if (!error.retryable) throw;
      if (streamed) Emit(hooks, {A::EventKind::discardText, {}, {}, {}, true, 0, {}});
      const auto delay =
          std::max(error.retry_after,
                   std::chrono::milliseconds(1000u << std::min(attempt, 6u)));
      Emit(hooks, {A::EventKind::retrying,
                   std::string(error.what()) + "; retry " +
                       std::to_string(attempt + 1),
                   {},
                   {},
                   true,
                   0,
                   {}});
      Sleep(delay, stop);
    }
  }
}

auto ValidateHooks(const RuntimeHooks& hooks) -> void {
  if (!hooks.checkpoint)
    throw std::runtime_error("Agent persistence is not configured");
}

enum class Trigger { Manual, Automatic, Overflow };

// hostd/agent/Shared/compaction-prompt.md, split at its "# " lines.
class CompactionPrompt {
 public:
  CompactionPrompt() {
    const std::string_view text(
        reinterpret_cast<const char*>(tsugumi_agent_compaction_prompt),
        tsugumi_agent_compaction_prompt_size);
    std::string name;
    for (size_t at = 0; at < text.size();) {
      auto end = text.find('\n', at);
      if (end == std::string_view::npos) end = text.size();
      const auto line = text.substr(at, end - at);
      at = end + 1;
      if (line.starts_with("# ")) {
        name = line.substr(2);
        sections_[name];
      } else if (!name.empty()) {
        sections_[name] += std::string(line) + "\n";
      }
    }
    for (auto& [_, body] : sections_) {
      body.erase(0, body.find_first_not_of('\n'));
      body.erase(body.find_last_not_of('\n') + 1);
    }
    const auto& format = Section("Format");
    for (size_t at = 0; at < format.size();) {
      auto end = format.find('\n', at);
      if (end == std::string::npos) end = format.size();
      if (format.compare(at, 3, "## ") == 0)
        headings_.push_back(format.substr(at, end - at));
      at = end + 1;
    }
  }
  auto Section(const std::string& name) const -> const std::string& {
    return sections_.at(name);
  }
  // Whether a reply fills the format: some line is one of its "## " headings
  // (opencode `filled`).
  auto Filled(std::string_view reply) const -> bool {
    for (size_t at = 0; at < reply.size();) {
      auto end = reply.find('\n', at);
      if (end == std::string_view::npos) end = reply.size();
      auto line = reply.substr(at, end - at);
      at = end + 1;
      const auto space = [](char c) {
        return std::isspace(static_cast<unsigned char>(c)) != 0;
      };
      while (!line.empty() && space(line.front())) line.remove_prefix(1);
      while (!line.empty() && space(line.back())) line.remove_suffix(1);
      if (std::ranges::contains(headings_, line)) return true;
    }
    return false;
  }

 private:
  std::map<std::string, std::string> sections_;
  std::vector<std::string> headings_;
};

auto Prompt() -> const CompactionPrompt& {
  static const CompactionPrompt prompt;
  return prompt;
}

// The first and last kTranscriptClip / 2 characters of a long text.
auto ClipCharacters(std::string_view text) -> std::string {
  std::vector<size_t> starts;
  for (size_t i = 0; i < text.size(); ++i)
    if ((static_cast<unsigned char>(text[i]) & 0xc0) != 0x80)
      starts.push_back(i);
  if (starts.size() <= kTranscriptClip) return std::string(text);
  const auto half = kTranscriptClip / 2;
  const auto head = starts[half];
  const auto tail = starts[starts.size() - half];
  return std::string(text.substr(0, head)) + "\n[" +
         std::to_string(starts.size() - kTranscriptClip) +
         " characters omitted]\n" + std::string(text.substr(tail));
}

auto Transcript(std::span<const Message> messages) -> std::string {
  std::string out;
  for (const auto& message : messages)
    for (const auto& block : message.content) {
      std::string label = message.context_summary ? "earlier summary"
                                                  : message.role;
      std::string body = block.text;
      if (block.type == "tool_use") {
        label = "tool call " + block.id + " " + block.name;
        body = block.input;
      } else if (block.type == "tool_result") {
        label = "tool result " + block.id + (block.is_error ? " (error)" : "");
        body = ClipCharacters(block.text);
      } else if (block.type == "web_search") {
        label = "web search";
      }
      if (!block.images.empty())
        body += "\n[" + std::to_string(block.images.size()) +
                " image(s) not included]";
      out += "[" + label + "]\n" + body + "\n\n";
    }
  return out;
}

// Where the kept messages start: the newest within kKeepTokens, starting at a
// boundary with no open tool call. When everything fits, the person's latest
// message after the first starts them, or nothing is kept (opencode
// recentStart).
auto KeepFrom(const std::vector<Message>& view) -> size_t {
  const auto boundaries = SummaryBoundaries(view);
  const auto boundary = [&](size_t i) {
    return i == 0 || std::ranges::binary_search(boundaries, i);
  };
  size_t start = view.size();
  uint64_t kept = 0;
  while (start > 0) {
    const auto next = EstimateMessageTokens(view[start - 1]);
    if (kept + next > kKeepTokens) break;
    kept += next;
    --start;
  }
  if (start == 0) {
    for (size_t i = view.size(); i-- > 0;)
      if (i > 0 && view[i].role == "user" && !view[i].context_summary &&
          !IsResults(view[i]) && boundary(i))
        return i;
    return view.size();
  }
  if (const auto next = std::ranges::lower_bound(boundaries, start);
      next != boundaries.end())
    return *next;
  return boundaries.empty() ? 0 : boundaries.back();
}

// Replaces the messages before KeepFrom with one summary. The summary request
// is the whole request as it was sent plus the instruction, so it reuses the
// provider's cache; when that does not fit, or the provider has just refused
// the conversation's size, the older messages go as one text transcript
// without tools (opencode SessionCompaction).
auto Summarize(const ProviderConfig& config, std::string_view system,
               std::vector<Message>& messages,
               const std::vector<ToolSpec>& tools, std::stop_token stop,
               const RuntimeHooks& hooks, ContextUsage& context,
               Trigger trigger, std::vector<Message>& input,
               std::string_view focus = {}) -> bool {
  ValidateHooks(hooks);
  CheckCancelled(stop);
  if (messages.empty()) return false;
  const auto cut = KeepFrom(input);
  if (cut == 0) return false;
  const auto& prompt = Prompt();
  // A person's /compact focus goes after the format (pi's customInstructions).
  const auto instruction =
      prompt.Section(messages.front().context_summary ? "Update" : "Initial") +
      "\n\n" + prompt.Section("Format") +
      (focus.empty() ? std::string()
                     : "\n\nAdditional focus: " + std::string(focus));
  const auto& nudge = prompt.Section("Nudge");
  // The request leaves RESERVE_MIN for the summary, or the whole reply limit
  // when that is less (opencode summaryRoom).
  const auto fits = [&](uint64_t tokens) {
    return !config.context_window_tokens ||
           tokens + std::min<uint64_t>(kReserveMin, config.max_tokens) <=
               config.context_window_tokens;
  };
  auto count = Measure(config, system, messages, input, tools, context);
  input.push_back(TextMessage("user", instruction));
  auto request_tools = tools;
  auto summary_config = config;
  count.estimated +=
      EstimateTextTokens(instruction) + EstimateTextTokens(nudge);
  bool transcript = false;
  const auto as_transcript = [&] {
    transcript = true;
    auto message = TextMessage(
        "user",
        prompt.Section("Transcript") + "\n\n" +
            Transcript(std::span(input).first(cut)));
    ContentBlock ask;
    ask.text = instruction;
    message.content.push_back(std::move(ask));
    input.clear();
    input.push_back(std::move(message));
    request_tools.clear();
    summary_config.web_search = false;
    count = {.measured = 0,
             .estimated = FixedTokens(system, {}) +
                          EstimateMessageTokens(input.front()) +
                          EstimateTextTokens(nudge)};
    if (!fits(count.Total()))
      throw ContextFull(
          "the conversation summary request needs about " +
          std::to_string(count.Total()) +
          " input tokens; the model's context window is " +
          std::to_string(config.context_window_tokens) + " tokens");
  };
  Usage usage;
  auto silent_hooks = hooks;
  silent_hooks.event = {};
  const auto send = [&] {
    summary_config.max_tokens = SummaryOutputLimit(config, count);
    auto reply = ModelTurn(summary_config, system, input, request_tools, stop,
                           silent_hooks);
    AddUsage(usage, reply.usage);
    if (reply.stop_reason == "max_tokens" ||
        reply.stop_reason == "model_context_window_exceeded" ||
        reply.stop_reason == "tool_use")
      throw std::runtime_error("the conversation summary stopped with " +
                               reply.stop_reason);
    return reply;
  };
  const auto summary_text = [](const ModelReply& reply) {
    std::string text;
    for (const auto& block : reply.message.content)
      if (block.type == "text") text += block.text;
    return text;
  };
  if (trigger == Trigger::Overflow || !fits(count.Total())) as_transcript();
  Emit(hooks, {A::EventKind::compacting, {}, {}, {}, true, 0, {}});
  ModelReply reply;
  try {
    reply = send();
  } catch (const ProviderError& error) {
    if (transcript || !ContextOverflow(error.what())) throw;
    as_transcript();
    reply = send();
  }
  auto text = summary_text(reply);
  if (!prompt.Filled(text)) {
    // One reminder before the reply counts as a failure (opencode NUDGE).
    if (!reply.message.content.empty()) {
      count.estimated += EstimateMessageTokens(reply.message);
      input.push_back(reply.message);
    }
    input.push_back(TextMessage("user", nudge));
    reply = send();
    text = summary_text(reply);
    if (!prompt.Filled(text))
      throw std::runtime_error(
          text.empty() ? "the model returned no conversation summary"
                       : "the conversation summary has none of the headings "
                         "of compaction-prompt.md");
  }
  input.clear();
  std::vector<Message> compacted;
  compacted.push_back(TextMessage(
      "user", "Summary of the earlier conversation:\n" + text,
      Resources(messages)));
  compacted.back().context_summary = true;
  // Searches made while summarizing stay in the conversation's record.
  for (const auto& block : reply.message.content)
    if (block.type == "web_search") compacted.back().content.push_back(block);
  compacted.insert(compacted.end(),
                   messages.begin() + static_cast<std::ptrdiff_t>(cut),
                   messages.end());
  CheckCancelled(stop);
  // The store archives the messages this replaces.
  Save(hooks, compacted);
  messages = std::move(compacted);
  context = {};
  Emit(hooks, {A::EventKind::compacted, {}, {}, {}, true, 0, usage});
  return true;
}

}  // namespace

auto RuntimeErrorCode(const std::exception& error) -> RuntimeError {
  if (dynamic_cast<const ContextFull*>(&error))
    return {Tsugumi::Service::FailureCode::context_full, {}};
  if (const auto* provider = dynamic_cast<const ProviderError*>(&error))
    return {provider->reason_code(), provider->provider_code()};
  return {};
}

auto Runtime::Run(const ProviderConfig& config, std::string_view system,
                  std::vector<Message>& messages,
                  const std::vector<ToolSpec>& tools, std::stop_token stop,
                  const RuntimeHooks& hooks, ContextUsage* context) const
    -> RunResult {
  ContextUsage local_context;
  if (!context) context = &local_context;
  RunResult result;
  try {
    ValidateHooks(hooks);
    CheckCancelled(stop);
    Reconcile(messages, hooks, stop);
    std::set<std::string> available;
    for (const auto& tool : tools) {
      if (tool.name.empty() || !available.insert(tool.name).second)
        throw std::runtime_error("invalid Agent tool catalog");
    }
    std::set<std::string> previous_calls;
    for (const auto& message : messages) {
      for (const auto& block : message.content)
        if (block.type == "tool_use") previous_calls.insert(block.id);
    }
    uint32_t cut_replies = 0;
    uint32_t invalid_replies = 0;
    // Whether the provider refused the current request for its size once.
    bool refused = false;
    for (uint32_t step = 0; !stop.stop_requested(); ++step) {
      CheckCancelled(stop);
      auto request_messages = RequestMessages(messages);
      auto count =
          Measure(config, system, messages, request_messages, tools, *context);
      if (options_.compact &&
          count.Total() >= CompactionCeiling(config.context_window_tokens) &&
          Summarize(config, system, messages, tools, stop, hooks, *context,
                    Trigger::Automatic, request_messages)) {
        request_messages = RequestMessages(messages);
        count = Measure(config, system, messages, request_messages, tools,
                        *context);
      }
      auto request_config = config;
      request_config.max_tokens =
          OutputLimit(config, count.measured, count.estimated);
      ModelReply reply;
      bool output = false;
      try {
        reply = ModelTurn(request_config, system, request_messages, tools,
                          stop, hooks, &output);
      } catch (const ProviderError& error) {
        if (output || !ContextOverflow(error.what())) throw;
        // Compact once and resend; a second refusal ends the turn.
        if (!options_.compact || refused ||
            !Summarize(config, system, messages, tools, stop, hooks, *context,
                       Trigger::Overflow, request_messages))
          throw ContextFull(error.what());
        refused = true;
        continue;
      }
      request_messages.clear();
      refused = false;
      CheckCancelled(stop);
      AddUsage(result.usage, reply.usage);
      // The provider's count covers this request and the reply appended next.
      const auto measured = [&] {
        *context = {};
        if (!reply.usage.input_tokens) return;
        *context = Snapshot(config, system, messages, tools);
        context->tokens = reply.usage.input_tokens + reply.usage.output_tokens;
      };
      if (reply.stop_reason == "max_tokens" ||
          reply.stop_reason == "model_context_window_exceeded") {
        if (++cut_replies > options_.max_cut_replies)
          throw std::runtime_error(
              "model replies repeatedly exceeded the output limit");
        std::string argument_sizes;
        for (const auto& block : reply.message.content)
          if (block.type == "tool_use")
            argument_sizes += block.name + "=" +
                              std::to_string(block.input.size()) + " bytes; ";
        std::erase_if(reply.message.content, [](const auto& block) {
          return block.type == "tool_use";
        });
        reply.message.provider_content.clear();
        if (reply.message.content.empty())
          reply.message =
              TextMessage("assistant", "[reply cut at the output limit]",
                          Resources(messages));
        messages.push_back(std::move(reply.message));
        measured();
        messages.push_back(TextMessage(
            "user",
            "Your last reply was cut at the output limit (" +
                std::to_string(request_config.max_tokens) +
                " output tokens; tool argument bytes received: " +
                (argument_sizes.empty() ? "unavailable" : argument_sizes) +
                "). Its tool calls were not executed. "
                "Send fewer edits per call and complete JSON tool arguments."));
        Save(hooks, messages);
        Emit(hooks,
             {A::EventKind::retrying,
              "The reply was cut at the output limit; requesting smaller steps",
              {},
              {},
              true,
              step,
              result.usage});
        continue;
      }
      std::vector<ToolCall> calls;
      for (const auto& block : reply.message.content) {
        if (block.type != "tool_use") continue;
        if (!previous_calls.insert(block.id).second)
          throw std::runtime_error("model reused an earlier tool call ID");
        calls.push_back({block.id, block.name, block.input});
      }
      if (!calls.empty() && reply.stop_reason != "tool_use")
        throw std::runtime_error(
            "model tool calls have no executable stop reason");
      if (reply.message.content.empty() && reply.stop_reason != "pause_turn") {
        throw std::runtime_error("model returned an empty reply");
      }
      messages.push_back(std::move(reply.message));
      measured();
      // A complete assistant message is committed before its first effect.
      Save(hooks, messages);
      if (reply.stop_reason == "pause_turn") continue;
      if (calls.empty()) {
        result.outcome = RunOutcome::Finished;
        Emit(hooks, {A::EventKind::finished, {}, {}, {}, true, step + 1, result.usage});
        return result;
      }
      messages.push_back(Message{});
      bool invalid = false;
      for (const auto& call : calls) {
        CheckCancelled(stop);
        Emit(hooks, {A::EventKind::toolStarted, call.arguments, call.id, call.name, true,
                     step, result.usage});
        ToolResult output;
        if (!ValidToolArguments(call.arguments)) {
          output = {
              call.name + ": received " +
                  std::to_string(call.arguments.size()) +
                  " bytes of arguments that are not a complete JSON object "
                  "(provider stop reason: " +
                  reply.stop_reason + "; output limit: " +
                  std::to_string(request_config.max_tokens) +
                  " tokens). Nothing was executed.",
              true,
              {},
              {}};
          invalid = true;
        } else if (!available.contains(call.name)) {
          output = {"This tool is not available in the current conversation.",
                    true,
                    {},
                    {}};
        } else if (!hooks.execute_tool) {
          throw std::runtime_error("Agent tool execution is not configured");
        } else {
          // The owning service is responsible for authorization and durable
          // operation receipts. A failure, of any kind, is this call's result;
          // exceptions leave the call unresolved so a subsequent turn must
          // reconcile it instead of silently retrying.
          output = hooks.execute_tool(call, stop);
        }
        const bool ok = !output.is_error;
        // Events are JSON too. A byte cap must not split a UTF-8 character in
        // a tool result (for example a Japanese Draft's FileContent).
        size_t end = std::min(output.text.size(), size_t{512});
        while (end && end < output.text.size() &&
               (static_cast<unsigned char>(output.text[end]) & 0xc0) == 0x80)
          --end;
        const std::string summary = output.text.substr(0, end);
        messages.back().content.push_back(ResultBlock(call, std::move(output)));
        Save(hooks, messages);
        Emit(hooks, {A::EventKind::toolFinished, summary, call.id, call.name, ok, step,
                     result.usage});
      }
      CheckCancelled(stop);
      // Bound the tokens spent repairing repeated invalid tool arguments.
      if (invalid && ++invalid_replies > 3)
        throw std::runtime_error(
            "model repeatedly returned malformed tool arguments");
    }
    throw Cancelled();
  } catch (const Cancelled&) {
    result.outcome = RunOutcome::Cancelled;
    result.error = "cancelled";
    Emit(hooks, {A::EventKind::cancelled, "cancelled", {}, {}, false, 0, result.usage});
  } catch (const std::exception& error) {
    result.outcome = RunOutcome::Failed;
    result.error = error.what();
    Emit(hooks, {A::EventKind::error, result.error, {}, {}, false, 0, result.usage,
                 RuntimeErrorCode(error)});
  }
  return result;
}

auto Runtime::Compact(const ProviderConfig& config, std::string_view system,
                      std::vector<Message>& messages,
                      const std::vector<ToolSpec>& tools, std::stop_token stop,
                      const RuntimeHooks& hooks, ContextUsage* context,
                      std::string_view focus) const -> bool {
  ContextUsage local;
  auto input = RequestMessages(messages);
  return Summarize(config, system, messages, tools, stop, hooks,
                   context ? *context : local, Trigger::Manual, input, focus);
}

}  // namespace tsugumi::agent
