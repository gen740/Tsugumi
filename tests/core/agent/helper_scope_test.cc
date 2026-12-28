#include "agent/helper_scope.hh"

#include <gtest/gtest.h>

#include "../host/operation_fixture.hh"

namespace tsugumi::agent {
namespace {
auto Scope(const json::Members& args, bool direct = false,
           std::string identity = {}) -> HelperScope {
  return HelperScope(ReadHelperTask(args), direct, std::move(identity));
}
const HelperScope::Reader kRead = [](const std::string& path) -> std::string {
  if (path == "tsugumi.json")
    return R"({"canvas":{"cards":[{"id":"outer"}],"connections":[]}})";
  if (path == "definitions/outer/_card.json")
    return R"({"type":"subgraph","symbol":"link"})";
  return "";
};
TEST(HelperScope, FailureKeepsInScopeDiagnosticAndTypedFields) {
  auto scope = Scope(json::Object(
      R"({"read_cards":["knn","compare"],"write_cards":["knn"],"run_cards":[]})"));
  const auto read = [](const std::string& path) -> std::string {
    if (path == "tsugumi.json")
      return R"({"canvas":{"cards":[{"id":"knn"},{"id":"compare"},{"id":"private"}]}})";
    return "";
  };
  for (const std::string diagnostic :
       {"wire knn -> compare: compare is still a Draft, so its to end keeps "
        "port \"\"",
        "Concurrent edit conflicts at /tsugumi.json/canvas/cards/knn/name; "
        "inspect and re-apply",
        "Concurrent edit conflicts at /definitions~1knn~1_card.json/inputs; "
        "inspect and re-apply"}) {
    const auto failure = json::Encode(json::Members{
        {"reply", json::Quote("Failure")},
        {"value", json::Encode(json::Members{
                      {"kind", json::Quote("validation_failed")},
                      {"diagnostic", json::Quote(diagnostic)},
                      {"message", json::Quote(diagnostic)},
                      {"args", R"([{"key":"card","value":"knn"}])"},
                      {"current_rev", "7"}})}});
    const auto value = json::Object(
        json::Get(json::Object(scope.FailureResult(failure, read)), "value"));
    EXPECT_EQ(json::Text(value, "kind"), "validation_failed");
    EXPECT_EQ(json::Text(value, "diagnostic"), diagnostic);
    EXPECT_EQ(json::Text(value, "message"), diagnostic);
    EXPECT_EQ(value.at("args"), R"([{"key":"card","value":"knn"}])");
    EXPECT_EQ(value.at("current_rev"), "7");
  }
}
TEST(HelperScope, FailureRedactsUnreadableCardsAndFilesOnly) {
  auto scope = Scope(json::Object(
      R"({"read_cards":["mine"],"write_cards":["mine","secret"],"run_cards":[]})"));
  const auto read = [](const std::string& path) -> std::string {
    if (path == "tsugumi.json")
      return R"({"canvas":{"cards":[{"id":"mine"},{"id":"secret"}]}})";
    return "";
  };
  for (const auto& diagnostic :
       {"wire mine -> secret: secret is still a Draft; write to.port as \"\"",
        "definitions/mine/main.py: cannot read definitions/secret/hidden.csv",
        "Concurrent edit conflicts at /definitions~1secret~1_card.json/name; "
        "inspect and re-apply",
        "cannot read hidden.csv"}) {
    const auto result = scope.FailureResult(
        json::Encode(json::Members{
            {"reply", json::Quote("Failure")},
            {"value", json::Encode(json::Members{
                          {"kind", json::Quote("validation_failed")},
                          {"diagnostic", json::Quote(diagnostic)},
                          {"message", json::Quote(diagnostic)},
                          {"args", R"([{"key":"card","value":"secret"}])"}})}}),
        read);
    EXPECT_FALSE(result.contains("secret"));
    EXPECT_FALSE(result.contains("hidden.csv"));
    EXPECT_TRUE(result.contains("[redacted]"));
    if (std::string(diagnostic).starts_with("definitions/mine"))
      EXPECT_TRUE(result.contains("definitions/mine/main.py"));
    const auto value = json::Object(json::Get(json::Object(result), "value"));
    EXPECT_EQ(json::Text(value, "kind"), "validation_failed");
  }
}
TEST(HelperScope, FailureKeepsNestedCardAndFileNamesWithinReadScope) {
  auto scope = Scope(json::Object(
      R"({"read_cards":["outer/child"],"write_cards":["outer/child"],"run_cards":[]})"));
  const auto read = [](const std::string& path) -> std::string {
    if (path == "tsugumi.json")
      return R"({"canvas":{"cards":[{"id":"outer"}]}})";
    if (path == "definitions/outer/_card.json")
      return R"({"type":"subgraph","symbol":"link"})";
    if (path == "externals/outer/tsugumi.json")
      return R"({"canvas":{"cards":[{"id":"child"},{"id":"SECRET"}]}})";
    return "";
  };
  const std::string diagnostic =
      "outer/child: externals/outer/definitions/child/_card.json inputs need "
      "a name";
  const auto failure = json::Encode(json::Members{
      {"reply", json::Quote("Failure")},
      {"value",
       json::Encode(json::Members{{"kind", json::Quote("validation_failed")},
                                  {"diagnostic", json::Quote(diagnostic)}})}});
  const auto value = json::Object(
      json::Get(json::Object(scope.FailureResult(failure, read)), "value"));
  EXPECT_EQ(json::Text(value, "kind"), "validation_failed");
  EXPECT_EQ(json::Text(value, "diagnostic"), diagnostic);
}
TEST(HelperScope, ReadsAndWritesAreSeparateExactSetsWithNestedIdentifiers) {
  auto scope = Scope(json::Object(
      R"({"read_cards":["reader","outer/child"],"write_cards":["writer"],"run_cards":[]})"));
  EXPECT_NO_THROW(scope.Check(
      "project_file_read",
      {{"path", json::Quote("definitions/reader/src/a.py")}}, kRead));
  EXPECT_THROW(
      scope.Check("project_file_read",
                  {{"path", json::Quote("definitions/writer/_card.json")}},
                  kRead),
      std::runtime_error);
  EXPECT_NO_THROW(scope.Check(
      "project_file_read",
      {{"path", json::Quote("externals/outer/definitions/child/_card.json")}},
      kRead));
  EXPECT_THROW(scope.Check("project_file_list",
                           {{"path", json::Quote("externals/storage")}}, kRead),
               std::runtime_error);
  EXPECT_THROW(
      scope.Check(
          "project_file_read",
          {{"path",
            json::Quote("externals/outer/definitions/sibling/_card.json")}},
          kRead),
      std::runtime_error);
  EXPECT_THROW(
      scope.Check(
          "project_file_read",
          {{"path", json::Quote("definitions/reader/../writer/_card.json")}},
          kRead),
      std::runtime_error);
  EXPECT_NO_THROW(scope.Check(
      "project_save",
      json::Object(
          R"({"changes":[{"value_type":"PutDefinition","value":{"id":"writer","card_json":"{\"type\":\"code\"}"}}]})"),
      kRead));
  EXPECT_THROW(
      scope.Check(
          "project_save",
          json::Object(
              R"({"changes":[{"value_type":"RemoveDefinition","value":{"id":"reader"}}]})"),
          kRead),
      std::runtime_error);
  EXPECT_THROW(
      scope.Check("log_range",
                  json::Object(R"({"card":{"segments":["outer"]}})"), kRead),
      std::runtime_error);
}
TEST(HelperScope,
     ExecutorChecksTheCompleteGraphWithoutRewritingUntouchedBytes) {
  const std::string before =
      R"({"name": "workflow", "nixPath": [], "canvas":{"cards":[{"id":"writer"},{"id":"other"}],"connections":[]}})";
  const auto reader = [&](const std::string& path) {
    return path == "tsugumi.json" ? before : "";
  };
  auto scope = Scope(json::Object(
      R"({"read_cards":["writer"],"write_cards":["writer"],"run_cards":[]})"));
  host::SavePlan plan;
  Tsugumi::HostSave::SaveProjectT project;
  project.json = before;
  host::AddChange(plan, std::move(project));
  Tsugumi::RPC::PutSourceT file;
  file.path = "definitions/writer/data.bin";
  file.bytes = {0, 127, 255};
  host::AddChange(plan, std::move(file));
  EXPECT_NO_THROW(scope.CheckCurrentSave(plan, reader));
  auto& text = plan.changes[0]->value.AsSetProject()->json;
  auto& source = *plan.changes[1]->value.AsPutSource();
  EXPECT_EQ(text, before);
  EXPECT_EQ(source.bytes, (std::vector<uint8_t>{0, 127, 255}));
  source.path = "definitions/other/data.bin";
  EXPECT_THROW(scope.CheckCurrentSave(plan, reader), std::runtime_error);
  source.path = "definitions/writer/data.bin";
  text.replace(text.find("workflow"), 8, "changed");
  EXPECT_THROW(scope.CheckCurrentSave(plan, reader), std::runtime_error);
}

TEST(HelperScope, WireEndEditsDoNotDependOnCardOrConnectionOrder) {
  for (const auto nested : {false, true}) {
    for (const auto source : {false, true}) {
      for (size_t writable = 0; writable < 3; ++writable) {
        const std::string prefix = nested ? "outer/" : "";
        const std::string document =
            nested ? "externals/outer/tsugumi.json" : "tsugumi.json";
        const std::vector<std::string> ids{"alpha", "middle", "zulu"};
        std::vector<std::string> cards{R"({"id":"share"})"}, wires;
        for (const auto& id : ids) {
          cards.push_back(json::Encode(json::Members{{"id", json::Quote(id)}}));
          const auto own = json::Encode(json::Members{
              {"card", json::Quote(id)}, {"port", json::Quote("")}});
          const std::string share = R"({"card":"share","port":"X"})";
          wires.push_back(json::Encode(json::Members{
              {"from", source ? own : share}, {"to", source ? share : own}}));
        }
        auto graph = json::Members{{"cards", json::Encode(cards)},
                                   {"connections", json::Encode(wires)}};
        const auto before =
            json::Encode(json::Members{{"canvas", json::Encode(graph)}});
        auto wire = json::Object(wires[writable]);
        auto endpoint = json::Object(wire.at(source ? "from" : "to"));
        endpoint["port"] = json::Quote("settings");
        wire[source ? "from" : "to"] = json::Encode(endpoint);
        wires[writable] = json::Encode(wire);
        graph["connections"] = json::Encode(wires);
        const auto after =
            json::Encode(json::Members{{"canvas", json::Encode(graph)}});
        const auto read = [&](const std::string& path) {
          if (path == document) return before;
          return kRead(path);
        };
        // Write ownership need not also grant a separate read capability.
        for (const auto read_own : {false, true}) {
          std::vector<std::string> reads{json::Quote(prefix + "share")};
          if (read_own) reads.push_back(json::Quote(prefix + ids[writable]));
          auto scope =
              Scope({{"read_cards", json::Encode(reads)},
                     {"write_cards", json::Encode(std::vector<std::string>{
                                         json::Quote(prefix + ids[writable])})},
                     {"run_cards", "[]"}});
          const auto value =
              nested ? json::Members{{"path", json::Quote(document)},
                                     {"bytes", json::Quote(after)}}
                     : json::Members{{"json", json::Quote(after)}};
          const auto plan = json::Members{
              {"changes",
               json::Encode(std::vector<std::string>{json::Encode(json::Members{
                   {"value_type",
                    json::Quote(nested ? "PutSource" : "SetProject")},
                   {"value", json::Encode(value)}})})}};
          SCOPED_TRACE(prefix + ids[writable] + (source ? ":from" : ":to"));
          EXPECT_NO_THROW(
              scope.CheckCurrentSave(host::ReadSavePlan(plan), read));
        }
      }
    }
  }
}

TEST(HelperScope, FullGraphDenialNamesTheUnassignedField) {
  const std::string before =
      R"({"name":"original","canvas":{"cards":[{"id":"writer"},{"id":"secret"}],"connections":[]}})";
  const auto read = [&](const std::string&) { return before; };
  auto scope = Scope(json::Object(
      R"({"read_cards":["writer"],"write_cards":["writer"],"run_cards":[]})"));
  for (
      const auto& after :
      {std::string(
           R"({"name":"changed","canvas":{"cards":[{"id":"writer"},{"id":"secret"}],"connections":[]}})"),
       std::string(
           R"({"name":"original","canvas":{"cards":[{"id":"writer"},{"id":"secret","extra":true}],"connections":[]}})")}) {
    const auto plan = json::Object(
        "{\"changes\":[{\"value_type\":\"SetProject\",\"value\":{\"json\":" +
        json::Quote(after) + "}}]}");
    try {
      scope.CheckCurrentSave(host::ReadSavePlan(plan), read);
      FAIL() << "Unassigned edit was accepted";
    } catch (const std::runtime_error& error) {
      const std::string message = error.what();
      EXPECT_TRUE(message.contains(after.contains("changed")
                                       ? "tsugumi.json/name"
                                       : "tsugumi.json/canvas/cards/1/extra"))
          << message;
    }
  }
}

TEST(HelperScope, ChangedWiresRequireAssignedEndsAndOneWritableEnd) {
  const std::string before =
      R"({"canvas":{"cards":[{"id":"writer"},{"id":"share"},{"id":"reader"},{"id":"secret"}],"connections":[{"from":{"card":"reader","port":"out"},"to":{"card":"share","port":"in"}}]}})";
  const auto read = [&](const std::string&) { return before; };
  auto scope = Scope(json::Object(
      R"({"read_cards":["writer","share","reader"],"write_cards":["writer"],"run_cards":[]})"));
  const auto check = [&](const std::string& after) {
    scope.CheckCurrentSave(
        host::ReadSavePlan(json::Object("{\"changes\":[{\"value_type\":"
                                        "\"SetProject\",\"value\":{\"json\":" +
                                        json::Quote(after) + "}}]}")),
        read);
  };
  // JSON formatting of an untouched read-only wire is not a wire edit.
  auto formatted = before;
  formatted.insert(formatted.find("\"from\":"), " ");
  EXPECT_NO_THROW(check(formatted));
  auto duplicate = before;
  duplicate.insert(
      duplicate.rfind(']'),
      R"(,{"to":{"port":"in","card":"share"},"from":{"port":"out","card":"reader"}})");
  EXPECT_THROW(check(duplicate), std::runtime_error);
  for (const auto& replacement :
       {std::string("reader"), std::string("secret")}) {
    auto after = before;
    if (replacement == "reader")
      after.replace(after.find("out"), 3, "new");
    else
      after.replace(after.find("reader", after.find("connections")), 6,
                    "secret");
    try {
      check(after);
      FAIL() << "Out-of-scope wire edit was accepted";
    } catch (const std::runtime_error& error) {
      EXPECT_TRUE(std::string(error.what()).contains("canvas/connections"));
    }
  }
}

TEST(HelperScope, NestedDefinitionsBelongToTheirOwnContainer) {
  const HelperScope::Reader read = [](const std::string& path) -> std::string {
    if (path == "definitions/outer/_card.json" ||
        path == "definitions/sibling/_card.json")
      return R"({"type":"subgraph","symbol":"link"})";
    return "";
  };
  auto scope = Scope(json::Object(
      R"({"read_cards":["outer/child"],"write_cards":[],"run_cards":[]})"));
  EXPECT_NO_THROW(scope.Check(
      "project_file_read",
      json::Object(
          R"({"path":"externals/outer/definitions/child/_card.json"})"),
      read));
  EXPECT_THROW(
      scope.Check(
          "project_file_read",
          json::Object(
              R"({"path":"externals/sibling/definitions/child/_card.json"})"),
          read),
      std::runtime_error);
}
TEST(HelperScope,
     ContainerChangesAndFailedOwnershipChecksCannotCrossTheBoundary) {
  auto scope = Scope(json::Object(
      R"({"read_cards":["outer"],"write_cards":["outer"],"run_cards":[]})"));
  const auto definition = json::Object(
      R"({"changes":[{"value_type":"RemoveDefinition","value":{"id":"outer"}}]})");
  EXPECT_THROW(scope.Check("project_save", definition, kRead),
               std::runtime_error);
  const auto source = json::Object(
      R"({"changes":[{"value_type":"PutSource","value":{"path":"definitions/outer/_card.json","bytes":[]}}]})");
  EXPECT_THROW(scope.Check("project_save", source, kRead), std::runtime_error);
  const HelperScope::Reader unavailable =
      [](const std::string&) -> std::string {
    throw std::runtime_error("unavailable");
  };
  EXPECT_THROW(scope.Check("project_save", definition, unavailable),
               std::runtime_error);
}
TEST(HelperScope, NewCardsAreOwnedByTheirCreatorOnly) {
  const auto task =
      json::Object(R"({"read_cards":[],"write_cards":[],"run_cards":[]})");
  auto owner = Scope(task), sibling = Scope(task);
  owner.Created("new_card", "", kRead);
  const auto args = json::Object(R"({"path":"definitions/new_card/src/a.py"})");
  EXPECT_NO_THROW(owner.Check("project_file_read", args, kRead));
  EXPECT_THROW(sibling.Check("project_file_read", args, kRead),
               std::runtime_error);
  EXPECT_NO_THROW(owner.Check(
      "project_save",
      json::Object(
          R"({"changes":[{"value_type":"PutSource","value":{"path":"definitions/new_card/src/a.py","bytes":[]}}]})"),
      kRead));
}
TEST(HelperScope, ExecutionPlanRequiresRunForEveryCard) {
  auto scope = Scope(json::Object(
      R"({"read_cards":["start","downstream"],"write_cards":["start"],"run_cards":[]})"));
  const auto plan =
      R"({"reply":"RunPlanResult","value":{"targets":[{"segments":["start"]},{"segments":["downstream"]}],"starts":[{"segments":["start"]}],"build_candidates":[]}})";
  EXPECT_NO_THROW(scope.CheckPlan(plan, false));
  EXPECT_THROW(scope.CheckPlan(plan, true), std::runtime_error);
  EXPECT_THROW(
      scope.CheckResult(
          R"({"value":{"upstream":[{"card":{"segments":["secret"]},"bytes":[1,2]}]}})",
          kRead),
      std::runtime_error);
}
TEST(HelperScope, InspectionDoesNotLeakOtherCardsOrProjectWideState) {
  auto scope = Scope(json::Object(
      R"({"read_cards":["visible"],"write_cards":[],"run_cards":[]})"));
  const auto project = json::Encode(json::Members{
      {"name", json::Quote("Project")},
      {"canvas",
       R"({"cards":[{"id":"visible"},{"id":"SECRET"}],"connections":[]})"}});
  const auto result = json::Encode(json::Members{
      {"reply", json::Quote("ProjectSnapshot")},
      {"value",
       json::Encode(json::Members{
           {"rev", "7"},
           {"project_json", json::Quote(project)},
           {"definitions",
            R"([{"id":"visible","card_json":"VISIBLE"},{"id":"SECRET","card_json":"SECRET"}])"},
           {"sources",
            R"([{"path":"definitions/visible/a"},{"path":"definitions/SECRET/b"}])"},
           {"layout", json::Quote("SECRET")},
           {"run", R"({"failure":"SECRET"})"},
           {"diagnostics", R"([{"message":"SECRET"}])"}})}});
  const auto filtered = scope.Inspect(result, kRead);
  EXPECT_FALSE(filtered.contains("SECRET"));
  EXPECT_TRUE(filtered.contains("VISIBLE"));
}
TEST(HelperScope,
     UnscopedWorkRequiresTheUsersSettingAndCompleteSetsAreValidated) {
  EXPECT_THROW(HelperScope::Validate(ReadHelperTask({}), false),
               std::runtime_error);
  EXPECT_NO_THROW(HelperScope::Validate(ReadHelperTask({}), true));
  EXPECT_THROW(HelperScope::Validate(
                   ReadHelperTask(json::Object(R"({"read_cards":[]})")), true),
               std::runtime_error);
  EXPECT_THROW(
      HelperScope::Validate(
          ReadHelperTask(json::Object(
              R"({"read_cards":["../other"],"write_cards":[],"run_cards":[]})")),
          false),
      std::runtime_error);
  EXPECT_NO_THROW(HelperScope::Validate(
      ReadHelperTask(json::Object(
          R"({"read_cards":["card_v2"],"write_cards":[],"run_cards":[]})")),
      false));
}
TEST(HelperScope, RunOwnershipComesFromReceiptsEvenAfterTranscriptCompaction) {
  const auto task = json::Object(
      R"({"read_cards":["a"],"write_cards":[],"run_cards":["a"]})");
  auto restored = Scope(task), sibling = Scope(task);
  restored.Restore(
      R"({"reply":"RunAccepted","value":{"run":{"run_id":"owned"}},"helper_run_card":{"segments":["a"]}})",
      kRead);
  EXPECT_NO_THROW(
      restored.Check("run_cancel", {{"run_id", json::Quote("owned")}}, kRead));
  EXPECT_THROW(
      sibling.Check("run_cancel", {{"run_id", json::Quote("owned")}}, kRead),
      std::runtime_error);
  restored.Completed(
      "run", json::Object(R"({"card":{"segments":["a"]}})"),
      R"({"reply":"RunAccepted","value":{"run":{"run_id":"live"}}})", kRead);
  EXPECT_NO_THROW(
      restored.Check("run_status", {{"run_id", json::Quote("live")}}, kRead));
}
TEST(HelperScope, WriteDoesNotGrantRunAndReadRunDoesNotGrantWrite) {
  auto writer = Scope(json::Object(
      R"({"read_cards":["a"],"write_cards":["a"],"run_cards":[]})"));
  auto runner = Scope(json::Object(
      R"({"read_cards":["a"],"write_cards":[],"run_cards":["a"]})"));
  const auto card = json::Object(R"({"card":{"segments":["a"]},"build":true})");
  for (const auto* tool : {"run", "evaluate_nix"}) {
    EXPECT_THROW(writer.Check(tool, card, kRead), std::runtime_error);
    EXPECT_NO_THROW(runner.Check(tool, card, kRead));
  }
  EXPECT_NO_THROW(writer.Check("evaluate_nix",
                               json::Object(R"({"card":{"segments":["a"]}})"),
                               kRead));
  EXPECT_THROW(
      runner.Check(
          "project_save",
          json::Object(
              R"({"changes":[{"value_type":"RemoveDefinition","value":{"id":"a"}}]})"),
          kRead),
      std::runtime_error);
  EXPECT_THROW(
      runner.Check("run", json::Object(R"({"card":{"segments":["b"]}})"),
                   kRead),
      std::runtime_error);
  const auto plan =
      R"({"reply":"RunPlanResult","value":{"targets":[{"segments":["a"]}],"starts":[],"build_candidates":[]}})";
  EXPECT_NO_THROW(runner.CheckPlan(plan, true));
  EXPECT_THROW(writer.CheckPlan(plan, true), std::runtime_error);
  const auto downstream =
      R"({"reply":"RunPlanResult","value":{"targets":[{"segments":["a"]},{"segments":["b"]}],"starts":[],"build_candidates":[]}})";
  EXPECT_THROW(runner.CheckPlan(downstream, true), std::runtime_error);
  runner.Ran("owned", "a");
  EXPECT_NO_THROW(
      runner.Check("run_cancel", {{"run_id", json::Quote("owned")}}, kRead));
  EXPECT_THROW(
      runner.Check("run_cancel", {{"run_id", json::Quote("other")}}, kRead),
      std::runtime_error);
  writer.Ran("unassigned", "a");
  EXPECT_THROW(writer.Check("run_cancel",
                            {{"run_id", json::Quote("unassigned")}}, kRead),
               std::runtime_error);
  runner.Created("new", "", kRead);
  EXPECT_NO_THROW(runner.Check(
      "run", json::Object(R"({"card":{"segments":["new"]}})"), kRead));
  EXPECT_THROW(
      HelperScope::Validate(
          ReadHelperTask(json::Object(R"({"read_cards":[],"write_cards":[]})")),
          true),
      std::runtime_error);
}
TEST(HelperScope, ReadingIndexesEachDocumentOnceAndFollowsRewiring) {
  auto scope = Scope(json::Object(
      R"({"read_cards":["sink"],"write_cards":[],"run_cards":[]})"));
  std::string project = R"({"canvas":{"connections":[
    {"from":{"card":"box","port":"out"},"to":{"card":"sink"}},
    {"from":{"card":"left"},"to":{"card":"box","port":"x"}},
    {"from":{"card":"right"},"to":{"card":"box","port":"y"}}]}})";
  const std::string nested = R"({"canvas":{"connections":[
    {"from":{"card":"a"},"to":{"card":"b"}},
    {"from":{"card":"b"},"to":{"card":"a"}}]},
    "boundary":{"inputs":[{"name":"x","card":"a"},{"name":"y","card":"other"}],
                "outputs":[{"name":"out","card":"b"},{"name":"extra","card":"other"}]}})";
  std::map<std::string, int> reads;
  const auto read = [&](const std::string& path) -> std::string {
    ++reads[path];
    if (path == "tsugumi.json") return project;
    if (path == "definitions/box/_card.json") return R"({"type":"subgraph"})";
    if (path == "externals/box/tsugumi.json") return nested;
    return "";
  };
  const auto first = scope.Reading(read);
  EXPECT_EQ(reads["tsugumi.json"], 1);
  EXPECT_EQ(reads["externals/box/tsugumi.json"], 1);
  for (auto card : {"left", "box/a", "box/b"})
    EXPECT_NO_THROW(first.Require(card, false));
  for (auto card : {"right", "box/other", "box"})
    EXPECT_THROW(first.Require(card, false), std::runtime_error);

  project.replace(project.find("left"), 4, "next");
  const auto second = scope.Reading(read);
  EXPECT_EQ(reads["tsugumi.json"], 2);
  EXPECT_NO_THROW(second.Require("next", false));
  EXPECT_THROW(second.Require("left", false), std::runtime_error);
  EXPECT_THROW(second.Require("next", true), std::runtime_error);
  EXPECT_THROW(second.RequireRun("next"), std::runtime_error);
}

TEST(HelperScope, UpstreamCardsAreReadableButNeverWritableOrRunnable) {
  // start -> events -> regions -> spectra -> fit; box/deep feeds spectra
  // through box's boundary output; src feeds outer/inner through outer's
  // boundary input. unrelated is wired to nothing assigned.
  const HelperScope::Reader read = [](const std::string& path) -> std::string {
    if (path == "tsugumi.json")
      return R"({"canvas":{"cards":[{"id":"start"},{"id":"events"},{"id":"regions"},{"id":"spectra"},{"id":"fit"},{"id":"box"},{"id":"src"},{"id":"outer"},{"id":"unrelated"}],"connections":[
        {"from":{"card":"start","port":"trigger"},"to":{"card":"events","port":"trigger"}},
        {"from":{"card":"events","port":"out"},"to":{"card":"regions","port":"in"}},
        {"from":{"card":"regions","port":"out"},"to":{"card":"spectra","port":"in"}},
        {"from":{"card":"box","port":"y"},"to":{"card":"spectra","port":"bg"}},
        {"from":{"card":"spectra","port":"out"},"to":{"card":"fit","port":"in"}},
        {"from":{"card":"src","port":"out"},"to":{"card":"outer","port":"x"}},
        {"from":{"card":"unrelated","port":"out"},"to":{"card":"fit","port":"extra"}}]}})";
    if (path == "definitions/box/_card.json" ||
        path == "definitions/outer/_card.json")
      return R"({"type":"subgraph","symbol":"link"})";
    if (path == "externals/box/tsugumi.json")
      return R"({"boundary":{"inputs":[],"outputs":[{"name":"y","card":"deep","port":"out"}]},"canvas":{"cards":[{"id":"deep"},{"id":"other"}],"connections":[]}})";
    if (path == "externals/outer/tsugumi.json")
      return R"({"boundary":{"inputs":[{"name":"x","card":"inner","port":"in"}],"outputs":[]},"canvas":{"cards":[{"id":"inner"}],"connections":[]}})";
    return "";
  };
  auto scope = Scope(json::Object(
      R"({"read_cards":["spectra"],"write_cards":["spectra","outer/inner"],"run_cards":[]})"));
  const auto card = [](const std::string& path) {
    std::vector<std::string> segments;
    for (size_t begin = 0;;) {
      const auto end = path.find('/', begin);
      segments.push_back(json::Quote(path.substr(begin, end - begin)));
      if (end == std::string::npos) break;
      begin = end + 1;
    }
    return json::Members{
        {"card", json::Encode(json::Members{
                     {"segments", json::Encode(segments)}})}};
  };
  for (const auto* upstream : {"start", "events", "regions", "box/deep", "src"}) {
    EXPECT_NO_THROW(scope.Check("run_record", card(upstream), read)) << upstream;
    EXPECT_NO_THROW(scope.Check("log_range", card(upstream), read)) << upstream;
    EXPECT_THROW(scope.Check("run", card(upstream), read), std::runtime_error)
        << upstream;
  }
  EXPECT_NO_THROW(scope.Check(
      "project_file_read",
      {{"path", json::Quote("definitions/regions/_card.json")}}, read));
  EXPECT_NO_THROW(scope.Check(
      "project_file_list", {{"path", json::Quote("definitions/start")}}, read));
  EXPECT_NO_THROW(scope.Check(
      "project_file_read",
      {{"path", json::Quote("externals/box/definitions/deep/_card.json")}},
      read));
  for (const auto* outside : {"fit", "unrelated", "box", "box/other"})
    EXPECT_THROW(scope.Check("run_record", card(outside), read),
                 std::runtime_error)
        << outside;
  for (const auto& change :
       {R"({"value_type":"PutSource","value":{"path":"definitions/regions/src/a.py","bytes":"x"}})",
        R"({"value_type":"PutDefinition","value":{"id":"regions","card_json":"{\"type\":\"code\"}"}})"}) {
    try {
      scope.Check("project_save",
                  json::Object(std::string(R"({"changes":[)") + change + "]}"),
                  read);
      FAIL() << "Upstream write was accepted: " << change;
    } catch (const std::runtime_error& error) {
      EXPECT_TRUE(std::string(error.what()).contains("regions"));
    }
  }
  const auto inspected = scope.Inspect(
      json::Encode(json::Members{
          {"reply", json::Quote("ProjectSnapshot")},
          {"value",
           json::Encode(json::Members{
               {"project_json", json::Quote(read("tsugumi.json"))},
               {"definitions",
                R"([{"id":"regions","card_json":"UP"},{"id":"fit","card_json":"DOWN"}])"}})}}),
      read);
  EXPECT_TRUE(inspected.contains("UP"));
  EXPECT_FALSE(inspected.contains("DOWN"));
  EXPECT_FALSE(inspected.contains("unrelated"));
}
TEST(HelperScope, FileDenialsNameThePathAndTheUsableFolders) {
  auto scope = Scope(json::Object(
      R"({"read_cards":["spectra"],"write_cards":["spectra"],"run_cards":[]})"));
  const auto denial = [&](const std::string& tool, const std::string& path) {
    try {
      scope.Check(tool, {{"path", json::Quote(path)}}, kRead);
    } catch (const std::runtime_error& error) {
      return std::string(error.what());
    }
    return std::string();
  };
  for (const auto* path : {"", "/", "definitions/spectra/", "../secret"}) {
    const auto text = denial("project_file_list", path);
    EXPECT_TRUE(text.contains(std::string("file path \"") + path + "\""))
        << text;
    EXPECT_TRUE(text.contains("not a relative project path"));
    EXPECT_TRUE(text.contains("definitions/spectra/")) << text;
    EXPECT_FALSE(text.contains("delegate")) << text;
  }
  const auto outside = denial("project_file_read", "definitions/fit/a.py");
  EXPECT_TRUE(outside.contains("definitions/fit/a.py"));
  EXPECT_TRUE(outside.contains("readable Card folders (definitions/spectra/)"))
      << outside;
}
}  // namespace
}  // namespace tsugumi::agent

namespace tsugumi::agent {
namespace {
TEST(HelperGraphScope, AddsOnlyOwnedCardsAndKeepsTheHiddenGraph) {
  auto scope = Scope(
      json::Object(R"({"read_cards":["up"],"write_cards":[],"run_cards":[]})"));
  const HelperScope::Reader read = [](const std::string& path) -> std::string {
    if (path == "tsugumi.json")
      return R"({"name":"P","secret":"keep","canvas":{"cards":[{"id":"up"},{"id":"hidden"}],"connections":[{"from":{"card":"up","port":"out"},"to":{"card":"hidden","port":"in"}}]}})";
    return "";
  };
  scope.Created("mine", "", read);
  auto project = json::Object(scope.Graph(read("tsugumi.json"), ""));
  project["canvas"] =
      R"({"cards":[{"id":"up"},{"id":"mine"}],"connections":[{"from":{"card":"up","port":"out"},"to":{"card":"mine","port":"in"}}]})";
  auto args = [&](const std::string& doc) {
    return json::Members{
        {"changes",
         json::Encode(std::vector<std::string>{json::Encode(json::Members{
             {"value_type", json::Quote("SetProject")},
             {"value",
              json::Encode(json::Members{{"json", json::Quote(doc)}})}})})}};
  };
  EXPECT_NO_THROW(
      scope.Check("project_save", args(json::Encode(project)), read));
  const auto expanded = host::SaveArguments(
      scope.ExpandSave(host::ReadSavePlan(args(json::Encode(project))), read));
  const auto value = json::Object(
      json::Get(json::Object(json::Array(expanded.at("changes"))[0]), "value"));
  const auto full = json::Object(json::Text(value, "json"));
  EXPECT_EQ(json::Text(full, "secret"), "keep");
  const auto graph = json::Object(full.at("canvas"));
  EXPECT_EQ(json::Array(graph.at("cards")).size(), 3u);
  EXPECT_EQ(json::Array(graph.at("connections")).size(), 2u);
  auto canvas = json::Object(project.at("canvas"));
  canvas["cards"] = R"([{"id":"up"},{"id":"not-mine"}])";
  project["canvas"] = json::Encode(canvas);
  EXPECT_THROW(scope.Check("project_save", args(json::Encode(project)), read),
               std::runtime_error);
  canvas["cards"] = R"([{"id":"up"},{"id":"mine"}])";
  canvas["connections"] =
      R"([{"from":{"card":"hidden","port":"out"},"to":{"card":"mine","port":"in"}}])";
  project["canvas"] = json::Encode(canvas);
  EXPECT_THROW(scope.Check("project_save", args(json::Encode(project)), read),
               std::runtime_error);
  project["nixPath"] = R"([{"name":"science","url":"github:org/science"}])";
  EXPECT_THROW(scope.Check("project_save", args(json::Encode(project)), read),
               std::runtime_error);
}
TEST(HelperGraphScope, ReadOnlyWiresAndSiblingReservationsAreRefused) {
  auto scope = Scope(json::Object(
      R"({"read_cards":["a","b"],"write_cards":[],"run_cards":[]})"));
  const HelperScope::Reader read = [](const std::string& path) -> std::string {
    return path == "tsugumi.json"
               ? R"({"canvas":{"cards":[{"id":"a"},{"id":"b"}],"connections":[]}})"
               : "";
  };
  const auto graph =
      R"({"canvas":{"cards":[{"id":"a"},{"id":"b"}],"connections":[{"from":{"card":"a","port":"out"},"to":{"card":"b","port":"in"}}]}})";
  const auto args = json::Members{
      {"changes",
       json::Encode(std::vector<std::string>{json::Encode(json::Members{
           {"value_type", json::Quote("SetProject")},
           {"value",
            json::Encode(json::Members{{"json", json::Quote(graph)}})}})})}};
  EXPECT_THROW(scope.Check("project_save", args, read), std::runtime_error);
}
TEST(HelperGraphScope, NestedGraphAndBoundaryRebindingKeepOtherEndpoints) {
  const HelperScope::Reader read = [](const std::string& path) -> std::string {
    if (path == "tsugumi.json")
      return R"({"canvas":{"cards":[{"id":"outer"}],"connections":[]}})";
    if (path == "definitions/outer/_card.json")
      return R"({"type":"subgraph","symbol":"link"})";
    if (path == "externals/outer/tsugumi.json")
      return R"({"boundary":{"inputs":[{"name":"visible","card":"draft","port":"in"},{"name":"hidden","card":"secret","port":"in"}],"outputs":[]},"canvas":{"cards":[{"id":"draft"},{"id":"secret"}],"connections":[]}})";
    return "";
  };
  auto scope = Scope(json::Object(
      R"({"read_cards":["outer/draft"],"write_cards":["outer/draft"],"run_cards":[]})"));
  scope.Created("mine", "externals/outer/", read);
  EXPECT_NO_THROW(scope.Check(
      "project_file_read",
      {{"path", json::Quote("externals/outer/tsugumi.json")}}, read));
  auto graph =
      json::Object(scope.Graph(read("externals/outer/tsugumi.json"), "outer/"));
  EXPECT_FALSE(json::Encode(graph).contains("secret"));
  graph["boundary"] =
      R"({"inputs":[{"name":"visible","card":"draft","port":"real"}],"outputs":[]})";
  auto canvas = json::Object(graph.at("canvas"));
  canvas["cards"] = R"([{"id":"draft"},{"id":"mine"}])";
  graph["canvas"] = json::Encode(canvas);
  const auto args = json::Members{
      {"changes",
       json::Encode(std::vector<std::string>{json::Encode(json::Members{
           {"value_type", json::Quote("PutSource")},
           {"value", json::Encode(json::Members{
                         {"path", json::Quote("externals/outer/tsugumi.json")},
                         {"bytes", json::Quote(json::Encode(graph))}})}})})}};
  EXPECT_NO_THROW(scope.Check("project_save", args, read));
  const auto saved =
      host::SaveArguments(scope.ExpandSave(host::ReadSavePlan(args), read));
  const auto value = json::Object(
      json::Get(json::Object(json::Array(saved.at("changes"))[0]), "value"));
  EXPECT_TRUE(host::DecodeSourceBytes(value.at("bytes")).contains("secret"));
  const HelperScope::Reader changed =
      [&](const std::string& path) -> std::string {
    return path == "definitions/outer/_card.json"
               ? R"({"type":"draft","symbol":"pencil.and.outline"})"
               : read(path);
  };
  EXPECT_THROW(scope.CheckBindings(read, changed), std::runtime_error);
}
}  // namespace
}  // namespace tsugumi::agent

namespace tsugumi::agent {
namespace {
TEST(HelperGraphScope, SaveReceiptFiltersOtherHelpersCards) {
  auto scope = Scope(json::Object(
      R"({"read_cards":["mine"],"write_cards":["mine"],"run_cards":[]})"));
  const auto result =
      R"({"reply":"SaveResult","value":{"rev":"2","delta":{"project_json":"{\"canvas\":{\"cards\":[{\"id\":\"mine\"},{\"id\":\"SECRET\"}],\"connections\":[]}}","layout":"SECRET","definitions_upsert":[],"sources_upsert":[],"resolution":[{"card":{"segments":["mine"]},"diagnostics":[]},{"card":{"segments":["SECRET"]}}],"diagnostics":[{"message":"SECRET"}]}}})";
  const auto filtered = scope.SaveResult(result, kRead);
  EXPECT_FALSE(filtered.contains("SECRET"));
  EXPECT_TRUE(filtered.contains("mine"));
}
TEST(HelperCapability, NarrowedChildrenCannotRegainAnAncestorsSets) {
  const auto ancestor = json::Object(
      R"({"depth":3,"count":4,"read_cards":["a","b"],"write_cards":["a","b"],"run_cards":["a","b"]})");
  auto task = json::Object(
      R"({"depth":2,"count":3,"read_cards":["a"],"write_cards":["a"],"run_cards":["a"]})");
  auto outer = Scope(ancestor, false, "outer-scratch");
  EXPECT_NO_THROW(outer.CheckChild(ReadHelperTask(task)));
  auto parent = Scope(task, false, "parent-scratch");
  EXPECT_EQ(parent.scratch_identity(), "parent-scratch");
  EXPECT_EQ(parent.depth(), 2u);
  EXPECT_EQ(parent.count(), 3u);
  task["depth"] = "1";
  EXPECT_NO_THROW(parent.CheckChild(ReadHelperTask(task)));
  auto child = Scope(task, false, "child-scratch");
  task["depth"] = "0";
  EXPECT_NO_THROW(child.CheckChild(ReadHelperTask(task)));
  for (const auto* field : {"read_cards", "write_cards", "run_cards"}) {
    auto widened = task;
    widened[field] = R"(["b"])";
    EXPECT_THROW(parent.CheckChild(ReadHelperTask(widened)),
                 std::runtime_error);
    EXPECT_THROW(child.CheckChild(ReadHelperTask(widened)), std::runtime_error);
  }
  EXPECT_THROW(child.CheckChild({}), std::runtime_error);
}

TEST(HelperCapability, DefaultsCannotSpawnAndChildrenCannotWidenDepthOrSets) {
  auto task = json::Object(
      R"({"read_cards":["a"],"write_cards":["b"],"run_cards":["c"]})");
  auto defaults = Scope(task);
  EXPECT_EQ(defaults.depth(), 0u);
  EXPECT_EQ(defaults.count(), 0u);
  EXPECT_THROW(defaults.CheckChild(ReadHelperTask(task)), std::runtime_error);
  task["depth"] = "2";
  task["count"] = "3";
  auto parent = Scope(task);
  EXPECT_EQ(parent.count(), 3u);
  EXPECT_THROW(parent.CheckChild(ReadHelperTask(task)), std::runtime_error);
  task["depth"] = "1";
  EXPECT_NO_THROW(parent.CheckChild(ReadHelperTask(task)));
  for (const auto* access : {"read_cards", "write_cards", "run_cards"}) {
    auto child = task;
    child[access] = R"(["outside"])";
    EXPECT_THROW(parent.CheckChild(ReadHelperTask(child)), std::runtime_error);
  }
  auto unscoped = json::Object(R"({"depth":0,"count":0})");
  EXPECT_THROW(parent.CheckChild(ReadHelperTask(unscoped)), std::runtime_error);
  for (const auto* invalid : {"-1", "1.5", "true", "\"1\""}) {
    task["depth"] = invalid;
    EXPECT_THROW(HelperScope::Validate(ReadHelperTask(task), false),
                 std::runtime_error);
  }
}
}  // namespace
}  // namespace tsugumi::agent
