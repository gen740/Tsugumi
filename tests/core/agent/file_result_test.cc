#include <gtest/gtest.h>

#include "../agent_fixture_server.hh"
#include "agent/tool_types.hh"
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


}  // namespace
}  // namespace tsugumi::test
