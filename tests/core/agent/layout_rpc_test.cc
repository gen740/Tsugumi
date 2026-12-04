// Layout tools are hosted by hostd; only the final edit reaches the project.
#include "project_fixture.hh"

namespace tsugumi::test {
namespace {
TEST_F(AgentProjectFixture,
       HostLayoutRejectionReplaysWithoutLookingForACoreReceipt) {
  StartProject();
  const auto conversation = Conversation("host-layout-validation");
  const auto before = JsonString(Inspect(conversation).View(), "/text");
  const auto revision = JsonString(before, "/value/rev");
  const auto arguments =
      "{\"base_rev\":" + Quote(revision) +
      R"(,"changes":[{"value_type":"SetLayout","value":{"layout":"{\"cards\":{\"a\":{\"x\":1}}}"}}]})";
  const auto refused =
      Tool(conversation, "project_save", arguments, "bad-layout");
  ASSERT_TRUE(refused.Code().empty()) << refused.View();
  ASSERT_TRUE(JsonBool(refused.View(), "/isError"));
  const auto result = JsonString(refused.View(), "/text");
  EXPECT_EQ(JsonString(result, "/value/kind"), "invalid_document");
  const auto retry =
      Tool(conversation, "project_save", arguments, "bad-layout");
  ASSERT_TRUE(retry.Code().empty()) << retry.View();
  EXPECT_EQ(JsonString(retry.View(), "/text"), result);
  EXPECT_EQ(JsonString(Inspect(conversation).View(), "/text"), before);
}

TEST_F(AgentProjectFixture, NotesAreAddedNearACardAndEditedAsTheLayoutView) {
  const auto root = directory.path / "project";
  Write(root / "definitions/a/_card.json",
        R"({"type":"draft","symbol":"pencil.and.outline"})");
  StartProject(
      false,
      R"({"name":"Notes","nixPath": [],"canvas":{"cards":[{"id":"a"}],"connections":[]}})",
      R"({"cards":{"a":{"x":100,"y":300}}})");
  const auto conversation = Conversation("notes");
  const auto added = Tool(conversation, "add_note",
                          R"({"card":"a","text":"SEED_DIVERGES"})");
  ASSERT_FALSE(JsonBool(added.View(), "/isError")) << added.View();
  const auto id = JsonString(JsonString(added.View(), "/text"), "/value/note_id");
  ASSERT_FALSE(id.empty()) << added.View();
  const auto notes = [&] {
    return json::Get(
        json::Object(json::Get(
            json::Object(JsonString(Inspect(conversation).View(), "/text")),
            "value")),
        "notes");
  };
  EXPECT_EQ(notes(), "[" + json::Encode(json::Members{
                               {"id", json::Quote(id)},
                               {"near", json::Quote("a")},
                               {"text", json::Quote("SEED_DIVERGES")}}) +
                         "]");
  // The layout reads as its JSON view, one member per line, with the notes'
  // text; edit matches that text.
  const auto view = JsonString(
      Tool(conversation, "read", R"({"path":"layout.bin"})").View(), "/text");
  EXPECT_TRUE(view.contains("\"card\": \"a\"")) << view;
  EXPECT_TRUE(view.contains("\"text\": \"SEED_DIVERGES\"")) << view;
  const auto edited = Tool(
      conversation, "edit",
      R"({"path":"layout.bin","old_string":"\"text\": \"SEED_DIVERGES\"","new_string":"\"text\": \"SEED_CONVERGES\""})");
  ASSERT_FALSE(JsonBool(edited.View(), "/isError")) << edited.View();
  EXPECT_TRUE(notes().contains("SEED_CONVERGES"));
}
}  // namespace
}  // namespace tsugumi::test
