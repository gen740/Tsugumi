#include "../host/operation_fixture.hh"
// These policies moved from the project's comment/Draft RPC suites to hostd.
#include "agent/save_policy.hh"

#include <gtest/gtest.h>

#include "../agent_fixture_server.hh"
#include "agent/catalog.hh"
#include "document_fixture.hh"
#include "host/failure.hh"
#include "host/save.hh"
#include "tsugumi/util/crypto.hh"

namespace tsugumi::host {
using agent::AgentSave;
using agent::PrepareAgentSave;
namespace {
namespace json = ::tsugumi::json;
class AgentSavePolicy : public ::testing::Test {
 protected:
  comments::Files files{
      {"definitions/plan/_card.json",
       R"({"type":"draft","symbol":"pencil.and.outline"})"},
      {"definitions/plan/README.md",
       "---\ntitle: Plan\ndescription: Counts words\n---\n\nSplit and count."},
      {"definitions/plan/_comments.json",
       R"({"comments":[{"id":"c1","text":"Use a log scale","author":"user"},{"id":"c2","text":"Name the axis","author":"user"}]})"}};
  auto Base() -> SaveBase {
    SaveBase base;
    base.revision = 7;
    base.files = files;
    for (const auto& [path, text] : files) {
      if (!path.starts_with("externals/")) continue;
      auto& source = base.sources[path];
      source.path = path;
      source.hash = crypto::sha256_hex(text);
    }
    return base;
  }
  auto Put(const std::string& meta,
           const std::string& body = ::tsugumi::test::FixtureCodeCard(),
           const std::string& id = "plan") -> std::string {
    return json::Encode(json::Members{
        {"value_type", json::Quote("PutDefinition")},
        {"value",
         json::Encode(json::Members{{"id", json::Quote(id)},
                                    {"card_json", json::Quote(body)},
                                    {"comments_json", json::Quote(meta)}})}});
  }
  auto Prepare(const std::vector<std::string>& changes) -> AgentSave {
    return PrepareAgentSave(
        ReadSavePlan({{"base_rev", json::Quote("7")},
                      {"changes", json::Encode(changes)}}),
        Base(), [&](const auto&, const auto& args) -> json::Members {
          EXPECT_EQ(json::Text(args, "at_rev"), "7");
          return {{"bytes", json::Quote(files.at(json::Text(args, "path")))}};
        });
  }
  auto Meta(const AgentSave& saved, size_t i = 0) -> json::Members {
    const auto c = json::Object(json::Get(
        json::Object(json::Array(SaveArguments(saved.plan).at("changes"))[i]),
        "value"));
    return json::Object(json::Text(c, "comments_json"));
  }
  auto Comments(const AgentSave& saved, size_t i = 0)
      -> std::vector<json::Members> {
    std::vector<json::Members> out;
    for (const auto& raw :
         json::Array(json::Get(Meta(saved, i), "comments", "[]")))
      out.push_back(json::Object(raw));
    return out;
  }
  auto Implement(const json::Members& extra = {}) -> std::string {
    json::Members value{
        {"id", json::Quote("plan")},
        {"card_json", json::Quote(::tsugumi::test::FixtureCodeCard())},
        {"keep_readme", "true"},
        {"keep_comments", "true"}};
    for (const auto& [k, v] : extra) value[k] = v;
    return json::Encode(
        json::Members{{"value_type", json::Quote("PutDefinition")},
                      {"value", json::Encode(value)}});
  }
  auto Sink() -> void {
    files["definitions/plan/_card.json"] = ::tsugumi::test::FixtureCodeCard();
  }
};
TEST_F(AgentSavePolicy, SourcePagesAdvanceByDecodedBytesAtOneRevision) {
  auto base = Base();
  base.sources["source"].hash = "expected";
  int calls = 0;
  const auto contents = ReadProjectSource(
      [&](const auto& method, const auto& args) -> json::Members {
        EXPECT_EQ(method, "project_file_read");
        EXPECT_EQ(json::Text(args, "at_rev"), "7");
        EXPECT_EQ(json::Text(args, "if_hash"), "expected");
        if (calls++ == 0) {
          EXPECT_EQ(args.at("offset"), "0");
          return {{"bytes", R"({"base64":"YQA="})"},
                  {"next_offset", "2"},
                  {"eof", "false"}};
        }
        EXPECT_EQ(args.at("offset"), "2");
        return {{"bytes", "[98]"}, {"eof", "true"}};
      },
      base, "source");
  EXPECT_EQ(contents, std::string("a\0b", 3));
  EXPECT_EQ(calls, 2);
}

TEST_F(AgentSavePolicy, SourcePagesRejectMissingOrInconsistentProgress) {
  for (const auto& bytes : {"[]", "[97]"}) {
    int calls = 0;
    const SaveRead read = [&](const auto&, const auto&) -> json::Members {
      if (calls++) return {{"bytes", "[]"}, {"eof", "true"}};
      return {{"bytes", bytes}, {"next_offset", "0"}, {"eof", "false"}};
    };
    EXPECT_THROW(ReadProjectSource(read, Base(), "source"), Failure);
  }
}

TEST_F(AgentSavePolicy, ImplementingADraftFillsOnlyAnEmptyDescription) {
  EXPECT_NO_THROW(Prepare({Implement()}));
  EXPECT_NO_THROW(
      Prepare({Implement({{"fill_description", json::Quote("Ignored")}})}));
  files["definitions/plan/README.md"] =
      "---\ntitle: Plan\ndescription:\n---\n\nSplit and count.";
  const auto saved = Prepare({
      Implement({{"fill_description", json::Quote("Counts words")}})});
  const auto value = json::Object(json::Get(
      json::Object(json::Array(SaveArguments(saved.plan).at("changes"))[0]),
      "value"));
  EXPECT_EQ(json::Text(value, "readme"),
            "---\ntitle: Plan\ndescription: Counts words\n---\n\nSplit and count.");
  EXPECT_FALSE(value.contains("fill_description"));
}

TEST_F(AgentSavePolicy,
       DraftThatStaysDraftAndOrdinaryCardsNeedNoIntentCompletion) {
  EXPECT_NO_THROW(
      Prepare({Put(R"({"comments":[]})",
                   R"({"type":"draft","symbol":"pencil.and.outline"})")}));
  Sink();
  EXPECT_NO_THROW(Prepare({Put(R"({"comments":[]})")}));
}
TEST_F(AgentSavePolicy, ResolutionRecordsWhoDidItAndTheChangedCardIds) {
  Sink();
  auto saved = Prepare({Put(
      R"({"comments":[{"id":"c1","text":"Use a log scale","author":"agent","resolved":true,"resolution":"Log y","state_by":"user","cards":["fake"]},{"id":"c2","text":"Name the axis","author":"user"}]})",
      ::tsugumi::test::FixtureCodeCard(R"({"maxRuns":2})"))});
  auto comments = Comments(saved);
  ASSERT_EQ(comments.size(), 2u);
  EXPECT_EQ(json::Text(comments[0], "author"), "user");
  EXPECT_EQ(json::Text(comments[0], "state_by"), "agent");
  EXPECT_EQ(json::Array(json::Get(comments[0], "cards")),
            (std::vector<std::string>{json::Quote("plan")}));
  const auto& record = saved.comments.front();
  EXPECT_EQ(record.card, "plan");
  EXPECT_EQ(record.change, Tsugumi::RPC::CommentChange::resolved);
  EXPECT_EQ(record.resolution, "Log y");
}
TEST_F(AgentSavePolicy, MetadataOnlyResolutionNamesNoChangedCards) {
  Sink();
  auto saved = Prepare({Put(
      R"({"comments":[{"id":"c1","text":"Use a log scale","resolved":true}]})")});
  EXPECT_FALSE(Comments(saved).front().contains("cards"));
}
TEST_F(AgentSavePolicy, AddEditRemoveAndDuplicateIdsAreStamped) {
  Sink();
  auto saved = Prepare({Put(
      R"({"comments":[{"id":"c1","text":"Reworded","author":"agent"},{"id":"c1","text":"Twin","author":"user"},{"text":"New","author":"user","resolved":true,"state_by":"user"}]})")});
  auto comments = Comments(saved);
  ASSERT_EQ(comments.size(), 3u);
  EXPECT_EQ(json::Text(comments[0], "edited_by"), "agent");
  EXPECT_EQ(json::Text(comments[0], "author"), "user");
  EXPECT_NE(json::Text(comments[0], "id"), json::Text(comments[1], "id"));
  EXPECT_FALSE(json::Text(comments[2], "id").empty());
  EXPECT_EQ(json::Text(comments[2], "author"), "agent");
  EXPECT_EQ(json::Text(comments[2], "state_by"), "agent");
  std::set<std::string> changes;
  for (const auto& raw : saved.comments)
    changes.insert(Tsugumi::RPC::EnumNameCommentChange(raw.change));
  EXPECT_EQ(changes,
            (std::set<std::string>{"added", "edited", "resolved", "removed"}));
}
TEST_F(AgentSavePolicy, ReopeningClearsResolutionCardsAndMovingKeepsIdentity) {
  Sink();
  files["definitions/plan/_comments.json"] =
      R"({"comments":[{"id":"c1","text":"Ask","author":"user","resolved":true,"state_by":"user","cards":["plan"]}]})";
  auto saved = Prepare(
      {Put(R"({"comments":[{"id":"c1","text":"Ask","author":"user"}]})")});
  EXPECT_EQ(json::Text(Comments(saved)[0], "state_by"), "agent");
  EXPECT_FALSE(Comments(saved)[0].contains("cards"));
  saved = Prepare({Put(R"({"comments":[]})"),
                   Put(files.at("definitions/plan/_comments.json"),
                       ::tsugumi::test::FixtureCodeCard(), "split")});
  EXPECT_TRUE(saved.comments.empty());
}
TEST_F(AgentSavePolicy,
       KeepingMetadataAndDeletingCardsPreserveTheExpectedRecord) {
  Sink();
  auto saved = Prepare({Implement()});
  EXPECT_TRUE(saved.comments.empty());
  saved =
      Prepare({R"({"value_type":"RemoveDefinition","value":{"id":"plan"}})"});
  auto record = saved.comments;
  ASSERT_EQ(record.size(), 2u);
  for (const auto& raw : record)
    EXPECT_EQ(raw.change, Tsugumi::RPC::CommentChange::removed);
}
TEST_F(AgentSavePolicy, NestedCommentsPatchesAreStamped) {
  files.clear();
  const std::string path = "externals/outer/definitions/plan/";
  files[path + "_card.json"] =
      R"({"type":"draft","symbol":"pencil.and.outline"})";
  files[path + "README.md"] = "---\ntitle: Plan\ndescription:\n---\n\nPlan";
  auto source = [&](const std::string& file, const std::string& bytes) {
    return json::Encode(json::Members{
        {"value_type", json::Quote("PutSource")},
        {"value", json::Encode(json::Members{
                      {"path", json::Quote(path + file)},
                      {"base_hash",
                       json::Quote(crypto::sha256_hex(files.at(path + file)))},
                      {"bytes", json::Quote(bytes)}})}});
  };
  EXPECT_NO_THROW(
      Prepare({source("_card.json", ::tsugumi::test::FixtureCodeCard()),
               source("README.md", "---\ntitle: Plan\ndescription: Summary\n---\n\nPlan")}));
  files[path + "_comments.json"] =
      R"({"comments":[{"id":"c1","text":"Ask","author":"user"}]})";
  auto meta = files.at(path + "_comments.json");
  const auto offset = meta.find(",\"author\"");
  auto patch = json::Encode(json::Members{
      {"value_type", json::Quote("PatchSource")},
      {"value",
       json::Encode(json::Members{
           {"path", json::Quote(path + "_comments.json")},
           {"base_hash", json::Quote(crypto::sha256_hex(meta))},
           {"patches",
            json::Encode(std::vector<std::string>{json::Encode(json::Members{
                {"offset", json::Quote(std::to_string(offset))},
                {"remove", json::Quote("0")},
                {"text", json::Quote(",\"resolved\":true")}})})}})}});
  auto saved = Prepare({patch});
  const auto wrapper =
      json::Object(json::Array(SaveArguments(saved.plan).at("changes"))[0]);
  EXPECT_EQ(json::Text(wrapper, "value_type"), "PutSource");
  EXPECT_EQ(saved.comments[0].card, "outer/plan");
  EXPECT_TRUE(DecodeSourceBytes(
                  json::Get(json::Object(json::Get(wrapper, "value")), "bytes"))
                  .contains("state_by"));
}
TEST(AgentPresentation, StemDerivationIsOwnedByTheCaller) {
  EXPECT_EQ(CardStem("Aggregate Results!"), "aggregate_results");
  EXPECT_EQ(CardStem("集計"), "card");
  EXPECT_EQ(CardStem("---A___B---"), "a_b");
  EXPECT_LE(CardStem(std::string(500, 'a')).size(), 64u);
}
}  // namespace
}  // namespace tsugumi::host
