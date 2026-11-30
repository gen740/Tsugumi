// Native workers share the host store; their outputs are realised before spawn.
// The project's Card workers: resident ones that serve one Card within one
// run, and standby ones started ahead for Cards that take a fresh worker per
// call. Nothing a run's calls left in a worker reaches another run.
#pragma once

#include <chrono>
#include <condition_variable>
#include <deque>
#include <filesystem>
#include <future>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <string>
#include <thread>
#include <vector>

#include "tsugumi/workerd/worker_proc.hh"

namespace tsugumi {

struct WorkerLimits {
  uint64_t max_rss_bytes = 2ull << 30;  // larger standby workers end
  size_t max_standby = 32;              // idle and pending fresh workers
};

class WorkerPool {
 public:
  WorkerPool(std::filesystem::path scratch_root, WorkerLimits limits = {},
             size_t starters = 0);
  ~WorkerPool();  // ends every worker (the project stops)

  struct Lease {
    std::unique_ptr<WorkerProc> worker;
    bool reused = false;   // a resident worker that served an earlier call
    std::string replaced;  // why previously held state was lost
    uint64_t generation = 0;
  };

  // A worker for `card` in `run` running `key` (build and execution
  // conditions; the spawn spec without its scratch folder): lease the run's
  // idle resident worker of the Card only when reuse is enabled. Otherwise
  // take a fresh standby or start one. Residents of this Card in this run end
  // when reuse is disabled or the key changes. Runs never share a resident.
  // A call outside any run (empty `run`, a worker probe) gets a fresh worker
  // and starts no standby.
  Lease acquire(const std::string& run, const std::string& card,
                const std::string& key, const WorkerSpawn& spawn, bool reuse);
  // Retain only successful living residents; remember why a bad call ended
  // its worker so the run's next acquisition can report fresh state.
  void release(const std::string& run, const std::string& card,
               uint64_t generation, std::unique_ptr<WorkerProc> worker,
               bool keep, const std::string& reason = {});
  // Retires every implementation of the Card in every run. An outstanding
  // lease can complete, but may not return its version to the pool.
  auto invalidate(const std::string& card, const std::string& reason) -> void;
  // The run has ended: its residents end with their working directories, and
  // an outstanding lease of the run may not return its worker.
  auto end_run(const std::string& run) -> void;
  void clear();

 private:
  // A worker's place within one run: (run, card) for a resident, the Card
  // with its implementation; (run, key) for a standby worker.
  using Slot = std::pair<std::string, std::string>;
  struct Idle {
    std::string run;
    std::string card;
    std::string key;
    std::unique_ptr<WorkerProc> worker;
  };
  std::unique_ptr<WorkerProc> spawn(WorkerSpawn spawn);
  void refill(const Slot& key, WorkerSpawn spawn);
  void reaper();
  auto start_foreground_workers(std::unique_lock<std::mutex>& lock) -> void;
  auto stop_threads() -> void;

  std::filesystem::path root_;
  WorkerLimits limits_;
  std::mutex mu_;
  std::condition_variable cv_;
  std::vector<Idle> resident_;
  std::map<Slot, std::string>
      resident_keys_;  // also remembers workers that died during a call
  std::map<Slot, std::string> resident_replacements_;
  std::map<Slot, uint64_t> active_residents_;
  uint64_t lease_sequence_ = 0;
  uint64_t standby_epoch_ = 0;
  std::set<std::string> live_runs_;  // runs that have not ended
  std::map<Slot, Idle> standby_;      // one per run and key
  std::map<Slot, bool> refilling_;
  std::deque<std::pair<Slot, WorkerSpawn>>
      pending_;  // standby workers to start
  std::deque<std::packaged_task<std::unique_ptr<WorkerProc>()>>
      spawns_;  // workers a call waits for
  uint64_t seq_ = 0;
  bool stopping_ = false;
  std::vector<std::thread> starters_;
  std::thread reaper_;  // starts standby workers, ends dead or oversized ones
};

}  // namespace tsugumi
