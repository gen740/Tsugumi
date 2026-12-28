// The listener's job service: the host's requests, the journals of its
// projects, the job queue and the supervisors it starts.
#pragma once

#include <poll.h>
#include <signal.h>
#include <sys/types.h>

#include <atomic>
#include <chrono>
#include <cstdint>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <span>
#include <string>
#include <utility>
#include <vector>

#include "dashboard.hh"
#include "tsugumi/util/fd.hh"
#include "job_display.hh"
#include "journal.hh"
#include "tsugumi/rpc/peer_tls.hh"
#include "tsugumi/util/crypto.hh"
#include "tsugumi/util/sha256_hex.hh"
#include "tsugumi/workerd/prefetch.hh"
#include "tsugumi/workerd/protocol.hh"
#include "worker_settings.hh"

namespace tsugumi::workerd {

// How this listener was started.
struct Config {
  stdfs::path root;
  stdfs::path unix_socket;
  bool print_key = false;
  stdfs::path cgroup;
  std::string executable;
  // The command line, to start again with on a restart from the dashboard.
  std::vector<std::string> arguments;
};
// The source revision this worker was built from. The flake's package sets
// it in the wrapper; a build that does not say reports none.
auto build_revision() -> std::string;
// A restart the dashboard asked for.
enum class Restart { None, AfterJobs, Now };
// Set on SIGTERM and SIGINT: the listener stops and no further job starts.
extern volatile sig_atomic_t stopping;

// Shared by the connection threads and the main thread; the main thread
// alone runs recover, watch_events, tick and restart_due.
class Daemon {
 public:
  Daemon(Config config, WorkerSettings& settings, std::string dashboard_sha256,
         int shutdown_fd);
  // What a probe reports; `instance` is the project journal's identity.
  auto capabilities(const std::string& instance = {}) const -> R::CapabilitiesT;
  // The journal of one project scope, opened and watched on first use.
  auto project(const Sha256Hex& scope) -> std::shared_ptr<Journal>;
  // Answers one host request. A submission whose job uses the host's own
  // binary cache sets `cache_relay` to the listener's end of its relay.
  auto handle(R::RequestT& q, Fd& cache_relay) -> R::MessageT;
  // One authenticated host connection: a request, then any cache relay.
  auto serve_stream(peer_tls::Stream& stream) -> void;
  auto serve_dashboard(peer_tls::Stream& stream) -> void;
  // Called once the listeners are bound, before any connection is served.
  auto listening(uint16_t port, uint16_t dashboard_port) -> void;
  auto last_seen()
      -> std::map<std::string, std::chrono::system_clock::time_point>;
  auto request_restart(bool now) -> void;
  // On the main thread: whether the listener should start again now. A
  // restart "now" first cancels the running jobs, as a host's cancel would.
  auto restart_due() -> bool;
  // Rebuilds the queue and running set from the journals on disk.
  auto recover() -> void;
  // Adds the journal events and running supervisors to the main poll, and
  // handles what woke it: `events` are the descriptors watch_events added.
  auto watch_events(std::vector<pollfd>& fds) const -> void;
  auto tick(std::span<const pollfd> events) -> void;

 private:
  using Job = std::pair<std::shared_ptr<Journal>, Sha256Hex>;
  auto journal_changes(std::set<Job>& dirty) -> bool;
  auto refresh(const Job& key) -> void;
  auto cancel_for_restart(const Job& key) -> void;
  auto dispatch() -> void;
  static auto job_key(const Journal& journal, const Sha256Hex& job)
      -> std::string;
  auto job_display(const Journal& journal, const Sha256Hex& job)
      -> std::shared_ptr<JobDisplay>;
  auto close_secret_channel(const Journal& journal, const Sha256Hex& job)
      -> void;
  // Writes a running job's Card secrets into the pipe its invocation reads,
  // once, and closes it. Only this listener life holds the pipe: after a
  // restart the invocation reads end of file and fails, and nothing resends.
  auto deliver_secrets(const Journal& journal, const Sha256Hex& job,
                       const std::string& core, R::JobSecretsRequestT& body)
      -> void;
  auto spawn(Journal& p, const Sha256Hex& job, int lock) -> pid_t;
  Config config_;
  PrefetchQueue prefetch_{PrefetchQueue::private_store(config_.root / "store")};
  std::string server_;
  std::string revision_;
  WorkerSettings& settings_;
  std::string system_;
  Dashboard dashboard_;
  std::string dashboard_sha256_;
  uint16_t dashboard_port_ = 0;
  std::atomic<Restart> restart_{Restart::None};
  std::atomic<uint32_t> running_jobs_{0};
  std::mutex seen_mutex_;
  std::map<std::string, std::chrono::system_clock::time_point> seen_;
  int shutdown_fd_;
  Fd journal_events_;
  std::map<Job, Fd> running_;
  std::set<Job> handoffs_;
  std::map<Job, stdfs::file_time_type> queued_;
  const std::string probe_life_ = crypto::random_token(32);
  std::atomic<uint32_t> active_jobs_{0};
  std::mutex project_mutex_;
  std::map<Sha256Hex, std::shared_ptr<Journal>> projects_;
  std::map<int, std::shared_ptr<Journal>> journal_watches_;
  // Guards the per-job maps below, keyed by job_key.
  std::mutex channel_mutex_;
  // Write ends of the Card secret pipes of running jobs, by journal and job.
  std::map<std::string, std::shared_ptr<Fd>> secret_channels_;
  std::map<std::string, std::shared_ptr<JobDisplay>> displays_;
  struct PendingCache {
    std::unique_ptr<R::CacheSettingsT> settings;
    Fd relay;
  };
  std::map<std::string, PendingCache> cache_settings_;
};

}  // namespace tsugumi::workerd
