// Owner side of one tsugumi-worker process.
#pragma once

#include <sys/types.h>

#include <array>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <deque>
#include <filesystem>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <span>
#include <stop_token>
#include <string>
#include <thread>
#include <vector>

#include "tsugumi/rpc/trace.hh"
#include "tsugumi/util/text.hh"
#include "tsugumi/workerd/values.hh"

namespace Tsugumi::Worker {
struct TrialT;
}

namespace tsugumi {

struct WorkerSecrets {
  std::vector<std::pair<std::string, std::string>> values;
  ~WorkerSecrets();
};

struct WorkerSpawn {
  std::string worker_binary;
  std::string store_path = "/nix/store";
  std::string package;
  std::vector<std::string> closure;
  // Remote supervision knows this leaf and cleans it on interruption.
  std::filesystem::path cgroup;
  bool shared_vm = false;
  bool packed = false;
  bool packed_debug = false;
  bool card_probe = false;
  bool remote = false;
  std::shared_ptr<WorkerSecrets> secrets;
  // The worker's work/ and tmp/ live with the process.
  // Local workerd retains process ownership while the core reads the channel.
  bool channels_borrowed = false;
  std::string scratch;
  SandboxOptions sandbox;
  // Fixed read-only runtime paths.
  std::vector<std::string> ro_paths;
  // Hide the store and private staging even through overlapping host grants.
  std::string artifact_store;
  std::filesystem::path artifact_staging;
  // Covered with an empty tmpfs for sandbox: false Cards (the control folder
  // with the RPC token, tsugumid's state); ro paths and the scratch folder
  // inside them are bound again on top.
  std::vector<std::string> hidden_paths;
  // Per Card: outside network (otherwise the worker has its
  // own network namespace with nothing in it) and folders of the Mac.
  bool network = false;
  bool gui = false;
  struct Bind {
    std::string source;
    std::string target;
    bool write = false;
    std::string name;
  };
  std::vector<Bind> binds;
  // A device node the Card may open (grants.devices). With filesystem
  // isolation on Linux the node appears at `target`, and a USB device's
  // sysfs directory is visible read-only at its own path, linked from
  // `sysfs_link`.
  struct Device {
    std::string name;
    std::string source;
    std::string target;
    std::string sysfs;
    std::string sysfs_link;
  };
  std::vector<Device> devices;
  std::optional<uid_t> uid;
  std::optional<gid_t> gid;
};

// The opaque output envelope the worker reported.
struct RawOutput {
  std::string name;
  PayloadBytes bytes;
};

struct WorkerOutcome {
  std::vector<RawOutput> outputs;
  std::optional<FailureData> failure;
  std::vector<CreatedArtifact> created = {};
};

auto worker_has_bwrap() -> bool;
#ifdef __APPLE__
auto worker_has_seatbelt() -> bool;
#endif
auto worker_capacity(const std::filesystem::path& cgroup) -> ExecutionResources;
auto local_worker_capacity() -> ExecutionResources;
auto worker_limits_available() -> bool;
auto worker_gui_available() -> bool;
auto remove_card_cgroup(const std::filesystem::path& path) -> void;

class WorkerProc {
  trace::Link trace_link_;

 public:
  using LogSink =
      std::function<void(LogStream stream, const std::string& text)>;
  using DisplayCredit = std::function<void()>;
  using DisplaySink = std::function<void(WorkerDisplayData, DisplayCredit)>;
  using ViewControl =
      std::function<std::optional<WorkerViewReply>(const WorkerViewRequest&)>;
  // What became of a view message offered to a Card process: `closed` means
  // no live process takes view messages (the message is dropped).
  enum class ViewDelivery { accepted, full, closed };
  struct ViewReceiver {
    std::mutex mutex;
    WorkerProc* worker = nullptr;
    std::function<ViewDelivery(const WorkerViewEvent&, DisplayCredit)> remote;
    auto send(const WorkerViewEvent& event, DisplayCredit complete = {})
        -> ViewDelivery;
    std::function<void()> on_close;
    auto close() -> void;
    auto reply(const WorkerViewReply& reply) -> bool;
  };

  // Throws Failed(permission_denied) when the sandbox cannot be applied.
  explicit WorkerProc(const WorkerSpawn& spawn);
  // A borrowed connection has no process/scratch ownership. Workerd retains
  // that authority and performs cleanup and termination on request.
  // Data, control, and the Card's output (stdout and stderr share one pipe).
  using Descriptors = std::array<int, 3>;
  struct Borrowed {
    Descriptors descriptors;
    std::string scratch;
    std::filesystem::path artifact_scratch;
    uint64_t call_id = 0;
    uint64_t lease = 0;
    std::function<void()> clear;
    std::function<void(bool)> terminate;
    std::function<void()> abandon;
    bool packed = false;
    // The process workerd runs, for observation only.
    pid_t pid = -1;
  };
  explicit WorkerProc(Borrowed borrowed);
  ~WorkerProc();
  WorkerProc(const WorkerProc&) = delete;

  using ArtifactOpen =
      std::function<std::string(const ArtifactKey&, std::stop_token)>;
  // Sends one call and waits for its result. On cancel or deadline the worker
  // gets WorkerCancel, then the process group is killed after one second.
  auto call(std::string frame, uint64_t call_id, std::stop_token cancel,
            std::optional<std::chrono::steady_clock::time_point> deadline,
            ArtifactOpen open_artifact = {}, bool create_artifacts = false)
      -> WorkerOutcome;
  struct CallInputs {
    std::span<const Value> values;
    const std::vector<types::PortType>& outputs;
    std::optional<uint64_t> timeout_ms;
    std::filesystem::path artifact_directory;
    bool drain_display;
    const Tsugumi::Worker::TrialT* trial = nullptr;
  };
  auto call_inputs(
      CallInputs inputs, uint64_t call_id, std::stop_token cancel,
      std::optional<std::chrono::steady_clock::time_point> deadline,
      ArtifactOpen open_artifact, const std::function<void()>& on_progress = {})
      -> WorkerOutcome;
  auto packed() const -> bool { return packed_; }
  auto next_call_id() -> uint64_t { return ++call_id_; }
  auto call_id() const -> uint64_t { return call_id_; }
  auto set_call_id(uint64_t value) -> void { call_id_ = value; }
  auto lease_id() const -> uint64_t { return lease_id_; }
  auto hand_over() -> Descriptors;
  // Releasing a resident lease transfers log ownership to workerd and leaves
  // the core's data reader attached until the process exits.
  auto idle() -> void;
  auto resume(Borrowed borrowed) -> void;
  auto scratch() const -> const std::string& { return scratch_; }
  auto artifact_scratch() const -> const auto& { return artifact_scratch_; }
  // The sink may run on the reader thread between invocations. It must own
  // its captures and return promptly.
  auto set_display(DisplaySink display) -> void;
  auto set_view_control(ViewControl control) -> void;
  // Admits one reverse event; returns its credit after forwarding.
  auto send_display(const WorkerViewEvent& event, DisplayCredit complete = {})
      -> ViewDelivery;
  auto view_receiver() -> std::weak_ptr<ViewReceiver>;
  auto resume_logs() -> void;
  // Where the worker's output goes while it serves the current call.
  auto set_logs(LogSink logs) -> void;
  // The process still runs (checked without reaping it).
  auto alive() const -> bool;
  auto terminate(bool force = false) -> void;
  auto work_dir() const -> std::string { return scratch_ + "/work"; }
  auto tmp_dir() const -> std::string { return scratch_ + "/tmp"; }
  // Empties the temporary directory between calls.
  auto clear_scratch() -> void;
  // Resident memory of the worker process, when known.
  auto rss_bytes() const -> std::optional<uint64_t>;
  // The worker process (also of a borrowed connection); -1 when unknown.
  auto process_id() const -> pid_t { return borrowed_ ? borrowed_pid_ : pid_; }

 private:
  // Cleanup after a failure whose diagnostic the caller must preserve.
  auto terminate_after_failure(bool force = false) -> void;
  template <typename Frame>
  auto call_frame(Frame frame, uint64_t call_id, std::stop_token cancel,
                  std::optional<std::chrono::steady_clock::time_point> deadline,
                  ArtifactOpen open_artifact, bool create_artifacts,
                  std::span<const int> descriptors,
                  std::shared_ptr<const workerd::SharedBuffer> result,
                  const std::function<void()>& on_progress = {})
      -> WorkerOutcome;
  auto start_data_reader() -> void;
  auto stop_data_reader() -> void;
  auto read_data() -> void;
  auto write_display() -> void;
  auto return_display_credit(const ViewUuid& session, size_t bytes) -> void;
  auto reply_view(const WorkerViewReply& reply) -> bool;
  auto stop_log_reader() -> void;
  auto read_logs(bool drain) -> void;
  auto send(int fd, const std::string& frame, bool observe = true) -> void;

  pid_t pid_ = -1;
  int data_fd_ = -1;
  int control_fd_ = -1;
  // The Card's stdout and stderr, one pipe so the order is the write order.
  int output_fd_ = -1;
  bool alive_ = false;
  bool packed_ = false;
  std::string scratch_;
  std::filesystem::path artifact_scratch_;
  std::filesystem::path cgroup_;
  bool x11_mounted_ = false;
  // Darwin's permission repair runs with the same authority as the Card.
  std::function<void(int, const char*)> recover_permissions_;
  uint64_t call_id_ = 0;
  std::mutex data_mutex_;
  std::mutex control_mutex_;
  struct ControlView {
    std::deque<std::pair<WorkerViewEvent, DisplayCredit>> pending;
    size_t pending_bytes = 0;
    size_t reverse_credit = 0;
    bool closed = false;
  };
  std::mutex display_mutex_;
  std::condition_variable display_ready_;
  std::map<ViewUuid, ControlView> control_views_;
  std::map<ViewUuid, size_t> forward_credits_;
  uint64_t view_request_id_ = 0;
  bool awaiting_view_reply_ = false;
  std::optional<WorkerViewReply> view_reply_;
  std::thread display_writer_;
  std::condition_variable_any data_ready_;
  std::thread data_thread_;
  std::stop_source data_stop_;
  std::shared_ptr<ViewReceiver> view_receiver_;
  std::array<int, 2> data_wake_{-1, -1};
  uint64_t awaiting_ = 0;
  bool data_closed_ = false;
  std::optional<WorkerOutcome> pending_;
  std::shared_ptr<const workerd::SharedBuffer> packed_result_;
  ArtifactOpen open_artifact_;
  bool create_artifacts_ = false;
  std::vector<CreatedArtifact> created_artifacts_;
  std::shared_ptr<DisplaySink> display_;
  std::shared_ptr<ViewControl> view_control_;
  LogSink logs_;
  std::mutex log_mu_;
  bool output_eof_ = false;
  text::Utf8Decoder output_dec_;
  std::thread log_thread_;
  std::array<int, 2> log_wake_{-1, -1};
  std::atomic<bool> stop_logs_{false};
  bool borrowed_ = false;
  pid_t borrowed_pid_ = -1;
  uint64_t lease_id_ = 0;
  std::function<void()> borrowed_clear_;
  std::function<void(bool)> borrowed_terminate_;
  std::function<void()> borrowed_abandon_;
};

// Builds a WorkerMessage{call_id, WorkerCall} frame.
auto worker_call_frame(uint64_t call_id, std::span<const Value> inputs,
                       const std::vector<types::PortType>& outputs,
                       std::optional<uint64_t> deadline_ms,
                       const std::filesystem::path& artifact_directory = {},
                       bool drain_display = false,
                       const Tsugumi::Worker::TrialT* trial = nullptr)
    -> std::string;

}  // namespace tsugumi
