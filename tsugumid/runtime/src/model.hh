// Native data shared by the scheduler, the history store and RPC encoding.
#pragma once

#include <cstdint>
#include <optional>
#include <set>
#include <string>
#include <utility>
#include <variant>
#include <vector>

#include "tsugumi/document/document.hh"
#include "tsugumi/document/types.hh"
#include "tsugumi/protocol/data_generated.h"
#include "tsugumi/protocol/tsugumi_enums_generated.h"
#include "tsugumi/workerd/values.hh"

namespace tsugumi {

using TransferDirection = Tsugumi::Data::TransferDirection;

struct LogEnd {
  std::string run_id;
  std::optional<CardPath> card;
  std::optional<uint64_t> invocation;
  LogStream stream;
  std::optional<uint64_t> end_offset;
  bool live = false;
};

struct RunStatusData {
  std::optional<std::string> run_id;
  RunState state = RunState::idle;
  std::optional<uint64_t> rev;
  std::optional<uint64_t> execution_rev;
  std::optional<int64_t> accepted_at;
  std::optional<int64_t> started_at;
  std::optional<int64_t> ended_at;
  std::optional<FailureData> failure;
  std::optional<std::string>
      commit;  // the project's version the run started from
  bool partial_run = false;
  bool uses_partial_result = false;
  bool terminal() const {
    return state == RunState::succeeded || state == RunState::failed ||
           state == RunState::cancelled;
  }
};

struct RunSummaryData {
  RunStatusData status;
  CardPath target;
  bool propagate = true;
};

struct UpstreamRef {
  CardPath card;
  std::string port;
};

struct WaitingInputData {
  std::string port;
  std::vector<UpstreamRef> upstream;
};

struct StageTimeData {
  Phase phase = Phase::unspecified;
  StageOutcome outcome = StageOutcome::running;
  int64_t start = 0;
  std::optional<int64_t> end;
};

// A derivation the invocation's Nix build is building now (kept in memory).
struct BuildActivityData {
  std::string derivation;
  int64_t start = 0;
};

struct OutputArtifactData {
  ArtifactKey id;
  std::string port;
  std::string value_path;
};

struct InvocationSummaryData {
  uint64_t artifact_sequence = 0;
  std::string run_id;
  CardPath card;
  uint64_t invocation = 0;
  CardState state = CardState::not_started;
  std::optional<int64_t> started_at;
  std::optional<int64_t> ended_at;
  std::optional<uint64_t> duration_ms;
  std::optional<FailureData> failure;
  std::vector<WaitingInputData> waiting;
  std::optional<bool> build_cached;
  std::optional<uint64_t> log_truncated_at_bytes;
  std::vector<StageTimeData> stages;
  std::vector<BuildActivityData> building;
  std::vector<std::string> outputs_sent;
  std::set<std::string> recorded_inputs, recorded_outputs;
  void add_recorded_port(bool output, const std::string& value_name) {
    // Collect and failed preparation can record several members as port[n].
    if (output)
      recorded_outputs.insert(value_name);
    else
      recorded_inputs.insert(value_name.substr(0, value_name.find('[')));
  }
  std::optional<int64_t> ready_at;
  // The invocation's parameters, captured from its immutable document.
  std::optional<std::vector<std::pair<std::string, std::string>>> params;
  std::string execution_service;
  std::string transfer_name;
  TransferDirection transfer_direction = TransferDirection::none;
  uint64_t transfer_done = 0, transfer_total = 0;
  std::string execution_job_id;
  std::optional<RemoteExecutionState> execution_state;
  // What the remote job does now, and the derivation it builds (live only).
  ExecutionActivity execution_activity = ExecutionActivity::unspecified;
  std::string execution_activity_detail;
  // The last activity the remote job reported, kept after it ended.
  ExecutionActivity execution_last_activity = ExecutionActivity::unspecified;
  // CPU time it used: the remote job's process tree, or locally its Nix
  // build (where the core sees its processes) and the Card worker's tree
  // since its call began. Kept in history with its last value. And when it
  // last wrote output or build log (core clock, live only).
  std::optional<uint64_t> cpu_ms;
  std::optional<int64_t> last_output_at;
  std::optional<uint64_t> batch_activation;
  std::optional<uint32_t> batch_index, batch_size, implementation_index;
  // A run list entry's label; "" for none.
  std::string implementation_label;
  std::string reused_run;
  uint64_t reused_invocation = 0;
  // Card secret names handed to the Card's process; never their values.
  // History records only that they were handed; the names come from the
  // definition at the run's commit.
  std::vector<std::string> secrets;
  bool secrets_handed = false;
  std::vector<OutputArtifactData> artifact_outputs;
};

// A checkpoint Card a run reached and the notification it sent, with the
// expanded text.
struct CheckpointData {
  std::string run_id;
  CardPath card;
  uint64_t invocation = 0;
  int64_t reached_at = 0;  // Unix milliseconds
  std::string title;
  std::string body;
  // Read from the run's definition: history keeps only the reached text.
  std::string sound;
};

struct RunBatchOutputData {
  std::string port;
  uint32_t count = 0;
  bool execution_list = false;
};

struct RunBatchData {
  std::string run_id;
  CardPath card;
  uint64_t activation = 0;
  // The invocation number of its first member (history only).
  uint64_t first_invocation = 0;
  uint32_t invocation_count = 0;
  bool execution_list = false;
  bool complete = false;
  bool failed = false;
  std::vector<RunBatchOutputData> outputs;
};

struct InputSourceData {
  std::string port;
  CardPath card;
  uint64_t invocation = 0;
};

struct ArtifactData {
  ArtifactKey id;
  std::string run_id;
  CardPath card;
  uint64_t invocation = 0;
  uint64_t sequence = 0;
  uint64_t counter = 0;
  bool keep = true;
  std::string location;
  std::string tree_hash;
};

}  // namespace tsugumi
