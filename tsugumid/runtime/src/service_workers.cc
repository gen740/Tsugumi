#include "service.hh"

#ifdef __APPLE__
#include <sys/sysctl.h>
#endif

#include <algorithm>
#include <charconv>
#include <cmath>
#include <ranges>

#include "execution_service.hh"
#include "nix.hh"
#include "packed_builds.hh"
#include "remote_execution_service.hh"
#include "tsugumi/util/crypto.hh"
#include "tsugumi/util/fs.hh"
#include "tsugumi/util/json_object.hh"
#include "tsugumi/util/log.hh"
#include "tsugumi/workerd/protocol.hh"
#include "worker_selection.hh"

namespace tsugumi {
namespace R = Tsugumi::RPC;
namespace D = Tsugumi::Data;
using FBB = flatbuffers::FlatBufferBuilder;
namespace stdfs = std::filesystem;

namespace {
class SelectedExecution final : public PreparedExecution {
 public:
  SelectedExecution(std::unique_ptr<PreparedExecution> execution,
                    std::function<void()> release)
      : execution_(std::move(execution)), release_(std::move(release)) {}
  ~SelectedExecution() override { release_(); }
  auto stage(const std::atomic<bool>& cancel) -> void override {
    execution_->stage(cancel);
  }
  auto execute(const ExecutionRequest& request) -> ExecutionResult override {
    return execution_->execute(request);
  }

 private:
  std::unique_ptr<PreparedExecution> execution_;
  std::function<void()> release_;
};

// Why the local worker cannot run the Card as configured, if it cannot.
auto unsupported_local_option(const Settings& settings,
                              const RemoteTarget& target)
    -> std::optional<std::string> {
  if (!settings.grants.devices.empty()) {
    if (!target.devices_unavailable.empty()) return target.devices_unavailable;
    if (!settings.sandbox.filesystem)
      return "device grants require sandbox.filesystem";
#ifdef __APPLE__
    if (std::ranges::contains(settings.grants.devices, DeviceKind::usb,
                              &DeviceGrant::kind))
      return "USB device grants are unavailable on native macOS";
#endif
  }
#ifdef __linux__
  if (!settings.grants.host_paths.empty() && !settings.sandbox.filesystem)
    return "named host paths require sandbox.filesystem";
  // Without bubblewrap only the plain worker could run, which enforces none
  // of these: the Card fails instead of running without what it selected.
  if (!target.namespace_isolation) {
    if (!settings.grants.host_paths.empty())
      return "named host paths require a Linux worker with bubblewrap";
    if (settings.sandbox.filesystem)
      return "sandbox.filesystem requires a Linux worker with bubblewrap";
    if (!settings.grants.network)
      return "a Card without grants.network requires a Linux worker with "
             "bubblewrap to keep it off the network";
    if (settings.sandbox.pid)
      return "sandbox.pid requires a Linux worker with bubblewrap";
    if (settings.sandbox.ipc)
      return "sandbox.ipc requires a Linux worker with bubblewrap";
    if (settings.sandbox.identity)
      return "sandbox.identity requires a Linux worker with bubblewrap";
  }
#elif defined(__APPLE__)
  if (!settings.grants.host_paths.empty())
    return "named host paths on macOS require the shared Linux VM";
  if ((settings.sandbox.filesystem || settings.sandbox.pid ||
       settings.sandbox.ipc || settings.sandbox.identity ||
       !settings.grants.network) &&
      !worker_has_seatbelt())
    return "the requested Card isolation requires Seatbelt";
#endif
  if (settings.sandbox.limits.limited() && !target.resource_limits)
    return "sandbox.limits requires a delegated cgroup v2 subtree";
  if (!settings.sandbox.limits.fits(target.capacity))
    return "sandbox limits exceed worker capacity";
  if (settings.grants.gui && !target.gui)
    return "grants.gui requires a native Linux worker with an available GUI "
           "socket";
  return std::nullopt;
}

auto effective_local_options(const Settings& settings) -> std::string {
  std::vector<std::string_view> notes;
  if (!settings.sandbox.filesystem
#ifdef __APPLE__
      && !settings.sandbox.identity
#endif
  ) {
    notes.push_back(
        "host paths and GUI endpoints can be visible with filesystem isolation "
        "off");
#ifndef __APPLE__
    if (!settings.grants.network)
      notes.push_back(
          "network isolation does not hide filesystem Unix sockets");
#endif
  }
#ifdef __APPLE__
  if (settings.sandbox.filesystem)
    notes.push_back(
        "Seatbelt allows host file metadata and reads of the "
        "full Nix store and selected system paths");
  if (settings.grants.network &&
      (settings.sandbox.filesystem || settings.sandbox.identity))
    notes.push_back("Seatbelt still restricts access to the local host");
  if (settings.grants.network && settings.sandbox.ipc)
    notes.push_back("Seatbelt IPC isolation blocks the system DNS resolver");
#endif
  return notes | std::views::join_with(std::string_view(", ")) | std::ranges::to<std::string>();
}

auto score_from_output(std::string_view output) -> std::optional<double> {
  if (output.ends_with('\n')) output.remove_suffix(1);
  if (const auto newline = output.rfind('\n'); newline != output.npos)
    output.remove_prefix(newline + 1);
  const auto first = output.find_first_not_of(" \t\r");
  if (first == output.npos) return std::nullopt;
  output = output.substr(first, output.find_last_not_of(" \t\r") - first + 1);
  if (output.starts_with('+')) {
    output.remove_prefix(1);
    if (output.starts_with('-')) return std::nullopt;
  }
  double score = 0;
  const auto [end, error] =
      std::from_chars(output.data(), output.data() + output.size(), score);
  if (error != std::errc{} || end != output.data() + output.size() ||
      !std::isfinite(score))
    return std::nullopt;
  return score;
}

auto local_probe_life() -> std::string {
#ifdef __linux__
  if (auto boot = fs::read_file("/proc/sys/kernel/random/boot_id"); boot)
    return crypto::sha256_hex(*boot);
#elif defined(__APPLE__)
  timeval boot{};
  size_t size = sizeof boot;
  if (::sysctlbyname("kern.boottime", &boot, &size, nullptr, 0) == 0)
    return crypto::sha256_hex(std::to_string(boot.tv_sec) + ":" +
                              std::to_string(boot.tv_usec));
#endif
  static const auto life = crypto::random_token(32);
  return life;
}

auto supports_target(const Settings& settings, const RemoteTarget& target)
    -> bool {
  if (target.id == kLocalExecutionService)
    return !unsupported_local_option(settings, target);
  return settings.sandbox.filesystem && settings.sandbox.pid &&
         !settings.reuse_worker && !settings.grants.gui &&
         settings.grants.host_paths.empty() &&
         settings.grants.devices.empty() &&
         (!settings.sandbox.limits.limited() || target.resource_limits) &&
         settings.sandbox.limits.fits(target.capacity);
}
// Remote catalog entries can be stale. Decide system and capacity from
// the same probe that supplies the instance used to start the job.
auto can_run(const Settings& settings, const RemoteProbe& worker,
             const std::string& system) -> bool {
  return std::ranges::contains(worker.systems, system) &&
         (!settings.sandbox.limits.limited() || worker.resource_limits) &&
         settings.sandbox.limits.fits(worker.capacity);
}
}  // namespace

auto Service::card_dependencies(RequestIn& req) -> void {
  const auto* request =
      project_request(req)->value_as_CardDependenciesRequest();
  BuildRequest build;
  build.doc = store_->current();
  check_at_rev(request->at_rev(), *build.doc);
  const auto card = wire::card_arg(request->card());
  build.node = build.doc->resolution->find(card);
  if (!build.node)
    throw Failed(FailureKind::not_found, "unknown card " + path_key(card));
  if (build.node->kind != CardType::Code || build.node->is_virtual)
    throw Failed(FailureKind::invalid_request,
                 "Dependencies require a Code Card");
  std::stop_source stop;
  std::stop_callback disconnect(req.connection_stop,
                                [&] { stop.request_stop(); });
  std::stop_callback shutdown(shutdown_stop_.get_token(),
                              [&] { stop.request_stop(); });
  build.cancel = stop.get_token();
  build.timeout_seconds = build.node->settings.build_timeout_seconds;
  const auto& settings = build.node->settings;
  // Placement can build and run a Card probe. Inspect only a plan shared by
  // all eligible targets, without reserving a worker or measuring a probe.
  std::vector<RemoteTarget> targets;
  if (build.node->nix_only)
    build.use_native_store();
  else
    targets = remote_targets(build.cancel);
  for (auto& target : targets) {
    if (!target.available || !supports_target(settings, target)) continue;
    ExecutionTarget candidate;
    if (target.id == kLocalExecutionService) {
      candidate = {WorkerKind::native,
                   run_system(settings, target.native_system)};
      if (!std::ranges::contains(target.systems, candidate.system)) continue;
    } else {
      const auto live =
          remote_jobs_.probe(target.id, target.server_id, build.cancel);
      candidate = {WorkerKind::remote,
                   run_system(settings, live.native_system)};
      if (!can_run(settings, live, candidate.system)) continue;
    }
    if (!build.target.system.empty() &&
        (build.target.system != candidate.system ||
         build.target.needs_worker(native_system()) !=
             candidate.needs_worker(native_system())))
      throw Failed(FailureKind::unsupported,
                   "Worker selection can produce different Card build plans");
    build.target = std::move(candidate);
  }
  if (build.target.system.empty())
    throw Failed(FailureKind::unsupported,
                 "No available worker supports the Card's system and settings");
  const auto deps = nix_->dependencies(build);
  FBB b;
  const auto paths = deps.closure
                         ? b.CreateVectorOfStrings(*deps.closure)
                         : b.CreateVectorOfStrings(std::vector<std::string>{});
  const auto result = R::CreateCardDependenciesResult(
      b, build.doc->rev, b.CreateString(deps.derivation.system),
      b.CreateString(deps.derivation.path),
      b.CreateString(deps.derivation.output), deps.closure.has_value(), paths);
  reply(req,
        wire::reply(b, req.request_id, R::ReplyPayload::CardDependenciesResult,
                    result.Union()));
}

auto Service::measure_card_probe(const RemoteTarget& target, const Node& node,
                                 const stdfs::path& directory,
                                 const BuildRequest& build,
                                 std::string& observed_life,
                                 std::string_view expected_key,
                                 bool* probe_declared)
    -> D::WorkerProbeResultT {
  D::WorkerProbeResultT result;
  result.worker = target.id;
  if (!target.available || !supports_target(node.settings, target)) {
    result.unavailable_reason =
        target.unavailable_reason.empty()
            ? (!target.available
                   ? "The worker is unavailable"
                   : "The worker cannot use the Card's sandbox or grants")
            : target.unavailable_reason;
    return result;
  }

  const bool local = target.id == kLocalExecutionService;
  std::unique_ptr<PreparedExecution> prepared;
  auto request = build;
  request.probe_only = true;
  request.max_implementations = 1;
  request.timeout_seconds =
      std::min(request.timeout_seconds.value_or(kProbeBuildTimeoutSeconds),
               kProbeBuildTimeoutSeconds);
  request.target = {local ? WorkerKind::native : WorkerKind::remote,
                    target.native_system};
  Node probe = node;
  probe.outputs.clear();
  probe.settings.reuse_worker = false;
  probe.settings.timeout_seconds =
      std::min(node.settings.timeout_seconds.value_or(kProbeTimeoutSeconds),
               kProbeTimeoutSeconds);
  probe.settings.build_timeout_seconds = request.timeout_seconds;
  probe.settings.secrets.clear();
  const auto scratch = directory.parent_path() / (".probe-" + crypto::uuid4());
  struct Scratch {
    stdfs::path path;
    ~Scratch() {
      std::error_code error;
      stdfs::remove_all(path, error);
    }
  } cleanup{scratch};
  std::string key, life, revision, retry_system;
  // The Card declares a probe: a failure from here on is the probe's, even
  // when its evaluation fails or times out before needs_probe_build.
  if (probe_declared) {
    *probe_declared = false;
    request.on_probe_declared = [probe_declared] { *probe_declared = true; };
  }
  request.needs_probe_build = [&](std::string_view output) {
    result.probe = output;
    std::string instance;
    if (!local) {
      auto live = remote_jobs_.probe(target.id, target.server_id, build.cancel);
      observed_life = live.probe_life;
      if (live.native_system != request.target.system) {
        retry_system = std::move(live.native_system);
        return false;
      }
      if (!can_run(probe.settings, live, request.target.system))
        throw Failed(FailureKind::unsupported,
                     "The worker cannot run the Card probe");
      instance = std::move(live.instance);
    }
    const auto& settings = probe.settings;
    const auto& sandbox = settings.sandbox;
    crypto::Sha256 hash;
    hash.update(output);
    hash.update(json::Encode(std::vector<std::string>{
        sandbox.filesystem ? "true" : "false", sandbox.pid ? "true" : "false",
        sandbox.ipc ? "true" : "false", sandbox.identity ? "true" : "false",
        settings.grants.network ? "true" : "false",
        settings.grants.gui ? "true" : "false",
        std::to_string(sandbox.limits.cpu_millis),
        std::to_string(sandbox.limits.memory_bytes),
        std::to_string(*settings.timeout_seconds),
        std::to_string(*settings.build_timeout_seconds)}));
    for (const auto& bind : host_path_binds(probe))
      hash.update(json::Encode(std::vector<std::string>{
          json::Quote(bind.name), json::Quote(bind.source),
          json::Quote(bind.target), bind.write ? "true" : "false"}));
    for (const auto& device : device_binds(probe))
      hash.update(json::Encode(std::vector<std::string>{
          json::Quote("device"), json::Quote(device.name),
          json::Quote(device.source), json::Quote(device.target)}));
    key = hash.finish_hex();
    if (!expected_key.empty() && expected_key != key)
      throw Failed(FailureKind::invalid_request,
                   "The Card probe or its execution settings changed");
    life = local ? local_probe_life() : observed_life;
    if (remote_jobs_.enabled() && !life.empty()) {
      try {
        auto cached =
            remote_jobs_.probe_lookup(target.id, key, life, build.cancel);
        revision = std::move(cached.revision);
        if (cached.result) {
          result = std::move(*cached.result);
          return false;
        }
      } catch (const std::exception&) {
        if (!local || build.cancel.stop_requested()) throw;
        // A local Card can run even when hostd cannot serve its cache.
      }
    }
    prepared = local ? execution_service_->prepare(probe, scratch, request)
                     : remote_execution_->prepare(
                           target.id, std::move(instance), scratch, request);
    return true;
  };
  try {
    auto plan = nix().build(request);
    if (!retry_system.empty()) {
      request.target.system = std::exchange(retry_system, std::string{});
      result.probe.clear();
      plan = nix().build(request);
      if (!retry_system.empty())
        throw Failed(FailureKind::unsupported,
                     "Worker system changed while evaluating the probe");
    }
    if (!prepared) return result;
    std::stop_source stop;
    std::atomic<bool> cancelled{false};
    std::stop_callback cancel(build.cancel, [&] {
      cancelled = true;
      stop.request_stop();
    });
    // A cold remote store must fetch the derivation closure before the
    // worker's build and Card-call deadlines start.
    const auto wait_budget =
        std::chrono::seconds(kProbeBuildTimeoutSeconds + kProbeTimeoutSeconds) +
        std::chrono::minutes(local ? 0 : 10);
    std::mutex timer_mutex;
    std::condition_variable_any timer_ready;
    std::jthread timer([&](std::stop_token done) {
      std::unique_lock lock(timer_mutex);
      timer_ready.wait_for(lock, done, wait_budget,
                           [] { return false; });
      if (!done.stop_requested()) {
        cancelled = true;
        stop.request_stop();
      }
    });
    const auto executable = plan.implementation(0);
    InvocationSummaryData invocation;
    std::mutex output_mutex;
    bool truncated = false;
    // A probe declares no secrets (cleared above).
    const RunSecrets no_secrets;
    auto outcome = prepared->execute(
        {probe,
         no_secrets,
         executable,
         {},
         {},
         invocation,
         scratch,
         cancelled,
         [&] { return cancelled.load(); },
         stop.get_token(),
         [&](LogStream stream, const std::string& bytes) {
           if (stream != LogStream::output) return;
           std::lock_guard guard(output_mutex);
           const auto remaining = kProbeOutputBytes - result.output_text.size();
           const auto accepted = std::min<size_t>(remaining, bytes.size());
           result.output_text.append(bytes, 0, accepted);
           truncated |= accepted < bytes.size();
         },
         {},
         [](int64_t, int64_t) {},
         [](const auto&) {},
         [] {},
         {},
         kProbeTransportBytes,
         {},
         {},
         stop.get_token()});
    if (outcome.failure) {
      result.failure = outcome.failure->diagnostic.value_or(
          failure_kind_name(outcome.failure->kind));
      result.failure_kind = outcome.failure->kind;
      // A local probe is built before it runs; a remote worker builds it in
      // the same job, so which limit it reached is in its message only.
      if (local && outcome.failure->kind == FailureKind::timeout)
        result.time_limit_seconds = *probe.settings.timeout_seconds;
    } else if (truncated)
      result.failure = "Probe output exceeded 8192 bytes";
    else if (const auto score = score_from_output(result.output_text))
      result.score = *score;
    else
      result.failure = "The last line of probe output must be a finite number";
  } catch (const ExecutionDetached&) {
    result.failure = "Probe did not finish within the measurement time limit";
    result.failure_kind = FailureKind::timeout;
    result.time_limit_seconds =
        kProbeBuildTimeoutSeconds + kProbeTimeoutSeconds + (local ? 0 : 600);
  } catch (const Failed& error) {
    result.failure = error.what();
    result.failure_kind = error.failure.kind;
    if (error.failure.kind == FailureKind::timeout)
      result.time_limit_seconds = *probe.settings.build_timeout_seconds;
  } catch (const std::exception& error) {
    result.failure = error.what();
  }
  if (build.cancel.stop_requested())
    throw Failed(FailureKind::cancelled, "worker selection cancelled");
  result.measured_at = now_ms();
  result.failure.resize(
      std::min<uint64_t>(result.failure.size(), kProbeOutputBytes));
  if (!revision.empty()) {
    try {
      remote_jobs_.probe_publish(target.id, key, life, revision, result,
                                 node.path, build.cancel);
    } catch (const std::exception& error) {
      log::warn("cannot cache Card probe: " + std::string(error.what()));
    }
  }
  return result;
}

void Service::prefetch(RequestIn& req) {
  const auto* r = project_request(req)->value_as_PrefetchRequest();
  const auto worker = r->worker()->str();
  auto targets = remote_targets(req.connection_stop);
  auto selected = std::ranges::find(targets, worker, &RemoteTarget::id);
  if (selected == targets.end() || packed_builds())
    throw Failed(FailureKind::unsupported,
                 "Unavailable prefetch worker: " + worker);
  if (!selected->available)
    throw Failed(FailureKind::unsupported, selected->unavailable_reason);
  D::PrefetchBatchT batch;
  r->batch()->UnPackTo(&batch);
  D::PrefetchPageT page;
  try {
    page = worker == kLocalExecutionService
               ? prefetch_queue_.request(project_id(), batch)
               : remote_jobs_.prefetch(*selected, std::move(batch),
                                       req.connection_stop);
  } catch (const std::exception& error) {
    throw Failed(FailureKind::invalid_request, error.what());
  }
  FBB b;
  const auto result =
      R::CreatePrefetchResult(b, D::PrefetchPage::Pack(b, &page));
  reply(req, wire::reply(b, req.request_id, R::ReplyPayload::PrefetchResult,
                         result.Union()));
}

void Service::worker_probe_measure(RequestIn& req) {
  const auto* request =
      project_request(req)->value_as_WorkerProbeMeasureRequest();
  const auto key = request->key()->string_view();
  if (!crypto::is_sha256_hex(key))
    throw Failed(FailureKind::invalid_request, "Invalid Card probe identity");
  BuildRequest build;
  build.doc = store_->current();
  build.node = build.doc->resolution->find(wire::card_arg(request->card()));
  if (!build.node || !build.node->uses_worker() || build.node->is_virtual)
    throw Failed(FailureKind::not_found,
                 "The Card with this probe is unavailable");
  build.timeout_seconds = build.node->settings.build_timeout_seconds;
  std::stop_source stop;
  std::stop_callback disconnect(req.connection_stop,
                                [&] { stop.request_stop(); });
  std::stop_callback shutdown(shutdown_stop_.get_token(),
                              [&] { stop.request_stop(); });
  build.cancel = stop.get_token();
  const auto targets = remote_targets(build.cancel);
  const auto target = std::ranges::find(
      targets, request->worker()->string_view(), &RemoteTarget::id);
  if (target == targets.end())
    throw Failed(FailureKind::not_found,
                 "The worker is unavailable to this project");
  std::string life;
  auto result = measure_card_probe(*target, *build.node,
                                   run_scratch() / "probe", build, life, key);
  if (!result.unavailable_reason.empty())
    throw Failed(FailureKind::unsupported, result.unavailable_reason);
  if (!result.score && result.failure.empty())
    throw Failed(FailureKind::not_found,
                 "The Card no longer declares this probe");
  FBB b;
  const auto value = R::CreateWorkerProbeMeasurement(
      b, D::WorkerProbeResult::Pack(b, &result));
  reply(req,
        wire::reply(b, req.request_id, R::ReplyPayload::WorkerProbeMeasurement,
                    value.Union()));
}

auto Service::prepare_execution(const Node& node, const stdfs::path& directory,
                                BuildRequest& build)
    -> std::unique_ptr<PreparedExecution> {
  if (packed_builds_) {
#ifdef __APPLE__
    if (packed_builds_->in_process) {
      build.target = {WorkerKind::native, native_system()};
      return prepare_fast_pack_execution(*this, node);
    }
#endif
    return execution_service_->prepare(node, directory, build);
  }
  auto targets = remote_targets(build.cancel, true);
  std::vector<D::WorkerProbeResultT> measurements;
  std::map<std::string, std::string> remote_lives;
  const auto measure_targets = [&] {
    measurements.clear();
    remote_lives.clear();
    bool measured = false;
    for (const auto& target : targets) {
      bool declared = false;
      auto result = measure_card_probe(target, node, directory, build,
                                       remote_lives[target.id], {}, &declared);
      // A declared probe whose evaluation fails or times out never reaches
      // needs_probe_build; it is measured all the same, so its failure stays
      // and no worker becomes eligible by default. A Card without a probe, or
      // one whose own evaluation fails before the probe is known, is not
      // measured: the execution reports its own failure.
      measured |= !result.probe.empty() || (declared && !result.failure.empty());
      measurements.push_back(std::move(result));
    }
    if (measured) {
      for (auto& result : measurements)
        if (!result.score && result.failure.empty() &&
            result.unavailable_reason.empty())
          result.failure = "No probe is defined for this worker's system";
    } else {
      for (auto& result : measurements) {
        if (!result.unavailable_reason.empty()) continue;
        result.failure.clear();
        result.measured_at = 0;
        result.score = 1.0;
      }
    }
    return measured;
  };
  // The same workers measure the same Card alike within a run.
  std::string probe_key = path_key(node.path);
  for (const auto& target : targets)
    probe_key +=
        "|" + target.id + ":" + target.server_id + ":" +
        (target.available && supports_target(node.settings, target) ? "1"
                                                                    : "0") +
        ":" + target.probe_revision;
  bool measured = false;
  {
    std::unique_lock lock(probe_results_mutex_);
    if (const auto found = probe_results_.find(probe_key);
        found != probe_results_.end()) {
      measurements = found->second.measurements;
      remote_lives = found->second.lives;
      measured = found->second.measured;
    } else {
      lock.unlock();
      measured = measure_targets();
      lock.lock();
      probe_results_.insert_or_assign(
          probe_key, ProbeResults{measurements, remote_lives, measured});
    }
  }
  std::stop_callback wake(build.cancel, [&] {
    std::lock_guard lock(worker_selection_mutex_);
    worker_selection_cv_.notify_all();
  });
  std::unique_lock lock(worker_selection_mutex_);
  std::string selected, instance;
  using Clock = std::chrono::steady_clock;
  constexpr auto kCatalogInterval = std::chrono::milliseconds(100);
  auto catalog_at = Clock::now() + kCatalogInterval;
  for (;;) {
    if (build.cancel.stop_requested())
      throw Failed(FailureKind::cancelled, "worker selection cancelled");
    std::vector<WorkerCandidate> candidates;
    candidates.reserve(targets.size());
    for (size_t i = 0; i < targets.size(); ++i) {
      const auto& target = targets[i];
      const bool local = target.id == kLocalExecutionService;
      const auto capacity = local ? opts_.env_cpus : target.max_jobs;
      auto& result = measurements[i];
      bool supported =
          target.available && supports_target(node.settings, target);
      if (supported && local &&
          !std::ranges::contains(
              target.systems,
              run_system(node.settings, target.native_system))) {
        supported = false;
        result.unavailable_reason =
            "The local worker cannot run the Card's system";
      }
      candidates.push_back(
          {!capacity || worker_slots_[target.id] < capacity, supported,
           result.score ? std::optional<double>(*result.score) : std::nullopt});
    }
    bool worker_restarted = false;
    for (;;) {
      const auto choice = select_worker(candidates, measured);
      if (!choice.matches) {
        // Said once for the Card, the log and the Agent: no worker was chosen,
        // so the Card never started, and why for each worker. `worker:<id>`
        // arguments let a UI say the same in its own words.
        std::string message =
            measured ? "No worker could be chosen, so the Card was not "
                       "started: no worker received a positive probe score"
                     : "No worker could be chosen, so the Card was not "
                       "started: no registered worker supports the Card's "
                       "settings";
        std::vector<std::pair<std::string, std::string>> args{
            {"stage", "worker_selection"}};
        // An out-of-date worker (built from another revision) is named as
        // such, with its contract in `contract:<id>` and this core's in
        // `contract`, so a UI can say how to bring it up to date.
        const auto outdated = [&](const std::string& id) {
          const auto target = std::ranges::find(targets, id, &RemoteTarget::id);
          return target != targets.end() && !target->available &&
                         id != kLocalExecutionService &&
                         !target->server_id.empty() &&
                         target->worker_contract != workerd::kContract
                     ? &*target
                     : nullptr;
        };
        bool contract = false;
        for (const auto& probe : measurements) {
          message += "\n" + probe.worker + ": ";
          std::string reason;
          if (const auto* target = outdated(probe.worker);
              target && !probe.unavailable_reason.empty()) {
            reason = "outdated";
            message += probe.unavailable_reason;
            args.emplace_back("contract:" + probe.worker,
                              std::to_string(target->worker_contract));
            if (!std::exchange(contract, true))
              args.emplace_back("contract",
                                std::to_string(workerd::kContract));
          } else if (!probe.unavailable_reason.empty()) {
            reason = "unavailable";
            message += probe.unavailable_reason;
          } else if (probe.score) {
            reason = "not_positive";
            message += "probe score " + std::to_string(*probe.score);
          } else if (probe.failure_kind == FailureKind::timeout) {
            reason = "timeout";
            message += "the probe timed out";
            if (probe.time_limit_seconds)
              message += " after " + std::to_string(*probe.time_limit_seconds) +
                         " s";
            message += " (" + probe.failure + ")";
            if (probe.time_limit_seconds)
              args.emplace_back("timeout:" + probe.worker,
                                std::to_string(*probe.time_limit_seconds));
          } else {
            reason = "failed";
            message += "the probe failed: " + probe.failure;
          }
          args.emplace_back("worker:" + probe.worker, std::move(reason));
        }
        throw Failed(FailureKind::unsupported, std::move(message),
                     std::move(args));
      }
      if (!choice.index) break;
      const auto& target = targets[*choice.index];
      if (target.id != kLocalExecutionService) {
        lock.unlock();
        auto live =
            remote_jobs_.probe(target.id, target.server_id, build.cancel);
        lock.lock();
        if (measured && remote_lives[target.id] != live.probe_life) {
          worker_restarted = true;
          break;
        }
        auto system = run_system(node.settings, live.native_system);
        if (!can_run(node.settings, live, system)) {
          candidates[*choice.index].supported = false;
          measurements[*choice.index].unavailable_reason =
              "The worker cannot run " + system + " with the requested limits";
          continue;
        }
        if (live.active_jobs >= live.max_jobs ||
            worker_slots_[target.id] >= live.max_jobs) {
          candidates[*choice.index].free = false;
          continue;
        }
        build.target = {WorkerKind::remote, std::move(system)};
        instance = std::move(live.instance);
      }
      selected = target.id;
      break;
    }
    if (!selected.empty()) break;
    const auto now = Clock::now();
    if (!worker_restarted && now < catalog_at) {
      worker_selection_cv_.wait_until(lock, catalog_at);
      continue;
    }
    std::vector<RemoteTarget> current;
    if (!worker_restarted && now - worker_catalog_checked_ < kCatalogInterval) {
      current = worker_catalog_;
    } else {
      if (worker_catalog_refreshing_) {
        worker_selection_cv_.wait_for(lock, kCatalogInterval);
        continue;
      }
      worker_catalog_refreshing_ = true;
      lock.unlock();
      try {
        current = remote_targets(build.cancel);
      } catch (...) {
        lock.lock();
        worker_catalog_refreshing_ = false;
        worker_selection_cv_.notify_all();
        throw;
      }
      lock.lock();
      worker_catalog_refreshing_ = false;
      worker_selection_cv_.notify_all();
      if (build.cancel.stop_requested())
        throw Failed(FailureKind::cancelled, "worker selection cancelled");
      worker_catalog_ = current;
      worker_catalog_checked_ = Clock::now();
    }
    catalog_at = Clock::now() + kCatalogInterval;
    lock.unlock();
    const auto unchanged = [measured](const RemoteTarget& a,
                                      const RemoteTarget& b) {
      return a.id == b.id && a.server_id == b.server_id &&
             a.available == b.available && a.native_system == b.native_system &&
             a.resource_limits == b.resource_limits &&
             a.capacity == b.capacity &&
             (!measured || a.probe_revision == b.probe_revision);
    };
    if (worker_restarted || !std::ranges::equal(targets, current, unchanged)) {
      targets = current;
      measured = measure_targets();
    } else {
      targets = current;
    }
    lock.lock();
  }
  ++worker_slots_[selected];
  lock.unlock();
  auto release = [this, id = selected] {
    std::lock_guard guard(worker_selection_mutex_);
    --worker_slots_[id];
    worker_selection_cv_.notify_all();
  };
  try {
    auto execution = selected == kLocalExecutionService
                         ? execution_service_->prepare(node, directory, build)
                         : remote_execution_->prepare(
                               selected, std::move(instance), directory, build);
    return std::make_unique<SelectedExecution>(std::move(execution), release);
  } catch (...) {
    release();
    throw;
  }
}

auto Service::remote_targets(std::stop_token stop, bool recent) const
    -> std::vector<RemoteTarget> {
  const auto fill_local = [this](RemoteTarget& local) {
    local.available = true;
    local.native_system = native_system();
    local.systems = NixRunner::execution_systems();
    local.capacity = local_worker_capacity();
    local.resource_limits = worker_limits_available();
    local.namespace_isolation = worker_has_bwrap();
    local.gui = opts_.gcroots_dir.empty() && worker_gui_available();
    local.devices_unavailable =
        packed_builds_ ? "device grants are unavailable in a packed app"
        : !opts_.gcroots_dir.empty()
            ? "device grants are unavailable in the shared Linux VM"
#ifdef __APPLE__
        : !worker_has_seatbelt() ? "device grants require Seatbelt"
#else
        : !local.namespace_isolation
            ? "device grants require a Linux worker with bubblewrap"
#endif
            : "";
  };
  if (packed_builds_) {
    RemoteTarget local;
    local.id = kLocalExecutionService;
    fill_local(local);
    return {std::move(local)};
  }
  try {
    auto targets = remote_jobs_.catalog(stop, recent);
    auto local =
        std::ranges::find(targets, kLocalExecutionService, &RemoteTarget::id);
    if (local == targets.end()) {
      RemoteTarget target;
      target.id = kLocalExecutionService;
      target.available = true;
      targets.insert(targets.begin(), std::move(target));
      local = targets.begin();
    }
    const bool local_available = local->available;
    fill_local(*local);
    local->available = local_available;
    std::rotate(targets.begin(), local, local + 1);
    return targets;
  } catch (const std::exception&) {
    RemoteTarget local;
    local.id = kLocalExecutionService;
    fill_local(local);
    return {std::move(local)};
  }
}

auto Service::execution_diagnostic(const Node& node,
                                   const std::vector<RemoteTarget>& targets)
    -> std::optional<Diag> {
  const auto& settings = node.settings;
  if (!node.uses_worker()) return std::nullopt;
  const auto error = [&](std::string message) -> Diag {
    return {true, Tsugumi::Data::DiagnosticCode::invalid_setting,
            std::move(message), node.path, {}, {}};
  };
  const auto unavailable = [&](const RemoteTarget& target) {
    return error(target.unavailable_reason.empty()
                     ? "execution service " + target.id + " is not available"
                     : target.unavailable_reason);
  };
  const auto local_diagnostic =
      [&](const RemoteTarget& target) -> std::optional<Diag> {
    if (auto message = unsupported_local_option(settings, target))
      return error(std::move(*message));
    if (auto message = effective_local_options(settings); !message.empty())
      return Diag{false,
                  Tsugumi::Data::DiagnosticCode::sandbox_effective_settings,
                  std::move(message),
                  node.path,
                  {},
                  {}};
    return std::nullopt;
  };
  const RemoteTarget* blocked = nullptr;
  const RemoteTarget* local = nullptr;
  for (const auto& target : targets) {
    if (target.id == kLocalExecutionService) {
      local = &target;
      continue;
    }
    if (!supports_target(settings, target)) continue;
    if (target.available) return std::nullopt;
    if (!blocked) blocked = &target;
  }
  if (local && local->available) {
    auto diagnostic = local_diagnostic(*local);
    if (!diagnostic || !diagnostic->error || !blocked) return diagnostic;
  }
  if (blocked) return unavailable(*blocked);
  return error("no registered worker supports the Card settings");
}

auto Service::end_run_workers(const std::string& run_id) -> void {
  execution_service_->end_run(run_id);
}

}  // namespace tsugumi
