#pragma once

#include "execution_service.hh"
#include "remote_job.hh"
#include "tsugumi/workerd/invocation.hh"

namespace tsugumi {

struct RemoteInvocationResult {
  std::vector<Value> outputs;
  std::optional<FailureData> failure;
  // Completed remote build and journal entries commit with the invocation.
  std::vector<std::pair<LogStream, std::string>> auxiliary_logs = {};
  bool auxiliary_logs_truncated = false;
  std::optional<WorkerDerivation> environment;
  bool built = false;
  std::string substituter;
  bool pushed = false;
  // Set when the worker published the build outputs after the Card ran.
  std::optional<Tsugumi::Data::BuildPushT> push;
  std::vector<CreatedArtifact> created;
};

// The prefix of a job's log (its size-prefixed entries) that the core already
// recorded while the job ran: its length and SHA-256. Import verifies and
// skips it.
struct RemoteLogPrefix {
  uint64_t bytes = 0;
  std::string sha256;
};

auto deliver_remote_artifact(
    const RemoteJobClient& client, const std::string& service,
    const std::string& instance, const std::string& job_id,
    const std::string& fingerprint, const std::string& uuid,
    const std::filesystem::path& source, std::stop_token stop) -> void;

auto stage_remote_invocation(const RemoteJobClient& client,
                             const std::string& service,
                             const std::string& instance,
                             const std::string& job_id,
                             const std::string& cache_revision,
                             const ExecutionRequest& request) -> std::string;
auto import_remote_result(
    const RemoteJobClient& client, const std::string& service,
    const std::string& instance, const std::string& job_id,
    const std::string& result_digest, const std::string& spec,
    const std::filesystem::path& state_directory,
    const std::filesystem::path& artifact_destination,
    const std::vector<types::PortType>& outputs,
    const RemoteLogPrefix& recorded, const WorkerProc::LogSink& log,
    std::stop_token stop,
    const std::function<void(std::string_view, uint64_t, uint64_t)>& progress,
    const std::function<void(int64_t, int64_t)>& on_validation)
    -> RemoteInvocationResult;

}  // namespace tsugumi
