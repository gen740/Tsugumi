#include "agent/store.hh"
#include "host/conversation_host.hh"

#include <gtest/gtest.h>

#include <algorithm>
#include <utility>

#include "../agent_fixture_server.hh"
#include "settings_values.hh"
#include "agent/helpers.hh"
#include "host/enum_names.hh"
#include "agent/presentation.hh"
#include "agent/provider.hh"
#include "agent/dispatch.hh"
#include "agent/tools.hh"
#include "agent/turns.hh"
#include "agent/wire.hh"
#include "host/decisions.hh"
#include "host/credentials.hh"
#include "host/demo_references.hh"
#include "host/failure.hh"
#include "host/settings.hh"
#include "host/store.hh"
#include "tsugumi/util/text.hh"
#include "tsugumi/util/flat_file.hh"

namespace tsugumi::test {
namespace {
auto Snapshot(std::string_view text) -> Tsugumi::Agent::ConversationT {
  namespace A = Tsugumi::Agent;
  namespace j = ::tsugumi::json;
  const auto fixture = j::Object(text);
  A::ConversationT out;
  out.id = j::Text(fixture, "id");
  out.messages = agent::wire::Messages(j::Get(fixture, "messages", "[]"));
  out.archive = agent::wire::Messages(j::Get(fixture, "archive", "[]"));
  for (const auto& raw : j::Array(j::Get(fixture, "helpers", "[]"))) {
    const auto fields = j::Object(raw);
    auto helper = std::make_unique<A::HelperT>();
    helper->call_id = j::Text(fields, "call_id");
    helper->task = j::UInt(j::Get(fields, "task"));
    helper->anchor = j::UInt(j::Get(fields, "anchor"));
    helper->spec = std::make_unique<A::HelperTaskT>(
        agent::ReadHelperTask(j::Object(j::Get(fields, "spec", "{}"))));
    helper->state = host::EnumNamed(A::EnumValuesHelperState(),
                                    A::EnumNameHelperState,
                                    j::Text(fields, "state"));
    helper->result_json = j::Get(fields, "result", "");
    helper->messages = agent::wire::Messages(j::Get(fields, "archive", "[]"));
    for (auto& message : agent::wire::Messages(j::Get(fields, "messages", "[]")))
      helper->messages.push_back(std::move(message));
    out.helpers.push_back(std::move(helper));
  }
  for (const auto& raw : j::Array(j::Get(fixture, "tools", "[]"))) {
    const auto fields = j::Object(raw);
    auto tool = std::make_unique<A::ToolRecordT>();
    tool->id = j::Text(fields, "id");
    tool->name = j::Text(fields, "name");
    tool->state = host::EnumNamed(A::EnumValuesToolState(),
                                  A::EnumNameToolState, j::Text(fields, "state"));
    tool->result_json = j::Text(fields, "result");
    tool->is_error = j::Bool(j::Get(fields, "isError"));
    out.tools.push_back(std::move(tool));
  }
  out.rows = agent::Presentation(out);
  return out;
}

namespace A = Tsugumi::Agent;
auto RunningTurn() -> agent::StoredTurn {
  agent::StoredTurn turn;
  turn.id = "turn";
  turn.digest = "digest";
  turn.state = "running";
  return turn;
}
template <class Native, class Call>
auto WithRequest(const Native& request, Call call) -> decltype(auto) {
  using Table = typename Native::TableType;
  flatbuffers::FlatBufferBuilder builder;
  builder.Finish(Table::Pack(builder, &request));
  return call(*flatbuffers::GetRoot<Table>(builder.GetBufferPointer()));
}
struct ConversationStoreTest : testing::Test {
  TemporaryDirectory directory;
  host::StateGate gate;
  host::HostStore home{directory.path};
  // The .tsugumi folders whose records the store has open, as hostd keeps
  // them from the store's reports.
  std::map<std::string, std::filesystem::path> opened;
  host::ProjectRegistry registry{
      gate, home.db,
      [this](const std::string& project) -> std::optional<std::filesystem::path> {
        if (const auto found = opened.find(project); found != opened.end())
          return found->second;
        return std::nullopt;
      }};
  std::unique_ptr<agent::ConversationStore> store;
  bool busy = false;

  ConversationStoreTest() { Open(); }
  auto Open() -> void {
    store.reset();
    opened.clear();
    auto host = host::ConversationHostFor(home.db, registry);
    host.opened = [this](const std::string& project,
                         const std::optional<std::filesystem::path>& path) {
      if (path)
        opened[project] = *path;
      else
        opened.erase(project);
    };
    store = std::make_unique<agent::ConversationStore>(
        gate, std::move(host),
        directory.path / "sessions",
        [](std::string text) { return text; },
        [this](const auto&) { return busy; });
  }
  auto Register(const std::string& project) -> std::filesystem::path {
    const auto root = directory.path / project;
    Write(root / ".tsugumi/project-id", project);
    Tsugumi::Host::EnvironmentStateT ready;
    ready.project_id = project;
    ready.project = root.string();
    ready.key = project;
    ready.endpoint = "unix:/fixture";
    registry.RegisterReady(ready);
    return root;
  }
  auto Create(const std::string& id, const std::string& project = {},
              bool human = true) -> agent::ConversationStore::Conversation {
    A::ConversationCreateRequestT request;
    request.conversation_id = id;
    request.project_id = project;
    return WithRequest(request, [&](const auto& value) {
      return store->Create(value, human);
    });
  }
};
TEST_F(ConversationStoreTest,
       NestedDelegateRecoversChildCompletedBeforeParentCheckpoint) {
  namespace H = Tsugumi::Host;
  Create("nested");
  ModelServer model;
  host::Credentials credentials{gate, home.db, {}};
  host::Settings settings(directory.path, credentials, nullptr);
  // The fixture provider is this case's model server.
  const auto port = SettingBytes(std::to_string(model.Port()));
  home.db
      .prepare(
          "INSERT OR REPLACE INTO setting_values "
          "VALUES('','agent.fixturePort',?)")
      .bind_blob(1, {reinterpret_cast<const char*>(port.data()), port.size()})
      .run();
  auto providers = host::ProviderHostFor(home.db, settings);
  host::ConfigureProvider(home.db, "nested",
                          {.profile = "desktop",
                           .provider_id = Tsugumi::Service::ProviderId::fixture,
                           .model = "fixture"});
  bool stopping = false;
  std::stop_source shutdown;
  host::Decisions decisions(gate, home.db, registry, stopping,
                            {[](const auto&, const auto&) {}});
  agent::Turns::Dependencies turn_dependencies;
  turn_dependencies.scrub = [](std::string text) { return text; };
  turn_dependencies.event = [](const auto&, const auto&) {};
  agent::Turns turns(gate, host::TurnHostFor(home.db), *store, providers,
                     shutdown, stopping, std::move(turn_dependencies));
  host::DemoReferences demos(directory.path / "demos");
  std::unique_ptr<agent::Helpers> helpers;
  bool interrupt = true;
  size_t children_started = 0;
  agent::ToolDispatch::Dependencies dependencies;
  dependencies.scrub = [](std::string text) { return text; };
  dependencies.event = [](const auto&, const auto&) {};
  dependencies.run_helper = [&](const auto& conversation, const auto& call,
                                size_t task, const auto& spec,
                                std::stop_token stop, bool direct) {
    ++children_started;
    const auto result =
        helpers->RunHelper(conversation, call, task, spec, stop, direct);
    // Inject the interruption at the exact durability boundary: the real
    // child's result is committed, but ExecuteTool has not returned it to the
    // parent's Runtime, so no tool_result can have been checkpointed there.
    if (std::exchange(interrupt, false)) throw agent::Cancelled();
    return result;
  };
  agent::Tools executor(gate, home.db, settings, demos, shutdown, decisions,
                        {});
  agent::ToolDispatch tools(gate, *store, turns, shutdown,
                            host::ToolHostFor(home.db, executor),
                            std::move(dependencies));
  helpers = std::make_unique<agent::Helpers>(
      gate, *store, providers, tools, turns,
      agent::Helpers::Dependencies{[](std::string text) { return text; },
                                   [] { return std::vector<std::string>{}; },
                                   [](const auto&, const auto&) {}});
  const auto parent = ::tsugumi::json::Object(
      R"({"read_cards":[],"write_cards":[],"run_cards":[],"depth":1,"count":1})");
  const auto boundary = [&] {
    auto result =
        std::make_shared<agent::HelperScope>(agent::ReadHelperTask(parent));
    result->identity = "parent-scope:";
    executor.OpenScope("nested", "", result->identity,
                    agent::ReadHelperTask(parent), false, {});
    return result;
  };
  const std::string task =
      R"({"tasks":[{"name":"child","instruction":"Return the evidence.","read_cards":[],"write_cards":[],"run_cards":[]}]})";
  model.Queue(AnthropicTool("nested-child", "delegate", task));
  model.Queue(AnthropicText("RECOVERED_CHILD_EVIDENCE"));
  auto messages = agent::ParseMessages(
      R"([{"role":"user","content":[{"type":"text","text":"Delegate and return the evidence."}]}])");
  auto config = providers.ForConversation("nested");
  const auto first =
      agent::Runtime().Run(config, "system", messages, tools.Specs(), {},
                           tools.Hooks("nested", true, boundary()));
  EXPECT_EQ(first.outcome, agent::RunOutcome::Cancelled);
  EXPECT_EQ(children_started, 1u);
  const auto saved = store->GetConversation("nested").messages;
  EXPECT_FALSE(saved.contains("tool_result"));
  ASSERT_EQ(store->State("nested").helpers.size(), 1u);
  const auto child = store->State("nested").helpers.front();
  EXPECT_EQ(child.state, "completed");
  EXPECT_TRUE(child.result.contains("RECOVERED_CHILD_EVIDENCE"));
  const auto child_call = child.parent_call;
  // Reopen the store and reconstruct the boundary as on a host restart.
  helpers.reset();
  Open();
  tools.conversations = store.get();
  turns.conversations = store.get();
  helpers = std::make_unique<agent::Helpers>(
      gate, *store, providers, tools, turns,
      agent::Helpers::Dependencies{[](std::string text) { return text; },
                                   [] { return std::vector<std::string>{}; },
                                   [](const auto&, const auto&) {}});
  messages = agent::ParseMessages(store->GetConversation("nested").messages);
  model.Queue(AnthropicTool("over-budget", "delegate", task));
  model.Queue(AnthropicText("Parent recovered and retained its count."));
  const auto retried =
      agent::Runtime().Run(config, "system", messages, tools.Specs(), {},
                           tools.Hooks("nested", true, boundary()));
  EXPECT_EQ(retried.outcome, agent::RunOutcome::Finished);
  EXPECT_EQ(children_started, 1u);
  const auto requests = model.Requests();
  ASSERT_EQ(requests.size(), 4u);
  EXPECT_TRUE(requests[2].contains("RECOVERED_CHILD_EVIDENCE"));
  EXPECT_TRUE(requests[3].contains("lifetime child count exhausted"));
  uint64_t count = 0;
  for (const auto& delegation : store->State("nested").delegations)
    count += delegation.count;
  EXPECT_EQ(count, 1u);
  const auto reconciler =
      tools.Hooks("nested", true, boundary()).reconcile_tool;
  const auto conflict = reconciler(
      {child_call, "delegate",
       R"({"tasks":[{"name":"different","instruction":"Changed.","read_cards":[],"write_cards":[],"run_cards":[]}]})"});
  ASSERT_TRUE(conflict);
  EXPECT_TRUE(conflict->is_error);
}

TEST_F(ConversationStoreTest,
       ToolFailuresOfEveryKindAreRecordedResultsAndTheTurnContinues) {
  Create("failing");
  ModelServer model;
  host::Credentials credentials{gate, home.db, {}};
  host::Settings settings(directory.path, credentials, nullptr);
  const auto port = SettingBytes(std::to_string(model.Port()));
  home.db
      .prepare(
          "INSERT OR REPLACE INTO setting_values "
          "VALUES('','agent.fixturePort',?)")
      .bind_blob(1, {reinterpret_cast<const char*>(port.data()), port.size()})
      .run();
  auto providers = host::ProviderHostFor(home.db, settings);
  host::ConfigureProvider(home.db, "failing",
                          {.profile = "desktop",
                           .provider_id = Tsugumi::Service::ProviderId::fixture,
                           .model = "fixture"});
  bool stopping = false;
  std::stop_source shutdown;
  agent::Turns::Dependencies turn_dependencies;
  turn_dependencies.scrub = [](std::string text) { return text; };
  turn_dependencies.event = [](const auto&, const auto&) {};
  agent::Turns turns(gate, host::TurnHostFor(home.db), *store, providers,
                     shutdown, stopping, std::move(turn_dependencies));
  // The host writes the call's receipt as sent and then fails internally.
  agent::ToolHost host;
  host.run_project_tool = [](const agent::ProjectToolCall& request,
                             const agent::CallRecord& record,
                             std::stop_token) -> agent::ProjectToolOutcome {
    record.put({request.call.id, "digest", "sent", "", false, "",
                "failing-" + request.call.id});
    throw host::Failure(host::FailureCode::internal_error,
                        "HOST_INVARIANT_SENTINEL");
  };
  agent::ToolDispatch::Dependencies dependencies;
  dependencies.scrub = [](std::string text) { return text; };
  dependencies.event = [](const auto&, const auto&) {};
  agent::ToolDispatch tools(gate, *store, turns, shutdown, std::move(host),
                            std::move(dependencies));
  model.Queue(AnthropicTool("inspect", "project_inspect", "{}"));
  model.Queue(AnthropicText("Reported the failure."));
  auto messages = agent::ParseMessages(
      R"([{"role":"user","content":[{"type":"text","text":"Inspect."}]}])");
  const auto result = agent::Runtime().Run(
      providers.ForConversation("failing"), "system", messages, tools.Specs(),
      {}, tools.Hooks("failing"));
  EXPECT_EQ(result.outcome, agent::RunOutcome::Finished) << result.error;
  const auto requests = model.Requests();
  ASSERT_EQ(requests.size(), 2u);
  EXPECT_TRUE(requests[1].contains("internal_error"));
  EXPECT_TRUE(requests[1].contains("HOST_INVARIANT_SENTINEL"));
  ASSERT_EQ(store->State("failing").receipts.size(), 1u);
  const auto receipt = store->State("failing").receipts.front();
  EXPECT_EQ(receipt.state, "completed");
  EXPECT_TRUE(receipt.error);
  EXPECT_TRUE(receipt.result.contains("HOST_INVARIANT_SENTINEL"));

  // A saved call without a result is reconciled with facts only.
  store->PutReceipt("failing", {"open-call", "digest", "sent", "", false, "",
                                "failing-open-call"});
  const auto reconcile = tools.Hooks("failing").reconcile_tool;
  const auto unresolved = reconcile({"open-call", "project_inspect", "{}"});
  ASSERT_TRUE(unresolved);
  EXPECT_TRUE(unresolved->is_error);
  EXPECT_EQ(unresolved->text,
            "No result was recorded for this call (op_id=failing-open-call).");
  // A saved call that names no action of its family is answered, not thrown.
  const auto unknown = reconcile(
      {"unknown-action", "tools", R"({"family":"project","action":"nothing"})"});
  ASSERT_TRUE(unknown);
  EXPECT_TRUE(unknown->is_error);
  EXPECT_TRUE(unknown->text.contains("invalid_request")) << unknown->text;
}

TEST_F(ConversationStoreTest,
       ProjectFilesKeepTheirLocksAndRecoverySeparateFromHome) {
  std::lock_guard lock(gate.mutex);
  const auto root = Register("project");
  Create("home");
  Create("local", "project");
  EXPECT_EQ(opened.at("project"),
            std::filesystem::canonical(root) / ".tsugumi");
  EXPECT_TRUE(std::filesystem::exists(directory.path / "sessions/home.jsonl"));
  EXPECT_FALSE(std::filesystem::exists(directory.path / "sessions/local.jsonl"));
  EXPECT_TRUE(
      std::filesystem::exists(root / ".tsugumi/sessions/local.jsonl"));
  EXPECT_FALSE(fs::FileLock::try_acquire(root / ".tsugumi/agent.lock"));
  for (const auto* id : {"home", "local"})
    store->PutTurn(id, RunningTurn());
  store.reset();
  {
    auto released = fs::FileLock::try_acquire(root / ".tsugumi/agent.lock");
    ASSERT_TRUE(released);
  }
  Open();
  for (const auto* id : {"home", "local"}) {
    const auto* turn = store->State(id).Turn("turn");
    ASSERT_TRUE(turn);
    EXPECT_EQ(turn->state, "interrupted");
  }
}

TEST_F(ConversationStoreTest, AConversationIsOneReadableAppendOnlyFile) {
  std::lock_guard lock(gate.mutex);
  Create("readable");
  agent::ContentBlock text;
  text.text = "first";
  std::vector<agent::Message> messages{
      {"user", {text}, {}, {}, agent::ProviderAPI::AnthropicMessages}};
  store->SaveMessages("readable", messages);
  text.text = "second";
  messages.push_back(
      {"assistant", {text}, {}, {}, agent::ProviderAPI::AnthropicMessages});
  store->SaveMessages("readable", messages);
  const auto path = directory.path / "sessions/readable.jsonl";
  const auto lines = Read(path);
  // The second checkpoint appends only the new message.
  EXPECT_EQ(std::ranges::count(lines, '\n'), 3);
  EXPECT_EQ(lines.find("\"first\""), lines.rfind("\"first\""));
  // A batch is one line; an unfinished last line is cut off on reopening.
  {
    agent::ConversationStore::Batch batch(*store, "readable");
    store->SetTitle("readable", "Title");
    store->SetContext("readable", R"({"tokens":3})");
    batch.Commit();
  }
  EXPECT_EQ(std::ranges::count(Read(path), '\n'), 4);
  {
    agent::ConversationStore::Batch batch(*store, "readable");
    store->SetTitle("readable", "Never written");
  }
  EXPECT_EQ(store->State("readable").title, "Title");
  Write(path, Read(path) + R"({"type":"title","title":"torn)");
  Open();
  EXPECT_EQ(store->State("readable").title, "Title");
  EXPECT_EQ(store->State("readable").context, R"({"tokens":3})");
  EXPECT_EQ(agent::ParseMessages(store->State("readable").messages).size(), 2u);
  EXPECT_EQ(Read(path).back(), '\n');
  // A damaged complete line is reported, never skipped.
  Write(path, Read(path) + "not json\n");
  Open();
  EXPECT_THROW(store->State("readable"), host::Failure);
}
TEST_F(ConversationStoreTest, IncrementalEventsCopyOnlyChangedRows) {
  std::lock_guard lock(gate.mutex);
  const auto id = Create("long-chat").id;
  constexpr size_t kHistoryRows = 1500;
  agent::ContentBlock text;
  text.text = "Saved message";
  const std::vector<agent::Message> messages(
      kHistoryRows,
      {"user", {text}, {}, {}, agent::ProviderAPI::AnthropicMessages});
  store->SaveMessages(id, messages);
  auto snapshot = [&] {
    return store->ConversationData(store->GetConversation(id));
  };
  ASSERT_EQ(snapshot().rows.size(), kHistoryRows);
  A::EventsRequestT request;
  request.conversation_id = id;
  request.limit = 1;
  auto read = [&] {
    return WithRequest(
        request, [&](const auto& event) { return store->Events(event, true); });
  };
  store->RecordEvent(id, agent::wire::Event(A::EventKind::text, "one"));
  auto page = read();
  ASSERT_TRUE(page.presentation);
  EXPECT_FALSE(page.presentation->reset);
  EXPECT_EQ(page.presentation->row_count, kHistoryRows + 1);
  ASSERT_EQ(page.presentation->rows.size(), 1u);
  EXPECT_EQ(page.presentation->rows[0]->index, kHistoryRows);
  EXPECT_EQ(page.presentation->rows[0]->row->text, "one");

  request.after_seq = page.next_seq;
  busy = true;
  EXPECT_THROW(store->Delete(id), host::Failure);
  store->RecordEvent(id, agent::wire::Event(A::EventKind::text, " two"));
  store->RecordEvent(id, agent::wire::Event(A::EventKind::text, " three"));
  page = read();
  ASSERT_TRUE(page.presentation);
  EXPECT_FALSE(page.presentation->reset);
  ASSERT_EQ(page.presentation->rows.size(), 1u);
  EXPECT_EQ(page.presentation->rows[0]->row->text, "one two three");
  EXPECT_GT(page.presentation->seq, page.next_seq);
  request.after_seq = page.next_seq;
  page = read();
  ASSERT_TRUE(page.presentation);
  EXPECT_EQ(page.presentation->rows.size(), 1u);

  request.after_seq = page.next_seq;
  store->RecordEvent(id, agent::wire::Event(A::EventKind::discardText));
  page = read();
  ASSERT_TRUE(page.presentation);
  EXPECT_EQ(page.presentation->row_count, kHistoryRows);
  EXPECT_TRUE(page.presentation->rows.empty());
  request.after_seq = page.next_seq;
  EXPECT_FALSE(read().presentation);

  Open();
  request.after_seq = 0;
  auto recovery = read();
  ASSERT_TRUE(recovery.presentation);
  EXPECT_TRUE(recovery.presentation->reset);
  EXPECT_EQ(recovery.presentation->rows.size(), kHistoryRows);
}

TEST_F(ConversationStoreTest, TurnPreparationLoadsExclusionsWithoutTheGate) {
  const auto project = Register("project");
  Create("conversation", "project");
  home.db.exec(
      "INSERT INTO folders VALUES('a','project','/folder-a','a'),"
      "('b','project','/folder-b','b')");
  host::Credentials credentials{gate, home.db, {}};
  host::Settings settings(directory.path, credentials);
  auto providers = host::ProviderHostFor(home.db, settings);
  std::stop_source stop;
  bool stopping = false;
  int inspections = 0;
  agent::Turns::Dependencies dependencies;
  dependencies.exclusions = [&](const auto&, auto) {
    ++inspections;
    std::jthread other([&] {
      std::unique_lock lock(gate.mutex, std::try_to_lock);
      EXPECT_TRUE(lock.owns_lock());
    });
    return host::AgentExclude(project, R"({"agentExclude":[]})");
  };
  agent::Turns turns(gate, host::TurnHostFor(home.db), *store, providers, stop,
                     stopping, std::move(dependencies));
  A::ConversationSendRequestT request;
  request.conversation_id = "conversation";
  request.turn_id = "prepare-fixture";
  request.text = "Read folders";
  request.attached_resources = {"a", "b"};
  const auto block = WithRequest(request, [&](const auto& value) {
    return turns.PrepareSend(&value, stop.get_token());
  });
  EXPECT_EQ(inspections, 1);
  EXPECT_EQ(block.resource_ids, request.attached_resources);
  EXPECT_TRUE(block.text.contains("/folder-a"));
  EXPECT_TRUE(block.text.contains("/folder-b"));
}

TEST_F(ConversationStoreTest,
       ArchivesResourcesAndEventsKeepHistoryAuthorization) {
  std::lock_guard lock(gate.mutex);
  Register("project");
  Create("external", "project", false);
  Create("owned", "project", true);
  agent::ContentBlock content;
  content.text = "Archived needle";
  content.resource_ids = {"project"};
  store->SaveMessages(
      "external",
      {{"user", {content}, {}, {}, agent::ProviderAPI::AnthropicMessages}});
  store->SaveMessages("external", {});
  EXPECT_EQ(store->Resources("external"), std::vector<std::string>{"project"});
  store->RecordEvent("external", agent::wire::Event(A::EventKind::finished));
  store->RecordEvent("external", agent::wire::Event(A::EventKind::finished));
  A::EventsRequestT events;
  events.conversation_id = "external";
  events.limit = 0;
  busy = true;
  const auto page = WithRequest(
      events, [&](const auto& value) { return store->Events(value, false); });
  EXPECT_EQ(page.events.size(), 1);
  EXPECT_TRUE(page.busy);
  EXPECT_GT(page.next_seq, 0);
  // A full page of newer human conversations must not hide external ones.
  const auto sessions =
      std::filesystem::path(registry.Location("project").value()) /
      ".tsugumi/sessions";
  for (int i = 1; i <= 500; ++i) {
    const auto id = "user-" + std::to_string(i);
    Write(sessions / (id + ".jsonl"),
          R"({"created":)" + std::to_string(store->State("external").updated + 1) +
              R"(,"id":")" + id +
              R"(","owner":"user","project":"project","role":"worker","type":"conversation"})" +
              "\n");
  }
  Open();
  A::ConversationListRequestT list;
  EXPECT_EQ(
      WithRequest(list,
                  [&](const auto& value) { return store->List(value, false); })
          .conversations.size(),
      1);
  EXPECT_THROW(store->OwnConversation("owned", false), host::Failure);
}
TEST_F(ConversationStoreTest,
       EqualCountAndGrowingReplacementsArchiveEveryOriginal) {
  Create("conversation");
  agent::ContentBlock first;
  first.text = "original request";
  agent::ContentBlock result;
  result.type = "tool_result";
  result.id = "call";
  result.text = "FULL_RESULT_BEFORE_SHORTENING";
  std::vector<agent::Message> messages{
      {"user", {first}, {}, {}, agent::ProviderAPI::AnthropicMessages},
      {"user", {result}, {}, {}, agent::ProviderAPI::AnthropicMessages}};
  store->SaveMessages("conversation", messages);
  messages.back().content[0].text = "shortened";
  store->SaveMessages("conversation", messages);  // Same message count.
  auto summary = messages.front();
  summary.content[0].text = "summary";
  summary.context_summary = true;
  messages.front() = summary;
  first.text = "next request";
  messages.push_back(
      {"user", {first}, {}, {}, agent::ProviderAPI::AnthropicMessages});
  store->SaveMessages("conversation", messages);  // Count increased.
  const auto human =
      store->ConversationData(store->GetConversation("conversation"));
  for (const auto* text : {"FULL_RESULT_BEFORE_SHORTENING", "original request"})
    EXPECT_TRUE(std::ranges::any_of(human.archive, [&](const auto& m) {
      return m->content_json.contains(text);
    }));
  const auto& archives = store->State("conversation").archives;
  ASSERT_EQ(archives.size(), 2u);
  EXPECT_EQ(agent::ParseMessages(archives[0]).at(0).content[0].text,
            "FULL_RESULT_BEFORE_SHORTENING");
  EXPECT_EQ(agent::ParseMessages(archives[1]).at(0).content[0].text,
            "original request");
  // Replaying the file archives the same originals.
  Open();
  EXPECT_EQ(store->State("conversation").archives.size(), 2u);
}

TEST_F(ConversationStoreTest,
       RepeatedAssistantAnswersKeepTheExactVisibleOrder) {
  Create("repeated");
  std::vector<agent::Message> original;
  for (int i = 0; i < 4; ++i) {
    agent::ContentBlock user;
    user.text = "hello " + std::to_string(i);
    agent::ContentBlock answer;
    answer.text = "the same assistant answer";
    original.push_back(
        {"user", {user}, {}, {}, agent::ProviderAPI::AnthropicMessages});
    original.push_back(
        {"assistant", {answer}, {}, {}, agent::ProviderAPI::AnthropicMessages});
  }
  store->SaveMessages("repeated", original);
  agent::ContentBlock summary;
  summary.text = "internal handoff";
  std::vector<agent::Message> compacted{
      {"user", {summary}, {}, {}, agent::ProviderAPI::AnthropicMessages}};
  compacted.front().context_summary = true;
  compacted.insert(compacted.end(), original.begin() + 4, original.end());
  store->SaveMessages("repeated", compacted);
  std::vector<agent::Message> visible;
  for (const auto& archived : store->State("repeated").archives) {
    const auto messages = agent::ParseMessages(archived);
    visible.insert(visible.end(), messages.begin(), messages.end());
  }
  for (const auto& message :
       agent::ParseMessages(store->GetConversation("repeated").messages))
    if (!message.context_summary) visible.push_back(message);
  EXPECT_EQ(agent::SerializeMessages(visible),
            agent::SerializeMessages(original));
  EXPECT_EQ(visible.size(), 8u);
}

TEST_F(ConversationStoreTest, AppendingToolBlocksDoesNotDuplicateHistory) {
  Create("conversation");
  agent::ContentBlock block;
  block.type = "tool_result";
  block.id = "one";
  block.text = "first result";
  std::vector<agent::Message> messages{
      {"user", {block}, {}, {}, agent::ProviderAPI::AnthropicMessages}};
  store->SaveMessages("conversation", messages);
  block.id = "two";
  messages.back().content.push_back(block);
  store->SaveMessages("conversation", messages);
  store->SaveMessages("conversation", messages);
  EXPECT_TRUE(store->State("conversation").archives.empty());
  // A failed replacement cannot erase the original or leave a partial archive.
  const auto path = directory.path / "sessions/conversation.jsonl";
  std::filesystem::permissions(path, std::filesystem::perms::owner_read);
  EXPECT_THROW(store->SaveMessages("conversation", {}), std::exception);
  std::filesystem::permissions(path, std::filesystem::perms::owner_read |
                                         std::filesystem::perms::owner_write);
  EXPECT_EQ(
      agent::ParseMessages(store->GetConversation("conversation").messages)
          .size(),
      1u);
  EXPECT_TRUE(store->State("conversation").archives.empty());
}

TEST_F(ConversationStoreTest,
       KnownConversationsRemainReadableWhileAnotherProjectIsLocked) {
  std::lock_guard lock(gate.mutex);
  Register("known");
  const auto other = Register("other");
  Create("conversation", "known");
  Create("unrelated", "other");
  store.reset();
  auto other_lock = fs::FileLock::try_acquire(other / ".tsugumi/agent.lock");
  ASSERT_TRUE(other_lock);
  Open();
  EXPECT_EQ(store->GetConversation("conversation").project, "known");
  EXPECT_TRUE(opened.contains("known"));
  A::ConversationListRequestT list;
  EXPECT_EQ(
      WithRequest(list,
                  [&](const auto& value) { return store->List(value, true); })
          .conversations.size(),
      1u);
  EXPECT_EQ(Create("new", "known").project, "known");
  EXPECT_EQ(Create("home-new").project, "");
}
TEST_F(ConversationStoreTest,
       ProjectStateLinksAndForeignConversationIdentitiesStayRejected) {
  std::lock_guard lock(gate.mutex);
  const auto root = Register("project");
  const auto outside = directory.path / "outside";
  Write(outside / "project-id", "project");
  std::filesystem::remove_all(root / ".tsugumi");
  std::filesystem::create_directory_symlink(outside, root / ".tsugumi");
  try {
    Create("linked", "project");
    FAIL() << "A linked state folder was accepted";
  } catch (const host::Failure& error) {
    EXPECT_EQ(error.code, Tsugumi::Service::FailureCode::invalid_request);
  }
  std::filesystem::remove(root / ".tsugumi");
  Write(root / ".tsugumi/project-id", "project");
  Create("conversation", "project");
  store.reset();
  home.db.exec("INSERT INTO project_paths VALUES('foreign','" + root.string() +
               "')");
  Open();
  try {
    A::ConversationListRequestT list;
    list.project_id = "foreign";
    WithRequest(list, [&](const auto& value) { return store->List(value, true); });
    FAIL() << "A foreign project's conversation records were accepted";
  } catch (const host::Failure& error) {
    EXPECT_EQ(error.code,
              Tsugumi::Service::FailureCode::conversation_identity_mismatch);
  }
}
TEST_F(ConversationStoreTest,
       ForeignRecordsAreReportedOnlyForTheirProjectAndNeverRecovered) {
  Register("broken");
  Register("healthy");
  Create("foreign", "broken");
  store->PutTurn("foreign", RunningTurn());
  store.reset();
  const auto broken = directory.path / "broken/.tsugumi/sessions/foreign.jsonl";
  auto lines = Read(broken);
  lines.replace(lines.find(R"("project":"broken")"), 18,
                R"("project":"old-identity")");
  Write(broken, lines);
  Open();
  // A scoped creation must not even try to open the broken database.
  EXPECT_EQ(Create("new", "healthy").project, "healthy");
  EXPECT_FALSE(opened.contains("broken"));
  A::ConversationListRequestT list;
  list.project_id = "healthy";
  EXPECT_EQ(
      WithRequest(
          list, [&](const auto& request) { return store->List(request, true); })
          .conversations.size(),
      1u);
  Open();
  EXPECT_EQ(store->GetConversation("new").project, "healthy");
  EXPECT_FALSE(opened.contains("broken"));
  list.project_id = "broken";
  try {
    WithRequest(
        list, [&](const auto& request) { return store->List(request, true); });
    FAIL() << "Foreign records were accepted";
  } catch (const host::Failure& error) {
    EXPECT_EQ(error.code,
              Tsugumi::Service::FailureCode::conversation_identity_mismatch);
  }
  // The foreign records are left as they were: their turn is not repaired.
  EXPECT_EQ(Read(broken), lines);
}

TEST_F(ConversationStoreTest,
       RoutingSurvivesRestartWithoutOpeningOtherProjects) {
  Register("first");
  Register("second");
  Create("fixed-id", "first");
  Open();
  EXPECT_THROW(Create("fixed-id", "second"), host::Failure);
  EXPECT_FALSE(opened.contains("second"));
  EXPECT_EQ(store->GetConversation("fixed-id").project, "first");
  EXPECT_FALSE(opened.contains("second"));
}

TEST_F(ConversationStoreTest, RecreatedFolderReplacesEvenAnOpenedIdentity) {
  const auto root = Register("old");
  Create("old-record", "old");
  // Reproduce replacing .tsugumi while the host still holds its old handle.
  std::filesystem::rename(root / ".tsugumi", root / "saved-state");
  Write(root / ".tsugumi/project-id", "new");
  EXPECT_NO_THROW(store->GetConversation("old-record"));
  Tsugumi::Host::EnvironmentStateT ready;
  ready.project = root.string();
  ready.project_id = "new";
  ready.key = "new";
  ready.endpoint = "unix:/new";
  registry.RegisterReady(ready);
  EXPECT_EQ(registry.Locations(), std::vector<std::string>{"new"});
  EXPECT_THROW(registry.Lookup("old"), host::Failure);
  EXPECT_EQ(Create("new-record", "new").project, "new");
  EXPECT_TRUE(
      std::filesystem::exists(root / "saved-state/sessions/old-record.jsonl"));
}

TEST_F(ConversationStoreTest,
       DeletionRemovesConversationProvidersAndDecisions) {
  std::lock_guard lock(gate.mutex);
  Register("project");
  Create("conversation", "project");
  home.db.exec(
      "INSERT INTO decisions VALUES('decision','project','conversation',"
      "'call','digest','preview','pending')");
  home.db.prepare("INSERT INTO providers VALUES('conversation',?)")
      .bind_blob(1, flat::encode<Tsugumi::Service::ProviderSelection>({.profile = "desktop"})).run();
  store->RecordEvent("conversation", agent::wire::Event(A::EventKind::finished));
  EXPECT_EQ(store->NextCall("conversation", "scope"), 1);
  const auto sessions =
      std::filesystem::path(registry.Location("project").value()) /
      ".tsugumi/sessions";
  std::filesystem::permissions(sessions, std::filesystem::perms::owner_read |
                                             std::filesystem::perms::owner_exec);
  EXPECT_THROW(store->Delete("conversation"), host::Failure);
  std::filesystem::permissions(sessions, std::filesystem::perms::owner_all);
  auto provider = home.db.prepare(
      "SELECT 1 FROM providers WHERE conversation='conversation'");
  EXPECT_FALSE(provider.step());
  EXPECT_EQ(store->GetConversation("conversation").project, "project");
  EXPECT_EQ(store->LastEventSeq("conversation"), 1u);
  busy = true;
  EXPECT_THROW(store->Delete("conversation"), host::Failure);
  busy = false;
  EXPECT_NO_THROW(store->Delete("conversation"));
  EXPECT_THROW(store->GetConversation("conversation"), host::Failure);
  EXPECT_FALSE(std::filesystem::exists(sessions / "conversation.jsonl"));
}
TEST(AgentPresentation, AFailedHelperMarksItsStepFailed) {
  const auto snapshot = Snapshot(R"({"id":"s","messages":[
    {"role":"assistant","content":[{"type":"tool_use","id":"delegate","name":"delegate","input":"{}"}]},
    {"role":"user","content":[{"type":"tool_result","tool_use_id":"delegate","content":"One helper failed."}]}],
    "helpers":[{"call_id":"delegate","task":0,"spec":{"name":"Read"},"state":"completed","result":{"error":"Read failed"}}]})");
  ASSERT_EQ(snapshot.rows.size(), 1u);
  EXPECT_EQ(snapshot.rows.front()->failed, 1u);
  EXPECT_EQ(snapshot.rows.front()->state, Tsugumi::Agent::ChatRowState::failed);
}
TEST(AgentPresentation, GroupsRetriesAndKeepsTasksAndApprovalsAtTheirCall) {
  const auto conversation = Snapshot(R"({"id":"s","archive":[],"messages":[
    {"role":"user","content":[{"type":"text","text":"Copy the pipelines"}]},
    {"role":"assistant","content":[{"type":"tool_use","id":"bad","name":"project_file_read","input":"{\"path\":\"a\"}"}]},
    {"role":"user","content":[{"type":"tool_result","tool_use_id":"bad","is_error":true,"content":"missing"}]},
    {"role":"assistant","content":[{"type":"tool_use","id":"retry","name":"project_file_read","input":"{\"path\":\"a\"}"},{"type":"tool_use","id":"delegate","name":"delegate","input":"{}"}]},
    {"role":"user","content":[{"type":"tool_result","tool_use_id":"retry","is_error":false,"content":"found"}]},
    {"role":"assistant","content":[{"type":"text","text":"Later answer"}]}],
    "tools":[{"id":"approval:retry","name":"operation_approval","state":"completed","result":"Approved","isError":false}],
    "helpers":[{"call_id":"delegate","task":0,"spec":{"name":"Copy pipeline","instruction":"Internal instructions","read_cards":["a","b"],"write_cards":["a","b"],"run_cards":[]},"state":"completed","messages":[{"role":"user","content":[{"type":"text","text":"Private prompt and scope"}]},{"role":"assistant","content":[{"type":"tool_use","id":"h","name":"project_file_read","input":"{}"}]},{"role":"user","content":[{"type":"tool_result","tool_use_id":"h","content":"read"}]},{"role":"assistant","content":[{"type":"text","text":"Copied both"}]}]}]})");
  ASSERT_EQ(conversation.rows.size(), 3u);
  const auto& step = *conversation.rows[1];
  EXPECT_EQ(step.kind, Tsugumi::Agent::ChatRowKind::step);
  EXPECT_EQ(step.recovered, 1u);
  EXPECT_EQ(step.failed, 0u);
  ASSERT_EQ(step.children.size(), 5u);
  EXPECT_EQ(step.children[0]->state, Tsugumi::Agent::ChatRowState::recovered);
  EXPECT_EQ(step.children[2]->name, "operation_approval");
  const auto& helper = *step.children[4];
  EXPECT_EQ(helper.kind, Tsugumi::Agent::ChatRowKind::helper);
  EXPECT_EQ(helper.name, "Copy pipeline");
  EXPECT_EQ(helper.instruction, "Internal instructions");
  EXPECT_EQ(helper.text, "Copied both");
  ASSERT_NE(helper.scope, nullptr);
  ASSERT_EQ(helper.children.size(), 2u);
  EXPECT_EQ(helper.children[0]->kind, Tsugumi::Agent::ChatRowKind::step);
  EXPECT_EQ(conversation.rows[2]->text, "Later answer");
  conversation.helpers.front()->result_json =
      R"({"error":"Provider unavailable"})";
  const auto failed = agent::Presentation(conversation);
  EXPECT_EQ(failed[1]->failed, 1u);
  EXPECT_EQ(failed[1]->children[4]->state, Tsugumi::Agent::ChatRowState::failed);
}
TEST(AgentPresentation, SaveRetryMatchesChangedTargetsAcrossNewRevisions) {
  const auto conversation = Snapshot(R"({"id":"s","messages":[
    {"role":"assistant","content":[{"type":"tool_use","id":"a","name":"project_save","input":"{\"base_rev\":1,\"changes\":[{\"value_type\":\"WriteFile\",\"value\":{\"path\":\"definitions/a/src/main.py\",\"bytes\":\"bad\"}}]}"}]},
    {"role":"user","content":[{"type":"tool_result","tool_use_id":"a","is_error":true,"content":"save failed"}]},
    {"role":"assistant","content":[{"type":"tool_use","id":"b","name":"project_save","input":"{\"base_rev\":2,\"changes\":[{\"value_type\":\"WriteFile\",\"value\":{\"path\":\"definitions/a/src/main.py\",\"bytes\":\"fixed\"}}]}"}]},
    {"role":"user","content":[{"type":"tool_result","tool_use_id":"b","content":"saved"}]}]})");
  ASSERT_EQ(conversation.rows.size(), 1u);
  EXPECT_EQ(conversation.rows[0]->recovered, 1u);
  EXPECT_EQ(conversation.rows[0]->failed, 0u);
  ASSERT_FALSE(conversation.rows[0]->children[1]->links.empty());
  EXPECT_EQ(conversation.rows[0]->children[1]->links[0]->url, "card:a");
}
TEST(AgentPresentation, FailedToolsHaveReadableSummariesAndSeparateRawDetails) {
  for (const auto& name :
       {"project_file_read", "run", "project_save", "project_shell"}) {
    const auto arguments = ::tsugumi::json::Encode(::tsugumi::json::Members{
        {"path", ::tsugumi::json::Quote("definitions/share/_outputs.fbs")}});
    const auto raw = ::tsugumi::json::Encode(::tsugumi::json::Members{
        {"reply", "\"Failure\""},
        {"value",
         R"({"kind":"not_found","args":[{"key":"path","value":"definitions/share/_outputs.fbs"}],"diagnostic":"DIAGNOSTIC_SENTINEL\nsecond line","current_rev":null})"}});
    A::ConversationT conversation;
    auto call = std::make_unique<A::ModelMessageT>();
    call->role = A::Role::assistant;
    call->content_json = ::tsugumi::json::Encode(std::vector<std::string>{
        ::tsugumi::json::Encode(::tsugumi::json::Members{
            {"type", "\"tool_use\""},
            {"id", "\"bad\""},
            {"name", ::tsugumi::json::Quote(name)},
            {"input", ::tsugumi::json::Quote(arguments)}})});
    conversation.archive.push_back(std::move(call));
    auto result = std::make_unique<A::ModelMessageT>();
    result->role = A::Role::user;
    result->content_json = ::tsugumi::json::Encode(std::vector<std::string>{
        ::tsugumi::json::Encode(::tsugumi::json::Members{
            {"type", "\"tool_result\""},
            {"tool_use_id", "\"bad\""},
            {"is_error", "true"},
            {"content", ::tsugumi::json::Quote(raw)}})});
    conversation.messages.push_back(std::move(result));
    const auto rows = agent::Presentation(conversation);
    ASSERT_EQ(rows.size(), 1u);
    EXPECT_EQ(rows[0]->kind, Tsugumi::Agent::ChatRowKind::step);
    EXPECT_EQ(rows[0]->failed, 1u);
    ASSERT_EQ(rows[0]->children.size(), 1u);
    const auto& row = *rows[0]->children[0];
    EXPECT_EQ(row.kind, Tsugumi::Agent::ChatRowKind::tool);
    EXPECT_EQ(row.name, name);
    EXPECT_EQ(row.state, Tsugumi::Agent::ChatRowState::failed);
    EXPECT_TRUE(row.archived);
    EXPECT_EQ(row.arguments, arguments);
    EXPECT_EQ(row.result, raw);
    for (const auto* summary : {&row.summary_ja, &row.summary_en}) {
      EXPECT_NE(summary->find(name), std::string::npos);
      EXPECT_NE(summary->find("definitions/share/_outputs.fbs"),
                std::string::npos);
      EXPECT_NE(summary->find("DIAGNOSTIC_SENTINEL"), std::string::npos);
      // Only the reason: the rest of the diagnostic stays in the result.
      EXPECT_EQ(summary->find("second line"), std::string::npos);
      EXPECT_EQ(summary->find('\n'), std::string::npos);
      EXPECT_EQ(summary->find("\"reply\""), std::string::npos);
    }
    EXPECT_EQ(JsonString(row.result, "/value/kind"), "not_found");
    EXPECT_EQ(JsonString(row.result, "/value/args/0/key"), "path");
  }
}

TEST(AgentPresentation, PlainToolErrorsKeepTheirDiagnosticInTheSummary) {
  const auto conversation = Snapshot(R"({"id":"s","messages":[
    {"role":"assistant","content":[{"type":"tool_use","id":"a","name":"delegate","input":"{}"}]},
    {"role":"user","content":[{"type":"tool_result","tool_use_id":"a","is_error":true,"content":"PLAIN_DIAGNOSTIC"}]}]})");
  const auto& row = *conversation.rows[0]->children[0];
  EXPECT_EQ(row.state, Tsugumi::Agent::ChatRowState::failed);
  EXPECT_EQ(row.result, "PLAIN_DIAGNOSTIC");
  EXPECT_TRUE(row.summary_en.contains("PLAIN_DIAGNOSTIC"));
  EXPECT_TRUE(row.summary_ja.contains("PLAIN_DIAGNOSTIC"));
}

TEST(AgentPresentation, AnEvaluationFailureShowsNixsCause) {
  // EvaluateNixResult carries its failure inside; Nix prints its trace first
  // and the cause on its last error line.
  const auto conversation = Snapshot(R"({"id":"s","messages":[
    {"role":"assistant","content":[{"type":"tool_use","id":"a","name":"evaluate_nix","input":"{\"card\":[\"chandra_fetch\"]}"}]},
    {"role":"user","content":[{"type":"tool_result","tool_use_id":"a","is_error":true,"content":"{\"reply\":\"EvaluateNixResult\",\"value\":{\"rev\":3,\"failure\":{\"kind\":\"nix_failed\",\"diagnostic\":\"error:\\n       … while fetching the input 'https://example.invalid/x'\\n\\n       error: unable to download 'https://example.invalid/x': HTTP error 404\"}}}"}]}]})");
  const auto& row = *conversation.rows[0]->children[0];
  EXPECT_EQ(row.state, Tsugumi::Agent::ChatRowState::failed);
  for (const auto* summary : {&row.summary_ja, &row.summary_en}) {
    EXPECT_TRUE(summary->contains("nix failed")) << *summary;
    EXPECT_TRUE(summary->contains(
        "error: unable to download 'https://example.invalid/x': HTTP error 404"))
        << *summary;
    EXPECT_FALSE(summary->contains("while fetching")) << *summary;
  }
}

TEST(AgentPresentation, LongToolErrorsShowAShortReason) {
  // A first line far longer than a chat line, in a script with multibyte
  // characters, after blank lines.
  std::string first;
  for (int i = 0; i < 100; ++i) first += "失敗";
  const auto conversation = Snapshot(R"({"id":"s","messages":[
    {"role":"assistant","content":[{"type":"tool_use","id":"a","name":"delegate","input":"{}"}]},
    {"role":"user","content":[{"type":"tool_result","tool_use_id":"a","is_error":true,"content":"\n  )" +
                                     first + R"(\nTRACE_LINE"}]}]})");
  const auto& row = *conversation.rows[0]->children[0];
  EXPECT_EQ(row.state, Tsugumi::Agent::ChatRowState::failed);
  EXPECT_EQ(row.result, "\n  " + first + "\nTRACE_LINE");
  for (const auto* summary : {&row.summary_ja, &row.summary_en}) {
    EXPECT_EQ(summary->find("TRACE_LINE"), std::string::npos);
    EXPECT_NE(summary->find("失敗失敗"), std::string::npos);
    EXPECT_LT(summary->size(), first.size());
    EXPECT_TRUE(::tsugumi::text::valid_utf8(*summary));
  }
}

TEST(AgentPresentation,
     DirectSkillTasksStayUnderTheirRequestAndQueuedTasksHaveNames) {
  const auto conversation = Snapshot(R"({"id":"s","messages":[
    {"role":"user","display":"$review","content":[{"type":"text","text":"internal"}]},
    {"role":"assistant","content":[{"type":"text","text":"later"}]}],
    "helpers":[{"call_id":"turn","task":0,"anchor":1,"spec":{"name":"review","instruction":"Full instructions","read_cards":["a"],"write_cards":[],"run_cards":[]},"state":"completed","messages":[{"role":"user","content":[{"type":"text","text":"internal prompt"}]},{"role":"assistant","content":[{"type":"text","text":"findings"}]}]}]})");
  ASSERT_EQ(conversation.rows.size(), 3u);
  EXPECT_EQ(conversation.rows[0]->text, "$review");
  EXPECT_EQ(conversation.rows[1]->name, "review");
  EXPECT_EQ(conversation.rows[1]->text, "findings");
  EXPECT_EQ(conversation.rows[2]->text, "later");
  const auto queued = Snapshot(
      R"({"id":"s","messages":[{"role":"assistant","content":[{"type":"tool_use","id":"delegation","name":"delegate","input":"{\"tasks\":[{\"name\":\"Queued review\",\"instruction\":\"Read a\",\"read_cards\":[\"a\"],\"write_cards\":[],\"run_cards\":[]}]}"}]}]})");
  ASSERT_EQ(queued.rows.size(), 1u);
  ASSERT_EQ(queued.rows[0]->children.size(), 2u);
  EXPECT_EQ(queued.rows[0]->children[1]->name, "Queued review");
  EXPECT_EQ(queued.rows[0]->children[1]->state, Tsugumi::Agent::ChatRowState::queued);
}
TEST(AgentPresentation, TasksOfADelegateThatEndedInAnErrorAreNotLeftQueued) {
  std::string tasks;
  for (int i = 0; i < 9; ++i)
    tasks +=
        std::string(i ? "," : "") + R"({\"name\":\"helper-)" +
        std::to_string(i) +
        R"(\",\"instruction\":\"Do a bounded task.\",\"read_cards\":[],\"write_cards\":[],\"run_cards\":[]})";
  // Refused as a whole (over the limit of eight): no task ever started.
  const auto refused = Snapshot(
      R"({"id":"s","messages":[
    {"role":"assistant","content":[{"type":"tool_use","id":"many","name":"delegate","input":"{\"tasks\":[)" +
      tasks + R"(]}"}]},
    {"role":"user","content":[{"type":"tool_result","tool_use_id":"many","is_error":true,"content":"Supply read_cards, write_cards and run_cards"}]},
    {"role":"assistant","content":[{"type":"text","text":"Refused."}]}]})");
  ASSERT_EQ(refused.rows.size(), 2u);
  const auto& step = *refused.rows[0];
  ASSERT_EQ(step.children.size(), 10u);
  EXPECT_EQ(step.children[0]->state, Tsugumi::Agent::ChatRowState::failed);
  for (size_t i = 1; i < step.children.size(); ++i) {
    EXPECT_EQ(step.children[i]->kind, Tsugumi::Agent::ChatRowKind::helper);
    EXPECT_EQ(step.children[i]->name, "helper-" + std::to_string(i - 1));
    EXPECT_EQ(step.children[i]->state, Tsugumi::Agent::ChatRowState::failed);
  }
  // One refusal is one failure, and the step is finished.
  EXPECT_EQ(step.state, Tsugumi::Agent::ChatRowState::failed);
  EXPECT_EQ(step.failed, 1u);
  // A delegate stopped after its first task: the second never started.
  const auto stopped = Snapshot(R"({"id":"s","messages":[
    {"role":"assistant","content":[{"type":"tool_use","id":"two","name":"delegate","input":"{\"tasks\":[{\"name\":\"first\",\"instruction\":\"Read a\",\"read_cards\":[],\"write_cards\":[],\"run_cards\":[]},{\"name\":\"second\",\"instruction\":\"Read b\",\"read_cards\":[],\"write_cards\":[],\"run_cards\":[]}]}"}]},
    {"role":"user","content":[{"type":"tool_result","tool_use_id":"two","is_error":true,"content":"Helpers were interrupted."}]}],
    "helpers":[{"call_id":"two","task":0,"spec":{"name":"first","instruction":"Read a","read_cards":[],"write_cards":[],"run_cards":[]},"state":"interrupted","messages":[{"role":"user","content":[{"type":"text","text":"internal"}]}]}]})");
  ASSERT_EQ(stopped.rows.size(), 1u);
  ASSERT_EQ(stopped.rows[0]->children.size(), 3u);
  EXPECT_EQ(stopped.rows[0]->children[1]->state, Tsugumi::Agent::ChatRowState::interrupted);
  EXPECT_EQ(stopped.rows[0]->children[2]->name, "second");
  EXPECT_EQ(stopped.rows[0]->children[2]->state, Tsugumi::Agent::ChatRowState::interrupted);
  EXPECT_EQ(stopped.rows[0]->state, Tsugumi::Agent::ChatRowState::failed);
}
TEST(AgentPresentation, AHelpersCompactedOperationsStayInItsSteps) {
  // The archive holds what compaction took out of the helper's context: its
  // instruction and an operation that failed. The summary is not a row.
  const auto conversation = Snapshot(R"({"id":"s","messages":[
    {"role":"assistant","content":[{"type":"tool_use","id":"delegate","name":"delegate","input":"{}"}]},
    {"role":"user","content":[{"type":"tool_result","tool_use_id":"delegate","content":"done"}]}],
    "helpers":[{"call_id":"delegate","task":0,"spec":{"name":"Long review","instruction":"Review","read_cards":[],"write_cards":[],"run_cards":[]},"state":"completed",
      "archive":[{"role":"user","content":[{"type":"text","text":"Private prompt and scope"}]},
        {"role":"assistant","content":[{"type":"tool_use","id":"early","name":"project_file_read","input":"{\"path\":\"a\"}"}]},
        {"role":"user","content":[{"type":"tool_result","tool_use_id":"early","is_error":true,"content":"early failure"}]}],
      "messages":[{"role":"user","contextSummary":true,"content":[{"type":"text","text":"Summary of the earlier conversation"}]},
        {"role":"assistant","content":[{"type":"tool_use","id":"late","name":"project_file_read","input":"{\"path\":\"b\"}"}]},
        {"role":"user","content":[{"type":"tool_result","tool_use_id":"late","content":"read b"}]},
        {"role":"assistant","content":[{"type":"text","text":"Reviewed"}]}]}]})");
  ASSERT_EQ(conversation.rows.size(), 1u);
  ASSERT_EQ(conversation.rows[0]->children.size(), 2u);
  const auto& helper = *conversation.rows[0]->children[1];
  EXPECT_EQ(helper.text, "Reviewed");
  ASSERT_EQ(helper.children.size(), 2u);
  const auto& step = *helper.children[0];
  ASSERT_EQ(step.children.size(), 2u);
  EXPECT_EQ(step.children[0]->result, "early failure");
  EXPECT_EQ(step.children[0]->state, Tsugumi::Agent::ChatRowState::failed);
  EXPECT_EQ(step.children[1]->result, "read b");
  EXPECT_EQ(step.failed, 1u);
  EXPECT_EQ(helper.failed, 1u);
  EXPECT_EQ(helper.children[1]->text, "Reviewed");
  // What moves to the archive is exactly what a compaction displaced.
  const auto message = [](std::string role, std::string type,
                          bool summary = false) {
    agent::ContentBlock block;
    block.type = std::move(type);
    block.text = "text";
    agent::Message value;
    value.role = std::move(role);
    value.content.push_back(std::move(block));
    value.context_summary = summary;
    return value;
  };
  const std::vector<agent::Message> before{
      message("user", "text", true),  message("assistant", "tool_use"),
      message("user", "tool_result"), message("assistant", "tool_use"),
      message("user", "tool_result"), message("assistant", "tool_use"),
      message("user", "tool_result")};
  const std::vector<agent::Message> after{
      message("user", "text", true), message("assistant", "tool_use"),
      message("user", "tool_result"), message("assistant", "tool_use"),
      message("user", "tool_result")};
  const auto displaced = agent::Helpers::Displaced(before, after);
  ASSERT_EQ(displaced.size(), 2u);
  EXPECT_EQ(displaced[0].role, "assistant");
  EXPECT_EQ(displaced[1].content[0].type, "tool_result");
  // Appending after compaction displaces nothing. A shorter replacement still
  // archives every removed original, even when it is not a compaction suffix.
  auto longer = after;
  longer.push_back(message("assistant", "text"));
  EXPECT_TRUE(agent::Helpers::Displaced(after, longer).empty());
  EXPECT_TRUE(agent::Helpers::Displaced(after, after).empty());
  auto extended = after;
  extended.back().content.push_back(message("user", "text").content.front());
  EXPECT_TRUE(agent::Helpers::Displaced(after, extended).empty());
  extended.back().content.front().images.push_back({"image/png", "data"});
  EXPECT_EQ(agent::Helpers::Displaced(after, extended).size(), 1u);
  const auto shortened =
      agent::Helpers::Displaced(before, {before.begin(), before.begin() + 4});
  ASSERT_EQ(shortened.size(), 3u);
  EXPECT_EQ(shortened[0].content[0].type, "tool_result");
  EXPECT_EQ(shortened[1].content[0].type, "tool_use");
  EXPECT_EQ(shortened[2].content[0].type, "tool_result");
}
TEST(AgentPresentation, AnotherTargetOrNewUserTurnDoesNotHideFailure) {
  const auto conversation = Snapshot(R"({"id":"s","messages":[
    {"role":"assistant","content":[{"type":"tool_use","id":"a","name":"project_file_read","input":"{\"path\":\"a\"}"}]},
    {"role":"user","content":[{"type":"tool_result","tool_use_id":"a","is_error":true,"content":"failed a"}]},
    {"role":"assistant","content":[{"type":"tool_use","id":"b","name":"project_file_read","input":"{\"path\":\"b\"}"}]},
    {"role":"user","content":[{"type":"tool_result","tool_use_id":"b","content":"ok b"}]},
    {"role":"user","content":[{"type":"text","text":"New request"}]},
    {"role":"assistant","content":[{"type":"tool_use","id":"c","name":"project_file_read","input":"{\"path\":\"a\"}"}]},
    {"role":"user","content":[{"type":"tool_result","tool_use_id":"c","content":"ok a"}]}]})");
  ASSERT_EQ(conversation.rows.size(), 3u);
  EXPECT_EQ(conversation.rows[0]->failed, 1u);
  EXPECT_EQ(conversation.rows[0]->recovered, 0u);
  EXPECT_EQ(conversation.rows[0]->children[0]->result, "failed a");
}
TEST(AgentPresentation, AReadRetryAfterAnExplanationRecoversTheOriginalStep) {
  const auto conversation = Snapshot(R"({"id":"s","messages":[
    {"role":"assistant","content":[{"type":"tool_use","id":"a","name":"project_file_read","input":"{\"path\":\"a\"}"}]},
    {"role":"user","content":[{"type":"tool_result","tool_use_id":"a","is_error":true,"content":"failed"}]},
    {"role":"assistant","content":[{"type":"text","text":"Retrying"},{"type":"tool_use","id":"b","name":"project_file_read","input":"{\"path\":\"a\"}"}]},
    {"role":"user","content":[{"type":"tool_result","tool_use_id":"b","content":"read"}]}]})");
  ASSERT_EQ(conversation.rows.size(), 3u);
  EXPECT_EQ(conversation.rows[0]->failed, 0u);
  EXPECT_EQ(conversation.rows[0]->recovered, 1u);
}
TEST(AgentPresentation,
     ExternalTasksApprovalsAndReceiptsDoNotRestoreAsAnEmptyPanel) {
  const auto task = Snapshot(
      R"({"id":"s","helpers":[{"call_id":"external","task":0,"anchor":0,"spec":{"name":"External review","instruction":"Review","read_cards":[],"write_cards":[],"run_cards":[]},"messages":[],"state":"running"}],"tools":[{"id":"approval:external","name":"operation_approval","state":"pending","result":"Awaiting approval"}]})");
  ASSERT_EQ(task.rows.size(), 2u);
  EXPECT_EQ(task.rows[0]->name, "External review");
  EXPECT_EQ(task.rows[1]->name, "operation_approval");
  const auto receipt = Snapshot(
      R"({"id":"s","tools":[{"id":"external","name":"core","state":"completed","result":"saved"}]})");
  ASSERT_EQ(receipt.rows.size(), 1u);
  ASSERT_EQ(receipt.rows[0]->children.size(), 1u);
  EXPECT_EQ(receipt.rows[0]->children[0]->result, "saved");
}
TEST(AgentPresentation, ResultsKeepTheirCallIdsAcrossTheArchiveBoundary) {
  const auto conversation =
      Snapshot(R"({"id":"s","archive":[{"role":"assistant","content":[
    {"type":"tool_use","id":"a","name":"project_file_read","input":"{\"path\":\"a\"}"},
    {"type":"tool_use","id":"b","name":"project_file_read","input":"{\"path\":\"b\"}"}]}],
    "messages":[{"role":"user","content":[{"type":"tool_result","tool_use_id":"missing","content":"ignore"},
    {"type":"tool_result","tool_use_id":"a","content":"A rejected","is_error":true},
    {"type":"tool_result","tool_use_id":"b","content":"B read"}]}]})");
  ASSERT_EQ(conversation.rows.size(), 1u);
  EXPECT_TRUE(conversation.rows[0]->archived);
  ASSERT_EQ(conversation.rows[0]->children.size(), 2u);
  EXPECT_EQ(conversation.rows[0]->children[0]->result, "A rejected");
  EXPECT_EQ(conversation.rows[0]->children[0]->state, Tsugumi::Agent::ChatRowState::failed);
  EXPECT_EQ(conversation.rows[0]->children[1]->result, "B read");
  EXPECT_EQ(conversation.rows[0]->children[1]->state, Tsugumi::Agent::ChatRowState::completed);
}
TEST(AgentPresentation,
     LinksUseTypedCardPathsRunReceiptsAndTheRequestedLogInvocation) {
  const auto conversation = Snapshot(R"({"id":"s","messages":[
    {"role":"assistant","content":[{"type":"tool_use","id":"run","name":"run","input":"{\"card\":{\"segments\":[\"outer\",\"a\"]}}"}]},
    {"role":"user","content":[{"type":"tool_result","tool_use_id":"run","content":"{\"reply\":\"RunAccepted\",\"value\":{\"run\":{\"run_id\":\"b8f65325-3c3c-4415-bd77-0bea910f4b27\"}}}"}]},
    {"role":"assistant","content":[{"type":"tool_use","id":"log","name":"log_range","input":"{\"run_id\":\"b8f65325-3c3c-4415-bd77-0bea910f4b27\",\"card\":{\"segments\":[\"outer\",\"a\"]},\"invocation\":\"2\",\"stream\":\"output\",\"offset\":\"16\"}"}]}]})");
  ASSERT_EQ(conversation.rows.size(), 1u);
  const auto& calls = conversation.rows[0]->children;
  ASSERT_EQ(calls.size(), 2u);
  std::vector<std::string> run_links, log_links;
  for (const auto& link : calls[0]->links) run_links.push_back(link->url);
  for (const auto& link : calls[1]->links) log_links.push_back(link->url);
  EXPECT_TRUE(std::ranges::contains(run_links, "card:outer/a"));
  EXPECT_TRUE(std::ranges::contains(run_links, "run:b8f65325-3c3c-4415-bd77-0bea910f4b27"));
  EXPECT_TRUE(std::ranges::contains(
      log_links, "log:b8f65325-3c3c-4415-bd77-0bea910f4b27/outer/a?invocation=2&stream=output&offset=16"));
}
TEST(AgentPresentation,
     InvalidToolArgumentsRemainVisibleInsteadOfBreakingTheSnapshot) {
  const auto conversation = Snapshot(R"({"id":"s","messages":[
    {"role":"assistant","content":[{"type":"tool_use","id":"run","name":"run","input":"{\"card\":{\"segments\":null}}"},{"type":"tool_use","id":"save","name":"project_save","input":"{\"changes\":{}}"}]},
    {"role":"user","content":[{"type":"tool_result","tool_use_id":"run","content":"Invalid Card path","is_error":true},{"type":"tool_result","tool_use_id":"save","content":"Invalid changes","is_error":true}]}]})");
  ASSERT_EQ(conversation.rows.size(), 1u);
  EXPECT_EQ(conversation.rows[0]->failed, 2u);
  ASSERT_EQ(conversation.rows[0]->children.size(), 2u);
  EXPECT_EQ(conversation.rows[0]->children[0]->result, "Invalid Card path");
  EXPECT_EQ(conversation.rows[0]->children[1]->result, "Invalid changes");
}
TEST(AgentPresentation,
     ProviderSearchSourcesStayReadableAndKeepTheirExactUrls) {
  const auto conversation = Snapshot(
      R"({"id":"s","messages":[{"role":"assistant","content":[{"type":"web_search","id":"search","query":"science","sources":[{"title":"Paper","url":"https://example.test/paper"}]}]}]})");
  ASSERT_EQ(conversation.rows.size(), 1u);
  ASSERT_EQ(conversation.rows[0]->children.size(), 1u);
  EXPECT_EQ(conversation.rows[0]->children[0]->result,
            "Paper — https://example.test/paper");
}
TEST_F(ConversationStoreTest,
       LiveProjectionKeepsStreamingTextAcrossCheckpointsAndRestore) {
  std::lock_guard lock(gate.mutex);
  Create("live");
  agent::ContentBlock question;
  question.text = "hello";
  store->SaveMessages(
      "live",
      {{"user", {question}, {}, {}, agent::ProviderAPI::AnthropicMessages}});
  store->RecordEvent("live", agent::wire::Event(A::EventKind::checkpoint));
  store->RecordEvent("live", agent::wire::Event(A::EventKind::text, "First "));
  store->RecordEvent("live", agent::wire::Event(A::EventKind::text, "answer"));
  auto snapshot = [&] {
    return store->ConversationData(store->GetConversation("live"));
  };
  ASSERT_EQ(snapshot().rows.size(), 2u);
  EXPECT_EQ(snapshot().rows[1]->text, "First answer");
  agent::ContentBlock reply;
  reply.text = "First answer";
  store->SaveMessages(
      "live",
      {{"user", {question}, {}, {}, agent::ProviderAPI::AnthropicMessages},
       {"assistant", {reply}, {}, {}, agent::ProviderAPI::AnthropicMessages}});
  store->RecordEvent("live", agent::wire::Event(A::EventKind::checkpoint));
  store->RecordEvent("live", agent::wire::Event(A::EventKind::finished));
  ASSERT_EQ(snapshot().rows.size(), 2u);
  EXPECT_EQ(snapshot().rows[1]->text, "First answer");
  Open();
  ASSERT_EQ(snapshot().rows.size(), 2u);
  EXPECT_EQ(snapshot().rows[1]->text, "First answer");
}

}  // namespace
}  // namespace tsugumi::test
