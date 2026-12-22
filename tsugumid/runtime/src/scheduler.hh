// Run acceptance and execution. One run per document at a time; the run uses
// an immutable snapshot of the confirmed document.
#pragma once

#include <atomic>
#include <condition_variable>
#include <deque>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <set>
#include <string>
#include <thread>

#include "model.hh"
#include "server.hh"
#include "tsugumi/document/graph.hh"

namespace tsugumi {

namespace sql { class Db; }

class Service;
class RunExec;
struct RemoteJobRecord;
struct LogRead;

struct RunPlanData {
  std::vector<CardPath> targets;
  std::vector<CardPath> starts;
  std::vector<CardPath> build_candidates;
  // Subgraph runs: inner Cards fed from outside the subgraph. They receive
  // their saved values for exactly those ports (also listed in starts).
  std::vector<CardPath> seeds;
  // Partial runs: Cards further down that wait for all their inputs and have
  // ports nothing in this run feeds. They receive their saved values for
  // exactly those ports and run when the values of this run arrive.
  struct Join {
    CardPath card;
    std::set<std::string> saved_ports;
  };
  std::vector<Join> joins;
  std::vector<Diag> diagnostics;
};

struct RunParams {
  struct InjectedInput {
    CardPath card;
    Value value;
  };
  std::string op_id;
  std::string digest;
  CardPath card;
  bool propagate = true;
  bool reuse_recorded = false;
  std::string input_run;
  uint64_t input_invocation = 0;
  // The root project's settings as of the run's revision.
  uint32_t max_concurrency = 0;
  // None keeps the environment's Nix configuration.
  std::optional<uint32_t> nix_jobs;
  std::optional<uint32_t> nix_cores;
  std::optional<std::vector<InjectedInput>> injected_inputs;
};

class Scheduler {
 public:
  explicit Scheduler(Service& svc);
  ~Scheduler();

  // Marks runs left unfinished by a previous process as failed/interrupted.
  void recover_interrupted();
  auto start_remote_cleanup() -> void;
  static RunPlanData plan(const Resolution& res, const CardPath& card,
                          bool propagate);
  // Shared by the plan preview and the scheduler before consulting history.
  static auto reuse_policy(const Node& node, bool packed)
      -> Tsugumi::RPC::ExperimentReuse;
  /// Drafts and the Cards that need their outputs (they do not run).
  // Accepts a run (durable before returning) and starts it. Returns the
  // OperationReceipt bytes of the RunAccepted result.
  std::string accept(DocumentPtr doc, const RunParams& p);
  std::optional<RunStatusData> active_status();
  // Files of the project folder the active run may still read: each Card is
  // evaluated from its definition folder and the shared root lock.
  // Everything else the run uses is in its document.
  struct ActiveReads {
    std::string run_id;
    std::map<std::string, CardPath> definitions;  // def_dir -> Card
  };
  std::optional<ActiveReads> active_reads();
  auto live_log(const std::string& run_id, const std::function<LogRead(sql::Db&)>& read) -> LogRead;
  RunStatusData cancel(const std::string& run_id);
  void shutdown();

  // Called by RunExec.
  auto finished(RunSummaryData sum, std::string record) -> void;

 private:
  Service& svc_;
  // Admission and terminal publication share this lock. History writer
  // callbacks must not acquire it.
  std::mutex mu_;
  std::condition_variable finished_;
  std::shared_ptr<RunExec> active_;
  std::optional<ActiveReads> active_reads_;
  // Keeps the Nix evaluator process running while a run is active.
  std::shared_ptr<void> evaluator_hold_;
  struct Completion {
    std::shared_ptr<RunExec> run;
    RunStatusData status;
    std::string record;
  };
  auto reap_completed() -> void;
  std::deque<Completion> completions_;
  std::atomic<bool> stopping_{false};
  std::jthread remote_cleanup_;
  std::thread reaper_;
};

}  // namespace tsugumi
