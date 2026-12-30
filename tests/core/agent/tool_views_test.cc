#include "agent/tool_views.hh"

#include <flatbuffers/idl.h>
#include <gtest/gtest.h>

#include "tsugumi/util/crypto.hh"
#include "tsugumi/util/json_object.hh"

namespace tsugumi::agent {
namespace {
namespace json = ::tsugumi::json;

constexpr const char* kSchema =
    "namespace report; table Summary { region:string; total:ulong; share:double; }"
    " root_type Summary;";

auto Bytes(const flatbuffers::FlatBufferBuilder& b) -> std::string {
  return {reinterpret_cast<const char*>(b.GetBufferPointer()), b.GetSize()};
}

auto Base64(const std::string& bytes) -> std::string {
  return json::Encode(json::Members{{"base64", json::Quote(crypto::base64(bytes))}});
}

// A NamedValue as the project RPC's JSON form carries it.
auto RecordedValue(const std::string& data_json) -> std::string {
  flatbuffers::Parser schema;
  EXPECT_TRUE(schema.Parse(kSchema)) << schema.error_;
  schema.Serialize();
  const auto bfbs = Bytes(schema.builder_);
  flatbuffers::Parser data;
  EXPECT_TRUE(data.Parse(kSchema) && data.Parse(data_json.c_str())) << data.error_;
  return json::Encode(json::Members{{"name", json::Quote("summary")},
                                    {"root_type", json::Quote("report.Summary")},
                                    {"content_hash", json::Quote("digest")},
                                    {"schema_bfbs", Base64(bfbs)},
                                    {"inline_bytes", Base64(Bytes(data.builder_))},
                                    {"size_bytes", json::Quote("40")}});
}

TEST(ToolViews, RecordedValuesReadAsJsonWithoutTheirBinarySchema) {
  const auto record = json::Encode(json::Members{
      {"reply", json::Quote("RecordResult")},
      {"value", json::Encode(json::Members{
                    {"record", json::Encode(json::Members{
                                   {"outputs", "[" + RecordedValue(R"({"region":"West","total":98322,"share":0.2906})") + "]"},
                                   {"inputs", "[]"}})}})}});
  const auto text = ModelView("run_record", {}, record);
  EXPECT_FALSE(text.contains("schema_bfbs")) << text;
  EXPECT_FALSE(text.contains("content_hash")) << text;
  EXPECT_FALSE(text.contains("inline_bytes")) << text;
  const auto value = json::Object(json::Get(
      json::Object(json::Array(json::Get(
          json::Object(json::Get(json::Object(json::Get(json::Object(text), "value")), "record")),
          "outputs"))[0]),
      "value"));
  EXPECT_EQ(json::Text(value, "region"), "West");
  EXPECT_EQ(json::Get(value, "total"), "98322");
}

TEST(ToolViews, NonInlineValueNamesItsCallableReadForTheRole) {
  const auto reply = R"({"reply":"RecordResult","value":{"record":{"summary":{"run_id":"r","card":{"segments":["c"]},"invocation":"2"},"outputs":[{"name":"p","content_hash":"h","schema_bfbs":{},"root_type":"V"}]}}})";
  const auto port = [&](bool can_read) {
    const auto view = json::Object(ModelView("run_record", {}, reply, can_read));
    const auto record = json::Object(json::Object(view.at("value")).at("record"));
    return json::Object(json::Array(record.at("outputs")).front());
  };
  EXPECT_FALSE(port(false).contains("read"));
  EXPECT_FALSE(port(true).contains("content_hash"));
  const auto call = json::Object(port(true).at("read"));
  EXPECT_EQ(json::Text(call, "tool"), "tools");
  const auto action = json::Object(call.at("arguments"));
  EXPECT_EQ(json::Text(action, "family"), "runs");
  EXPECT_EQ(json::Text(action, "action"), "value");
  EXPECT_EQ(json::Object(action.at("arguments")),
            json::Object(R"({"run_id":"r","card":{"segments":["c"]},"invocation":"2","side":"output","port":"p"})"));
}

TEST(ToolViews, ALargeValueShowsItsBeginningAndTheReadForAllOfIt) {
  const std::string region(10000, 'x');
  const auto record = json::Encode(json::Members{
      {"reply", json::Quote("RecordResult")},
      {"value", json::Encode(json::Members{
                    {"record", json::Encode(json::Members{
                                   {"summary", R"({"run_id":"b8f65325-3c3c-4415-bd77-0bea910f4b27","card":{"segments":["outer","agg"]},"invocation":"3"})"},
                                   {"outputs", "[" + RecordedValue(R"({"region":")" + region + R"(","total":5})") + "]"},
                                   {"inputs", "[]"}})}})}});
  const auto text = ModelView("run_record", {}, record);
  EXPECT_LT(text.size(), 6000u) << text.size();
  const auto port = json::Object(json::Array(json::Get(
      json::Object(json::Get(json::Object(json::Get(json::Object(text), "value")), "record")),
      "outputs"))[0]);
  EXPECT_FALSE(port.contains("value"));
  EXPECT_EQ(json::Text(port, "value_head").size(), 4096u);
  EXPECT_TRUE(json::Text(port, "value_head").contains("xxxxxxxx")) << json::Text(port, "value_head").substr(0, 80);
  const auto note = json::Text(port, "value_note");
  EXPECT_TRUE(note.starts_with("The first 4096 of 100")) << note;
  EXPECT_TRUE(note.contains(R"({"path":"run:b8f65325-3c3c-4415-bd77-0bea910f4b27/outer/agg#3/output/summary"})")) << note;

  // That read gives the whole value, indented, from the unshaped record.
  const auto read = RecordValueRead("run:b8f65325-3c3c-4415-bd77-0bea910f4b27/outer/agg#3/output/summary");
  ASSERT_TRUE(read);
  EXPECT_EQ(read->first, "output");
  EXPECT_EQ(read->second, "summary");
  const auto whole = RecordValueText(record, "output", "summary");
  ASSERT_TRUE(whole) << whole.error();
  EXPECT_TRUE(whole->contains("\n  \"region\": \"" + region + "\",\n")) << *whole;
  EXPECT_EQ(RecordValueText(record, "input", "summary").error(),
            "The record holds no value for input summary");
  EXPECT_FALSE(RecordValueRead("run:b8f65325-3c3c-4415-bd77-0bea910f4b27/outer/agg#3"));
  EXPECT_FALSE(RecordValueRead("run:b8f65325-3c3c-4415-bd77-0bea910f4b27/agg.log"));
}

TEST(ToolViews, AValueThatDoesNotMatchItsSchemaSaysSo) {
  auto value = json::Object(RecordedValue(R"({"region":"West"})"));
  value["inline_bytes"] = Base64("not a flatbuffer");
  const auto text = DecodeRecordedValues(json::Encode(value));
  EXPECT_TRUE(text.contains("decode_error")) << text;
  EXPECT_FALSE(text.contains("schema_bfbs")) << text;
}

TEST(ToolViews, InspectSummaryListsCardsWiresFilesAndTheLastRun) {
  const auto snapshot = json::Object(R"({
    "project_id":"p","rev":"3","execution_rev":"2",
    "project_json":"{\"name\":\"Report\",\"recordIO\":false,\"canvas\":{\"cards\":[{\"id\":\"start\"},{\"id\":\"sum\"}],\"connections\":[{\"from\":{\"card\":\"start\",\"port\":\"out\"},\"to\":{\"card\":\"sum\",\"port\":\"go\"}}]}}",
    "layout":"{\"cards\":{\"sum\":{\"x\":0,\"y\":0},\"start\":{\"x\":900,\"y\":0}},\"notes\":[{\"id\":\"n1\",\"text\":\"Try a seed\",\"x\":10,\"y\":-150}]}",
    "definitions":[{"id":"sum","card_json":"{\"type\":\"code\"}","readme":"---\ntitle: Sum\ndescription: Adds rows\n---\nBody"}],
    "sources":[{"path":"definitions/sum/params.nix","hash":"h","exists":true}],
    "resolution":[{"card":{"segments":["sum"]},"inputs":[{"name":"go","root_type":"tsugumi.builtin.Empty","schema_bfbs":{"base64":"AA=="}}],
                   "outputs":[{"name":"total","root_type":"report.Summary"}],"parameters":[{"name":"seed","type":"int","value":42}],"diagnostics":[]}],
    "diagnostics":[],"run":{"run_id":"b8f65325-3c3c-4415-bd77-0bea910f4b27","state":"failed","failure":{"diagnostic":"KeyError"},"started_at":"9"}})");
  const auto summary = InspectSummary(snapshot);
  EXPECT_EQ(json::Get(summary, "wires"), R"(["start.out -> sum.go"])");
  EXPECT_EQ(json::Get(summary, "files"), R"(["definitions/sum/params.nix"])");
  EXPECT_EQ(json::Get(summary, "notes"),
            R"([{"id":"n1","near":"sum","text":"Try a seed"}])");
  EXPECT_FALSE(summary.contains("layout"));
  EXPECT_FALSE(summary.contains("definitions"));
  EXPECT_EQ(json::Text(json::Object(json::Get(summary, "settings")), "name"), "Report");
  const auto card = json::Object(json::Array(json::Get(summary, "cards"))[0]);
  EXPECT_EQ(json::Text(card, "title"), "Sum");
  EXPECT_EQ(json::Text(card, "description"), "Adds rows");
  EXPECT_EQ(json::Text(card, "type"), "code");
  EXPECT_EQ(json::Get(card, "outputs"), R"(["total: report.Summary"])");
  EXPECT_EQ(json::Get(json::Object(json::Get(card, "params")), "seed"), "42");
  const auto run = json::Object(json::Get(summary, "run"));
  EXPECT_EQ(json::Text(run, "state"), "failed");
  EXPECT_FALSE(run.contains("started_at"));
  EXPECT_FALSE(json::Encode(summary).contains("schema_bfbs"));
}

TEST(ToolViews, InspectReturnsTheChosenSectionsAsObjects) {
  const auto reply = R"({"reply":"ProjectSnapshot","value":{"rev":"1","project_json":"{}","resolution":[],
    "layout":"{\"cards\":{\"a\":{\"x\":1,\"y\":2}}}",
    "definitions":[{"id":"a","card_json":"{\"type\":\"code\"}","readme":"Body"}]}})";
  const auto value = json::Object(json::Get(
      json::Object(ModelView("project_inspect",
                             {{"sections", R"(["layout","definitions"])"}}, reply)),
      "value"));
  EXPECT_FALSE(value.contains("resolution"));
  EXPECT_FALSE(value.contains("cards"));
  EXPECT_EQ(json::Get(value, "layout"), R"({"cards":{"a":{"x":1,"y":2}}})");
  EXPECT_EQ(json::Get(value, "definitions"),
            R"({"a":{"card":{"type":"code"},"readme":"Body"}})");
  const auto summary = json::Object(json::Get(json::Object(ModelView("project_inspect", {}, reply)), "value"));
  EXPECT_TRUE(summary.contains("cards"));
  EXPECT_FALSE(summary.contains("layout"));
}

TEST(ToolViews, ASaveReportsWhatChangedAndItsDiagnostics) {
  const auto reply = R"({"reply":"SaveResult","value":{"rev":"2","execution_rev":"1","replayed":false,"comments":[],
    "delta":{"origin":"agent","project_json":"{}","layout_changed":false,
      "definitions_upsert":[{"id":"top","card_json":"{}","readme":"long"}],"definitions_removed":[],
      "sources_upsert":[{"path":"definitions/top/src/main.py","hash":"h"}],"sources_removed":[],
      "resolution":[{"card":{"segments":["top"]},"inputs":[{"name":"summary","root_type":"report.Summary"}],"outputs":[],"parameters":[],
                     "diagnostics":[{"severity":"error","message":"bad port"}]},
                    {"card":{"segments":["other"]},"inputs":[],"outputs":[],"parameters":[],"diagnostics":[]}],
      "diagnostics":[]}}})";
  const auto value = json::Object(json::Get(json::Object(ModelView("project_edit", {}, reply)), "value"));
  EXPECT_FALSE(value.contains("delta"));
  EXPECT_FALSE(value.contains("replayed"));
  const auto changed = json::Object(json::Get(value, "changed"));
  EXPECT_EQ(json::Get(changed, "definitions"), R"(["top"])");
  EXPECT_EQ(json::Get(changed, "sources"), R"(["definitions/top/src/main.py"])");
  EXPECT_EQ(json::Get(changed, "tsugumi.json"), "true");
  const auto diagnostics = json::Array(json::Get(value, "diagnostics"));
  ASSERT_EQ(diagnostics.size(), 1u);
  EXPECT_EQ(json::Text(json::Object(diagnostics[0]), "card"), "top");
  const auto cards = json::Array(json::Get(value, "cards"));
  ASSERT_EQ(cards.size(), 1u);
  EXPECT_EQ(json::Get(json::Object(cards[0]), "inputs"), R"(["summary: report.Summary"])");
}

TEST(ToolViews, LinksToTheSpecificInvocationAndFailedBuild) {
  const auto reply = R"({"reply":"RunStatus","value":{"run_id":"r","state":"failed"},"failed_cards":[{"card":{"segments":["g","fit"]},"invocation":"2","log_stream":"build"}]})";
  const auto status = json::Object(ModelView("run_status", {}, reply));
  const auto card = json::Object(json::Array(status.at("failed_cards")).at(0));
  EXPECT_EQ(json::Text(card, "read_path"), "run:r/g/fit#2");
  EXPECT_EQ(json::Text(card, "log_path"), "run:r/g/fit#2.build");
}

TEST(ToolViews, AStillRunningRunNamesTheCallThatWaitsAgain) {
  const auto reply = R"({"reply":"RunAccepted","still_running":true,"wait_reason":"timeout","value":{"run":{"run_id":"b8f65325-3c3c-4415-bd77-0bea910f4b27","state":"running"}}})";
  const auto text = ModelView("run", {{"wait_seconds", "55"}}, reply);
  const auto next = json::Object(json::Get(json::Object(text), "continue"));
  EXPECT_EQ(json::Text(next, "tool"), "run_status");
  const auto arguments = json::Object(json::Get(next, "arguments"));
  EXPECT_EQ(json::Text(arguments, "run_id"), "b8f65325-3c3c-4415-bd77-0bea910f4b27");
  EXPECT_EQ(json::Get(arguments, "wait_seconds"), "300");
  const auto ended = R"({"reply":"RunStatus","still_running":false,"value":{"run_id":"b8f65325-3c3c-4415-bd77-0bea910f4b27","state":"succeeded"}})";
  EXPECT_FALSE(json::Object(ModelView("run_status", {}, ended)).contains("continue"));
}

TEST(ToolViews, ARunAcceptedWithoutAWaitNamesTheCallThatWaits) {
  const auto reply = R"({"reply":"RunAccepted","value":{"op_id":"x-1","replayed":false,"run":{"run_id":"b8f65325-3c3c-4415-bd77-0bea910f4b27","state":"queued"}}})";
  const auto envelope = json::Object(ModelView("run", {}, reply));
  EXPECT_EQ(json::Get(envelope, "still_running"), "true");
  const auto next = json::Object(json::Get(envelope, "continue"));
  EXPECT_EQ(json::Text(next, "tool"), "run_status");
  const auto arguments = json::Object(json::Get(next, "arguments"));
  EXPECT_EQ(json::Text(arguments, "run_id"), "b8f65325-3c3c-4415-bd77-0bea910f4b27");
  EXPECT_EQ(json::Get(arguments, "wait_seconds"), "300");
}

}  // namespace
}  // namespace tsugumi::agent
