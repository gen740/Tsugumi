#include "agent/dispatch.hh"

#include <algorithm>
#include <future>
#include <ranges>
#include <set>

#include "agent/context.hh"
#include "agent/helpers.hh"
#include "agent/lenient_json.hh"
#include "agent/tool_images.hh"
#include "agent/tool_views.hh"
#include "agent/turns.hh"
#include "agent/wire.hh"
#include "host/agent_policy.hh"
#include "host/failure.hh"
#include "host/save.hh"
#include "tsugumi/util/crypto.hh"

namespace tsugumi::agent {
namespace A = Tsugumi::Agent;
using host::Failure;
using host::FailureCode;
namespace {
auto Text(const flatbuffers::String* value) -> std::string {
  return value ? value->str() : "";
}
auto LayoutToolFailure(FailureCode kind, const std::string& message)
    -> std::string {
  return json::Encode(json::Members{
      {"reply", json::Quote("Failure")},
      {"value", json::Encode(json::Members{
                    {"kind", json::Quote(host::FailureName(kind))},
                    {"diagnostic", json::Quote(message)},
                    {"args", "[]"}})}});
}
// At most this much text of one read reaches the model; offset continues.
constexpr size_t kReadBytes = 16 * 1024;

// read's text by lines, as pi's read pages it: the requested lines within
// kReadBytes, with a note of where the next page starts.
auto ReadLines(const std::string& text, const json::Members& args,
               std::string_view origin) -> std::string {
  const auto first = std::max<uint64_t>(
      1, json::UInt(json::Get(args, "offset", "1"), 1));
  const auto wanted = json::UInt(json::Get(args, "limit", "0"), 0);
  std::vector<std::string_view> lines;
  bool wrapped = false;
  for (size_t at = 0; at < text.size();) {
    const auto end = text.find('\n', at);
    const auto length = end == std::string::npos ? text.size() - at : end - at;
    auto rest = std::string_view(text).substr(at, length);
    while (rest.size() > kReadBytes) {
      auto split = kReadBytes;
      while ((static_cast<unsigned char>(rest[split]) & 0xc0) == 0x80) --split;
      lines.push_back(rest.substr(0, split));
      rest.remove_prefix(split);
      wrapped = true;
    }
    lines.push_back(rest);
    at += length + 1;
  }
  if (lines.empty()) return std::string(origin);
  if (first > lines.size())
    throw Failure(FailureCode::invalid_range,
                  "offset " + std::to_string(first) + " is past the last line " +
                      std::to_string(lines.size()));
  std::string out;
  auto line = first;
  for (; line <= lines.size(); ++line) {
    if (wanted && line - first == wanted) break;
    const auto& value = lines[line - 1];
    if (!out.empty() && out.size() + value.size() + 1 > kReadBytes) break;
    out.append(value);
    const auto end = value.data() + value.size();
    if (end == text.data() + text.size() || *end == '\n') out.push_back('\n');
  }
  if (line <= lines.size() || wrapped || !origin.empty())
    out += "\n[Lines " + std::to_string(first) + "-" +
           std::to_string(line - 1) + " of " + std::to_string(lines.size()) +
           (line <= lines.size()
                ? "; offset " + std::to_string(line) + " continues"
                : std::string()) +
           (wrapped ? "; long lines count as 16 KiB segments" : "") +
           (origin.empty() ? std::string() : "; " + std::string(origin)) + ".]";
  return out;
}

// The model's view of a read: text by lines; JSON records and images as
// their tools give them.
auto ReadView(std::string_view name, const json::Members& args,
              ToolResult result) -> ToolResult {
  if (result.is_error || !result.images.empty()) return result;
  if (name == "demo_read" || name == "reference_read") {
    result.text = ReadLines(result.text, args, {});
    return result;
  }
  auto envelope = LenientObject(result.text);
  if (!envelope) return result;
  if (name == "tool_result_read") {
    result.text = ReadLines(json::Text(*envelope, "text"), args, {});
    return result;
  }
  const auto reply = json::Text(*envelope, "reply");
  const auto value = json::Object(json::Get(*envelope, "value", "{}"));
  if (reply == "LogSlice") {
    std::string origin;
    if (json::Bool(json::Get(value, "truncated")))
      origin = "the log's last " + std::to_string(json::Text(value, "text").size()) +
               " bytes";
    result.text = ReadLines(json::Text(value, "text"), args, origin);
    return result;
  }
  if (reply != "FileContent") return result;
  const auto bytes = json::Get(value, "bytes", "\"\"");
  const auto size = json::Get(value, "size_bytes", "\"0\"");
  if (!bytes.starts_with('"')) {
    result.text = "Binary file of " + json::String(size, size) +
                  " bytes; project_shell can examine it.";
    return result;
  }
  std::string origin;
  if (json::Get(value, "eof", "true") == "false")
    origin = "the file's first " + std::to_string(json::String(bytes).size()) +
             " of " + json::String(size, size) + " bytes";
  result.text = ReadLines(json::String(bytes), args, origin);
  return result;
}

auto ToolOutput(std::string_view raw, bool error,
                std::vector<std::string> resources) -> ToolResult {
  auto split = SplitToolImages(raw);
  split.text = host::AgentReferences(split.text);
  return {std::move(split.text), error, std::move(split.images),
          std::move(resources)};
}
}  // namespace

ToolDispatch::ToolDispatch(host::StateGate& gate, ConversationStore& store,
                           Turns& turn_runner, std::stop_source& stop,
                           ToolHost tool_host, Dependencies deps)
    : mutex(gate.mutex),
      conversations(&store),
      turns(&turn_runner),
      shutdown(stop),
      host(std::move(tool_host)),
      dependencies(std::move(deps)) {}

auto ToolDispatch::Specs(bool guide) -> std::vector<ToolSpec> {
  return catalog.ModelSpecs(guide ? ModelRole::Guide : ModelRole::Main);
}

auto ToolDispatch::RequireHelperPermission(const HelperScope& boundary)
    -> void {
  if (!boundary.scoped() && !host.allow_unscoped())
    throw Failure(FailureCode::permission_denied,
                  "Unscoped helpers are disabled; ask the parent for "
                  "explicit read_cards, write_cards and run_cards");
}

auto ToolDispatch::StopCalls(const std::string& conversation) -> void {
  for (const auto& [key, call] : file_calls)
    if (key.first == conversation) call.stop->request_stop();
}

auto ToolDispatch::StopProjectCalls(const std::string& project) -> void {
  for (const auto& [key, call] : file_calls)
    if (call.project == project) call.stop->request_stop();
}

auto ToolDispatch::ForgetCalls(const std::string& conversation) -> void {
  for (auto call = file_calls.begin(); call != file_calls.end();) {
    if (call->first.first != conversation) {
      ++call;
      continue;
    }
    call->second.stop->request_stop();
    call = file_calls.erase(call);
  }
}

auto ToolDispatch::ToolResources(const std::string& conversation,
                          const HelperScope* boundary)
    -> std::vector<std::string> {
  (void)boundary;
  return conversations->Resources(conversation);
}

auto ToolDispatch::ExecuteTool(const std::string& conversation,
                        const std::string& requested_project,
                        const ToolCall& requested_call, bool wait,
                        std::stop_token stop, bool helper,
                        HelperScope* boundary) -> ToolResult {
  Conversation c;
  {
    std::lock_guard lock(mutex);
    c = conversations->GetConversation(conversation);
  }
  const auto project =
      requested_project.empty() ? c.project : requested_project;
  const auto role = c.role == A::ConversationRole::guide                ? ModelRole::Guide
                    : boundary && boundary->scoped() ? ModelRole::ScopedHelper
                    : helper                         ? ModelRole::Helper
                                                     : ModelRole::Main;
  const auto call = catalog.ResolveCall(requested_call, role);
  if (c.role == A::ConversationRole::guide && call.name != "tools" &&
      !catalog.Allows(call.name, role))
    throw Failure(FailureCode::permission_denied,
                  "Tool unavailable for the guide role");
  auto args = json::Object(call.arguments);
  // A model-side view choice (ModelView), not a project request field.
  if (call.name == "project_inspect") args.erase("sections");
  if (call.name == "tools") {
    const auto family = json::Text(args, "family");
    std::vector<std::string> specs;
    for (const auto& spec : catalog.FamilySpecs(family, role))
      specs.push_back(json::Encode(
          json::Members{{"action", json::Quote(spec.name)},
                        {"description", json::Quote(spec.description)},
                        {"input_schema", spec.input_schema}}));
    return {json::Encode(specs), false, {}, {}};
  }
  if (call.name == "tool_result_read") {
    std::lock_guard lock(mutex);
    const auto wanted = json::Text(args, "call_id");
    std::vector<Message> saved;
    if (helper) {
      // A helper can reread only its own already-filtered transcript. Raw
      // project receipts contain fields outside a helper's Card boundary.
      for (const auto& stored : conversations->State(conversation).helpers) {
        const auto scope =
            stored.parent_call + "." + std::to_string(stored.task) + ".";
        if (!call.id.starts_with(scope)) continue;
        saved = ParseMessages(stored.messages);
        if (!stored.archive.empty()) {
          const auto trace = ParseMessages(stored.archive);
          saved.insert(saved.end(), trace.begin(), trace.end());
        }
        break;
      }
    } else {
      saved = ParseMessages(c.messages);
      const auto& archives = conversations->State(conversation).archives;
      for (const auto& archive : archives | std::views::reverse) {
        const auto trace = ParseMessages(archive);
        saved.insert(saved.end(), trace.begin(), trace.end());
      }
    }
    for (const auto& message : saved) {
      for (const auto& block : message.content) {
        if (block.type != "tool_result" || block.id != wanted) continue;
        const auto offset = json::UInt(json::Get(args, "offset"),
                                       json::UInt(json::Text(args, "offset")));
        if (offset > block.text.size())
          throw Failure(FailureCode::invalid_request,
                        "Result offset exceeds total_bytes");
        // read takes the whole result and pages it by lines (ReadView).
        const uint64_t page = requested_call.name == "read"
                                  ? block.text.size() + 1
                                  : kResultPageBytes;
        const auto limit = std::clamp(
            json::UInt(json::Get(args, "limit_bytes"), page), uint64_t{1}, page);
        auto begin = static_cast<size_t>(offset);
        // Offsets refer to original UTF-8 bytes. Include a crossing character
        // on this page rather than returning invalid JSON text.
        while (begin && begin < block.text.size() &&
               (static_cast<unsigned char>(block.text[begin]) & 0xc0) == 0x80)
          --begin;
        auto end =
            std::min(block.text.size(), begin + static_cast<size_t>(limit));
        while (end < block.text.size() &&
               (static_cast<unsigned char>(block.text[end]) & 0xc0) == 0x80)
          ++end;
        return {
            json::Encode(json::Members{
                {"call_id", json::Quote(wanted)},
                {"offset", json::Quote(std::to_string(begin))},
                {"next_offset", json::Quote(std::to_string(end))},
                {"total_bytes", json::Quote(std::to_string(block.text.size()))},
                {"eof", end == block.text.size() ? "true" : "false"},
                {"text", json::Quote(block.text.substr(begin, end - begin))}}),
            false,
            {},
            block.resource_ids};
      }
    }
    throw Failure(FailureCode::not_found,
                  "No saved tool result with this call_id");
  }
  // Model-facing defaults belong to the host. UI/core paging is unchanged.
  if (call.name == "run_value_read" || call.name == "artifact_read" ||
      call.name == "log_range") {
    if (!args.contains("limit_bytes"))
      args["limit_bytes"] = std::to_string(kResultPageBytes);
  }
  if (call.name == "run_history" || call.name == "run_invocations" ||
      call.name == "artifact_list") {
    if (!args.contains("limit") && !args.contains("artifact_ids"))
      args["limit"] = "8";
  }
  if (call.name == "guide_show") {
    if (c.role != A::ConversationRole::guide || helper)
      throw Failure(FailureCode::permission_denied,
                    "Only the guide can show guidance");
    // The interfaces show it from the call's toolStarted event.
    return {"Guidance sent to connected interfaces", false, {}, {}};
  }
  if (call.name == "delegate") {
    if (c.role == A::ConversationRole::guide) return {"Guide cannot delegate", true, {}, {}};
    if (boundary) RequireHelperPermission(*boundary);
    const auto raw_tasks = json::Array(json::Get(args, "tasks", "[]"));
    std::vector<Tsugumi::Agent::HelperTaskT> tasks;
    if (raw_tasks.empty()) return {"Provide at least one task", true, {}, {}};
    const auto policy = host.allow_unscoped();
    std::set<std::string> names;
    for (const auto& task : raw_tasks) {
      try {
        tasks.push_back(ReadHelperTask(json::Object(task)));
        const auto& spec = tasks.back();
        HelperScope::Validate(spec, policy);
        if (boundary) boundary->CheckChild(spec);
      } catch (const std::exception& error) {
        throw Failure(FailureCode::invalid_request, error.what());
      }
      const auto& spec = tasks.back();
      if (spec.name.size() > 128 || spec.instruction.empty() ||
          spec.name.empty() || !names.insert(spec.name).second)
        throw Failure(
            FailureCode::invalid_request,
            "Each helper needs a unique name and a nonempty instruction");
    }
    if (boundary) {
      std::lock_guard lock(mutex);
      const auto& stored = conversations->State(conversation);
      const auto digest = crypto::sha256_hex(call.arguments);
      if (const auto* previous =
              stored.Delegation(boundary->identity, call.id)) {
        if (previous->digest != digest)
          throw Failure(FailureCode::conflict,
                        "Delegation ID reused with different tasks");
      } else {
        uint64_t total = 0;
        for (const auto& delegation : stored.delegations)
          if (delegation.parent == boundary->identity)
            total += delegation.count;
        if (total > boundary->count() ||
            tasks.size() > boundary->count() - total)
          throw Failure(FailureCode::permission_denied,
                        "Helper lifetime child count exhausted");
        conversations->PutDelegation(
            conversation,
            {boundary->identity, call.id, tasks.size(), digest});
      }
    }
    std::vector<std::future<std::string>> pending;
    for (size_t i = 0; i < tasks.size(); ++i) {
      if (stop.stop_requested()) throw Cancelled();
      pending.push_back(std::async(
          std::launch::async,
          [this, conversation, id = call.id, i, task = tasks[i], stop] {
            return Helpers::HelperResult(
                dependencies.run_helper(conversation, id, i, task, stop,
                                        false),
                conversation, id, i);
          }));
    }
    std::vector<std::string> results;
    for (auto& future : pending) results.push_back(future.get());
    std::lock_guard lock(mutex);
    return {json::Encode(results),
            false,
            {},
            ToolResources(conversation, boundary)};
  }
  // Project tools run in the host. The conversation keeps the receipt.
  CallRecord record;
  record.receipt = [this, conversation, id = call.id]()
      -> std::optional<StoredReceipt> {
    std::lock_guard lock(mutex);
    if (const auto* found = conversations->State(conversation).Receipt(id))
      return *found;
    return std::nullopt;
  };
  record.put = [this, conversation](const StoredReceipt& receipt) {
    std::lock_guard lock(mutex);
    conversations->PutReceipt(conversation, receipt);
  };
  record.remember = [this, conversation](const std::string& resource) {
    std::lock_guard lock(mutex);
    conversations->RememberResource(conversation, resource);
  };
  auto outcome = host.run_project_tool(
      {conversation, project, role, call, args, wait,
       boundary ? boundary->identity : std::string{}},
      record, stop);
  {
    std::lock_guard lock(mutex);
    if (outcome.cached) {
      outcome.output.resource_ids = ToolResources(conversation, boundary);
      return std::move(outcome.output);
    }
    for (const auto& resource : outcome.output.resource_ids)
      conversations->RememberResource(conversation, resource);
    if (outcome.receipt)
      if (const auto* sent =
              conversations->State(conversation).Receipt(call.id)) {
        auto receipt = *sent;
        receipt.state = "completed";
        receipt.result = dependencies.scrub(outcome.result);
        receipt.error = outcome.output.is_error;
        conversations->PutReceipt(conversation, receipt);
      }
  }
  // A model turn's runs: one that outlives the turn may bring it back.
  if (wait && !outcome.output.is_error && dependencies.run_result &&
      (call.name == "run" || call.name == "run_status"))
    dependencies.run_result(conversation, project, call.name, outcome.result);
  return std::move(outcome.output);
}

auto ToolDispatch::CompleteReceipt(const std::string& conversation,
                                   const std::string& call,
                                   const std::string& result) -> void {
  std::lock_guard lock(mutex);
  const auto* sent = conversations->State(conversation).Receipt(call);
  if (!sent || sent->state == "completed") return;
  auto receipt = *sent;
  receipt.state = "completed";
  receipt.result = dependencies.scrub(result);
  receipt.error = true;
  conversations->PutReceipt(conversation, receipt);
}

auto ToolDispatch::ProjectOf(const std::string& conversation) -> std::string {
  std::lock_guard lock(mutex);
  return conversations->GetConversation(conversation).project;
}

auto ToolDispatch::AllocateCall(const std::string& conversation,
                         const std::string& scope) -> std::string {
  std::lock_guard lock(mutex);
  return std::to_string(conversations->NextCall(conversation, scope));
}

auto ToolDispatch::Hooks(const std::string& id, bool helper,
                  std::shared_ptr<HelperScope> boundary) -> RuntimeHooks {
  const auto role = [&] {
    std::lock_guard lock(mutex);
    return conversations->GetConversation(id).role == A::ConversationRole::guide
                          ? ModelRole::Guide
                      : boundary && boundary->scoped() ? ModelRole::ScopedHelper
                      : helper                         ? ModelRole::Helper
                                                       : ModelRole::Main;
  }();
  RuntimeHooks hooks;
  hooks.allocate_call = [this, id, boundary] {
    return AllocateCall(id, boundary ? boundary->identity : "");
  };
  hooks.checkpoint = [this, id](const auto& messages) {
    std::lock_guard lock(mutex);
    conversations->SaveMessages(id, messages);
    dependencies.event(id, wire::Event(A::EventKind::checkpoint));
  };
  hooks.execute_tool = [this, id, helper, boundary, role](const ToolCall& call,
                                                    std::stop_token stop) {
    try {
      // A model calls only the tools it is offered; host operations behind
      // them are reached through those tools.
      if (!catalog.Offered(call.name, role))
        throw Failure(FailureCode::not_found, "Unknown tool " + call.name);
      return ForModel(
          role, call,
          ExecuteTool(id, {}, call, true, stop, helper, boundary.get()));
    } catch (const Cancelled&) {
      throw;
    } catch (const Failure& error) {
      // Every failure, internal ones included, is the call's result: the
      // model sees its kind and cause and the turn goes on.
      auto text = LayoutToolFailure(error.code, error.what());
      // An operation whose outcome is unknown may still complete; its
      // receipt stays open for operation_get to resolve.
      if (error.code != FailureCode::outcome_unknown)
        CompleteReceipt(id, call.id, text);
      return ToolResult{std::move(text), true, {}, {}};
    } catch (const json::DecodeFailure& error) {
      auto text = LayoutToolFailure(FailureCode::invalid_request, error.what());
      CompleteReceipt(id, call.id, text);
      return ToolResult{std::move(text), true, {}, {}};
    } catch (const std::exception& error) {
      // Unclassified, as the core names such a failure.
      auto text = LayoutToolFailure(FailureCode::internal_error, error.what());
      CompleteReceipt(id, call.id, text);
      return ToolResult{std::move(text), true, {}, {}};
    }
  };
  hooks.event = [this, id](const RuntimeEvent& e) {
    using enum A::EventKind;
    if (e.kind == toolStarted)
      turns->RecordOperation(id, A::OperationKind::tool, e.id, e.name, e.text);
    else if (e.kind == compacting)
      turns->RecordOperation(id, A::OperationKind::compact);
    else if (e.kind == toolFinished || e.kind == compacted)
      turns->RecordOperation(id, A::OperationKind::model);
    if (e.kind == finished) return;
    dependencies.event(id, wire::Event(e));
  };
  hooks.reconcile_tool =
      [this, id, role, boundary](const ToolCall& requested_call) -> std::optional<ToolResult> {
    std::lock_guard lock(mutex);
    ToolCall call;
    try {
      call = catalog.ResolveCall(requested_call, role);
    } catch (const Failure& error) {
      // The saved call names no tool for this role; that is its result.
      return ToolResult{
          LayoutToolFailure(error.code, error.what()), true, {}, {}};
    }
    if (call.name == "delegate") {
      std::vector<const StoredHelper*> helpers;
      for (const auto& helper : conversations->State(id).helpers)
        if (helper.parent_call == call.id) helpers.push_back(&helper);
      std::ranges::sort(helpers, {}, &StoredHelper::task);
      std::vector<std::string> results;
      bool incomplete = false;
      for (const auto* helper : helpers) {
        incomplete |= helper->state != "completed";
        if (!helper->result.empty())
          results.push_back(Helpers::HelperResult(helper->result, id, call.id,
                                                  helper->task));
      }
      const auto tasks =
          json::Array(json::Get(json::Object(call.arguments), "tasks", "[]"));
      incomplete |= results.size() != tasks.size();
      if (!incomplete)
        return ToolResult{json::Encode(results),
                          false,
                          {},
                          ToolResources(id, boundary.get())};
      return ToolResult{
          "Helpers were interrupted. Their saved messages and operation "
          "receipts remain in the conversation; inspect them before "
          "assigning more work. Completed results: " +
              json::Encode(results),
          true,
          {},
          ToolResources(id, boundary.get())};
    }
    const auto* receipt = conversations->State(id).Receipt(call.id);
    if (!receipt) return std::nullopt;
    if (receipt->state == "completed")
      return ToolOutput(receipt->result, receipt->error,
                        ToolResources(id, boundary.get()));
    return ToolResult{"No result was recorded for this call (op_id=" +
                          receipt->operation + ").",
                      true,
                      {},
                      {receipt->project}};
  };
  if (boundary) {
    const auto reconcile = hooks.reconcile_tool;
    hooks.reconcile_tool =
        [this, id, boundary, role, reconcile](
            const ToolCall& requested_call) -> std::optional<ToolResult> {
      try {
        RequireHelperPermission(*boundary);
        const auto call = catalog.ResolveCall(
            requested_call,
            boundary->scoped() ? ModelRole::ScopedHelper : ModelRole::Helper);
        if (call.name == "tools") return std::nullopt;
        if (call.name == "delegate") {
          // Delegate has no core receipt and is not a project tool. Match its
          // lifetime reservation before returning saved children; do not charge
          // the capability again or launch work during reconciliation.
          const auto tasks = json::Array(
              json::Get(json::Object(call.arguments), "tasks", "[]"));
          for (const auto& task : tasks)
            boundary->CheckChild(ReadHelperTask(json::Object(task)));
          std::lock_guard lock(mutex);
          const auto* reserved = conversations->State(id).Delegation(
              boundary->identity, call.id);
          if (!reserved) return std::nullopt;
          if (reserved->digest != crypto::sha256_hex(call.arguments) ||
              reserved->count != tasks.size())
            throw Failure(FailureCode::conflict,
                          "Delegation ID reused with different tasks");
          return reconcile(call);
        }
        auto result = host.scoped_reconcile(id, ProjectOf(id), boundary->identity,
                                      call, reconcile(call));
        if (result) return ForModel(role, requested_call, std::move(*result));
        return std::nullopt;
      } catch (const std::exception& error) {
        return ToolResult{error.what(), true, {}, {}};
      }
    };
  } else {
    const auto reconcile = hooks.reconcile_tool;
    hooks.reconcile_tool =
        [this, role, reconcile](
            const ToolCall& call) -> std::optional<ToolResult> {
      auto result = reconcile(call);
      if (result) result = ForModel(role, call, std::move(*result));
      return result;
    };
  }
  return hooks;
}

auto ToolDispatch::ForModel(ModelRole role, const ToolCall& requested, ToolResult result)
    -> ToolResult {
  auto call = requested;
  try {
    call = catalog.ResolveCall(requested, role);
  } catch (const std::exception&) {
  }
  const auto args = LenientObject(call.arguments).value_or(json::Members{});
  if (requested.name == "read" && call.name == "run_record" && !result.is_error) {
    const auto read = LenientObject(requested.arguments).value_or(json::Members{});
    if (const auto port = RecordValueRead(json::Text(read, "path"))) {
      const auto value = RecordValueText(result.text, port->first, port->second);
      if (!value) return {value.error(), true, {}, std::move(result.resource_ids)};
      result.text = ReadLines(*value, read, {});
      return result;
    }
  }
  result.text = ModelView(call.name, args, std::move(result.text),
                          call.name == "run_record" && catalog.Allows("run_value_read", role));
  if (requested.name == "read")
    return ReadView(call.name,
                    LenientObject(requested.arguments).value_or(json::Members{}),
                    std::move(result));
  return result;
}

auto ToolDispatch::Handle(const RequestIn& request, bool human,
                   std::unique_lock<std::recursive_mutex>& lock)
    -> std::string {
  const auto* r = A::GetMessage(request.frame->data())->payload_as_Request();
  switch (r->value_type()) {
    case A::RequestPayload::CallIdRequest: {
      const auto* input = r->value_as_CallIdRequest();
      const auto conversation = input->conversation_id()->str();
      if (input->project_id()) {
        const auto root = "external-" + input->project_id()->str();
        const auto prefix = root + "-helper-";
        if (conversation != root &&
            !(conversation.starts_with(prefix) &&
              crypto::is_sha256_hex(conversation.substr(prefix.size()))))
          throw Failure(FailureCode::invalid_request,
                        "Expected the external project conversation");
        conversations->Ensure(conversation, input->project_id()->str(),
                              A::ConversationRole::worker, false);
      } else {
        conversations->OwnConversation(conversation, human);
      }
      A::CallIdT result;
      if (input->name() && input->arguments_json()) {
        const auto call = catalog.ResolveCall(
            {"", input->name()->str(), input->arguments_json()->str()},
            ModelRole::Main);
        if (const auto* spec = catalog.Find(call.name)) {
          auto args = json::Object(call.arguments);
          host::StripOwnedFields(spec->mutating, args);
          const auto project =
              input->project_id() ? input->project_id()->str()
                                  : conversations->GetConversation(conversation).project;
          const auto digest = crypto::sha256_hex(call.name + "\n" + project +
                                                 "\n" + json::Encode(args));
          std::vector<std::string> unfinished;
          for (const auto& receipt : conversations->State(conversation).receipts)
            if (receipt.digest == digest && receipt.state != "completed")
              unfinished.push_back(receipt.id);
          std::ranges::sort(unfinished, std::greater{});
          for (const auto& id : unfinished) {
            if (host.pending_approval(conversation, id)) {
              result.id = id;
              break;
            }
          }
        }
      }
      if (result.id.empty()) result.id = AllocateCall(conversation);
      return wire::AgentReply(request.request_id, std::move(result));
    }
    case A::RequestPayload::ToolCatalogRequest: {
      A::ToolCatalogT result;
      for (const auto& spec : Specs()) {
        auto tool = std::make_unique<A::ToolT>();
        tool->name = spec.name;
        tool->description = spec.description;
        tool->input_schema_json = spec.input_schema;
        result.tools.push_back(std::move(tool));
      }
      return wire::AgentReply(request.request_id, std::move(result));
    }
    case A::RequestPayload::ToolCallRequest: {
      auto p = r->value_as_ToolCallRequest();
      if (p->op_id()->size() == 0 || p->op_id()->size() > 256)
        throw Failure(FailureCode::invalid_request,
                      "A tool call needs a nonempty ID of at most 256 bytes");
      const auto id = p->conversation_id()->str(),
                 project = Text(p->project_id());
      conversations->OwnConversation(id, human);
      const auto current = conversations->GetConversation(id);
      const auto prefix = "external-" + current.project + "-helper-";
      const bool scoped = id.starts_with(prefix);
      if (scoped != (p->scope() != nullptr) ||
          (scoped && project != current.project))
        throw Failure(FailureCode::permission_denied,
                      "Invalid helper session binding");
      const auto role = scoped ? ModelRole::ScopedHelper
                        : current.role == A::ConversationRole::guide
                            ? ModelRole::Guide
                            : ModelRole::Main;
      const ToolCall requested{p->op_id()->str(), p->name()->str(),
                               p->arguments_json()->str()};
      const auto call = catalog.ResolveCall(requested, role);
      std::unique_ptr<HelperScope> boundary;
      A::HelperTaskT task;
      std::vector<std::string> completed;
      if (scoped) {
        if ((call.name != "tools" && !catalog.Allows(call.name, role)) ||
            call.name == "delegate" || call.name == "project_shell" ||
            call.name == "attached_folder_read" || call.name == "project_copy")
          throw Failure(FailureCode::permission_denied,
                        "Outside this MCP helper's scope");
        std::unique_ptr<A::HelperScopeT> lists(p->scope()->UnPack());
        task.read_cards = std::move(lists->read_cards);
        task.write_cards = std::move(lists->write_cards);
        task.run_cards = std::move(lists->run_cards);
        try {
          HelperScope::Validate(task, false);
        } catch (const std::exception& error) {
          throw Failure(FailureCode::invalid_request, error.what());
        }
        boundary = std::make_unique<HelperScope>(task);
        // Concurrent calls share ownership receipts but never a mutable scope.
        boundary->identity = "mcp-" + crypto::uuid4();
        for (const auto& receipt : conversations->State(id).receipts)
          if (receipt.state == "completed" && !receipt.error &&
              (receipt.result.contains("\"helper_run_card\"") ||
               receipt.result.contains("\"helper_project_path\"")))
            completed.push_back(receipt.result);
      }
      std::shared_ptr<std::stop_source> shell_stop;
      const auto shell_key = std::make_pair(id, call.id);
      if (call.name == "project_shell" || call.name == "project_copy" ||
          call.name == "template_add" || call.name == "template_import" ||
          call.name == "run_status" || call.name == "run" ||
          call.name == "probe") {
        if (file_calls.contains(shell_key))
          throw Failure(FailureCode::busy, "This tool call is already running");
        shell_stop = std::make_shared<std::stop_source>();
        file_calls.emplace(
            shell_key, FileCall{project.empty()
                                    ? conversations->GetConversation(id).project
                                    : project,
                                shell_stop});
      }
      lock.unlock();
      // External plugins use the same conversation cancellation and visible
      // tool history as model-issued calls.
      auto execute = [&]() -> ToolResult {
        if (!shell_stop)
          return ExecuteTool(id, project, requested, false,
                             shutdown.get_token(), scoped, boundary.get());
        struct Registration {
          ToolDispatch& tools;
          std::pair<std::string, std::string> key;
          std::shared_ptr<std::stop_source> stop;
          ~Registration() {
            std::lock_guard guard(tools.mutex);
            const auto found = tools.file_calls.find(key);
            if (found != tools.file_calls.end() && found->second.stop == stop)
              tools.file_calls.erase(found);
          }
        } registration{*this, shell_key, shell_stop};
        std::stop_callback stop(shutdown.get_token(),
                                [shell_stop] { shell_stop->request_stop(); });
        std::stop_callback disconnected(request.connection_stop, [shell_stop] {
          shell_stop->request_stop();
        });
        if (shell_stop->stop_requested()) throw Cancelled();
        auto event = [&](A::EventKind kind, const std::string& text, bool ok) {
          std::lock_guard guard(mutex);
          const auto found = file_calls.find(shell_key);
          // Deletion stops and unregisters calls under this same lock. Never
          // record their late events in a new conversation reusing the ID.
          if (found == file_calls.end() || found->second.stop != shell_stop)
            return;
          auto update = wire::Event(kind, text);
          update.id = call.id;
          update.name = call.name;
          update.input_json = call.arguments;
          update.message = text;
          update.ok = ok;
          dependencies.event(id, std::move(update));
        };
        event(A::EventKind::toolStarted, call.arguments, true);
        try {
          auto result =
              ExecuteTool(id, project, requested, false,
                          shell_stop->get_token(), scoped, boundary.get());
          event(A::EventKind::toolFinished, result.text, !result.is_error);
          return result;
        } catch (const std::exception& error) {
          event(A::EventKind::toolFinished, error.what(), false);
          throw;
        }
      };
      if (boundary)
        host.open_scope(id, project, boundary->identity, task, false,
                        completed);
      struct Close {
        ToolHost& host;
        const std::string& id;
        HelperScope* boundary;
        ~Close() {
          if (boundary) host.close_scope(id, boundary->identity);
        }
      } close{host, id, boundary.get()};
      auto result = ForModel(role, requested, execute());
      A::ToolResultT reply;
      reply.text = call.name == "project_shell" && !result.is_error
          ? FileResultForModel(result.text, kResultBytes,
                               "read the saved toolFinished event for call " +
                                   json::Quote(call.id) + " with agent_events in conversation " +
                                   json::Quote(id))
          : std::move(result.text);
      reply.is_error = result.is_error;
      for (const auto& image : result.images) {
        auto item = std::make_unique<A::ImageT>();
        item->media_type = image.media_type;
        item->data = image.data;
        reply.images.push_back(std::move(item));
      }
      return wire::AgentReply(request.request_id, std::move(reply));
    }
    default:
      throw Failure(FailureCode::invalid_request, "Unsupported tool request");
  }
}
}  // namespace tsugumi::agent
