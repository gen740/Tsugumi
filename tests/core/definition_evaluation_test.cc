#include <gtest/gtest.h>
#include <signal.h>

#include <algorithm>
#include <cstdlib>
#include <fstream>
#include <future>
#include <thread>

#include "nix_eval.hh"
#include "tsugumi/document/document.hh"
#include "tsugumi/document/graph.hh"
#include "tsugumi/util/crypto.hh"
#include "tsugumi/util/fs.hh"
#include "tsugumi/util/json_object.hh"

namespace tsugumi {
namespace {

TEST(SandboxedDaemonBuild, RequiresClientTrustOrGuestSandbox) {
  EXPECT_TRUE(sandboxed_daemon_build_allowed(false, "1"));
  EXPECT_FALSE(sandboxed_daemon_build_allowed(false, ""));
  EXPECT_FALSE(sandboxed_daemon_build_allowed(false, "0"));
  EXPECT_TRUE(sandboxed_daemon_build_allowed(true, ""));
}

TEST(DefinitionEvaluationKey, SeparatesDefinitionContentAndTargetSystem) {
  NixCall original;
  original.definition_key = "resolved-lock-wiring-params-and-sources";
  original.system = "aarch64-darwin";
  const auto key = original.evaluation_key();
  auto changed = original;
  changed.system = "aarch64-linux";
  EXPECT_NE(key, changed.evaluation_key());
  changed = original;
  changed.definition_key = "edited";
  EXPECT_NE(key, changed.evaluation_key());

  auto operational = original;
  operational.root_prefix = "different-card";
  operational.root_dir = "/different-project";
  operational.deadline = std::chrono::steady_clock::now();
  EXPECT_EQ(key, operational.evaluation_key());
}

TEST(NixEvaluatorEnvironment, StartsWithA64MiBGcHeapAndNoNixPath) {
  std::string path = "PATH=/bin", nix_path = "NIX_PATH=nixpkgs=/elsewhere";
  char* inherited[] = {path.data(), nix_path.data(), nullptr};
  EXPECT_EQ(nix_evaluator_environment(inherited),
            (std::vector<std::string>{"PATH=/bin",
                                      "GC_INITIAL_HEAP_SIZE=67108864"}));
  // An explicit setting in the core's environment is kept.
  std::string heap = "GC_INITIAL_HEAP_SIZE=1048576";
  char* tuned[] = {heap.data(), nullptr};
  EXPECT_EQ(nix_evaluator_environment(tuned),
            std::vector<std::string>{heap});
}

class DefinitionEvaluation : public ::testing::Test {
 protected:
  static auto SetUpTestSuite() -> void { NixEvaluator::init_process(); }
  auto SetUp() -> void override {
    root = std::filesystem::canonical(std::filesystem::temp_directory_path()) /
           ("evaluation-" + crypto::uuid4());
    std::filesystem::create_directories(root / "source");
    fs::write_atomic(root / "source" / "value", "first");
    const char* lock = std::getenv("TSUGUMI_TEST_NIX_LOCK");
    ASSERT_NE(lock, nullptr) << "run using nix develop or tsugumi-test-env";
    for (const auto& value : json::Array(json::Object(lock).at("entries"))) {
      const auto row = json::Object(value);
      const NixSource source{json::Text(row, "url"), json::Text(row, "rev"),
                             json::Text(row, "narHash"), ""};
      const auto name = json::Text(row, "name");
      pins.emplace(name, source);
      if (name == "nixpkgs") call.core_nixpkgs = source;
    }
    call.system = native_system();
    call.card = "work";
    call.definition_dir = root / "source";
    call.definitions = {{call.definition_dir.string(), call.card, {"value"},
                         {}, {}}};
    call.args =
        "{ root = /. + " + json::Quote(call.definition_dir.string()) + "; }";
    call.root_dir = root / "roots";
    call.deadline =
        std::chrono::steady_clock::now() + std::chrono::seconds(120);
  }
  auto TearDown() -> void override { std::filesystem::remove_all(root); }
  auto put_source(const std::string& name, std::string_view bytes) -> void {
    fs::write_atomic(call.definition_dir / name, bytes);
    auto& files = call.definitions.front().files;
    if (!std::ranges::contains(files, name)) files.push_back(name);
  }
  auto evaluator(const std::string& body, NixEvaluatorOptions options = {})
      -> std::unique_ptr<NixEvaluator> {
    return std::make_unique<NixEvaluator>(
        "args: { executionList = false; implementationCount "
        "= 1; "
        "implementationLabels = builtins.toJSON [ \"\" ]; "
        "plan = (" +
        body + "); }",
        std::move(options));
  }
  std::filesystem::path root;
  NixCall call;
  LockedNixPath pins;
};

TEST_F(DefinitionEvaluation, CancellationRemovesAnEvaluationBehindABusyOne) {
  auto eval = evaluator("builtins.readFile (args.root + \"/value\")");
  std::promise<void> entered, enqueued, release;
  auto gate = release.get_future();
  auto busy_call = call;
  busy_call.on_phase = [&](bool) {
    entered.set_value();
    gate.wait();
  };
  auto busy =
      std::async(std::launch::async, [&] { eval->evaluate(busy_call); });
  if (entered.get_future().wait_for(std::chrono::seconds(5)) !=
      std::future_status::ready) {
    release.set_value();
    busy.get();
    FAIL() << "first evaluation did not enter";
  }

  std::stop_source stop;
  auto queued = call;
  queued.cancel = stop.get_token();
  queued.on_phase = [&](bool) { enqueued.set_value(); };
  auto waiting = std::async(std::launch::async, [&] {
    EXPECT_THROW(eval->evaluate(queued), NixInterrupted);
  });
  const auto admission =
      enqueued.get_future().wait_for(std::chrono::seconds(5));
  stop.request_stop();
  // Bound the deadlock assertion so a regression can still release the gate.
  const auto outcome = waiting.wait_for(std::chrono::seconds(5));
  release.set_value();
  waiting.get();
  busy.get();
  EXPECT_EQ(admission, std::future_status::ready);
  EXPECT_EQ(outcome, std::future_status::ready);
}

TEST_F(DefinitionEvaluation,
       UnchangedReadsHitAndSourceContentsInvalidateCachedImports) {
  put_source("default.nix", "builtins.readFile ./value");
  auto eval = evaluator("import (args.root + \"/default.nix\")");
  auto first = eval->realise_native(call, eval->evaluate(call));
  ASSERT_NE(first.evaluation_epoch, 0u);
  EXPECT_TRUE(eval->reuse(call, first));
  fs::write_atomic(root / "source" / "value", "second");
  EXPECT_FALSE(eval->reuse(call, first));
  auto second = eval->evaluate(call);
  EXPECT_NE(first.derivation.path, second.derivation.path);
}

TEST_F(DefinitionEvaluation, OnlyForcedDefinitionsParticipateInWarmReuse) {
  // One possible input is chosen by Nix at evaluation time. Another Card
  // supplies that input through an imported file.
  for (const auto* name : {"unused", "middle", "source_card"}) {
    const auto directory = root / name;
    std::filesystem::create_directory(directory);
    fs::write_atomic(directory / "default.nix",
                     std::string_view(name) == "middle"
                         ? "import ../source_card"
                         : R"("first")");
    call.definitions.push_back(
        {directory.string(), name, {"default.nix"}, {}, name});
  }
  call.definitions.front().digest = "self";
  auto eval = evaluator(R"(
    let
      input = name:
        let dir = args.root + "/../${name}";
        in if builtins.pathExists (dir + "/default.nix") then import dir else {};
      inputs = { unused = input "unused"; middle = input "middle"; };
    in builtins.getAttr (builtins.readFile (args.root + "/select")) inputs
  )");
  put_source("select", "middle");
  const auto first = eval->evaluate(call);
  EXPECT_EQ(first.used_definitions, (std::vector<uint32_t>{0, 2, 3}));
  const auto key = call.evaluation_key(&first.used_definitions);
  const auto prepared = call.evaluation_key();
  call.definitions[1].digest = "unused changed";
  fs::write_atomic(root / "unused/default.nix", R"("changed")");
  EXPECT_EQ(key, call.evaluation_key(&first.used_definitions));
  EXPECT_NE(prepared, call.evaluation_key());
  EXPECT_TRUE(eval->reuse(call, first, true));
  call.definitions[3].digest = "changed transitive input";
  EXPECT_NE(key, call.evaluation_key(&first.used_definitions));
  EXPECT_FALSE(eval->reuse(call, first, true));
  put_source("select", "unused");
  const auto second = eval->evaluate(call);
  EXPECT_EQ(second.used_definitions, (std::vector<uint32_t>{0, 1}));
  EXPECT_NE(first.derivation.path, second.derivation.path);
  EXPECT_TRUE(eval->reuse(call, second, true));
  fs::write_atomic(root / "unused/default.nix", R"("again")");
  EXPECT_FALSE(eval->reuse(call, second, true));
}

TEST_F(DefinitionEvaluation, DirectoryMembershipAndNegativeLookupsAreInputs) {
  auto eval = evaluator(
      "if builtins.pathExists (args.root + \"/optional\") "
      "then builtins.readFile (args.root + \"/optional\") "
      "else builtins.toJSON (builtins.readDir args.root)");
  auto first = eval->realise_native(call, eval->evaluate(call));
  ASSERT_NE(first.evaluation_epoch, 0u);
  EXPECT_TRUE(eval->reuse(call, first));
  fs::write_atomic(call.definition_dir / "optional", "added");
  EXPECT_TRUE(eval->reuse(call, first));  // still outside the manifest
  put_source("optional", "added");
  EXPECT_FALSE(eval->reuse(call, first));
  auto added = eval->realise_native(call, eval->evaluate(call));
  EXPECT_NE(first.derivation.path, added.derivation.path);
  std::filesystem::remove(root / "source" / "optional");
  std::erase(call.definitions.front().files, "optional");
  EXPECT_FALSE(eval->reuse(call, added));
  EXPECT_EQ(first.derivation.path, eval->evaluate(call).derivation.path);
}

TEST_F(DefinitionEvaluation, CopiedSourceTreeInvalidatesSourceToStoreCache) {
  put_source("nested/page.txt", "first");
  // Interpolation copies the tree into the store, as a builder's derivation
  // inputs do. builtins.toString alone would only pass a local path string.
  auto eval = evaluator(R"("${args.root}")");
  auto first = eval->realise_native(call, eval->evaluate(call));
  ASSERT_NE(first.evaluation_epoch, 0u);
  EXPECT_TRUE(eval->reuse(call, first));
  fs::write_atomic(root / "source" / "nested" / "page.txt", "second");
  EXPECT_FALSE(eval->reuse(call, first));
  auto second = eval->evaluate(call);
  EXPECT_NE(first.derivation.path, second.derivation.path);
}

TEST_F(DefinitionEvaluation,
       TargetSystemChangesTheDerivationWithoutBuildingOutputs) {
  auto eval = evaluator("builtins.currentSystem");
  call.system = "aarch64-linux";
  const auto arm = eval->evaluate(call);
  call.system = "x86_64-linux";
  const auto intel = eval->evaluate(call);
  EXPECT_EQ(arm.derivation.system, "aarch64-linux");
  EXPECT_EQ(intel.derivation.system, "x86_64-linux");
  EXPECT_NE(arm.derivation.path, intel.derivation.path);
  EXPECT_FALSE(std::filesystem::exists(arm.derivation.output));
  EXPECT_FALSE(std::filesystem::exists(intel.derivation.output));
  call.system = "aarch64-linux";
  EXPECT_EQ(arm.derivation.path, eval->evaluate(call).derivation.path);
}

TEST_F(DefinitionEvaluation, ReusableEvaluationObservesNewlyRealisedOutput) {
  put_source("value", crypto::uuid4());
  auto eval = evaluator(R"(builtins.readFile (args.root + "/value"))");
  const auto result = eval->evaluate(call);
  EXPECT_FALSE(eval->realised_closure(call, result));
  ASSERT_TRUE(eval->reuse(call, result, true));
  EXPECT_FALSE(eval->realised_closure(call, result));
  const auto built = eval->realise_native(call, result);
  EXPECT_EQ(eval->realised_closure(call, result), built.closure);
}

TEST_F(DefinitionEvaluation, MissingDerivationIsAMiss) {
  auto eval = evaluator(R"(builtins.readFile (args.root + "/value"))");
  auto result = eval->realise_native(call, eval->evaluate(call));
  ASSERT_NE(result.evaluation_epoch, 0u);
  result.derivation.path =
      "/nix/store/00000000000000000000000000000000-unavailable.drv";
  EXPECT_FALSE(eval->reuse(call, result));
}

TEST_F(DefinitionEvaluation, MissingOutputIsAMiss) {
  auto eval = evaluator("builtins.readFile (args.root + \"/value\")");
  auto result = eval->evaluate(call);
  // No build of this unique output: evaluation alone cannot claim availability.
  result.derivation.output =
      "/nix/store/00000000000000000000000000000000-unavailable";
  EXPECT_FALSE(eval->reuse(call, result));
}

TEST_F(DefinitionEvaluation, EnvironmentAndClockStayHiddenAcrossImportRefresh) {
  auto eval = evaluator(R"(
    assert !(builtins ? currentTime);
    (builtins.currentTime or "fallback:") + builtins.getEnv "PATH"
      + builtins.readFile (args.root + "/value")
  )");
  auto first = eval->realise_native(call, eval->evaluate(call));
  EXPECT_EQ(fs::read_file(first.derivation.output), "fallback:first");
  fs::write_atomic(root / "source" / "value", "second");
  EXPECT_FALSE(eval->reuse(call, first));
  auto second = eval->realise_native(call, eval->evaluate(call));
  EXPECT_EQ(fs::read_file(second.derivation.output), "fallback:second");
}

TEST_F(DefinitionEvaluation, SearchPathIsCatchableAndHostPathIsEmpty) {
  put_source("default.nix", R"(
    if builtins.nixPath == [] && !(builtins.tryEval <missing>).success
    then builtins.baseNameOf <local/flake.nix>
    else throw "external search path was visible"
  )");
  call.locked_nix_path.emplace("local", pins.at("nixpkgs"));
  auto eval = evaluator("import (args.root + \"/default.nix\")");
  auto result = eval->realise_native(call, eval->evaluate(call));
  EXPECT_EQ(fs::read_file(result.derivation.output), "flake.nix");
  fs::write_atomic(root / "source" / "default.nix", "toString <misspelled>");
  try {
    eval->evaluate(call);
    FAIL() << "undeclared name was accepted";
  } catch (const std::runtime_error& error) {
    EXPECT_TRUE(
        std::string(error.what())
            .contains(
                "undeclared nixPath name 'misspelled' (declared: local)"));
  }
}

TEST_F(DefinitionEvaluation, FetchPrimopsAndImportFromDerivationAreDenied) {
  auto fetch = evaluator(R"(
    if (builtins.tryEval (builtins.fetchTree (throw "fetch argument forced"))).success
    then throw "fetchTree ran"
    else builtins.fetchTarball { url = "https://example.invalid/source"; sha256 = "wrong"; }
  )");
  try {
    fetch->evaluate(call);
    FAIL() << "fetchTarball was accepted";
  } catch (const std::runtime_error& error) {
    EXPECT_TRUE(
        std::string(error.what())
            .contains("fetchTarball is forbidden during Card evaluation"));
  }
  auto ifd = evaluator(R"(
    builtins.readFile (builtins.derivation {
      name = "tsugumi-ifd-test";
      system = builtins.currentSystem;
      builder = "/builder-must-not-run";
    })
  )");
  try {
    ifd->evaluate(call);
    FAIL() << "import from derivation was accepted";
  } catch (const std::runtime_error& error) {
    EXPECT_TRUE(
        std::string(error.what()).contains("allow-import-from-derivation"));
  }
}

TEST_F(DefinitionEvaluation, ExpressionUsesTheCardDirectoryAndProject) {
  put_source("default.nix", "{ params, inputs }: { api = params.value; }");
  put_source("relative", "from the Card");
  call.locked_nix_path.emplace("dep", pins.at("nixpkgs"));
  NixEvaluator eval("args: { params.value = 42; inputs = {}; }");
  const auto result = eval.expression(
      call,
      R"({ inherit inputs; x = (import ./. { inherit params inputs; }).api;
                 local = builtins.readFile ./relative;
                 lock = builtins.baseNameOf <dep/flake.nix>;
                 store = import (builtins.toFile "scope-test.nix"
                   "(builtins.tryEval <dep>).success"); })",
      false);
  EXPECT_EQ(
      result.json,
      R"({"inputs":{},"local":"from the Card","lock":"flake.nix","store":false,"x":42})");
  EXPECT_THROW(eval.expression(call,
                               "builtins.concatStringsSep \"\" "
                               "(builtins.genList (_: \"abcdefgh\") 1100000)",
                               false),
               std::runtime_error);
}

TEST_F(DefinitionEvaluation, ExpressionBuildReturnsFilesAndFailureLog) {
  call.locked_nix_path.emplace("dep", pins.at("nixpkgs"));
  NixEvaluator eval("args: { params = {}; inputs = {}; }");
  put_source("default.nix", R"(
    { params, inputs }:
    let pkgs = import <dep> {};
    in {
      run = throw "a tool must not force the Card's run";
      api = pkgs.runCommand "expression-api-test" {} ''
        mkdir -p "$out/share/tsugumi/api"
        printf '\000\377' > "$out/share/tsugumi/api/result"
        ln -s /etc/hosts "$out/skip"
      '';
    }
  )");
  const auto result = eval.expression(
      call, "(import ./. { inherit params inputs; }).api", true);
  ASSERT_FALSE(result.build_error) << result.log_tail;
  ASSERT_EQ(result.files.size(), 1u);
  EXPECT_EQ(result.files[0].path, "share/tsugumi/api/result");
  EXPECT_EQ(result.files[0].bytes, std::string("\x00\xff", 2));
  EXPECT_THROW(eval.expression(call, R"(
    { type = "derivation"; name = "fake";
      drvPath = "/nix/store/00000000000000000000000000000000-fake.drv"; }
  )",
                               true),
               std::runtime_error);
  auto failed = eval.expression(call, R"(
    let pkgs = import <dep> {};
    in pkgs.runCommand "expression-failure" {} ''
      echo expected-build-failure >&2
      exit 1
    ''
  )",
                                true);
  EXPECT_TRUE(failed.build_error);
  EXPECT_TRUE(failed.log_tail.contains("expected-build-failure"));
}

TEST_F(DefinitionEvaluation, ExpressionBuildBoundsDirectoryEntriesAndBytes) {
  call.locked_nix_path.emplace("dep", pins.at("nixpkgs"));
  NixEvaluator eval("args: { params = {}; inputs = {}; }");
  const auto entries = eval.expression(call, R"(
    let pkgs = import <dep> {};
    in pkgs.runCommand "expression-many-files" {} ''
      mkdir "$out"
      for ((i=0;i<2001;i++)); do touch "$out/$i"; done
    ''
  )",
                                       true);
  ASSERT_FALSE(entries.build_error) << entries.log_tail;
  EXPECT_TRUE(entries.truncated);
  EXPECT_EQ(entries.files.size(), 2000u);
  const auto bytes = eval.expression(call, R"(
    let pkgs = import <dep> {};
    in pkgs.runCommand "expression-large-file" {} ''
      mkdir "$out"
      truncate -s 8388608 "$out/result"
    ''
  )",
                                     true);
  ASSERT_FALSE(bytes.build_error) << bytes.log_tail;
  EXPECT_TRUE(bytes.truncated);
  EXPECT_TRUE(bytes.files.empty());
}

constexpr auto kExpressionEntry = "args: { params = {}; inputs = {}; }";
constexpr auto kReadValue = "builtins.readFile ./value";

TEST_F(DefinitionEvaluation, ExpressionsAndImportsCannotReadTheClock) {
  put_source("clock.nix", "builtins.currentTime");
  NixEvaluator eval(kExpressionEntry);
  for (const auto* expr : {"builtins.currentTime", "__currentTime",
                           R"(builtins.getAttr ("current" + "Time") builtins)",
                           "import ./clock.nix"}) {
    SCOPED_TRACE(expr);
    EXPECT_THROW(eval.expression(call, expr, false), std::runtime_error);
  }
  EXPECT_EQ(eval.expression(call, "builtins.currentTime or 42", false).json,
            "42");
  EXPECT_EQ(eval.expression(call, "builtins.currentSystem", false).json,
            json::Quote(call.system));
}

auto idle_after(std::chrono::steady_clock::duration grace)
    -> NixEvaluatorOptions {
  NixEvaluatorOptions options;
  options.idle_stop = grace;
  return options;
}

auto stops(NixEvaluator& eval) -> bool {
  const auto end = std::chrono::steady_clock::now() + std::chrono::seconds(30);
  while (eval.process_id() >= 0) {
    if (std::chrono::steady_clock::now() > end) return false;
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
  }
  return true;
}

TEST_F(DefinitionEvaluation, IdleEvaluatorStopsAndTheNextRequestStartsIt) {
  NixEvaluator eval(kExpressionEntry,
                    idle_after(std::chrono::milliseconds(200)));
  EXPECT_EQ(eval.expression(call, kReadValue, false).json, "\"first\"");
  const auto first = eval.process_id();
  ASSERT_GT(first, 0);
  ASSERT_TRUE(stops(eval));
  EXPECT_NE(::kill(first, 0), 0);  // ended and reaped
  EXPECT_EQ(eval.expression(call, kReadValue, false).json, "\"first\"");
}

TEST_F(DefinitionEvaluation, RequestDuringAnIdleStopWaitsForTheRestart) {
  std::promise<void> stopping, arriving;
  std::future<std::optional<std::string>> racing;
  std::atomic<NixEvaluator*> self = nullptr;
  bool first_stop = true;  // read on the idle thread only
  auto options = idle_after(std::chrono::milliseconds(200));
  options.stopping = [&] {
    if (!std::exchange(first_stop, false)) return;
    racing = std::async(std::launch::async, [&] {
      arriving.set_value();
      return self.load()->expression(call, kReadValue, false).json;
    });
    arriving.get_future().wait();
    // The request now waits for the queue this stop holds.
    std::this_thread::sleep_for(std::chrono::milliseconds(200));
    stopping.set_value();
  };
  NixEvaluator eval(kExpressionEntry, std::move(options));
  self = &eval;
  ASSERT_EQ(eval.expression(call, kReadValue, false).json, "\"first\"");
  const auto first = eval.process_id();
  ASSERT_EQ(stopping.get_future().wait_for(std::chrono::seconds(30)),
            std::future_status::ready);
  ASSERT_EQ(racing.wait_for(std::chrono::seconds(60)),
            std::future_status::ready);
  EXPECT_EQ(racing.get(), "\"first\"");
  EXPECT_NE(eval.process_id(), first);
}

TEST_F(DefinitionEvaluation, RestartedEvaluatorSeesADefinitionChange) {
  auto eval = evaluator("builtins.readFile (args.root + \"/value\")",
                        idle_after(std::chrono::milliseconds(200)));
  const auto first = eval->evaluate(call);
  ASSERT_NE(first.evaluation_epoch, 0u);
  ASSERT_TRUE(stops(*eval));
  // The new process has none of the old one's states: evaluate again.
  EXPECT_FALSE(eval->reuse(call, first));
  const auto again = eval->evaluate(call);
  EXPECT_EQ(again.derivation.path, first.derivation.path);
  EXPECT_GT(again.evaluation_epoch, first.evaluation_epoch);
  ASSERT_TRUE(stops(*eval));
  fs::write_atomic(root / "source" / "value", "second");
  const auto changed = eval->evaluate(call);
  EXPECT_NE(changed.derivation.path, first.derivation.path);
  EXPECT_EQ(
      fs::read_file(eval->realise_native(call, changed).derivation.output),
      "second");
}

TEST_F(DefinitionEvaluation, EvaluatorIsNotStoppedDuringWork) {
  NixEvaluator eval(kExpressionEntry, idle_after(std::chrono::seconds(1)));
  ASSERT_EQ(eval.expression(call, kReadValue, false).json, "\"first\"");
  const auto pid = eval.process_id();
  ASSERT_GT(pid, 0);
  {
    // A run or a build between requests.
    const auto busy = eval.busy();
    std::this_thread::sleep_for(std::chrono::seconds(3));
    EXPECT_EQ(eval.process_id(), pid);
  }
  // A request that has taken its place in the queue.
  auto slow = call;
  slow.on_phase = [](bool) {
    std::this_thread::sleep_for(std::chrono::seconds(3));
  };
  EXPECT_EQ(eval.expression(slow, kReadValue, false).json, "\"first\"");
  EXPECT_EQ(eval.process_id(), pid);
  EXPECT_TRUE(stops(eval));
}

}  // namespace
}  // namespace tsugumi

auto main(int argc, char** argv) -> int {
  tsugumi::NixEvaluator::run_subprocess_if_requested(argc, argv);
  if (auto result = tsugumi::NixEvaluator::build_client(argc, argv))
    return *result;
  testing::InitGoogleTest(&argc, argv);
  return RUN_ALL_TESTS();
}
