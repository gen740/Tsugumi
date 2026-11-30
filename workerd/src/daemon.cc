// The listener's job service: the host's requests, the journals of its
// projects, the job queue and the supervisors it starts.
#include "daemon.hh"

#include <fcntl.h>
#include <spawn.h>
#include <sys/inotify.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <sys/utsname.h>
#include <sys/wait.h>
#include <unistd.h>

#include <algorithm>
#include <cctype>
#include <cerrno>
#include <cstdlib>
#include <filesystem>
#include <functional>
#include <stdexcept>
#include <system_error>

#include "cache_file_relay.hh"
#include "remote_log.hh"
#include "supervisor.hh"
#include "tsugumi/util/fs.hh"
#include "tsugumi/workerd/frame.hh"
#include "tsugumi/workerd/invocation.hh"
#include "tsugumi/workerd/path_ids.hh"
#include "tsugumi/workerd/worker_proc.hh"

extern char** environ;

namespace tsugumi::workerd {

volatile sig_atomic_t stopping = 0;

namespace {
auto system() -> std::string {
  utsname u{};
  if (::uname(&u) != 0)
    throw std::runtime_error("cannot identify worker system");
  const std::string arch(u.machine);
  if (arch != "x86_64" && arch != "aarch64")
    throw std::runtime_error("unsupported Linux worker system");
  return arch + "-linux";
}
}  // namespace

auto build_revision() -> std::string {
  const char* value = std::getenv("TSUGUMI_WORKERD_REVISION");
  const std::string_view revision = value ? value : "";
  if (revision.empty() || revision.size() > 64 ||
      !std::ranges::all_of(revision, [](unsigned char c) {
        return std::isalnum(c) || c == '-' || c == '.';
      }))
    return {};
  return std::string(revision);
}

Daemon::Daemon(Config config, WorkerSettings& settings,
               std::string dashboard_sha256, int shutdown_fd)
    : config_(std::move(config)),
      server_(identity(config_.root, "server_id")),
      revision_(build_revision()),
      settings_(settings),
      system_(system()),
      dashboard_(config_.root, settings_,
                 {.system = system_,
                  .revision = revision_,
                  .running = [this] { return running_jobs_.load(); },
                  .restart = [this](bool now) { request_restart(now); },
                  .restart_pending =
                      [this] { return restart_.load() != Restart::None; },
                  .last_seen = [this] { return last_seen(); },
                  .executable = config_.executable}),
      dashboard_sha256_(std::move(dashboard_sha256)),
      shutdown_fd_(shutdown_fd),
      journal_events_(::inotify_init1(IN_NONBLOCK | IN_CLOEXEC)) {
  if (journal_events_.value < 0)
    throw std::runtime_error("cannot create journal event descriptor");
  private_directory(config_.root / "projects");
  private_directory(config_.root / "store");
  check_cgroups(config_.cgroup);
  check_namespace(config_.executable);
}

auto Daemon::capabilities(const std::string& instance) const
    -> R::CapabilitiesT {
  R::CapabilitiesT c;
  c.server_id = server_;
  c.instance_id = instance;
  c.native_system = system_;
  c.systems = {system_};
  const auto capacity = worker_capacity(config_.cgroup);
  c.cpu_capacity_millis = capacity.cpu_millis;
  c.memory_capacity_bytes = capacity.memory_bytes;
  c.resource_limits = !config_.cgroup.empty();
  c.max_jobs = settings_.max_jobs();
  c.label = settings_.saved().name;
  c.dashboard_port = dashboard_port_;
  c.dashboard_certificate_sha256 = dashboard_sha256_;
  c.active_jobs = active_jobs_.load();
  c.probe_life = probe_life_;
  c.worker_contract = kContract;
  c.revision = revision_;
  return c;
}

auto Daemon::project(const Sha256Hex& scope) -> std::shared_ptr<Journal> {
  std::lock_guard guard(project_mutex_);
  if (auto existing = projects_.find(scope); existing != projects_.end())
    return existing->second;
  auto journal =
      std::make_shared<Journal>(config_.root / "projects" / scope.view());
  const int watch = ::inotify_add_watch(journal_events_.value,
                                        (journal->root() / "locks").c_str(),
                                        IN_CLOSE_WRITE | IN_ONLYDIR);
  if (watch < 0)
    throw std::system_error(errno, std::generic_category(),
                            "cannot watch journal locks");
  journal_watches_.emplace(watch, journal);
  projects_.emplace(scope, journal);
  return journal;
}

auto Daemon::handle(R::RequestT& q, Fd& cache_relay) -> R::MessageT {
  if (q.body.type == R::RequestBody::NONE ||
      q.body.type == R::RequestBody::CatalogRequest)
    throw Error(R::ErrorCode::Invalid, "invalid remote request");
  if (q.project_scope.empty()) {
    if (q.body.type != R::RequestBody::ProbeRequest || !q.instance_id.empty())
      throw Error(R::ErrorCode::Rejected,
                  "host-authorized project scope required");
    return reply(capabilities());
  }
  const auto journal =
      project(require_sha256_hex(q.project_scope, "project scope"));
  if ((!q.instance_id.empty() && q.instance_id != journal->instance()) ||
      (q.body.type != R::RequestBody::ProbeRequest && q.instance_id.empty()))
    throw Error(R::ErrorCode::InstanceChanged,
                "project journal identity changed");
  if (q.body.type == R::RequestBody::ProbeRequest) {
    return reply(capabilities(journal->instance()));
  }
  const auto job = require_sha256_hex(q.job_id, "job ID");
  const auto with_log_status = [&](R::JobStatusT status) {
    std::error_code ec;
    status.log_truncated = std::filesystem::is_regular_file(
        journal->job_path(job) / "work/log-truncated", ec);
    return status;
  };
  const auto log_slice = [&](uint64_t offset, uint32_t limit) {
    auto range = journal->log(job, offset, std::min(limit, kLogChunkBytes),
                              q.core_life_id);
    return [offset, range = std::move(range)](R::JobStatusT status) {
      status.log_offset = offset;
      status.log_size = range.first;
      status.log_bytes.assign(range.second.begin(), range.second.end());
      return status;
    };
  };
  switch (q.body.type) {
    case R::RequestBody::PutBlobRequest: {
      const auto& chunk = *q.body.AsPutBlobRequest();
      const auto digest = require_sha256_hex(chunk.digest, "blob digest");
      journal->put(job, digest, chunk.total, chunk.offset, chunk.bytes,
                   q.core_life_id);
      return reply(R::AckT{});
    }
    case R::RequestBody::GetBlobRequest: {
      const auto& request = *q.body.AsGetBlobRequest();
      const auto digest = require_sha256_hex(request.digest, "blob digest");
      return reply(journal->get(job, digest, request.offset, request.limit,
                                q.core_life_id));
    }
    case R::RequestBody::SubmitRequest: {
      auto& request = *q.body.AsSubmitRequest();
      const auto& bytes = request.spec;
      if (!request.caches || !request.caches->push)
        throw Error(R::ErrorCode::Invalid, "missing job cache settings");
      const std::string_view data(reinterpret_cast<const char*>(bytes.data()),
                                  bytes.size());
      const auto spec = parse_spec(data);
      validate_log_limit(*spec);
      validate_secret_names(*spec);
      if (spec->system != system_)
        throw Error(R::ErrorCode::Rejected,
                    "job system is not supported by this worker");
      if (!spec->pid)
        throw Error(R::ErrorCode::Rejected,
                    "remote execution requires PID isolation");
      if (!spec->filesystem)
        throw Error(R::ErrorCode::Rejected,
                    "remote execution requires filesystem isolation");
      if (spec->cpu_millis > 256'000 ||
          spec->memory_bytes > (uint64_t{1} << 40) ||
          (spec->memory_bytes && spec->memory_bytes < (uint64_t{1} << 20)))
        throw Error(R::ErrorCode::Rejected, "invalid sandbox limits");
      const ExecutionResources limits{static_cast<uint32_t>(spec->cpu_millis),
                                      spec->memory_bytes};
      std::string admission_error;
      if (limits.limited() && config_.cgroup.empty())
        admission_error =
            "sandbox limits require a delegated cgroup v2 subtree";
      else if (limits.limited() &&
               !limits.fits(worker_capacity(config_.cgroup)))
        admission_error = "sandbox limits exceed worker capacity";
      std::lock_guard guard(channel_mutex_);
      const auto submitted =
          journal->submit(job, data, parse_input_blobs(*spec), q.core_life_id,
                          admission_error);
      const auto channel = job_key(*journal, job);
      if (submitted.state == R::JobState::Queued &&
          !cache_settings_.contains(channel)) {
        Fd invocation;
        if (request.caches->push->kind == R::CacheTargetKind::Own) {
          int pair[2];
          if (::socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, pair) != 0)
            throw std::runtime_error("cannot open binary cache relay");
          cache_relay.value = pair[0];
          invocation.value = pair[1];
        }
        cache_settings_.try_emplace(
            channel,
            PendingCache{std::move(request.caches), std::move(invocation)});
      }
      return reply(submitted.status());
    }
    case R::RequestBody::ViewSendRequest: {
      const auto record = journal->status(job, q.core_life_id);
      const auto channel = job_display(*journal, job);
      if (record.state != R::JobState::Running || !channel ||
          !channel->send(*q.body.AsViewSendRequest()))
        throw Error(R::ErrorCode::Rejected, "the Card cannot accept a view message");
      return reply(R::AckT{});
    }
    case R::RequestBody::StatusRequest: {
      auto status =
          with_log_status(journal->status(job, q.core_life_id).status());
      const auto& query = *q.body.AsStatusRequest();
      status =
          log_slice(query.log_offset, query.log_limit)(std::move(status));
      if (status.state == R::JobState::Queued) {
        std::lock_guard guard(channel_mutex_);
        status.cache_settings_wanted =
            !cache_settings_.contains(job_key(*journal, job));
      }
      if (status.state == R::JobState::Running) {
        std::error_code ec;
        if (const auto progress = remote::decode<R::JobProgress>(
                fs::read_file(journal->job_path(job) / "work" / kActivity)
                    .value_or(""))) {
          status.activity = progress->activity;
          status.activity_detail = progress->detail;
          status.building = progress->building;
          status.cpu_ms = progress->cpu_ms;
        }
        status.secrets_wanted = stdfs::exists(
            journal->job_path(job) / "work" / kSecretsWanted, ec);
        if (!stdfs::exists(journal->job_path(job) / "work/artifact-reply",
                           ec))
          status.artifact_wanted =
              fs::read_file(journal->job_path(job) / "work/artifact-wanted")
                  .value_or("");
      }
      if (const auto channel = job_display(*journal, job))
        channel->take(status, query);
      return reply(std::move(status));
    }
    case R::RequestBody::CancelRequest: {
      const auto& query = *q.body.AsCancelRequest();
      // Check the reader before cancelling; the slice may predate this
      // cancellation, and the next one continues from its end.
      std::function<R::JobStatusT(R::JobStatusT)> slice =
          [](R::JobStatusT status) { return status; };
      if (query.log_limit)
        slice = log_slice(query.log_offset, query.log_limit);
      const auto state = journal->cancel(job, query.fingerprint);
      if (state.state == R::JobState::Cancelling) notify_cancel(state);
      return reply(slice(with_log_status(state.status())));
    }
    case R::RequestBody::ReleaseRequest: {
      journal->release(job, q.body.AsReleaseRequest()->fingerprint);
      decltype(displays_)::node_type removed;
      {
        std::lock_guard guard(channel_mutex_);
        removed = displays_.extract(job_key(*journal, job));
      }
      return reply(R::AckT{});
    }
    case R::RequestBody::JobArtifactRequest:
      journal->deliver_artifact(job, *q.body.AsJobArtifactRequest(),
                                q.core_life_id);
      return reply(R::AckT{});
    case R::RequestBody::JobSecretsRequest:
      deliver_secrets(*journal, job, q.core_life_id,
                      *q.body.AsJobSecretsRequest());
      return reply(R::AckT{});
    default:
      throw Error(R::ErrorCode::Invalid, "invalid request body");
  }
}

auto Daemon::serve_stream(peer_tls::Stream& stream) -> void {
  {
    std::lock_guard guard(seen_mutex_);
    seen_[stream.peer_key()] = std::chrono::system_clock::now();
  }
  try {
    auto n = frame_length(stream.Read(4));
    auto bytes = stream.Read(n);
    auto m = decode(bytes);
    clear_secret(bytes);
    auto* q = m->payload.AsRequest();
    if (!q) throw Error(R::ErrorCode::Invalid, "expected a request");
    Fd cache_relay;
    auto response = encode(handle(*q, cache_relay));
    stream.Write(length_prefix(static_cast<uint32_t>(response.size())) +
                 response);
    if (cache_relay.value >= 0)
      relay_cache_files(cache_relay.value, shutdown_fd_, stream);
  } catch (const Error& e) {
    auto bytes = encode(failure(e.code, e.what()));
    stream.Write(length_prefix(static_cast<uint32_t>(bytes.size())) + bytes);
  }
}

auto Daemon::serve_dashboard(peer_tls::Stream& stream) -> void {
  dashboard_.serve(stream);
}

auto Daemon::listening(uint16_t port, uint16_t dashboard_port) -> void {
  dashboard_port_ = dashboard_port;
  dashboard_.listening(port, dashboard_port);
}

auto Daemon::last_seen()
    -> std::map<std::string, std::chrono::system_clock::time_point> {
  std::lock_guard guard(seen_mutex_);
  return seen_;
}

auto Daemon::request_restart(bool now) -> void {
  auto expected = Restart::None;
  if (!restart_.compare_exchange_strong(
          expected, now ? Restart::Now : Restart::AfterJobs) &&
      now)
    restart_.store(Restart::Now);
}

auto Daemon::restart_due() -> bool {
  const auto mode = restart_.load();
  if (mode == Restart::None) return false;
  if (mode == Restart::AfterJobs)
    return running_.empty() && handoffs_.empty();
  for (const auto& key : running_) cancel_for_restart(key.first);
  for (const auto& key : handoffs_) cancel_for_restart(key);
  return true;
}

auto Daemon::recover() -> void {
  for (const auto& entry :
       stdfs::directory_iterator(config_.root / "projects")) {
    const auto scope = Sha256Hex::parse(entry.path().filename().string());
    if (!scope) continue;
    const auto journal = project(*scope);
    for (const auto& job : journal->jobs()) refresh({journal, job});
  }
  dispatch();
}

auto Daemon::watch_events(std::vector<pollfd>& fds) const -> void {
  fds.push_back({journal_events_.value, POLLIN, 0});
  for (const auto& [_, process] : running_)
    fds.push_back({process.value, POLLIN, 0});
}

auto Daemon::tick(std::span<const pollfd> events) -> void {
  {
    // Destruction joins the channel threads. Keep references until the map
    // mutex is free so other requests can still find their channels.
    std::vector<std::shared_ptr<JobDisplay>> expired;
    std::lock_guard guard(channel_mutex_);
    std::erase_if(displays_, [&](const auto& item) {
      if (!item.second->expired()) return false;
      expired.push_back(item.second);
      return true;
    });
  }
  while (::waitpid(-1, nullptr, WNOHANG) > 0) {
  }
  // The timeout also covers a lock-close notification arriving just
  // before the kernel releases its flock. Only unresolved handoffs retry.
  // Stable supervisors have pidfds, including across listener restarts.
  std::set<Job> dirty;
  dirty.swap(handoffs_);
  size_t index = 1;
  for (auto it = running_.begin(); it != running_.end();) {
    if (events[index++].revents) {
      dirty.insert(it->first);
      it = running_.erase(it);
    } else {
      ++it;
    }
  }
  if (events.front().revents && journal_changes(dirty)) {
    // If the kernel dropped notifications, rebuild from disk before using
    // the queue. Watches are already in place for subsequent changes.
    recover();
    dirty.clear();
  }
  for (const auto& job : dirty) refresh(job);
  dispatch();
}

auto Daemon::journal_changes(std::set<Job>& dirty) -> bool {
  alignas(inotify_event) char bytes[4096];
  bool overflow = false;
  for (;;) {
    const auto size = ::read(journal_events_.value, bytes, sizeof(bytes));
    if (size < 0 && errno == EINTR) continue;
    if (size < 0 && errno == EAGAIN) return overflow;
    if (size <= 0) throw std::runtime_error("cannot read journal events");
    for (size_t offset = 0; offset < static_cast<size_t>(size);) {
      const auto& event =
          *reinterpret_cast<const inotify_event*>(bytes + offset);
      offset += sizeof(event) + event.len;
      if (event.mask & IN_Q_OVERFLOW) overflow = true;
      // Supervisor lock closures wake the poll for handoffs that are
      // already dirty. Only journal lock names add a new job to the set.
      if (!(event.mask & IN_CLOSE_WRITE) || !event.len) continue;
      const auto job = Sha256Hex::parse(event.name);
      if (!job) continue;
      std::lock_guard guard(project_mutex_);
      if (const auto found = journal_watches_.find(event.wd);
          found != journal_watches_.end())
        dirty.emplace(found->second, *job);
    }
  }
}

auto Daemon::refresh(const Job& key) -> void {
  if (running_.contains(key)) return;
  const auto& [p, job] = key;
  try {
    const auto lock = supervisor_lock(*p, job);
    const bool acquired = try_supervisor_lock(lock);
    const auto state = p->status(job);
    if (!acquired) {
      // A terminal record can still have a supervisor doing its last
      // writes. Its slot is occupied until the process exits.
      auto process = supervisor_process(state);
      if (process.value >= 0)
        running_.emplace(key, std::move(process));
      else
        handoffs_.insert(key);
      queued_.erase(key);
      return;
    }
    handoffs_.erase(key);
    close_secret_channel(*p, job);
    if (state.state == R::JobState::Queued) {
      if (!queued_.contains(key)) {
        const auto submitted =
            stdfs::last_write_time(p->job_path(job) / "spec.fb");
        queued_.emplace(key, submitted);
      }
      return;
    }
    {
      std::lock_guard guard(channel_mutex_);
      cache_settings_.erase(job_key(*p, job));
    }
    queued_.erase(key);
    if (state.state == R::JobState::Running ||
        state.state == R::JobState::Cancelling) {
      remove_card_cgroup(cgroup_path(config_.cgroup, *p, job));
      p->finish(job, R::JobState::Interrupted, {},
                "execution supervisor ended without recording a result");
    } else if (terminal(state.state)) {
      remove_card_cgroup(cgroup_path(config_.cgroup, *p, job));
      if (state.state == R::JobState::Released) p->clean_released(job);
    }
  } catch (const std::exception& e) {
    queued_.erase(key);
    log("cannot recover job " + p->job_path(job).string() + ": " + e.what());
  }
}

auto Daemon::cancel_for_restart(const Job& key) -> void {
  const auto& [p, job] = key;
  try {
    const auto record = p->status(job);
    if (record.state != R::JobState::Running &&
        record.state != R::JobState::Queued)
      return;
    const auto state = p->cancel(job, record.fingerprint);
    if (state.state == R::JobState::Cancelling) notify_cancel(state);
  } catch (const std::exception& e) {
    log("cannot cancel job " + p->job_path(job).string() +
        " for the restart: " + e.what());
  }
}

auto Daemon::dispatch() -> void {
  const auto occupied = [&] { return running_.size() + handoffs_.size(); };
  // A pending restart starts no further job; queued jobs wait for the
  // listener that follows.
  while (!queued_.empty() && occupied() < settings_.max_jobs() && !stopping &&
         restart_.load() == Restart::None) {
    auto next = queued_.end();
    {
      std::lock_guard guard(channel_mutex_);
      for (auto it = queued_.begin(); it != queued_.end(); ++it) {
        const auto& [project, job] = it->first;
        if (cache_settings_.contains(job_key(*project, job)) &&
            (next == queued_.end() || it->second < next->second))
          next = it;
      }
    }
    if (next == queued_.end()) break;
    auto pending = queued_.extract(next);
    const auto& [p, job] = pending.key();
    try {
      // Keep the writable lock description in the supervisor so its
      // closure also wakes the listener during the identity handoff.
      const auto lock = supervisor_lock(*p, job, true);
      if (!try_supervisor_lock(lock)) {
        refresh(pending.key());
        continue;
      }
      // A crash after claiming but before spawning leaves an interrupted
      // job, so the same invocation cannot run twice.
      if (!p->claim(job, 0, 0, {})) continue;
      const auto pid = spawn(*p, job, lock.value);
      if (pid < 0) {
        close_secret_channel(*p, job);
        p->finish(job, R::JobState::Failed, {}, "supervisor launch failed");
      } else {
        auto process = process_fd(pid);
        if (process.value >= 0)
          running_.emplace(pending.key(), std::move(process));
        else
          handoffs_.insert(pending.key());
      }
    } catch (const std::exception& e) {
      log("cannot claim job " + p->job_path(job).string() + ": " + e.what());
    }
  }
  active_jobs_.store(static_cast<uint32_t>(occupied() + queued_.size()));
  running_jobs_.store(static_cast<uint32_t>(occupied()));
}

auto Daemon::job_key(const Journal& journal, const Sha256Hex& job)
    -> std::string {
  return journal.root().string() + '\n' + std::string(job.view());
}

auto Daemon::job_display(const Journal& journal, const Sha256Hex& job)
    -> std::shared_ptr<JobDisplay> {
  std::lock_guard guard(channel_mutex_);
  const auto found = displays_.find(job_key(journal, job));
  return found == displays_.end() ? nullptr : found->second;
}

auto Daemon::close_secret_channel(const Journal& journal, const Sha256Hex& job)
    -> void {
  std::lock_guard guard(channel_mutex_);
  secret_channels_.erase(job_key(journal, job));
}

auto Daemon::deliver_secrets(const Journal& journal, const Sha256Hex& job,
                             const std::string& core,
                             R::JobSecretsRequestT& body) -> void {
  const auto state = journal.status(job, core);
  if (state.fingerprint != body.fingerprint)
    throw Error(R::ErrorCode::Rejected,
                "Card secrets were sent for a different job");
  std::error_code ec;
  if (state.state != R::JobState::Running ||
      !stdfs::exists(journal.job_path(job) / "work" / kSecretsWanted, ec))
    throw Error(R::ErrorCode::Rejected,
                "the job is not waiting for its Card secrets");
  const auto spec = parse_spec(journal.spec(job));
  std::vector<std::string> wanted = spec->secrets, given;
  for (const auto& secret : body.secrets) given.push_back(secret->name);
  std::ranges::sort(wanted);
  std::ranges::sort(given);
  if (wanted != given)
    throw Error(R::ErrorCode::Rejected,
                "Card secrets do not match the names the job declares");
  std::shared_ptr<Fd> channel;
  {
    std::lock_guard guard(channel_mutex_);
    const auto found = secret_channels_.find(job_key(journal, job));
    if (found != secret_channels_.end()) {
      channel = std::move(found->second);
      secret_channels_.erase(found);
    }
  }
  if (!channel)
    throw Error(R::ErrorCode::Rejected,
                "the remote worker restarted after the job started, so its "
                "Card secrets can no longer reach it");
  R::CardSecretsT secrets;
  secrets.secrets = std::move(body.secrets);
  auto bytes = encode(reply(std::move(secrets)));
  auto frame = length_prefix(static_cast<uint32_t>(bytes.size())) + bytes;
  clear_secret(bytes);
  size_t written = 0;
  using Clock = std::chrono::steady_clock;
  const auto deadline = Clock::now() + std::chrono::seconds(10);
  while (written < frame.size()) {
    const auto remaining = deadline - Clock::now();
    if (remaining <= Clock::duration::zero()) break;
    pollfd ready[]{{channel->value, POLLOUT, 0}, {shutdown_fd_, POLLIN, 0}};
    const auto timeout =
        std::chrono::ceil<std::chrono::milliseconds>(remaining);
    const int polled = ::poll(ready, 2, static_cast<int>(timeout.count()));
    if (polled < 0 && errno == EINTR) continue;
    if (polled <= 0 || ready[1].revents || !(ready[0].revents & POLLOUT))
      break;
    const auto n = ::write(channel->value, frame.data() + written,
                           frame.size() - written);
    if (n < 0 && (errno == EINTR || errno == EAGAIN)) continue;
    if (n <= 0) break;
    written += static_cast<size_t>(n);
  }
  const bool complete = written == frame.size();
  clear_secret(frame);
  if (!complete)
    throw Error(R::ErrorCode::Rejected,
                "the job's invocation no longer reads its Card secrets");
}

auto Daemon::spawn(Journal& p, const Sha256Hex& job, int lock) -> pid_t {
  decltype(cache_settings_)::node_type configuration;
  {
    std::lock_guard guard(channel_mutex_);
    configuration = cache_settings_.extract(job_key(p, job));
  }
  if (configuration.empty()) return -1;
  auto& config = configuration.mapped();
  // The worker's own pull caches follow the host's, for jobs that start
  // from now on. Nix parallelism is the one this listener started with.
  for (const auto& cache : settings_.saved().pull_caches) {
    auto& pulls = config.settings->pull;
    if (std::ranges::any_of(pulls, [&](const auto& pull) {
          return pull->endpoint == cache->url;
        }))
      continue;
    auto pull = std::make_unique<R::CachePullSettingsT>();
    pull->endpoint = cache->url;
    pull->public_key = cache->public_key;
    pulls.push_back(std::move(pull));
  }
  const auto& own = settings_.started();
  const auto setting = [](uint32_t value) {
    return value ? std::to_string(value) : std::string();
  };
  Fd cache_file(::memfd_create("tsugumi-cache-settings",
                               MFD_CLOEXEC | MFD_ALLOW_SEALING));
  if (cache_file.value < 0) return -1;
  auto bytes = encode(reply(std::move(*config.settings)));
  const auto write_settings = [&] {
    size_t offset = 0;
    while (offset < bytes.size()) {
      const auto written = ::write(cache_file.value, bytes.data() + offset,
                                   bytes.size() - offset);
      if (written < 0 && errno == EINTR) continue;
      if (written <= 0) return false;
      offset += static_cast<size_t>(written);
    }
    return ::lseek(cache_file.value, 0, SEEK_SET) == 0 &&
           ::fcntl(
               cache_file.value, F_ADD_SEALS,
               F_SEAL_WRITE | F_SEAL_GROW | F_SEAL_SHRINK | F_SEAL_SEAL) == 0;
  };
  const auto cache_written = write_settings();
  clear_secret(bytes);
  if (!cache_written) return -1;
  Fd cache_adapter(::fcntl(cache_file.value, F_DUPFD_CLOEXEC, 10));
  if (cache_adapter.value < 0) return -1;
  Fd relay_adapter;
  if (config.relay.value >= 0) {
    relay_adapter.value = ::fcntl(config.relay.value, F_DUPFD_CLOEXEC, 10);
    if (relay_adapter.value < 0) return -1;
  }
  // A job with Card secrets gets a pipe whose write end only this listener
  // holds; its invocation reads the values from it just before the Card's
  // process starts.
  std::shared_ptr<Fd> channel;
  Fd channel_reader;
  try {
    if (!parse_spec(p.spec(job))->secrets.empty()) {
      int ends[2];
      if (::pipe2(ends, O_CLOEXEC) != 0) return -1;
      Fd writer(ends[1]);
      Fd reader(ends[0]);
      if (::fcntl(writer.value, F_SETFL, O_NONBLOCK) != 0) return -1;
      channel = std::make_shared<Fd>(std::move(writer));
      // Above the descriptors the supervisor's file actions assign.
      channel_reader.value = ::fcntl(reader.value, F_DUPFD_CLOEXEC, 10);
      if (channel_reader.value < 0) return -1;
    }
  } catch (const std::exception&) {
    return -1;
  }
  int pair[2];
  if (::socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, pair) != 0)
    return -1;
  Fd listener_display(pair[0]), job_display(pair[1]);
  Fd adapter_display(::fcntl(job_display.value, F_DUPFD_CLOEXEC, 10));
  if (adapter_display.value < 0) return -1;
  std::shared_ptr<JobDisplay> display;
  try {
    display = std::make_shared<JobDisplay>(std::move(listener_display));
  } catch (const std::exception&) {
    return -1;
  }
  posix_spawn_file_actions_t actions;
  posix_spawn_file_actions_init(&actions);
  posix_spawn_file_actions_adddup2(&actions, lock, 5);
  posix_spawn_file_actions_adddup2(&actions, cache_adapter.value,
                                   kCacheSettingsFd);
  if (relay_adapter.value >= 0)
    posix_spawn_file_actions_adddup2(&actions, relay_adapter.value,
                                     kCacheRelayFd);
  posix_spawn_file_actions_adddup2(&actions, adapter_display.value,
                                   kDisplayChannelFd);
  if (channel)
    posix_spawn_file_actions_adddup2(&actions, channel_reader.value,
                                     kSecretChannelFd);
  posix_spawn_file_actions_addopen(&actions, 0, "/dev/null", O_RDONLY, 0);
  posix_spawn_file_actions_addopen(
      &actions, 1, (p.job_path(job) / "supervisor.log").c_str(),
      O_WRONLY | O_CREAT | O_APPEND, 0600);
  posix_spawn_file_actions_adddup2(&actions, 1, 2);
  posix_spawnattr_t attr;
  posix_spawnattr_init(&attr);
  posix_spawnattr_setflags(&attr, POSIX_SPAWN_SETSID);
  std::vector<std::string> args{config_.executable,
                                "--supervise",
                                p.root().string(),
                                std::string(job.view()),
                                "5",
                                (config_.root / "store").string(),
                                config_.cgroup.string(),
                                setting(own.nix_max_jobs),
                                setting(own.nix_cores)};
  std::vector<char*> argv;
  for (auto& arg : args) argv.push_back(arg.data());
  argv.push_back(nullptr);
  pid_t pid = -1;
  const int rc =
      ::posix_spawn(&pid, argv[0], &actions, &attr, argv.data(), environ);
  posix_spawn_file_actions_destroy(&actions);
  posix_spawnattr_destroy(&attr);
  if (rc == 0) {
    std::lock_guard guard(channel_mutex_);
    const auto key = job_key(p, job);
    if (channel) secret_channels_[key] = std::move(channel);
    std::swap(displays_[key], display);
  }
  return rc == 0 ? pid : -1;
}

}  // namespace tsugumi::workerd
