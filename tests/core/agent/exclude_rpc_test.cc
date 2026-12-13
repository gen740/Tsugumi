#include <sys/stat.h>

#include <map>

#include "project_fixture.hh"
#include "tsugumi/document/text.hh"
#include "tsugumi/protocol/layout_document_generated.h"
#include "tsugumi/util/crypto.hh"
#include "tsugumi/util/json_object.hh"

namespace tsugumi::test {
namespace {
namespace j = ::tsugumi::json;
auto ExpectPlaced(const std::string& bytes, const std::string& card,
                  double x, double y) -> void {
  using namespace document_text;
  ASSERT_TRUE(verify(Schema::Layout, bytes));
  const auto* cards = root<Tsugumi::Layout::Layout>(bytes).cards();
  ASSERT_NE(cards, nullptr);
  for (const auto* place : *cards) {
    if (place->key()->str() != card) continue;
    ASSERT_TRUE(place->x() && place->y());
    EXPECT_DOUBLE_EQ(*place->x(), x);
    EXPECT_DOUBLE_EQ(*place->y(), y);
    return;
  }
  ADD_FAILURE() << "No layout entry for " << card;
}

auto DocumentBytes(const std::string& path, const std::string& text) -> std::string {
  using namespace document_text;
  if (path.ends_with("/_card.json"))
    return print(Schema::Card, parse(Schema::Card, path, text));
  return text;
}

class AgentExclusionRPC : public AgentProjectFixture {
 protected:
  auto RegisterAttached(const std::filesystem::path& folder) -> void {
    ASSERT_TRUE(Call(*host, H::RequestPayload::RegisterFolderRequest,
                     [&](Builder& b) {
                       return H::CreateRegisterFolderRequest(
                                  b, b.CreateString(project_id),
                                  b.CreateString("folder:copy"),
                                  b.CreateString(folder.string()))
                           .Union();
                     })
                    .Code()
                    .empty());
  }
  auto Attach(const std::string& conversation,
              const std::filesystem::path& folder) -> void {
    (void)conversation;
    RegisterAttached(folder);
  }
  auto CopyAttached(const std::string& conversation,
                    const std::filesystem::path& folder) -> Reply {
    return Tool(conversation, "project_copy",
                j::Encode(j::Members{{"source", Quote("attached")},
                                     {"folder", Quote(folder.string())},
                                     {"card", Quote("sub")},
                                     {"id", Quote("copied")},
                                     {"name", Quote("Copied Card")},
                                     {"x", "120"},
                                     {"y", "240"},
                                     {"base_rev", Quote("0")}}));
  }
  auto ImportAttached(const std::string& conversation,
                      const std::filesystem::path& folder) -> Reply {
    return Tool(conversation, "project_copy",
                j::Encode(j::Members{{"source", Quote("attached")},
                                     {"folder", Quote(folder.string())},
                                     {"id", Quote("imported")},
                                     {"x", "120"},
                                     {"y", "240"},
                                     {"base_rev", Quote("0")}}));
  }
  auto Error(const Reply& reply) -> std::string {
    if (!reply.Code().empty()) return reply.Code();
    const auto raw = JsonString(reply.View(), "/text");
    if (!raw.starts_with('{')) return {};
    return j::Text(j::Object(j::Get(j::Object(raw), "value", "{}")), "kind");
  }
  auto Diagnostic(const Reply& reply) -> std::string {
    return reply.Code().empty() ? JsonString(reply.View(), "/text")
                                : reply.Failure()->message()->str();
  }
  auto Open(const std::vector<std::string>& excluded, bool shell = false)
      -> std::string {
    Write(directory.path / "project/definitions/public/_card.json",
          R"({"type":"draft","symbol":"pencil.and.outline"})");
    Write(directory.path / "project/definitions/hidden/_card.json",
          R"({"type":"draft","symbol":"pencil.and.outline"})");
    Write(directory.path / "project/definitions/hidden/src/secret.txt",
          "EXCLUDED_CONTENT_SENTINEL");
    std::vector<std::string> entries;
    for (const auto& path : excluded) entries.push_back(Quote(path));
    StartProject(shell, j::Encode(j::Members{
                            {"name", "\"Project\""},
                            {"nixPath", "[]"},
                            {"agentExclude", j::Encode(entries)},
                            {"canvas", R"({"cards":[],"connections":[]})"}}));
    const auto conversation = Conversation("exclusion");
    return conversation;
  }
};
TEST_F(AgentExclusionRPC,
       AttachedProjectImportIncludesNestedExternalsAndBinarySources) {
  const auto folder = directory.path / "RCW 86";
  const std::string project =
      R"({"name":"RCW 86","nixPath": [],"canvas":{"cards":[{"id":"sub"}],"connections":[]}})";
  const std::map<std::string, std::string> files{
      {"tsugumi.json", project},
      {"layout.bin",
       document_text::parse(document_text::Schema::Layout, "layout.bin",
                            R"({"cards":[{"key":"sub","x":10,"y":20}]})")},
      {"definitions/sub/_card.json", R"({"type":"subgraph","symbol":"link"})"},
      {"externals/sub/tsugumi.json",
       R"({"canvas":{"cards":[{"id":"data"}],"connections":[]}})"},
      {"externals/sub/definitions/data/_card.json",
       R"({"type":"draft","symbol":"pencil.and.outline"})"},
      {"externals/sub/definitions/data/src/raw.bin",
       std::string("\0\xff\x80\n", 4)}};
  for (const auto& [path, bytes] : files) Write(folder / path, bytes);
  WriteFixtureProjectTree(folder, Read(folder / "tsugumi.json"));
  const auto c = Open({".git"});
  EXPECT_EQ(Error(ImportAttached(c, folder)), "permission_denied");
  RegisterAttached(folder);
  EXPECT_FALSE(
      std::filesystem::exists(directory.path / "project/externals/imported"));
  const auto imported = ImportAttached(c, folder);
  ASSERT_EQ(Error(imported), "") << Diagnostic(imported);
  const auto destination = directory.path / "project";
  for (const auto& [path, bytes] : files) {
    EXPECT_EQ(Read(destination / "externals/imported" / path),
              DocumentBytes(path, Read(folder / path)))
        << path;
    (void)bytes;
  }
  EXPECT_EQ(
      j::Text(j::Object(Read(destination / "definitions/imported/_card.json")),
              "type"),
      "subgraph");
  EXPECT_EQ(Read(destination / "definitions/imported/README.md"),
            host::CardReadme("imported"));
  ExpectPlaced(Read(destination / "layout.bin"), "imported", 120, 240);
  const auto inspected = Inspect(c);
  ASSERT_EQ(Error(inspected), "") << Diagnostic(inspected);
  EXPECT_TRUE(inspected.View().contains(
      "externals/imported/externals/sub/definitions/data/src/raw.bin"));
  const auto copied = Tool(
      c, "project_copy",
      R"({"source":"card","base_rev":"1","files":[{"from":"externals/imported/externals/sub/definitions/data/src/raw.bin","to":"definitions/public/raw.bin"}]})");
  ASSERT_EQ(Error(copied), "") << Diagnostic(copied);
  EXPECT_EQ(Read(destination / "definitions/public/raw.bin"),
            files.at("externals/sub/definitions/data/src/raw.bin"));
}

TEST_F(AgentExclusionRPC,
       AttachedProjectImportRefusesExcludedContentsBeforeSaving) {
  const auto folder = directory.path / "attached";
  Write(folder / "tsugumi.json",
        FixtureProjectDocument(R"({"canvas":{"cards":[],"connections":[]}})"));
  const auto secret = folder / "externals/sub/definitions/data/src/raw.bin";
  Write(secret, "EXCLUDED_ATTACHMENT");
  const auto c = Open({secret.string()});
  Attach(c, folder);
  const auto result = ImportAttached(c, folder);
  EXPECT_EQ(Error(result), "not_found") << Diagnostic(result);
  EXPECT_FALSE(
      std::filesystem::exists(directory.path / "project/definitions/imported"));
  EXPECT_FALSE(
      std::filesystem::exists(directory.path / "project/externals/imported"));
}

TEST_F(AgentExclusionRPC,
       AttachedProjectImportRefusesExcludedDestinationBeforeSaving) {
  const auto folder = directory.path / "attached";
  Write(folder / "tsugumi.json",
        FixtureProjectDocument(R"({"canvas":{"cards":[],"connections":[]}})"));
  const auto c = Open({"externals/imported"});
  Attach(c, folder);
  const auto result = ImportAttached(c, folder);
  EXPECT_EQ(Error(result), "not_found") << Diagnostic(result);
  EXPECT_FALSE(
      std::filesystem::exists(directory.path / "project/definitions/imported"));
  EXPECT_FALSE(
      std::filesystem::exists(directory.path / "project/externals/imported"));
}

TEST_F(AgentExclusionRPC,
       FileCopyRefusesFoldersAndNonFilesUsingTheSuppliedPath) {
  const auto folder = directory.path / "attached";
  std::filesystem::create_directories(folder);
  const auto c = Open({".git"});
  Attach(c, folder);
  // Any file operation creates this conversation's private scratch directory.
  const auto missing = Tool(
      c, "project_copy",
      R"({"source":"scratch","base_rev":"0","files":[{"from":"missing","to":"definitions/public/copied.bin"}]})");
  EXPECT_EQ(Error(missing), "invalid_path") << Diagnostic(missing);
  EXPECT_FALSE(Diagnostic(missing).contains(directory.path.string()));
  EXPECT_FALSE(Diagnostic(missing).contains(".tsugumi/agent-files"));
  const auto private_root = directory.path / "project/.tsugumi/agent-files";
  const auto scratch =
      std::filesystem::directory_iterator(private_root)->path() / "scratch";
  for (const auto& [source, root] :
       std::vector<std::pair<std::string, std::filesystem::path>>{
           {"attached", folder},
           {"card", directory.path / "project"},
           {"scratch", scratch}}) {
    const std::string from = "definitions/initial_params/data";
    std::filesystem::create_directories(root / from);
    ASSERT_EQ(::mkfifo((root / "pipe").c_str(), 0600), 0);
    std::filesystem::create_symlink(root / from, root / "link");
    for (const auto& path : {from, std::string("pipe"), std::string("link"),
                             std::string("missing")}) {
      const auto result =
          Tool(c, "project_copy",
               j::Encode(j::Members{
                   {"source", Quote(source)},
                   {"folder", Quote(folder.string())},
                   {"base_rev", Quote("0")},
                   {"files",
                    j::Encode(std::vector<std::string>{j::Encode(j::Members{
                        {"from", Quote(path)},
                        {"to", Quote("definitions/public/copied.bin")}})})}}));
      SCOPED_TRACE(source + ": " + path);
      EXPECT_EQ(Error(result), source == "card" && path == "missing"
                                   ? "not_found"
                                   : "invalid_path")
          << Diagnostic(result);
      const auto message = Diagnostic(result);
      EXPECT_TRUE(message.contains(path)) << message;
      EXPECT_FALSE(message.contains(directory.path.string())) << message;
      EXPECT_FALSE(message.contains(".tsugumi/agent-files")) << message;
    }
  }
  EXPECT_FALSE(std::filesystem::exists(
      directory.path / "project/definitions/public/copied.bin"));
}

TEST_F(AgentExclusionRPC,
       AttachedCardCopyIncludesNestedExternalsAndBinarySources) {
  const auto folder = directory.path / "attached";
  const std::string project =
      R"({"nixPath": [],"canvas":{"cards":[],"connections":[]}})";
  const std::string binary("\0\xff\x80\n", 4);
  Write(folder / "tsugumi.json", project);
  Write(folder / "definitions/sub/_card.json",
        R"({"type":"subgraph","symbol":"link"})");
  Write(folder / "definitions/sub/README.md",
        "---\ntitle: Sub\ndescription: Keep this\n---\n");
  Write(folder / "externals/sub/tsugumi.json", project);
  Write(folder / "externals/sub/definitions/next/_card.json",
        R"({"type":"subgraph","symbol":"link"})");
  Write(folder / "externals/sub/externals/next/tsugumi.json", project);
  const auto definition =
      "externals/sub/externals/next/definitions/data/_card.json";
  Write(folder / definition,
        R"({"type":"draft","symbol":"pencil.and.outline"})");
  const auto source =
      "externals/sub/externals/next/definitions/data/src/raw.bin";
  Write(folder / source, binary);
  WriteFixtureProjectTree(folder, Read(folder / "tsugumi.json"));
  const auto c = Open({".git"});
  const auto args = j::Encode(j::Members{{"source", Quote("attached")},
                                         {"folder", Quote(folder.string())},
                                         {"card", Quote("sub")},
                                         {"id", Quote("copied")},
                                         {"base_rev", Quote("0")}});
  EXPECT_EQ(Error(Tool(c, "project_copy", args)), "permission_denied");
  Attach(c, folder);
  const auto copied = CopyAttached(c, folder);
  ASSERT_EQ(Error(copied), "") << copied.View();
  const auto destination = directory.path / "project";
  EXPECT_EQ(
      Read(destination /
           "externals/copied/externals/next/definitions/data/src/raw.bin"),
      binary);
  EXPECT_EQ(Read(destination /
                 "externals/copied/externals/next/definitions/data/_card.json"),
            DocumentBytes(definition, Read(folder / definition)));
  EXPECT_EQ(
      j::Text(j::Object(Read(destination / "definitions/copied/_card.json")),
              "type"),
      "subgraph");
  EXPECT_EQ(Read(destination / "definitions/copied/README.md"),
            "---\ntitle: Sub\ndescription: Keep this\n---\n");
  ExpectPlaced(Read(destination / "layout.bin"), "copied", 120, 240);
  EXPECT_EQ(Read(folder / source), binary);
  EXPECT_EQ(Read(folder / "definitions/sub/README.md"),
            "---\ntitle: Sub\ndescription: Keep this\n---\n");
}

TEST_F(AgentExclusionRPC, AttachedCardCopyRefusesExcludedClosureBeforeSaving) {
  const auto folder = directory.path / "attached";
  Write(folder / "tsugumi.json",
        FixtureProjectDocument(R"({"canvas":{"cards":[],"connections":[]}})"));
  Write(folder / "definitions/sub/_card.json",
        R"({"type":"subgraph","symbol":"link"})");
  Write(folder / "externals/sub/tsugumi.json",
        R"({"canvas":{"cards":[],"connections":[]}})");
  Write(folder / "externals/sub/definitions/data/_card.json",
        R"({"type":"draft","symbol":"pencil.and.outline"})");
  const auto secret = folder / "externals/sub/definitions/data/src/raw.bin";
  Write(secret, "EXCLUDED_ATTACHMENT");
  const auto c = Open({secret.string()});
  Attach(c, folder);
  const auto result = CopyAttached(c, folder);
  EXPECT_EQ(Error(result), "not_found") << Diagnostic(result);
  EXPECT_FALSE(Diagnostic(result).contains("EXCLUDED_ATTACHMENT"));
  EXPECT_FALSE(
      std::filesystem::exists(directory.path / "project/definitions/copied"));
  EXPECT_FALSE(
      std::filesystem::exists(directory.path / "project/externals/copied"));
}

TEST_F(AgentExclusionRPC, AttachedCardCopyRejectsFoldersThatAreNotProjects) {
  const auto folder = directory.path / "attached";
  Write(folder / "note.txt", "An ordinary attached folder");
  const auto c = Open({".git"});
  Attach(c, folder);
  const auto result = CopyAttached(c, folder);
  EXPECT_EQ(Error(result), "invalid_project") << Diagnostic(result);
  EXPECT_FALSE(
      std::filesystem::exists(directory.path / "project/definitions/copied"));
}

TEST_F(AgentExclusionRPC,
       AttachedFileCopyKeepsTypedRefusalsForNonSourceDestinations) {
  const auto folder = directory.path / "attached";
  Write(folder / "note.txt", "Attached source bytes");
  const auto c = Open({".git"});
  Attach(c, folder);
  for (const auto* to : {"definitions", "definitions/public/",
                         "definitions/public/_card.json"}) {
    const auto result =
        Tool(c, "project_copy",
             j::Encode(j::Members{
                 {"source", Quote("attached")},
                 {"folder", Quote(folder.string())},
                 {"base_rev", Quote("0")},
                 {"files",
                  j::Encode(std::vector<std::string>{j::Encode(j::Members{
                      {"from", Quote("note.txt")}, {"to", Quote(to)}})})}}));
    EXPECT_EQ(Error(result), "permission_denied") << Diagnostic(result);
  }
}

TEST_F(AgentExclusionRPC, FileReadListWriteAndPolicyChangesAreEnforcedByHost) {
  const auto c = Open({"definitions/hidden", ".git"});
  const auto listed =
      Tool(c, "project_file_list", R"({"path":"definitions","depth":8})");
  ASSERT_TRUE(listed.Code().empty());
  EXPECT_FALSE(listed.View().contains("hidden"));
  EXPECT_FALSE(Inspect(c).View().contains("EXCLUDED_CONTENT_SENTINEL"));
  EXPECT_EQ(Error(Tool(c, "project_file_read",
                       R"({"path":"definitions/hidden/src/secret.txt"})")),
            "not_found");
  EXPECT_EQ(
      Error(Tool(
          c, "project_edit",
          R"({"edits":[{"file_path":"definitions/hidden/new.txt","put":"forbidden","expect_missing":true}]})")),
      "not_found");
  EXPECT_EQ(
      Error(Tool(
          c, "project_edit",
          R"({"edits":[{"file_path":"tsugumi.json","selector":[{"field":"agentExclude"}],"old_value":{"present":true,"value":["definitions/hidden",".git"]},"new_value":{"present":true,"value":[]}}]})")),
      "permission_denied");
  EXPECT_EQ(
      Error(Tool(
          c, "project_save",
          R"({"base_rev":"0","changes":[{"value_type":"SetProject","value":{"json":"{\"name\":\"Project\",\"nixPath\":[],\"agentExclude\":[],\"canvas\":{\"cards\":[],\"connections\":[]}}"}}]})")),
      "permission_denied");
  EXPECT_FALSE(std::filesystem::exists(directory.path /
                                       "project/definitions/hidden/new.txt"));
}
TEST_F(AgentExclusionRPC, CanvasPixelsCannotBypassExclusions) {
  const auto conversation = Open({"definitions/hidden", ".git"});
  EXPECT_EQ(Error(Tool(conversation, "project_snapshot", "{}")),
            "permission_denied");
}
TEST_F(AgentExclusionRPC, ProjectFileOffsetsAddressTheVisibleGraph) {
  for (const auto* id : {"public", "hidden"})
    Write(directory.path / "project/definitions" / id / "_card.json",
          R"({"type":"draft","symbol":"pencil.and.outline"})");
  StartProject(false, R"({"name":"Project","nixPath":[],"agentExclude":["definitions/hidden"],"canvas":{"cards":[{"id":"public"},{"id":"hidden"}],"connections":[]}})");
  const auto conversation = Conversation("pages");
  const auto read = [&](const std::string& args) {
    const auto reply = Tool(conversation, "project_file_read", args);
    EXPECT_EQ(Error(reply), "") << Diagnostic(reply);
    return j::Object(j::Get(j::Object(JsonString(reply.View(), "/text")), "value", "{}"));
  };
  const auto whole = read(R"({"path":"tsugumi.json"})");
  const auto text = j::Text(whole, "bytes");
  ASSERT_TRUE(text.contains("public"));
  ASSERT_FALSE(text.contains(R"("id":"hidden")"));
  const auto first = read(R"({"path":"tsugumi.json","limit_bytes":12})");
  ASSERT_FALSE(j::Bool(j::Get(first, "eof")));
  const auto second = read(j::Encode(j::Members{
      {"path", Quote("tsugumi.json")}, {"offset", first.at("next_offset")},
      {"if_hash", first.at("hash")}}));
  EXPECT_EQ(j::Text(first, "bytes") + j::Text(second, "bytes"), text);
  EXPECT_EQ(second.at("size_bytes"), whole.at("size_bytes"));
  EXPECT_EQ(second.at("hash"), first.at("hash"));
  EXPECT_TRUE(j::Bool(j::Get(second, "eof")));
}

TEST_F(AgentExclusionRPC, FilesOutsideTheProjectFilesAreNamedAsSuch) {
  Write(directory.path / "project/reference/notes/flow.md", "reference");
  Write(directory.path / "project/private/flow.md", "hidden");
  const auto c = Open({"private"});
  for (const auto* name : {"project_file_read", "project_file_list"}) {
    for (const auto* path : {"reference/notes/flow.md", "reference"}) {
      const auto result =
          Tool(c, name, j::Encode(j::Members{{"path", Quote(path)}}));
      EXPECT_EQ(Error(result), "invalid_path") << name << " " << path;
      EXPECT_TRUE(Diagnostic(result).contains(
          "is in the project folder but not among the files"))
          << Diagnostic(result);
      EXPECT_TRUE(Diagnostic(result).contains("A trackedPaths entry makes it readable"));
      EXPECT_TRUE(Diagnostic(result).contains("Attach > Attach Folder"));
    }
  }
  // Paths the person hid from the Agent and absent paths stay missing.
  for (const auto* path : {"private/flow.md", "reference/absent.md"})
    EXPECT_EQ(Error(Tool(c, "project_file_read",
                         j::Encode(j::Members{{"path", Quote(path)}}))),
              "not_found")
        << path;
}
TEST_F(AgentExclusionRPC, AnAttachedProjectFolderIsReadThroughItsAttachment) {
  const auto folder = directory.path / "project/reference/bambalab";
  Write(folder / "notes/flow.md", "ATTACHED_REFERENCE");
  const auto c = Open({});
  Attach(c, folder);
  for (const auto& [path, relative] :
       std::vector<std::pair<std::string, std::string>>{
           {"reference/bambalab/notes/flow.md", "notes/flow.md"},
           {"reference/bambalab", ""}}) {
    const auto result = Tool(c, "project_file_read",
                             j::Encode(j::Members{{"path", Quote(path)}}));
    EXPECT_EQ(Error(result), "invalid_path") << path;
    const auto diagnostic = Diagnostic(result);
    EXPECT_TRUE(diagnostic.contains("already allowed you to read"))
        << diagnostic;
    // read takes the file's absolute path in the attached folder.
    EXPECT_TRUE(diagnostic.contains("read takes its absolute path ")) << diagnostic;
    EXPECT_EQ(diagnostic.contains("/bambalab/notes/flow.md;"), !relative.empty())
        << diagnostic;
    EXPECT_FALSE(diagnostic.contains("ask the person")) << diagnostic;
  }
  // The read it points to needs no further permission.
  const auto read =
      Tool(c, "attached_folder_read",
           j::Encode(j::Members{{"folder", Quote(folder.string())},
                                {"path", Quote("notes/flow.md")}}));
  EXPECT_TRUE(read.Code().empty()) << read.View();
  EXPECT_TRUE(read.View().contains("ATTACHED_REFERENCE"));
  // A project folder that is not attached still says to attach it.
  Write(directory.path / "project/reference/other/a.md", "other");
  EXPECT_TRUE(Diagnostic(Tool(c, "project_file_read",
                              j::Encode(j::Members{
                                  {"path", Quote("reference/other/a.md")}})))
                  .contains("Attach > Attach Folder"));
}
TEST_F(AgentExclusionRPC, TrackedDataIsReadFromTheProjectFolder) {
  Write(directory.path / "project/data/tokyo.csv", "date,temp\n2025-01-01,7.5\n");
  Write(directory.path / "project/data/hidden.csv", "HIDDEN_DATA_SENTINEL");
  Write(directory.path / "project/loose.csv", "loose");
  StartProject(false, R"({"name":"Project","nixPath":[],"trackedPaths":["data"],"agentExclude":["data/hidden.csv"],"canvas":{"cards":[],"connections":[]}})");
  const auto c = Conversation("tracked");
  const auto read = Tool(c, "project_file_read", R"({"path":"data/tokyo.csv"})");
  EXPECT_EQ(Error(read), "") << Diagnostic(read);
  const auto value = j::Object(j::Get(j::Object(JsonString(read.View(), "/text")), "value", "{}"));
  EXPECT_EQ(j::Text(value, "bytes"), "date,temp\n2025-01-01,7.5\n");
  EXPECT_EQ(j::Text(value, "shell_path"), "data/tokyo.csv");
  EXPECT_TRUE(j::Text(value, "hint").contains("read-only")) << j::Text(value, "hint");
  EXPECT_EQ(Error(Tool(c, "project_file_list", R"({"path":"data"})")),
            "invalid_path");
  EXPECT_EQ(Error(Tool(c, "project_file_read",
                       R"({"path":"data/tokyo.csv","if_hash":"old"})")),
            "invalid_request");
  // The folder lists its files, without the ones the person hid.
  const auto folder = Tool(c, "project_file_read", R"({"path":"data"})");
  EXPECT_EQ(Error(folder), "") << Diagnostic(folder);
  EXPECT_TRUE(folder.View().contains("tokyo.csv")) << folder.View();
  EXPECT_FALSE(folder.View().contains("hidden.csv")) << folder.View();
  EXPECT_EQ(Error(Tool(c, "project_file_read", R"({"path":"data/hidden.csv"})")),
            "not_found");
  // A file the project does not list still says how it could be read.
  const auto loose = Tool(c, "project_file_read", R"({"path":"loose.csv"})");
  EXPECT_EQ(Error(loose), "invalid_path");
  EXPECT_TRUE(Diagnostic(loose).contains("trackedPaths")) << Diagnostic(loose);
}
TEST_F(AgentExclusionRPC, DemoReadListCopyAndHelpersCannotReachExcludedDemo) {
  const auto demo = directory.path / "demos/ja/finished";
  Write(demo / "tsugumi.json",
        FixtureProjectDocument(
            R"({"nixPath": [],"canvas":{"cards":[],"connections":[]}})"));
  Write(demo / "definitions/step/_card.json",
        R"({"type":"draft","symbol":"pencil.and.outline"})");
  Write(demo / "definitions/step/src/note.txt", "EXCLUDED_DEMO_SENTINEL");
  Write(
      directory.path / "demos/ja/index.json",
      R"({"demos":[{"id":"finished","path":"finished","title":"EXCLUDED_TITLE"}]})");
  const auto c = Open({demo.string()});
  EXPECT_FALSE(Tool(c, "demo_list", "{}").View().contains("EXCLUDED_TITLE"));
  EXPECT_EQ(
      Error(Tool(c, "demo_read",
                 R"({"path":"ja/finished/definitions/step/src/note.txt"})")),
      "not_found");
  EXPECT_EQ(
      Error(Tool(
          c, "project_copy",
          R"({"source":"demo","demo":"ja/finished","card":"step","id":"copied","base_rev":"0"})")),
      "not_found");
  ModelServer model;
  model.Queue(AnthropicTool("list", "read", R"({"path":"demo:"})"));
  model.Queue(
      AnthropicTool("read", "read",
                    R"({"path":"demo:ja/finished/definitions/step/src/note.txt"})"));
  model.Queue(AnthropicText("Done"));
  Configure(model);
  const auto result = Tool(
      c, "delegate",
      R"({"tasks":[{"name":"reader","instruction":"Read the bundled examples.","read_cards":[],"write_cards":[],"run_cards":[]}]})");
  ASSERT_TRUE(result.Code().empty()) << result.Code();
  const auto requests = model.Requests();
  ASSERT_EQ(requests.size(), 3u);
  EXPECT_FALSE(requests.back().contains("EXCLUDED_DEMO_SENTINEL"));
  EXPECT_FALSE(requests.back().contains("EXCLUDED_TITLE"));
  EXPECT_TRUE(requests.back().contains("not_found"));
}
TEST_F(AgentExclusionRPC, DemoCardCopySavesItsDefinitionAndSources) {
  const auto demo = directory.path / "demos/en/source";
  Write(demo / "tsugumi.json",
        FixtureProjectDocument(
            R"({"nixPath": [],"canvas":{"cards":[],"connections":[]}})"));
  Write(demo / "definitions/step/_card.json",
        R"({"type":"draft","symbol":"pencil.and.outline"})");
  Write(demo / "definitions/step/README.md",
        "---\ntitle: data\ndescription: Keep description\n---\n");
  Write(demo / "definitions/step/src/note.txt", "COPIED_COMPLETE_SOURCE");
  Write(directory.path / "demos/en/index.json",
        R"({"demos":[{"id":"source","path":"source","title":"Source"}]})");
  const auto c = Open({".git"});
  const auto result = Tool(
      c, "project_copy",
      R"({"source":"demo","demo":"en/source","card":"step","id":"copied","base_rev":"0"})");
  ASSERT_EQ(Error(result), "") << result.View();
  EXPECT_EQ(Read(directory.path / "project/definitions/copied/src/note.txt"),
            "COPIED_COMPLETE_SOURCE");
  EXPECT_TRUE(Read(directory.path / "project/definitions/copied/README.md")
                  .contains("Keep description"));
}
TEST_F(AgentExclusionRPC, AttachedAliasesCannotReadOrCopyExcludedSources) {
  const auto attached = directory.path / "attached";
  Write(attached / "secret.txt", "EXCLUDED_ATTACHMENT");
  const auto c = Open({(attached / "secret.txt").string()});
  ASSERT_TRUE(Call(*host, H::RequestPayload::RegisterFolderRequest,
                   [&](Builder& b) {
                     return H::CreateRegisterFolderRequest(
                                b, b.CreateString(project_id),
                                b.CreateString("folder:excluded"),
                                b.CreateString(attached.string()))
                         .Union();
                   })
                  .Code()
                  .empty());
  const auto args = j::Encode(
      j::Members{{"folder", Quote(attached.string())}, {"path", Quote("")}});
  EXPECT_FALSE(
      Tool(c, "attached_folder_read", args).View().contains("secret.txt"));
  EXPECT_EQ(
      Error(Tool(c, "attached_folder_read",
                 j::Encode(j::Members{{"folder", Quote(attached.string())},
                                      {"path", Quote("secret.txt")}}))),
      "not_found");
  EXPECT_EQ(
      Error(Tool(
          c, "project_copy",
          "{\"source\":\"attached\",\"folder\":" + Quote(attached.string()) +
              R"(,"base_rev":"0","files":[{"from":"secret.txt","to":"definitions/public/copied.txt"}]})")),
      "not_found");
}
}  // namespace
}  // namespace tsugumi::test
