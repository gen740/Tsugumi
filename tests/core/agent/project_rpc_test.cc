// Scenarios exercise only the public Agent RPC through the shipped client.
#include <unistd.h>

#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <sstream>

#include "agent/tool_types.hh"
#include "project_fixture.hh"
#include "tsugumi/util/crypto.hh"
#include "tsugumi/util/json_object.hh"

#ifndef __APPLE__
#endif

#include "tsugumi/protocol/tsugumi_generated.h"

namespace tsugumi::test {
namespace {

TEST_F(AgentProjectFixture, PatchSourceReadsPastTheFirstFilePage) {
  const auto dir = directory.path / "project";
  const std::string path = "definitions/plan/src/notes.txt";
  Write(dir / "definitions/plan/_card.json",
        R"({"type":"draft","symbol":"pencil.and.outline"})");
  std::string source(1048576 + 17, 'x');
  Write(dir / path, source);
  StartProject();
  const auto conv = Session();
  const auto rev =
      JsonString(JsonString(Inspect(conv).View(), "/text"), "/value/rev");
  const auto args =
      R"({"base_rev":)" + Quote(rev) +
      R"(,"changes":[{"value_type":"PatchSource","value":{"path":)" +
      Quote(path) + R"(,"base_hash":)" + Quote(crypto::sha256_hex(source)) +
      R"(,"patches":[{"offset":"262144","remove":"1","text":"y"},)"
      R"({"offset":"1048576","remove":"1","text":"z"}]}}]})";
  const auto result = Tool(conv, "project_save", args);
  ASSERT_FALSE(result.Failure()) << result.Code();
  source[262144] = 'y';
  source[1048576] = 'z';
  EXPECT_TRUE(Read(dir / path) == source);
}

class CancelledCopy : public AgentProjectFixture,
                      public ::testing::WithParamInterface<bool> {};

TEST_F(AgentProjectFixture, TemplateStoresCopyWholeGraphsWithFreshIds) {
  StartProject();
  const auto folder = directory.path / "sample-template";
  Write(
      folder / "start/_card.json",
      R"({"type":"code","symbol":"slider.horizontal.3","inputs":[],"maxRuns":1,"reuseWorker":false,"timeoutSeconds":0,"buildTimeoutSeconds":0,"recordLogs":"project","recordIO":"project","sandbox":{"filesystem":true,"pid":true,"ipc":true,"identity":true,"limits":{"cpu":0,"memoryMiB":0}},"grants":{"network":false,"gui":false},"systems":["aarch64-linux"]})");
  Write(folder / "start/README.md", host::CardReadme("start"));
  Write(folder / "start/params.nix", "{ value = 1.0; }");
  Write(folder / "start/_outputs.fbs",
        "namespace sample; table Value { value:double; } "
        "table Outputs { value:Value (required); } root_type Outputs;");
  Write(folder / "plan/_card.json",
        R"({"type":"draft","symbol":"pencil.and.outline"})");
  Write(folder / "plan/README.md", host::CardReadme("plan"));
  Write(folder / "plan/src/notes.txt", "source");
  Write(
      folder / "tsugumi.json",
      FixtureProjectDocument(
          R"({"canvas":{"cards":[{"id":"start"},{"id":"plan"}],"connections":[{"from":{"card":"start","port":"value"},"to":{"card":"plan"}}]}})"));
  Write(folder / "layout.bin",
        FixtureLayout(R"({"cards":{"start":{"x":0,"y":0},"plan":{"x":250,"y":30}}})"));
  H::TemplateAddT addition;
  addition.name = "Shared name";
  H::TemplateFolderT local;
  local.path = folder.string();
  addition.source.Set(local);
  auto operate = [&](const H::ProjectOperationBodyUnion& body,
                     const std::string& op) {
    H::ProjectOperateRequestT request;
    request.project_id = project_id;
    request.op_id = op;
    request.body = body;
    return Call(*host, H::RequestPayload::ProjectOperateRequest,
                [&](Builder& b) {
                  return H::ProjectOperateRequest::Pack(b, &request).Union();
                });
  };
  auto list = [&] {
    return Call(*host, H::RequestPayload::TemplateListRequest, [&](Builder& b) {
      return H::CreateTemplateListRequest(b, b.CreateString(project_id))
          .Union();
    });
  };
  H::ProjectOperationBodyUnion body;
  body.Set(addition);
  const auto added = operate(body, "add-template");
  ASSERT_TRUE(added.Code().empty()) << added.View();
  ASSERT_EQ(added.HostValue()
                ->value_as_ProjectOperationResult()
                ->reply()
                ->value_type(),
            Tsugumi::RPC::ReplyPayload::SaveResult);
  const auto disk = directory.path / "project";
  ASSERT_TRUE(std::filesystem::is_regular_file(
      disk / "templates/Shared name/plan/src/notes.txt"));
  EXPECT_FALSE(std::filesystem::exists(disk / "definitions/plan"));

  Write(folder / "plan/src/notes.txt", "host source");
  H::HostTemplateAddRequestT add_host;
  add_host.addition = std::make_unique<H::TemplateAddT>(addition);
  auto add_to_host = [&] {
    return Call(*host, H::RequestPayload::HostTemplateAddRequest,
                [&](Builder& b) {
                  return H::HostTemplateAddRequest::Pack(b, &add_host).Union();
                });
  };
  EXPECT_TRUE(add_to_host().Code().empty());
  EXPECT_EQ(add_to_host().Code(), "value_conflict");

  const auto listed = list();
  ASSERT_TRUE(listed.Code().empty()) << listed.View();
  const auto* entries = listed.HostValue()->value_as_TemplateList()->entries();
  ASSERT_EQ(entries->size(), 2u);
  EXPECT_EQ(entries->Get(0)->store(), H::TemplateStore::Project);
  EXPECT_EQ(entries->Get(1)->store(), H::TemplateStore::Host);
  for (const auto* entry : *entries)
    EXPECT_EQ(entry->name()->str(), addition.name);

  H::ProjectTemplateCopyT copy;
  copy.name = addition.name;
  copy.x = 10;
  copy.y = 20;
  auto success = [&](H::TemplateStore store, const std::string& op) {
    copy.store = store;
    body.Set(copy);
    const auto replied = operate(body, op);
    ASSERT_TRUE(replied.Code().empty()) << replied.View();
    const auto* reply =
        replied.HostValue()->value_as_ProjectOperationResult()->reply();
    const auto* failure = reply->value_as_Failure();
    ASSERT_EQ(reply->value_type(), Tsugumi::RPC::ReplyPayload::SaveResult)
        << op << (failure && failure->diagnostic()
                      ? ": " + failure->diagnostic()->str()
                      : "");
  };
  success(H::TemplateStore::Project, "project-copy");
  success(H::TemplateStore::Project,
          "project-copy");  // Replay uses the same IDs.
  success(H::TemplateStore::Host, "host-copy");
  const auto document = Read(disk / "tsugumi.json");
  namespace json = tsugumi::json;
  const auto graph = json::Object(json::Object(document).at("canvas"));
  EXPECT_EQ(json::Array(graph.at("cards")).size(), 4u);
  const auto wires = json::Array(graph.at("connections"));
  ASSERT_EQ(wires.size(), 2u);
  auto endpoint = [&](size_t index, const char* end) {
    return json::Text(json::Object(json::Object(wires[index]).at(end)), "card");
  };
  EXPECT_NE(endpoint(0, "from"), endpoint(1, "from"));
  EXPECT_NE(endpoint(0, "to"), endpoint(1, "to"));
  EXPECT_EQ(Read(disk / "definitions" / endpoint(0, "to") / "src/notes.txt"),
            "source");
  EXPECT_EQ(Read(disk / "definitions" / endpoint(1, "to") / "src/notes.txt"),
            "host source");
  const auto layout = json::Object(FixtureLayoutText(Read(disk / "layout.bin")));
  const auto positions = json::Array(layout.at("cards"));
  const auto plan = std::find_if(positions.begin(), positions.end(), [&](const auto& raw) {
    return json::Text(json::Object(raw), "key") == endpoint(0, "to");
  });
  ASSERT_NE(plan, positions.end());
  EXPECT_EQ(std::stod(json::Object(*plan).at("x")), 260);

  copy.name = "../outside";
  body.Set(copy);
  EXPECT_EQ(operate(body, "unsafe-template").Code(), "invalid_request");
  copy.name = "missing";
  body.Set(copy);
  EXPECT_EQ(operate(body, "stale-template").Code(), "not_found");
  EXPECT_EQ(Read(disk / "tsugumi.json"), document);
}

TEST_F(AgentProjectFixture, AgentTemplateWritesRespectExclusions) {
  const auto folder = directory.path / "picked-template";
  Write(folder / "start/_card.json",
        R"({"type":"trigger","symbol":"play.circle"})");
  Write(folder / "start/README.md", host::CardReadme("start"));
  Write(directory.path / "project/templates/private/start/_card.json",
        R"({"type":"trigger","symbol":"play.circle"})");
  Write(directory.path / "project/templates/private/start/README.md",
        host::CardReadme("start"));
  StartProject(
      false,
      R"({"name":"Templates","nixPath": [],"agentExclude":["templates/private"],"canvas":{"cards":[],"connections":[]}})");
  const auto conversation = Session();

  const auto arguments = tsugumi::json::Encode(
      tsugumi::json::Members{{"store", Quote("project")},
                             {"name", Quote("chosen")},
                             {"path", Quote(folder.string())}});
  // Template folders change through the template tools, not project_edit.
  const auto edited = Tool(
      conversation, "project_edit",
      R"({"edits":[{"file_path":"templates/other/start/_card.json","expect_missing":true,"put":"{}"}]})");
  EXPECT_EQ(JsonString(JsonString(edited.View(), "/text"), "/value/kind"),
            "permission_denied")
      << edited.View();

  const auto added = Tool(conversation, "template_add", arguments, "add");
  ASSERT_TRUE(added.Code().empty()) << added.View();
  EXPECT_EQ(JsonString(JsonString(added.View(), "/text"), "/reply"),
            "SaveResult")
      << added.View();
  EXPECT_EQ(Read(directory.path / "project/templates/chosen/start/_card.json"),
            R"({"type":"trigger","symbol":"play.circle"})");

  const auto listed = Tool(conversation, "template_list", "{}");
  ASSERT_TRUE(listed.Code().empty()) << listed.View();
  const auto listing = JsonString(listed.View(), "/text");
  EXPECT_EQ(JsonString(listing, "/value/entries/0/store"), "project");
  EXPECT_EQ(JsonString(listing, "/value/entries/0/name"), "chosen");
  EXPECT_FALSE(listing.contains("private"));
  const auto copied = Tool(
      conversation, "tools",
      R"({"family":"templates","action":"copy","arguments":{"store":"project","name":"chosen"}})");
  EXPECT_EQ(JsonString(JsonString(copied.View(), "/text"), "/reply"),
            "SaveResult")
      << copied.View();
  const auto hidden = Tool(conversation, "template_copy",
                           R"({"store":"project","name":"private"})");
  EXPECT_EQ(JsonString(JsonString(hidden.View(), "/text"), "/value/kind"),
            "not_found")
      << hidden.View();
}

TEST_F(AgentProjectFixture, NestedLockUpdateCannotChangeRootPins) {
  StartProject();
  const auto result = Tool(
      Session(), "tools",
      R"({"family":"sdk","action":"lock_update","arguments":{"project_path":"externals/child"}})");
  EXPECT_EQ(JsonString(JsonString(result.View(), "/text"), "/value/kind"),
            "invalid_request") << result.View();
}

TEST_F(AgentProjectFixture, MissingCollectSchemaReportsTypedFailureAndPath) {
  Write(
      directory.path / "project/definitions/share/_card.json",
      R"({"type":"collect","symbol":"line.3.horizontal.decrease","maxRuns":1,"recordIO":"project"})");
  Write(directory.path / "project/definitions/share/README.md",
        host::CardReadme("share"));
  StartProject();
  const auto conversation = Session();
  for (const auto* tool : {"project_file_read", "project_file_list"}) {
    for (const auto* file : {"_outputs.fbs", "_inputs.fbs"}) {
      const auto path = "definitions/share/" + std::string(file);
      const auto reply =
          Tool(conversation, tool, "{\"path\":" + Quote(path) + "}",
               std::string(tool) + file);
      ASSERT_TRUE(reply.Code().empty()) << reply.View();
      const auto raw = JsonString(reply.View(), "/text");
      EXPECT_EQ(JsonString(raw, "/reply"), "Failure");
      EXPECT_EQ(JsonString(raw, "/value/kind"), "not_found");
      EXPECT_EQ(JsonString(raw, "/value/args/0/key"), "path");
      EXPECT_EQ(JsonString(raw, "/value/args/0/value"), path);
    }
  }
  // Stat reports exists=false rather than a failure; preserve that contract.
  const auto stat = Tool(conversation, "project_file_stat",
                         R"({"path":"definitions/share/_outputs.fbs"})");
  const auto raw = JsonString(stat.View(), "/text");
  EXPECT_EQ(JsonString(raw, "/reply"), "SourceInfo");
  EXPECT_FALSE(JsonBool(raw, "/value/exists"));
}

TEST_F(AgentProjectFixture, CopiesVersionCardAndFilesAcrossBranches) {
  const auto root = directory.path / "project";
  const std::string binary{"a\0b", 3};
  Write(root / "definitions/data/_card.json",
        R"({"type":"draft","symbol":"none"})");
  Write(root / "definitions/data/seed.bin", binary);
  StartProject();
  const auto conversation = Session();
  const auto rev = [&] {
    return JsonString(JsonString(Inspect(conversation).View(), "/text"),
                      "/value/rev");
  };
  const auto invoke = [&](const std::string& name, json::Members args) {
    const auto result = Tool(conversation, name, json::Encode(args));
    EXPECT_TRUE(result.Code().empty()) << result.View();
    EXPECT_FALSE(JsonBool(result.View(), "/isError")) << result.View();
    return JsonString(result.View(), "/text");
  };
  const auto head = [&] {
    return JsonString(invoke("version_graph", {}), "/value/head");
  };
  const auto mark = [&](const std::string& name) {
    return JsonString(invoke("version_mark",
                             {{"name", Quote(name)}, {"message", Quote(name)}}),
                      "/value/commit");
  };
  const auto initial = head();
  invoke(
      "project_copy",
      {{"source", Quote("card")},
       {"base_rev", Quote(rev())},
       {"files",
        R"([{"from":"definitions/data/seed.bin","to":"definitions/data/other.bin"}])"}});
  const auto other = mark("other");
  ASSERT_NE(initial, other);
  invoke("version_checkout",
         {{"commit", Quote(initial)}, {"base_rev", Quote(rev())}});
  ASSERT_FALSE(std::filesystem::exists(root / "definitions/data/other.bin"));
  invoke(
      "project_copy",
      {{"source", Quote("version")},
       {"from_commit", Quote(other)},
       {"base_rev", Quote(rev())},
       {"files",
        R"([{"from":"definitions/data/other.bin","to":"definitions/data/selected.bin"}])"}});
  const auto destination = mark("destination");
  ASSERT_NE(destination, other);
  const json::Members copy{{"source", Quote("version")},
                           {"from_commit", Quote(other)},
                           {"card", Quote("data")},
                           {"id", Quote("candidate")}};
  auto args = copy;
  args["base_rev"] = Quote(rev());
  invoke("project_copy", args);
  EXPECT_EQ(head(), destination);
  EXPECT_EQ(Read(root / "definitions/candidate/other.bin"), binary);
  EXPECT_EQ(Read(root / "definitions/data/selected.bin"), binary);
  EXPECT_FALSE(
      std::filesystem::exists(root / "definitions/candidate/selected.bin"));
  EXPECT_FALSE(std::filesystem::exists(root / "definitions/data/other.bin"));
  const auto canvas =
      json::Object(json::Object(Read(root / "tsugumi.json")).at("canvas"));
  EXPECT_EQ(json::Array(canvas.at("cards")).size(), 2u);
  const auto unchanged = rev();
  args["base_rev"] = Quote(unchanged);
  const auto collision = Tool(conversation, "project_copy", json::Encode(args));
  EXPECT_TRUE(!collision.Code().empty() ||
              JsonBool(collision.View(), "/isError"));
  EXPECT_EQ(rev(), unchanged);
}

TEST_F(AgentProjectFixture,
       CopyRefusesAnAttachedRootReplacedAfterItsReadGrant) {
  Write(directory.path / "project/definitions/data/_card.json",
        R"({"type":"draft","symbol":"pencil.and.outline"})");
  StartProject();
  const auto conversation = Session();
  const auto folder = directory.path / "attached";
  Write(folder / "data.csv", "allowed");
  Write(directory.path / "other-project/data.csv", "PRIVATE");
  ASSERT_TRUE(Call(*host, H::RequestPayload::RegisterFolderRequest,
                   [&](Builder& b) {
                     return H::CreateRegisterFolderRequest(
                                b, b.CreateString(project_id),
                                b.CreateString("folder:replace"),
                                b.CreateString(folder.string()))
                         .Union();
                   })
                  .Code()
                  .empty());
  const auto args =
      "{\"source\":\"attached\",\"folder\":" + Quote(folder.string()) +
      R"(,"base_rev":"0","files":[{"from":"data.csv","to":"definitions/data/copied.csv"}]})";
  std::filesystem::rename(folder, directory.path / "previous-attached");
  std::filesystem::create_directory_symlink(directory.path / "other-project",
                                            folder);
  const auto copied = Tool(conversation, "project_copy", args);
  ASSERT_TRUE(copied.Code().empty()) << copied.View();
  EXPECT_TRUE(JsonBool(copied.View(), "/isError"));
  EXPECT_EQ(JsonString(JsonString(copied.View(), "/text"), "/value/kind"),
            "invalid_path");
  EXPECT_FALSE(std::filesystem::exists(directory.path /
                                       "project/definitions/data/copied.csv"));
}

TEST_F(AgentProjectFixture,
       DirectAttachedFolderToolsNeedRegistrationAndTheirOwnReadGrant) {
  StartProject();
  const auto conversation = Session();
  const auto folder = directory.path / "attached";
  Write(folder / "note.txt", "HOST_FOLDER_SENTINEL");
  const auto arguments =
      "{\"folder\":" + Quote(folder.string()) + ",\"path\":\"note.txt\"}";
  EXPECT_EQ(Tool(conversation, "attached_folder_read", arguments).Code(),
            "permission_denied");
  const auto resource = "folder:" + project_id + ":selected";
  const auto registered =
      Call(*host, H::RequestPayload::RegisterFolderRequest, [&](Builder& b) {
        return H::CreateRegisterFolderRequest(b, b.CreateString(project_id),
                                              b.CreateString(resource),
                                              b.CreateString(folder.string()))
            .Union();
      });
  ASSERT_TRUE(registered.Code().empty());
  const auto allowed = Tool(conversation, "attached_folder_read", arguments);
  ASSERT_TRUE(allowed.Code().empty());
  EXPECT_EQ(JsonString(JsonString(allowed.View(), "/text"), "/value/bytes"),
            "HOST_FOLDER_SENTINEL");
  const auto other = directory.path / "unregistered";
  Write(other / "note.txt", "UNGRANTED_SENTINEL");
  EXPECT_EQ(
      Tool(conversation, "attached_folder_read",
           "{\"folder\":" + Quote(other.string()) + ",\"path\":\"note.txt\"}")
          .Code(),
      "permission_denied");
}

TEST_F(AgentProjectFixture,
       ShellEditsAreAgentSavesAndFailedCommandsDoNotApplySources) {
  if (::geteuid() == 0)
    GTEST_SKIP() << "Shell commands require an unprivileged project user";
  Write(directory.path / "project/definitions/edit/_card.json",
        R"({"type":"draft","symbol":"pencil.and.outline"})");
  Write(directory.path / "project/definitions/edit/src/data.txt", "before\n");
  StartProject(true);
  const auto conversation = Session();
  const auto edited = Tool(
      conversation, "project_shell",
      R"({"command":"sed -i.bak 's/before/after/' definitions/edit/src/data.txt; rm definitions/edit/src/data.txt.bak; printf scratch-data > scratch/from-shell"})");
  ASSERT_TRUE(edited.Code().empty()) << edited.View();
  const auto text = JsonString(edited.View(), "/text");
  ASSERT_EQ(JsonUInt(text, "/value/exit_code"), 0u);
  EXPECT_EQ(JsonString(text, "/value/save/origin"), "agent");
  EXPECT_EQ(Read(directory.path / "project/definitions/edit/src/data.txt"),
            "after\n");
  const auto copied = Tool(
      conversation, "project_copy",
      R"({"source":"scratch","base_rev":"1","files":[{"from":"from-shell","to":"definitions/edit/copied.txt"}]})");
  ASSERT_TRUE(copied.Code().empty()) << copied.View();
  EXPECT_EQ(Read(directory.path / "project/definitions/edit/copied.txt"),
            "scratch-data");
  // The command edits the view of tsugumi.json it was given; the save is
  // checked against the document that view came from.
  const auto renamed = Tool(
      conversation, "project_shell",
      R"({"command":"sed -i.bak 's/\"name\": \"[^\"]*\"/\"name\": \"renamed\"/' tsugumi.json; rm tsugumi.json.bak"})");
  ASSERT_TRUE(renamed.Code().empty()) << renamed.View();
  EXPECT_NE(Read(directory.path / "project/tsugumi.json").find("\"renamed\""),
            std::string::npos)
      << renamed.View();
  for (const auto* command :
       {"printf broken > definitions/edit/src/data.txt; exit 7",
        "printf broken > definitions/edit/src/data.txt; timeout 0.1 sleep 20",
        "printf broken > definitions/edit/_card.json",
        "printf broken > tsugumi.json",
        "printf broken > definitions/edit/_outputs.fbs"}) {
    const auto failed =
        Tool(conversation, "project_shell",
             "{\"command\":" + Quote(command) + "}");
    EXPECT_EQ(Read(directory.path / "project/definitions/edit/src/data.txt"),
              "after\n")
        << failed.View();
    EXPECT_EQ(Read(directory.path / "project/definitions/edit/_card.json"),
              R"({"type":"draft","symbol":"pencil.and.outline"})");
  }
  const auto large = Tool(
      conversation, "project_shell",
      R"({"command":"dd if=/dev/zero of=definitions/edit/large.bin bs=65536 count=3 2>/dev/null"})");
  ASSERT_TRUE(large.Code().empty()) << large.View();
  EXPECT_EQ(std::filesystem::file_size(directory.path /
                                       "project/definitions/edit/large.bin"),
            3u * 65536);
  EXPECT_EQ(JsonString(JsonString(large.View(), "/text"),
                       "/value/changed_files/0/size_bytes"),
            std::to_string(3u * 65536));
}

TEST_F(AgentProjectFixture, ShellSeesTrackedDataReadOnlyAndNeverSavesIt) {
  if (::geteuid() == 0)
    GTEST_SKIP() << "Shell commands require an unprivileged project user";
  Write(directory.path / "project/definitions/edit/_card.json",
        R"({"type":"draft","symbol":"pencil.and.outline"})");
  Write(directory.path / "project/data/day.csv", "date,temp\n");
  Write(directory.path / "project/data/sub/more.csv", "more\n");
  Write(directory.path / "project/untracked.csv", "untracked\n");
  StartProject(true, R"({"name":"Project","nixPath":[],"trackedPaths":["data"],"canvas":{"cards":[{"id":"edit"}],"connections":[]}})");
  const auto conversation = Session();
  const auto shell = Tool(
      conversation, "project_shell",
      R"({"command":"cp data/day.csv definitions/edit/day.csv && cat data/sub/more.csv && test ! -e untracked.csv && if printf x >> data/day.csv; then exit 9; fi; printf new > data/new.csv"})");
  ASSERT_TRUE(shell.Code().empty()) << shell.View();
  const auto text = JsonString(shell.View(), "/text");
  ASSERT_EQ(JsonUInt(text, "/value/exit_code"), 0u) << text;
  EXPECT_EQ(JsonString(text, "/value/stdout_bytes"), "more\n");
  // The copy into the Card is saved; the data stays as it was.
  EXPECT_EQ(Read(directory.path / "project/definitions/edit/day.csv"),
            "date,temp\n");
  EXPECT_EQ(Read(directory.path / "project/data/day.csv"), "date,temp\n");
  EXPECT_FALSE(std::filesystem::exists(directory.path / "project/data/new.csv"));
}

TEST_F(AgentProjectFixture, ShellAttachedFoldersAppearInTheWorkspace) {
  if (::geteuid() == 0)
    GTEST_SKIP() << "Shell commands require an unprivileged project user";
  StartProject(true);
  const auto conversation = Session();
  const auto folder = directory.path / "attached";
  Write(folder / "note.txt", "attached-original");
  const auto resource = "folder:" + project_id + ":shell";
  ASSERT_TRUE(Call(*host, H::RequestPayload::RegisterFolderRequest,
                   [&](Builder& b) {
                     return H::CreateRegisterFolderRequest(
                                b, b.CreateString(project_id),
                                b.CreateString(resource),
                                b.CreateString(folder.string()))
                         .Union();
                   })
                  .Code()
                  .empty());
  const auto absent = Tool(conversation, "project_shell",
                           R"({"command":"find attached -type f"})");
  ASSERT_TRUE(absent.Code().empty()) << absent.View();
  EXPECT_FALSE(absent.View().contains("attached-original"));
  const auto read_args =
      "{\"folder\":" + Quote(folder.string()) + ",\"path\":\"note.txt\"}";
  const auto read = Tool(conversation, "attached_folder_read", read_args);
  ASSERT_TRUE(read.Code().empty());
  const auto mount =
      JsonString(JsonString(read.View(), "/text"), "/value/shell_path");
  const auto examined =
      Tool(conversation, "project_shell",
           "{\"command\":" + Quote("cat " + mount + "note.txt") + "}");
  EXPECT_TRUE(examined.View().contains("attached-original")) << examined.View();
  // Writing is up to the folder's own permissions: in the shared VM an
  // attached folder is a read-only share (hostd/src/environment_start.cc).
}

TEST_F(AgentProjectFixture, ProjectToolsReadChangeAndRunWithoutADecision) {
  StartProject();
  const auto conversation = Session();
  const auto read = Inspect(conversation);
  ASSERT_TRUE(read.Code().empty()) << read.View();
  EXPECT_TRUE(read.View().contains("PRIVATE_PROJECT_SENTINEL"));
  const auto id = Tool(conversation, "card_id", R"({"name":"Reserved"})");
  ASSERT_TRUE(id.Code().empty()) << id.View();
  EXPECT_FALSE(JsonBool(id.View(), "/isError")) << id.View();
  const auto listed =
      Call(*human, A::RequestPayload::DecisionListRequest, [&](Builder& b) {
        return A::CreateDecisionListRequest(b, b.CreateString(conversation))
            .Union();
      });
  ASSERT_TRUE(listed.Code().empty());
  const auto* decisions = listed.Value()->value_as_DecisionList()->decisions();
  EXPECT_TRUE(!decisions || decisions->size() == 0);
  // Only the person answers decisions.
  EXPECT_EQ(Call(*external, A::RequestPayload::DecisionResolveRequest,
                 [&](Builder& b) {
                   return A::CreateDecisionResolveRequest(
                              b, b.CreateString("any"), true)
                       .Union();
                 })
                .Code(),
            "permission_denied");
}

TEST_F(AgentProjectFixture, FileReadReportsUnknownToolArguments) {
  StartProject();
  const auto reply = Tool(Session(), "project_file_read",
                          R"({"path":"definitions/initial/params.nix","id":"initial"})");
  ASSERT_EQ(reply.Code(), "invalid_request");
  EXPECT_EQ(reply.Failure()->message()->str(), "Unknown field: id");
}

TEST_F(AgentProjectFixture,
       LookingUpAnOperationPreservesItsId) {
  StartProject();
  const auto conversation = Session();
  const auto unknown =
      Tool(conversation, "operation_get",
           R"({"op_id":"e38fd1b6-72fb-4df9-a91b-e6b8a72c6686"})");
  ASSERT_TRUE(unknown.Code().empty());
  EXPECT_FALSE(JsonBool(unknown.View(), "/isError"));
  const auto lookup = JsonString(unknown.View(), "/text");
  EXPECT_EQ(JsonString(lookup, "/reply"), "OperationResult");
  EXPECT_EQ(JsonString(lookup, "/value/state"), "unknown");
  // A malformed lookup ID must reach the project unchanged, rather than
  // being replaced by the Agent's own mutation ID.
  const auto invalid =
      Tool(conversation, "operation_get", R"({"op_id":"../invalid"})");
  ASSERT_TRUE(invalid.Code().empty());
  EXPECT_TRUE(JsonBool(invalid.View(), "/isError"));
  const auto failure = JsonString(invalid.View(), "/text");
  EXPECT_EQ(JsonString(failure, "/reply"), "Failure");
  EXPECT_EQ(JsonString(failure, "/value/kind"), "invalid_request");
}

TEST_F(AgentProjectFixture,
       ClearingProjectCacheUsesItsPublicRequestWithoutAddingOrigin) {
  StartProject();
  const auto conversation = Session();
  const auto cleared =
      Tool(conversation, "project_cache_clear", "{}", "clear-once");
  ASSERT_TRUE(cleared.Code().empty());
  EXPECT_FALSE(JsonBool(cleared.View(), "/isError"));
  EXPECT_EQ(JsonString(JsonString(cleared.View(), "/text"), "/reply"),
            "ProjectCacheClearResult");
}

TEST_F(AgentProjectFixture, ShellCommandsNeedNoDecision) {
  if (::geteuid() == 0)
    GTEST_SKIP() << "Shell commands require an unprivileged project user";
  StartProject(true);
  const auto conversation = Session();
  const auto result =
      Tool(conversation, "project_shell",
           R"({"command":"printf allowed; printf diagnostic >&2; exit 3"})");
  ASSERT_TRUE(result.Code().empty());
  const auto text = JsonString(result.View(), "/text");
  EXPECT_EQ(JsonString(text, "/reply"), "ProjectShellResult");
  EXPECT_EQ(JsonString(text, "/value/stdout_bytes"), "allowed");
  EXPECT_EQ(JsonString(text, "/value/stderr_bytes"), "diagnostic");
  EXPECT_EQ(JsonUInt(text, "/value/exit_code"), 3u);
}

TEST_F(AgentProjectFixture, ExternalShellBoundsTheReplyAndKeepsBothEnds) {
  if (::geteuid() == 0) GTEST_SKIP();
  StartProject(true);
  const auto result = Tool(Session(), "project_shell",
                           R"({"command":"printf 'HEAD%0100000dTAIL' 0"})");
  ASSERT_TRUE(result.Code().empty()) << result.View();
  const auto reply = JsonString(result.View(), "/text");
  ASSERT_LE(reply.size(), agent::kResultBytes);
  const auto output = JsonString(reply, "/value/stdout_bytes");
  EXPECT_TRUE(output.starts_with("HEAD"));
  EXPECT_TRUE(output.ends_with("TAIL"));
  EXPECT_TRUE(JsonBool(reply, "/value/stdout_truncated"));
}

TEST_F(AgentProjectFixture, ShellOriginAndApprovalsFromTheModelHaveNoEffect) {
  if (::geteuid() == 0)
    GTEST_SKIP() << "Shell commands require an unprivileged project user";
  StartProject(true);
  const auto conversation = Session();
  const auto before = Read(directory.path / "project/tsugumi.json");
  Tool(
      conversation, "project_shell",
      R"({"command":"printf forbidden > tsugumi.json","origin":"ui","approved_permissions":["sandbox_off work"],"read_only":false,"hide_credentials":false,"no_project_socket":false})");
  // The host owns these fields and drops the model's copies.
  EXPECT_EQ(Read(directory.path / "project/tsugumi.json"), before);
}

// The shell has no sandbox of its own: the command runs with bash as the
// project's user in its staged workspace, with the project's PATH and Nix
// through the daemon. The VM and the permissions inside it are the boundary.
TEST_F(AgentProjectFixture, ShellRunsAsTheProjectUserInItsWorkspace) {
  if (::geteuid() == 0)
    GTEST_SKIP() << "Shell commands require an unprivileged project user";
  const std::string inherited = std::getenv("PATH") ? std::getenv("PATH") : "";
  const auto remote = std::getenv("NIX_REMOTE");
  const std::string previous = remote ? remote : "";
  ASSERT_EQ(::setenv("NIX_REMOTE", "daemon", 1), 0);
  StartProject(true);
  if (remote)
    ::setenv("NIX_REMOTE", previous.c_str(), 1);
  else
    ::unsetenv("NIX_REMOTE");
  const auto result =
      Tool(Session(), "project_shell",
           R"({"command":"id -u; pwd; printf '%s\n' \"$NIX_REMOTE\" \"$PATH\""})");
  ASSERT_TRUE(result.Code().empty()) << result.View();
  const auto value = JsonString(result.View(), "/text");
  EXPECT_EQ(JsonUInt(value, "/value/exit_code"), 0u) << value;
  std::istringstream lines(JsonString(value, "/value/stdout_bytes"));
  std::string uid, cwd, nix_remote, path;
  std::getline(lines, uid);
  std::getline(lines, cwd);
  std::getline(lines, nix_remote);
  std::getline(lines, path);
  EXPECT_EQ(uid, std::to_string(::geteuid()));
  EXPECT_TRUE(cwd.contains("/.tsugumi/agent-files/")) << cwd;
  EXPECT_TRUE(cwd.contains("/commands/")) << cwd;
  EXPECT_EQ(nix_remote, "daemon");
  EXPECT_EQ(path, inherited);
}

TEST_F(AgentProjectFixture,
       CardPermissionApprovalsBelongToOneCallAndItsArguments) {
  StartProject();
  const auto conversation = Session();
  const auto snapshot = JsonString(Inspect(conversation).View(), "/text");
  const auto revision = JsonString(snapshot, "/value/rev");
  const auto document = FixtureProjectDocument(
      R"({"name":"Permission test","canvas":{"cards":[{"id":"work"}],"connections":[]}})");
  auto save = [&](const std::string& body) {
    return "{\"base_rev\":" + Quote(revision) +
           ",\"changes\":[{\"value_type\":\"SetProject\",\"value\":{\"json\":" +
           Quote(document) +
           "}},{\"value_type\":\"PutDefinition\",\"value\":{\"id\":\"work\","
           "\"card_json\":" +
           Quote(body) + ",\"readme\":" + Quote(host::CardReadme("work")) +
           "}}]}";
  };
  const auto network = save(::tsugumi::test::FixtureCodeCard(
      R"({"grants":{"network":true,"gui":false}})"));
  const auto sandbox = save(::tsugumi::test::FixtureCodeCard(
      R"({"sandbox":{"filesystem":false,"pid":true,"ipc":true,"identity":true,"limits":{"cpu":0,"memoryMiB":0}}})"));
  const auto a = Tool(conversation, "project_save", network, "save-a");
  const auto b = Tool(conversation, "project_save", sandbox, "save-b");
  const auto independent =
      Tool(conversation, "project_save", network, "save-c");
  ASSERT_EQ(a.Code(), "decision_required");
  ASSERT_EQ(b.Code(), "decision_required");
  ASSERT_EQ(independent.Code(), "decision_required");
  ASSERT_FALSE(a.RequestId().empty());
  ASSERT_FALSE(b.RequestId().empty());
  ASSERT_FALSE(independent.RequestId().empty());
  EXPECT_NE(a.RequestId(), b.RequestId());
  EXPECT_NE(a.RequestId(), independent.RequestId());
  const auto repeated = Tool(conversation, "project_save", network, "save-a");
  EXPECT_EQ(repeated.Code(), "decision_required");
  EXPECT_EQ(repeated.RequestId(), a.RequestId());
  ASSERT_TRUE(Call(*human, A::RequestPayload::DecisionResolveRequest,
                   [&](Builder& builder) {
                     return A::CreateDecisionResolveRequest(
                                builder, builder.CreateString(a.RequestId()),
                                true)
                         .Union();
                   })
                  .Code()
                  .empty());
  // Trying B first used to consume A's network approval for sandbox_off.
  const auto still_pending =
      Tool(conversation, "project_save", sandbox, "save-b");
  EXPECT_EQ(still_pending.Code(), "decision_required");
  EXPECT_EQ(still_pending.RequestId(), b.RequestId());
  EXPECT_EQ(Tool(conversation, "project_save", sandbox, "save-a").Code(),
            "conflict");
  const auto still_independent =
      Tool(conversation, "project_save", network, "save-c");
  EXPECT_EQ(still_independent.Code(), "decision_required");
  EXPECT_EQ(still_independent.RequestId(), independent.RequestId());
  const auto result = Tool(conversation, "project_save", network, "save-a");
  ASSERT_TRUE(result.Code().empty());
  ASSERT_FALSE(JsonBool(result.View(), "/isError")) << result.View();
  EXPECT_EQ(Tool(conversation, "project_save", network, "save-a").View(),
            result.View());
  const auto settings =
      Read(directory.path / "project/definitions/work/_card.json");
  EXPECT_TRUE(JsonBool(settings, "/grants/network"));
  EXPECT_FALSE(settings.contains("\"filesystem\":false"));
}

TEST_F(AgentProjectFixture, DiagnosticShellSupportsPythonAsyncioWhenAvailable) {
  if (::geteuid() == 0)
    GTEST_SKIP() << "Shell commands require an unprivileged project user";
  StartProject(true);
  const auto conversation = Session();
  const auto result = Tool(
      conversation, "project_shell",
      R"({"command":"if command -v python3 >/dev/null 2>&1; then python3 -c 'import asyncio; asyncio.run(asyncio.sleep(0))'; else printf PYTHON_UNAVAILABLE; fi"})");
  ASSERT_TRUE(result.Code().empty());
  ASSERT_FALSE(JsonBool(result.View(), "/isError")) << result.View();
  const auto text = JsonString(result.View(), "/text");
  EXPECT_EQ(JsonString(text, "/reply"), "ProjectShellResult");
  EXPECT_EQ(JsonUInt(text, "/value/exit_code"), 0u) << text;
  if (JsonString(text, "/value/stdout_bytes") == "PYTHON_UNAVAILABLE")
    GTEST_SKIP() << "Python is absent from the project shell environment";
  EXPECT_EQ(JsonString(text, "/value/stdout_bytes"), "");
}

TEST_F(AgentProjectFixture, ReloadApprovalCannotWidenADifferentPermissionSet) {
  StartProject();
  const auto conversation = Session();
  const auto snapshot = JsonString(Inspect(conversation).View(), "/text");
  const auto arguments =
      "{\"base_rev\":" + Quote(JsonString(snapshot, "/value/rev")) + "}";
  Write(directory.path / "project/tsugumi.json",
        FixtureProjectDocument(
            R"({"name":"External edit","canvas":{"cards":[{"id":"work"}],"connections":[]}})"));
  const auto definition =
      directory.path / "project/definitions/work/_card.json";
  Write(definition, ::tsugumi::test::FixtureCodeCard(
                        R"({"grants":{"network":true,"gui":false}})"));
  Write(definition.parent_path() / "README.md", host::CardReadme("work"));
  const auto pending =
      Tool(conversation, "project_reload", arguments, "reload-a");
  ASSERT_EQ(pending.Code(), "decision_required");
  ASSERT_FALSE(pending.RequestId().empty());
  ASSERT_TRUE(Call(*human, A::RequestPayload::DecisionResolveRequest,
                   [&](Builder& builder) {
                     return A::CreateDecisionResolveRequest(
                                builder,
                                builder.CreateString(pending.RequestId()), true)
                         .Union();
                   })
                  .Code()
                  .empty());
  Write(
      definition,
      ::tsugumi::test::FixtureCodeCard(
          R"({"sandbox":{"filesystem":false,"pid":true,"ipc":true,"identity":true,"limits":{"cpu":0,"memoryMiB":0}}})"));
  const auto result =
      Tool(conversation, "project_reload", arguments, "reload-a");
  // The same arguments now require different permissions. Like other changed
  // approval targets, this needs a new call rather than consuming the old one.
  EXPECT_EQ(result.Code(), "conflict");
  EXPECT_EQ(JsonString(JsonString(Inspect(conversation).View(), "/text"),
                       "/value/rev"),
            JsonString(snapshot, "/value/rev"));
  EXPECT_EQ(Tool(conversation, "project_reload", arguments, "reload-a").Code(),
            "conflict");
  const auto next = Tool(conversation, "project_reload", arguments, "reload-b");
  ASSERT_EQ(next.Code(), "decision_required");
  ASSERT_FALSE(next.RequestId().empty());
  EXPECT_NE(next.RequestId(), pending.RequestId());
  const auto access =
      Call(*human, A::RequestPayload::DecisionListRequest, [&](Builder& builder) {
        return A::CreateDecisionListRequest(builder,
                                          builder.CreateString(conversation))
            .Union();
      });
  const auto* requests = access.Value()->value_as_DecisionList()->decisions();
  ASSERT_NE(requests, nullptr);
  const auto stale = std::ranges::find_if(*requests, [&](const auto* item) {
    return item->id()->str() == pending.RequestId();
  });
  ASSERT_NE(stale, requests->end());
  EXPECT_EQ((*stale)->state(), A::DecisionState::stale);
  const auto asked = std::ranges::find_if(*requests, [&](const auto* item) {
    return item->id()->str() == next.RequestId();
  });
  ASSERT_NE(asked, requests->end());
  EXPECT_EQ((*asked)->state(), A::DecisionState::pending);
  EXPECT_EQ(
      Tool(conversation, "project_reload", arguments, "reload-b").RequestId(),
      next.RequestId());
  ASSERT_TRUE(Call(*human, A::RequestPayload::DecisionResolveRequest,
                   [&](Builder& builder) {
                     return A::CreateDecisionResolveRequest(
                                builder, builder.CreateString(next.RequestId()),
                                true)
                         .Union();
                   })
                  .Code()
                  .empty());
  EXPECT_EQ(Tool(conversation, "project_reload",
                 R"({"base_rev":0,"different":true})", "reload-b")
                .Code(),
            "conflict");
  const auto reloaded =
      Tool(conversation, "project_reload", arguments, "reload-b");
  ASSERT_TRUE(reloaded.Code().empty());
  ASSERT_FALSE(JsonBool(reloaded.View(), "/isError")) << reloaded.View();
  const auto accepted = JsonString(
      JsonString(Inspect(conversation).View(), "/text"), "/value/rev");
  EXPECT_NE(accepted, JsonString(snapshot, "/value/rev"));
  const auto replay =
      Tool(conversation, "project_reload", arguments, "reload-b");
  ASSERT_TRUE(replay.Code().empty());
  EXPECT_FALSE(JsonBool(replay.View(), "/isError"));
  EXPECT_EQ(JsonString(JsonString(Inspect(conversation).View(), "/text"),
                       "/value/rev"),
            accepted);
}

TEST_F(AgentProjectFixture, ActsOnRunDataAndVersionsRunWithoutADecision) {
  StartProject(
      false,
      R"({"name":"PRIVATE_PROJECT_SENTINEL","agentExclude":[".git",".DS_Store"],"nixPath": [],"canvas":{"cards":[],"connections":[]}})");
  const auto conversation = Session();
  auto act = [&](const std::string& name, const std::string& arguments) {
    SCOPED_TRACE(name);
    const auto result = Tool(conversation, name, arguments, "act-" + name);
    EXPECT_TRUE(result.Code().empty()) << result.View();
    EXPECT_FALSE(JsonBool(result.View(), "/isError")) << result.View();
    return result;
  };
  const auto graph = Tool(conversation, "version_graph", "{}");
  ASSERT_TRUE(graph.Code().empty());
  const auto commit =
      JsonString(JsonString(graph.View(), "/text"), "/value/head");
  ASSERT_FALSE(commit.empty());
  const auto snapshot = JsonString(Inspect(conversation).View(), "/text");
  const auto base_rev = JsonString(snapshot, "/value/rev");
  act("run_history_delete", R"({"ended_before":"1"})");
  act("project_cache_clear", "{}");
  act("version_checkout", "{\"commit\":" + Quote(commit) +
                              ",\"base_rev\":" + Quote(base_rev) + "}");
  act("version_mark",
      R"({"name":"agent-version","message":"Kept when the person asked"})");
  const auto versions = Tool(conversation, "version_graph", "{}");
  namespace J = ::tsugumi::json;
  const auto graph_value = J::Object(
      J::Get(J::Object(JsonString(versions.View(), "/text")), "value"));
  const auto commits = J::Array(J::Get(graph_value, "commits"));
  EXPECT_TRUE(std::ranges::any_of(commits, [](const auto& commit) {
    const auto tags = J::Array(J::Get(J::Object(commit), "tags", "[]"));
    return std::ranges::any_of(tags, [](const auto& tag) {
      return J::String(tag) == "agent-version";
    });
  }));
}

TEST_F(AgentProjectFixture,
       AnnotationReferencesAreReservedAcrossClientsAndRestarts) {
  StartProject();
  auto second = ConnectHost();
  const auto reserve = [&](client::Connection& connection,
                           H::IdentifierKind kind, const std::string& scope,
                           const std::vector<std::string>& occupied) {
    const auto reply =
        Call(connection, H::RequestPayload::IdentifierReserveRequest,
             [&](Builder& b) {
               std::vector<flatbuffers::Offset<flatbuffers::String>> ids;
               for (const auto& id : occupied)
                 ids.push_back(b.CreateString(id));
               return H::CreateIdentifierReserveRequest(
                          b, b.CreateString(project_id), kind,
                          b.CreateString(scope), b.CreateVector(ids))
                   .Union();
             });
    if (!reply.Code().empty()) throw std::runtime_error(reply.Code());
    const auto* value = reply.HostValue()->value_as_Identifier();
    if (!value) throw std::runtime_error("Missing reserved reference");
    return value->id()->str();
  };
  EXPECT_EQ(reserve(*host, H::IdentifierKind::note, "", {"note-1"}), "note-2");
  EXPECT_EQ(reserve(*second, H::IdentifierKind::note, "", {}), "note-3");
  EXPECT_EQ(reserve(*host, H::IdentifierKind::comment, "lorenz", {}), "1");
  EXPECT_EQ(reserve(*second, H::IdentifierKind::comment, "other", {}), "1");
  EXPECT_EQ(reserve(*second, H::IdentifierKind::comment, "lorenz", {}), "2");
  second.reset();
  host.reset();
  human.reset();
  external.reset();
  service.Stop();
  StartHost();
  EXPECT_EQ(reserve(*host, H::IdentifierKind::note, "", {}), "note-4");
  EXPECT_EQ(reserve(*host, H::IdentifierKind::comment, "lorenz", {}), "3");
}


TEST_F(AgentProjectFixture, UnlistedProjectToolsCannotBeCalledExternally) {
  StartProject();
  const auto conversation = Session();
  for (const auto* name : {"view_save", "view_set_visible", "project_open",
                           "session_hello", "run_definition_paths"})
    EXPECT_EQ(Tool(conversation, name, "{}").Code(), "not_found");
}
}  // namespace
}  // namespace tsugumi::test
