#include <gtest/gtest.h>
#include <sys/stat.h>

#include <set>

#include "test_document.hh"
#include "tsugumi/document/graph.hh"
#include "tsugumi/document/text.hh"
#include "tsugumi/util/crypto.hh"
#include "tsugumi/util/fs.hh"
#include "permissions.hh"
#include "worker_selection.hh"

namespace tsugumi {
namespace {

auto Invalid(const std::function<void()>& load, std::string_view message,
             std::string_view file = {}) -> void {
  try {
    load();
    ADD_FAILURE() << "accepted invalid document";
  } catch (const DocumentError& error) {
    EXPECT_EQ(error.code, "invalid_document");
    EXPECT_TRUE(std::string_view(error.what()).contains(message))
        << error.what();
    EXPECT_TRUE(std::string_view(error.what()).contains(file)) << error.what();
  }
}

TEST(ProjectDocument, EmbeddedNulReportsItsOwnError) {
  using document_text::Schema;
  const auto parse = [](std::string_view bytes) {
    return document_text::parse(Schema::Project, "tsugumi.json", bytes);
  };
  EXPECT_THROW(parse("{"), DocumentError);
  Invalid([&] { parse(std::string_view("{}\x00{}", 5)); }, "contains a NUL");
}

TEST(ProjectDocument, AtomicWriteWithBareFilename) {
  const auto original = std::filesystem::current_path();
  const auto directory = std::filesystem::temp_directory_path() /
                         ("atomic-write-" + crypto::uuid4());
  std::filesystem::create_directory(directory);
  struct Restore {
    std::filesystem::path original, directory;
    ~Restore() {
      std::filesystem::current_path(original);
      std::filesystem::remove_all(directory);
    }
  } restore{original, directory};
  std::filesystem::current_path(directory);
  ASSERT_NO_THROW(fs::write_atomic("bare-name", "confirmed"));
  EXPECT_EQ(fs::read_file("bare-name"), "confirmed");
}

TEST(ProjectDocument, SpecialFileNamesAreSorted) {
  const auto directory = std::filesystem::temp_directory_path() /
                         ("special-entries-" + crypto::uuid4());
  std::filesystem::create_directory(directory);
  struct Cleanup {
    std::filesystem::path path;
    ~Cleanup() { std::filesystem::remove_all(path); }
  } cleanup{directory};
  ASSERT_EQ(::mkfifo((directory / "z").c_str(), 0600), 0);
  ASSERT_EQ(::mkfifo((directory / "a").c_str(), 0600), 0);
  EXPECT_EQ(fs::list_beneath(directory, "").special,
            (std::vector<std::string>{"a", "z"}));
}

TEST(ProjectDocument, DirectorySyncRejectsInvalidTarget) {
  EXPECT_THROW(fs::fsync_dir("/dev/null"), fs::Error);
}

// The run settings have no built-in values either: a project without one is
// an error, not a project that runs with a value nobody wrote.
TEST(ProjectDocument, RequiresMandatoryFields) {
  const auto complete = json::Object(test::project_json());
  for (const auto* field :
       {"name", "nixPath", "trackedPaths", "agentExclude", "recordLogs",
        "recordIO", "logLimitBytes", "outputLimitBytes", "outputLimitEntries",
        "runWorkerLimit", "maxConcurrency", "nixJobs", "nixCores", "canvas"}) {
    SCOPED_TRACE(field);
    auto project = complete;
    project.erase(field);
    Invalid([&] { parse_project_json(json::Encode(project)); }, field,
            "tsugumi.json");
  }
}

// A file that leaves out run settings names them all in a typed argument, and
// adding them writes exactly those at a new project's values.
TEST(ProjectDocument, AddsOnlyTheMissingRunSettingsAtNewProjectValues) {
  const auto initial = json::Object(initial_project_json("new", {}));
  auto project = json::Object(test::project_json());
  project["maxConcurrency"] = "7";
  project.erase("runWorkerLimit");
  project.erase("nixCores");
  const auto text = json::Encode(project);
  const std::string rel = "externals/inner/tsugumi.json";
  try {
    parse_external_project(rel, text);
    ADD_FAILURE() << "accepted a project without run settings";
  } catch (const DocumentError& error) {
    EXPECT_EQ(error.code, "invalid_document");
    EXPECT_STREQ(error.what(), (rel + ": runWorkerLimit, nixCores are required").c_str());
    EXPECT_EQ(error.args.at("path"), rel);
    EXPECT_EQ(error.args.at(std::string(kMissingRunSettingsArgument)),
              "runWorkerLimit,nixCores");
  }

  const auto added = add_run_settings(rel, text);
  EXPECT_EQ(added.added, (std::vector<std::string>{"runWorkerLimit", "nixCores"}));
  const auto written = json::Object(added.document.text);
  EXPECT_EQ(written.at("runWorkerLimit"), initial.at("runWorkerLimit"));
  EXPECT_EQ(written.at("nixCores"), initial.at("nixCores"));
  EXPECT_EQ(written.at("maxConcurrency"), "7");
  EXPECT_EQ(written.at("nixJobs"), project.at("nixJobs"));
  EXPECT_EQ(written.size(), project.size() + 2);
  EXPECT_EQ(added.document.text, parse_external_project(rel, added.document.text).text);

  const auto complete = add_run_settings(rel, added.document.text);
  EXPECT_TRUE(complete.added.empty());
  EXPECT_EQ(complete.document.text, added.document.text);
}

// Another problem in the file is reported as itself: the run settings are
// named only when they are all that is wrong, and nothing is added.
TEST(ProjectDocument, OtherProblemsComeBeforeMissingRunSettings) {
  auto project = json::Object(test::project_json());
  project.erase("nixJobs");
  project["maxConcurrency"] = "65";
  try {
    parse_project_json(json::Encode(project));
    ADD_FAILURE() << "accepted an invalid project";
  } catch (const DocumentError& error) {
    EXPECT_FALSE(error.args.contains(std::string(kMissingRunSettingsArgument)));
  }
  Invalid([&] { add_run_settings("tsugumi.json", json::Encode(project)); },
          "maxConcurrency must be between 1 and 64", "tsugumi.json");
}

TEST(ProjectDocument, MaxConcurrencyIsOneToSixtyFour) {
  auto project = json::Object(test::project_json());
  EXPECT_EQ(json::UInt(project.at("maxConcurrency")), kDefaultMaxConcurrency);
  for (const auto* valid : {"1", "64"}) {
    project["maxConcurrency"] = valid;
    EXPECT_NO_THROW(parse_project_json(json::Encode(project))) << valid;
  }
  for (const auto* invalid : {"0", "65"}) {
    project["maxConcurrency"] = invalid;
    Invalid([&] { parse_project_json(json::Encode(project)); },
            "maxConcurrency must be between 1 and 64", "tsugumi.json");
  }
}

TEST(ProjectDocument, RefusesALayoutWithAnotherIdentifier) {
  Tsugumi::Layout::LayoutT layout;
  auto card = std::make_unique<Tsugumi::Layout::CardPlaceT>();
  card->key = "a";
  card->x = 1;
  card->y = 2;
  layout.cards.push_back(std::move(card));
  auto bytes = document_text::pack<Tsugumi::Layout::Layout>(layout);
  EXPECT_EQ(bytes.substr(4, 4), "TSGL");
  check_layout("layout.bin", bytes);
  // A FlatBuffer with another file identifier is not a layout.
  bytes.replace(4, 4, "TSGP");
  for (const std::string path : {"layout.bin", "externals/child/layout.bin"})
    Invalid([&] { check_layout(path, bytes); },
            path + ": not a layout FlatBuffer");
  Invalid([&] { check_layout("layout.bin", "abc"); },
          "layout.bin: not a layout FlatBuffer");
}

TEST(ProjectDocument, EnforcesRequiredAndEffectiveFieldsForEveryCardType) {
  for (const std::string kind :
       {"code", "merge", "collect", "draft", "trigger", "subgraph"}) {
    SCOPED_TRACE(kind);
    json::Members fields{{"type", json::Quote(kind)}};
    if (kind == "merge") fields["inputs"] = R"([{"name":"in"}])";
    const auto defaults =
        json::Object(parse_card_json("card", json::Encode(fields)).text);
    EXPECT_EQ(json::Text(defaults, "symbol"), "none");
    if (kind == "code" || kind == "merge" || kind == "collect") {
      EXPECT_EQ(defaults.at("maxRuns"), "1");
      EXPECT_EQ(json::Text(defaults, "recordIO"), "project");
    }
    for (const auto& [field, _] : fields) {
      auto without = fields;
      without.erase(field);
      Invalid([&] { parse_card_json("card", json::Encode(without)); }, field,
              "definitions/card/_card.json");
    }
    const std::string forbidden =
        defaults.contains("maxRuns") ? "boundary" : "maxRuns";
    fields[forbidden] = "null";
    Invalid([&] { parse_card_json("card", json::Encode(fields)); },
            forbidden + " is not allowed on type " + kind);
  }
}

TEST(ProjectDocument, RejectsInvalidValuesAndNames) {
  struct CardCase {
    const char* patch;
    const char* error;
  };
  for (
      const auto& [patch, error] : {
          CardCase{R"({"type":"merge","inputs":[]})", "inputs"},
          CardCase{R"({"type":"code","inputs":[{"name":".hidden"}]})",
                   "inputs"},
          CardCase{R"({"type":"code","inputs":[{"name":"In"}]})", "inputs"},
          CardCase{R"({"type":"code","inputs":[{"name":"in"},{"name":"in"}]})",
                   "duplicate"},
          CardCase{R"({"type":"code","maxRuns":0})", "maxRuns"},
          CardCase{R"({"type":"code","recordIO":true})", "recordIO"},
          CardCase{R"({"type":"code","timeoutSeconds":-1})", "timeoutSeconds"},
          CardCase{R"({"type":"code","systems":[]})", "systems"},
          CardCase{R"({"type":"code","systems":["riscv64-linux"]})", "systems"},
          CardCase{
              R"({"type":"code","systems":["x86_64-linux","x86_64-linux"]})",
              "duplicate systems"},
          CardCase{R"({"type":"code","secrets":["Secret"]})", "secrets"},
          CardCase{R"({"type":"code","secrets":["secret","secret"]})",
                   "duplicate"},
          CardCase{R"({"type":"code","sandbox":{"pid":null}})", "sandbox.pid"},
          CardCase{
              R"({"type":"code","sandbox":{"filesystem":true,"pid":true,"ipc":true,"identity":true,"limits":{"cpu":257,"memoryMiB":0}}})",
              "sandbox.limits.cpu"},
          CardCase{
              R"({"type":"code","sandbox":{"filesystem":true,"pid":true,"ipc":true,"identity":true,"limits":{"cpu":0,"memoryMiB":1048577}}})",
              "sandbox.limits.memoryMiB"},
          CardCase{R"({"type":"code","grants":{"gui":null}})", "grants.gui"},
          CardCase{
              R"({"type":"code","grants":{"network":false,"gui":false,"hostPaths":[{"name":"data"}]}})",
              "grants.hostPaths.write"},
          {R"({"type":"code","grants":{"network":false,"gui":false,"hostPaths":[{"name":"data","path":"/data","write":false}]}})",
           "path"},
          CardCase{
              R"({"type":"code","grants":{"network":false,"gui":false,"devices":["Jtag"]}})",
              "grants.devices"},
          CardCase{
              R"({"type":"code","grants":{"network":false,"gui":false,"devices":["jtag","jtag"]}})",
              "duplicate grants.devices"},
      }) {
    SCOPED_TRACE(patch);
    Invalid([&] { parse_card_json("card", test::card_json(patch)); }, error);
  }
  for (const auto* name : {"Upper", ".hidden", "my-card"}) {
    Invalid(
        [&] { parse_card_json(name, test::card_json(R"({"type":"draft"})")); },
        name);
    Invalid(
        [&] {
          parse_project_json(test::project_json(
              "{\"canvas\":{\"connections\":[],\"cards\":[{\"id\":" +
              json::Quote(name) + "}]}}"));
        },
        name);
  }
  Invalid(
      [&] {
        parse_external_project(
            "externals/child/tsugumi.json",
            test::project_json(
                R"({"boundary":{"inputs":[],"outputs":[{"name":"Out","card":"leaf","port":"out"}]}})"));
      },
      "boundary name");
  Invalid(
      [&] {
        parse_external_project(
            "externals/child/tsugumi.json",
            test::project_json(
                R"({"boundary":{"inputs":[],"outputs":[{"name":"out","card":".leaf","port":"out"}]}})"));
      },
      "boundary card");
  Invalid(
      [&] {
        parse_project_json(test::project_json(
            R"({"canvas":{"cards":[],"connections":[{"from":{"card":"leaf","port":"Out"},"to":{"card":"other","port":"in"}}]}})"));
      },
      "connections port");
  const auto catalog = types::parse_catalog(
      "table Val {} table Outputs { Out:Val; } root_type Outputs;",
      "_outputs.fbs");
  ASSERT_EQ(catalog.errors.size(), 1u);
  EXPECT_TRUE(catalog.errors.front().contains("output port Out"));
}

class ProjectStructure : public ::testing::Test {
 protected:
  std::filesystem::path root = std::filesystem::temp_directory_path() /
                               ("p12-document-" + crypto::uuid4());

  auto TearDown() -> void override { std::filesystem::remove_all(root); }

  auto Put(std::string_view path, std::string_view contents) -> void {
    fs::write_atomic(root / path, contents);
  }

  auto Define(std::string_view prefix, std::string_view id,
              std::string_view fields) -> void {
    const auto path =
        std::string(prefix) + "definitions/" + std::string(id) + "/";
    Put(path + "_card.json", test::card_json(fields));
    Put(path + "README.md", test::readme(id));
  }
};

TEST_F(ProjectStructure, EnforcesDefinitionAndExternalOwnershipAtEveryLevel) {
  const auto load = [&] { load_from_disk(root); };
  Put("tsugumi.json",
      test::project_json(
          R"({"canvas":{"cards":[{"id":"child"}],"connections":[]}})"));
  Invalid(load, "definitions/child/");
  Define("", "child", R"({"type":"subgraph"})");
  Invalid(load, "externals/child/tsugumi.json");
  Put("externals/child/tsugumi.json",
      test::project_json(
          R"({"canvas":{"cards":[{"id":"leaf"}],"connections":[]}})"));
  Invalid(load, "externals/child/definitions/leaf/");
  Define("externals/child/", "leaf", R"({"type":"draft"})");
  ASSERT_NO_THROW(load());
  std::filesystem::remove(root / "externals/child/definitions/leaf/README.md");
  Invalid(load, "externals/child/definitions/leaf/README.md");
  Put("externals/child/definitions/leaf/README.md", "---\ndescription:\n---\n");
  Invalid(load, "front matter needs title");
  Put("externals/child/definitions/leaf/README.md",
      "---\ntitle: Leaf\n description:\n---\n");
  Invalid(load,
          "front matter line 3: key \" description\" has leading whitespace; "
          "write \"description:\" at the start of the line");
  Put("externals/child/definitions/leaf/README.md",
      "---\ntitle: Leaf\nsummary: x\n---\n");
  Invalid(load,
          "front matter line 3: unknown key \"summary\" (expected \"title\" "
          "or \"description\")");
  Put("externals/child/definitions/leaf/README.md", test::readme("Leaf"));
  std::filesystem::create_directories(root /
                                      "externals/child/definitions/extra");
  Invalid(load,
          "externals/child/definitions/extra/ has no canvas Card: add "
          "{\"id\":\"extra\"} to canvas.cards in externals/child/tsugumi.json");
  std::filesystem::remove(root / "externals/child/definitions/extra");
  std::filesystem::create_directories(root /
                                      "externals/child/externals/orphan");
  Invalid(load, "externals/child/externals/orphan/ has no subgraph Card");
  std::filesystem::remove(root / "externals/child/externals/orphan");
  std::filesystem::create_directories(root / "externals/.hidden");
  Invalid(load, ".hidden");
  std::filesystem::remove(root / "externals/.hidden");
  std::filesystem::remove(root / "definitions/child/README.md");
  Invalid(load, "definitions/child/README.md");
  Put("definitions/child/README.md", test::readme(""));
  Invalid(load, "title must be non-empty");
}

TEST_F(ProjectStructure, DeviceGrantsTakeTheKindTheirProjectDeclares) {
  const auto project = [&](std::string_view devices) {
    Put("tsugumi.json",
        test::project_json(
            R"({"devices":)" + std::string(devices) +
            R"(,"canvas":{"cards":[{"id":"fpga"},{"id":"plain"}],"connections":[]}})"));
  };
  project(
      R"([{"name":"jtag","description":"Board cable","kind":"usb"},)"
      R"({"name":"console","description":"UART","kind":"serial"}])");
  Define(
      "", "fpga",
      R"({"type":"code","grants":{"network":false,"gui":false,"devices":["jtag","console"]}})");
  Define("", "plain", R"({"type":"code"})");
  const auto doc = load_from_disk(root);
  const auto graph = resolve(*doc, [](const std::string&) {
    return std::optional<std::string>{};
  });
  EXPECT_EQ(graph->find({"fpga"})->settings.grants.devices,
            (std::vector<DeviceGrant>{{"jtag", DeviceKind::usb},
                                      {"console", DeviceKind::serial}}));
  EXPECT_TRUE(graph->find({"plain"})->settings.grants.devices.empty());
  // A new device grant is a widening the person approves.
  const auto plain = resolve(*doc, [](const std::string&) {
    return std::optional<std::string>{};
  });
  EXPECT_EQ(permissions::widenings(graph.get(), *plain),
            std::vector<std::string>{});
  Define("", "plain",
         R"({"type":"code","grants":{"network":false,"gui":false,"devices":["console"]}})");
  const auto widened = resolve(*load_from_disk(root), [](const std::string&) {
    return std::optional<std::string>{};
  });
  EXPECT_EQ(permissions::widenings(graph.get(), *widened),
            std::vector<std::string>{"device plain console"});
  // The description does not change what a run does; the kind does.
  const auto fingerprint = execution_fingerprint(*load_from_disk(root));
  project(
      R"([{"name":"jtag","description":"Another cable","kind":"usb"},)"
      R"({"name":"console","description":"UART","kind":"serial"}])");
  EXPECT_EQ(execution_fingerprint(*load_from_disk(root)), fingerprint);
  project(
      R"([{"name":"jtag","description":"Board cable","kind":"serial"},)"
      R"({"name":"console","description":"UART","kind":"serial"}])");
  EXPECT_NE(execution_fingerprint(*load_from_disk(root)), fingerprint);
  project(R"([{"name":"jtag","description":"Board cable"}])");
  Invalid([&] { load_from_disk(root); }, "devices.kind");
  project(
      R"([{"name":"jtag","description":"a","kind":"usb"},)"
      R"({"name":"jtag","description":"b","kind":"usb"}])");
  Invalid([&] { load_from_disk(root); }, "duplicate devices name jtag");
  project(R"([{"name":"jtag","description":"Board cable","kind":"usb"}])");
  Invalid([&] { load_from_disk(root); }, "unknown device 'console'");
}

TEST_F(ProjectStructure, ResolvesRecordSettingsAgainstTheCardProject) {
  Put("tsugumi.json",
      test::project_json(
          R"({"recordLogs":false,"recordIO":true,"canvas":{"cards":[{"id":"inherit"},{"id":"override"}],"connections":[]}})"));
  test::write_card(root / "definitions/inherit/_card.json",
                   R"({"type":"code"})");
  Define(
      "", "override",
      R"({"type":"code","recordLogs":"on","recordIO":"off","timeoutSeconds":13,"buildTimeoutSeconds":17})");
  const auto graph = resolve(*load_from_disk(root), [](const std::string&) {
    return std::optional<std::string>{};
  });
  const auto& a = graph->find({"inherit"})->settings;
  EXPECT_FALSE(a.record_logs);
  EXPECT_TRUE(a.record_io);
  EXPECT_FALSE(a.timeout_seconds);
  EXPECT_FALSE(a.build_timeout_seconds);
  EXPECT_EQ(a.max_runs, 1);
  EXPECT_FALSE(a.reuse_worker);
  EXPECT_TRUE(a.sandbox.filesystem);
  EXPECT_TRUE(a.sandbox.pid);
  EXPECT_TRUE(a.sandbox.ipc);
  EXPECT_TRUE(a.sandbox.identity);
  EXPECT_FALSE(a.sandbox.limits.limited());
  EXPECT_FALSE(a.grants.network);
  EXPECT_FALSE(a.grants.gui);
  EXPECT_TRUE(a.grants.host_paths.empty());
  EXPECT_TRUE(a.secrets.empty());
  EXPECT_EQ(a.systems, (std::vector<std::string>{
                           "aarch64-linux", "x86_64-linux", "aarch64-darwin"}));
  const auto& b = graph->find({"override"})->settings;
  EXPECT_TRUE(b.record_logs);
  EXPECT_FALSE(b.record_io);
  EXPECT_EQ(b.timeout_seconds, 13);
  EXPECT_EQ(b.build_timeout_seconds, 17);
}

TEST_F(ProjectStructure, ResolvesBuildOutputPushForEachCodeCard) {
  const auto project = [](std::string_view fields) {
    return test::project_json(
        "{\"canvas\":{\"cards\":[{\"id\":\"inherit\"},{\"id\":\"enable\"},"
        "{\"id\":\"disable\"}],\"connections\":[]}" +
        std::string(fields) + "}");
  };
  Put("tsugumi.json", project(""));
  Define("", "inherit", R"({"type":"code","pushOutputs":"project"})");
  Define("", "enable", R"({"type":"code","pushOutputs":"on"})");
  Define("", "disable", R"({"type":"code","pushOutputs":"off"})");
  const auto graph = [this] {
    return resolve(*load_from_disk(root), [](const std::string&) {
      return std::optional<std::string>{};
    });
  };
  auto resolved = graph();
  EXPECT_TRUE(resolved->find({"inherit"})->settings.push_outputs);
  EXPECT_TRUE(resolved->find({"enable"})->settings.push_outputs);
  EXPECT_FALSE(resolved->find({"disable"})->settings.push_outputs);
  Put("tsugumi.json", project(R"(,"pushOutputs":false)"));
  resolved = graph();
  EXPECT_FALSE(resolved->find({"inherit"})->settings.push_outputs);
  EXPECT_TRUE(resolved->find({"enable"})->settings.push_outputs);
  EXPECT_FALSE(resolved->find({"disable"})->settings.push_outputs);
}

auto References(const Resolution& graph, const CardPath& card)
    -> std::set<std::pair<std::string, std::string>> {
  std::set<std::pair<std::string, std::string>> references;
  for (const auto& ref : graph.find(card)->nix_references)
    references.emplace(ref.name, path_key(ref.target));
  return references;
}

using Refs = std::set<std::pair<std::string, std::string>>;

TEST_F(ProjectStructure, SubgraphExportsGoUnderTheSubgraphCardId) {
  Put("tsugumi.json",
      test::project_json(
          R"({"canvas":{"cards":[{"id":"start"},{"id":"sub"},{"id":"sink"}],"connections":[{"from":{"card":"start","port":"out"},"to":{"card":"sub","port":"in"}},{"from":{"card":"sub","port":"out"},"to":{"card":"sink","port":"in"}},{"from":{"card":"sub","port":"out2"},"to":{"card":"sink","port":"in2"}}]}})"));
  Define("", "start", R"({"type":"trigger"})");
  Define("", "sub", R"({"type":"subgraph"})");
  Define("", "sink",
         R"({"type":"code","inputs":[{"name":"in"},{"name":"in2"}]})");
  Put("externals/sub/tsugumi.json",
      test::project_json(
          R"({"canvas":{"cards":[{"id":"leaf"},{"id":"leaf2"}],"connections":[]},"boundary":{"inputs":[{"name":"in","card":"leaf","port":"in"}],"outputs":[{"name":"out","card":"leaf","port":"out"},{"name":"out2","card":"leaf2","port":"out"}]}})"));
  for (const auto* id : {"leaf", "leaf2"}) {
    Define("externals/sub/", id,
           R"({"type":"code","inputs":[{"name":"in"}]})");
    Put(std::string("externals/sub/definitions/") + id + "/_outputs.fbs",
        "table Value {} table Outputs { out:Value; } root_type Outputs;");
  }
  const auto graph = resolve(
      *load_from_disk(root),
      [&](const std::string& path) { return fs::read_file(root / path); });
  // Inner ids never appear outside, and inner Cards get nothing from outside.
  EXPECT_EQ(References(*graph, {"sink"}),
            (Refs{{"sub", "sub/leaf"}, {"sub", "sub/leaf2"}}));
  EXPECT_TRUE(graph->find({"sub", "leaf"})->nix_references.empty());
}

TEST_F(ProjectStructure, MergeAndCollectPassOnExports) {
  Put("tsugumi.json",
      test::project_json(
          R"({"canvas":{"cards":[{"id":"shared"},{"id":"a"},{"id":"b"},{"id":"m"},{"id":"c"},{"id":"sink"}],"connections":[{"from":{"card":"shared","port":"out"},"to":{"card":"a","port":"in"}},{"from":{"card":"shared","port":"out"},"to":{"card":"b","port":"in"}},{"from":{"card":"a","port":"out"},"to":{"card":"m","port":"a"}},{"from":{"card":"b","port":"out"},"to":{"card":"m","port":"b"}},{"from":{"card":"a","port":"out"},"to":{"card":"c","port":"in"}},{"from":{"card":"m","port":"out"},"to":{"card":"sink","port":"m"}},{"from":{"card":"c","port":"out"},"to":{"card":"sink","port":"c"}}]}})"));
  for (const auto* id : {"shared", "a", "b"}) {
    Define("", id, R"({"type":"code","inputs":[{"name":"in"}]})");
    Put(std::string("definitions/") + id + "/_outputs.fbs",
        "table Value {} table Outputs { out:Value; } root_type Outputs;");
  }
  Define("", "m", R"({"type":"merge","inputs":[{"name":"a"},{"name":"b"}]})");
  Define("", "c", R"({"type":"collect"})");
  Define("", "sink",
         R"({"type":"code","inputs":[{"name":"m"},{"name":"c"}]})");
  const auto graph = resolve(
      *load_from_disk(root),
      [&](const std::string& path) { return fs::read_file(root / path); });
  // Merge passes on only what a and b share; Collect passes on what a shows.
  EXPECT_EQ(References(*graph, {"sink"}),
            (Refs{{"a", "a"}, {"shared", "shared"}}));
}

TEST_F(ProjectStructure, DraftWireEndsHaveNoPort) {
  const auto project = [&](std::string_view draft_end,
                           std::string_view code_end) {
    Put("tsugumi.json",
        test::project_json(
            R"({"canvas":{"cards":[{"id":"idea"},{"id":"work"}],"connections":[{"from":)" +
            std::string(draft_end) + R"(,"to":)" + std::string(code_end) +
            "}]}}"));
  };
  Define("", "idea", R"({"type":"draft"})");
  Define("", "work", R"({"type":"code","inputs":[{"name":"in"}]})");
  const auto load = [&] { load_from_disk(root); };
  project(R"({"card":"idea"})", R"({"card":"work","port":"in"})");
  ASSERT_NO_THROW(load());
  project(R"({"card":"idea","port":"out"})", R"({"card":"work","port":"in"})");
  Invalid(load, "must not name a port");
  project(R"({"card":"idea","port":""})", R"({"card":"work","port":"in"})");
  Invalid(load, "connections port");
  project(R"({"card":"idea"})", R"({"card":"work"})");
  Invalid(load, "needs a port");
}

TEST(RunSystem, NativeWhenListedOtherwiseTheFirstEntry) {
  Settings settings;
  settings.systems = {"aarch64-linux", "x86_64-linux"};
  EXPECT_EQ(run_system(settings, "x86_64-linux"), "x86_64-linux");
  EXPECT_EQ(run_system(settings, "aarch64-linux"), "aarch64-linux");
  EXPECT_EQ(run_system(settings, "aarch64-darwin"), "aarch64-linux");
}

TEST(WorkerSelection, WaitsForTheHighestScoreAndBreaksTiesInOrder) {
  WorkerCandidate workers[] = {
      {"local", true, true, -2.0}, {"failed", true, true, std::nullopt},
      {"zero", true, true, 0.0},   {"first", false, true, 5.5},
      {"second", true, true, 5.5}, {"ineligible", true, false, 10.0}};
  auto waiting = select_worker(workers, true);
  EXPECT_TRUE(waiting.matches);
  EXPECT_FALSE(waiting.index);
  workers[3].free = true;
  EXPECT_EQ(select_worker(workers, true).index, 3);
  workers[4].score = 8;
  EXPECT_EQ(select_worker(workers, true).index, 4);
  EXPECT_FALSE(select_worker(std::span(workers).first(3), true).matches);
}

TEST(WorkerSelection, KeepsFreeWorkerOrderAndResidentAffinityWithoutAProbe) {
  WorkerCandidate workers[] = {{"local", true, true, {}},
                               {"first", true, true, {}},
                               {"second", true, true, {}}};
  EXPECT_EQ(select_worker(workers, false).index, 0);
  workers[0].free = false;
  EXPECT_EQ(select_worker(workers, false).index, 1);
  EXPECT_EQ(select_worker(workers, false, "second").index, 2);
  EXPECT_FALSE(select_worker(workers, false, "local").index);
}

}  // namespace
}  // namespace tsugumi
