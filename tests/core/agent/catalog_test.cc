// The allow list is the sole source of project tools, including external MCP.
#include "agent/catalog.hh"

#include <algorithm>

#include <gtest/gtest.h>

#include "host/agent_policy.hh"
#include "host/failure.hh"
#include "tsugumi/protocol/host_generated.h"
#include "tsugumi/protocol/tsugumi_generated.h"
#include "tsugumi/util/json_object.hh"

namespace tsugumi::agent {
namespace {

TEST(AgentCatalog, DraftSaveKeepsPortLessEnds) {
  const Catalog catalog;
  const auto* tool = catalog.Find("project_save");
  ASSERT_NE(tool, nullptr);
  const auto request = catalog.Request(
      "project_save",
      R"({"base_rev":0,"op_id":"save","origin":"agent","changes":[{"value_type":"SetProject","value":{"json":"{\"name\":\"test\",\"nixPath\":[],\"agentExclude\":[],\"trackedPaths\":[],\"recordLogs\":true,\"recordIO\":false,\"logLimitBytes\":1,\"outputLimitBytes\":1,\"outputLimitEntries\":1,\"runWorkerLimit\":1,\"maxConcurrency\":1,\"nixJobs\":0,\"nixCores\":0,\"canvas\":{\"cards\":[],\"connections\":[{\"from\":{\"card\":\"plan\"},\"to\":{\"card\":\"next\",\"port\":\"in\"}}]}}"}}]})",
      1);
  const auto* save = Tsugumi::RPC::GetMessage(request.data())
                         ->payload_as_Request()
                         ->value_as_ProjectSaveRequest();
  ASSERT_NE(save, nullptr);
  const auto* project = save->changes()->Get(0)->value_as_SetProject();
  ASSERT_NE(project, nullptr);
  const auto* edge = project->project()->canvas()->connections()->Get(0);
  EXPECT_EQ(edge->from()->port(), nullptr);
  EXPECT_EQ(edge->to()->port()->str(), "in");
}

TEST(AgentCatalog, InvalidArgumentsIdentifyTheField) {
  const auto rejects = [](std::string_view tool, std::string_view args,
                          std::string_view diagnostic) {
    try {
      EncodeProjectRequest(tool, args, 1);
      ADD_FAILURE() << "Accepted " << args;
    } catch (const host::Failure& error) {
      EXPECT_EQ(error.code, Tsugumi::Service::FailureCode::invalid_request);
      EXPECT_EQ(error.what(), diagnostic);
    }
  };
  rejects("project_file_read", R"({"id":"initial","path":"params.nix"})",
          "Unknown field: id");
  rejects("project_file_read", R"({"path":null})",
          "Missing required field: path");
  rejects("project_file_read",
          R"({"offset":"18446744073709551616","path":"p"})",
          "Invalid scalar for offset");
  rejects("project_save",
          R"({"op_id":"s","origin":"agent","changes":[{"value_type":"PutSource"}]})",
          "Missing union value for value_type");
  rejects(
      "project_save",
      R"({"op_id":"s","origin":"agent","changes":[{"value_type":"PutSource","value":{"path":"p","bytes":{"base64":"!"}}}]})",
      "bytes: invalid base64");
}

TEST(AgentCatalog, PropagationRequiresAnExplicitBooleanWhenProvided) {
  const Catalog catalog;
  const auto request = [&](std::string_view value) {
    return catalog.Request(
        "run_plan",
        std::string(R"({"card":{"segments":["fit"]},"propagate":)") +
            std::string(value) + "}",
        1);
  };
  for (const auto* value : {"true", "false"}) {
    const auto frame = request(value);
    const auto* plan = Tsugumi::RPC::GetMessage(frame.data())
                           ->payload_as_Request()
                           ->value_as_RunPlanRequest();
    ASSERT_NE(plan, nullptr);
    ASSERT_TRUE(plan->propagate().has_value());
    EXPECT_EQ(*plan->propagate(), std::string_view(value) == "true");
  }
  for (const auto* value :
       {"null", "0", "1", R"("false")", R"("true")", R"("")"})
    EXPECT_THROW(request(value), host::Failure) << value;
}

TEST(AgentCatalog, HostLayoutArgumentsUseTheHostSchema) {
  namespace H = Tsugumi::Host;
  const Catalog catalog;
  const auto frame =
      catalog.Request("layout_validate",
                      R"({"json":"{}","removed_cards":["first","last"]})", 42);
  flatbuffers::Verifier verifier(reinterpret_cast<const uint8_t*>(frame.data()),
                                 frame.size());
  ASSERT_TRUE(H::VerifyMessageBuffer(verifier));
  const auto* message = H::GetMessage(frame.data());
  EXPECT_EQ(message->request_id(), 42u);
  const auto* layout =
      message->payload_as_Request()->value_as_LayoutValidateRequest();
  ASSERT_NE(layout, nullptr);
  EXPECT_EQ(layout->json()->str(), "{}");
  ASSERT_EQ(layout->removed_cards()->size(), 2u);
  EXPECT_EQ(layout->removed_cards()->Get(1)->str(), "last");
}

TEST(AgentCatalog, EditorArgumentsPreserveAuthoredCardFieldsAndEmptyComments) {
  const auto frame = EncodeProjectRequest(
      "project_save",
      R"({"op_id":"s","origin":"agent","changes":[{"value_type":"PutDefinition","value":{"id":"first","card_json":"{\"type\":\"draft\"}","comments_json":""}}]})",
      1);
  namespace R = Tsugumi::RPC;
  flatbuffers::Verifier verifier(reinterpret_cast<const uint8_t*>(frame.data()),
                                 frame.size());
  ASSERT_TRUE(R::VerifyMessageBuffer(verifier));
  const auto* def = R::GetMessage(frame.data())
                        ->payload_as_Request()
                        ->value_as_ProjectSaveRequest()
                        ->changes()
                        ->Get(0)
                        ->value_as_PutDefinition();
  ASSERT_NE(def, nullptr);
  EXPECT_EQ(def->card()->symbol(), nullptr);
  EXPECT_TRUE(def->keep_comments());
  EXPECT_EQ(def->comments(), nullptr);
}

TEST(AgentCatalog, EnumArgumentsNameTheAcceptedValues) {
  try {
    EncodeProjectRequest(
        "log_range",
        R"({"run_id":"r","card":{"segments":["a"]},"stream":"stdout"})", 1);
    ADD_FAILURE() << "accepted an unknown stream";
  } catch (const host::Failure& error) {
    EXPECT_EQ(error.code, Tsugumi::Service::FailureCode::invalid_request);
    EXPECT_TRUE(std::string(error.what())
                    .contains("stream must be one of output, journal, build"))
        << error.what();
  }
  EXPECT_NO_THROW(EncodeProjectRequest(
      "log_range",
      R"({"run_id":"r","card":{"segments":["a"]},"stream":"output"})",
      1));
  // The schema names the accepted streams, describes them and requires the
  // invocation a value read needs.
  const Catalog catalog;
  const auto log = catalog.Find("log_range")->spec.input_schema;
  EXPECT_TRUE(log.contains(R"("enum":["output","journal","build"])")) << log;
  EXPECT_TRUE(log.contains(R"("stream":{"description":)")) << log;
  const auto value = json::Object(catalog.Find("run_value_read")->spec.input_schema);
  EXPECT_TRUE(json::Get(value, "required").contains(R"("invocation")"));
}

TEST(AgentCatalog, MinimalRecordedReadsSupplyEveryRequiredArgument) {
  const Catalog catalog;
  for (const auto& [tool, args] : std::map<std::string, std::string>{
           {"artifact_read", R"({"artifact_id":"a","member":"file"})"},
           {"run_value_read", R"({"run_id":"1","card":{"segments":["c"]},"invocation":"1","port":"p","side":"output"})"},
           {"log_range", R"({"run_id":"1","stream":"journal"})"}}) {
    SCOPED_TRACE(tool);
    const auto schema = json::Object(catalog.Find(tool)->spec.input_schema);
    auto fields = json::Object(args);
    for (const auto& key : json::Array(schema.at("required")))
      EXPECT_EQ(fields.erase(json::String(key)), 1u);
    EXPECT_TRUE(fields.empty());
    const auto properties = json::Object(schema.at("properties"));
    for (const auto* key : {"stream", "side"}) {
      if (!properties.contains(key)) continue;
      const auto names = json::Get(json::Object(properties.at(key)), "enum");
      EXPECT_EQ(names, std::string_view(key) == "stream" ?
          R"(["output","journal","build"])" : R"(["input","output"])");
    }
    EXPECT_NO_THROW(catalog.Request(tool, args, 1));
  }
}

TEST(AgentCatalog, BrokenArtifactReadsExposeTheChoiceAndCurrentIntegrity) {
  namespace R = Tsugumi::RPC;
  const Catalog catalog;
  const auto request = catalog.Request("artifact_read",
      R"({"artifact_id":"id","member":"report","open_anyway":true})", 1);
  EXPECT_TRUE(R::GetMessage(request.data())->payload_as_Request()
                  ->value_as_ArtifactReadRequest()->open_anyway());
  for (const bool broken : {false, true}) {
    flatbuffers::FlatBufferBuilder b;
    const auto file = R::CreateFileContent(
        b, b.CreateString("report"), b.CreateString("digest"), 0, 0, 0,
        b.CreateVector(std::vector<uint8_t>{}), true, broken);
    const auto reply = R::CreateReply(b, R::ReplyPayload::FileContent, file.Union());
    R::FinishMessageBuffer(b, R::CreateMessage(b, 1, R::Payload::Reply, reply.Union()));
    const auto result = json::Object(catalog.Reply({
        reinterpret_cast<const char*>(b.GetBufferPointer()), b.GetSize()}));
    EXPECT_EQ(json::Get(json::Object(result.at("value")), "broken"), broken ? "true" : "false");
  }
}

TEST(AgentCatalog, BinaryArgumentsAndRepliesKeepFullWidthIntegersAndBytes) {
  namespace R = Tsugumi::RPC;
  const Catalog catalog;
  const auto frame = catalog.Request(
      "project_save",
      R"({"base_rev":"18446744073709551615","op_id":"save","origin":"agent","changes":[{"value_type":"PutSource","value":{"path":"source","bytes":{"base64":"AP8="}}}]})",
      9);
  flatbuffers::Verifier verifier(reinterpret_cast<const uint8_t*>(frame.data()),
                                 frame.size());
  ASSERT_TRUE(R::VerifyMessageBuffer(verifier));
  const auto* save = R::GetMessage(frame.data())
                         ->payload_as_Request()
                         ->value_as_ProjectSaveRequest();
  ASSERT_EQ(save->base_rev(), UINT64_MAX);
  const auto* bytes = save->changes()->Get(0)->value_as_PutSource()->bytes();
  ASSERT_EQ(bytes->size(), 2u);
  EXPECT_EQ(bytes->Get(0), 0u);
  EXPECT_EQ(bytes->Get(1), 255u);

  flatbuffers::FlatBufferBuilder builder;
  const auto file = R::CreateFileContent(
      builder, builder.CreateString("source"), builder.CreateString("digest"),
      UINT64_MAX, 0, flatbuffers::nullopt,
      builder.CreateVector(bytes->data(), bytes->size()));
  const auto reply =
      R::CreateReply(builder, R::ReplyPayload::FileContent, file.Union());
  R::FinishMessageBuffer(
      builder, R::CreateMessage(builder, 9, R::Payload::Reply, reply.Union()));
  const auto model = json::Object(
      catalog.Reply({reinterpret_cast<const char*>(builder.GetBufferPointer()),
                     builder.GetSize()}));
  const auto value = json::Object(model.at("value"));
  EXPECT_EQ(json::Text(value, "size_bytes"), "18446744073709551615");
  EXPECT_EQ(json::Text(value, "offset"), "0");
  EXPECT_EQ(value.at("next_offset"), "null");
  EXPECT_EQ(value.at("bytes"), R"({"base64":"AP8="})");
}

TEST(AgentCatalog, VersionChangeKindsAreEnumNamesEvenWithByteStorage) {
  namespace R = Tsugumi::RPC;
  flatbuffers::FlatBufferBuilder b;
  const auto kinds = b.CreateVector(
      std::vector{R::VersionChangeKind::source, R::VersionChangeKind::wiring});
  const auto change = R::CreateVersionCardChange(b, b.CreateString("fit"), kinds);
  const auto empty = b.CreateVectorOfStrings(std::vector<std::string>{});
  const auto changes =
      R::CreateVersionChanges(b, empty, empty, b.CreateVector(&change, 1), false);
  const auto note = R::CreateVersionNote(b, changes, b.CreateString("commit"));
  const auto reply = R::CreateReply(b, R::ReplyPayload::VersionNote, note.Union());
  R::FinishMessageBuffer(b, R::CreateMessage(b, 1, R::Payload::Reply, reply.Union()));

  const auto result = json::Object(Catalog{}.Reply(
      {reinterpret_cast<const char*>(b.GetBufferPointer()), b.GetSize()}));
  const auto value = json::Object(result.at("value"));
  const auto changed = json::Array(json::Object(value.at("changes")).at("changed"));
  ASSERT_EQ(changed.size(), 1u);
  EXPECT_EQ(json::Object(changed.front()).at("kinds"), R"(["source","wiring"])");
}

TEST(AgentCatalog, InternalVersionNoteRequestsAreNotTools) {
  const Catalog catalog;
  for (const auto* name : {"version_note", "version_comments"}) {
    EXPECT_EQ(catalog.Find(name), nullptr);
    EXPECT_THROW(catalog.Request(name, "{}", 1), std::runtime_error);
  }
  const auto read =
      EncodeProjectRequest("version_note", R"({"commit":"abc"})", 7);
  EXPECT_EQ(Tsugumi::RPC::GetMessage(read.data())->request_id(), 7u);
  EXPECT_NE(Tsugumi::RPC::GetMessage(read.data())
                ->payload_as_Request()
                ->value_as_VersionNoteRequest(),
            nullptr);
  EXPECT_THROW(EncodeProjectRequest("project_file_format", "{}", 8),
               std::runtime_error);
}

TEST(AgentCatalog, OnlyTheRootPinOperationWritesTheLock) {
  const Catalog catalog;
  const auto* save = catalog.Find("project_save");
  const auto* update = catalog.Find("nix_path_lock_update");
  ASSERT_NE(save, nullptr);
  ASSERT_NE(update, nullptr);
  EXPECT_FALSE(save->spec.input_schema.contains("SetProjectLock"));
  EXPECT_FALSE(update->spec.input_schema.contains("project_path"));
}

TEST(AgentCatalog, ExposesThePublicTools) {
  const Catalog catalog;
  for (const auto* name :
       {"project_inspect", "project_file_read", "run_history_delete",
        "project_cache_clear", "version_checkout", "version_mark",
        "nix_path_lock_update"})
    EXPECT_NE(catalog.Find(name), nullptr) << name;
  // Run scratch is erased when each invocation ends; there is nothing to
  // delete by hand.
  EXPECT_EQ(catalog.Find("run_scratch_delete"), nullptr);
  for (const auto* denied :
       {"view_save", "view_set_visible", "project_open", "session_hello"}) {
    EXPECT_EQ(catalog.Find(denied), nullptr);
    EXPECT_THROW(catalog.Request(denied, "{}", 1), std::runtime_error);
  }
  for (const auto* name : {"project_save", "project_reload", "project_shell"}) {
    const auto* tool = catalog.Find(name);
    ASSERT_NE(tool, nullptr);
    const auto properties = json::Object(
        json::Get(json::Object(tool->spec.input_schema), "properties"));
    for (const auto* owned :
         {"origin", "op_id", "approved_permissions", "check_permissions",
          "transfers", "working_directory", "mounts", "output_prefix"})
      EXPECT_FALSE(properties.contains(owned));
  }
}

TEST(AgentCatalog, TemplateToolsUseTheExpectedApprovalAndRolePolicy) {
  const Catalog catalog;
  EXPECT_EQ(catalog.Find("document_template"), nullptr);
  EXPECT_FALSE(catalog.Allows("template_copy", ModelRole::ScopedHelper));
  EXPECT_EQ(catalog.FamilyTool("templates", "copy", ModelRole::Main),
            "template_copy");
  for (const auto* name :
       {"template_list", "template_copy", "template_add", "template_import"}) {
    const auto* tool = catalog.Find(name);
    ASSERT_NE(tool, nullptr);
    EXPECT_EQ(tool->mutating, std::string_view(name) != "template_list");
  }
}

TEST(AgentPolicy, SaveAndReloadAlwaysRequestPermissionComparison) {
  for (const auto* name : {"project_save", "project_reload"}) {
    auto arguments =
        json::Object(R"({"origin":"ui","check_permissions":false})");
    host::RestrictAgentRequest(name, arguments);
    EXPECT_EQ(json::Get(arguments, "check_permissions"), "true");
    arguments["op_id"] = json::Quote("operation");
    if (std::string_view(name) == "project_save") arguments["changes"] = "[]";
    const auto bytes = EncodeProjectRequest(name, json::Encode(arguments), 1);
    const auto* request =
        Tsugumi::RPC::GetMessage(bytes.data())->payload_as_Request();
    if (std::string_view(name) == "project_save")
      EXPECT_TRUE(request->value_as_ProjectSaveRequest()->check_permissions());
    else
      EXPECT_TRUE(
          request->value_as_ProjectReloadRequest()->check_permissions());
  }
}

TEST(AgentPolicy, ShellDropsTheModelsOrigin) {
  auto arguments =
      json::Object(R"({"op_id":"operation","command":"true","origin":"ui"})");
  host::RestrictAgentRequest("project_shell", arguments);
  EXPECT_FALSE(arguments.contains("origin"));
  const auto bytes =
      EncodeProjectRequest("project_shell", json::Encode(arguments), 1);
  const auto* request = Tsugumi::RPC::GetMessage(bytes.data())
                            ->payload_as_Request()
                            ->value_as_ProjectShellRequest();
  ASSERT_NE(request, nullptr);
  EXPECT_EQ(request->command()->str(), "true");
}

TEST(AgentCatalog, TheModelGetsTheGeneralToolsAndTsugumiActions) {
  const Catalog catalog;
  std::vector<std::string> names;
  for (const auto& spec : catalog.ModelSpecs()) names.push_back(spec.name);
  EXPECT_EQ(names, (std::vector<std::string>{
                       "read", "edit", "project_shell", "project_inspect",
                       "run", "run_status", "tools"}));
  for (const auto& spec : catalog.ModelSpecs()) {
    EXPECT_FALSE(spec.input_schema.contains("timeout_ms")) << spec.name;
    EXPECT_FALSE(spec.input_schema.contains("\"inputs\"")) << spec.name;
    if (spec.name == "tools") {
      EXPECT_TRUE(spec.description.contains("project(")) << spec.description;
      EXPECT_TRUE(spec.description.contains("add_note")) << spec.description;
    }
  }
  EXPECT_EQ(catalog.FamilyTool("project", "add_note", ModelRole::Main),
            "add_note");
  std::vector<std::string> scoped;
  for (const auto& spec : catalog.ModelSpecs(ModelRole::ScopedHelper)) {
    scoped.push_back(spec.name);
    if (spec.name == "read") {
      for (const auto* path : {"artifact:", "result:", "/attached/"})
        EXPECT_FALSE(spec.input_schema.contains(path)) << path;
      EXPECT_TRUE(spec.input_schema.contains("run:"));
    }
  }
  EXPECT_TRUE(std::ranges::contains(scoped, "read"));
  EXPECT_TRUE(std::ranges::contains(scoped, "edit"));
  EXPECT_FALSE(std::ranges::contains(scoped, "project_shell"));
  for (const auto* blocked : {"project_shell", "project_copy",
                              "attached_folder_read", "tool_result_read",
                              "artifact_read"})
    EXPECT_FALSE(catalog.Allows(blocked, ModelRole::ScopedHelper)) << blocked;
  EXPECT_THROW(catalog.FamilyTool("project", "add_note", ModelRole::ScopedHelper),
               host::Failure);
}

TEST(AgentCatalog, ReadPathsNameTheRecordTheyRead) {
  const Catalog catalog;
  const auto resolve = [&](const std::string& path) {
    const auto call = catalog.ResolveCall(
        {"1", "read", json::Encode(json::Members{{"path", json::Quote(path)}})},
        ModelRole::Main);
    return std::pair{call.name, json::Object(call.arguments)};
  };
  EXPECT_EQ(resolve("definitions/a/main.py").first, "project_file_read");
  EXPECT_EQ(resolve("/Users/x/data/a.csv").first, "attached_folder_read");
  EXPECT_EQ(resolve("demo:").first, "demo_list");
  EXPECT_EQ(resolve("demo:en/index.json").first, "demo_read");
  const auto [ref_tool, ref_args] = resolve("reference:cards.md");
  EXPECT_EQ(ref_tool, "reference_read");
  EXPECT_EQ(json::Text(ref_args, "path"), "cards.md");
  EXPECT_EQ(resolve("result:12").first, "tool_result_read");
  EXPECT_EQ(resolve("run:").first, "run_history");
  const std::string run = "run:b8f65325-3c3c-4415-bd77-0bea910f4b27";
  EXPECT_EQ(resolve(run).first, "run_status");
  const auto [record, record_args] = resolve(run + "/outer/inner");
  EXPECT_EQ(record, "run_record");
  EXPECT_EQ(json::Text(record_args, "run_id"), run.substr(4));
  EXPECT_EQ(json::Get(record_args, "card"), R"({"segments":["outer","inner"]})");
  EXPECT_EQ(json::Get(record_args, "follow_latest"), "true");
  EXPECT_EQ(json::Text(resolve(run + "/a#3").second, "invocation"), "3");
  const auto [log, log_args] = resolve(run + "/a#3.build");
  EXPECT_EQ(log, "log_range");
  EXPECT_EQ(json::Text(log_args, "stream"), "build");
  EXPECT_EQ(json::Text(resolve(run + ".log").second, "stream"), "journal");
  EXPECT_EQ(resolve("artifact:u").first, "artifact_list");
  EXPECT_EQ(json::Text(resolve("artifact:u/plots/a.png").second, "member"),
            "plots/a.png");
  EXPECT_THROW(resolve(run + "/Bad"), host::Failure);
}

TEST(AgentCatalog, EditAndRunTakeTheirShortForms) {
  const Catalog catalog;
  const auto edit = catalog.ResolveCall(
      {"1", "edit", R"({"path":"tsugumi.json","old_string":"a","new_string":"b"})"},
      ModelRole::Main);
  EXPECT_EQ(edit.name, "project_edit");
  EXPECT_EQ(edit.arguments,
            R"({"edits":[{"file_path":"tsugumi.json","new_string":"b","old_string":"a"}]})");
  const auto schema = json::Object(catalog.Find("run")->spec.input_schema);
  const auto fields = json::Object(schema.at("properties"));
  EXPECT_EQ(json::Get(json::Object(fields.at("mode")), "enum"), R"(["workflow","experiment"])");
  EXPECT_TRUE(schema.at("required").contains(R"("mode")"));
  for (const auto* field : {"card", "propagate", "from_run", "invocation"})
    EXPECT_TRUE(fields.contains(field));
  const auto run = catalog.ResolveCall({"1", "run", R"({"card":"group/fit"})"},
                                       ModelRole::ScopedHelper);
  const auto trial = catalog.ResolveCall(
      {"1", "tools",
       R"({"family":"runs","action":"probe","arguments":{"card":"group/fit"}})"},
      ModelRole::ScopedHelper);
  EXPECT_EQ(run.arguments, R"({"card":{"segments":["group","fit"]}})");
  EXPECT_EQ(trial.name, "probe");
  EXPECT_EQ(trial.arguments, run.arguments);
  EXPECT_EQ(catalog.FamilyTool("sdk", "prefetch", ModelRole::Main), "prefetch");
  EXPECT_THROW(catalog.FamilyTool("sdk", "prefetch", ModelRole::ScopedHelper),
               host::Failure);
  for (const auto* field : {"inputs", "reuse_recorded"})
    EXPECT_FALSE(fields.contains(field));
}

TEST(AgentCatalog, AttachedFoldersHaveNoProjectRPC) {
  const Catalog catalog;
  EXPECT_NE(catalog.Find("attached_folder_read"), nullptr);
  EXPECT_THROW(EncodeProjectRequest("attached_folder_read",
                                    R"({"folder":"/ungranted","path":""})", 1),
               std::runtime_error);
}

}  // namespace
}  // namespace tsugumi::agent
