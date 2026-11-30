#include "tsugumi/workerd/nix_log.hh"
// Store operations only. Card evaluation belongs exclusively to tsugumid.
#include <fcntl.h>
#include <pthread.h>
#include <signal.h>
#include <sys/file.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <condition_variable>
#include <memory>
#include <mutex>
#include <nix/store/build-result.hh>
#include <nix/store/derivations.hh>
#include <nix/store/derived-path.hh>
#include <nix/store/filetransfer.hh>
#include <nix/store/gc-store.hh>
#include <nix/store/globals.hh>
#include <nix/store/indirect-root-store.hh>
#include <nix/store/store-api.hh>
#include <nix/store/store-open.hh>
#include <nix/util/config-global.hh>
#include <nix/util/file-descriptor.hh>
#include <nix/util/file-system.hh>
#include <nix/util/logging.hh>
#include <nix/util/signals.hh>
#include <nix/util/terminal.hh>
#include <sstream>
#include <thread>

#include "nix_store.hh"
#include "tsugumi/workerd/cache_publish.hh"
#include "tsugumi/workerd/cache_transfer.hh"
#include "tsugumi/workerd/store_result.hh"
#include "tsugumi/workerd/values.hh"

namespace tsugumi {
namespace {
auto ValidCacheField(std::string_view field) -> bool {
  return !field.empty() && std::ranges::all_of(field, [](unsigned char c) {
    return c > 32 && c < 127 && c != '"' && c != '\\' && c != '#';
  });
}

auto ConfigurePulls(const workerd::R::CacheSettingsT& cache)
    -> nix::AutoCloseFD {
  // Keep the job's trust policy independent of the worker machine's Nix
  // configuration, including store URLs that opt out of signature checks.
  std::string substituters = "https://cache.nixos.org/";
  std::string public_keys =
      "cache.nixos.org-1:6NCHdD59X431o0gWypbMrAURkbJ16ZPMQFGspcDShjY=";
  std::string netrc;
  for (const auto& entry : cache.pull) {
    const auto& endpoint = entry->endpoint;
    if (!ValidCacheField(endpoint) ||
        endpoint.find_first_of("?@") != endpoint.npos ||
        !(endpoint.starts_with("https://") || endpoint.starts_with("http://") ||
          endpoint.starts_with("file:///")) ||
        !ValidCacheField(entry->public_key))
      throw std::runtime_error("invalid worker cache pull endpoint or key");
    substituters += ' ' + endpoint;
    public_keys += ' ' + entry->public_key;
    if (!entry->secret.empty()) {
      if (!endpoint.starts_with("https://") || !ValidCacheField(entry->host) ||
          !ValidCacheField(entry->user) || !ValidCacheField(entry->secret))
        throw std::runtime_error("invalid worker cache pull credentials");
      netrc += "machine " + entry->host + " login " + entry->user +
               " password " + entry->secret + '\n';
    }
  }
  nix::globalConfig.set("substituters", substituters);
  // A pull cache that cannot answer (down, HTTP 5xx) is skipped for this job:
  // Nix logs it, stops asking it for a while, and takes the path from another
  // cache or builds it. Without this, one dead cache fails the job.
  nix::settings.getWorkerSettings().tryFallback = true;
  if (!cache.own_signing_key.empty()) {
    if (!ValidCacheField(cache.own_signing_key))
      throw std::runtime_error("invalid built-in binary cache signing key");
    public_keys += ' ' + cache.own_signing_key;
  }
  nix::globalConfig.set("trusted-public-keys", public_keys);
  nix::settings.requireSigs = true;
  if (netrc.empty()) {
    nix::fileTransferSettings.netrcFile = "/dev/null";
    return {};
  }
  nix::AutoCloseFD file{::memfd_create("tsugumi-cache-netrc", MFD_CLOEXEC)};
  if (!file)
    throw std::runtime_error("cannot create the worker's private netrc");
  nix::writeFull(file.get(), netrc);
  workerd::clear_secret(netrc);
  nix::fileTransferSettings.netrcFile =
      "/proc/self/fd/" + std::to_string(file.get());
  return file;
}

// Takes `lock` in `store_root` (created if missing), shared or exclusive.
// Calls `waiting` first when another process holds it. Never unlink these
// locks: surviving supervisors use the same inodes.
auto LockStore(const std::filesystem::path& store_root, const char* lock,
               int mode, const std::function<void()>& waiting)
    -> nix::AutoCloseFD {
  nix::AutoCloseFD fd{::open((store_root / lock).c_str(),
                             O_RDWR | O_CREAT | O_CLOEXEC | O_NOFOLLOW, 0600)};
  if (!fd) throw std::runtime_error("cannot open remote Nix store lock");
  if (waiting && ::flock(fd.get(), mode | LOCK_NB) != 0) waiting();
  while (::flock(fd.get(), mode) != 0) {
    if (errno == EINTR) continue;
    throw std::runtime_error("cannot lock remote Nix store");
  }
  return fd;
}

// Opens the worker's persistent private store. Invocations run in separate
// supervisor processes that share it, so the Nix settings are per process.
// Opening is serialized: LocalStore creates a missing database and its schema,
// and runs migrations, under only a shared big-lock, so two first-time
// openers could race. Everything after the open is safe without this lock:
// SQLite and its retries guard the database, and every addition (closure
// import, substitution, build) takes the output's path lock and checks
// validity again under it, so two invocations wanting one path produce it
// once. Automatic collection is turned off in realise; only a person's
// cleanup collects garbage (collect_garbage).
auto OpenWorkerStore(const std::filesystem::path& store_root,
                     const StoreProgress& progress) -> nix::ref<nix::Store> {
  const auto store_lock =
      LockStore(store_root, "realise.lock", LOCK_EX, progress.waiting);
  if (progress.locked) progress.locked();
  return nix::openStore(
      "local", {{"root", store_root.string()}, {"require-sigs", "true"}});
}
}  // namespace

auto RemoteWorkerStore::realise(
    const DerivationClosureTransport& transport,
    const workerd::R::CacheSettingsT& caches, CacheRelay::Exchange relay,
    const std::filesystem::path& store_root, const std::filesystem::path& root,
    const workerd::NixBuildLimits& limits, const WorkerDerivation& derivation,
    const std::function<void(const std::string&)>& log, uint64_t timeout_ms,
    const StoreProgress& progress) -> WorkerStoreResult {
  nix::initLibStore(true);
  // The worker's settings override the machine's nix.conf for this build.
  if (!limits.max_jobs.empty())
    nix::settings.getWorkerSettings().maxBuildJobs.set(limits.max_jobs, false);
  if (!limits.cores.empty())
    nix::settings.getLocalSettings().buildCores.set(limits.cores, false);
  const auto netrc = ConfigurePulls(caches);
  std::mutex provenance;
  std::string substituted_from;
  auto logger = std::make_unique<NixLogSink>(log);
  logger->set_substitutions([&](const auto& path, const auto& uri) {
    if (progress.substitute) progress.substitute(path);
    if (path != derivation.output) return;
    std::lock_guard lock(provenance);
    substituted_from = text::public_cache_endpoint(uri);
    if (uri.starts_with("file://")) substituted_from = "file://";
  });
  if (progress.build) logger->set_thread_builds(&progress.build);
  auto* sink = logger.get();
  nix::logger = std::move(logger);
  struct ClearLog {
    NixLogSink* sink;
    ~ClearLog() {
      sink->set({});
      sink->set_substitutions({});
      sink->set_thread_builds(nullptr);
    }
  } clear_log{sink};
  nix::settings.getLocalSettings().sandboxMode = nix::smEnabled;
  nix::settings.getLocalSettings().sandboxFallback = false;
  // This process is the only user of its namespace. For a root supervisor Nix
  // would otherwise give the store to the host's build-users-group, which is
  // not mapped here, and require setgroups, which the namespace denies.
  nix::settings.getLocalSettings().buildUsersGroup = "";
  nix::settings.getLocalSettings().requireDropSupplementaryGroups = false;
  // Never collect garbage automatically, whatever min-free the host's
  // nix.conf sets: what other invocations are fetching or building is held
  // only by temp roots, which do not protect it here (see below), and only a
  // person decides when the store is cleaned up. With min-free 0, max-free is
  // never consulted.
  nix::settings.getLocalSettings().getGCSettings().minFree = 0;
  // A person's cleanup (collect_garbage) holds this lock exclusively. Nix's
  // temp roots cannot keep what this invocation is fetching or building from
  // it: every invocation is PID 1 of its own namespace, so their temp root
  // files share one name and replace each other. Realising therefore never
  // overlaps a cleanup, and what the Card uses afterwards is rooted at `root`
  // before the lock is released.
  bool waited = false;
  const auto collect_lock = LockStore(store_root, "collect.lock", LOCK_SH, [&] {
    waited = true;
    if (progress.waiting) progress.waiting();
  });
  auto opening = progress;
  if (waited) opening.waiting = {};
  auto store = OpenWorkerStore(store_root, opening);
  const auto drv = store->parseStorePath(derivation.path);
  const auto out = store->parseStorePath(derivation.output);
  store->addTempRoot(drv);
  store->addTempRoot(out);
  auto own = relay ? open_relay_cache(std::move(relay)) : nullptr;
  // What a pull cache serves the worker substitutes from it; only the rest
  // comes from the built-in cache over the host's relay.
  const auto fetch = [&](const nix::StorePath& path) {
    return fetch_closure(*store, store->printStorePath(path), own.get(),
                         progress.fetch);
  };
  fetch(drv);
  transport.receive(*store, derivation);
  const auto began = std::chrono::steady_clock::now();
  const auto thread = pthread_self();
  struct sigaction action{};
  action.sa_handler = +[](int) {};
  sigemptyset(&action.sa_mask);
  ::sigaction(SIGUSR1, &action, nullptr);
  std::atomic<bool> timed_out{false};
  nix::unix::interruptCheck = [&] { return timed_out.load(); };
  struct ClearInterrupt {
    ~ClearInterrupt() { nix::unix::interruptCheck = {}; }
  } clear_interrupt;
  std::mutex timer_mutex;
  std::condition_variable_any timer_cv;
  std::jthread timer;
  if (timeout_ms)
    timer = std::jthread([&](std::stop_token stop) {
      std::unique_lock lock(timer_mutex);
      const auto no_condition = [] { return false; };
      timer_cv.wait_until(lock, stop,
                          began + std::chrono::milliseconds(timeout_ms),
                          no_condition);
      while (!stop.stop_requested()) {
        timed_out.store(true);
        ::pthread_kill(thread, SIGUSR1);
        timer_cv.wait_for(lock, stop, std::chrono::milliseconds(50),
                          no_condition);
      }
    });
  if (store->readDerivation(drv).platform != derivation.system)
    throw std::runtime_error("remote derivation has a different system");
  const auto declared = store->queryDerivationOutputMap(drv);
  const auto declared_out = declared.find("out");
  if (declared_out == declared.end() || declared_out->second != out)
    throw std::runtime_error(
        "remote Nix derivation has a different output path");
  WorkerStoreResult result;
  try {
    if (fetch(out)) result.substituter = "tsugumi-cached";
  } catch (const std::exception&) {
    // Nix builds what it cannot substitute, or reports why below.
  }
  if (store->isValidPath(out) && result.substituter.empty()) {
    std::lock_guard lock(provenance);
    result.substituter = substituted_from;
  }
  if (!store->isValidPath(out)) {
    try {
      auto builds = store->buildPathsWithResults({nix::DerivedPath::Built{
          .drvPath = nix::makeConstantStorePathRef(drv),
          .outputs = nix::OutputsSpec::All{}}});
      if (builds.size() != 1)
        throw std::runtime_error("missing remote Nix build result");
      builds.front().tryThrowBuildError();
      const auto status = builds.front().tryGetSuccess()->status;
      result.built = status == nix::BuildResult::Success::Built;
      if (status == nix::BuildResult::Success::Substituted) {
        std::lock_guard lock(provenance);
        result.substituter = substituted_from;
      }
    } catch (...) {
      if (timed_out.load())
        throw Failed(FailureKind::timeout, "Nix exceeded buildTimeoutSeconds");
      throw;
    }
  }
  if (!store->isValidPath(out))
    throw std::runtime_error("remote Nix build produced no Card build plan");
  dynamic_cast<nix::IndirectRootStore&>(*store).addPermRoot(out, root);
  if (timer.joinable()) {
    timer.request_stop();
    timer.join();
  }
  nix::StorePathSet closure;
  store->computeFSClosure(out, closure);
  for (const auto& path : closure)
    result.closure.push_back(store->printStorePath(path));
  std::sort(result.closure.begin(), result.closure.end());
  const auto plan =
      store_root / std::filesystem::path(derivation.output).relative_path();
  const int fd =
      ::open(plan.c_str(), O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK);
  if (fd < 0)
    throw std::runtime_error("cannot open the remote Nix Card build plan");
  nix::AutoCloseFD file{fd};
  struct stat info{};
  if (::fstat(fd, &info) != 0 || !S_ISREG(info.st_mode) || info.st_size < 0 ||
      info.st_size > 16 * 1024 * 1024)
    throw std::runtime_error("invalid remote Nix Card build plan size or type");
  result.plan.resize(static_cast<size_t>(info.st_size));
  size_t offset = 0;
  while (offset < result.plan.size()) {
    const ssize_t n =
        ::read(fd, result.plan.data() + offset, result.plan.size() - offset);
    if (n < 0 && errno == EINTR) continue;
    if (n <= 0)
      throw std::runtime_error("cannot read the remote Nix Card build plan");
    offset += static_cast<size_t>(n);
  }
  result.derivation = derivation;
  return result;
}

auto RemoteWorkerStore::collect_garbage(
    const std::filesystem::path& store_root,
    const std::function<void()>& waiting,
    const std::function<void(uint64_t)>& collecting) -> StoreCollected {
  nix::initLibStore(true);
  // Only the job roots decide what stays, whatever the machine's nix.conf
  // keeps besides.
  auto& gc_settings = nix::settings.getLocalSettings().getGCSettings();
  gc_settings.minFree = 0;
  gc_settings.keepOutputs = false;
  gc_settings.keepDerivations = false;
  // Nix names each deleted path; a store of tens of gigabytes has hundreds of
  // thousands. The result carries the counts.
  nix::verbosity = nix::lvlWarn;
  const auto collect_lock =
      LockStore(store_root, "collect.lock", LOCK_EX, waiting);
  auto store = OpenWorkerStore(store_root, {});
  auto& gc = dynamic_cast<nix::GcStore&>(*store);
  StoreCollected result;
  // The job roots (work/nix-root). Nix also keeps what processes on this
  // machine use (runtime roots), which are not counted.
  for (const auto& [path, links] : gc.findRoots(false))
    result.roots += std::ranges::any_of(
        links, [](const auto& link) { return link.ends_with("/nix-root"); });
  if (collecting) collecting(result.roots);
  nix::GCOptions options;
  options.action = nix::GCOptions::gcDeleteDead;
  nix::GCResults collected;
  gc.collectGarbage(options, collected);
  result.paths = collected.paths.size();
  result.bytes = collected.bytesFreed;
  // Build directories that Nix left behind when a supervisor was stopped
  // during a build. Every build runs inside realise, so none is in use now.
  const auto builds = store_root / "nix/var/nix/builds";
  std::error_code ec;
  if (std::filesystem::is_directory(builds, ec))
    for (const auto& entry : std::filesystem::directory_iterator(builds)) {
      uint64_t freed = 0;
      nix::deletePath(entry.path(), freed);
      result.bytes += freed;
      ++result.build_directories;
    }
  return result;
}

auto RemoteWorkerStore::push(const workerd::R::CacheSettingsT& caches,
                             CacheRelay::Exchange relay,
                             const std::filesystem::path& store_root,
                             const WorkerDerivation& derivation,
                             const CacheTransferReport& report)
    -> CachePushOutcome {
  CachePushOutcome outcome;
  try {
    // realise configured this process; the pull caches need their
    // credentials again to answer which paths they serve.
    const auto netrc = ConfigurePulls(caches);
    auto store = OpenWorkerStore(store_root, {});
    store->addTempRoot(store->parseStorePath(derivation.output));
    auto own = relay ? open_relay_cache(std::move(relay)) : nullptr;
    const auto plan = plan_cache_push(*store, derivation.output, own.get());
    outcome.skipped = plan.served + plan.present;
    if (own) {
      copy_to_relay_cache(*store, *own, plan, report);
    } else {
      const auto& target_settings = *caches.push;
      using Kind = workerd::R::CacheTargetKind;
      const auto kind =
          target_settings.kind == Kind::Attic    ? ExternalCacheKind::attic
          : target_settings.kind == Kind::Cachix ? ExternalCacheKind::cachix
                                                 : ExternalCacheKind::nix_copy;
      const ExternalCacheTarget target{
          kind, target_settings.endpoint, target_settings.cache_name,
          target_settings.user, target_settings.secret};
      const CachePublishSource source{
          .store = store->config.getReference().render(),
          .private_worker_store = true};
      // One upload per path, references first, so the status can count.
      // Nix copy takes the whole closure; it skips what the target holds.
      const auto paths = kind == ExternalCacheKind::nix_copy
                             ? std::vector<std::string>{derivation.output}
                             : plan.paths;
      if (kind == ExternalCacheKind::nix_copy) outcome.skipped = 0;
      CacheTransferProgress progress{0, paths.size(), 0,
                                     kind == ExternalCacheKind::nix_copy
                                         ? 0
                                         : plan.bytes,
                                     {}};
      for (const auto& path : paths) {
        progress.path = path;
        if (report) report(progress);
        publish_to_external_cache(
            target, std::filesystem::temp_directory_path(), source, {path}, {});
        ++progress.done;
        if (progress.bytes_total)
          progress.bytes_done +=
              store->queryPathInfo(store->parseStorePath(path))->narSize;
      }
    }
    if (own || caches.push->kind != workerd::R::CacheTargetKind::NixCopy) {
      outcome.paths = plan.paths.size();
      outcome.bytes = plan.bytes;
    }
    outcome.pushed = true;
  } catch (const std::exception& error) {
    outcome.error = text::replace_invalid_utf8(
        text::strip_terminal_controls(error.what()).substr(0, 512));
  }
  return outcome;
}

}  // namespace tsugumi
