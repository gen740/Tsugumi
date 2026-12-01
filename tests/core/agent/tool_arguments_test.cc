#include <gtest/gtest.h>

#include <algorithm>

#include "../agent_fixture_server.hh"
#include "agent/catalog.hh"
#include "agent/runtime.hh"
#include "host/failure.hh"

namespace tsugumi::agent {
TEST(AgentCatalog, InvalidRequestShapeIsRejectedByTheProtocolParser) {
  const Catalog catalog;
  try {
    (void)catalog.Request(
        "project_save",
        R"({"base_rev":"1","changes":[{"file_path":"definitions/X/src/main.py"}]})",
        1);
    FAIL() << "Wrong tool shape was accepted";
  } catch (const host::Failure& error) {
    EXPECT_EQ(error.code, Tsugumi::Service::FailureCode::invalid_request);
    EXPECT_FALSE(std::string(error.what()).empty());
  }
}
}  // namespace tsugumi::agent

namespace tsugumi::test {
namespace {
class ToolArguments : public testing::Test {
 protected:
  ModelServer model;
  agent::ProviderConfig config;
  agent::ContextUsage context;
  std::vector<agent::Message> messages;
  agent::RuntimeHooks hooks;
  ToolArguments() {
    config.base_url = model.URL();
    config.auth = agent::ProviderAuth::None;
    config.model = "fixture";
    config.context_window_tokens = 200000;
    hooks.checkpoint = [](const auto&) {};
  }
};
TEST_F(ToolArguments, RetryTextPreservesTheActualProviderError) {
  model.QueueHTTP(
      R"({"error":{"code":"overloaded_error","message":"Capacity exhausted"}})",
      503);
  model.Queue(AnthropicText("Recovered."));
  std::string retry;
  hooks.event = [&](const auto& event) {
    if (event.kind == Tsugumi::Agent::EventKind::retrying) retry = event.text;
  };
  const auto result =
      agent::Runtime().Run(config, "system", messages, {}, {}, hooks);
  EXPECT_EQ(result.outcome, agent::RunOutcome::Finished) << result.error;
  EXPECT_TRUE(retry.contains("Capacity exhausted"));
  EXPECT_TRUE(retry.contains("overloaded_error"));
  EXPECT_EQ(messages.back().content.front().text, "Recovered.");
}
TEST_F(ToolArguments, HttpErrorsLogTheReasonWithoutEchoedContextOrCredentials) {
  config.credential = "API_KEY_SENTINEL";
  config.auth = agent::ProviderAuth::ApiKey;
  agent::ContentBlock question;
  question.text = "MESSAGE_SENTINEL";
  agent::ContentBlock call;
  call.type = "tool_use";
  call.id = "call-one";
  call.name = "inspect";
  call.input = R"({"name":"ARGUMENT_SENTINEL"})";
  messages.push_back(
      {"assistant", {call}, {}, {}, agent::ProviderAPI::AnthropicMessages});
  agent::ContentBlock result;
  result.type = "tool_result";
  result.id = "call-one";
  result.text = "RESULT_SENTINEL";
  messages.push_back({"user",
                      {question, result},
                      {},
                      {},
                      agent::ProviderAPI::AnthropicMessages});
  model.QueueHTTP(
      R"({"detail":"Region unavailable API_KEY_SENTINEL INSTRUCTION_SENTINEL MESSAGE_SENTINEL RESULT_SENTINEL ARGUMENT_SENTINEL"})",
      403);
  testing::internal::CaptureStderr();
  try {
    agent::StreamReply(config, "INSTRUCTION_SENTINEL", messages, {}, {}, {});
    ADD_FAILURE() << "Refused model call was accepted";
  } catch (const agent::ProviderError& error) {
    EXPECT_EQ(error.status, 403);
    EXPECT_FALSE(error.retryable);
    EXPECT_TRUE(std::string(error.what()).contains("Region unavailable"));
  }
  const auto log = testing::internal::GetCapturedStderr();
  EXPECT_TRUE(log.contains("Region unavailable"));

  for (const auto* secret :
       {"API_KEY_SENTINEL", "INSTRUCTION_SENTINEL", "MESSAGE_SENTINEL",
        "RESULT_SENTINEL", "ARGUMENT_SENTINEL"})
    EXPECT_FALSE(log.contains(secret)) << log;
}
TEST_F(ToolArguments, NullableErrorCodeKeepsTheActualReason) {
  model.QueueHTTP(
      R"({"error":{"code":null,"type":"invalid_request_error","message":"This model is unavailable"}})",
      400);
  try {
    agent::StreamReply(config, "system", messages, {}, {}, {});
    FAIL() << "Refused model call was accepted";
  } catch (const agent::ProviderError& error) {
    EXPECT_EQ(error.code, "invalid_request_error");
    EXPECT_EQ(error.reason_code(),
              Tsugumi::Service::FailureCode::provider_error);
    EXPECT_EQ(error.provider_code(), "invalid_request_error");
    EXPECT_TRUE(
        std::string(error.what()).contains("This model is unavailable"));
  }
}
TEST_F(ToolArguments, EmptyTerminalOutputKeepsTheStreamedCall) {
  // ChatGPT ends its streams with an empty terminal output.
  config.api = agent::ProviderAPI::OpenAIResponses;
  config.auth = agent::ProviderAuth::ApiKey;
  config.credential = "key";
  const auto event = [](const std::string& json) {
    return "data: " + json + "\n\n";
  };
  model.Queue(
      event(
          R"({"type":"response.output_item.added","output_index":0,"item":{"type":"function_call","name":"inspect","namespace":"tsugumi","call_id":"call-one","arguments":""}})") +
      event(
          R"({"type":"response.function_call_arguments.delta","output_index":0,"delta":"{}"})") +
      event(
          R"({"type":"response.function_call_arguments.done","output_index":0,"arguments":"{}"})") +
      event(
          R"({"type":"response.output_item.done","output_index":0,"item":{"type":"function_call","name":"inspect","namespace":"tsugumi","call_id":"call-one","arguments":"{}"}})") +
      event(R"({"type":"response.completed","response":{"output":[]}})"));
  agent::ContentBlock question;
  question.text = "question";
  messages.push_back(
      {"user", {question}, {}, {}, agent::ProviderAPI::OpenAIResponses});
  const auto reply = agent::StreamReply(config, "system", messages, {}, {}, {});
  EXPECT_EQ(reply.stop_reason, "tool_use");
  const auto call =
      std::find_if(reply.message.content.begin(), reply.message.content.end(),
                   [](const auto& block) { return block.type == "tool_use"; });
  ASSERT_NE(call, reply.message.content.end());
  EXPECT_EQ(call->id, "call-one");
  EXPECT_EQ(call->name, "inspect");
  EXPECT_EQ(call->input, "{}");
}
TEST_F(ToolArguments, MalformedToolArgumentsReportReceivedBytesAndOutputLimit) {
  config.max_tokens = 4321;
  const std::string arguments = "{\"edits\":[";
  model.Queue(AnthropicTool("bad-arguments", "project_edit", arguments), false,
              true);
  model.Queue(AnthropicText("Send a smaller corrected edit."));
  int executions = 0;
  hooks.execute_tool = [&](const auto&, auto) {
    ++executions;
    return agent::ToolResult{};
  };
  agent::ContentBlock question;
  question.text = "Edit the Card.";
  messages.push_back(
      {"user", {question}, {}, {}, agent::ProviderAPI::AnthropicMessages});
  const auto result = agent::Runtime().Run(
      config, "system", messages,
      {{"project_edit", "edit", R"({"type":"object"})"}}, {}, hooks, &context);
  EXPECT_EQ(result.outcome, agent::RunOutcome::Finished) << result.error;
  EXPECT_EQ(executions, 0);
  ASSERT_EQ(model.Requests().size(), 2u);
  const auto retry = model.Requests()[1];
  for (const auto& expected : std::vector<std::string>{
           "project_edit", std::to_string(arguments.size()), "4321",
           "tool_use"})
    EXPECT_TRUE(retry.contains(expected)) << retry;
  EXPECT_NE(messages[1].content[0].input, "{}");
  EXPECT_EQ(messages[1].content[0].input, arguments);
}

TEST_F(ToolArguments, EmptyStreamedArgumentsCallTheToolWithAnEmptyObject) {
  model.Queue(AnthropicTool("no-arguments", "project_inspect", ""));
  model.Queue(AnthropicText("Inspected."));
  std::vector<std::string> received;
  hooks.execute_tool = [&](const auto& call, auto) {
    received.push_back(call.arguments);
    return agent::ToolResult{};
  };
  agent::ContentBlock question;
  question.text = "Inspect the project.";
  messages.push_back(
      {"user", {question}, {}, {}, agent::ProviderAPI::AnthropicMessages});
  const auto result = agent::Runtime().Run(
      config, "system", messages,
      {{"project_inspect", "inspect", R"({"type":"object"})"}}, {}, hooks,
      &context);
  EXPECT_EQ(result.outcome, agent::RunOutcome::Finished) << result.error;
  ASSERT_EQ(received.size(), 1u);
  EXPECT_EQ(received.front(), "{}");
  EXPECT_EQ(messages[1].content[0].input, "{}");
}

TEST_F(ToolArguments, OutputLimitReportsArgumentsWithoutExecutingAnyCall) {
  config.max_tokens = 2345;
  const std::string arguments = "{\"edits\":[";
  auto limited = AnthropicTool("cut-arguments", "project_edit", arguments);
  const std::string reason = "\"stop_reason\":\"tool_use\"";
  limited.replace(limited.find(reason), reason.size(),
                  "\"stop_reason\":\"max_tokens\"");
  model.Queue(limited);
  model.Queue(AnthropicText("Continue with fewer edits."));
  int executions = 0;
  hooks.execute_tool = [&](const auto&, auto) {
    ++executions;
    return agent::ToolResult{};
  };
  const auto result = agent::Runtime().Run(
      config, "system", messages,
      {{"project_edit", "edit", R"({"type":"object"})"}}, {}, hooks, &context);
  EXPECT_EQ(result.outcome, agent::RunOutcome::Finished) << result.error;
  EXPECT_EQ(executions, 0);
  ASSERT_EQ(model.Requests().size(), 2u);
  const auto retry = model.Requests()[1];
  for (const auto& expected :
       {std::string("2345"),
        "project_edit=" + std::to_string(arguments.size())})
    EXPECT_TRUE(retry.contains(expected)) << retry;
  EXPECT_FALSE(retry.contains("\"type\":\"tool_use\""));
}

}  // namespace
}  // namespace tsugumi::test
