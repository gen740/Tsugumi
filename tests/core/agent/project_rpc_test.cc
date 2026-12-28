// Scenarios exercise only the public Agent RPC through the shipped client.
#include <unistd.h>

#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <sstream>

#include "agent/context.hh"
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
  const auto conv = Conversation("patch-pages");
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
  const auto conversation = Conversation("agent-templates");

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
      Conversation("nested-lock"), "tools",
      R"({"family":"sdk","action":"lock_update","arguments":{"project_path":"externals/child"}})");
  EXPECT_EQ(JsonString(JsonString(result.View(), "/text"), "/value/kind"),
            "invalid_request") << result.View();
}

TEST_F(AgentProjectFixture, AnUnfetchableLockInputIsANixFailureTheModelSees) {
  constexpr auto kUrl = "github:unreachable-owner/missing-404";
  StartProject(
      false,
      std::string(R"({"name":"Locks","nixPath":[{"name":"broken","url":")") +
          kUrl + R"("}],"canvas":{"cards":[],"connections":[]}})");
  ModelServer model;
  Configure(model);
  const auto conversation = Conversation("lock-failure");
  // The test evaluator cannot fetch any source, as for a URL that is gone.
  // The lock update is the sdk family's lock_update action.
  model.Queue(AnthropicTool(
      "lock", "tools",
      R"({"family":"sdk","action":"lock_update","arguments":{"name":"broken"}})"));
  model.Queue(AnthropicText("LOCK_FAILURE_REPORTED"));
  ASSERT_TRUE(Send(conversation, "Update the lock.").Code().empty());
  EXPECT_TRUE(WaitUntilIdle(conversation).contains("LOCK_FAILURE_REPORTED"));
  const auto requests = model.Requests();
  ASSERT_EQ(requests.size(), 2u);
  EXPECT_TRUE(requests[1].contains("nix_failed")) << requests[1];
  EXPECT_TRUE(requests[1].contains(kUrl)) << requests[1];
  EXPECT_TRUE(requests[1].contains("cannot fetch sources")) << requests[1];
}

TEST_F(AgentProjectFixture, MissingCollectSchemaReportsTypedFailureAndPath) {
  Write(
      directory.path / "project/definitions/share/_card.json",
      R"({"type":"collect","symbol":"line.3.horizontal.decrease","maxRuns":1,"recordIO":"project"})");
  Write(directory.path / "project/definitions/share/README.md",
        host::CardReadme("share"));
  StartProject();
  const auto conversation = Conversation("missing-schema");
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
  const auto conversation = Conversation("copy-version");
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

TEST_P(CancelledCopy, StopOrDisconnectCancelsThePublicCopyBeforeItCommits) {
  namespace json = tsugumi::json;
  Write(directory.path / "project/definitions/data/_card.json",
        R"({"type":"draft","symbol":"pencil.and.outline"})");
  project_fault = "transfer_gate";
  StartProject();
  const auto conversation = Conversation("cancel-copy");
  const auto folder = directory.path / "attached";
  Write(folder / "large.csv", "x");
  std::filesystem::resize_file(folder / "large.csv", 2u << 16);
  ASSERT_TRUE(Call(*host, H::RequestPayload::RegisterFolderRequest,
                   [&](Builder& b) {
                     return H::CreateRegisterFolderRequest(
                                b, b.CreateString(project_id),
                                b.CreateString("folder:cancel"),
                                b.CreateString(folder.string()))
                         .Union();
                   })
                  .Code()
                  .empty());
  const auto args = json::Encode(json::Members{
      {"source", Quote("attached")},
      {"folder", Quote(folder.string())},
      {"base_rev", Quote("0")},
      {"files",
       R"([{"from":"large.csv","to":"definitions/data/large.csv"}])"}});
  auto copying = std::async(std::launch::async, [&] {
    return Tool(conversation, "project_copy", args);
  });
  const auto staging = directory.path / "project/.tsugumi/document-files";
  const auto marker = directory.path / "project/.tsugumi/transfer.started";
  ASSERT_TRUE(WaitForPath(
      marker, [&] { return std::filesystem::exists(marker); }, project.Pid()));
  ASSERT_EQ(copying.wait_for(0ms), std::future_status::timeout);
  if (GetParam()) {
    external->Close();
    EXPECT_THROW((void)copying.get(), std::runtime_error);
    external = Connect(false);
  } else {
    ASSERT_TRUE(Call(*human, A::RequestPayload::ConversationCancelRequest,
                     [&](Builder& b) {
                       return A::CreateConversationCancelRequest(
                                  b, b.CreateString(conversation))
                           .Union();
                     })
                    .Code()
                    .empty());
    EXPECT_EQ(copying.get().Code(), "cancelled");
  }
  ASSERT_TRUE(WaitForPath(
      staging / "entries", [&] { return std::filesystem::is_empty(staging); },
      project.Pid()));
  EXPECT_EQ(JsonString(JsonString(Inspect(conversation).View(), "/text"),
                       "/value/rev"),
            "0");
  EXPECT_FALSE(std::filesystem::exists(directory.path /
                                       "project/definitions/data/large.csv"));
  EXPECT_TRUE(std::filesystem::is_empty(staging));
}

INSTANTIATE_TEST_SUITE_P(PublicFileCancellation, CancelledCopy,
                         ::testing::Bool());

TEST_F(AgentProjectFixture, StopDuringSuccessfulShellImportDiscardsTheSources) {
  if (::geteuid() == 0)
    GTEST_SKIP() << "Shell commands require an unprivileged project user";
  Write(directory.path / "project/definitions/edit/_card.json",
        R"({"type":"draft","symbol":"pencil.and.outline"})");
  project_fault = "transfer_gate";
  StartProject(true);
  const auto conversation = Conversation("cancel-shell-import");
  auto saving = std::async(std::launch::async, [&] {
    return Tool(
        conversation, "project_shell",
        R"({"command":"dd if=/dev/zero of=definitions/edit/huge.bin bs=1048576 count=0 seek=1 2>/dev/null"})");
  });
  const auto staging = directory.path / "project/.tsugumi/document-files";
  const auto marker = directory.path / "project/.tsugumi/transfer.started";
  ASSERT_TRUE(WaitForPath(
      marker, [&] { return std::filesystem::exists(marker); }, project.Pid()));
  ASSERT_TRUE(Call(*human, A::RequestPayload::ConversationCancelRequest,
                   [&](Builder& b) {
                     return A::CreateConversationCancelRequest(
                                b, b.CreateString(conversation))
                         .Union();
                   })
                  .Code()
                  .empty());
  EXPECT_EQ(saving.get().Code(), "cancelled");
  ASSERT_TRUE(WaitForPath(
      staging / "entries", [&] { return std::filesystem::is_empty(staging); },
      project.Pid()));
  EXPECT_EQ(JsonString(JsonString(Inspect(conversation).View(), "/text"),
                       "/value/rev"),
            "0");
  EXPECT_FALSE(std::filesystem::exists(directory.path /
                                       "project/definitions/edit/huge.bin"));
}

TEST_F(AgentProjectFixture,
       CopyRefusesAnAttachedRootReplacedAfterItsReadGrant) {
  Write(directory.path / "project/definitions/data/_card.json",
        R"({"type":"draft","symbol":"pencil.and.outline"})");
  StartProject();
  const auto conversation = Conversation("replaced-root");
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

TEST_F(AgentProjectFixture, LargeReadsReachTheModelAsLinePages) {
  const auto source = directory.path / "project/definitions/data/src/large.txt";
  Write(directory.path / "project/definitions/data/_card.json",
        R"({"type":"draft","symbol":"pencil.and.outline"})");
  std::string text;
  for (int line = 1; line <= 20000; ++line)
    text += "line " + std::to_string(line) + "\n";
  Write(source, text);
  StartProject();
  const auto conversation = Conversation("model-read-page");
  ModelServer model;
  model.Queue(AnthropicTool("page", "read",
                            R"({"path":"definitions/data/src/large.txt"})"));
  model.Queue(AnthropicText("Read a bounded page."));
  Configure(model);
  ASSERT_TRUE(Send(conversation, "Read the source page.").Code().empty());
  WaitUntilIdle(conversation);
  const auto requests = model.Requests();
  ASSERT_EQ(requests.size(), 2u);
  const auto result = JsonString(requests[1], "/messages/2/content/0/content");
  ASSERT_LE(result.size(), agent::kResultBytes);
  EXPECT_TRUE(result.starts_with("line 1\nline 2\n")) << result.substr(0, 80);
  // The page ends with the line the next one starts at.
  const auto note = result.substr(result.rfind("\n[Lines 1-"));
  const auto at = note.find("offset ") + 7;
  const auto next = note.substr(at, note.find(' ', at) - at);
  EXPECT_TRUE(note.contains(" of 20000;")) << note;
  model.Queue(AnthropicTool(
      "next-page", "read",
      R"({"path":"definitions/data/src/large.txt","limit":2,"offset":)" + next +
          "}"));
  model.Queue(AnthropicText("Continued the read."));
  ASSERT_TRUE(
      Send(conversation, "Continue the page.", "turn-2").Code().empty());
  WaitUntilIdle(conversation);
  const auto continued =
      JsonString(model.Requests().back(), "/messages/6/content/0/content");
  const auto first = std::stoi(next);
  EXPECT_TRUE(continued.starts_with("line " + std::to_string(first) +
                                    "\nline " + std::to_string(first + 1) +
                                    "\n\n[Lines " + next + "-"))
      << continued;
}

TEST_F(AgentProjectFixture, LongReadLinesContinueAtACharacterBoundary) {
  const auto prefix = std::string(16383, 'x');
  Write(directory.path / "project/definitions/data/_card.json",
        R"({"type":"draft","symbol":"pencil.and.outline"})");
  Write(directory.path / "project/definitions/data/src/line.txt",
        prefix + "終tail");
  StartProject();
  const auto conversation = Conversation("long-line");
  ModelServer model;
  model.Queue(AnthropicTool("head", "read",
                            R"({"path":"definitions/data/src/line.txt"})"));
  model.Queue(AnthropicTool("tail", "read",
                            R"({"path":"definitions/data/src/line.txt","offset":2})"));
  model.Queue(AnthropicText("Read both pages."));
  Configure(model);
  ASSERT_TRUE(Send(conversation, "Read both pages.").Code().empty());
  WaitUntilIdle(conversation);
  const auto requests = model.Requests();
  ASSERT_EQ(requests.size(), 3u);
  const auto head = JsonString(requests[1], "/messages/2/content/0/content");
  EXPECT_TRUE(head.starts_with(prefix + "\n[Lines ")) << head.substr(prefix.size());
  EXPECT_TRUE(head.contains("offset 2 continues"));
  EXPECT_TRUE(JsonString(requests[2], "/messages/4/content/0/content")
                  .starts_with("終tail\n"));
}

// A helper's workspace links its own scratch. The shell has no sandbox of its
// own, so this is the helper's working layout, not a boundary: other
// scratch folders belong to the same project user.
TEST_F(AgentProjectFixture, HelperShellWorkspaceHasItsOwnScratch) {
  if (::geteuid() == 0)
    GTEST_SKIP() << "Shell commands require an unprivileged project user";
  Write(directory.path / "project/definitions/own/_card.json",
        R"({"type":"draft","symbol":"pencil.and.outline"})");
  StartProject(true);
  const auto conversation = Conversation("private-helper-shell");
  const auto root =
      directory.path / "project/.tsugumi/agent-files" / conversation;
  Write(root / "scratch/secret", "PARENT_SCRATCH_SENTINEL");
  const auto sibling = root / "helpers" / "sibling.0." / "scratch/secret";
  Write(sibling, "SIBLING_SCRATCH_SENTINEL");
  ModelServer model;
  const auto command = "printf HELPER_SHELL_STARTED; cat scratch/secret";
  model.Queue(AnthropicTool("scratch", "project_shell",
                                  "{\"command\":" + Quote(command) + "}"));
  model.Queue(AnthropicText("Checked scratch."));
  Configure(model);
  ASSERT_TRUE(
      Tool(
          conversation, "delegate",
          R"({"tasks":[{"name":"shell","instruction":"Inspect scratch.","read_cards":[],"write_cards":[],"run_cards":[]}]})",
          "private-shell")
          .Code()
          .empty());
  const auto requests = model.Requests();
  ASSERT_EQ(requests.size(), 2u);
  const auto result = JsonString(requests[1], "/messages/2/content/0/content");
  EXPECT_EQ(JsonString(result, "/reply"), "ProjectShellResult") << result;
  EXPECT_FALSE(requests[1].contains("PARENT_SCRATCH_SENTINEL"));
  EXPECT_FALSE(requests[1].contains("SIBLING_SCRATCH_SENTINEL"));
  EXPECT_EQ(JsonString(result, "/value/stdout_bytes"), "HELPER_SHELL_STARTED");
  EXPECT_EQ(JsonUInt(result, "/value/exit_code"), 1u);
}

TEST_F(AgentProjectFixture, HelpersCannotCopyParentOrSiblingScratch) {
  namespace json = tsugumi::json;
  Write(directory.path / "project/definitions/own/_card.json",
        R"({"type":"draft","symbol":"pencil.and.outline"})");
  StartProject();
  const auto conversation = Conversation("private-helper-scratch");
  const auto private_root =
      directory.path / "project/.tsugumi/agent-files" / conversation;
  Write(private_root / "scratch/parent.csv", "PARENT_PRIVATE");
  const auto identity = std::string("scratch-helper-a.0.");
  Write(private_root / "helpers" / identity / "scratch/own.csv",
        "HELPER_PRIVATE");
  ModelServer model;
  model.Queue(AnthropicTool("parent", "tools", Family("project", "copy", R"({"source":"scratch","base_rev":"0","files":[{"from":"parent.csv","to":"definitions/own/leaked-parent.csv"}]})")));
  model.Queue(AnthropicTool("own", "tools", Family("project", "copy", R"({"source":"scratch","base_rev":"0","files":[{"from":"own.csv","to":"definitions/own/own.csv"}]})")));
  model.Queue(AnthropicText("first helper done"));
  Configure(model);
  const auto task =
      R"({"tasks":[{"name":"private","instruction":"Copy only available files.","read_cards":[],"write_cards":["own"],"run_cards":[]}]})";
  ASSERT_TRUE(
      Tool(conversation, "delegate", task, "scratch-helper-a").Code().empty());
  EXPECT_FALSE(std::filesystem::exists(
      directory.path / "project/definitions/own/leaked-parent.csv"));
  EXPECT_EQ(Read(directory.path / "project/definitions/own/own.csv"),
            "HELPER_PRIVATE");
  model.Queue(AnthropicTool("sibling", "tools", Family("project", "copy", R"({"source":"scratch","base_rev":"1","files":[{"from":"own.csv","to":"definitions/own/leaked-sibling.csv"}]})")));
  model.Queue(AnthropicText("second helper done"));
  ASSERT_TRUE(
      Tool(conversation, "delegate", task, "scratch-helper-b").Code().empty());
  EXPECT_FALSE(std::filesystem::exists(
      directory.path / "project/definitions/own/leaked-sibling.csv"));
  const auto requests = model.Requests();
  ASSERT_EQ(requests.size(), 5u);
  EXPECT_TRUE(JsonBool(requests[1], "/messages/2/content/0/is_error"));
  EXPECT_FALSE(JsonBool(requests[2], "/messages/4/content/0/is_error"));
  EXPECT_TRUE(JsonBool(requests[4], "/messages/2/content/0/is_error"));
}

using NestedFileFixture = AgentProjectFixture;

// Exercise real nested Helpers::RunHelper boundaries, not synthetic scopes.
TEST_F(NestedFileFixture, NestedScratchIsPrivateToEachHelperAtEveryDepth) {
  if (::geteuid() == 0)
    GTEST_SKIP() << "Shell commands require an unprivileged project user";
  namespace json = ::tsugumi::json;
  Write(directory.path / "project/definitions/own/_card.json",
        R"({"type":"draft","symbol":"pencil.and.outline"})");
  StartProject(true);
  const auto conversation = Conversation("nested-private-scratch");
  const auto root =
      directory.path / "project/.tsugumi/agent-files" / conversation;
  const auto outer = std::string("scratch-tree.0.");
  const auto parent = outer + "1.0.";
  const auto child = parent + "2.0.";
  const auto sibling = parent + "3.0.";
  const auto scratch = [&](const std::string& identity) {
    return root / "helpers" / identity / "scratch";
  };
  Write(root / "scratch/secret", "MAIN_PRIVATE");
  Write(scratch(sibling) / "sibling-only", "SIBLING_PRIVATE");
  const auto task = [](const std::string& name, int depth, int count) {
    return json::Encode(json::Members{
        {"tasks",
         json::Encode(std::vector<std::string>{json::Encode(
             json::Members{{"name", Quote(name)},
                           {"instruction", Quote("Exercise private scratch.")},
                           {"read_cards", "[]"},
                           {"write_cards", R"(["own"])"},
                           {"run_cards", "[]"},
                           {"depth", std::to_string(depth)},
                           {"count", std::to_string(count)}})})}});
  };
  const auto copy = [](const std::string& from, const std::string& to,
                       int rev) {
    return json::Encode(json::Members{
        {"source", Quote("scratch")},
        {"base_rev", Quote(std::to_string(rev))},
        {"files",
         json::Encode(std::vector<std::string>{json::Encode(
             json::Members{{"from", Quote(from)},
                           {"to", Quote("definitions/own/" + to)}})})}});
  };
  // Each helper's workspace links only its own scratch; other helpers'
  // folders are the same project user's and are not checked by path.
  const auto hidden = [](const std::filesystem::path&) { return std::string(); };
  const auto shell = [](const std::string& id, const std::string& command) {
    return AnthropicTool(id, "project_shell",
                               "{\"command\":" + Quote(command) + "}");
  };
  ModelServer model;
  model.Queue(AnthropicTool("parent", "delegate", task("parent", 1, 2)));
  model.Queue(
      shell("parent-secret", "printf PARENT_PRIVATE > scratch/parent-only"));
  model.Queue(AnthropicTool("child", "delegate", task("child", 0, 0)));
  model.Queue(
      shell("child-secret", hidden(root / "scratch/secret") +
                                hidden(scratch(parent) / "parent-only") +
                                hidden(scratch(sibling) / "sibling-only") +
                                "test ! -r scratch/parent-only && test ! -r "
                                "../scratch/parent-only && "
                                "printf CHILD_PRIVATE > scratch/child-only && "
                                "printf CHILD_ISOLATED"));
  model.Queue(AnthropicTool("copy-parent", "tools", Family("project", "copy", copy("parent-only", "leak-parent", 0))));
  model.Queue(AnthropicTool("copy-own", "tools", Family("project", "copy", copy("child-only", "child.txt", 0))));
  model.Queue(AnthropicText("Child finished."));
  model.Queue(AnthropicTool("sibling", "delegate", task("sibling", 0, 0)));
  model.Queue(
      shell("sibling-secret",
            hidden(scratch(parent) / "parent-only") +
                hidden(scratch(child) / "child-only") +
                "test ! -r scratch/child-only && cat scratch/sibling-only"));
  model.Queue(AnthropicTool("copy-child", "tools", Family("project", "copy", copy("child-only", "leak-sibling", 1))));
  model.Queue(AnthropicTool("copy-own", "tools", Family("project", "copy", copy("sibling-only", "sibling.txt", 1))));
  model.Queue(AnthropicText("Sibling finished."));
  model.Queue(
      shell("parent-check",
            hidden(scratch(child) / "child-only") +
                hidden(scratch(sibling) / "sibling-only") +
                "test ! -r scratch/child-only && cat scratch/parent-only"));
  model.Queue(AnthropicTool("copy-own", "tools", Family("project", "copy", copy("parent-only", "parent.txt", 2))));
  model.Queue(AnthropicText("Parent finished."));
  model.Queue(
      shell("outer-check",
            hidden(scratch(parent) / "parent-only") +
                hidden(scratch(child) / "child-only") +
                "test ! -r scratch/parent-only && printf OUTER_ISOLATED"));
  model.Queue(AnthropicText("Outer finished."));
  Configure(model);
  const auto result =
      Delegate(conversation, task("outer", 2, 1), "scratch-tree");
  ASSERT_TRUE(result.Code().empty()) << result.View();
  const auto requests = model.Requests();
  ASSERT_EQ(requests.size(), 17u);
  const auto output = [&](size_t request, size_t message) {
    const auto result =
        JsonString(requests[request], "/messages/" + std::to_string(message) +
                                          "/content/0/content");
    EXPECT_EQ(JsonString(result, "/reply"), "ProjectShellResult") << result;
    EXPECT_EQ(JsonUInt(result, "/value/exit_code"), 0u) << result;
    return JsonString(result, "/value/stdout_bytes");
  };
  EXPECT_EQ(output(4, 2), "CHILD_ISOLATED");
  EXPECT_TRUE(JsonBool(requests[5], "/messages/4/content/0/is_error"));
  EXPECT_EQ(output(9, 2), "SIBLING_PRIVATE");
  EXPECT_TRUE(JsonBool(requests[10], "/messages/4/content/0/is_error"));
  EXPECT_EQ(output(13, 8), "PARENT_PRIVATE");
  EXPECT_EQ(output(16, 4), "OUTER_ISOLATED");
  EXPECT_EQ(Read(directory.path / "project/definitions/own/child.txt"),
            "CHILD_PRIVATE");
  EXPECT_EQ(Read(directory.path / "project/definitions/own/sibling.txt"),
            "SIBLING_PRIVATE");
  EXPECT_EQ(Read(directory.path / "project/definitions/own/parent.txt"),
            "PARENT_PRIVATE");
  EXPECT_FALSE(std::filesystem::exists(directory.path /
                                       "project/definitions/own/leak-parent"));
  EXPECT_FALSE(std::filesystem::exists(directory.path /
                                       "project/definitions/own/leak-sibling"));
}

TEST_F(NestedFileFixture, NestedCopyUsesItsOwnScratchAndCannotWidenCardSets) {
  namespace json = ::tsugumi::json;
  Write(directory.path / "project/definitions/own/_card.json",
        R"({"type":"draft","symbol":"pencil.and.outline"})");
  Write(directory.path / "project/definitions/other/_card.json",
        R"({"type":"draft","symbol":"pencil.and.outline"})");
  Write(directory.path / "project/definitions/other/private.txt",
        "UNASSIGNED_CARD");
  StartProject();
  const auto conversation = Conversation("nested-copy-scratch");
  const auto root =
      directory.path / "project/.tsugumi/agent-files" / conversation;
  const auto parent = std::string("nested-copy.0.");
  const auto child = parent + "1.0.";
  Write(root / "scratch/main.txt", "MAIN_PRIVATE");
  Write(root / "helpers" / parent / "scratch/parent.txt", "PARENT_PRIVATE");
  Write(root / "helpers" / child / "scratch/child.txt", "CHILD_PRIVATE");
  const auto task =
      R"({"tasks":[{"name":"child","instruction":"Copy only assigned files.","read_cards":[],"write_cards":["own"],"run_cards":[]}]})";
  ModelServer model;
  model.Queue(AnthropicTool("child", "delegate", task));
  for (const auto* from : {"main.txt", "parent.txt"})
    model.Queue(AnthropicTool(from, "tools", Family("project", "copy", json::Encode(json::Members{
            {"source", Quote("scratch")},
            {"base_rev", Quote("0")},
            {"files",
             json::Encode(std::vector<std::string>{json::Encode(json::Members{
                 {"from", Quote(from)},
                 {"to",
                  Quote("definitions/own/leak-" + std::string(from))}})})}}))));
  model.Queue(AnthropicTool("read-other", "tools", Family("project", "copy", R"({"source":"card","base_rev":"0","files":[{"from":"definitions/other/private.txt","to":"definitions/own/leak-card.txt"}]})")));
  model.Queue(AnthropicTool("write-other", "tools", Family("project", "copy", R"({"source":"scratch","base_rev":"0","files":[{"from":"child.txt","to":"definitions/other/leak.txt"}]})")));
  model.Queue(AnthropicTool("copy-own", "tools", Family("project", "copy", R"({"source":"scratch","base_rev":"0","files":[{"from":"child.txt","to":"definitions/own/child.txt"}]})")));
  model.Queue(AnthropicText("Child copied its own scratch."));
  model.Queue(AnthropicTool("sibling", "delegate", task));
  model.Queue(AnthropicTool("copy-sibling", "tools", Family("project", "copy", R"({"source":"scratch","base_rev":"1","files":[{"from":"child.txt","to":"definitions/own/leak-sibling.txt"}]})")));
  model.Queue(AnthropicText("Sibling could not copy the first child."));
  model.Queue(AnthropicTool("copy-child", "tools", Family("project", "copy", R"({"source":"scratch","base_rev":"1","files":[{"from":"child.txt","to":"definitions/own/leak-child.txt"}]})")));
  model.Queue(AnthropicTool("copy-own", "tools", Family("project", "copy", R"({"source":"scratch","base_rev":"1","files":[{"from":"parent.txt","to":"definitions/own/parent.txt"}]})")));
  model.Queue(AnthropicText("Parent copied its own scratch."));
  Configure(model);
  const auto result = Delegate(
      conversation,
      R"({"tasks":[{"name":"parent","instruction":"Copy private files and delegate.","read_cards":[],"write_cards":["own"],"run_cards":[],"depth":1,"count":2}]})",
      "nested-copy");
  ASSERT_TRUE(result.Code().empty()) << result.View();
  const auto requests = model.Requests();
  ASSERT_EQ(requests.size(), 13u);
  for (size_t i = 1; i <= 4; ++i)
    EXPECT_TRUE(JsonBool(requests[i + 1], "/messages/" + std::to_string(2 * i) +
                                              "/content/0/is_error"));
  EXPECT_FALSE(JsonBool(requests[6], "/messages/10/content/0/is_error"));
  EXPECT_TRUE(JsonBool(requests[9], "/messages/2/content/0/is_error"));
  EXPECT_TRUE(JsonBool(requests[11], "/messages/6/content/0/is_error"));
  EXPECT_EQ(Read(directory.path / "project/definitions/own/child.txt"),
            "CHILD_PRIVATE");
  EXPECT_EQ(Read(directory.path / "project/definitions/own/parent.txt"),
            "PARENT_PRIVATE");
  for (const auto* file : {"leak-main.txt", "leak-parent.txt", "leak-card.txt",
                           "leak-sibling.txt", "leak-child.txt"})
    EXPECT_FALSE(std::filesystem::exists(directory.path /
                                         "project/definitions/own" / file));
  EXPECT_FALSE(std::filesystem::exists(directory.path /
                                       "project/definitions/other/leak.txt"));
  EXPECT_EQ(Read(directory.path / "project/definitions/other/private.txt"),
            "UNASSIGNED_CARD");
}

TEST_F(AgentProjectFixture,
       DirectAttachedFolderToolsNeedRegistrationAndTheirOwnReadGrant) {
  StartProject();
  const auto conversation = Conversation("attached-folder");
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

TEST_F(AgentProjectFixture, CopyMovesFilesThroughASaveWithoutContentInResults) {
  namespace json = tsugumi::json;
  Write(directory.path / "project/definitions/data/_card.json",
        R"({"type":"draft","symbol":"pencil.and.outline"})");
  StartProject();
  const auto conversation = Conversation("copy-large");
  const auto folder = directory.path / "attached";
  const std::string marker = "COPY_CONTENT_MUST_NOT_ENTER_THE_CONVERSATION";
  const auto content = marker + "\nvalue,17\n";
  Write(folder / "large.csv", content);
  const auto resource = "folder:" + project_id + ":copy";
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
  const auto arguments = json::Encode(json::Members{
      {"source", "\"attached\""},
      {"folder", Quote(folder.string())},
      {"base_rev", "\"0\""},
      {"files",
       R"([{"from":"large.csv","to":"definitions/data/large.csv"}])"}});
  EXPECT_FALSE(std::filesystem::exists(directory.path /
                                       "project/definitions/data/large.csv"));
  const auto copied = Tool(conversation, "project_copy", arguments);
  ASSERT_TRUE(copied.Code().empty()) << copied.View();
  const auto result = JsonString(copied.View(), "/text");
  EXPECT_FALSE(result.contains(marker));
  EXPECT_FALSE(Events(conversation).View().contains(marker));
  EXPECT_EQ(Read(directory.path / "project/definitions/data/large.csv"),
            content);
  EXPECT_EQ(JsonString(result, "/value/origin"), "agent");
  const auto stat = Tool(conversation, "project_file_stat",
                         R"({"path":"definitions/data/large.csv"})");
  ASSERT_TRUE(stat.Code().empty());
  EXPECT_EQ(JsonString(result, "/value/files/0/hash"),
            JsonString(JsonString(stat.View(), "/text"), "/value/hash"));
  const auto card_copy = Tool(
      conversation, "project_copy",
      R"({"source":"card","base_rev":"1","files":[{"from":"definitions/data/large.csv","to":"definitions/data/second.csv"}]})");
  ASSERT_TRUE(card_copy.Code().empty()) << card_copy.View();
  EXPECT_EQ(Read(directory.path / "project/definitions/data/second.csv"),
            content);
  const auto private_root = directory.path / "project/.tsugumi/agent-files";
  const auto conversation_root =
      std::filesystem::directory_iterator(private_root)->path();
  Write(conversation_root / "scratch/generated.csv", "scratch-file-bytes");
  const auto scratch_copy = Tool(
      conversation, "project_copy",
      R"({"source":"scratch","base_rev":"2","files":[{"from":"generated.csv","to":"definitions/data/generated.csv"}]})");
  ASSERT_TRUE(scratch_copy.Code().empty()) << scratch_copy.View();
  EXPECT_EQ(Read(directory.path / "project/definitions/data/generated.csv"),
            "scratch-file-bytes");
  ModelServer model;
  model.Queue(AnthropicTool("copy-without-reading", "tools", Family("project", "copy", R"({"source":"card","base_rev":"3","files":[{"from":"definitions/data/large.csv","to":"definitions/data/model-copy.csv"}]})")));
  model.Queue(AnthropicText("Copied without reading the data."));
  Configure(model);
  ASSERT_TRUE(Send(conversation, "Copy the existing CSV without reading it.")
                  .Code()
                  .empty());
  WaitUntilIdle(conversation);
  ASSERT_TRUE(model.WaitForRequests(2));
  EXPECT_FALSE(model.Requests().at(1).contains(marker));
  EXPECT_FALSE(Events(conversation).View().contains(marker));
  EXPECT_EQ(Read(directory.path / "project/definitions/data/model-copy.csv"),
            content);
  std::filesystem::create_symlink(folder / "large.csv", folder / "link");
  for (const auto* from : {"../attached/large.csv", "link", "/etc/passwd"}) {
    const auto bad =
        Tool(conversation, "project_copy",
             json::Encode(json::Members{
                 {"source", "\"attached\""},
                 {"folder", Quote(folder.string())},
                 {"base_rev", "\"4\""},
                 {"files", "[{\"from\":" + Quote(from) +
                               ",\"to\":\"definitions/data/bad.csv\"}]"}}));
    // The core now opens the source, so path failures arrive as the normal
    // save's typed tool failure rather than a host-side read exception.
    ASSERT_TRUE(bad.Code().empty()) << from;
    EXPECT_TRUE(JsonBool(bad.View(), "/isError")) << from << bad.View();
    EXPECT_EQ(JsonString(JsonString(bad.View(), "/text"), "/value/kind"),
              "invalid_path");
    EXPECT_FALSE(std::filesystem::exists(directory.path /
                                         "project/definitions/data/bad.csv"));
  }
}

TEST_F(AgentProjectFixture,
       ShellEditsAreAgentSavesAndFailedCommandsDoNotApplySources) {
  if (::geteuid() == 0)
    GTEST_SKIP() << "Shell commands require an unprivileged project user";
  Write(directory.path / "project/definitions/edit/_card.json",
        R"({"type":"draft","symbol":"pencil.and.outline"})");
  Write(directory.path / "project/definitions/edit/src/data.txt", "before\n");
  StartProject(true);
  const auto conversation = Conversation("shell-edit");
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
  const auto conversation = Conversation("shell-tracked");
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

TEST_F(AgentProjectFixture,
       CancelledShellAndConcurrentExternalEditsNeverOverwriteCardSources) {
  if (::geteuid() == 0)
    GTEST_SKIP() << "Shell commands require an unprivileged project user";
  Write(directory.path / "project/definitions/edit/_card.json",
        R"({"type":"draft","symbol":"pencil.and.outline"})");
  Write(directory.path / "project/definitions/edit/src/data.txt", "original");
  StartProject(true);
  const auto conversation = Conversation("shell-atomic");
  const auto source = directory.path / "project/definitions/edit/src/data.txt";
  for (bool cancel : {true, false}) {
    auto pending = std::async(std::launch::async, [&] {
      return Tool(
          conversation, "project_shell",
          R"({"command":"printf staged > definitions/edit/src/data.txt; mkfifo scratch/release && printf ready > scratch/started && read -r released < scratch/release"})");
    });
    std::filesystem::path marker;
    // The private scratch directory is chosen by the Host. Agent exposes
    // snapshots but no push event with its path while the command is active.
    const auto deadline = std::chrono::steady_clock::now() + 3s;
    while (std::chrono::steady_clock::now() < deadline) {
      const auto private_root = directory.path / "project/.tsugumi/agent-files";
      if (std::filesystem::exists(private_root))
        for (const auto& entry :
             std::filesystem::directory_iterator(private_root)) {
          if (std::filesystem::exists(entry.path() / "scratch/started"))
            marker = entry.path() / "scratch/started";
        }
      if (!marker.empty()) break;
      if (pending.wait_for(0ms) == std::future_status::ready) {
        FAIL() << "The isolated shell could not start: "
               << pending.get().View();
        return;
      }
      std::this_thread::sleep_for(10ms);
    }
    ASSERT_FALSE(marker.empty());
    EXPECT_EQ(Read(source), "original");
    if (cancel) {
      ASSERT_TRUE(Call(*human, A::RequestPayload::ConversationCancelRequest,
                       [&](Builder& b) {
                         return A::CreateConversationCancelRequest(
                                    b, b.CreateString(conversation))
                             .Union();
                       })
                      .Code()
                      .empty());
    } else {
      Write(source, "person's concurrent external edit");
      Write(marker.parent_path() / "release", "continue\n");
    }

    const auto result = pending.get();
    if (cancel) {
      EXPECT_EQ(result.Code(), "cancelled");
      EXPECT_EQ(Read(source), "original");
    } else {
      EXPECT_TRUE(result.View().contains("external_change")) << result.View();
      EXPECT_EQ(Read(source), "person's concurrent external edit");
    }
    std::filesystem::remove(marker);
    std::filesystem::remove(marker.parent_path() / "release");
  }
}

TEST_F(AgentProjectFixture, ShellAttachedFoldersAppearInTheWorkspace) {
  if (::geteuid() == 0)
    GTEST_SKIP() << "Shell commands require an unprivileged project user";
  StartProject(true);
  const auto conversation = Conversation("shell-attached");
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

class NestedHelperFiles : public NestedFileFixture {
 protected:
  auto CheckFileScope(bool shell) -> void;
};

auto NestedHelperFiles::CheckFileScope(bool shell) -> void {
  Write(directory.path / "project/definitions/own/_card.json",
        R"({"type":"draft","symbol":"pencil.and.outline"})");
  Write(directory.path / "project/definitions/own/src/note.txt", "original");
  Write(directory.path / "project/definitions/other/_card.json",
        R"({"type":"draft","symbol":"pencil.and.outline"})");
  Write(directory.path / "project/definitions/other/src/note.txt",
        "other-original");
  Write(directory.path / "project/definitions/writer/_card.json",
        R"({"type":"draft","symbol":"pencil.and.outline"})");
  Write(directory.path / "project/definitions/writer/src/private.txt",
        "WRITE_ONLY_SENTINEL");
  StartProject(shell);
  const auto conversation = Conversation("helper-files");
  ModelServer model;
  namespace json = ::tsugumi::json;
  auto tasks = json::Object(
      R"({"tasks":[{"name":"files","instruction":"Exercise file boundaries.","read_cards":["own"],"write_cards":["own","writer"],"run_cards":[]}]})");
  constexpr int kDepth = 2;
  std::vector<std::string> delegates;
  for (int depth = 1; depth <= kDepth; ++depth) {
    const auto child = json::Encode(tasks);
    delegates.push_back(child);
    auto spec = json::Object(json::Array(tasks.at("tasks")).front());
    spec["depth"] = std::to_string(depth);
    spec["count"] = "1";
    // An ancestor can have wider sets; its child still cannot regain them.
    if (depth == kDepth) {
      spec["read_cards"] = R"(["own","other"])";
      spec["write_cards"] = R"(["own","writer","other"])";
    }
    tasks["tasks"] = json::Encode(std::vector<std::string>{json::Encode(spec)});
  }
  for (auto it = delegates.rbegin(); it != delegates.rend(); ++it)
    model.Queue(AnthropicTool("nested", "delegate", *it));
  model.Queue(AnthropicTool("denied-copy", "tools", Family("project", "copy", R"({"source":"card","base_rev":"0","files":[{"from":"definitions/own/src/note.txt","to":"definitions/other/copied.txt"}]})")));
  model.Queue(AnthropicTool("denied-read", "tools", Family("project", "copy", R"({"source":"card","base_rev":"0","files":[{"from":"definitions/other/src/note.txt","to":"definitions/own/copied.txt"}]})")));
  if (shell) {
    model.Queue(AnthropicTool(
        "denied-shell", "project_shell",
        R"({"command":"printf forbidden > definitions/other/src/note.txt"})"));
    model.Queue(AnthropicTool(
        "write-without-reading", "project_shell",
        R"({"command":"printf created > definitions/writer/new.txt"})"));
    model.Queue(AnthropicTool(
        "cannot-read-writer", "project_shell",
        R"({"command":"cat definitions/writer/src/private.txt"})"));
  }
  model.Queue(AnthropicText("Checked file scope."));
  for (int depth = 0; depth < kDepth; ++depth)
    model.Queue(AnthropicText("Ancestor finished."));
  Configure(model);
  const auto delegated =
      Delegate(conversation, json::Encode(tasks), "nested-files");
  ASSERT_TRUE(delegated.Code().empty()) << delegated.View();
  const auto requests = model.Requests();
  ASSERT_EQ(requests.size(), (shell ? 6u : 3u) + 2 * kDepth);
  const auto leaf = static_cast<size_t>(kDepth);
  for (size_t i = 0; i < 2; ++i) {
    EXPECT_TRUE(JsonBool(
        requests[leaf + i + 1],
        "/messages/" + std::to_string(2 * (i + 1)) + "/content/0/is_error"));
  }
  if (shell) {
    EXPECT_FALSE(requests[leaf + 5].contains("other-original"));
    EXPECT_FALSE(requests[leaf + 5].contains("WRITE_ONLY_SENTINEL"));
    EXPECT_EQ(Read(directory.path / "project/definitions/writer/new.txt"),
              "created");
  }
  EXPECT_EQ(Read(directory.path / "project/definitions/own/src/note.txt"),
            "original");
  EXPECT_EQ(Read(directory.path / "project/definitions/other/src/note.txt"),
            "other-original");
  EXPECT_FALSE(std::filesystem::exists(directory.path /
                                       "project/definitions/other/copied.txt"));
  EXPECT_FALSE(std::filesystem::exists(directory.path /
                                       "project/definitions/own/copied.txt"));
}

TEST_F(NestedHelperFiles, CopiesAndShellStayInsideEveryParentsExactSets) {
  CheckFileScope(::geteuid() != 0);
}

TEST_F(AgentProjectFixture, ConversationsCannotMoveBetweenCopiedProjects) {
  StartProject();
  const auto original = project_id;
  const auto conversation = Conversation("copy-a");
  // A reload that widens a Card's permissions waits for the person.
  const auto snapshot = JsonString(Inspect(conversation).View(), "/text");
  Write(directory.path / "project/tsugumi.json",
        FixtureProjectDocument(
            R"({"name":"External edit","canvas":{"cards":[{"id":"work"}],"connections":[]}})"));
  const auto definition =
      directory.path / "project/definitions/work/_card.json";
  Write(definition, ::tsugumi::test::FixtureCodeCard(
                        R"({"grants":{"network":true,"gui":false}})"));
  Write(definition.parent_path() / "README.md", host::CardReadme("work"));
  const auto pending = Tool(
      conversation, "project_reload",
      "{\"base_rev\":" + Quote(JsonString(snapshot, "/value/rev")) + "}");
  ASSERT_EQ(pending.Code(), "decision_required");
  // Another registered project, with an identical title, is still distinct.
  const auto copy = directory.path / "copy-b";
  Write(copy / ".tsugumi/project-id", "copy-b");
  const auto registered =
      Call(*host, H::RequestPayload::RegisterProjectRequest, [&](Builder& b) {
        return H::CreateRegisterProjectRequest(
                   b, b.CreateString("copy-b"),
                   b.CreateString("unix:/unused-copy-b.sock"),
                   b.CreateString("token"), b.CreateString("Private project"),
                   b.CreateString(copy.string()))
            .Union();
      });
  ASSERT_TRUE(registered.Code().empty());
  for (const auto& project : {std::string("copy-b"), std::string{}}) {
    const auto moved = Call(
        *human, A::RequestPayload::ConversationCreateRequest, [&](Builder& b) {
          return A::CreateConversationCreateRequest(
                     b, b.CreateString(conversation), b.CreateString(project))
              .Union();
        });
    EXPECT_EQ(moved.Code(), "conflict");
    EXPECT_EQ(JsonString(Get(conversation, true).View(), "/project_id"),
              original);
  }
  const auto list =
      Call(*human, A::RequestPayload::ConversationListRequest, [&](Builder& b) {
        return A::CreateConversationListRequest(b, b.CreateString("copy-b"))
            .Union();
      });
  EXPECT_EQ(list.View(), "[]");
  const auto access =
      Call(*human, A::RequestPayload::DecisionListRequest, [&](Builder& b) {
        return A::CreateDecisionListRequest(b, b.CreateString(conversation))
            .Union();
      });
  const auto* request =
      access.Value()->value_as_DecisionList()->decisions()->Get(0);
  EXPECT_EQ(request->project_id()->str(), original);
  EXPECT_EQ(request->id()->str(), pending.RequestId());
  // Even after restart, the stopped conversation and its request stay in A.
  human.reset();
  external.reset();
  host.reset();
  service.Stop();
  StartHost();
  project_id = "copy-b";
  EXPECT_EQ(Call(*human, A::RequestPayload::ConversationCreateRequest,
                 [&](Builder& b) {
                   return A::CreateConversationCreateRequest(
                              b, b.CreateString(conversation),
                              b.CreateString(project_id))
                       .Union();
                 })
                .Code(),
            "conflict");
}

TEST_F(AgentProjectFixture, ProjectToolsReadChangeAndRunWithoutADecision) {
  StartProject();
  const auto conversation = Conversation("no-decision");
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
  const auto reply = Tool(Conversation("bad-file-read"), "project_file_read",
                          R"({"path":"definitions/initial/params.nix","id":"initial"})");
  ASSERT_EQ(reply.Code(), "invalid_request");
  EXPECT_EQ(reply.Failure()->message()->str(), "Unknown field: id");
}

TEST_F(AgentProjectFixture,
       LookingUpAnOperationPreservesItsId) {
  StartProject();
  const auto conversation = Conversation("operation-lookup");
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
  const auto conversation = Conversation("cache-clear");
  const auto cleared =
      Tool(conversation, "project_cache_clear", "{}", "clear-once");
  ASSERT_TRUE(cleared.Code().empty());
  EXPECT_FALSE(JsonBool(cleared.View(), "/isError"));
  EXPECT_EQ(JsonString(JsonString(cleared.View(), "/text"), "/reply"),
            "ProjectCacheClearResult");
}

TEST_F(AgentProjectFixture,
       ConversationAndApprovedAccessSurviveAHostServiceRestart) {
  ModelServer model;
  model.Queue(AnthropicText("This conversation is durable."));
  Configure(model);
  StartProject();
  const auto conversation = Conversation("durable");
  ASSERT_TRUE(Send(conversation, "Keep this conversation.").Code().empty());
  ASSERT_TRUE(model.WaitForRequests(1));
  WaitUntilIdle(conversation);
  external.reset();
  human.reset();
  service.Stop();
  StartHost();
  EXPECT_TRUE(
      Get(conversation).View().contains("This conversation is durable."));
  EXPECT_TRUE(
      Inspect(conversation).View().contains("PRIVATE_PROJECT_SENTINEL"));
}

TEST_F(AgentProjectFixture, AContextRefusalCompactsOnceBeforeAskingAgain) {
  ModelServer model;
  model.Queue(AnthropicTool("inspect-large-result", "project_inspect", "{}"));
  model.QueueHTTP(R"({"error":{"message":"prompt is too long"}})", 400);
  model.Queue(AnthropicText("## Goal\nInspect the long metadata result."));
  model.Queue(AnthropicText("The smaller context was accepted."));
  Configure(model);
  // Exercise generic context fitting with a large inspect result: bounded
  // model-facing file pages intentionally no longer fill this much context.
  Write(directory.path / "project/definitions/long/_card.json",
        R"({"type":"draft","symbol":"pencil.and.outline"})");
  Write(
      directory.path / "project/definitions/long/README.md",
      "---\ntitle: long\ndescription: " + std::string(50000, 'x') + "\n---\n");
  StartProject();
  const auto conversation = Conversation("context-refusal");
  ASSERT_TRUE(
      Send(conversation, "Inspect the long metadata result.").Code().empty());
  ASSERT_TRUE(model.WaitForRequests(4));
  EXPECT_TRUE(WaitUntilIdle(conversation)
                  .contains("The smaller context was accepted."));
  const auto requests = model.Requests();
  ASSERT_EQ(requests.size(), 4u);
  EXPECT_LE(JsonString(requests[1], "/messages/2/content/0/content").size(),
            agent::kResultBytes);
  // The refused conversation is summarized as text with the result clipped,
  // and the request is sent again once.
  const auto transcript = JsonString(requests[2], "/messages/0/content/0/text");
  EXPECT_TRUE(transcript.contains("characters omitted"));
  EXPECT_FALSE(transcript.contains(std::string(3000, 'x')));
  EXPECT_FALSE(requests[3].contains(std::string(3000, 'x')));
  EXPECT_TRUE(Events(conversation).View().contains("compacted"));
  // The full public receipt stays available even when the model sees a page.
  EXPECT_TRUE(Get(conversation).View().contains(std::string(50000, 'x')));
  const auto page =
      Tool(conversation, "tool_result_read",
           R"({"call_id":"1","offset":"24000","limit_bytes":1024})");
  ASSERT_TRUE(page.Code().empty());
  const auto saved = JsonString(page.View(), "/text");
  EXPECT_EQ(JsonString(saved, "/offset"), "24000");
  EXPECT_EQ(JsonString(saved, "/next_offset"), "25024");
  EXPECT_EQ(JsonString(saved, "/text"), std::string(1024, 'x'));
}

TEST_F(AgentProjectFixture, HelpersRereadOnlyTheirOwnFilteredResults) {
  ModelServer model;
  model.Queue(AnthropicTool("parent-read", "read",
                            R"({"path":"skills/secret.txt"})"));
  model.Queue(AnthropicTool(
      "delegate-reader", "delegate",
      R"({"tasks":[{"name":"reader","instruction":"Inspect and reread only your own result.","read_cards":[],"write_cards":[],"run_cards":[]}]})"));
  model.Queue(
      AnthropicTool("guess-parent", "read", R"({"path":"result:1"})"));
  model.Queue(AnthropicTool("own-inspect", "project_inspect", "{}"));
  model.Queue(AnthropicTool("own-reread", "read", R"({"path":"result:2","limit":1})"));
  model.Queue(AnthropicText("Helper report."));
  model.Queue(AnthropicText("Done."));
  Configure(model);
  Write(directory.path / "project/skills/secret.txt",
        "PARENT_ONLY_PRIVATE_RESULT");
  StartProject();
  const auto conversation = Conversation("helper-result-read");
  ASSERT_TRUE(Send(conversation, "Read and delegate.").Code().empty());
  const auto state = WaitUntilIdle(conversation);
  const auto requests = model.Requests();
  ASSERT_EQ(requests.size(), 7u);
  EXPECT_TRUE(JsonBool(requests[3], "/messages/2/content/0/is_error"));
  EXPECT_TRUE(JsonString(requests[3], "/messages/2/content/0/content")
                  .contains("No saved tool result"));
  EXPECT_FALSE(JsonBool(requests[5], "/messages/6/content/0/is_error"));
  const auto page = JsonString(requests[5], "/messages/6/content/0/content");
  const auto own = JsonString(requests[4], "/messages/4/content/0/content");
  EXPECT_TRUE(page.starts_with(own.substr(0, 100))) << page;
  for (size_t i = 2; i <= 5; ++i)
    EXPECT_FALSE(requests[i].contains("PARENT_ONLY_PRIVATE_RESULT"));
  EXPECT_TRUE(state.contains("PARENT_ONLY_PRIVATE_RESULT"));
}

TEST_F(AgentProjectFixture,
       HelperCompactionKeepsItsFullTraceAndHidesTheSummary) {
  ModelServer model;
  // Keep the instruction shorter than the two bounded file pages so the
  // first complete exchange is archived. The second reply's measured usage
  // triggers compaction, independently of the smaller send-time file cap.
  const auto instruction = "Read the two records and report. " +
                           std::string(agent::kResultBytes / 8, 'i');
  model.Queue(AnthropicTool(
      "delegate-long-reader", "delegate",
      "{\"tasks\":[{\"name\":\"reader\",\"instruction\":" + Quote(instruction) +
          ",\"read_cards\":[\"a\"],\"write_cards\":[],\"run_cards\":[]}]}"));
  model.Queue(AnthropicTool("helper-read-one", "read",
                            R"({"path":"definitions/a/src/one.txt"})"));
  auto second = AnthropicTool("helper-read-two", "read",
                              R"({"path":"definitions/a/src/two.txt"})");
  const std::string marker = "\"input_tokens\":12";
  second.replace(second.find(marker), marker.size(), "\"input_tokens\":101000");
  model.Queue(std::move(second));
  model.Queue(AnthropicText("## Goal\nINTERNAL_HELPER_HANDOFF"));
  model.Queue(
      AnthropicTool("helper-reload-one", "read", R"({"path":"result:1"})"));
  model.Queue(AnthropicText("Both records inspected."));
  model.Queue(AnthropicText("The helper finished."));
  // 101000 + 8 measured and the second record's 3750 pass the 102000
  // ceiling of 120000.
  Configure(model, 120000);
  Write(directory.path / "project/definitions/a/_card.json",
        R"({"type":"draft","symbol":"pencil.and.outline"})");
  const auto one = "FIRST_HELPER_RECORD " + std::string(15000, 'a');
  const auto two = "SECOND_HELPER_RECORD " + std::string(15000, 'b');
  Write(directory.path / "project/definitions/a/src/one.txt", one);
  Write(directory.path / "project/definitions/a/src/two.txt", two);
  StartProject();
  const auto conversation = Conversation("helper-compaction-trace");
  ASSERT_TRUE(Send(conversation, "Delegate the reads.").Code().empty());
  const auto state = WaitUntilIdle(conversation);
  const auto requests = model.Requests();
  ASSERT_EQ(requests.size(), 7u);
  EXPECT_FALSE(Events(conversation).View().contains("INTERNAL_HELPER_HANDOFF"));
  EXPECT_TRUE(state.contains(one));
  EXPECT_TRUE(state.contains(two));
  const auto visible =
      JsonString(state, "/conversation/helpers/0/messages/2/content/0/content");
  EXPECT_TRUE(visible.contains(one));
  EXPECT_FALSE(visible.contains("INTERNAL_HELPER_HANDOFF"));

  // The old first exchange is absent from the active model context. Reading
  // it must use this helper's archived, filtered result, with the same grant.
  EXPECT_FALSE(requests[4].contains("helper-read-one"));
  const auto page = JsonString(requests[5], "/messages/2/content/0/content");
  EXPECT_TRUE(page.starts_with(visible.substr(0, 100))) << page;
  const auto report = JsonString(requests[6], "/messages/2/content/0/content");
  EXPECT_EQ(JsonString(report, "/0/report"), "Both records inspected.");
  EXPECT_FALSE(report.contains("FIRST_HELPER_RECORD"));
  EXPECT_FALSE(report.contains("INTERNAL_HELPER_HANDOFF"));
}

TEST_F(AgentProjectFixture,
       DelegatedWorkUsesTheParentGrantAndCannotDelegateAgain) {
  ModelServer model;
  model.Queue(AnthropicTool(
      "delegate-review", "delegate",
      R"({"tasks":[{"name":"review","instruction":"Inspect the project and report its name.","read_cards":[],"write_cards":[],"run_cards":[]}]})"));
  model.Queue(AnthropicTool("helper-inspect", "project_inspect", "{}"));
  model.Queue(
      AnthropicText("The authorized name is PRIVATE_PROJECT_SENTINEL."));
  model.Queue(AnthropicText("The helper completed the review."));
  Configure(model);
  StartProject();
  const auto conversation = Conversation("delegated-project-read");
  ASSERT_TRUE(Send(conversation, "Ask a helper to inspect the project.")
                  .Code()
                  .empty());
  ASSERT_TRUE(model.WaitForRequests(4));
  EXPECT_TRUE(
      WaitUntilIdle(conversation).contains("The helper completed the review."));
  const auto requests = model.Requests();
  EXPECT_FALSE(requests[1].contains("PRIVATE_PROJECT_SENTINEL"));
  EXPECT_FALSE(requests[1].contains("\"name\":\"delegate\""));
  EXPECT_TRUE(requests[2].contains("PRIVATE_PROJECT_SENTINEL"));
  EXPECT_TRUE(requests[3].contains("PRIVATE_PROJECT_SENTINEL"));
}

TEST_F(AgentProjectFixture, AProjectIsNotSilentlyAddedToTheModelPrompt) {
  ModelServer model;
  model.Queue(AnthropicText("Only the explicit question was needed."));
  Configure(model);
  StartProject();
  const auto conversation = Conversation("no-implicit-read");
  ASSERT_TRUE(
      Send(conversation, "Explain what you can do before reading my project.")
          .Code()
          .empty());
  ASSERT_TRUE(model.WaitForRequests(1));
  WaitUntilIdle(conversation);
  const auto requests = model.Requests();
  ASSERT_EQ(requests.size(), 1u);
  EXPECT_FALSE(requests[0].contains("PRIVATE_PROJECT_SENTINEL"));
}

TEST_F(AgentProjectFixture,
       TheBundledDemoSkillCanBeUsedWithoutReadingAProject) {
  ModelServer model;
  model.Queue(AnthropicText("The bundled tour is available."));
  Configure(model);
  StartProject();
  const auto conversation = Conversation("bundled-demo-skill");
  const auto sent = Call(
      *external, A::RequestPayload::ConversationSendRequest, [&](Builder& b) {
        const auto names =
            b.CreateVectorOfStrings(std::vector<std::string>{"demo"});
        return A::CreateConversationSendRequest(
                   b, b.CreateString(conversation), b.CreateString("tour"),
                   b.CreateString("Show the bundled tour."), 0, 0, names)
            .Union();
      });
  ASSERT_TRUE(sent.Code().empty());
  ASSERT_TRUE(model.WaitForRequests(1));
  WaitUntilIdle(conversation);
  const auto request = model.Requests()[0];
  EXPECT_TRUE(request.contains("[Skill demo]"));
  EXPECT_FALSE(request.contains("PRIVATE_PROJECT_SENTINEL"));
}

auto AnthropicReadResult(std::string_view request) -> json::Members {
  std::string call;
  for (const auto& message :
       json::Array(json::Get(json::Object(request), "messages"))) {
    for (const auto& raw :
         json::Array(json::Get(json::Object(message), "content"))) {
      const auto block = json::Object(raw);
      if (json::Text(block, "type") == "tool_use" &&
          json::Text(block, "name") == "read")
        call = json::Text(block, "id");
      if (!call.empty() && json::Text(block, "type") == "tool_result" &&
          json::Text(block, "tool_use_id") == call)
        return block;
    }
  }
  return {};
}

TEST_F(AgentProjectFixture, AuthorizedProjectImagesReachTheModelAsImages) {
  ModelServer model;
  model.Queue(AnthropicTool("read-image", "read",
                            R"({"path":"definitions/picture/src/pixel.png"})"));
  model.Queue(AnthropicText("I received the project image."));
  Configure(model);
  StartImageProject(true);
  const auto conversation = Conversation("project-image");
  ASSERT_TRUE(Send(conversation, "Read the picture.").Code().empty());
  ASSERT_TRUE(model.WaitForRequests(2));
  const auto state = WaitUntilIdle(conversation);
  ASSERT_TRUE(state.contains("I received the project image."));
  const auto requests = model.Requests();
  EXPECT_TRUE(AnthropicReadResult(requests[0]).empty());
  const auto result = AnthropicReadResult(requests[1]);
  ASSERT_FALSE(result.empty());
  EXPECT_FALSE(json::Bool(json::Get(result, "is_error")));
  const auto content = json::Array(json::Get(result, "content"));
  bool found = false;
  for (const auto& raw : content) {
    const auto block = json::Object(raw);
    if (json::Text(block, "type") != "image") continue;
    found = true;
    const auto source = json::Object(json::Get(block, "source"));
    EXPECT_EQ(json::Text(source, "media_type"), "image/png");
    std::string image;
    ASSERT_TRUE(crypto::base64_decode(json::Text(source, "data"), image));
    EXPECT_EQ(image, Read(directory.path /
                          "project/definitions/picture/src/pixel.png"));
  }
  EXPECT_TRUE(found);
}

TEST_F(AgentProjectFixture,
       CompletedModelMutationsAreReplayedWithoutExecutingAgain) {
  ModelServer model;
  Configure(model);
  StartProject();
  const auto conversation = Conversation("durable-model-write");
  const auto original = JsonString(Inspect(conversation).View(), "/text");
  const auto initial_revision = JsonString(original, "/value/rev");
  const auto document =
      FixtureProjectDocument(R"({"name":"RENAMED_BY_MODEL"})");
  const auto arguments =
      "{\"base_rev\":" + Quote(initial_revision) +
      ",\"changes\":[{\"value_type\":\"SetProject\",\"value\":{\"json\":" +
      Quote(document) + "}}]}";
  // The whole-document save is the files family's save action.
  const auto call =
      R"({"family":"project","action":"save","arguments":)" + arguments + "}";
  model.Queue(AnthropicTool("model-save", "tools", call));
  model.Queue(AnthropicText("The project was renamed."));
  ASSERT_TRUE(Send(conversation, "Rename the project.").Code().empty());
  ASSERT_TRUE(model.WaitForRequests(2));
  WaitUntilIdle(conversation);
  const auto saved = JsonString(Inspect(conversation).View(), "/text");
  ASSERT_TRUE(saved.contains("RENAMED_BY_MODEL"));
  const auto revision = JsonString(saved, "/value/rev");
  EXPECT_EQ(std::stoull(revision), std::stoull(initial_revision) + 1);
  const auto call_id =
      JsonString(model.Requests()[1], "/messages/1/content/0/id");
  ASSERT_FALSE(call_id.empty());
  auto replay = [&](const std::string& input) {
    return Call(*external, A::RequestPayload::ToolCallRequest, [&](Builder& b) {
      return A::CreateToolCallRequest(
                 b, b.CreateString(conversation), b.CreateString(project_id),
                 b.CreateString("tools"), b.CreateString(input),
                 b.CreateString(call_id))
          .Union();
    });
  };
  const auto receipt = replay(call).View();
  EXPECT_FALSE(JsonBool(receipt, "/isError"));
  external.reset();
  human.reset();
  service.Stop();
  StartHost();
  EXPECT_EQ(replay(call).View(), receipt);
  EXPECT_EQ(JsonString(JsonString(Inspect(conversation).View(), "/text"),
                       "/value/rev"),
            revision);
  auto changed = call;
  changed.replace(changed.find("RENAMED_BY_MODEL"),
                  std::string("RENAMED_BY_MODEL").size(), "SECOND_MUTATION");
  EXPECT_EQ(replay(changed).Code(), "conflict");
}

TEST_F(AgentProjectFixture,
       AnIncompleteProjectImageIsDescribedButNeverSentAsAnImage) {
  ModelServer model;
  model.Queue(AnthropicTool("read-incomplete-image", "read",
                            R"({"path":"definitions/picture/src/pixel.png"})"));
  model.Queue(AnthropicText("The picture was incomplete."));
  Configure(model);
  StartImageProject(false);
  const auto conversation = Conversation("incomplete-project-image");
  ASSERT_TRUE(Send(conversation, "Read the picture.").Code().empty());
  ASSERT_TRUE(model.WaitForRequests(2));
  WaitUntilIdle(conversation);
  const auto result = AnthropicReadResult(model.Requests()[1]);
  ASSERT_FALSE(result.empty());
  EXPECT_FALSE(json::Bool(json::Get(result, "is_error")));
  const auto summary = json::Text(result, "content");
  EXPECT_TRUE(summary.contains("incomplete or invalid image")) << summary;
  EXPECT_FALSE(summary.contains("iVBORw0KGgo"));
}

TEST_F(AgentProjectFixture, AModelThatRejectsImagesCanContinueWithTheToolText) {
  ModelServer model;
  model.Queue(AnthropicTool("read-rejected-image", "read",
                            R"({"path":"definitions/picture/src/pixel.png"})"));
  model.QueueHTTP(R"({"error":{"message":"This model cannot accept images"}})",
                  400);
  model.Queue(AnthropicText("I continued with the image description."));
  Configure(model);
  StartImageProject(true);
  const auto conversation = Conversation("model-rejects-image");
  ASSERT_TRUE(Send(conversation, "Read the picture.").Code().empty());
  ASSERT_TRUE(model.WaitForRequests(3));
  EXPECT_TRUE(WaitUntilIdle(conversation)
                  .contains("I continued with the image description."));
  const auto requests = model.Requests();
  const auto initial = AnthropicReadResult(requests[1]);
  const auto replay = AnthropicReadResult(requests[2]);
  ASSERT_FALSE(initial.empty());
  ASSERT_FALSE(replay.empty());
  EXPECT_EQ(json::Text(initial, "tool_use_id"),
            json::Text(replay, "tool_use_id"));
  const auto blocks = json::Array(json::Get(initial, "content"));
  EXPECT_TRUE(std::ranges::any_of(blocks, [](const auto& raw) {
    return json::Text(json::Object(raw), "type") == "image";
  }));
  const auto text = std::ranges::find_if(blocks, [](const auto& raw) {
    return json::Text(json::Object(raw), "type") == "text";
  });
  ASSERT_NE(text, blocks.end());
  const auto original = json::Text(json::Object(*text), "text");
  ASSERT_FALSE(original.empty());
  EXPECT_TRUE(json::Text(replay, "content").starts_with(original));
  const auto events = Events(conversation);
  const auto* page = events.Value()->value_as_EventsPage();
  ASSERT_NE(page, nullptr);
  EXPECT_TRUE(std::ranges::any_of(*page->events(), [](const auto* entry) {
    return entry->event()->kind() == A::EventKind::retrying;
  }));
}

TEST_F(AgentProjectFixture,
       ProjectContentReachesTheModelOnlyThroughItsToolCall) {
  ModelServer model;
  model.Queue(AnthropicTool("model-inspect", "project_inspect", "{}"));
  model.Queue(AnthropicText("I inspected the authorized project."));
  Configure(model);
  StartProject();
  const auto conversation = Conversation("model-permission");
  ASSERT_TRUE(Send(conversation, "Inspect the project.").Code().empty());
  ASSERT_TRUE(model.WaitForRequests(2));
  EXPECT_FALSE(model.Requests().front().contains("PRIVATE_PROJECT_SENTINEL"));
  EXPECT_TRUE(WaitUntilIdle(conversation)
                  .contains("I inspected the authorized project."));
  EXPECT_TRUE(model.Requests()[1].contains("PRIVATE_PROJECT_SENTINEL"));
}

TEST_F(AgentProjectFixture, ShellCommandsNeedNoDecision) {
  if (::geteuid() == 0)
    GTEST_SKIP() << "Shell commands require an unprivileged project user";
  StartProject(true);
  const auto conversation = Conversation("shell-permission");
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
  const auto result = Tool(Conversation("external-shell-budget"), "project_shell",
                           R"({"command":"printf 'HEAD%0100000dTAIL' 0"})");
  ASSERT_TRUE(result.Code().empty()) << result.View();
  const auto reply = JsonString(result.View(), "/text");
  ASSERT_LE(reply.size(), agent::kResultBytes);
  const auto output = JsonString(reply, "/value/stdout_bytes");
  EXPECT_TRUE(output.starts_with("HEAD"));
  EXPECT_TRUE(output.ends_with("TAIL"));
  EXPECT_TRUE(JsonBool(reply, "/value/stdout_truncated"));
}

TEST_F(AgentProjectFixture, ModelShellCommandsAndResultsAppearInToolHistory) {
  if (::geteuid() == 0)
    GTEST_SKIP() << "Shell commands require an unprivileged project user";
  StartProject(true);
  const auto conversation = Conversation("shell-history");
  ModelServer model;
  model.Queue(
      AnthropicTool("shell", "project_shell",
                          R"({"command":"printf shell-history-output"})"));
  model.Queue(AnthropicText("The command finished."));
  Configure(model);
  ASSERT_TRUE(Send(conversation, "Run the command.").Code().empty());
  EXPECT_TRUE(WaitUntilIdle(conversation).contains("The command finished."));
  const auto events = Events(conversation).View();
  EXPECT_TRUE(events.contains("toolStarted"));
  EXPECT_TRUE(events.contains("printf shell-history-output"));
  EXPECT_TRUE(events.contains("shell-history-output"));
  ASSERT_EQ(model.Requests().size(), 2u);
  EXPECT_TRUE(model.Requests()[1].contains("ProjectShellResult"));
}

TEST_F(AgentProjectFixture,
       LargeShellOutputIsShapedOnceWithAUsableContinuation) {
  if (::geteuid() == 0)
    GTEST_SKIP() << "Shell commands require an unprivileged project user";
  StartProject(true);
  const auto conversation = Conversation("large-shell-continuation");
  ModelServer model;
  model.Queue(AnthropicTool(
      "large-shell", "project_shell",
      R"({"command":"printf 'SHELL_HEAD%0300000dSHELL_TAIL' 0"})"));
  Configure(model);
  ASSERT_TRUE(
      Send(conversation, "Produce and examine large output.").Code().empty());
  ASSERT_TRUE(model.WaitForRequests(2));
  const auto call_id =
      JsonString(model.Requests()[1], "/messages/1/content/0/id");
  model.Queue(AnthropicTool("shell-continuation", "read",
                            "{\"path\":" + Quote("result:" + call_id) + "}"));
  model.Queue(AnthropicText("Read the saved output."));
  WaitUntilIdle(conversation);
  const auto requests = model.Requests();
  ASSERT_EQ(requests.size(), 3u);
  const auto shell = JsonString(requests[1], "/messages/2/content/0/content");
  ASSERT_LE(shell.size(), agent::kResultBytes);
  ASSERT_EQ(JsonString(shell, "/reply"), "ProjectShellResult") << shell;
  EXPECT_FALSE(shell.contains("Omitted bytes"));
  const auto output = JsonString(shell, "/value/stdout_bytes");
  EXPECT_TRUE(output.starts_with("SHELL_HEAD"));
  EXPECT_TRUE(output.ends_with("SHELL_TAIL"));
  EXPECT_EQ(JsonUInt(shell, "/value/stdout_head_bytes") +
                JsonUInt(shell, "/value/stdout_tail_bytes"),
            output.size());
  const auto hint = JsonString(shell, "/value/hint");
  EXPECT_TRUE(hint.contains("\"result:"));
  EXPECT_TRUE(hint.contains(call_id));
  EXPECT_FALSE(JsonString(shell, "/value/full_output_path").empty());
  const auto continuation =
      JsonString(requests[2], "/messages/4/content/0/content");
  ASSERT_LE(continuation.size(), agent::kResultBytes);
  EXPECT_TRUE(continuation.contains("SHELL_HEAD")) << continuation;
}

TEST_F(AgentProjectFixture, CancellingTheConversationStopsItsShellCommand) {
  if (::geteuid() == 0)
    GTEST_SKIP() << "Shell commands require an unprivileged project user";
  StartProject(true);
  const auto conversation = Conversation("shell-cancel");
  ModelServer model;
  model.Queue(
      AnthropicTool("shell", "project_shell",
                          R"({"command":"sleep 20"})"));
  Configure(model);
  ASSERT_TRUE(Send(conversation, "Start a command, then wait.").Code().empty());
  // Scratch is private. Wait for the recorded call rather than writing a
  // marker into a shared host temporary directory.
  // Agent exposes toolStarted through EventsRequest reads only.
  const auto deadline = std::chrono::steady_clock::now() + 3s;
  while (!Events(conversation).View().contains("toolStarted") &&
         std::chrono::steady_clock::now() < deadline)
    std::this_thread::sleep_for(10ms);
  ASSERT_TRUE(Events(conversation).View().contains("toolStarted"));
  ASSERT_TRUE(Call(*external, A::RequestPayload::ConversationCancelRequest,
                   [&](Builder& b) {
                     return A::CreateConversationCancelRequest(
                                b, b.CreateString(conversation))
                         .Union();
                   })
                  .Code()
                  .empty());
  WaitUntilIdle(conversation);
  EXPECT_TRUE(Events(conversation).View().contains("cancelled"));
}

TEST_F(AgentProjectFixture,
       ExternalShellCallsHaveVisibleHistoryAndCanBeCancelled) {
  if (::geteuid() == 0)
    GTEST_SKIP() << "Shell commands require an unprivileged project user";
  StartProject(true);
  const auto conversation = Conversation("external-shell-cancel");
  auto pending = std::async(std::launch::async, [&] {
    return Tool(conversation, "project_shell",
                R"({"command":"sleep 20"})");
  });
  // Agent exposes toolStarted through EventsRequest reads only.
  const auto deadline = std::chrono::steady_clock::now() + 3s;
  while (!Events(conversation).View().contains("toolStarted") &&
         std::chrono::steady_clock::now() < deadline)
    std::this_thread::sleep_for(10ms);
  ASSERT_TRUE(Events(conversation).View().contains("toolStarted"));
  ASSERT_TRUE(Call(*human, A::RequestPayload::ConversationCancelRequest,
                   [&](Builder& b) {
                     return A::CreateConversationCancelRequest(
                                b, b.CreateString(conversation))
                         .Union();
                   })
                  .Code()
                  .empty());

  EXPECT_EQ(pending.get().Code(), "cancelled");
  const auto events = Events(conversation).View();
  EXPECT_TRUE(events.contains("toolStarted"));
  EXPECT_TRUE(events.contains("toolFinished"));
  EXPECT_TRUE(events.contains("sleep 20"));
}

TEST_F(AgentProjectFixture, ShellOriginAndApprovalsFromTheModelHaveNoEffect) {
  if (::geteuid() == 0)
    GTEST_SKIP() << "Shell commands require an unprivileged project user";
  StartProject(true);
  const auto conversation = Conversation("shell-read-only");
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
      Tool(Conversation("shell-environment"), "project_shell",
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
  const auto conversation = Conversation("card-permission-approvals");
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
  const auto conversation = Conversation("shell-asyncio");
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
  const auto conversation = Conversation("reload-permission-set");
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
  const auto conversation = Conversation("operation-acts");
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


TEST_F(AgentProjectFixture,
       HelperScopesGuardInspectionFilesSavesRunsRecordsAndLogs) {
  Write(directory.path / "project/definitions/allowed/_card.json",
        R"({"type":"draft","symbol":"pencil.and.outline"})");
  Write(directory.path / "project/definitions/allowed/README.md",
        "---\ntitle: allowed\ndescription: VISIBLE_CARD_SENTINEL\n---\n");
  Write(directory.path / "project/definitions/secret/_card.json",
        R"({"type":"trigger","symbol":"play.circle"})");
  Write(directory.path / "project/definitions/writer/_card.json",
        R"({"type":"draft","symbol":"pencil.and.outline"})");
  Write(directory.path / "project/definitions/secret/README.md",
        "---\ntitle: secret\ndescription: HIDDEN_CARD_SENTINEL\n---\n");
  Write(directory.path / "project/definitions/outer/_card.json",
        R"({"type":"subgraph","symbol":"link"})");
  Write(directory.path / "project/externals/outer/tsugumi.json",
        R"({"name":"Nested","canvas":{"cards":[],"connections":[]}})");
  Write(directory.path / "project/externals/outer/definitions/child/_card.json",
        R"({"type":"draft","symbol":"pencil.and.outline"})");
  Write(directory.path / "project/externals/outer/definitions/other/_card.json",
        R"({"type":"draft","symbol":"pencil.and.outline"})");
  StartProject();
  const auto conversation = Conversation("helper-card-scope");
  const auto before =
      Read(directory.path / "project/definitions/secret/_card.json");
  ModelServer model;
  const std::vector<std::pair<std::string, std::string>> calls{
      {"project_inspect", "{}"},
      {"read", R"({"path":"definitions/secret/_card.json"})"},
      {"read", R"({"path":"definitions/allowed/_card.json"})"},
      {"read",
       R"({"path":"externals/outer/definitions/child/_card.json"})"},
      {"read",
       R"({"path":"externals/outer/definitions/other/_card.json"})"},
      {"tools", Family("project", "save", R"({"base_rev":0,"changes":[{"value_type":"RemoveDefinition","value":{"id":"secret"}}]})")},
      {"run",
       R"({"base_rev":0,"mode":"workflow"})"},
      {"read", R"({"path":"run:not-a-run/secret"})"},
      {"read", R"({"path":"run:not-a-run/secret.log"})"},
      {"tools", Family("project", "save", R"({"base_rev":0,"changes":[{"value_type":"SetProject","value":{"json":"{}"}}]})")},
      {"read", R"({"path":"definitions/writer/_card.json"})"},
      {"tools", Family("project", "save", R"({"base_rev":0,"changes":[{"value_type":"RemoveDefinition","value":{"id":"allowed"}}]})")}};
  for (size_t i = 0; i < calls.size(); ++i) {
    const auto id = "scope-call-" + std::to_string(i);
    model.Queue(AnthropicTool(id, calls[i].first, calls[i].second));
  }
  model.Queue(AnthropicText("Scope checks complete."));
  Configure(model);
  const auto delegated = Tool(
      conversation, "delegate",
      R"({"tasks":[{"name":"scoped","instruction":"Exercise only the supplied tool calls.","read_cards":["allowed","outer/child"],"write_cards":["writer"],"run_cards":[]}]})",
      "scoped-delegate");
  ASSERT_TRUE(delegated.Code().empty()) << delegated.View();
  const auto requests = model.Requests();
  ASSERT_EQ(requests.size(), calls.size() + 1);
  for (size_t i = 0; i < calls.size(); ++i) {
    const auto pointer =
        "/messages/" + std::to_string(2 * (i + 1)) + "/content/0";
    const bool denied = i != 0 && i != 2 && i != 3;
    EXPECT_EQ(JsonString(requests[i + 1], pointer + "/type"), "tool_result");
    EXPECT_EQ(JsonString(requests[i + 1], pointer + "/tool_use_id"),
              std::to_string(i + 1));
    EXPECT_EQ(JsonBool(requests[i + 1], pointer + "/is_error"), denied)
        << calls[i].first << ' ' << calls[i].second << '\n'
        << JsonString(requests[i + 1], pointer + "/content");
    EXPECT_FALSE(requests[i + 1].contains("HIDDEN_CARD_SENTINEL"));
  }
  EXPECT_TRUE(requests[1].contains("VISIBLE_CARD_SENTINEL"));
  EXPECT_EQ(Read(directory.path / "project/definitions/secret/_card.json"),
            before);
}


TEST_F(AgentProjectFixture, HelperOwnsTheCardItReservesFromEmptySets) {
  StartProject(false, FixtureProjectDocument(R"({"name":"Helper project"})"));
  const auto conversation = Conversation("helper-created-card");
  const auto rev = JsonString(JsonString(Inspect(conversation).View(), "/text"),
                              "/value/rev");
  ModelServer model;
  model.Queue(AnthropicTool("reserve", "tools", R"({"family":"project","action":"card_id","arguments":{"name":"Helper card"}})"));
  Configure(model);
  auto delegated = std::async(std::launch::async, [&] {
    return Tool(
        conversation, "delegate",
        R"({"tasks":[{"name":"creator","instruction":"Reserve and implement a new Card.","read_cards":[],"write_cards":[],"run_cards":[]}]})",
        "creator-delegate");
  });
  const std::shared_ptr<void> ensure_response(&model, [&model](void*) {
    model.Queue(AnthropicText("Stop the reservation scenario."));
  });
  if (!model.WaitForRequests(2)) {
    model.Queue(AnthropicText("Stop the failed reservation scenario."));
    (void)delegated.get();
    FAIL() << "The helper did not report its reservation";
    return;
  }
  const auto reservation_request = model.Requests()[1];
  EXPECT_EQ(JsonString(reservation_request, "/messages/2/content/0/type"),
            "tool_result");
  EXPECT_EQ(
      JsonString(reservation_request, "/messages/2/content/0/tool_use_id"),
      "1");
  EXPECT_FALSE(JsonBool(reservation_request, "/messages/2/content/0/is_error"));
  const auto reserved =
      JsonString(reservation_request, "/messages/2/content/0/content");
  EXPECT_EQ(JsonString(reserved, "/reply"), "CardIdResult");
  const auto id = JsonString(reserved, "/value/id");
  ASSERT_FALSE(id.empty());
  const auto path = "definitions/" + id + "/src/own.txt";
  const auto graph =
      R"({"name":"Helper project","nixPath":[],"canvas":{"cards":[{"id":)" +
      Quote(id) + R"(}],"connections":[]}})";
  model.Queue(AnthropicTool(
      "save-own", "tools",
      R"({"family":"project","action":"save","arguments":)"
      "{\"base_rev\":" + Quote(rev) +
          ",\"changes\":[{\"value_type\":\"SetProject\",\"value\":{\"json\":" +
          Quote(graph) +
          "}},{\"value_type\":\"PutDefinition\",\"value\":{\"id\":" +
          Quote(id) + ",\"card_json\":" +
          Quote(R"({"type":"draft","symbol":"pencil.and.outline"})") +
          ",\"readme\":" + Quote(host::CardReadme(id)) +
          "}},{\"value_type\":\"PutSource\",\"value\":{\"path\":" +
          Quote(path) + ",\"bytes\":[111,119,110]}}]}}"));
  model.Queue(AnthropicTool("read-own", "read",
                            "{\"path\":" + Quote(path) + "}"));
  model.Queue(AnthropicText("The new Card is readable and writable."));
  const auto result = delegated.get();
  ASSERT_TRUE(result.Code().empty()) << result.View();
  const auto requests = model.Requests();
  ASSERT_EQ(requests.size(), 4u);
  EXPECT_EQ(JsonString(requests[2], "/messages/4/content/0/type"),
            "tool_result");
  EXPECT_EQ(JsonString(requests[2], "/messages/4/content/0/tool_use_id"), "2");
  EXPECT_FALSE(JsonBool(requests[2], "/messages/4/content/0/is_error"));
  EXPECT_EQ(JsonString(requests[3], "/messages/6/content/0/type"),
            "tool_result");
  EXPECT_EQ(JsonString(requests[3], "/messages/6/content/0/tool_use_id"), "3");
  EXPECT_FALSE(JsonBool(requests[3], "/messages/6/content/0/is_error"));
  const auto content = JsonString(requests[3], "/messages/6/content/0/content");
  EXPECT_EQ(content, "own\n");
  EXPECT_EQ(Read(directory.path / "project" / path), "own");
}


TEST_F(AgentProjectFixture, UnlistedProjectToolsCannotBeCalledExternally) {
  StartProject();
  const auto conversation = Conversation("unlisted-tools");
  for (const auto* name : {"view_save", "view_set_visible", "project_open",
                           "session_hello", "run_definition_paths"})
    EXPECT_EQ(Tool(conversation, name, "{}").Code(), "not_found");
}
}  // namespace
}  // namespace tsugumi::test
