#include <gtest/gtest.h>

#include "../agent_fixture_server.hh"
#include "agent/context.hh"
#include "agent/runtime.hh"
#include "agent/tool_images.hh"
#include "tsugumi/util/crypto.hh"
#include "tsugumi/util/json_object.hh"

namespace tsugumi::test {
namespace {
TEST(FileResults, OnlyProbeOutputMayAttachInlinePng) {
  const auto output = Quote(
      "rows=500\n\nTSUGUMI_PROBE_PNG "
      "iVBORw0KGgoAAAANSUhEUgAAAAEAAAABCAYAAAAfFcSJAAAADUlEQVR4nGMICAj4DwAD1AHw"
      "41"
      "0Q2gAAAABJRU5ErkJggg==\ndone\n");
  const auto value = json::Encode(json::Members{{"output", output}});
  const auto trial = agent::SplitToolImages(json::Encode(
      json::Members{{"reply", Quote("ProbeResult")}, {"value", value}}));
  EXPECT_EQ(trial.images.size(), 1u);
  EXPECT_TRUE(trial.text.contains("rows=500"));
  EXPECT_TRUE(trial.text.contains("done"));
  EXPECT_FALSE(trial.text.contains("iVBOR"));
  EXPECT_TRUE(agent::SplitToolImages(value).images.empty());
}

TEST(FileResults, PartialImagePagesExplainHowToReadTheWholeImage) {
  for (const auto size : {1048576, 1048577}) {
    const auto page = json::Encode(json::Members{
        {"reply", Quote("FileContent")},
        {"value", json::Encode(json::Members{
                      {"bytes", R"({"base64":"iVBORw0KGgo="})"},
                      {"size_bytes", Quote(std::to_string(size))},
                      {"offset", Quote("0")}, {"eof", "false"}})}});
    const auto result = agent::SplitToolImages(page);
    EXPECT_TRUE(result.images.empty());
    EXPECT_TRUE(result.text.contains(size == 1048576
                                         ? "offset=0 and limit_bytes=1048576"
                                         : "1 MiB single-read limit"));
  }
}

TEST(FileResults, CompleteFileAndShellRepliesKeepAllBytesWithoutAHint) {
  const auto bytes = Quote(std::string(800, 'a'));
  for (const auto& [kind, value] : std::map<std::string, json::Members>{
           {"FileContent", {{"bytes", bytes}, {"eof", "true"}}},
           {"ProjectShellResult", {{"stdout_bytes", bytes}}}}) {
    const auto raw = json::Encode(json::Members{
        {"reply", Quote(kind)}, {"value", json::Encode(value)}});
    EXPECT_EQ(agent::FileResultForModel(raw, 1024, "saved call"), raw);
  }
}

TEST(FileResults, KeepTheirStructureInActualProviderRequests) {
  namespace agent = tsugumi::agent;
  namespace json = ::tsugumi::json;
  ModelServer model;
  model.Queue(AnthropicTool("shell", "project_shell", "{}"));
  model.Queue(AnthropicTool("read", "project_file_read", "{}"));
  model.Queue(AnthropicTool("binary", "attached_folder_read", "{}"));
  model.Queue(AnthropicText("done"));
  const std::string output =
      "OUTPUT_HEAD" + std::string(262100, '\1') + "OUTPUT_TAIL";
  std::vector<std::string> changed_files(
      3000, json::Encode(json::Members{{"path", Quote(std::string(100, 'p'))},
                                       {"size_bytes", Quote("3")}}));
  const std::string binary_output =
      "BINARY_HEAD" + std::string(262100, '\xff') + "BINARY_TAIL";
  const auto shell = json::Encode(json::Members{
      {"reply", Quote("ProjectShellResult")},
      {"value", json::Encode(json::Members{
                    {"stdout_bytes",
                     json::Encode(json::Members{
                         {"base64", Quote(crypto::base64(binary_output))}})},
                    {"stderr_bytes", Quote(output)},
                    {"exit_code", "0"},
                    {"stdout_truncated", "true"},
                    {"stderr_truncated", "true"},
                    {"changed_files", json::Encode(changed_files)},
                    {"save", R"({"rev":"1","delta":{"origin":"agent"}})"}})}});
  auto read = [&](bool binary) {
    return json::Encode(json::Members{
        {"reply", Quote("FileContent")},
        {"value",
         json::Encode(json::Members{
             {"bytes", binary ? json::Encode(json::Members{
                                    {"base64", Quote(crypto::base64(std::string(
                                                   262144, '\xff')))}})
                              : Quote(std::string(262144, '"'))},
             {"offset", Quote("32")},
             {"next_offset", Quote("262176")},
             {"size_bytes", Quote("262176")},
             {"eof", "true"}})}});
  };
  agent::RuntimeHooks hooks;
  hooks.checkpoint = [](const auto&) {};
  hooks.execute_tool = [&](const agent::ToolCall& call, std::stop_token) {
    return agent::ToolResult{
        call.id == "shell" ? shell : read(call.id == "binary"), false, {}, {}};
  };
  agent::ProviderConfig config;
  config.auth = agent::ProviderAuth::None;
  config.base_url = model.URL();
  config.model = "fixture";
  agent::ContentBlock instruction;
  instruction.text = "Exercise file tool results";
  std::vector<agent::Message> messages{
      {"user", {instruction}, {}, {}, agent::ProviderAPI::AnthropicMessages}};
  const auto result =
      agent::Runtime().Run(config, "file results", messages,
                           {{"project_shell", "shell", "{}"},
                            {"project_file_read", "read", "{}"},
                            {"attached_folder_read", "read", "{}"}},
                           {}, hooks);
  ASSERT_EQ(result.outcome, agent::RunOutcome::Finished) << result.error;
  const auto requests = model.Requests();
  ASSERT_EQ(requests.size(), 4u);
  const auto model_shell =
      JsonString(requests[1], "/messages/2/content/0/content");
  ASSERT_LE(model_shell.size(), agent::kResultBytes);
  EXPECT_FALSE(model_shell.contains("Omitted bytes"));
  EXPECT_TRUE(
      JsonString(model_shell, "/value/hint").contains("\"result:"));
  EXPECT_TRUE(JsonString(model_shell, "/value/hint").contains("shell"));
  EXPECT_EQ(messages[2].content[0].text, shell);
  EXPECT_EQ(JsonString(model_shell, "/reply"), "ProjectShellResult");
  EXPECT_EQ(JsonUInt(model_shell, "/value/changed_files_count"), 3000u);
  EXPECT_EQ(JsonString(model_shell, "/value/save/rev"), "1");
  for (const auto* stream : {"stdout", "stderr"}) {
    std::string value;
    if (std::string_view(stream) == "stdout") {
      ASSERT_TRUE(crypto::base64_decode(
          JsonString(model_shell, "/value/stdout_bytes/base64"), value));
      EXPECT_TRUE(value.starts_with("BINARY_HEAD"));
      EXPECT_TRUE(value.ends_with("BINARY_TAIL"));
    } else {
      value = JsonString(model_shell, "/value/stderr_bytes");
      EXPECT_TRUE(value.starts_with("OUTPUT_HEAD"));
      EXPECT_TRUE(value.ends_with("OUTPUT_TAIL"));
    }
    EXPECT_TRUE(
        JsonBool(model_shell, std::string("/value/") + stream + "_truncated"));
  }
  // A smaller cap reshapes the original record the same way.
  for (const auto cap : {agent::kResultBytes / 2, size_t{1024}}) {
    const auto view = agent::RequestMessages(messages, cap);
    for (size_t i : {2u, 4u, 6u}) {
      const auto& shaped = view[i].content[0].text;
      ASSERT_LE(shaped.size(), cap);
      EXPECT_FALSE(shaped.contains("Omitted bytes"));
      EXPECT_FALSE(JsonString(shaped, "/reply").empty());
    }
  }
  for (size_t i = 1; i <= 2; ++i) {
    const auto page =
        JsonString(requests[i + 1], "/messages/" + std::to_string(2 * (i + 1)) +
                                        "/content/0/content");
    ASSERT_LE(page.size(), agent::kResultBytes);
    EXPECT_FALSE(page.contains("Omitted bytes"));
    EXPECT_TRUE(JsonString(page, "/value/hint").contains("next_offset"));
    EXPECT_EQ(JsonString(page, "/reply"), "FileContent");
    const auto value = json::Object(json::Get(json::Object(page), "value"));
    auto data = json::Text(value, "bytes");
    if (i == 2)
      ASSERT_TRUE(crypto::base64_decode(
          json::Text(json::Object(value.at("bytes")), "base64"), data));
    EXPECT_EQ(JsonString(page, "/value/next_offset"),
              std::to_string(32 + data.size()));
    EXPECT_EQ(JsonString(page, "/value/size_bytes"), "262176");
    EXPECT_FALSE(JsonBool(page, "/value/eof"));
  }
}

}  // namespace
}  // namespace tsugumi::test
