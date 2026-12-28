#include "nix.hh"

#include <sys/stat.h>
#include <unistd.h>

#include <format>
#include <fstream>
#include <ranges>
#include <sstream>

#include "nix_eval.hh"
#include "packed_builds.hh"
#include "remote_execution_service.hh"
#include "service.hh"
#include "tsugumi/document/schema_id.hh"
#include "tsugumi/util/crypto.hh"
#include "tsugumi/util/flat_file.hh"
#include "tsugumi/util/fs.hh"
#include "tsugumi/util/json.hh"
#include "tsugumi/util/json_object.hh"
#include "tsugumi/util/log.hh"
#include "tsugumi/util/process.hh"
#include "tsugumi/workerd/card_plan.hh"

#ifndef TSUGUMI_CARD_NIXPKGS_REV
#define TSUGUMI_CARD_NIXPKGS_REV ""
#endif
#ifndef TSUGUMI_CARD_NIXPKGS_NARHASH
#define TSUGUMI_CARD_NIXPKGS_NARHASH ""
#endif

namespace tsugumi {

namespace stdfs = std::filesystem;

namespace {

// The interpreter the kernel runs ELF executables of a Linux system with
// (binfmt_misc: a static qemu-user in the shared VM,
// boot.binfmt.emulatedSystems on NixOS), or "" when none is registered. Matched
// by the ELF header the entry's magic names, whatever the entry is called.
std::string binfmt_interpreter(const std::string& system) {
  std::string machine = system == "x86_64-linux"    ? "3e00"
                        : system == "aarch64-linux" ? "b700"
                                                    : "";
  const stdfs::path dir = "/proc/sys/fs/binfmt_misc";
  std::error_code ec;
  if (machine.empty() || !stdfs::is_directory(dir, ec)) return "";
  std::ifstream status(dir / "status");
  std::string state;
  if (!std::getline(status, state) || state != "enabled") return "";
  for (const auto& e : stdfs::directory_iterator(dir, ec)) {
    auto name = e.path().filename().string();
    if (name == "register" || name == "status") continue;
    std::ifstream f(e.path());
    std::string line, interpreter, magic;
    bool enabled = false;
    while (std::getline(f, line)) {
      if (line == "enabled")
        enabled = true;
      else if (line.starts_with("interpreter "))
        interpreter = line.substr(12);
      else if (line.starts_with("magic "))
        magic = line.substr(6);
    }
    // 7f 'E' 'L' 'F', 64-bit, little-endian, ..., e_machine at byte 18.
    if (enabled && !interpreter.empty() && magic.starts_with("7f454c4602") &&
        magic.size() >= 40 && magic.substr(36, 4) == machine)
      return interpreter;
  }
  return "";
}

// A Nix string literal.
std::string nix_quote(const std::string& s) {
  std::string q = "\"";
  for (char c : s) {
    if (c == '"' || c == '\\' || c == '$') q += '\\';
    q += c;
  }
  return q + "\"";
}

// File name of a project GC root: the Card (readable, plus a hash against
// collisions) and the result.
std::string root_prefix(const CardPath& card) {
  std::string k = path_key(card);
  std::string out;
  for (char c : k)
    out += std::isalnum(static_cast<unsigned char>(c)) || c == '-' || c == '_'
               ? c
               : '_';
  return out + "-" + crypto::sha256_hex(k).substr(0, 8) + "--";
}

auto project_pins(const Document& doc, const Store& store,
                  std::string_view only = {})
    -> std::pair<LockedNixPath, std::string> {
  const std::string path = "tsugumi.lock";
  LockedNixPath entries;
  if (doc.sources.contains(path)) {
    const auto lock = parse_project_lock(path, store.read_source(doc, path));
    const auto& object =
        document_text::root<Tsugumi::Document::ProjectLock>(lock.buffer);
    for (const auto* entry : *object.entries())
      entries.emplace(entry->name()->str(),
                      NixSource{entry->url()->str(),
                                flatbuffers::GetString(entry->rev()),
                                entry->narHash()->str(),
                                flatbuffers::GetString(entry->immutableUrl())});
  }

  LockedNixPath result;
  json::Members identity;
  for (const auto& declaration : doc.resolution->nix_path) {
    const auto& name = declaration.name;
    if (!only.empty() && name != only) continue;
    const auto line = entries.find(name);
    if (line == entries.end() || line->second.url != declaration.url)
      throw std::runtime_error(
          "nixPath " + json::Quote(name) + " needs an update to " + path +
          R"(. Run tsugumi tool tools '{"family":"sdk","action":"lock_update","arguments":{"name":)" +
          json::Quote(name) + "}}'");
    const auto& source = line->second;
    // A pin without a locked reference names content that its URL may no
    // longer serve; it cannot be fetched again.
    if (source.rev.empty() && source.immutable_url.empty())
      throw std::runtime_error("nixPath " + json::Quote(name) + " in " + path +
                               " has no revision or immutable URL for " +
                               source.url);
    result.emplace(name, source);
    identity.emplace(name,
                     json::Encode(std::vector<std::string>{
                         json::Quote(source.url), json::Quote(source.rev),
                         json::Quote(source.immutable_url),
                         json::Quote(source.nar_hash)}));
  }
  return {std::move(result), json::Encode(identity)};
}

}  // namespace

NixRunner::NixRunner(Service& svc) : svc_(svc) {
  std::error_code ec;
  nix_dir_ = stdfs::canonical(svc_.options().nix_dir, ec);
  if (const auto& file = svc_.options().prepared_cards; !file.empty()) {
    auto bytes = fs::read_file(file);
    if (!bytes)
      throw std::runtime_error("cannot read prepared builds " + file.string());
    auto manifest = flat::decode<Tsugumi::State::PreparedCards>(*bytes);
    if (!manifest)
      throw std::runtime_error("invalid prepared builds " + file.string());
    prepared_.emplace();
    for (auto& card : manifest->cards) {
      auto key = card->card;
      prepared_->emplace(std::move(key), std::move(*card));
    }
  }
  if (ec) nix_dir_ = svc_.options().nix_dir;
}

auto NixRunner::prepared(const std::string& card, const std::string& key,
                         uint32_t max_implementations) const -> NixResult {
  const auto found = prepared_->find(card);
  if (found == prepared_->end())
    throw Failed(FailureKind::unsupported,
                 "Card " + card + " has no prepared build", {{"card", card}});
  const auto& p = found->second;
  if (!p.error.empty())
    throw Failed(FailureKind::nix_failed,
                 "Card " + card + " did not build ahead: " + p.error,
                 {{"card", card}});
  if (p.key != key)
    throw Failed(FailureKind::validation_failed,
                 "Card " + card +
                     " changed since its build was prepared: its definition, "
                     "contract, Nix parameters or upstream exports differ",
                 {{"card", card}});
  const auto implementations = p.implementations;
  try {
    enforce_implementation_limit(implementations, max_implementations);
  } catch (const NixImplementationLimit& e) {
    throw Failed(FailureKind::execution_limit, e.what(), {{"card", card}});
  }
  NixResult res;
  res.derivation.path = p.derivation;
  res.derivation.output = p.plan;
  res.derivation.system = p.system;
  auto plan_json = fs::read_file(res.derivation.output);
  if (!plan_json)
    throw Failed(FailureKind::nix_failed,
                 "the prepared plan of " + card +
                     " is missing: " + res.derivation.output,
                 {{"card", card}});
  res.plan_json = std::move(*plan_json);
  res.closure = p.closure;
  res.execution_list = p.execution_list;
  res.implementation_count = static_cast<uint32_t>(implementations);
  res.implementation_labels = p.implementation_labels;
  try {
    check_implementation_labels(res.implementation_labels, implementations);
  } catch (const std::exception& e) {
    throw Failed(FailureKind::nix_failed, e.what(), {{"card", card}});
  }
  res.built = false;
  return res;
}

NixRunner::~NixRunner() { evaluator_.reset(); }

auto NixRunner::lock_source(const std::string& url) -> NixSource {
  try {
    return evaluator().lock_source(url);
  } catch (const Failed&) {
    throw;
  } catch (const std::exception& e) {
    throw Failed(FailureKind::nix_failed,
                 "locking " + url + " failed: " + e.what(), {{"url", url}});
  }
}

NixEvaluator& NixRunner::evaluator() {
  std::lock_guard<std::mutex> l(eval_mu_);
  if (!evaluator_) {
    auto entry = fs::read_file(nix_dir_ / "card-entry.nix");
    if (!entry)
      throw std::runtime_error("cannot read the Card evaluator in " +
                               nix_dir_.string());
    evaluator_ = std::make_unique<NixEvaluator>(std::move(*entry));
  }
  return *evaluator_;
}

auto NixRunner::keep_evaluator() -> std::shared_ptr<void> {
  // Exported apps and prepared builds never start an evaluator.
  if (svc_.packed_builds() || prepared_) return nullptr;
  try {
    return evaluator().busy();
  } catch (const std::exception&) {
    // Without the Card evaluator a run's Code Cards fail on their own.
    return nullptr;
  }
}

stdfs::path NixRunner::cache_dir() const {
  return svc_.store().state_dir() / "cache";
}

stdfs::path NixRunner::gcroots_dir() const {
  const auto& d = svc_.options().gcroots_dir;
  return d.empty() ? cache_dir() / "gcroots" : d;
}

auto NixRunner::execution_systems() -> std::vector<std::string> {
  std::string native = native_system();
  std::vector<std::string> systems{native};
  if (native.ends_with("-linux"))
    for (const char* system : {"aarch64-linux", "x86_64-linux"})
      if (native != system && !binfmt_interpreter(system).empty())
        systems.emplace_back(system);
  return systems;
}

auto CardBuildPlan::implementation(size_t index) const -> CardBuild {
  auto build = common;
  build.package = implementations.at(index);
  build.implementation_index = static_cast<uint32_t>(index + 1);
  if (index < implementation_labels.size())
    build.implementation_label = implementation_labels[index];
  return build;
}

auto NixRunner::build(const BuildRequest& req) -> CardBuildPlan {
  if (const auto* packed = svc_.packed_builds()) return packed->build(req);
  return build_plan(req, false);
}

auto BuildRequest::use_native_store() -> void {
  static const SharedStoreDerivationTransport local;
  target = {WorkerKind::native, native_system()};
  transport = &local;
}

auto NixRunner::declared_views(const BuildRequest& req)
    -> std::vector<BuiltView> {
  if (const auto* packed = svc_.packed_builds())
    return packed->build(req).common.views;
  auto view_request = req;
  view_request.use_native_store();
  // Exported projects get their declarations from the prepared plan.
  if (prepared_ && req.node->uses_worker() && !req.node->settings.systems.empty())
    view_request.target.system = run_system(req.node->settings, native_system());
  return build_plan(view_request, !prepared_).common.views;
}

namespace {
auto definition_metadata(std::string_view name) -> bool {
  return name == "_card.json" || name == "README.md" ||
         name == "_comments.json";
}

auto verify_definitions(const stdfs::path& project, const Document& doc,
                        const NixCall& call,
                        const std::vector<uint32_t>* used) -> void {
  const auto changed = [](const std::string& path) {
    throw Failed(FailureKind::external_change,
                 path + " differs from the confirmed document",
                 {{"path", path}});
  };
  const auto root = stdfs::canonical(project);
  const auto count = used ? used->size() : call.definitions.size();
  for (size_t i = 0; i < count; ++i) {
    const auto& definition = call.definitions.at(used ? (*used)[i] : i);
    const auto directory = stdfs::path(definition.directory);
    const auto relative = directory.lexically_relative(root);
    std::set<std::string> expected(definition.files.begin(),
                                   definition.files.end());
    try {
      const auto listing = fs::list_beneath(root, relative);
      for (const auto& name : listing.links)
        changed((relative / name).generic_string());
      for (const auto& name : listing.special)
        changed((relative / name).generic_string());
      for (const auto& name : listing.files) {
        // The evaluator supplies the confirmed generated schema itself.
        // Metadata stays outside the evaluator and the evaluation key: the
        // run's document holds it, and a later revision may change it on
        // disk while this run evaluates its own.
        if (name == "_inputs.fbs" || definition_metadata(name)) continue;
        const auto path = (relative / name).generic_string();
        if (!expected.erase(name)) changed(path);
        crypto::Sha256 hash;
        fs::stream_beneath(root, path, UINT64_MAX,
                           [&](std::string_view bytes) { hash.update(bytes); });
        const auto source = doc.sources.find(path);
        const auto disk = doc.disk_hashes.find(path);
        if (hash.finish_hex() != (disk != doc.disk_hashes.end()
                                      ? disk->second
                                      : source->second.hash))
          changed(path);
      }
    } catch (const fs::Error&) {
      changed(relative.generic_string());
    }
    if (!expected.empty())
      changed((relative / *expected.begin()).generic_string());
  }
}

template <class Evaluate>
auto checked_evaluation(const stdfs::path& project, const Document& doc,
                        const NixCall& call, Evaluate evaluate,
                        const std::vector<uint32_t>* used = nullptr) {
  verify_definitions(project, doc, call, used);
  auto result = [&] {
    try {
      return evaluate();
    } catch (...) {
      verify_definitions(project, doc, call, used);
      throw;
    }
  }();
  verify_definitions(project, doc, call, used);
  return result;
}

auto configure_card_sources(NixCall& call, const Document& doc,
                            const Node& node, const stdfs::path& root,
                            const std::string& project_key,
                            bool expression_only, crypto::Sha256& key) -> void {
  const auto& graph = *doc.resolution;
  key.update(project_key);
  const auto prepare = [&](const Node& owner) -> json::Members {
    const auto card = path_key(owner.path);
    crypto::Sha256 source_hash;
    source_hash.update(json::Quote(card));
    source_hash.update(json::Quote(owner.project_dir));
    source_hash.update(json::Quote(owner.def_dir));
    std::vector<std::string> sources;
    for (auto it = doc.sources.lower_bound(owner.def_dir);
         it != doc.sources.end() && it->first.starts_with(owner.def_dir);
         ++it) {
      const auto rel = it->first.substr(owner.def_dir.size());
      if (definition_metadata(rel) || rel == "_inputs.fbs") continue;
      sources.push_back(rel);
      source_hash.update(json::Quote(rel));
      source_hash.update(it->second.hash);
    }
    for (const auto& diagnostic : owner.diags)
      if (diagnostic.code == Tsugumi::Data::DiagnosticCode::invalid_param)
        throw std::runtime_error(diagnostic.message);
    for (const auto& diagnostic : owner.exec_diags)
      if (diagnostic.code == Tsugumi::Data::DiagnosticCode::invalid_inputs)
        throw std::runtime_error(diagnostic.message);
    if (owner.generated_inputs) source_hash.update(*owner.generated_inputs);
    const auto definition = root / stdfs::path(owner.def_dir).parent_path();

    // inputs.<name>: the exports of one or more Cards, merged.
    std::map<std::string, std::vector<std::string>> merged;
    for (const auto& ref : owner.nix_references)
      merged[ref.name].push_back(json::Quote(path_key(ref.target)));
    std::vector<std::string> deps;
    for (const auto& [name, keys] : merged)
      deps.push_back(json::Encode(json::Members{
          {"name", json::Quote(name)}, {"keys", json::Encode(keys)}}));
    // The names of a used Card's inputs are observable even if Nix only
    // asks for attrNames or tests for presence without forcing the values.
    auto bindings = json::Encode(deps);
    source_hash.update(bindings);
    call.definitions.push_back({definition.string(), card, std::move(sources),
                                owner.generated_inputs.value_or(""),
                                source_hash.finish_hex()});
    // Keep the allow-list and scope indices stable across reuse.
    key.update(json::Quote(card));
    return {{"key", json::Quote(card)},
            {"definition", json::Quote(definition.string())},
            {"deps", std::move(bindings)}};
  };

  const auto self = prepare(node);
  // Every Card whose exports reach this one, directly or through the Cards it
  // reads from.
  std::vector<std::string> cards;
  std::set<std::string> seen;
  std::vector<const Node*> pending{&node};
  while (!pending.empty()) {
    const auto* owner = pending.back();
    pending.pop_back();
    for (const auto& ref : owner->nix_references) {
      if (!seen.insert(path_key(ref.target)).second) continue;
      const auto* target = graph.find(ref.target);
      cards.push_back(json::Encode(prepare(*target)));
      pending.push_back(target);
    }
  }
  call.definition_dir = json::Text(self, "definition");
  call.args =
      "{ scope = builtins.fromJSON " +
      nix_quote(json::Encode(json::Members{{"cards", json::Encode(cards)},
                                           {"self", json::Encode(self)}})) +
      (call.views_only ? "; viewsOnly = true" : "") +
      (call.probe_only ? "; probeOnly = true" : "") +
      (expression_only ? "; expressionOnly = true" : "") + "; }";
}
}  // namespace

auto NixRunner::configure_call(
    NixCall& call, const Document& doc, const Node& node, bool expression_only,
    const std::optional<std::vector<std::string>>& trial_packages) -> void {
  auto [entries, project_key] =
      project_pins(doc, svc_.store(), trial_packages ? "nixpkgs" : "");
  call.locked_nix_path = std::move(entries);
  call.nix_dir = nix_dir_;
  call.core_nixpkgs = {"github:NixOS/nixpkgs", TSUGUMI_CARD_NIXPKGS_REV,
                       TSUGUMI_CARD_NIXPKGS_NARHASH, ""};
  call.card = path_key(node.path);
  crypto::Sha256 key;
  if (trial_packages) {
    // Scripts, parameters and data travel with the call. The shell never
    // evaluates the Card or needs access to any of its source directories.
    for (const auto& diagnostic : node.diags)
      if (diagnostic.code == Tsugumi::Data::DiagnosticCode::invalid_param)
        throw std::runtime_error(diagnostic.message);
    const auto list =
        json::Encode(*trial_packages | std::views::transform(json::Quote));
    call.args = "{ scope = {}; trialPackages = builtins.fromJSON " +
                nix_quote(list) + "; }";
    key.update(project_key);
    key.update(call.args);
  } else {
    configure_card_sources(call, doc, node,
                           stdfs::canonical(svc_.store().root()), project_key,
                           expression_only, key);
  }
  key.update(json::Quote(call.core_nixpkgs.rev));
  key.update(json::Quote(call.core_nixpkgs.nar_hash));
  key.update(call.needs_worker ? "worker" : "no-worker");
  key.update(call.views_only ? "views" : (call.probe_only ? "probe" : "plan"));
  call.definition_key = key.finish_hex();
}

auto NixRunner::recording_definition(const Document& doc, const Node& node)
    -> std::string {
  crypto::Sha256 hash;
  if (node.kind == CardType::Code) {
    NixCall call;
    configure_call(call, doc, node);
    hash.update(std::get<1>(call.evaluation_key()));
  }
  hash.update(node.project_dir.empty()
                  ? doc.definitions.at(node.path.back()).card_json
                  : *doc.sources.at(node.def_dir + "_card.json").document);
  hash.update(std::format("limits:{},{},{};", node.settings.output_limit_bytes,
                          node.settings.output_limit_entries,
                          node.settings.timeout_seconds.value_or(0)));
  for (const auto& device : node.settings.grants.devices)
    hash.update(std::format("device:{}:{};", device.name,
                            static_cast<int>(device.kind)));
  for (const auto& p : node.settings.params) {
    hash.update(json::Quote(p.parameter.name));
    hash.update(json::Quote(p.recorded_value));
  }
  for (const auto* ports : {&node.inputs, &node.outputs})
    for (const auto& port : *ports) {
      hash.update(json::Quote(port.name));
      if (port.type) hash.update(schema_id(*port.type));
    }
  return hash.finish_hex();
}

auto NixRunner::evaluate_expression(const ExpressionRequest& req)
    -> ExpressionResult {
  if (!req.doc || !req.doc->resolution)
    throw std::runtime_error("Card expression requires a resolved project");
  const auto* node = req.doc->resolution->find(req.card);
  if (!node || (node->kind != CardType::Code && node->kind != CardType::Draft))
    throw std::runtime_error("unknown definition for Card " +
                             path_key(req.card));
  if (req.expression.size() > kMaxDocumentJsonBytes)
    throw std::runtime_error("Nix expression exceeds 8 MiB");
  NixCall call;
  call.system = native_system();
  call.cancel = req.cancel;
  call.deadline = req.deadline;
  call.log = req.log;
  configure_call(call, *req.doc, *node, true);
  // The build of an expression's result follows its evaluation.
  const auto busy = evaluator().busy();
  return checked_evaluation(svc_.store().root(), *req.doc, call, [&] {
    return evaluator().expression(call, req.expression, req.build);
  });
}

auto NixRunner::configure_plan(NixCall& call, const BuildRequest& req) -> void {
  const auto& node = *req.node;
  call.system = req.target.system;
  call.cancel = req.cancel;
  if (req.timeout_seconds) {
    using Clock = std::chrono::steady_clock;
    const auto now = Clock::now();
    const auto remaining = std::chrono::duration_cast<std::chrono::seconds>(
        Clock::time_point::max() - now);
    call.deadline =
        *req.timeout_seconds > static_cast<uint64_t>(remaining.count())
            ? Clock::time_point::max()
            : now + std::chrono::seconds(*req.timeout_seconds);
  }
  call.needs_worker =
      !call.views_only && req.target.needs_worker(native_system());
  try {
    configure_call(call, *req.doc, node, false, req.trial_packages);
  } catch (const Failed&) {
    throw;
  } catch (const std::exception& error) {
    throw Failed(FailureKind::nix_failed, error.what(),
                 {{"card", path_key(node.path)}, {"system", call.system}});
  }
}

auto NixRunner::evaluate_plan(const BuildRequest& req, const NixCall& call,
                              bool allow_unbuilt) -> NixResult {
  const auto& doc = *req.doc;
  const auto card = std::tuple{call.card, call.system, call.probe_only,
                               req.trial_packages.has_value()};
  std::optional<NixResult> earlier;
  {
    std::lock_guard l(evaluations_mu_);
    std::erase_if(evaluations_, [&](const auto& item) {
      return !doc.resolution->index.contains(std::get<0>(item.first));
    });
    const auto found = evaluations_.find(card);
    if (!call.views_only && found != evaluations_.end()) {
      const auto& [key, result] = found->second;
      if (key == call.evaluation_key(&result.used_definitions))
        earlier = result;
    }
  }
  if (call.on_phase) call.on_phase(false);
  // A miss can take a new branch and read any visible export. Only narrow
  // verification for the already observed plan, never for a full evaluation.
  if (earlier && checked_evaluation(
                     svc_.store().root(), doc, call,
                     [&] { return evaluator().reuse(call, *earlier, allow_unbuilt); },
                     &earlier->used_definitions)) {
    enforce_implementation_limit(earlier->implementation_count,
                                 call.max_implementations);
    earlier->built = false;
    return std::move(*earlier);
  }
  auto res = checked_evaluation(svc_.store().root(), doc, call, [&] {
    uint64_t count;
    {
      std::lock_guard l(evaluations_mu_);
      if (!call.views_only) evaluations_.erase(card);
      count = ++full_evaluations_;
    }
    log::info("Card full evaluation " + std::to_string(count));
    return evaluator().evaluate(call);
  });
  if (!call.views_only && !call.probe_only && !req.trial_packages) {
    const bool null_run = !res.execution_list && res.implementation_count == 0;
    if (req.node->nix_only != null_run)
      throw std::runtime_error(
          null_run ? "run = null uses the built-in Empty output. Remove "
                     "_outputs.fbs or provide a run implementation."
                   : "_outputs.fbs is missing. Declare output ports or use "
                     "run = null for the built-in Empty output.");
  }
  if (!call.views_only && res.evaluation_epoch) {
    std::lock_guard lock(evaluations_mu_);
    if (evaluations_.size() >= 256 && !evaluations_.contains(card))
      evaluations_.erase(evaluations_.begin());
    evaluations_[card] = {call.evaluation_key(&res.used_definitions), res};
  }
  return res;
}

auto NixRunner::dependencies(const BuildRequest& req) -> CardDependencies {
  if (svc_.packed_builds())
    throw Failed(FailureKind::unsupported,
                 "The packed app has no Nix evaluator");
  NixCall call;
  configure_plan(call, req);
  try {
    const auto busy = evaluator().busy();
    auto result = evaluate_plan(req, call, true);
    auto closure = evaluator().realised_closure(call, result);
    return {std::move(result.derivation), std::move(closure)};
  } catch (const Failed&) {
    throw;
  } catch (const NixInterrupted& error) {
    throw Failed(
        error.timed_out ? FailureKind::timeout : FailureKind::cancelled,
        error.what());
  } catch (const NixImplementationLimit& error) {
    throw Failed(FailureKind::execution_limit, error.what());
  } catch (const std::exception& error) {
    throw Failed(FailureKind::nix_failed, error.what(),
                 {{"card", call.card}, {"system", call.system}});
  }
}

auto NixRunner::build_plan(const BuildRequest& req, bool views_only)
    -> CardBuildPlan {
  const Node& node = *req.node;
  if (req.target.system.empty())
    throw Failed(FailureKind::unsupported,
                 "execution target system is unknown");
  // Another system's binaries run through the kernel's binfmt_misc: without
  // an entry for it, Nix would refuse the build with a less helpful message.
  std::string emulator;
  if (!views_only && !req.probe_only && req.target.kind == WorkerKind::native &&
      req.target.system != native_system()) {
    emulator = binfmt_interpreter(req.target.system);
    if (emulator.empty())
      throw Failed(
          FailureKind::unsupported,
          "system " + req.target.system +
              " needs an emulator registered with the kernel (binfmt_misc), " +
              "and Nix's extra-platforms to include it: the shared VM on a Mac "
              "has qemu-x86_64; " +
              "on NixOS, set boot.binfmt.emulatedSystems",
          {{"system", req.target.system}});
  }
  NixCall call;
  call.jobs = req.jobs;
  call.cores = req.cores;
  call.max_implementations = req.max_implementations;
  call.views_only = views_only;
  call.probe_only = req.probe_only;
  call.on_probe_declared = req.on_probe_declared;
  const auto budget_start = std::chrono::steady_clock::now();
  std::chrono::steady_clock::duration transfer_time{};
  call.log = req.log;
  call.on_build = req.on_build;
  call.on_build_cpu = req.on_build_cpu;
  call.on_phase = [&](bool building) {
    if (req.on_phase) req.on_phase(building ? Phase::build : Phase::evaluate);
  };
  const std::string prefix =
      (views_only ? "views-"
                  : (req.probe_only ? "probe-"
                                    : (req.trial_packages ? "trial-" : ""))) +
      root_prefix(node.path);
  NixResult res;
  configure_plan(call, req);
  const auto key = call.evaluation_key();
  const auto key_text = std::get<0>(key) + "\n" + std::get<1>(key);
  if (prepared_) {
    if (req.on_phase) req.on_phase(Phase::evaluate);
    res = checked_evaluation(svc_.store().root(), *req.doc, call, [&] {
      return prepared(path_key(node.path), key_text, call.max_implementations);
    });
    if (req.on_plan) req.on_plan(res.implementation_count);
  } else {
    try {
      // Through evaluation, transfer and build.
      const auto busy = evaluator().busy();
      call.root_dir = gcroots_dir();
      call.root_prefix = prefix;
      res = evaluate_plan(req, call, req.probe_only);
      if (req.on_plan) req.on_plan(res.implementation_count);
      if (req.probe_only) {
        if (res.implementation_count == 0 ||
            (req.needs_probe_build &&
             !req.needs_probe_build(res.derivation.output)))
          return {};
      }
      if (!req.transport)
        throw std::runtime_error(
            "execution target has no derivation transport");
      const auto transfer_start = std::chrono::steady_clock::now();
      const auto build_deadline = call.deadline;
      call.deadline.reset();
      evaluator().make_available(call, *req.transport, res.derivation);
      transfer_time = std::chrono::steady_clock::now() - transfer_start;
      if (build_deadline)
        call.deadline = *build_deadline +
                        std::min(transfer_time,
                                 std::chrono::steady_clock::time_point::max() -
                                     *build_deadline);
      if (req.target.kind == WorkerKind::native)
        res = evaluator().realise_native(call, std::move(res));
    } catch (const Failed&) {
      throw;
    } catch (const NixInterrupted& e) {
      if (e.timed_out)
        throw Failed(FailureKind::timeout, e.what(),
                     {{"timeout_seconds",
                       std::to_string(req.timeout_seconds.value_or(0))}});
      throw Failed(FailureKind::cancelled, e.what());
    } catch (const NixImplementationLimit& e) {
      throw Failed(FailureKind::execution_limit, e.what(),
                   {{"card", path_key(node.path)}});
    } catch (const std::exception& e) {
      throw Failed(
          FailureKind::nix_failed,
          "Card preparation for system " + call.system + ": " + e.what(),
          {{"card", path_key(node.path)}, {"system", call.system}});
    }
  }
  CardBuildPlan plan;
  plan.evaluation_key = key_text;
  plan.execution_list = res.execution_list;
  plan.implementation_labels = res.implementation_labels;
  auto& build = plan.common;
  build.card_probe = req.probe_only;
  build.preparation_ms =
      std::chrono::duration_cast<std::chrono::milliseconds>(
          std::chrono::steady_clock::now() - budget_start - transfer_time)
          .count();
  build.derivation = std::move(res.derivation);
  if (req.target.kind == WorkerKind::remote) {
    plan.implementations.resize(res.implementation_count);
    return plan;
  }
  hosq::Document<schema::CardPlan> product;
  if (auto error = schema::decode(res.plan_json, product))
    throw Failed(FailureKind::nix_failed,
                 "the Card build plan is invalid: " + error->message);
  plan.implementations.assign(product->runs->begin(), product->runs->end());
  if (plan.implementations.size() != res.implementation_count)
    throw Failed(FailureKind::nix_failed,
                 "the Card build plan has a different implementation count");
  build.views.reserve(product->views->size());
  for (const auto& view : *product->views)
    build.views.push_back({std::string(*view.blob), std::string(*view.name),
                           std::string(*view.type)});
  build.emulator = emulator;
  if (product->worker) build.worker = **product->worker;
  if (call.needs_worker && build.worker.empty())
    throw Failed(FailureKind::nix_failed,
                 "the Card build plan lacks its target worker");
  build.closure = std::move(res.closure);
  build.key = build.derivation.output;
  build.cached = !res.built;
  return plan;
}

CacheClearOutcome NixRunner::clear_cache() {
  CacheClearOutcome out;
  auto state = svc_.store().state_dir();
  auto remove = [&](const stdfs::path& p, const std::string& label) {
    std::error_code ec;
    if (!stdfs::exists(p, ec)) return;
    const auto bytes = fs::directory_size(p);
    stdfs::remove_all(p, ec);
    if (ec) {
      out.freed_bytes.reset();
      out.retained.push_back(label);
    } else {
      out.freed_bytes = bytes;
      out.deleted.push_back(label);
    }
  };
  // This project's GC roots: its builds become garbage for the shared store's
  // own cleanup (an app setting), which is never run from here.
  {
    std::error_code ec;
    size_t n = 0;
    for (const auto& e : stdfs::directory_iterator(gcroots_dir(), ec)) {
      if (e.path().filename() == ".name") continue;
      if (stdfs::remove(e.path(), ec)) ++n;
    }
    if (n) out.deleted.push_back("build-roots");
  }
  remove(state / "cache", "build-cache");
  out.retained.push_back("history");
  out.retained.push_back("document");
  return out;
}

}  // namespace tsugumi
