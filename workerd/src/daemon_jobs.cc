// The listener's job queue: recovering jobs from the journals, dispatching
// queued jobs to supervisors it starts, and restarts.
#include <fcntl.h>
#include <spawn.h>
#include <sys/inotify.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <unistd.h>

#include <algorithm>
#include <cerrno>
#include <filesystem>
#include <stdexcept>

#include "daemon.hh"
#include "remote_log.hh"
#include "supervisor.hh"
#include "tsugumi/workerd/frame.hh"
#include "tsugumi/workerd/invocation.hh"
#include "tsugumi/workerd/worker_proc.hh"

extern char** environ;

namespace tsugumi::workerd {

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
  posix_spawn_file_actions_adddup2(&actions, lock, kSupervisorLockFd);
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
                                std::to_string(kSupervisorLockFd),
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
