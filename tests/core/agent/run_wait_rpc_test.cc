#include "project_fixture.hh"
#include "tsugumi/util/json_object.hh"
#include "tsugumi/util/system.hh"

namespace tsugumi::test {
namespace {
auto WriteRecordedCode(const std::filesystem::path& dir) -> void {
  Write(dir / "_card.json",
        FixtureCodeCard(R"({"inputs":[{"name":"in"}],"recordIO":"on"})"));
  Write(dir / "default.nix", "{ params, inputs }: { run = null; }");
  Write(dir / "mock-build.json", R"({"product":{"runs":[],"views":[]}})");
}

TEST_F(AgentProjectFixture, UnwiredCodeStartsWithoutResolvingARecordedRun) {
  const auto root = directory.path / "project";
  WriteRecordedCode(root / "definitions/fit");
  WriteRecordedCode(root / "definitions/plot");
  StartProject(false, R"({"canvas":{"cards":[{"id":"fit"},{"id":"plot"}],"connections":[{"from":{"card":"fit","port":"out"},"to":{"card":"plot","port":"in"}}]}})");
  const auto conversation = Conversation("fresh-start");
  const auto revision = JsonString(
      JsonString(Inspect(conversation).View(), "/text"), "/value/rev");
  auto run = [&](const std::string& card, const std::string& selector,
                 const std::string& op) {
    return Tool(conversation, "run",
                "{\"base_rev\":" + Quote(revision) +
                    R"(,"mode":"experiment","wait_seconds":10,"card":)" +
                    Quote(card) + selector + "}", op);
  };
  EXPECT_EQ(run("plot", "", "needs-input").Code(), "not_found");
  for (const auto& [selector, op] : {
           std::pair{"", "no-history"},
           std::pair{R"(,"from_run":"b8f65325-3c3c-4415-bd77-0bea910f4b27","invocation":"9")", "ignore-history"}}) {
    const auto reply = run("fit", selector, op);
    ASSERT_TRUE(reply.Code().empty()) << reply.View();
    const auto result = JsonString(reply.View(), "/text");
    ASSERT_EQ(JsonString(result, "/value/run/state"), "succeeded") << result;
    EXPECT_FALSE(JsonBool(result, "/value/run/uses_partial_result")) << result;
    const auto id = JsonString(result, "/value/run/run_id");
    const auto recorded = Tool(conversation, "read",
        json::Encode(json::Members{{"path", Quote("run:" + id + "/fit#1")}}));
    ASSERT_TRUE(recorded.Code().empty()) << recorded.View();
    const auto record = JsonString(recorded.View(), "/text");
    EXPECT_EQ(JsonString(record, "/value/record/summary/run_id"), id) << record;
    EXPECT_FALSE(record.contains("\"reused_run\"")) << record;
  }
}

TEST_F(AgentProjectFixture,
       RunModesUseTheRootTriggerAndReuseOnlyInExperiment) {
  const auto root = directory.path / "project";
  Write(root / "definitions/load/_card.json",
        R"({"type":"trigger","symbol":"play.circle"})");
  WriteRecordedCode(root / "definitions/knn");
  Write(root / "definitions/nested/_card.json",
        R"({"type":"subgraph","symbol":"link"})");
  Write(root / "externals/nested/tsugumi.json",
        R"({"canvas":{"cards":[{"id":"inner_load"}],"connections":[]}})");
  Write(root / "externals/nested/definitions/inner_load/_card.json",
        R"({"type":"trigger","symbol":"play.circle"})");
  StartProject(
      false,
      R"({"nixPath": [],"canvas":{"cards":[{"id":"load"},{"id":"knn"},{"id":"nested"}],"connections":[{"from":{"card":"load","port":"out"},"to":{"card":"knn","port":"in"}}]}})");
  const auto conversation = Conversation("missing-inputs");
  const auto revision = JsonString(
      JsonString(Inspect(conversation).View(), "/text"), "/value/rev");
  auto run = [&](const std::string& mode, const std::string& id) {
    const auto reply = Tool(conversation, "run",
        "{\"base_rev\":" + Quote(revision) + ",\"mode\":" + Quote(mode) + ",\"wait_seconds\":10}", id);
    EXPECT_TRUE(reply.Code().empty()) << reply.View();
    return JsonString(reply.View(), "/text");
  };
  const auto whole = run("workflow", "trigger");
  EXPECT_EQ(JsonString(whole, "/value/run/state"), "succeeded") << whole;
  EXPECT_FALSE(JsonBool(whole, "/value/run/partial_run"));
  const auto replay = run("experiment", "reuse");
  ASSERT_EQ(JsonString(replay, "/value/run/state"), "succeeded") << replay;
  EXPECT_TRUE(JsonBool(replay, "/value/run/partial_run"));
  const auto recorded =
      Tool(conversation, "read",
           json::Encode(json::Members{
               {"path", Quote("run:" + JsonString(replay, "/value/run/run_id") +
                              "/knn#1")}}));
  const auto record = JsonString(recorded.View(), "/text");
  EXPECT_EQ(JsonString(record, "/value/record/summary/reused_run"),
            JsonString(whole, "/value/run/run_id"))
      << record;
  EXPECT_EQ(Tool(conversation, "run",
                 "{\"base_rev\":" + Quote(revision) +
                     R"(,"mode":"workflow","card":"knn"})")
                .Code(),
            "invalid_request");
  EXPECT_EQ(Tool(conversation, "run",
      "{\"base_rev\":" + Quote(revision) + R"(,"mode":"other"})").Code(), "invalid_request");
}

class AgentRunWaitFixture : public AgentProjectFixture {
 protected:
  auto Prepare() -> std::string {
    const auto dir = directory.path / "project/definitions/work";
    Write(dir / "_card.json",
          FixtureCodeCard("{\"inputs\":[{\"name\":\"go\"}],\"systems\":[" + json::Quote(native_system()) +
                          "]}"));
    Write(dir / "README.md",
          "---\ntitle: work\ndescription: Wait fixture\n---\n\nRun completion");
    Write(dir / "_outputs.fbs", "table Outputs {} root_type Outputs;");
    Write(dir / "default.nix", "{}");
    Write(dir / "mock-build.json",
          R"({"gate":"run-wait","error":"fixture completion"})");
    Write(directory.path / "project/definitions/start/_card.json", R"({"type":"trigger","symbol":"play.circle"})");
    StartProject(false, R"({"canvas":{"cards":[{"id":"start"},{"id":"work"}],"connections":[{"from":{"card":"start","port":"out"},"to":{"card":"work","port":"go"}}]}})");
    const auto conversation = Conversation("run-wait");
    return conversation;
  }

  auto StartRun(const std::string& conversation, int wait = 0,
                std::string operation = {}) -> Reply {
    const auto snapshot = Inspect(conversation).View();
    const auto revision =
        JsonString(JsonString(snapshot, "/text"), "/value/rev");
    return Tool(conversation, "run",
                "{\"base_rev\":" + Quote(revision) +
                    ",\"mode\":\"workflow\",\"wait_seconds\":" +
                    std::to_string(wait) + "}",
                operation);
  }
  auto RunId(const Reply& reply) -> std::string {
    if (!reply.Code().empty()) throw std::runtime_error(reply.View());
    return JsonString(JsonString(reply.View(), "/text"), "/value/run/run_id");
  }
  auto WaitArguments(const std::string& run, int seconds) -> std::string {
    return "{\"run_id\":" + Quote(run) +
           ",\"wait_seconds\":" + std::to_string(seconds) + "}";
  }
  auto Entered() -> void {
    const auto path = directory.path / "mock/run-wait.started";
    if (!WaitForPath(
            path, [&] { return std::filesystem::exists(path); }, project.Pid()))
      throw std::runtime_error("Project service exited: " +
                               Read(directory.path / "project.log"));
  }
  auto Release() -> void {
    Write(directory.path / "mock/run-wait.release", "ready");
  }
  auto ToolStarted(const std::string& conversation,
                   std::string_view selector = "run_status",
                   size_t required = 1) -> void {
    // External tool starts are available through the event history.
    const auto deadline = std::chrono::steady_clock::now() + 5s;
    while (true) {
      const auto reply = Events(conversation);
      const auto* events = reply.Value()->value_as_EventsPage()->events();
      size_t started = 0;
      if (events)
        for (const auto* item : *events) {
          const auto* event = item->event();
          if (event->kind() == A::EventKind::toolStarted &&
              ((event->name() && event->name()->string_view() == selector) ||
               (event->id() && event->id()->string_view() == selector)))
            ++started;
        }
      if (started >= required) return;
      if (std::chrono::steady_clock::now() >= deadline)
        throw std::runtime_error("Wait tool did not start");
      std::this_thread::sleep_for(10ms);
    }
  }
  auto Stop(const std::string& conversation) -> Reply {
    return Call(*human, A::RequestPayload::ConversationCancelRequest,
                [&](Builder& b) {
                  return A::CreateConversationCancelRequest(
                             b, b.CreateString(conversation))
                      .Union();
                });
  }
  auto PendingStatus(const std::string& conversation, const std::string& run,
                     const std::string& operation, uint64_t& request_id)
      -> std::future<client::Result> {
    return external->Call([&](uint64_t id) {
      request_id = id;
      Builder b;
      const auto value = A::CreateToolCallRequest(
          b, b.CreateString(conversation), b.CreateString(project_id),
          b.CreateString("run_status"), b.CreateString(WaitArguments(run, 300)),
          b.CreateString(operation));
      const auto request = A::CreateRequest(
          b, A::RequestPayload::ToolCallRequest, value.Union());
      A::FinishMessageBuffer(
          b, A::CreateMessage(b, id, A::Payload::Request, request.Union()));
      return client::Bytes(b.GetBufferPointer(),
                           b.GetBufferPointer() + b.GetSize());
    });
  }
  auto CancelCall(client::Connection& connection, uint64_t request_id)
      -> Reply {
    return Call(connection, A::RequestPayload::ToolCallCancelRequest,
                [&](Builder& b) {
                  return A::CreateToolCallCancelRequest(b, request_id).Union();
                });
  }
};

TEST_F(AgentRunWaitFixture,
       RequestCancellationStopsOnlyItsOwnConnectionAndCall) {
  const auto conversation = Prepare();
  const auto run = RunId(StartRun(conversation));
  Entered();
  uint64_t first_id = 0, second_id = 0;
  auto first = PendingStatus(conversation, run, "first-wait", first_id);
  auto second = PendingStatus(conversation, run, "second-wait", second_id);
  ToolStarted(conversation);
  ASSERT_TRUE(CancelCall(*human, first_id).Code().empty());
  ASSERT_TRUE(CancelCall(*external, first_id).Code().empty());
  auto reply = first.get();
  ASSERT_FALSE(reply.error) << reply.error.message;
  EXPECT_EQ((Reply{std::move(reply.bytes)}).Code(), "cancelled");
  EXPECT_TRUE(Inspect(conversation).Code().empty());
  Release();

  reply = second.get();
  ASSERT_FALSE(reply.error) << reply.error.message;
  EXPECT_TRUE((Reply{std::move(reply.bytes)}).Code().empty());
}

TEST_F(AgentRunWaitFixture, ConcurrentWaitsLeaveNormalToolsAvailable) {
  const auto conversation = Prepare();
  const auto run = RunId(StartRun(conversation));
  Entered();
  std::vector<std::future<client::Result>> waits;
  for (int i = 0; i < 6; ++i) {
    uint64_t id = 0;
    waits.push_back(PendingStatus(conversation, run,
                                  "parallel-wait-" + std::to_string(i), id));
  }
  // Occupy the dedicated wait slots before invoking an ordinary tool.
  ToolStarted(conversation, "run_status", 4);
  const auto other = Conversation("while-waiting");
  // Inspect replies through the normal RPC path while wait slots are occupied.
  EXPECT_TRUE(Inspect(other).Code().empty());
  EXPECT_TRUE(
      Tool(conversation, "run_cancel", "{\"run_id\":" + Quote(run) + "}")
          .Code()
          .empty());
  Release();
  for (auto& wait : waits) EXPECT_FALSE(wait.get().error);
}

TEST_F(AgentRunWaitFixture, DeletingAConversationStopsAndUnregistersItsWait) {
  const auto conversation = Prepare();
  const auto run = RunId(StartRun(conversation));
  Entered();
  auto pending = std::async(std::launch::async, [&] {
    return Tool(conversation, "run_status", WaitArguments(run, 300),
                "deleted-wait");
  });
  ToolStarted(conversation);
  ASSERT_TRUE(Call(*human, A::RequestPayload::ConversationDeleteRequest,
                   [&](Builder& b) {
                     return A::CreateConversationDeleteRequest(
                                b, b.CreateString(conversation))
                         .Union();
                   })
                  .Code()
                  .empty());
  EXPECT_EQ(pending.get().Code(), "cancelled");
  EXPECT_EQ(Conversation("run-wait"), conversation);
  // Reusing the deleted ID/call must not find a leaked registration or old
  // toolFinished event, and stopping a wait must leave the run active.
  EXPECT_FALSE(Events(conversation).View().contains("deleted-wait"));
  const auto current =
      Tool(conversation, "run_status", WaitArguments(run, 0), "deleted-wait");
  ASSERT_TRUE(current.Code().empty());
  EXPECT_EQ(JsonString(JsonString(current.View(), "/text"), "/value/state"),
            "preparing");
  Release();
}

TEST_F(AgentRunWaitFixture, DisconnectingStopsAndUnregistersTheExternalWait) {
  const auto conversation = Prepare();
  const auto run = RunId(StartRun(conversation));
  Entered();
  uint64_t id = 0;
  auto pending = PendingStatus(conversation, run, "disconnect-wait", id);
  ToolStarted(conversation);
  external->Close();

  EXPECT_TRUE(pending.get().error);
  // Agent tool history is queried via EventsRequest without a push event.
  const auto deadline = std::chrono::steady_clock::now() + 2s;
  while (Events(conversation, true).View().find("cancelled") ==
         std::string::npos) {
    ASSERT_LT(std::chrono::steady_clock::now(), deadline);
    std::this_thread::sleep_for(10ms);
  }
  external = Connect(false);
  const auto current = Tool(conversation, "run_status", WaitArguments(run, 0));
  ASSERT_TRUE(current.Code().empty()) << current.Code();
  EXPECT_EQ(JsonString(JsonString(current.View(), "/text"), "/value/state"),
            "preparing");
  Release();
  // Receipts survive a transport disconnect: a retry must keep the same
  // arguments, as well as the same call ID.
  const auto retried = Tool(conversation, "run_status", WaitArguments(run, 300),
                            "disconnect-wait");
  ASSERT_TRUE(retried.Code().empty()) << retried.Code();
  EXPECT_EQ(JsonString(JsonString(retried.View(), "/text"), "/wait_reason"),
            "ended");
}

TEST_F(AgentRunWaitFixture,
       StopInterruptsStartAndStatusWithoutCancellingTheRun) {
  const auto conversation = Prepare();
  auto pending = std::async(std::launch::async, [&] {
    return StartRun(conversation, 300, "start-wait");
  });
  Entered();
  const auto current = Tool(conversation, "run_status", "{}", "get-active-run");
  const auto status = JsonString(current.View(), "/text");
  EXPECT_EQ(JsonString(status, "/value/state"), "preparing");
  EXPECT_FALSE(::tsugumi::json::Object(status).contains("wait_reason"));
  const auto run = JsonString(status, "/value/run_id");
  auto status_wait = std::async(std::launch::async, [&] {
    return Tool(conversation, "run_status", WaitArguments(run, 300),
                "status-wait");
  });
  ToolStarted(conversation, "status-wait");
  ASSERT_TRUE(Stop(conversation).Code().empty());

  EXPECT_EQ(pending.get().Code(), "cancelled");
  EXPECT_EQ(status_wait.get().Code(), "cancelled");
  const auto after_stop =
      Tool(conversation, "run_status", WaitArguments(run, 0));
  const auto status_after_stop = JsonString(after_stop.View(), "/text");
  EXPECT_EQ(JsonString(status_after_stop, "/value/state"), "preparing");
  EXPECT_FALSE(
      ::tsugumi::json::Object(status_after_stop).contains("wait_reason"));
  Release();
  const auto recovered = StartRun(conversation, 300, "start-wait");
  ASSERT_TRUE(recovered.Code().empty()) << recovered.View();
  const auto recovered_text = JsonString(recovered.View(), "/text");
  EXPECT_EQ(JsonString(recovered_text, "/wait_reason"), "ended");
  EXPECT_EQ(RunId(recovered), run);
}

TEST_F(AgentRunWaitFixture,
       RunStartReturnsAtTimeoutAndCanThenBeWaitedToCompletion) {
  const auto conversation = Prepare();
  const auto started = StartRun(conversation, 1);
  ASSERT_TRUE(started.Code().empty()) << started.View();
  const auto text = JsonString(started.View(), "/text");
  EXPECT_TRUE(JsonBool(text, "/still_running"));
  EXPECT_EQ(JsonString(text, "/wait_reason"), "timeout");
  const auto run = RunId(started);
  Entered();
  auto pending = std::async(std::launch::async, [&] {
    return Tool(conversation, "run_status", WaitArguments(run, 300),
                "finish-wait");
  });
  ToolStarted(conversation, "finish-wait");
  Release();
  const auto ended = pending.get();
  ASSERT_TRUE(ended.Code().empty()) << ended.View();
  const auto final_status = JsonString(ended.View(), "/text");
  EXPECT_EQ(JsonString(final_status, "/value/state"), "failed");
  EXPECT_FALSE(JsonBool(final_status, "/still_running"));
  EXPECT_EQ(JsonString(final_status, "/wait_reason"), "ended");
}

TEST_F(AgentRunWaitFixture, CoreExitEndsTheWaitWithAClearFailure) {
  const auto conversation = Prepare();
  const auto run = RunId(StartRun(conversation));
  Entered();
  auto pending = std::async(std::launch::async, [&] {
    return Tool(conversation, "run_status", WaitArguments(run, 300));
  });
  ToolStarted(conversation);
  project.Stop(true);

  const auto reply = pending.get();
  EXPECT_EQ(reply.Code(), "unavailable");
  ASSERT_NE(reply.Failure(), nullptr);
}

TEST_F(AgentRunWaitFixture,
       ModelWaitIsOneToolCallAndDoesNotBlockOtherConversations) {
  const auto conversation = Prepare();
  const auto run = RunId(StartRun(conversation));
  Entered();
  ModelServer model;
  model.Queue(AnthropicTool("wait-model", "run_status", WaitArguments(run, 300)));
  model.Queue(AnthropicText("Run ended."));
  Configure(model);
  ASSERT_TRUE(Send(conversation, "Wait for the result.").Code().empty());
  ASSERT_TRUE(model.WaitForRequests(1));
  ToolStarted(conversation, "run_status");
  const auto other = Conversation("other-conversation");
  ASSERT_TRUE(Inspect(other).Code().empty());
  EXPECT_TRUE(JsonBool(Get(conversation).View(), "/busy"));
  EXPECT_EQ(model.Requests().size(), 1u);
  Release();
  WaitUntilIdle(conversation);
  ASSERT_EQ(model.Requests().size(), 2u);
  const auto result =
      JsonString(model.Requests()[1], "/messages/2/content/0/content");
  EXPECT_EQ(JsonString(result, "/wait_reason"), "ended");
  EXPECT_FALSE(JsonBool(result, "/still_running"));
}

TEST_F(AgentRunWaitFixture, StopInterruptsAModelWaitWithoutAnotherModelStep) {
  const auto conversation = Prepare();
  const auto run = RunId(StartRun(conversation));
  Entered();
  ModelServer model;
  model.Queue(AnthropicTool("wait-stop", "run_status", WaitArguments(run, 300)));
  Configure(model);
  ASSERT_TRUE(Send(conversation, "Wait for this run.").Code().empty());
  ASSERT_TRUE(model.WaitForRequests(1));
  ToolStarted(conversation, "run_status");
  ASSERT_TRUE(Stop(conversation).Code().empty());
  WaitUntilIdle(conversation);
  EXPECT_EQ(model.Requests().size(), 1u);
  EXPECT_TRUE(Events(conversation).View().contains("cancelled"));
  Release();
}

TEST_F(AgentRunWaitFixture,
       IdleWaitReturnsImmediatelyAndInvalidTimeoutsAreRefused) {
  const auto conversation = Prepare();
  const auto reply =
      Tool(conversation, "run_status", R"({"wait_seconds":999})");
  ASSERT_TRUE(reply.Code().empty());
  const auto text = JsonString(reply.View(), "/text");
  EXPECT_EQ(JsonString(text, "/wait_reason"), "idle");
  EXPECT_FALSE(JsonBool(text, "/still_running"));
  for (const auto* timeout : {"-1", "1.5", "\"invalid\""}) {
    EXPECT_EQ(Tool(conversation, "run_status",
                   std::string("{\"wait_seconds\":") + timeout + "}")
                  .Code(),
              "invalid_request");
  }
}

TEST_F(AgentRunWaitFixture, HelperCanStartAndWaitWithinItsRunScope) {
  const auto conversation = Prepare();
  const auto revision = JsonString(
      JsonString(Inspect(conversation).View(), "/text"), "/value/rev");
  ModelServer model;
  model.Queue(AnthropicTool(
      "helper-run", "run",
      "{\"base_rev\":" + Quote(revision) +
          ",\"mode\":\"workflow\",\"wait_seconds\":300}"));
  model.Queue(AnthropicText("The run ended."));
  Configure(model);
  auto pending = std::async(std::launch::async, [&] {
    return Tool(
        conversation, "delegate",
        R"({"tasks":[{"name":"runner","instruction":"Run work and wait for its result.","read_cards":["start","work"],"write_cards":[],"run_cards":["start","work"]}]})");
  });
  Entered();
  Release();

  const auto reply = pending.get();
  ASSERT_TRUE(reply.Code().empty()) << reply.View();
  ASSERT_EQ(model.Requests().size(), 2u);
  const auto result =
      JsonString(model.Requests()[1], "/messages/2/content/0/content");
  EXPECT_FALSE(JsonBool(model.Requests()[1], "/messages/2/content/0/is_error"));
  EXPECT_EQ(JsonString(result, "/value/run/state"), "failed");
  EXPECT_FALSE(JsonBool(result, "/still_running"));
}

class AgentRunWakeFixture : public AgentRunWaitFixture {
 protected:
  // The Agent starts the run without waiting, then ends its turn.
  auto QueueStart(ModelServer& model, const std::string& conversation,
                  bool hold_reply = false) -> void {
    const auto revision = JsonString(
        JsonString(Inspect(conversation).View(), "/text"), "/value/rev");
    model.Queue(AnthropicTool(
        "start-run", "run",
        "{\"base_rev\":" + Quote(revision) +
            ",\"mode\":\"workflow\",\"wait_seconds\":0}"));
    model.Queue(AnthropicText("Run started."), hold_reply);
  }
  auto RunEnded(const std::string& conversation) -> void {
    const auto deadline = std::chrono::steady_clock::now() + 10s;
    while (true) {
      const auto status = JsonString(
          Tool(conversation, "run_status", R"({"wait_seconds":0})").View(),
          "/text");
      const auto state = JsonString(status, "/value/state");
      if (state == "failed" || state == "succeeded") break;
      if (std::chrono::steady_clock::now() >= deadline)
        throw std::runtime_error("Run did not end: " + status);
      std::this_thread::sleep_for(20ms);
    }
  }
  static auto LastUserText(const std::string& request) -> std::string {
    const auto messages = ::tsugumi::json::Array(
        ::tsugumi::json::Get(::tsugumi::json::Object(request), "messages"));
    return ::tsugumi::json::Get(::tsugumi::json::Object(messages.back()),
                                "content");
  }
};

TEST_F(AgentRunWakeFixture, ARunEndingAfterTheTurnBringsTheAgentBackOnce) {
  const auto conversation = Prepare();
  ModelServer model;
  QueueStart(model, conversation);
  model.Queue(AnthropicText("The run failed; looking at why."));
  Configure(model);
  ASSERT_TRUE(Send(conversation, "Run it.").Code().empty());
  WaitUntilIdle(conversation);
  ASSERT_EQ(model.Requests().size(), 2u);
  Entered();
  Release();
  ASSERT_TRUE(model.WaitForRequests(3, 10s));
  WaitUntilIdle(conversation);
  const auto note = LastUserText(model.Requests()[2]);
  EXPECT_TRUE(note.contains("[Tsugumi, not the person] Run ")) << note;
  EXPECT_TRUE(note.contains("failed")) << note;
  EXPECT_TRUE(note.contains("fixture completion")) << note;
  // Shown as a note row, not as the person's message.
  const auto reply = Get(conversation, true);
  const auto* rows =
      reply.Value()->value_as_ConversationResult()->conversation()->rows();
  ASSERT_NE(rows, nullptr);
  size_t notes = 0;
  for (const auto* row : *rows) {
    if (row->kind() == A::ChatRowKind::note) {
      ++notes;
      EXPECT_TRUE(row->summary_ja()->string_view().contains(
          "が終わりました（失敗）— 続けています"));
      EXPECT_TRUE(row->summary_en()->string_view().contains("ended (failed)"));
    }
    if (row->text())
      EXPECT_FALSE(
          row->text()->string_view().contains("[Tsugumi, not the person]"));
  }
  EXPECT_EQ(notes, 1u);
  EXPECT_FALSE(model.WaitForRequests(4, 1500ms));
}

TEST_F(AgentRunWakeFixture, ARunDoesNotBringTheAgentBackAfterThePersonSpoke) {
  const auto conversation = Prepare();
  ModelServer model;
  QueueStart(model, conversation);
  model.Queue(AnthropicText("Answering the new question."));
  Configure(model);
  ASSERT_TRUE(Send(conversation, "Run it.").Code().empty());
  WaitUntilIdle(conversation);
  ASSERT_TRUE(Send(conversation, "Something else.", "turn-2").Code().empty());
  WaitUntilIdle(conversation);
  ASSERT_EQ(model.Requests().size(), 3u);
  Entered();
  Release();
  RunEnded(conversation);
  EXPECT_FALSE(model.WaitForRequests(4, 1500ms));
}

TEST_F(AgentRunWakeFixture, ARunDoesNotBringTheAgentBackAfterTheAnswerStopped) {
  const auto conversation = Prepare();
  ModelServer model;
  QueueStart(model, conversation, true);
  Configure(model);
  ASSERT_TRUE(Send(conversation, "Run it.").Code().empty());
  ASSERT_TRUE(model.WaitForRequests(2, 10s));
  ASSERT_TRUE(Stop(conversation).Code().empty());
  WaitUntilIdle(conversation);
  model.Release();
  Entered();
  Release();
  RunEnded(conversation);
  EXPECT_FALSE(model.WaitForRequests(3, 1500ms));
}

TEST_F(AgentRunWakeFixture, ARunEndingDuringATurnWaitsForThatTurnToEnd) {
  const auto conversation = Prepare();
  ModelServer model;
  QueueStart(model, conversation, true);
  model.Queue(AnthropicText("It ended while I was answering."));
  Configure(model);
  ASSERT_TRUE(Send(conversation, "Run it.").Code().empty());
  ASSERT_TRUE(model.WaitForRequests(2, 10s));
  Entered();
  Release();
  RunEnded(conversation);
  EXPECT_FALSE(model.WaitForRequests(3, 1000ms));
  EXPECT_TRUE(JsonBool(Get(conversation, true).View(), "/busy"));
  model.Release();
  ASSERT_TRUE(model.WaitForRequests(3, 10s));
  WaitUntilIdle(conversation);
  EXPECT_TRUE(
      LastUserText(model.Requests()[2]).contains("ended after your reply"));
}

TEST_F(AgentRunWakeFixture, ThePersonCanTurnRunWakesOffForAConversation) {
  const auto conversation = Prepare();
  EXPECT_TRUE(JsonBool(Get(conversation, true).View(), "/run_wake"));
  ASSERT_TRUE(Call(*human, A::RequestPayload::ConversationRunWakeRequest,
                   [&](Builder& b) {
                     return A::CreateConversationRunWakeRequest(
                                b, b.CreateString(conversation), false)
                         .Union();
                   })
                  .Code()
                  .empty());
  EXPECT_FALSE(JsonBool(Get(conversation, true).View(), "/run_wake"));
  ModelServer model;
  QueueStart(model, conversation);
  Configure(model);
  ASSERT_TRUE(Send(conversation, "Run it.").Code().empty());
  WaitUntilIdle(conversation);
  Entered();
  Release();
  RunEnded(conversation);
  EXPECT_FALSE(model.WaitForRequests(3, 1500ms));
}

TEST_F(AgentRunWaitFixture, AHelperSavesACardOutsideTheActiveRun) {
  const auto other = directory.path / "project/definitions/other";
  Write(other / "_card.json", FixtureCodeCard());
  Write(other / "README.md",
        "---\ntitle: other\ndescription: Not in the run\n---\n");
  Write(other / "_outputs.fbs", "table Outputs {} root_type Outputs;");
  Write(other / "default.nix", "{}");
  Write(other / "value.txt", "old\n");
  const auto conversation = Prepare();
  const auto run = RunId(StartRun(conversation));
  Entered();
  ModelServer model;
  model.Queue(AnthropicTool(
      "helper-edit", "edit",
      R"({"path":"definitions/other/value.txt","old_string":"old","new_string":"new"})"));
  model.Queue(AnthropicTool(
      "helper-edit-running", "edit",
      R"({"path":"definitions/work/default.nix","old_string":"{}","new_string":"{ }"})"));
  model.Queue(AnthropicText("Saved the change for the next run."));
  Configure(model);
  const auto delegated = Tool(
      conversation, "delegate",
      R"({"tasks":[{"name":"fixer","instruction":"Fix other.","read_cards":["work","other"],"write_cards":["work","other"],"run_cards":[]}]})");
  ASSERT_TRUE(delegated.Code().empty()) << delegated.View();
  ASSERT_EQ(model.Requests().size(), 3u);
  EXPECT_FALSE(JsonBool(model.Requests()[1], "/messages/2/content/0/is_error"))
      << JsonString(model.Requests()[1], "/messages/2/content/0/content");
  EXPECT_EQ(Read(other / "value.txt"), "new\n");
  // The Card the run still evaluates keeps its files until the run ends.
  const auto refused =
      JsonString(model.Requests()[2], "/messages/4/content/0/content");
  EXPECT_TRUE(JsonBool(model.Requests()[2], "/messages/4/content/0/is_error"));
  EXPECT_TRUE(refused.contains("after the run ends")) << refused;
  const auto status = JsonString(
      Tool(conversation, "run_status", WaitArguments(run, 0)).View(), "/text");
  EXPECT_EQ(JsonString(status, "/value/state"), "preparing");
  Release();
}

TEST_F(AgentRunWaitFixture, HelperCannotWaitOnAnUnownedRun) {
  const auto conversation = Prepare();
  const auto run = RunId(StartRun(conversation));
  Entered();
  ModelServer model;
  model.Queue(AnthropicTool("helper-wait", "run_status", WaitArguments(run, 300)));
  model.Queue(AnthropicText("Run is outside my scope."));
  Configure(model);
  const auto delegated = Tool(
      conversation, "delegate",
      R"({"tasks":[{"name":"scoped","instruction":"Wait for the given run.","read_cards":["start","work"],"write_cards":[],"run_cards":["start","work"]}]})");
  ASSERT_TRUE(delegated.Code().empty()) << delegated.View();
  ASSERT_EQ(model.Requests().size(), 2u);
  EXPECT_TRUE(JsonBool(model.Requests()[1], "/messages/2/content/0/is_error"));
  EXPECT_TRUE(JsonString(model.Requests()[1], "/messages/2/content/0/content")
                  .contains("unowned run"));
  Release();
}
}  // namespace
}  // namespace tsugumi::test
