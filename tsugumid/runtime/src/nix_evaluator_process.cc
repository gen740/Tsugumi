// The evaluator process: a child of the core that keeps restricted libnix
// evaluation states warm across calls and answers the core's requests.
#include <pthread.h>
#include <signal.h>
#include <unistd.h>

#include <algorithm>
#include <cerrno>
#include <list>
#include <map>
#include <nix/expr/eval-gc.hh>
#include <nix/expr/eval-settings.hh>
#include <nix/expr/eval.hh>
#include <nix/expr/get-drvs.hh>
#include <nix/expr/value-to-json.hh>
#include <nix/fetchers/filtering-source-accessor.hh>
#include <nix/store/derivations.hh>
#include <nix/store/globals.hh>
#include <nix/util/file-descriptor.hh>
#include <nix/util/finally.hh>
#include <nlohmann/json.hpp>
#include <print>
#include <ranges>
#include <set>
#include <tuple>

#include "nix_call_scope.hh"
#include "nix_eval.hh"
#include "nix_evaluation_reads.hh"
#include "nix_evaluator_wire.hh"
#include "nix_source_fetcher.hh"
#include "tsugumi/util/process.hh"

namespace tsugumi {

namespace {

namespace E = Tsugumi::NixEvaluator;

using nix_eval::EvaluationReads;
using nix_eval::g_logger;
using nix_eval::kCoreLifetime;
using nix_eval::kEvaluatorSocket;
using nix_eval::kExpressionBytes;
using nix_eval::message;
using nix_eval::receive;
using nix_eval::send;
using nix_eval::SourceFetcher;
using nix_eval::unpack_scope;
using nix_eval::unpack_source;

// Use Nix's scalar conversion rules while streaming container members into
// the byte budget. The regular Nix JSON conversion builds the entire result
// in memory first, including repeated or recursive lists/attrsets.
auto bounded_json(nix::EvalState& st, nix::Value& value, std::string& out,
                  nix::PosIdx pos = nix::noPos) -> void {
  auto depth = st.addCallDepth(pos);
  nix::checkInterrupt();
  st.forceValue(value, pos);
  const auto append = [&](std::string_view part) {
    if (part.size() > kExpressionBytes - out.size())
      throw std::runtime_error("Nix expression JSON exceeds 8 MiB");
    out += part;
  };
  const auto quoted = [&](std::string_view part) {
    if (part.size() > kExpressionBytes - out.size())
      throw std::runtime_error("Nix expression JSON exceeds 8 MiB");
    append(nlohmann::json(part).dump());
  };
  nix::NixStringContext context;
  if (value.type() == nix::nAttrs) {
    if (auto str = st.tryAttrsToString(pos, value, context, false, false)) {
      quoted(*str);
      return;
    }
    if (auto* path = value.attrs()->get(st.s.outPath)) {
      bounded_json(st, *path->value, out, path->pos);
      return;
    }
    append("{");
    bool first = true;
    for (auto* attr : value.attrs()->lexicographicOrder(st.symbols)) {
      if (!std::exchange(first, false)) append(",");
      quoted(st.symbols[attr->name]);
      append(":");
      bounded_json(st, *attr->value, out, attr->pos);
    }
    append("}");
  } else if (value.type() == nix::nList) {
    append("[");
    bool first = true;
    for (auto* item : value.listView()) {
      if (!std::exchange(first, false)) append(",");
      bounded_json(st, *item, out, pos);
    }
    append("]");
  } else if (value.type() == nix::nString) {
    quoted(value.string_view());
  } else {
    append(nix::printValueAsJSON(st, true, value, pos, context, false).dump());
  }
}

// libnix passes the primop's own position to PrimOp::impl. The evaluation
// hook supplies the actual call site, including the parser's <name> calls.
class CallPositions final : public nix::EvalProfiler {
 public:
  auto preFunctionCallHook(nix::EvalState&, const nix::Value&,
                           std::span<nix::Value*>, nix::PosIdx pos)
      -> void override {
    stack_.push_back(pos);
  }

  auto postFunctionCallHook(nix::EvalState&, const nix::Value&,
                            std::span<nix::Value*>, nix::PosIdx)
      -> void override {
    stack_.pop_back();
  }

  auto current() const -> nix::PosIdx {
    return stack_.empty() ? nix::noPos : stack_.back();
  }

 private:
  auto getNeededHooksImpl() const -> Hooks override {
    Hooks hooks;
    return hooks.set(preFunctionCall).set(postFunctionCall);
  }

  std::vector<nix::PosIdx> stack_;
};

// The pinned libnix has call hooks but no registration method on EvalState.
// An explicit template instantiation may name a private member. Keep access
// in this one translation unit and let a libnix API change fail at compile
// time.
struct ProfilerMember {
  using Pointer = nix::MultiEvalProfiler nix::EvalState::*;
  friend auto profiler_member(ProfilerMember) -> Pointer;
};

template <ProfilerMember::Pointer Member>
struct RegisterProfilerMember {
  friend auto profiler_member(ProfilerMember) -> ProfilerMember::Pointer {
    return Member;
  }
};

template struct RegisterProfilerMember<&nix::EvalState::profiler>;

// Keep the target system and access to confirmed Card sources. Nix exposes
// the clock both as a builtins attribute and as the global __currentTime.
auto hide_wall_clock(nix::EvalState& state) -> void {
  // Both names share this value. Reject the global when forced, then omit
  // the attribute so presence tests and fallback expressions work normally.
  auto* unavailable = state.parseExprFromString(
      R"(throw "Card evaluation has no clock. Pass a timestamp in params.nix.")",
      state.rootPath(nix::CanonPath("/")));
  state.getBuiltin("currentTime").mkThunk(&state.baseEnv, unavailable);
  auto& builtins = state.getBuiltins();
  auto visible = state.buildBindings(builtins.attrs()->size());
  const auto clock = state.symbols.create("currentTime");
  for (const auto& attr : *builtins.attrs())
    if (attr.name != clock) visible.insert(attr);
  builtins.mkAttrs(visible);
}

struct EvaluationState {
  using SearchPath = std::map<std::string, std::string>;
  std::string entry_text;
  std::string system;
  std::vector<NixDefinitionScope> definitions;
  SearchPath search_path;
  LockedNixPath pins;
  // Settings outlive each state's own values, positions and caches.
  bool read_only = false;
  std::unique_ptr<nix::EvalSettings> eval_settings;
  nix::fetchers::Settings& fetch_settings;
  nix::ref<nix::Store> store;
  uint64_t& next_epoch;
  uint64_t epoch = 0;
  std::optional<nix::PrimOp> path_exists;
  std::map<std::string, std::pair<nix::RootValue, bool>> existence_checks;
  std::vector<std::unique_ptr<nix::PrimOp>> wrapped_ops;
  std::shared_ptr<nix::EvalState> state;
  std::shared_ptr<EvaluationReads> reads;
  std::string expression_text;
  const NixDefinitionScope* expression_scope = nullptr;
  bool capture_derivations = false;
  std::set<std::string> instantiated_derivations;

  EvaluationState(nix::fetchers::Settings& fetch, nix::ref<nix::Store> store,
                  uint64_t& epoch)
      : fetch_settings(fetch), store(std::move(store)), next_epoch(epoch) {}

  auto origin(nix::EvalState& st, nix::PosIdx pos) const
      -> const NixDefinitionScope* {
    const auto location = st.positions.originOf(pos);
    if (auto file = std::get_if<nix::SourcePath>(&location)) {
      if (file->accessor != st.rootFS) return nullptr;
      for (const auto& definition : definitions) {
        if (file->path.isWithin(nix::CanonPath(definition.directory)))
          return &definition;
      }
    } else if (auto str = std::get_if<nix::Pos::String>(&location);
               str && expression_scope && *str->source == expression_text) {
      return expression_scope;
    }
    return nullptr;
  }

  auto find_file(nix::EvalState& st, nix::PosIdx pos, nix::Value** args,
                 nix::Value& out) -> void {
    st.forceList(*args[0], pos, "while evaluating the Nix search path");
    if (args[0]->listSize() != 0)
      st.error<nix::ThrownError>("Card search paths come from tsugumi.lock")
          .atPos(pos)
          .debugThrow();
    const auto lookup =
        st.forceStringNoCtx(*args[1], pos, "while resolving a Nix search path");
    const auto slash = lookup.find('/');
    const std::string name(lookup.substr(0, slash));
    const auto* owner = origin(st, pos);
    // The bundled trial wrapper imports the Card's locked nixpkgs too.
    const auto source = st.positions.originOf(pos);
    const auto* str = std::get_if<nix::Pos::String>(&source);
    const bool entry = str && *str->source == entry_text;
    const SearchPath empty;
    const auto& entries = owner || entry ? search_path : empty;
    const auto found = entries.find(name);
    if (found == entries.end()) {
      // Nix's embedded fetchurl derivation is a language resource, outside
      // NIX_PATH. Locked libraries use it to describe bootstrap downloads.
      // It creates a derivation and cannot download during evaluation.
      const auto location = st.positions.originOf(pos);
      const auto* file = std::get_if<nix::SourcePath>(&location);
      if (!owner && lookup == "nix/fetchurl.nix" && file &&
          file->path.abs().starts_with(std::string(st.store->storeDir) + "/")) {
        out.mkPath(st.findFile(nix::LookupPath{}, lookup, pos), st.mem);
        return;
      }
      const auto declared = entries | std::views::keys |
                            std::views::join_with(std::string_view(", ")) |
                            std::ranges::to<std::string>();
      st.error<nix::ThrownError>("undeclared nixPath name '%s' (declared: %s)",
                                 name, declared.empty() ? "(none)" : declared)
          .atPos(pos)
          .debugThrow();
    }
    auto path = st.rootPath(nix::CanonPath(found->second));
    if (slash != lookup.npos)
      path = path / nix::CanonPath(lookup.substr(slash));
    path = path.resolveSymlinks();
    if (!path.pathExists())
      st.error<nix::ThrownError>("nixPath '%s' does not contain '%s'", name,
                                 lookup)
          .atPos(pos)
          .debugThrow();
    out.mkPath(path, st.mem);
  }

  auto install(nix::Value& value, nix::PrimOp operation) -> void {
    wrapped_ops.push_back(std::make_unique<nix::PrimOp>(std::move(operation)));
    value.mkPrimOp(wrapped_ops.back().get());
  }

  auto open() -> void {
    epoch = ++next_epoch;
    eval_settings = std::make_unique<nix::EvalSettings>(read_only);
    nix::loadConfFile(*eval_settings);
    eval_settings->restrictEval = true;
    eval_settings->pureEval = false;
    eval_settings->enableImportFromDerivation = false;
    eval_settings->allowedUris = nix::Strings{};
    eval_settings->nixPath = nix::Strings{};
    eval_settings->currentSystem = system;
    state = std::make_shared<nix::EvalState>(nix::LookupPath{}, store,
                                             fetch_settings, *eval_settings);
    auto access =
        state->rootFS.dynamic_pointer_cast<nix::FilteringSourceAccessor>();
    if (!access)
      throw std::runtime_error(
          "restricted evaluator has no filesystem access control");
    reads = std::make_shared<EvaluationReads>(access->next, definitions);
    access->next = nix::ref<nix::SourceAccessor>(reads);
    reads->allowed_path = [ptr = access.get()](const nix::CanonPath& path) {
      return ptr->isAllowed(path);
    };
    hide_wall_clock(*state);

    // Fetch primops bypass the filesystem allow-list. Refuse them before
    // forcing any of their arguments, even for a hash already in the store.
    for (const char* name :
         {"fetchTarball", "fetchurl", "fetchGit", "fetchTree", "fetchMercurial",
          "fetchClosure", "getFlake", "storePath", "exec", "importNative"}) {
      auto* attr =
          state->getBuiltins().attrs()->get(state->symbols.create(name));
      if (!attr || attr->value->type() != nix::nFunction ||
          !attr->value->isPrimOp())
        continue;
      auto wrapped = *attr->value->primOp();
      wrapped.impl = [name](nix::EvalState& st, nix::PosIdx pos, nix::Value**,
                            nix::Value&) {
        st.error<nix::ThrownError>("%s is forbidden during Card evaluation",
                                   name)
            .atPos(pos)
            .debugThrow();
      };
      install(*attr->value, std::move(wrapped));
    }
    auto& find = state->getBuiltin("findFile");
    auto lookup = *find.primOp();
    auto positions = nix::make_ref<CallPositions>();
    ((*state).*profiler_member(ProfilerMember{})).addProfiler(positions);
    lookup.impl = [this, positions](nix::EvalState& st, nix::PosIdx,
                                    nix::Value** args, nix::Value& out) {
      find_file(st, positions->current(), args, out);
    };
    install(find, std::move(lookup));
    // A caller can construct an attrset with type = "derivation", but cannot
    // use it to ask the tool to read an unrelated store object's files.
    auto& strict = state->getBuiltin("derivationStrict");
    auto strict_op = *strict.primOp();
    auto instantiate = strict_op;
    instantiate.impl = [this, strict_op](nix::EvalState& st, nix::PosIdx pos,
                                         nix::Value** args, nix::Value& out) {
      strict_op.impl(st, pos, args, out);
      if (capture_derivations)
        instantiated_derivations.emplace(
            out.attrs()->get(st.s.drvPath)->value->string_view());
    };
    install(strict, std::move(instantiate));
    auto& path = state->getBuiltin("path");
    auto path_op = *path.primOp();
    auto add_path = path_op;
    add_path.impl = [path_op](nix::EvalState& st, nix::PosIdx pos,
                              nix::Value** args, nix::Value& out) {
      st.forceAttrs(*args[0], pos, "while checking builtins.path");
      if (args[0]->attrs()->get(st.symbols.create("sha256")))
        st.error<nix::ThrownError>(
              "builtins.path with sha256 is forbidden during Card evaluation")
            .atPos(pos)
            .debugThrow();
      path_op.impl(st, pos, args, out);
    };
    install(path, std::move(add_path));
    // A denied pathExists is answered by the allow-list without reaching its
    // underlying accessor. Replay these probes too: later evaluations can add
    // allowed store paths. Otherwise a negative answer could become stale.
    auto& exists = state->getBuiltin("pathExists");
    path_exists = *exists.primOp();
    auto tracked_exists = *path_exists;
    tracked_exists.impl = [this](nix::EvalState& st, nix::PosIdx pos,
                                 nix::Value** args, nix::Value& out) {
      path_exists->impl(st, pos, args, out);
      // Successful lookups already reached the accessor. Only a negative
      // answer can have been hidden by the allow-list.
      if (out.boolean()) return;
      nix::NixStringContext context;
      const auto path = st.coerceToPath(
          pos, *args[0], context, "while recording a path existence check");
      const bool directory = args[0]->type() == nix::nString &&
                             (args[0]->string_view().ends_with("/") ||
                              args[0]->string_view().ends_with("/."));
      const auto key = std::to_string(path.accessor->number) + ":" +
                       path.path.abs() + (directory ? "/" : "");
      if (existence_checks.size() >= 8192)
        reads->reusable = false;
      else
        existence_checks.try_emplace(key, nix::allocRootValue(args[0]),
                                     out.boolean());
    };
    install(exists, std::move(tracked_exists));
    for (const auto& def : definitions) state->allowPathLegacy(def.directory);
    for (const auto& [_, path] : search_path) state->allowPathLegacy(path);
  }

  auto unchanged() -> bool {
    if (!reads->unchanged()) return false;
    for (const auto& [_, check] : existence_checks) {
      nix::Value* args[] = {*check.first};
      nix::Value out;
      path_exists->impl(*state, nix::noPos, args, out);
      if (out.boolean() != check.second) return false;
    }
    return reads->reusable;
  }

  auto arguments(const NixCall& call, nix::Value& out) -> void {
    nix::Value entry;
    auto& args = *state->allocValue();
    const auto root = state->rootPath(nix::CanonPath("/"));
    state->eval(state->parseExprFromString(entry_text, root), entry);
    state->eval(state->parseExprFromString(call.args, root), args);
    state->callFunction(entry, args, out, nix::noPos);
  }

  auto derivation(nix::EvalState& st, nix::Value& value,
                  const std::string& system) -> WorkerDerivation {
    st.forceValue(value, nix::noPos);
    const auto drv = nix::getDerivation(st, value, false);
    if (!drv)
      throw std::runtime_error("Nix expression must return a derivation");
    const auto out = drv->queryOutPath();
    const auto drv_path = drv->requireDrvPath();
    store->addTempRoot(drv_path);
    return {store->printStorePath(drv_path), store->printStorePath(out),
            system};
  }

  auto plan(const NixCall& c, nix::Value& value, SourceFetcher& fetch)
      -> WorkerDerivation {
    nix::NixStringContext context;
    const auto text = state->forceString(
        value, context, nix::noPos, "while reading the Card execution plan");
    const auto pkgs = fetch.materialize(c.core_nixpkgs);
    // Use a separate state for the core's own package set and worker.
    // Transfer the plan as data with Nix string context, never as code.
    bool read_only = false;
    nix::EvalSettings settings(read_only);
    settings.currentSystem = c.system;
    settings.enableImportFromDerivation = false;
    settings.restrictEval = true;
    settings.allowedUris = nix::Strings{};
    settings.nixPath = nix::Strings{};
    nix::EvalState glue(nix::LookupPath{}, store, fetch_settings, settings);
    hide_wall_clock(glue);
    glue.allowPathLegacy(pkgs);
    if (c.needs_worker) glue.allowPathLegacy(c.nix_dir.string());
    auto quote = [](const std::string& s) {
      std::string result = "\"";
      for (char ch : s) {
        if (ch == '"' || ch == '\\' || ch == '$') result += '\\';
        result += ch;
      }
      return result + "\"";
    };
    const auto expr =
        "text: let pkgs = import (/. + " + quote(pkgs) +
        ") { config = {}; overlays = []; }; in pkgs.writeTextFile { "
        "name = \"tsugumi-card-plan.json\"; allowSubstitutes = true; text = " +
        (c.needs_worker
             ? "let worker = import (/. + " +
                   quote((c.nix_dir / "worker/worker.nix").string()) +
                   ") { inherit pkgs; }; in "
                   "builtins.appendContext (builtins.toJSON "
                   "(builtins.fromJSON (builtins.unsafeDiscardStringContext "
                   "text) // "
                   "{ worker = \"${worker}/bin/tsugumi-worker\"; })) "
                   "(builtins.getContext text)"
             : "text") +
        "; }";
    nix::Value function, arg, output;
    glue.eval(
        glue.parseExprFromString(expr, glue.rootPath(nix::CanonPath("/"))),
        function);
    arg.mkString(text, context, glue.mem);
    glue.callFunction(function, arg, output, nix::noPos);
    return derivation(glue, output, c.system);
  }

  auto evaluate(const NixCall& c, SourceFetcher& fetch) -> NixResult {
    nix::Value result;
    arguments(c, result);
    auto* vres = &result;
    state->forceAttrs(*vres, nix::noPos,
                      "while evaluating the Card execution plan");
    auto attr = [&](const char* name) -> nix::Value& {
      return *state
                  ->getAttr(state->symbols.create(name), vres->attrs(),
                            "while reading the Card execution plan")
                  ->value;
    };
    NixResult r;
    if (c.probe_only && c.on_probe_declared &&
        state->forceBool(attr("probeDeclared"), nix::noPos,
                         "while reading whether the Card declares a probe"))
      c.on_probe_declared();
    r.execution_list = state->forceBool(attr("executionList"), nix::noPos,
                                        "while reading the Card run shape");
    const auto count = state
                           ->forceInt(attr("implementationCount"), nix::noPos,
                                      "while counting Card implementations")
                           .value;
    enforce_implementation_limit(static_cast<uint64_t>(count),
                                 c.max_implementations);
    r.implementation_count = static_cast<uint32_t>(count);
    const auto labels = nlohmann::json::parse(
        state->forceStringNoCtx(attr("implementationLabels"), nix::noPos,
                                "while reading the run list labels"));
    for (const auto& label : labels)
      r.implementation_labels.push_back(label.get<std::string>());
    check_implementation_labels(r.implementation_labels, count);
    if (!c.probe_only || count != 0) {
      r.derivation = plan(c, attr("plan"), fetch);
      if (store->readDerivation(store->parseStorePath(r.derivation.path))
              .platform != c.system)
        throw std::runtime_error("Card derivation does not target system " +
                                 c.system);
    }
    if (reads->reusable) {
      for (const auto& path : reads->store_roots) {
        const auto source = store->parseStorePath(path);
        store->addTempRoot(source);
        if (!store->isValidPath(source)) reads->reusable = false;
      }
    }
    r.evaluation_epoch = unchanged() ? epoch : 0;
    r.used_definitions = reads->used_definitions();
    return r;
  }

  auto expression(const NixCall& call, const std::string& text, bool build)
      -> E::ExpressionValueT {
    const auto def =
        std::ranges::find(definitions, call.card, &NixDefinitionScope::card);
    if (def == definitions.end())
      throw std::runtime_error("missing Card scope");
    expression_scope = &*def;
    expression_text = "{ params, inputs }: (\n" + text + "\n)";
    capture_derivations = build;
    Finally clear_expression([&] {
      expression_scope = nullptr;
      expression_text.clear();
      capture_derivations = false;
      instantiated_derivations.clear();
    });
    nix::Value function, args, value;
    const auto dir =
        state->rootPath(nix::CanonPath(call.definition_dir.string()));
    state->eval(state->parseExprFromString(expression_text, dir), function);
    arguments(call, args);
    state->callFunction(function, args, value, nix::noPos);
    E::ExpressionValueT result;
    if (build) {
      state->forceValue(value, nix::noPos);
      if (value.type() == nix::nNull) {
        result.json = "null";
        return result;
      }
      const auto drv = nix::getDerivation(*state, value, false);
      if (!drv)
        throw std::runtime_error("Nix expression must return a derivation");
      const auto path = drv->requireDrvPath();
      result.drv = store->printStorePath(path);
      if (!instantiated_derivations.contains(result.drv))
        throw std::runtime_error(
            "Nix expression must instantiate its derivation");
      result.output_name = drv->queryOutputName();
      const auto derivation = store->readDerivation(path);
      if (derivation.platform != call.system)
        throw std::runtime_error("Nix expression must build for " +
                                 call.system);
      if (!derivation.outputs.contains(result.output_name))
        throw std::runtime_error(
            "Nix expression returned an unknown derivation output");
      store->addTempRoot(path);
    } else {
      bounded_json(*state, value, result.json);
    }
    return result;
  }

  auto same_scope(const NixCall& call) const -> bool {
    if (system != call.system || pins != call.locked_nix_path ||
        definitions.size() != call.definitions.size())
      return false;
    // A changed allow-list can turn a previously denied lookup into a hit.
    for (size_t i = 0; i < definitions.size(); ++i)
      if (definitions[i].directory != call.definitions[i].directory) return false;
    for (auto i : reads->used_definitions())
      if (definitions[i] != call.definitions[i]) return false;
    return true;
  }

  auto reuse(const NixResult& result, bool allow_unbuilt) -> bool {
    if (!unchanged()) return false;
    if (result.derivation.path.empty()) return true;
    auto drv = store->parseStorePath(result.derivation.path);
    auto out = store->parseStorePath(result.derivation.output);
    store->addTempRoot(drv);
    store->addTempRoot(out);
    return store->isValidPath(drv) && (allow_unbuilt || store->isValidPath(out));
  }
};

auto evaluator_main() -> void {
  nix::FdSource source(kEvaluatorSocket);
  nix::FdSink sink(kEvaluatorSocket);
  auto init = receive<E::Request>(source);
  const auto* settings = init.body.AsInitialize();
  if (!settings) throw std::runtime_error("missing Nix evaluator settings");
  SourceFetcher fetch;
  uint64_t epoch = settings->epoch - 1;
  // An epoch belongs to one evaluation, not to every definition that was
  // visible to it. A new full evaluation always opens a fresh EvalState.
  std::list<std::unique_ptr<EvaluationState>> warm;
  auto evaluator = [&](const NixCall& call) {
    auto eval =
        std::make_unique<EvaluationState>(fetch.settings, fetch.store, epoch);
    eval->entry_text = settings->entry;
    eval->system = call.system;
    eval->definitions = call.definitions;
    eval->pins = call.locked_nix_path;
    // Fetch (and verify) everything before opening the restricted state.
    for (const auto& [name, source] : call.locked_nix_path)
      eval->search_path.emplace(name, fetch.materialize(source));
    eval->open();
    return eval;
  };
  auto evaluate = [&](const E::RequestT& request) {
    NixCall call;
    call.system = request.system;
    const std::function<void(const std::string&)> log =
        [&](const std::string& line) {
          E::LogT log;
          log.line = line;
          send<E::Reply>(sink, std::move(log));
        };
    const NixLogSink::BuildActivity builds = [&](const std::string& drv,
                                                 bool active) {
      E::BuildT build;
      build.drv = drv;
      build.active = active;
      send<E::Reply>(sink, std::move(build));
    };
    g_logger->set_thread(&log);
    g_logger->set_thread_builds(&builds);
    Finally reset_logger([] {
      g_logger->set_thread(nullptr);
      g_logger->set_thread_builds(nullptr);
    });
    if (const auto* op = request.body.AsEvaluate()) {
      unpack_scope(*op->scope, call);
      call.core_nixpkgs = unpack_source(*op->core_nixpkgs);
      call.nix_dir = op->nix_dir;
      call.needs_worker = op->needs_worker;
      call.probe_only = op->probe_only;
      if (call.probe_only)
        call.on_probe_declared = [&] {
          send<E::Reply>(sink, E::ProbeDeclaredT{});
        };
      call.args = op->args;
      call.max_implementations = op->max_implementations;
      if (warm.size() >= 4) warm.pop_back();
      auto eval = evaluator(call);
      auto result = eval->evaluate(call, fetch);
      if (result.evaluation_epoch) warm.push_front(std::move(eval));
      E::EvaluationT reply;
      reply.drv = result.derivation.path;
      reply.out = result.derivation.output;
      reply.execution_list = result.execution_list;
      reply.implementation_count = result.implementation_count;
      reply.implementation_labels = result.implementation_labels;
      reply.epoch = result.evaluation_epoch;
      reply.used_definitions = std::move(result.used_definitions);
      send<E::Reply>(sink, std::move(reply));
    } else if (const auto* op = request.body.AsLockSource()) {
      const auto source = fetch.lock(op->url);
      E::ResolvedSourceT locked;
      locked.rev = source.rev;
      locked.immutableUrl = source.immutable_url;
      locked.narHash = source.nar_hash;
      send<E::Reply>(sink, std::move(locked));
    } else if (const auto* op = request.body.AsExpression()) {
      unpack_scope(*op->scope, call);
      call.args = op->args;
      call.card = op->card;
      call.definition_dir = op->definition_dir;
      auto result = evaluator(call)->expression(call, op->text, op->build);
      send<E::Reply>(sink, std::move(result));
    } else if (const auto* op = request.body.AsReuse()) {
      NixResult result;
      result.derivation.path = op->drv;
      result.derivation.output = op->out;
      E::ReusableT reply;
      unpack_scope(*op->scope, call);
      auto found = std::ranges::find_if(warm, [&](const auto& eval) {
        return eval->epoch == op->epoch;
      });
      if (found != warm.end()) {
        auto& eval = **found;
        reply.value = eval.same_scope(call) &&
                      eval.reuse(result, op->allow_unbuilt);
        if (reply.value)
          warm.splice(warm.begin(), warm, found);
        else
          warm.erase(found);  // A changed or GC'd input needs a fresh state.
      }
      send<E::Reply>(sink, std::move(reply));
    } else {
      throw std::runtime_error("unknown Nix evaluator operation");
    }
  };
  auto send_error = [&](std::string text, bool limit) {
    E::ErrorT reply;
    reply.message = std::move(text);
    reply.limit = limit;
    send<E::Reply>(sink, std::move(reply));
  };
  for (;;) {
    E::RequestT request;
    try {
      request = receive<E::Request>(source);
    } catch (const nix::EndOfFile&) {
      return;
    }
    try {
      evaluate(request);
    } catch (const NixImplementationLimit& e) {
      send_error(e.what(), true);
    } catch (const nix::BaseError& e) {
      send_error(message(e), false);
    } catch (const std::exception& e) {
      send_error(e.what(), false);
    }
  }
}

}  // namespace

auto NixEvaluator::run_subprocess_if_requested(int argc, char** argv) -> void {
  if (argc != 2 || std::string_view(argv[1]) != "--nix-evaluator") return;
  nix::unix::closeOnExec(kEvaluatorSocket);
  nix::unix::closeOnExec(kCoreLifetime);
  init_process();
  // The Nix headers register the thread with Boehm GC. Its larger stack
  // accommodates deeply nested nixpkgs calls.
  pthread_attr_t attr;
  pthread_attr_init(&attr);
  pthread_attr_setstacksize(&attr, 64u << 20);
  pthread_t thread;
  const int rc = pthread_create(
      &thread, &attr,
      [](void*) -> void* {
        try {
          evaluator_main();
          std::_Exit(0);
        } catch (const std::exception& e) {
          std::println(stderr, "Nix evaluator: {}", e.what());
          std::_Exit(1);
        }
      },
      nullptr);
  pthread_attr_destroy(&attr);
  if (rc != 0) throw std::runtime_error("cannot start the Nix evaluator");
  // A core crash closes its end even while evaluation is blocked in libnix.
  char unused;
  while (::read(kCoreLifetime, &unused, sizeof(unused)) < 0 && errno == EINTR) {
  }
  proc::kill_group(::getpid(), SIGKILL);
  std::_Exit(1);
}

}  // namespace tsugumi
