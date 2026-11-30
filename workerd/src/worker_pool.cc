#include "tsugumi/workerd/worker_pool.hh"

#include <algorithm>
#include <future>

#include "tsugumi/util/log.hh"

namespace tsugumi {

namespace stdfs = std::filesystem;

WorkerPool::WorkerPool(stdfs::path scratch_root, WorkerLimits limits,
                       size_t starters)
    : root_(std::move(scratch_root)), limits_(limits) {
  std::error_code ec;
  stdfs::remove_all(root_, ec);  // left by an earlier tsugumid of this project
  try {
    starters_.reserve(starters);
    for (size_t i = 0; i < starters; ++i) {
      starters_.emplace_back([this] {
        std::unique_lock lock(mu_);
        while (!stopping_) {
          cv_.wait(lock, [&] { return stopping_ || !spawns_.empty(); });
          start_foreground_workers(lock);
        }
      });
    }
    reaper_ = std::thread([this] { reaper(); });
  } catch (...) {
    stop_threads();
    throw;
  }
}

WorkerPool::~WorkerPool() {
  stop_threads();
  spawns_.clear();  // anyone still waiting gets broken_promise
  clear();
  std::error_code ec;
  stdfs::remove_all(root_, ec);
}

auto WorkerPool::stop_threads() -> void {
  {
    std::lock_guard<std::mutex> l(mu_);
    stopping_ = true;
  }
  cv_.notify_all();
  if (reaper_.joinable()) reaper_.join();
  for (auto& starter : starters_) starter.join();
}

// Workers are started on the pool's own threads: bubblewrap's
// --die-with-parent ends a worker when the *thread* that started it ends, and
// a run's lanes end before the run hands its residents back.
std::unique_ptr<WorkerProc> WorkerPool::spawn(WorkerSpawn sp) {
  {
    std::lock_guard<std::mutex> l(mu_);
    stdfs::create_directories(root_);
    stdfs::permissions(root_, stdfs::perms::owner_all);
    sp.scratch = (root_ / ("w" + std::to_string(++seq_))).string();
  }
  if (std::this_thread::get_id() == reaper_.get_id())
    return std::make_unique<WorkerProc>(sp);
  std::packaged_task<std::unique_ptr<WorkerProc>()> task(
      [sp] { return std::make_unique<WorkerProc>(sp); });
  auto result = task.get_future();
  {
    std::lock_guard<std::mutex> l(mu_);
    if (stopping_)
      throw Failed(FailureKind::worker_failed, "the project is stopping");
    spawns_.push_back(std::move(task));
  }
  cv_.notify_all();
  return result.get();
}

WorkerPool::Lease WorkerPool::acquire(const std::string& run,
                                      const std::string& card,
                                      const std::string& key,
                                      const WorkerSpawn& sp, bool reuse) {
  // Standby workers are started ahead for one run too: a worker started
  // while a run executes ends with that run, whether it served a call or not.
  const Slot standby_key{run, key};
  const Slot slot{run, card};
  Lease lease;
  std::vector<std::unique_ptr<WorkerProc>> ended;
  {
    std::lock_guard<std::mutex> l(mu_);
    if (reuse && run.empty())
      throw Failed(FailureKind::worker_failed,
                   "a resident worker serves calls of one run");
    if (!run.empty()) live_runs_.insert(run);
    if (reuse) {
      if (active_residents_.contains(slot))
        throw Failed(FailureKind::busy,
                     "the Card's resident is already in use");
      lease.generation = ++lease_sequence_;
      active_residents_[slot] = lease.generation;
      if (auto previous = resident_keys_.find(slot);
          previous != resident_keys_.end()) {
        lease.replaced = previous->second == key
                             ? "the resident worker died"
                             : "the Card definition changed";
      }
      if (auto reason = resident_replacements_.find(slot);
          reason != resident_replacements_.end()) {
        if (lease.replaced.empty() ||
            lease.replaced == "the resident worker died")
          lease.replaced = reason->second;
        resident_replacements_.erase(reason);
      }
      resident_keys_[slot] = key;
    } else {
      resident_keys_.erase(slot);
      resident_replacements_.erase(slot);
    }
    for (auto it = resident_.begin(); it != resident_.end();) {
      if (it->run != run || it->card != card) {
        ++it;
        continue;
      }
      if (reuse && it->key == key && it->worker->alive() && !lease.worker) {
        lease.worker = std::move(it->worker);
        lease.reused = true;
        lease.replaced.clear();
      } else if (!reuse || it->key != key || !it->worker->alive()) {
        // Reuse was disabled, the build changed, or the worker died idle.
        ended.push_back(std::move(it->worker));
      } else {
        ++it;
        continue;
      }
      it = resident_.erase(it);
    }
    if (!lease.worker && !reuse) {
      if (auto it = standby_.find(standby_key); it != standby_.end()) {
        if (it->second.worker->alive())
          lease.worker = std::move(it->second.worker);
        else
          ended.push_back(std::move(it->second.worker));
        standby_.erase(it);
      }
    }
  }
  ended.clear();  // outside the lock: ending a worker waits for it
  if (!lease.worker) {
    try {
      lease.worker = spawn(sp);
    } catch (...) {
      if (lease.generation) {
        std::lock_guard guard(mu_);
        active_residents_.erase(slot);
      }
      throw;
    }
  }
  // A call outside any run (a worker probe) leaves no standby behind.
  if (!reuse && !sp.secrets && !run.empty()) refill(standby_key, sp);
  return lease;
}

void WorkerPool::release(const std::string& run, const std::string& card,
                         uint64_t generation,
                         std::unique_ptr<WorkerProc> worker, bool keep,
                         const std::string& reason) {
  if (!worker || !generation) return;
  worker->set_logs(nullptr);
  const Slot slot{run, card};
  std::lock_guard guard(mu_);
  const auto active = active_residents_.find(slot);
  if (active == active_residents_.end() || active->second != generation) return;
  active_residents_.erase(active);
  const auto key = resident_keys_.find(slot);
  // Invalidation retired this version while the worker was on loan.
  if (key == resident_keys_.end()) return;
  if (keep && worker->alive()) {
    resident_.push_back({run, card, key->second, std::move(worker)});
  } else if (!reason.empty()) {
    resident_replacements_[slot] = reason;
  }
}

auto WorkerPool::invalidate(const std::string& card, const std::string& reason)
    -> void {
  const auto prefix = card + "|";
  const auto belongs = [&](const std::string& id) {
    return id == card || id.starts_with(prefix);
  };
  std::vector<std::unique_ptr<WorkerProc>> ended;
  std::lock_guard guard(mu_);
  for (auto it = resident_keys_.begin(); it != resident_keys_.end();) {
    if (!belongs(it->first.second)) {
      ++it;
      continue;
    }
    resident_replacements_[it->first] = reason;
    it = resident_keys_.erase(it);
  }
  std::erase_if(resident_, [&](Idle& idle) {
    if (!belongs(idle.card)) return false;
    ended.push_back(std::move(idle.worker));
    return true;
  });
}

auto WorkerPool::end_run(const std::string& run) -> void {
  std::vector<std::unique_ptr<WorkerProc>> ended;
  std::lock_guard guard(mu_);
  const auto of_run = [&](const auto& entry) {
    return entry.first.first == run;
  };
  std::erase_if(resident_keys_, of_run);
  std::erase_if(resident_replacements_, of_run);
  // A lease still out returns its worker to nobody (release finds no slot).
  std::erase_if(active_residents_, of_run);
  std::erase_if(resident_, [&](Idle& idle) {
    if (idle.run != run) return false;
    ended.push_back(std::move(idle.worker));
    return true;
  });
  // Standby workers started ahead for the run end with it as well; one being
  // started now is discarded when it arrives (the run is no longer live).
  live_runs_.erase(run);
  std::erase_if(standby_, [&](auto& entry) {
    if (!of_run(entry)) return false;
    ended.push_back(std::move(entry.second.worker));
    return true;
  });
  std::erase_if(refilling_, of_run);
  std::erase_if(pending_, of_run);
}

void WorkerPool::refill(const Slot& key, WorkerSpawn sp) {
  {
    std::lock_guard<std::mutex> l(mu_);
    if (stopping_ || standby_.contains(key) || refilling_.contains(key) ||
        standby_.size() + refilling_.size() >= limits_.max_standby)
      return;
    refilling_[key] = true;
    pending_.emplace_back(key, std::move(sp));
  }
  cv_.notify_all();
}

void WorkerPool::clear() {
  std::vector<std::unique_ptr<WorkerProc>> ended;
  std::lock_guard guard(mu_);
  for (auto& r : resident_) ended.push_back(std::move(r.worker));
  resident_.clear();
  resident_keys_.clear();
  resident_replacements_.clear();
  active_residents_.clear();
  for (auto& [_, standby] : standby_)
    ended.push_back(std::move(standby.worker));
  standby_.clear();
  ++standby_epoch_;
  pending_.clear();
  refilling_.clear();
}

auto WorkerPool::start_foreground_workers(std::unique_lock<std::mutex>& lock)
    -> void {
  while (!stopping_ && !spawns_.empty()) {
    auto task = std::move(spawns_.front());
    spawns_.pop_front();
    if (spawns_.empty()) cv_.notify_all();  // let the standby reaper resume
    lock.unlock();
    task();
    lock.lock();
  }
}

void WorkerPool::reaper() {
  std::unique_lock<std::mutex> l(mu_);
  while (!stopping_) {
    cv_.wait_for(l, std::chrono::seconds(30), [&] {
      return stopping_ || (!pending_.empty() && spawns_.empty()) ||
             (starters_.empty() && !spawns_.empty());
    });
    if (stopping_) break;
    // Workers a call waits for come first.
    if (starters_.empty()) start_foreground_workers(l);
    // Standby workers, one at a time (spawned outside the lock).
    while (!pending_.empty() && !stopping_ && spawns_.empty()) {
      auto [key, sp] = std::move(pending_.front());
      pending_.pop_front();
      const auto epoch = standby_epoch_;
      l.unlock();
      std::unique_ptr<WorkerProc> w;
      try {
        w = spawn(sp);
      } catch (const std::exception& e) {
        log::warn(std::string("cannot start a standby worker: ") + e.what());
      }
      l.lock();
      if (epoch == standby_epoch_) refilling_.erase(key);
      if (w && epoch == standby_epoch_ && !stopping_ &&
          live_runs_.contains(key.first) && !standby_.count(key))
        standby_[key] = {key.first, "", key.second, std::move(w)};
      else if (w) {
        l.unlock();
        w.reset();
        l.lock();
      }
    }
    // Release dead workers and bound retained standby memory.
    std::vector<std::unique_ptr<WorkerProc>> ended;
    for (auto it = standby_.begin(); it != standby_.end();)
      if (auto rss = it->second.worker->rss_bytes();
          !it->second.worker->alive() ||
          (rss && *rss > limits_.max_rss_bytes)) {
        ended.push_back(std::move(it->second.worker));
        it = standby_.erase(it);
      } else {
        ++it;
      }
    l.unlock();
    ended.clear();
    l.lock();
  }
}

}  // namespace tsugumi
