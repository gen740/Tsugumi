// Request handling for one project. Owns the lanes, the document store, the
// history and the run scheduler.
#pragma once

#include <atomic>
#include <chrono>
#include <compare>
#include <condition_variable>
#include <filesystem>
#include <iosfwd>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <set>
#include <stop_token>
#include <string>
#include <thread>
#include <variant>

#include "history.hh"
#include "remote_job.hh"
#include "server.hh"
#include "store.hh"
#include "tsugumi/rpc/lanes.hh"
#include "tsugumi/util/fs.hh"
#include "tsugumi/util/json.hh"
#include "tsugumi/workerd/prefetch.hh"
#include "tsugumi/workerd/worker_proc.hh"
#include "versions.hh"
#include "wire.hh"

namespace tsugumi {

class Scheduler;
class NixRunner;
class RunSecrets;
class PreparedExecution;
struct BuildRequest;
class LocalExecutionService;
class RemoteExecutionService;
class CacheUsage;
struct PackedBuilds;
namespace schema {
struct CardView;
}  // namespace schema

struct ServiceOptions {
  std::filesystem::path root;
  std::string token;  // required on WebSocket connections
  std::string server_instance_id;
  std::filesystem::path
      control_dir;                // launcher-managed files hidden from workers
  std::filesystem::path
      nix_dir;  // installed Card evaluator (share/tsugumi/nix)
  std::filesystem::path worker_binary;
  std::filesystem::path workerd_binary;
  std::string fault;      // test-only fault injection point
  uint32_t env_cpus = 2;  // execution slot limits of the environment
  // Where build results are registered as Nix GC roots. Empty: the build
  // cache in the project. The shared VM keeps them in the store
  // (/nix/var/nix/gcroots/...), visible to the one nix-daemon.
  std::filesystem::path gcroots_dir;
  // Local folder for the workers' own work/tmp/scripts folders (never the
  // project share). Empty: <system temp>/tsugumi-<project id>.
  std::filesystem::path scratch_dir;
  // Disk-backed, private scratch of each invocation, erased when it ends.
  std::filesystem::path run_scratch_dir;
  std::filesystem::path usage_roots_dir;
  // The VM supervisor publishes one shared measurement for all projects.
  std::filesystem::path usage_file;
  // Folders of the Mac the app shares with this project, one per path at
  // <host_folders>/<sha256(path)[:16]> (the shared VM). Empty: the paths as
  // they are (a tsugumid on the Mac itself).
  std::filesystem::path host_folders;
  // A folder on the environment's own disk where the run history database
  // opens, with a copy in the project (history_copy.hh; the shared VM).
  // Empty: the project's .tsugumi/runs.sqlite.
  std::filesystem::path history_dir;
  bool project_shell = false;  // enabled by the isolated project launcher
  // Builds made ahead (--prepare-cards output). When set, no Card is
  // evaluated: each uses its prepared build, and a Card without one, or
  // whose definition changed since, fails.
  std::filesystem::path prepared_cards;
  std::filesystem::path packed_builds;
  std::filesystem::path application_support;
  TransportLimits limits;
};

class Service : public RequestSink {
 public:
  explicit Service(ServiceOptions opts);
  ~Service() override;

  void open();  // recovers state; must succeed before the server starts
  void attach(Server* server) { server_ = server; }
  auto start_remote_cleanup() -> void;
  auto busy() -> bool;
  void shutdown();  // interrupts runs and stops lanes
  std::string project_id() const { return store_->project_id(); }

  std::pair<std::string, bool> hello(const RequestIn& req) override;
  void dispatch(RequestIn req) override;
  void disconnected(ConnId conn) override;
  // Whether the connection's SessionHello asked for English.

  // Used by the scheduler.
  Server* server() const { return server_; }
  History& history() { return *history_; }
  Store& store() { return *store_; }
  const ServiceOptions& options() const { return opts_; }
  auto packed_builds() const -> const PackedBuilds* {
    return packed_builds_.get();
  }
  auto packed_debug() const -> bool;
  auto packed_fast() const -> bool;
  NixRunner& nix() { return *nix_; }
  // Builds every Code Card the way a run would, without running any
  // (tsugumid --prepare-cards): a FlatBuffer consumed by --prepared-cards.
  auto prepare_cards(std::ostream& out) -> bool;
  // Validates the graph and builds its Code Cards for aarch64-darwin.
  // Returns the export plan's bytes (protocol/pack.fbs ExportPlan).
  auto prepare_native_cards() -> std::optional<std::string>;
  auto run_scratch() const -> const std::filesystem::path& {
    return run_scratch_;
  }
  struct ViewOrigin {
    std::string run_id;
    CardPath card;
    std::variant<uint32_t, std::string> implementation;
    explicit ViewOrigin(const InvocationSummaryData& invocation)
        : run_id(invocation.run_id),
          card(invocation.card),
          implementation(invocation.implementation_index.value_or(0)) {
      if (!invocation.implementation_label.empty())
        implementation = invocation.implementation_label;
    }
    auto operator<=>(const ViewOrigin&) const = default;
  };
  // A run's view sessions live while it runs: views open only for the active
  // run, and its end closes every session it opened.
  // record_views: the project-root paths of the Cards whose views the run
  // keeps a picture of when it ends.
  auto begin_run_views(const std::string& run_id,
                       std::set<std::string> record_views) -> void;
  auto end_run_views(const std::string& run_id) -> void;
  auto view_control(const ViewOrigin& origin,
                    const std::vector<schema::CardView>& views,
                    const std::weak_ptr<WorkerProc::ViewReceiver>& endpoint,
                    const WorkerViewRequest& request) -> WorkerViewReply;
  auto display(WorkerDisplayData display, WorkerProc::DisplayCredit credit)
      -> void;
  auto recorded_artifact_available(const ArtifactKey& id) -> bool;
  auto resolve_artifact(const ArtifactKey& id) -> std::filesystem::path;
  auto artifact_destination(const InvocationSummaryData& invocation)
      -> std::filesystem::path;
  auto record_artifacts(const InvocationSummaryData& invocation,
                        std::span<const CreatedArtifact> created) -> void;
  using DetachedArtifacts =
      std::vector<std::pair<std::filesystem::path, std::filesystem::path>>;
  auto expire_artifacts(sql::Db& db, const std::string& run_id,
                        DetachedArtifacts& detached) -> void;
  static auto finish_artifact_expiry(const DetachedArtifacts& detached,
                                     bool committed) -> void;
  auto detach_run_artifacts(const std::string& run_id) -> std::filesystem::path;
  auto collect_interrupted_artifacts(const std::vector<std::string>& runs)
      -> void;
  auto remove_run_artifacts(const std::string& run_id) -> uint64_t;
  // Ends every local worker of the run (resident or started ahead) and its
  // worker affinities. Called once the run has ended, however it ended.
  auto end_run_workers(const std::string& run_id) -> void;
  void worker_probe_measure(RequestIn& req);
  auto measure_card_probe(const RemoteTarget& target, const Node& node,
                          const std::filesystem::path& directory,
                          const BuildRequest& build, std::string& observed_life,
                          std::string_view expected_key = {},
                          bool* probe_declared = nullptr)
      -> Tsugumi::Data::WorkerProbeResultT;
  auto prepare_execution(const Node& node,
                         const std::filesystem::path& directory,
                         BuildRequest& build)
      -> std::unique_ptr<PreparedExecution>;
  // The remote backend uses the same core lifetime as local execution.
  auto remote_execution() -> RemoteExecutionService&;
  // `recent`: worker selection may use a catalog read within the last second.
  auto remote_targets(std::stop_token stop = {}, bool recent = false) const
      -> std::vector<RemoteTarget>;
  // A new run reads the worker catalog and cache settings from hostd again.
  // It also forgets the probe results measured for its Cards.
  auto forget_worker_settings() -> void {
    remote_jobs_.forget_settings();
    std::lock_guard lock(probe_results_mutex_);
    probe_results_.clear();
  }
  auto host_path_binds(const Node& node) const
      -> std::vector<WorkerSpawn::Bind>;
  // The device nodes bound to the Card's granted device names on this host,
  // resolved now: a USB device is found by its ids where it is connected.
  auto device_binds(const Node& node) const
      -> std::vector<WorkerSpawn::Device>;
  // The values of the named Card secrets, read from hostd once when a run
  // starts. Does not throw: what could not be read fails the Card that needs
  // it when it runs (RunSecrets::card).
  auto read_run_secrets(const std::set<std::string>& names,
                        std::stop_token stop = {}) const
      -> std::shared_ptr<const RunSecrets>;
  static auto execution_diagnostic(const Node& node,
                                   const std::vector<RemoteTarget>& targets)
      -> std::optional<Diag>;
  // A run ended: its result goes to the note of the version it started from.
  auto versions() -> Versions& { return *versions_; }
  // The resolved document of a run's commit (cached); null without one.
  auto run_definition(const std::optional<std::string>& commit)
      -> std::shared_ptr<const Resolution>;
  // The accepted run's commit and document: what its records are written
  // against, without reading the commit back.
  void hold_run_definition(const std::string& commit, const Document& doc);
  // Whether the run's definition is the current one: the execution
  // fingerprint rebuilt from its commit.
  auto definition_is_current(const RunSummaryData& run) -> bool;
  // A run read from history: its execution revision is the current one when
  // its definition is (history keeps the commit, not the live revisions).
  auto recorded_status(const RunSummaryData& run) -> RunStatusData;
  // A reached checkpoint's sound, from the run's definition: the record keeps
  // only the reached text.
  void with_sound(const RunSummaryData& run, std::span<CheckpointData> reached);
  // Fills in what an invocation's definition gives: secret names handed and,
  // with `params`, its parameters.
  void with_definition(const Resolution* definition, InvocationSummaryData& s,
                       bool params);
  void note_run_end(const RunStatusData& s, const std::string& facts);

 private:
  void reply(const RequestIn& req, std::string bytes);
  void fail(const RequestIn& req, const FailureData& f);
  // Runs `fn` on a lane and converts exceptions into Failure replies.
  void on_lane(Lane& lane, RequestIn req, void (Service::*fn)(RequestIn&));

  // Mutation lane handlers.
  void open_project(RequestIn& req);
  void save(RequestIn& req);
  auto card_id(RequestIn& req) -> void;
  void reload(RequestIn& req);
  struct PreparedSaveReply {
    std::string receipt;
    size_t notification_bytes = 0;
  };
  auto prepare_save_reply(Store::Staged& staged, const Document& base,
                          const flatbuffers::Vector<uint8_t>* operation_data =
                              nullptr) -> PreparedSaveReply;
  // Refuses a save that changes files the active run still reads.
  void require_unread_by_run(const Document& before, const Document& after);
  auto publish_save(RequestIn& req, const std::string& op_id,
                    Store::Staged& staged, const PreparedSaveReply& response)
      -> void;
  void complete_save(
      RequestIn& req, const std::string& op_id, const std::string& kind,
      const std::string& digest, Store::Staged& staged,
      const PreparedSaveReply& response,
      const std::function<void()>& check_cancelled = [] {});
  void cache_clear(RequestIn& req);
  void cache_usage(RequestIn& req);
  void history_delete(RequestIn& req);
  void history_category_delete(RequestIn& req);
  void run(RequestIn& req);
  void probe(RequestIn& req);
  void prefetch(RequestIn& req);
  void version_mark(RequestIn& req);
  void version_checkout(RequestIn& req);
  // Read pool handlers.
  void version_graph(RequestIn& req);
  void version_source(RequestIn& req);
  void version_canvas(RequestIn& req);
  void version_note(RequestIn& req);
  void version_diff(RequestIn& req);
  void version_comments(RequestIn& req);
  auto project_host_requirements(RequestIn& req) -> void;
  void inspect(RequestIn& req);
  void validate(RequestIn& req);
  void operation_get(RequestIn& req);
  void file_list(RequestIn& req);
  void file_stat(RequestIn& req);
  void file_read(RequestIn& req);
  void output_types(RequestIn& req);
  void input_types(RequestIn& req);
  void nix_path_lock_source(RequestIn& req);
  void rewrite_param_literal_request(RequestIn& req);
  auto card_dependencies(RequestIn& req) -> void;
  void evaluate_nix(RequestIn& req);
  void run_plan(RequestIn& req);
  void run_cancel(RequestIn& req);
  void run_status(RequestIn& req);
  void run_history(RequestIn& req);
  void run_invocations(RequestIn& req);
  void run_definition_paths(RequestIn& req);
  void run_latest_invocations(RequestIn& req);
  auto dispatch_shell(RequestIn req) -> void;
  auto project_shell(RequestIn& req, const std::atomic<bool>& cancelled)
      -> void;
  void run_record(RequestIn& req);
  void run_value_read(RequestIn& req);
  void artifact_list(RequestIn& req);
  void artifact_read(RequestIn& req);
  void log_range(RequestIn& req);
  void view_send(RequestIn& req);
  void view_picture(RequestIn& req);
  void run_view_pictures(RequestIn& req);
  void run_checkpoints(RequestIn& req);
  void run_view_picture_read(RequestIn& req);
  void view_credit(RequestIn& req);
  void card_view_read(RequestIn& req);
  void view_save(RequestIn& req);

  // Receipt handling shared by mutating requests. Returns true when the
  // request was answered from an existing receipt (or joined a pending one).
  bool replay_or_join(RequestIn& req, const std::string& op_id,
                      const std::string& kind, const std::string& digest);
  void finish_op(const std::string& op_id, const std::string& receipt_bytes);
  std::string receipt_reply(uint64_t request_id,
                            const std::string& receipt_bytes, bool replayed);
  void store_failure_receipt(const std::string& op_id, const std::string& kind,
                             const std::string& digest, const FailureData& f);

  struct ViewRecord {
    uint64_t rev = 0;
    std::string view;
  };
  auto finish_open(flatbuffers::FlatBufferBuilder& b, uint64_t request_id,
                   const Document& doc,
                   const std::optional<std::string>& view_id,
                   const std::string& sub_id, const ViewRecord* view,
                   const std::string& moved = {}) -> void;
  flatbuffers::Offset<Tsugumi::RPC::ProjectSnapshot> snapshot(
      flatbuffers::FlatBufferBuilder& b, const Document& doc,
      const std::optional<std::string>& view_id, const ViewRecord* view);
  void check_snapshot(const Document& doc);
  void publish_delta(const Delta& delta, size_t notification_bytes);
  void check_at_rev(std::optional<uint64_t> at_rev, const Document& doc) const;
  RunStatusData current_run_status();

  std::optional<ViewRecord> load_view(const std::string& view_id);

  ServiceOptions opts_;
  std::unique_ptr<Store> store_;
  std::unique_ptr<History> history_;
  struct RunDefinition {
    std::shared_ptr<const Resolution> resolution;
    std::string fingerprint;  // execution fingerprint
  };
  auto load_run_definition(const std::string& commit)
      -> std::shared_ptr<const RunDefinition>;
  std::mutex run_definitions_mu_;
  std::map<std::string, std::shared_ptr<const RunDefinition>> run_definitions_;
  std::pair<std::string, std::shared_ptr<const RunDefinition>> held_definition_;
  std::unique_ptr<Versions> versions_;
  std::unique_ptr<NixRunner> nix_;
  std::unique_ptr<PackedBuilds> packed_builds_;
  struct VerifiedArtifact {
    std::string tree_hash;
    std::string stamp;
    std::map<std::string, fs::HashedFile> members;
  };
  auto inspect_artifact(const ArtifactKey& id, const std::filesystem::path& root)
      -> std::shared_ptr<const VerifiedArtifact>;
  std::mutex artifact_verification_mu_;
  std::map<ArtifactKey, std::shared_ptr<const VerifiedArtifact>>
      verified_artifacts_;
  std::filesystem::path run_scratch_;
  std::unique_ptr<CacheUsage> cache_usage_;
  std::mutex worker_selection_mutex_;
  std::condition_variable worker_selection_cv_;
  std::chrono::steady_clock::time_point worker_catalog_checked_{};
  std::vector<RemoteTarget> worker_catalog_;
  bool worker_catalog_refreshing_ = false;
  std::map<std::string, uint32_t> worker_slots_;
  std::map<std::string, std::string> resident_targets_;
  // Card and workers -> the probe results measured for them in this run: a
  // Card in a loop selects its worker on every invocation.
  struct ProbeResults {
    std::vector<Tsugumi::Data::WorkerProbeResultT> measurements;
    std::map<std::string, std::string> lives;
    bool measured = false;
  };
  std::mutex probe_results_mutex_;
  std::map<std::string, ProbeResults> probe_results_;
  std::unique_ptr<LocalExecutionService> execution_service_;
  RemoteJobClient remote_jobs_;
  workerd::PrefetchQueue prefetch_queue_;
  std::unique_ptr<RemoteExecutionService> remote_execution_;
  std::unique_ptr<Scheduler> scheduler_;
  std::unique_ptr<Lane> mutation_lane_;
  std::unique_ptr<Lane> read_pool_;
  std::unique_ptr<Lane> cancel_lane_;
  std::unique_ptr<Lane> shell_lane_;
  std::stop_source shutdown_stop_;
  std::mutex cancellations_mu_;
  bool shell_stopping_ = false;
  std::map<std::pair<ConnId, uint64_t>, std::shared_ptr<std::atomic<bool>>>
      shell_cancellations_;
  std::map<std::pair<ConnId, uint64_t>, std::shared_ptr<std::atomic<bool>>>
      save_cancellations_;
  Server* server_ = nullptr;

  std::mutex ops_mu_;
  struct Pending {
    std::string digest;
    std::vector<std::pair<ConnId, uint64_t>> waiters;
  };
  std::map<std::string, Pending> pending_ops_;

  std::mutex subs_mu_;
  std::set<ConnId> ui_connections_;
  // Owned by the transport loop, alongside debug dispatch and disconnect.
  std::optional<ConnId> trace_owner_;
  std::map<ConnId, std::string> subscriptions_;  // conn -> subscription id
  struct ViewBlob {
    const int fd;
    const uint64_t size;
    const std::string path;
    ViewBlob(int fd, uint64_t size, std::string path);
    ~ViewBlob();
    ViewBlob(const ViewBlob&) = delete;
    auto read(uint64_t offset, uint64_t limit) const -> std::string;
    static auto open(const std::string& path, const std::filesystem::path& root)
        -> std::shared_ptr<const ViewBlob>;
  };
  // Within the active run, a Card path, run-list entry and view name address
  // one window.
  struct ViewKey {
    CardPath card;
    std::variant<uint32_t, std::string> implementation;
    std::string name;
    auto operator<=>(const ViewKey&) const = default;
  };
  using ViewIndex = std::map<ViewKey, ViewUuid>;
  struct ViewSession {
    std::string run_id;
    ViewIndex::iterator key;
    std::shared_ptr<const ViewBlob> blob;
    Note opened;
    // The UI connections presenting the window. Each started at a view_open;
    // frames that open's worker queued ahead of it stay out of that
    // connection.
    struct Presenter {
      std::string subscription;
      std::weak_ptr<WorkerProc::ViewReceiver> endpoint;
      uint64_t request_id = 0;
    };
    std::map<ConnId, Presenter> presenters;
    struct Route {
      std::string card;
      std::weak_ptr<WorkerProc::ViewReceiver> endpoint;
    };
    std::map<ViewUuid, Route> routes;
    uint32_t mode = 0;
    uint32_t width = 0;
    uint32_t height = 0;
  };
  // Subscription selection and session lifecycle share subs_mu_.
  ViewIndex open_views_;
  std::map<ViewUuid, ViewSession> view_sessions_;
  std::optional<std::string> view_run_;  // The run whose Cards may open views
  std::set<std::string> view_run_records_;  // Its Cards that record views
  // A view whose session its run's end closed waits a short time for the
  // first picture from a UI connection that presented it.
  struct PendingPicture {
    History::ViewPicture picture;
    std::map<ConnId, std::string> presenters;  // conn -> subscription
    std::chrono::steady_clock::time_point deadline;
  };
  std::map<ViewUuid, PendingPicture> pending_pictures_;
  // Orders taking a pending picture and writing it against deleting a run's
  // pictures, so a deletion never sees one appear after it.
  std::mutex pictures_mu_;
  auto present_view(const ViewUuid& session, ViewSession& view,
                    const std::weak_ptr<WorkerProc::ViewReceiver>& endpoint,
                    uint64_t request_id) -> void;
  auto presented_view(const RequestIn& req, const ViewUuid& session)
      -> ViewSession*;
  auto add_view_route(const ViewUuid& session, ViewSession& view,
                      const CardPath& card,
                      const std::weak_ptr<WorkerProc::ViewReceiver>& endpoint)
      -> ViewUuid;
  auto remove_view_routes(
      const std::weak_ptr<WorkerProc::ViewReceiver>& endpoint) -> void;
  auto remove_view_route(const ViewUuid& session, ViewSession& view,
                         std::map<ViewUuid, ViewSession::Route>::iterator route)
      -> void;
  // freeze: the run ended, so presenting UIs replace the view with a picture.
  // record: they send that picture, and the core waits for it.
  auto end_view(const ViewUuid& session, const ViewSession& view, bool freeze,
                bool record) -> void;
  auto stop_presenting(ConnId conn) -> void;
  static auto view_uuid(const flatbuffers::String& value) -> ViewUuid;
  void reply_view_ack(const RequestIn& req);

  std::mutex view_mu_;
};

// Canonical request digests (all arguments except request_id, defaults
// expanded).
std::string request_digest(const Tsugumi::RPC::Request* req);

}  // namespace tsugumi
