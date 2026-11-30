#include "agent/helpers.hh"

#include <algorithm>
#include <ranges>

#include "agent/context.hh"
#include "agent/helper_scope.hh"
#include "agent/providers.hh"
#include "agent/store.hh"
#include "agent/text.hh"
#include "agent/dispatch.hh"
#include "agent/wire.hh"
#include "agent/turns.hh"
#include "host/failure.hh"
#include "host/settings.hh"
#include "tsugumi/util/crypto.hh"
#include "tsugumi/util/flat_file.hh"
#include "tsugumi/util/json_object.hh"

namespace tsugumi::agent {
namespace A = Tsugumi::Agent;
using host::Failure;
using host::FailureCode;
Helpers::Helpers(host::StateGate& gate, ConversationStore& conversations,
                 Providers& providers, ToolDispatch& tools, Turns& turns,
                 Dependencies dependencies)
    : mutex(gate.mutex),
      conversations(&conversations),
      providers(&providers),
      tools(&tools),
      turns(&turns),
      dependencies(std::move(dependencies)) {}

auto Helpers::LastAnswer(const std::vector<Message>& messages) -> Message {
  for (const auto& message : messages | std::views::reverse) {
    if (message.role != "assistant") continue;
    Message answer = message;
    std::erase_if(answer.content,
                  [](const auto& block) { return block.type != "text"; });
    if (answer.content.empty()) continue;
    answer.provider_content.clear();
    return answer;
  }
  return {};
}

auto Helpers::HelperResult(const std::string& output,
                           const std::string& conversation,
                           const std::string& call, size_t task)
    -> std::string {
  const auto value = json::Object(output);
  std::string report;
  for (const auto& block :
       LastAnswer(ParseMessages(json::Get(value, "messages", "[]"))).content)
    report += block.text;
  constexpr size_t kReportBytes = 8192;
  const bool shortened = report.size() > kReportBytes;
  if (shortened) {
    const auto marker = "\n[Report clipped; open helper " + conversation + "/" +
                        call + "/" + std::to_string(task) +
                        " for the full trace.]";
    const auto room =
        kReportBytes > marker.size() ? kReportBytes - marker.size() : 0;
    size_t end = std::min(report.size(), room);
    while (end && (static_cast<unsigned char>(report[end]) & 0xc0) == 0x80)
      --end;
    report.resize(end);
    report += marker;
  }
  return json::Encode(json::Members{
      {"name", json::Get(value, "name")},
      {"shortened", shortened ? "true" : "false"},
      {"notice",
       json::Quote("Open this helper in the conversation for the full trace.")},
      {"conversation_id", json::Quote(conversation)},
      {"call_id", json::Quote(call)},
      {"task", std::to_string(task)},
      {"error", json::Quote(Excerpt(json::Text(value, "error"), 0, 1024))},
      {"report", json::Quote(report)}});
}

auto Helpers::Displaced(const std::vector<Message>& previous,
                        const std::vector<Message>& saved)
    -> std::vector<Message> {
  auto displaced = RemovedMessages(previous, saved);
  std::erase_if(displaced,
                [](const auto& message) { return message.context_summary; });
  return displaced;
}

auto Helpers::RunHelper(const std::string& conversation,
                        const std::string& parent_call, size_t index,
                        const Tsugumi::Agent::HelperTaskT& task,
                        std::stop_token stop, bool direct) -> std::string {
  const auto key = std::tuple{conversation, parent_call, index};
  std::shared_ptr<std::mutex> gate;
  {
    std::lock_guard lock(mutex);
    auto& weak = helper_gates[key];
    gate = weak.lock();
    if (!gate) {
      gate = std::make_shared<std::mutex>();
      weak = gate;
    }
  }
  struct ReleaseGate {
    Helpers& helpers;
    decltype(key)& id;
    std::shared_ptr<std::mutex>& gate;
    ~ReleaseGate() {
      std::lock_guard lock(helpers.mutex);
      gate.reset();
      const auto found = helpers.helper_gates.find(id);
      if (found != helpers.helper_gates.end() && found->second.expired())
        helpers.helper_gates.erase(found);
    }
  } release{*this, key, gate};
  std::lock_guard helper_lock(*gate);
  HelperScope::Validate(task, dependencies.allow_unscoped());
  const auto& name = task.name;
  const auto digest =
      crypto::sha256_hex(flat::encode<Tsugumi::Agent::HelperTask>(task));
  const auto scope = parent_call + "." + std::to_string(index) + ".";
  std::vector<Message> messages;
  ProviderConfig config;
  {
    std::lock_guard lock(mutex);
    if (const auto* old =
            conversations->State(conversation).Helper(parent_call, index)) {
      if (old->digest != digest)
        throw Failure(FailureCode::conflict,
                      "A helper ID was reused for different instructions");
      messages = ParseMessages(old->messages);
      if (old->state == "completed") return old->result;
    } else {
      ContentBlock instruction;
      instruction.text =
          task.instruction + "\nHelper scope: read_cards=" +
          (task.read_cards ? json::Encode(task.read_cards->cards |
                                          std::views::transform(json::Quote))
                           : "null") +
          "; write_cards=" +
          (task.write_cards ? json::Encode(task.write_cards->cards |
                                           std::views::transform(json::Quote))
                            : "null") +
          "; run_cards=" +
          (task.run_cards ? json::Encode(task.run_cards->cards |
                                         std::views::transform(json::Quote))
                          : "null") +
          ". Exact permanent Card paths; no implicit descendants. null means "
          "unscoped. Spawn capability: depth=" +
          std::to_string(task.depth.value_or(0)) +
          "; count=" + std::to_string(task.count.value_or(0)) +
          " children over your lifetime. The host enforces this capability.";
      ConversationStore::Batch tx(*conversations, conversation);
      if (direct)
        conversations->RememberResource(
            conversation, conversations->GetConversation(conversation).project);
      instruction.resource_ids = conversations->Resources(conversation);
      messages.push_back(
          {"user", {instruction}, {}, {}, ProviderAPI::AnthropicMessages});
      auto stored_task = task;
      const auto secrets = dependencies.redaction_strings();
      const auto redact = [&](std::string& text) {
        text = host::Settings::Redact(std::move(text), secrets);
      };
      for (auto field : {&stored_task.name, &stored_task.instruction,
                         &stored_task.skill_path})
        redact(*field);
      for (auto cards :
           {stored_task.read_cards.get(), stored_task.write_cards.get(),
            stored_task.run_cards.get()})
        if (cards)
          for (auto& card : cards->cards) redact(card);
      StoredHelper helper;
      helper.parent_call = parent_call;
      helper.task = index;
      helper.digest = digest;
      helper.state = "running";
      helper.spec = flat::encode<Tsugumi::Agent::HelperTask>(stored_task);
      helper.anchor = static_cast<uint64_t>(
          conversations
              ->ConversationData(conversations->GetConversation(conversation))
              .archive.size() +
          std::ranges::count_if(
              ParseMessages(
                  conversations->GetConversation(conversation).messages),
              [](const auto& message) { return !message.context_summary; }));
      conversations->PutHelper(conversation, helper);
      conversations->SaveHelperMessages(
          conversation, parent_call, index,
          dependencies.scrub(SerializeMessages(messages)));
      tx.Commit();
    }
    config = providers->ForConversation(conversation);
  }
  if (direct) dependencies.event(conversation, wire::Event(A::EventKind::helperStarted));
  const auto emit = [this, conversation, parent_call, index](
                        Tsugumi::Agent::EventT nested, std::string name = {}) {
    auto event = wire::Event(A::EventKind::helper);
    event.name = std::move(name);
    event.id = parent_call;
    event.index = index;
    event.event = std::make_unique<Tsugumi::Agent::EventT>(std::move(nested));
    dependencies.event(conversation, std::move(event));
  };
  emit(wire::Event(A::EventKind::checkpoint), name);
  // The host keeps the helper's Card scope; this copy only answers what the
  // task itself says (scoped, depth, count, child tasks).
  auto boundary = std::make_shared<HelperScope>(task, direct, scope);
  boundary->identity = scope;
  // Receipt ownership survives both interruption and transcript compaction.
  std::vector<std::string> owned_receipts;
  {
    std::lock_guard lock(mutex);
    for (const auto& receipt : conversations->State(conversation).receipts)
      if (receipt.id.starts_with(scope) && receipt.state == "completed")
        owned_receipts.push_back(receipt.result);
  }
  tools->host.open_scope(conversation, tools->ProjectOf(conversation), scope, task,
                   direct, owned_receipts);
  struct CloseScope {
    ToolDispatch& tools;
    std::string conversation, scope;
    ~CloseScope() { tools.host.close_scope(conversation, scope); }
  } close_scope{*tools, conversation, scope};
  auto hooks = tools->Hooks(conversation, true, boundary);
  const auto execute = hooks.execute_tool;
  hooks.execute_tool = [execute, scope](ToolCall call, std::stop_token token) {
    call.id = scope + call.id;
    return execute(call, token);
  };
  const auto reconcile = hooks.reconcile_tool;
  hooks.reconcile_tool = [reconcile, scope](ToolCall call) {
    call.id = scope + call.id;
    return reconcile(call);
  };
  hooks.event = [emit, name](const RuntimeEvent& event) {
    emit(wire::Event(event), name);
  };
  hooks.checkpoint = [this, conversation, parent_call, index, emit](const auto& saved) {
    std::lock_guard lock(mutex);
    ConversationStore::Batch tx(*conversations, conversation);
    for (const auto& message : saved)
      for (const auto& block : message.content)
        for (const auto& resource : block.resource_ids)
          conversations->RememberResource(conversation, resource);
    if (!conversations->State(conversation).Helper(parent_call, index))
      throw Failure(FailureCode::not_found, "Missing helper checkpoint");
    // The store archives the displaced originals with the replacement,
    // including equal-sized replacements. The result remains the helper's
    // final report.
    conversations->SaveHelperMessages(
        conversation, parent_call, index,
        dependencies.scrub(SerializeMessages(saved)));
    tx.Commit();
    emit(wire::Event(A::EventKind::checkpoint));
  };
  auto tools = this->tools->catalog.ModelSpecs(
      boundary->scoped() ? ModelRole::ScopedHelper : ModelRole::Helper,
      boundary->depth() > 0 && boundary->count() > 0);
  auto system = Turns::System();
  if (!direct) system += turns->AutomaticSkills(conversation, stop, hooks);
  const auto result = Runtime().Run(config, system, messages, tools, stop, hooks);
  std::string output;
  {
    std::lock_guard lock(mutex);
    ConversationStore::Batch transaction(*conversations, conversation);
    turns->AddUsage(conversation, result.usage);
    auto trace = messages;
    std::erase_if(trace,
                  [](const auto& message) { return message.context_summary; });
    output = json::Encode(json::Members{
        {"name", json::Quote(name)},
        {"messages", dependencies.scrub(SerializeMessages(trace))},
        {"error", json::Quote(result.error)}});
    auto ended = *conversations->State(conversation).Helper(parent_call, index);
    ended.result = output;
    ended.state = result.outcome == RunOutcome::Cancelled ? "interrupted"
                                                          : "completed";
    conversations->PutHelper(conversation, ended);
    transaction.Commit();
  }
  return output;
}

}  // namespace tsugumi::agent
