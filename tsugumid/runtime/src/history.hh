// SQLite is the source of truth for runs, invocations, progress status, logs,
// artifacts references and last saved inputs. Writes go through one ordered,
// bounded writer thread; callbacks fire only after the transaction commits.
#pragma once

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
#include <shared_mutex>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

#include "model.hh"
#include "tsugumi/protocol/tsugumi_generated.h"
#include "tsugumi/util/sqlite.hh"

namespace tsugumi {

struct InvocationRecordData {
  InvocationSummaryData summary;
  std::vector<Value> inputs;   // only when record_io
  std::vector<Value> outputs;  // only when record_io
  std::vector<InputSourceData> input_sources;
  bool record_io = false;
};

// A Card of an accepted run and its declared ports, which the run's records
// name by index.
struct RunCardData {
  CardPath card;
  std::vector<std::string> inputs;
  std::vector<std::string> outputs;
  // Recorded for a run without a commit, where nothing else reproduces them;
  // a run with a commit reads them from its commit.
  std::string definition;
  std::vector<std::pair<std::string, std::string>> params;
};

struct RemoteJobRecord {
  InvocationSummaryData invocation;
  std::string instance;
  std::string spec;
  bool accepted = false;
  bool cancel_requested = false;
};

struct StoredValueMeta {
  std::string name;
  std::string bfbs;
  std::string root_type;
  uint64_t size_bytes = 0;
  struct Artifact {
    ArtifactKey id;
    // Its record while it is available; its size comes from its tree.
    std::optional<ArtifactData> record;
    std::string label;
    Tsugumi::Data::ArtifactState state;
  };
  std::vector<Artifact> artifacts;
  std::string hash;  // SHA-256 of the recorded bytes
  std::optional<std::string> inline_bytes;

};

struct LogEnd {
  std::string run_id;
  std::optional<CardPath> card;
  std::optional<uint64_t> invocation;
  LogStream stream;
  std::optional<uint64_t> end_offset;
  bool live = false;
};

struct LogRead {
  std::string text;
  uint64_t offset = 0;
  uint64_t next_offset = 0;
  uint64_t size = 0;
  uint64_t line_number = 1;
  bool starts_line = true;
  bool exists = false;
  bool truncated = false;
  std::optional<uint64_t> raw_size;
  bool reset = false;
  std::optional<uint64_t> log_truncated_at_bytes;
};

// Where a project's run history lives. The files it names stay in the
// project's .tsugumi (`state`). The database opens at `database`: the
// project's .tsugumi/runs.sqlite, or a folder on the shared VM's own disk,
// where commits are fast; there the project keeps a copy at `copy`
// (history_copy.hh).
struct HistoryPlace {
  std::filesystem::path database;
  std::filesystem::path state;
  std::filesystem::path copy;  // empty: the database is the project's own
};

class History {
 public:
  static void init_schema(sql::Db& db);
  // The History that opened a connection (null for one it did not open).
  static auto of(sql::Db& db) -> History*;
  // The resolved definition of a commit, which names the declared ports of
  // a run with that commit. Set once before the first record is written.
  using Definitions =
      std::function<std::shared_ptr<const Resolution>(const std::string&)>;
  void set_definitions(Definitions definitions) {
    definitions_ = std::move(definitions);
  }
  auto definition(const std::string& commit) const
      -> std::shared_ptr<const Resolution> {
    return definitions_ ? definitions_(commit) : nullptr;
  }
  // `fault` (tests only): "history_invocation" makes every invocation record
  // write fail.
  explicit History(HistoryPlace place, std::string fault = {});
  // A database in the project's .tsugumi.
  explicit History(const std::filesystem::path& db_path,
                   std::string fault = {})
      : History(HistoryPlace{db_path, db_path.parent_path(), {}},
                std::move(fault)) {}
  // With a copy, the last commits reach it before the database closes.
  ~History();
  // How often the project's copy follows the database while it changes.
  static constexpr std::chrono::seconds kCopyInterval{30};
  // Brings the project's copy up to date soon (a run ended); nothing
  // without a copy.
  void copy_soon();
  using Work = std::function<void(sql::Db&)>;
  // Commits reach the operating system before `done` (WAL, synchronous
  // NORMAL): a core that crashes keeps them, a machine that loses power may
  // lose the last ones. `durable` also waits for the disk, for a commit that
  // something outside the core acts on (a remote job released after its
  // result is recorded).
  // A deletion also waits for physical reclamation before acknowledging it.
  enum class Sync { normal, durable, reclaim };
  // Ordered async write. Blocks while the queue is full (backpressure).
  void submit(Work work, std::function<void(bool ok)> done = {},
              Sync sync = Sync::normal);
  // Synchronous write; throws Failed(persistence_failed) on error.
  void write_sync(const Work& work, Sync sync = Sync::normal);
  // Consistent read transaction on a dedicated reader connection.
  template <class F>
  auto read(F&& f) -> decltype(f(std::declval<sql::Db&>()));

  // --- write helpers (call inside a Work) ---
  static auto next_run_id(sql::Db& db) -> std::string;
  static void insert_run(sql::Db& db, const RunSummaryData& s);
  static void update_run(sql::Db& db, const RunStatusData& s);
  // The run's Card list, written when the run is accepted.
  static auto put_run_cards(sql::Db& db, const std::string& run_id,
                            const std::vector<RunCardData>& cards,
                            bool committed) -> void;
  // The Cards the run was accepted for and their enclosing Cards, as path
  // keys, with their _card.json for a run without a commit.
  static auto accepted_cards(sql::Db& db, const std::string& run_id)
      -> std::vector<std::pair<std::string, std::string>>;
  static auto start_execution(sql::Db& db, const InvocationSummaryData& s)
      -> uint64_t;
  static void put_status(sql::Db& db, const InvocationSummaryData& s);
  static auto put_batch(sql::Db& db, const RunBatchData& batch) -> void;
  static auto interrupt_batches(sql::Db& db, const std::string& run_id) -> void;
  static auto put_remote_job(sql::Db& db, const RemoteJobRecord& job) -> void;
  static auto has_remote_jobs(sql::Db& db) -> bool;
  void complete_invocation(sql::Db& db, const InvocationRecordData& r) const;
  // Writes a final record for an invocation whose own final record could not
  // be written (no values, no remote job release).
  static void record_unfinished(sql::Db& db, const InvocationRecordData& r);
  // Waits until every write submitted before this call has been committed or
  // failed.
  void flush();
  static auto put_last_input(sql::Db& db, const CardPath& card,
                             const std::string& run_id, uint64_t activation,
                             const std::vector<SavedInputGroup>& groups)
      -> void;
  static void put_artifact(sql::Db& db, const ArtifactData& a);
  // Where an artifact's files live, project relative.
  static auto artifact_location(const std::string& run_id, const CardPath& card,
                                uint64_t invocation, uint64_t counter)
      -> std::string;
  // Inspect a packed output using its export-validated reflection schema.
  // Debug calls verify the entire value separately before reading it.
  static auto output_artifacts(std::span<const Value> values)
      -> std::vector<OutputArtifactData>;
  static auto artifact_outputs(sql::Db& db, const ArtifactData& artifact)
      -> std::vector<std::pair<std::string, std::string>>;
  static auto output_artifact_ids(const types::Type& type, std::string_view bytes)
      -> std::set<ArtifactKey>;
  // A request digest (lowercase hexadecimal) as the bytes stored.
  static auto digest_blob(const std::string& hex) -> std::string;
  static void put_receipt(sql::Db& db, const std::string& op_id,
                          const std::string& kind, const std::string& digest,
                          const std::string& bytes);
  static auto open_live_logs() -> std::unique_ptr<sql::Db>;
  // Appends UTF-8 text to a log stream; returns the new end offsets per scope.
  static std::vector<LogEnd> append_log(sql::Db& db, const std::string& run_id,
                                 const CardPath& card, uint64_t invocation,
                                 LogStream stream, const std::string& text);
  static auto mark_log_truncated(sql::Db& db, const std::string& run_id,
                                 const CardPath& card, uint64_t invocation,
                                 uint64_t limit_bytes, bool build = false) -> void;
  // Run level journal lines (no card).

  // --- reads ---
  static std::optional<RunSummaryData> run(sql::Db& db,
                                           const std::string& run_id);
  static std::optional<RunSummaryData> latest_run(sql::Db& db);
  struct ReceiptRow {
    std::string kind;
    std::string digest;
    std::string bytes;
    bool pending = false;
  };
  static std::optional<ReceiptRow> receipt(sql::Db& db,
                                           const std::string& op_id);
  // Each Card's latest invocation of a run, completed or in progress.
  static std::vector<InvocationSummaryData> latest_invocations(
      sql::Db& db, const std::string& run_id);
  // The latest activation for each Card, including a batch with no invocations.
  static auto latest_batches(sql::Db& db, const std::string& run_id,
                             const std::optional<CardPath>& card = std::nullopt)
      -> std::vector<RunBatchData>;
  static std::vector<InvocationSummaryData> invocations(
      sql::Db& db, const std::string& run_id, const CardPath& card,
      uint64_t after, uint64_t limit);
  static std::optional<InvocationRecordData> invocation(
      sql::Db& db, const std::string& run_id, const CardPath& card, uint64_t n);
  static std::optional<InvocationSummaryData> status(sql::Db& db,
                                                     const std::string& run_id,
                                                     const CardPath& card,
                                                     uint64_t n);
  static std::optional<uint64_t> latest_invocation(sql::Db& db,
                                                   const std::string& run_id,
                                                   const CardPath& card,
                                                   bool include_status);
  static std::optional<uint64_t> latest_completed(sql::Db& db,
                                                  const std::string& run_id,
                                                  const CardPath& card);
  static bool run_has_card(sql::Db& db, const std::string& run_id,
                           const CardPath& card);
  // The recorded Cards inside a Card in Card, as path keys.
  static std::vector<std::string> inner_cards(sql::Db& db,
                                              const std::string& run_id,
                                              const CardPath& card);
  struct Aggregate {
    uint64_t calls = 0;
    uint64_t succeeded = 0;
    uint64_t failed = 0;
    uint64_t cancelled = 0;
  };
  static Aggregate aggregate(sql::Db& db, const std::string& run_id,
                             const CardPath& card);
  static std::optional<FailureData> latest_failure(sql::Db& db,
                                                   const std::string& run_id,
                                                   const CardPath& card);
  static auto value_metas(sql::Db& db, const std::string& run_id,
                          const CardPath& card, uint64_t n, bool input,
                          size_t& inline_budget) -> std::vector<StoredValueMeta>;
  // A page of a stored value: its bytes from `offset` (at most `limit`), with
  // the value's size and SHA-256 (stored with it, so nothing else is read).
  struct ValuePage {
    std::string bytes;
    uint64_t size = 0;
    std::string hash;
  };
  static std::optional<ValuePage> value_page(
      sql::Db& db, const std::string& run_id, const CardPath& card, uint64_t n,
      bool input, const std::string& port, uint64_t offset, uint64_t limit);
  struct LastInput {
    std::string run_id;
    uint64_t invocation;  // Activation that saved the groups.
    std::vector<SavedInputGroup> groups;
  };
  static std::optional<LastInput> last_input(sql::Db& db, const CardPath& card);
  // Rewrites the stage times etc. of a completed invocation (the save stage
  // ends after its own write).
  static void update_detail(sql::Db& db, const InvocationSummaryData& s);
  // Latest saved group of one port, whichever activation consumed it (an
  // `any` Card consumes one port per activation).
  static auto put_last_port_input(sql::Db& db, const CardPath& card,
                                  const std::string& run_id,
                                  uint64_t activation,
                                  const SavedInputGroup& group) -> void;
  static std::optional<LastInput> last_port_input(sql::Db& db,
                                                  const CardPath& card,
                                                  const std::string& port);
  static std::optional<ArtifactData> artifact(sql::Db& db,
                                              const std::string& artifact_id);
  static auto transient_artifacts(sql::Db& db, const std::string& run_id)
      -> std::vector<ArtifactData>;
  static std::vector<ArtifactData> artifacts(
      sql::Db& db, const std::string& run_id,
      const std::optional<CardPath>& card, std::optional<uint64_t> invocation,
      const std::string& after, uint64_t limit);
  static std::vector<RunSummaryData> runs_page(sql::Db& db,
                                               std::optional<CardPath> card,
                                               bool artifacts_only,
                                               int64_t below_seq,
                                               int64_t max_seq, uint64_t limit,
                                               std::vector<int64_t>* seqs);
  static int64_t max_run_seq(sql::Db& db);
  static std::vector<std::string> unfinished_runs(sql::Db& db);
  static auto read_log(sql::Db& db, const std::string& run_id,
                       const std::optional<CardPath>& card,
                       std::optional<uint64_t> invocation, LogStream stream,
                       uint64_t offset, bool tail, uint64_t limit,
                       std::optional<uint64_t> before, bool terminal,
                       std::optional<uint64_t> since) -> LogRead;

  // Cursors carry a paging position.
  std::string make_cursor(int64_t hi, const std::string& after) const;
  // Returns {hi, after} or throws Failed(invalid_cursor).
  std::pair<int64_t, std::string> open_cursor(const std::string& cursor) const;

  const std::filesystem::path& path() const { return path_; }

  // A picture a UI took of a run's view when the run ended. The Card, the
  // run-list entry and the view name identify the view within its run.
  struct ViewPicture {
    std::string run_id;
    std::string session;
    std::string card;  // path_key of the Card path
    uint32_t implementation_index = 0;
    std::string implementation_label;  // empty: the entry has no label
    std::string name;
    uint32_t mode = 0;
    uint32_t width = 0;
    uint32_t height = 0;
    std::string png;  // empty in a listing
  };
  // Records the first picture of a view; false when the run is gone or the
  // view already has one.
  static auto put_view_picture(sql::Db& db, const ViewPicture& picture) -> bool;
  static auto view_pictures(sql::Db& db, const std::string& run_id)
      -> std::vector<ViewPicture>;
  static auto view_picture(sql::Db& db, const std::string& run_id,
                           const std::string& session)
      -> std::optional<std::string>;

  using Checkpoint = CheckpointData;
  static auto put_checkpoint(sql::Db& db, const Checkpoint& checkpoint)
      -> void;
  // In the order reached.
  static auto checkpoints(sql::Db& db, const std::string& run_id)
      -> std::vector<Checkpoint>;
  static auto checkpoint(sql::Db& db, const std::string& run_id,
                         const CardPath& card, uint64_t invocation)
      -> std::optional<Checkpoint>;

  static auto delete_category(sql::Db& db, const std::string& run_id,
                              Tsugumi::RPC::RunRecordCategory category) -> void;

  // Deletes the finished runs that ended before the cutoff (all when omitted)
  // from .tsugumi/runs.sqlite.
  static auto delete_runs(sql::Db& db, std::optional<int64_t> ended_before,
                          uint64_t* file_bytes = nullptr)
      -> std::vector<std::string>;

 private:
  struct ReaderLease {
    History* owner = nullptr;
    std::unique_ptr<sql::Db> db;
    ~ReaderLease() {
      if (owner && db) owner->release_reader(std::move(db));
    }
    sql::Db& operator*() const { return *db; }
  };
  void writer_loop();
  ReaderLease acquire_reader();
  void release_reader(std::unique_ptr<sql::Db> db);

  // Each connection knows its History and the folder of its files
  // (sqlite3_set_clientdata).
  void attach(sql::Db& db);
  // Writes the project's copy: a new copy mark, then a snapshot holding it.
  // `writer`: through the writer thread (false while it is not running).
  void write_copy(bool writer);
  void copier_loop();
  HistoryPlace place_;
  std::filesystem::path path_;
  std::string fault_;
  Definitions definitions_;
  // The commits since the project's copy was last written.
  std::atomic<uint64_t> commits_{0};
  uint64_t copied_commits_ = 0;
  int64_t copied_seq_ = 0;  // the mark of the project's current copy
  std::mutex copy_mu_;
  std::condition_variable copy_cv_;
  bool copy_requested_ = false;
  bool copy_stopping_ = false;
  std::thread copier_;
  std::unique_ptr<sql::Db> writer_db_;
  std::mutex wmu_;
  std::condition_variable wcv_;
  std::condition_variable wspace_;
  struct Queued {
    Work work;
    std::function<void(bool)> done;
    Sync sync;
  };
  std::deque<Queued> wq_;
  bool stopping_ = false;
  std::thread writer_;
  std::shared_mutex file_readers_;
  std::mutex rmu_;
  std::vector<std::unique_ptr<sql::Db>> reader_pool_;
  struct LogPosition {
    uint64_t offset = 0;
    uint64_t newlines = 0;
  };
  // Progress of running invocations after their persisted start (stage
  // changes are not written; queries see them through overlay()).
  std::mutex live_mu_;
  std::map<std::string, InvocationSummaryData> live_;
  // When each running invocation last wrote output or build log.
  std::map<std::string, int64_t> last_output_;

 public:
  void set_live(const InvocationSummaryData& s);
  // An invocation wrote output or build log now.
  void note_output(const std::string& run_id, const CardPath& card,
                   uint64_t invocation);
  // `s` with when it last wrote output.
  auto with_output(InvocationSummaryData s) -> InvocationSummaryData;
  void clear_live(const InvocationSummaryData& s);
  // The progress of a run's running invocations.
  std::vector<InvocationSummaryData> live(const std::string& run_id);
  // Replaces a persisted in-progress status with its current progress.
  void overlay(InvocationSummaryData& s);
};

template <class F>
auto History::read(F&& f) -> decltype(f(std::declval<sql::Db&>())) {
  std::shared_lock lock(file_readers_);
  auto lease = acquire_reader();
  sql::Transaction t(*lease, false);
  return f(*lease);
}

}  // namespace tsugumi
