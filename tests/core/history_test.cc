#include "history.hh"

#include <gtest/gtest.h>
#include <zstd.h>

#include "tsugumi/protocol/runtime_state_generated.h"
#include "tsugumi/util/crypto.hh"
#include "tsugumi/util/flat_file.hh"
#include "tsugumi/util/fs.hh"
#include "wire.hh"

namespace tsugumi {
namespace {

TEST(RunHistory, CompactsRepliesWithoutLosingOperationIdentity) {
  namespace R = Tsugumi::RPC;
  const auto directory = std::filesystem::temp_directory_path() /
                         ("tsugumi-receipts-" + crypto::uuid4());
  std::filesystem::create_directory(directory);
  struct Cleanup {
    std::filesystem::path path;
    ~Cleanup() { std::filesystem::remove_all(path); }
  } cleanup{directory};
  History history(directory / "runs.sqlite");
  flatbuffers::FlatBufferBuilder builder;
  const auto marker = wire::failure(
      builder, FailureData::make(FailureKind::interrupted, "unknown outcome"));
  builder.Finish(
      R::CreateOperationReceipt(builder, builder.CreateString("uncertain"),
                                R::ReceiptValue::Failure, marker.Union()));
  const std::string uncertain(
      reinterpret_cast<const char*>(builder.GetBufferPointer()),
      builder.GetSize());
  const std::string large(1200 * 1024, 'x');
  history.write_sync([&](sql::Db& db) {
    History::put_receipt(db, "uncertain", "shell", "request-1", uncertain);
    History::put_receipt(db, "old", "run", "request-2", large);
    History::put_receipt(db, "new", "version", "request-3", large);
  });
  history.read([&](sql::Db& db) {
    const auto expired = History::receipt(db, "old");
    ASSERT_TRUE(expired);
    EXPECT_EQ(expired->digest, "request-2");
    const auto* receipt =
        flatbuffers::GetRoot<R::OperationReceipt>(expired->bytes.data());
    ASSERT_NE(receipt->result_as_Failure(), nullptr);
    EXPECT_EQ(receipt->result_as_Failure()->kind(),
              FailureKind::operation_conflict);
    const auto recent = History::receipt(db, "new");
    const auto pending = History::receipt(db, "uncertain");
    ASSERT_TRUE(recent && pending);
    EXPECT_EQ(recent->bytes, large);
    EXPECT_EQ(pending->bytes, uncertain);
  });
}

TEST(RunHistory, InvocationsShareTheirExactWorkerProbeSetAndOmitEmptyWaiting) {
  const auto root = std::filesystem::temp_directory_path() /
                    ("tsugumi-probe-sets-" + crypto::uuid4());
  std::filesystem::create_directory(root);
  struct Cleanup {
    std::filesystem::path path;
    ~Cleanup() { std::filesystem::remove_all(path); }
  } cleanup{root};
  History history(root / "runs.sqlite");
  history.write_sync([&](sql::Db& db) {
    RunSummaryData run;
    run.status.state = RunState::succeeded;
    for (int i = 1; i <= 2; ++i) {
      run.status.run_id = std::to_string(i);
      run.status.ended_at = i;
      History::insert_run(db, run);
    }
    InvocationRecordData record;
    auto& s = record.summary;
    s.run_id = "1";
    s.card = {"work"};
    s.worker_probes.resize(2);
    s.worker_probes[0].worker = "local";
    s.worker_probes[0].score = 2.5;
    s.worker_probes[1].worker = "remote";
    s.worker_probes[1].failure = "offline";
    for (size_t i = 1; i <= 3; ++i) {
      s.invocation = i;
      if (i == 3) {
        s.worker_probes[1].failure = "timed out";
        s.waiting = {{"input", {{{"parent"}, "output"}}}};
      }
      History::put_status(db, s);
      history.complete_invocation(db, record);
    }
    s.card = {"other"};
    history.complete_invocation(db, record);
    s.run_id = "2";
    history.complete_invocation(db, record);
  });
  history.read([&](sql::Db& db) {
    auto count = db.prepare("SELECT COUNT(*) FROM run_probe_sets");
    ASSERT_TRUE(count.step());
    EXPECT_EQ(count.u64(0), 4u);
    auto files = db.prepare(
        "SELECT COUNT(*) FROM history_files WHERE path LIKE '%.probes.fb'");
    ASSERT_TRUE(files.step());
    EXPECT_EQ(files.u64(0), 4u);
    for (size_t i = 1; i <= 3; ++i) {
      auto waiting = db.prepare(
          "SELECT waiting IS NULL FROM invocations "
          "WHERE run_id='1' AND card='work' AND invocation=?");
      ASSERT_TRUE(waiting.bind(1, static_cast<int>(i)).step());
      EXPECT_EQ(waiting.i64(0), i < 3);
      const auto row = History::invocation(db, "1", {"work"}, i);
      ASSERT_TRUE(row);
      const auto& s = row->summary;
      ASSERT_EQ(s.worker_probes.size(), 2u);
      EXPECT_EQ(s.worker_probes[0].worker, "local");
      EXPECT_EQ(s.worker_probes[0].score, 2.5);
      EXPECT_EQ(s.worker_probes[1].worker, "remote");
      EXPECT_EQ(s.worker_probes[1].failure, i < 3 ? "offline" : "timed out");
      if (i < 3) {
        EXPECT_TRUE(s.waiting.empty());
      } else {
        ASSERT_EQ(s.waiting.size(), 1u);
        EXPECT_EQ(s.waiting.front().port, "input");
        ASSERT_EQ(s.waiting.front().upstream.size(), 1u);
        EXPECT_EQ(s.waiting.front().upstream.front().card, CardPath{"parent"});
      }
    }
  });
  history.write_sync(
      [](sql::Db& db) {
        EXPECT_EQ(History::delete_runs(db, 2), std::vector<std::string>{"1"});
      },
      History::Sync::reclaim);
  history.read([](sql::Db& db) {
    auto sets = db.prepare("SELECT run_id FROM run_probe_sets");
    ASSERT_TRUE(sets.step());
    EXPECT_EQ(sets.text(0), "2");
    EXPECT_FALSE(sets.step());
    const auto remaining = History::invocation(db, "2", {"other"}, 3);
    ASSERT_TRUE(remaining);
    ASSERT_EQ(remaining->summary.worker_probes.size(), 2u);
    EXPECT_EQ(remaining->summary.worker_probes.back().failure, "timed out");
  });
}

TEST(RunHistory, InvocationDetailFrameRoundTripsThroughStatusListAndRecord) {
  namespace S = Tsugumi::State;
  const auto root = std::filesystem::temp_directory_path() /
                    ("tsugumi-invocation-detail-" + crypto::uuid4());
  std::filesystem::create_directory(root);
  struct Cleanup {
    std::filesystem::path path;
    ~Cleanup() { std::filesystem::remove_all(path); }
  } cleanup{root};
  History history(root / "runs.sqlite");
  InvocationRecordData record;
  auto& s = record.summary;
  s.run_id = "1";
  s.card = {"step"};
  s.invocation = 1;
  s.worker_reused = false;
  history.write_sync([&](sql::Db& db) {
    History::put_status(db, s);
    s.ready_at = 100;
    History::update_detail(db, s);
    const auto status = History::status(db, "1", {"step"}, 1);
    ASSERT_TRUE(status);
    EXPECT_EQ(status->ready_at, s.ready_at);
    EXPECT_EQ(status->worker_reused, s.worker_reused);
    s.outputs_sent = {"next"};
    history.complete_invocation(db, record);
  });
  history.read([&](sql::Db& db) {
    S::InvocationDetailT detail;
    detail.worker_reused = false;
    detail.ready_at = 100;
    detail.outputs_sent = {"next"};
    const auto expected = flat::encode<S::InvocationDetail>(detail);
    auto row = db.prepare("SELECT detail FROM invocations");
    ASSERT_TRUE(row.step());
    const auto packed = row.blob(0);
    ASSERT_EQ(ZSTD_getFrameContentSize(packed.data(), packed.size()),
              expected.size());
    std::string plain(expected.size(), '\0');
    ASSERT_EQ(ZSTD_decompress(plain.data(), plain.size(), packed.data(),
                              packed.size()),
              plain.size());
    EXPECT_EQ(plain, expected);
    const auto list = History::invocations(db, "1", {"step"}, 0, 1);
    ASSERT_EQ(list.size(), 1u);
    EXPECT_EQ(list.front().outputs_sent, s.outputs_sent);
    const auto stored = History::invocation(db, "1", {"step"}, 1);
    ASSERT_TRUE(stored);
    EXPECT_EQ(stored->summary.outputs_sent, s.outputs_sent);
    EXPECT_EQ(stored->summary.worker_reused, s.worker_reused);
  });
  history.write_sync([](sql::Db& db) {
    db.exec("UPDATE invocations SET detail=substr(detail,1,length(detail)-1)");
  });
  history.read([](sql::Db& db) {
    EXPECT_THROW(History::invocation(db, "1", {"step"}, 1), sql::Error);
  });
}

TEST(RunHistory, JournalTerminalPagesMatchIndexedOutputInEveryScope) {
  auto db = History::open_live_logs();
  // A redraw in the first storage chunk and a scalar split across chunks.
  const std::string entry = "ab\rX" + std::string(65531, 'z') + "雪\nend";
  for (auto stream : {LogStream::journal, LogStream::output}) {
    History::append_log(*db, "run", {"a"}, 1, stream, entry);
    History::append_log(*db, "run", {"b"}, 1, stream, "é\n");
    History::append_log(*db, "run", {"a"}, 2, stream, "\rΩ\n");
  }
  for (int scope = 0; scope < 3; ++scope) {
    std::optional<CardPath> card;
    std::optional<uint64_t> invocation;
    if (scope > 0) card = CardPath{"a"};
    if (scope == 2) invocation = 1;
    auto compare = [&](uint64_t offset, bool tail,
                       std::optional<uint64_t> before,
                       std::optional<uint64_t> since) {
      auto page = [&](LogStream stream) {
        return History::read_log(*db, "run", card, invocation, stream, offset,
                                 tail, 256, before, true, since);
      };
      const auto actual = page(LogStream::journal);
      const auto indexed = page(LogStream::output);
      EXPECT_EQ(actual.text, indexed.text);
      EXPECT_EQ(actual.raw_size, indexed.raw_size);
      EXPECT_EQ(actual.size, indexed.size);
      EXPECT_EQ(actual.offset, indexed.offset);
      EXPECT_EQ(actual.next_offset, indexed.next_offset);
      EXPECT_EQ(actual.starts_line, indexed.starts_line);
      EXPECT_EQ(actual.line_number, indexed.line_number);
      EXPECT_EQ(actual.truncated, indexed.truncated);
      EXPECT_EQ(actual.reset, indexed.reset);
    };
    compare(0, false, {}, {});
    compare(4 * 4095, false, {}, {});
    compare(0, false, 4 * 4097, {});
    compare(0, true, {}, {});
    compare(0, false, {}, 65536);
    compare(0, false, {}, entry.size());
  }
  for (const auto* table : {"log_terminal_tiles", "log_terminal_ends"}) {
    auto rows =
        db->prepare(std::string("SELECT 1 FROM ") + table + " WHERE stream=?");
    EXPECT_FALSE(rows.bind(1, static_cast<int>(LogStream::journal)).step());
  }
}

TEST(RunHistory, FrameRolloversAndOpenTailMatchLivePages) {
  const auto root = std::filesystem::temp_directory_path() /
                    ("tsugumi-log-frames-" + crypto::uuid4());
  std::filesystem::create_directory(root);
  struct Cleanup {
    std::filesystem::path path;
    ~Cleanup() { std::filesystem::remove_all(path); }
  } cleanup{root};
  auto live = History::open_live_logs();
  auto history = std::make_unique<History>(root / "runs.sqlite");
  const auto stream = LogStream::output;
  std::string raw;
  bool reject_next = false;
  auto append = [&](const CardPath& card, uint64_t invocation,
                    std::string text) {
    history->write_sync([&](sql::Db& db) {
      if (std::exchange(reject_next, false))
        sqlite3_commit_hook(db.get(), [](void*) { return 1; }, nullptr);
      else
        sqlite3_commit_hook(db.get(), nullptr, nullptr);
      History::append_log(db, "1", card, invocation, stream, text);
    });
    History::append_log(*live, "1", card, invocation, stream, text);
    raw += text;
  };
  auto compare = [&](std::optional<CardPath> card, std::optional<uint64_t> inv,
                     bool terminal, bool tail, uint64_t offset,
                     std::optional<uint64_t> before,
                     std::optional<uint64_t> since) {
    auto get = [&](sql::Db& db) {
      return History::read_log(db, "1", card, inv, stream, offset, tail, 37,
                               before, terminal, since);
    };
    const auto expected = get(*live);
    const auto actual = history->read(get);
    EXPECT_EQ(actual.text, expected.text);
    EXPECT_EQ(actual.size, expected.size);
    EXPECT_EQ(actual.raw_size, expected.raw_size);
    EXPECT_EQ(actual.offset, expected.offset);
    EXPECT_EQ(actual.next_offset, expected.next_offset);
    EXPECT_EQ(actual.line_number, expected.line_number);
    EXPECT_EQ(actual.starts_line, expected.starts_line);
    EXPECT_EQ(actual.truncated, expected.truncated);
    EXPECT_EQ(actual.exists, expected.exists);
    EXPECT_EQ(actual.reset, expected.reset);
  };
  append({"a"}, 1, "雪\n");
  compare({}, {}, true, true, 0, {}, {});
  append({"b"}, 1, std::string(65531, 'x'));
  compare({}, {}, true, true, 0, {}, {});
  // Reject the commit that would replace the tail with a sealed frame.
  reject_next = true;
  append({"a"}, 1, "é🌱\rΩ\n");
  compare({}, {}, true, true, 0, {}, {});
  // Reopen while there is both a sealed frame and a readable raw tail.
  const auto tail_path = history->read([&](sql::Db& db) {
    auto row = db.prepare("SELECT path FROM log_tails");
    row.step();
    return root / row.text(0);
  });
  history.reset();
  const auto tail_bytes = fs::read_file_or_throw(tail_path);
  fs::write_atomic(tail_path, tail_bytes + "unpublished");
  history = std::make_unique<History>(root / "runs.sqlite");
  EXPECT_EQ(fs::read_file_or_throw(tail_path), tail_bytes);
  compare({}, {}, false, false, 65530, {}, {});
  append({"a"}, 2, std::string(65536, 'y') + "\ré\nend");
  compare({}, {}, false, false, 0, 65541, {});
  for (const bool terminal : {false, true}) {
    compare({}, {}, terminal, true, 0, {}, {});
    compare(CardPath{"a"}, {}, terminal, true, 0, {}, {});
    compare(CardPath{"a"}, 1, terminal, false, 0, {}, {});
    compare(CardPath{"b"}, 1, terminal, true, 0, {}, {});
  }
  compare({}, {}, true, false, 0, {}, 65536);
  InvocationRecordData record;
  record.summary.run_id = "1";
  record.summary.card = {"a"};
  record.summary.invocation = 2;
  record.summary.state = CardState::succeeded;
  history->write_sync(
      [&](sql::Db& db) { history->complete_invocation(db, record); });
  compare({}, {}, true, false, 0, {}, 65536);
  uint64_t first_payload = 0;
  history->read([&](sql::Db& db) {
    EXPECT_FALSE(db.prepare("SELECT 1 FROM log_tails").step());
    EXPECT_FALSE(
        db.prepare("SELECT 1 FROM sqlite_schema WHERE name IN "
                   "('logs_run','logs_card','logs_inv','log_terminal_tiles')")
            .step());
    auto rows = db.prepare(
        "SELECT offset,prefix,packed,plain,lf FROM log_frames ORDER BY offset");
    std::string decoded;
    size_t count = 0;
    const auto path = root / "runs/1/logs/output.log";
    while (rows.step()) {
      const auto bytes =
          fs::read_range(path, rows.u64(0) + rows.u64(1), rows.u64(2));
      if (!count) first_payload = rows.u64(0) + rows.u64(1);
      ASSERT_TRUE(bytes);
      ASSERT_EQ(ZSTD_findFrameCompressedSize(bytes->data(), bytes->size()),
                bytes->size());
      std::string frame(rows.u64(3), '\0');
      EXPECT_LE(frame.size(), 65536u);
      if (count < 2) EXPECT_EQ(frame.size(), 65536u);
      ASSERT_EQ(ZSTD_decompress(frame.data(), frame.size(), bytes->data(),
                                bytes->size()),
                frame.size());
      EXPECT_EQ(std::ranges::count(frame, '\n'),
                static_cast<int64_t>(rows.u64(4)));
      decoded += frame;
      ++count;
    }
    EXPECT_EQ(count, 3u);
    EXPECT_EQ(decoded, raw);
    EXPECT_LT(std::filesystem::file_size(path), raw.size() / 2);
  });
  // The cold tail of either representation never opens the first text frame.
  history.reset();
  const auto path = root / "runs/1/logs/output.log";
  auto damaged = fs::read_file_or_throw(path);
  damaged.at(first_payload) = 0;
  fs::write_atomic(path, damaged);
  history = std::make_unique<History>(root / "runs.sqlite");
  compare({}, {}, false, true, 0, {}, {});
  compare({}, {}, true, true, 0, {}, {});
  EXPECT_THROW(compare({}, {}, false, false, 0, {}, {}), Failed);
}

TEST(RunHistory, NotebookFailurePositionRoundtrip) {
  auto failure = FailureData::make(FailureKind::worker_failed,
                                   "calculation: ZeroDivisionError\nTraceback");
  failure.args = {
      {"source", "src/notebook.py"}, {"line", "8"}, {"cell", "calculation"}};
  const auto restored = FailureData::from_bytes(failure.to_bytes());
  ASSERT_TRUE(restored);
  EXPECT_EQ(restored->args, failure.args);
  EXPECT_EQ(restored->diagnostic, failure.diagnostic);
  EXPECT_EQ(restored->kind, failure.kind);
}

TEST(RunHistory, ArtifactRowsAndSavedInputSchemaSurviveDatabaseRestart) {
  const auto directory = std::filesystem::temp_directory_path() /
                         ("tsugumi-history-" + crypto::uuid4());
  std::filesystem::create_directories(directory);
  struct Cleanup {
    std::filesystem::path path;
    ~Cleanup() { std::filesystem::remove_all(path); }
  } cleanup{directory};
  const auto database = directory / "runs.sqlite";
  const ArtifactKey id(16, '\0');
  const std::string bytes("\0\xff\x80\xc3(\n", 6);
  const Value value{"value", nullptr, bytes, "schema-id"};
  {
    History original(database);
    RunSummaryData run;
    run.status.run_id = "1";
    run.status.state = RunState::succeeded;
    InvocationRecordData record;
    record.summary.run_id = "1";
    record.summary.card = {"card"};
    record.summary.invocation = 1;
    record.summary.state = CardState::succeeded;
    record.record_io = true;
    record.inputs = {value};
    record.outputs = {value};
    original.write_sync([&](sql::Db& db) {
      History::insert_run(db, run);
      History::put_artifact(db, {id,
                                 "1",
                                 {"card"},
                                 1,
                                 2,
                                 0,
                                 true,
                                 ".tsugumi/artifacts/1/card/@1/example",
                                 123,
                                 "tree:digest"});
      original.complete_invocation(db, record);
      History::put_last_input(db, {"card"}, "1", 1, {{"value", false, {value}}});
    });
  }
  History restored(database);
  restored.read([&](sql::Db& db) {
    for (const bool input : {false, true}) {
      size_t budget = 0;
      const auto values = History::value_metas(db, "1", {"card"}, 1, input, budget);
      ASSERT_EQ(values.size(), 1u);
      EXPECT_EQ(values[0].hash, crypto::sha256_hex(bytes));
      EXPECT_TRUE(values[0].artifacts.empty());
    }
    const auto saved = History::last_input(db, {"card"});
    ASSERT_TRUE(saved);
    EXPECT_EQ(saved->groups.at(0).values.at(0).schema, "schema-id");
    EXPECT_EQ(saved->groups.at(0).values.at(0).bytes, value.bytes);
    const auto artifact = History::artifact(db, id);
    ASSERT_TRUE(artifact);
    EXPECT_EQ(artifact->size_bytes, 123u);
    EXPECT_EQ(artifact->tree_hash, "tree:digest");
  });
}

TEST(RunHistory, RoundTripPreservesEveryRunFieldIncludingCommit) {
  const auto directory = std::filesystem::temp_directory_path() /
                         ("tsugumi-history-" + crypto::uuid4());
  std::filesystem::create_directories(directory);
  struct Cleanup {
    std::filesystem::path path;
    ~Cleanup() { std::filesystem::remove_all(path); }
  } cleanup{directory};
  History original(directory / "original.sqlite");
  History restored(directory / "original.sqlite");
  for (const auto state :
       {RunState::succeeded, RunState::failed, RunState::cancelled}) {
    RunSummaryData input;
    input.status.run_id = std::to_string(static_cast<int>(state) + 1);
    input.status.state = state;
    input.status.partial_run = true;
    input.status.uses_partial_result = true;
    input.status.rev = 17;
    input.status.execution_rev = 13;
    input.status.accepted_at = 100;
    input.status.started_at = 200;
    input.status.ended_at = 300;
    input.status.commit = "a1234567890123456789012345678901234567890";
    if (state != RunState::succeeded) {
      input.status.failure = FailureData::make(
          FailureKind::cancelled, "diagnostic", {{"reason", "test"}});
      input.status.failure->current_rev = 19;
      input.status.failure->retry_after_ms = 50;
    }
    input.source_hash = "source fingerprint";
    input.target = {"scope", "card"};
    input.propagate = false;
    original.write_sync([&](sql::Db& db) {
      History::insert_run(db, input);
      History::put_artifact(
          db,
          {crypto::uuid4().substr(0, 16), *input.status.run_id, input.target, 1,
           1, 0, true, ".tsugumi/artifacts/test", 123, "tree:digest"});
    });
    const auto before = original.read(
        [&](sql::Db& db) { return History::run(db, *input.status.run_id); });
    const auto after = restored.read(
        [&](sql::Db& db) { return History::run(db, *input.status.run_id); });
    ASSERT_TRUE(before);
    ASSERT_TRUE(after);
    EXPECT_EQ(after->status.run_id, before->status.run_id);
    EXPECT_EQ(after->status.state, before->status.state);
    EXPECT_TRUE(after->status.partial_run);
    EXPECT_TRUE(after->status.uses_partial_result);
    flatbuffers::FlatBufferBuilder builder;
    builder.Finish(wire::run_summary(builder, *after));
    const auto* exposed = flatbuffers::GetRoot<Tsugumi::RPC::RunSummary>(
        builder.GetBufferPointer());
    EXPECT_TRUE(exposed->status()->partial_run());
    EXPECT_TRUE(exposed->status()->uses_partial_result());
    EXPECT_EQ(after->status.rev, before->status.rev);
    EXPECT_EQ(after->status.execution_rev, before->status.execution_rev);
    EXPECT_EQ(after->status.accepted_at, before->status.accepted_at);
    EXPECT_EQ(after->status.started_at, before->status.started_at);
    EXPECT_EQ(after->status.ended_at, before->status.ended_at);
    EXPECT_EQ(after->status.commit, before->status.commit);
    ASSERT_EQ(after->status.failure.has_value(),
              before->status.failure.has_value());
    if (before->status.failure) {
      EXPECT_EQ(after->status.failure->kind, before->status.failure->kind);
      EXPECT_EQ(after->status.failure->args, before->status.failure->args);
      EXPECT_EQ(after->status.failure->diagnostic,
                before->status.failure->diagnostic);
      EXPECT_EQ(after->status.failure->current_rev,
                before->status.failure->current_rev);
      EXPECT_EQ(after->status.failure->retry_after_ms,
                before->status.failure->retry_after_ms);
    }
    EXPECT_EQ(after->source_hash, before->source_hash);
    EXPECT_EQ(after->target, before->target);
    EXPECT_EQ(after->propagate, before->propagate);
    // Both readers use kRunSummaryColumns; the cursor sequence follows the two
    // flags.
    for (auto* history : {&original, &restored}) {
      history->read([&](sql::Db& db) {
        const auto max = History::max_run_seq(db);
        std::vector<int64_t> seqs;
        const auto page =
            History::runs_page(db, input.target, true, max + 1, max, 1, &seqs);
        ASSERT_EQ(page.size(), 1u);
        EXPECT_EQ(seqs, std::vector<int64_t>{max});
        EXPECT_EQ(page[0].status.run_id, input.status.run_id);
        EXPECT_EQ(page[0].status.commit, input.status.commit);
        EXPECT_TRUE(page[0].status.partial_run);
        EXPECT_TRUE(page[0].status.uses_partial_result);
        const auto next =
            History::runs_page(db, input.target, true, seqs[0], max, 1, &seqs);
        if (max == 1)
          EXPECT_TRUE(next.empty());
        else {
          ASSERT_EQ(next.size(), 1u);
          EXPECT_NE(next[0].status.run_id, input.status.run_id);
          EXPECT_EQ(seqs.back(), max - 1);
        }
      });
    }
  }
}

TEST(RunHistory, SavedInputProvenanceSurvivesBothSnapshotPathsAndReplacement) {
  const auto directory = std::filesystem::temp_directory_path() /
                         ("tsugumi-history-" + crypto::uuid4());
  std::filesystem::create_directories(directory);
  struct Cleanup {
    std::filesystem::path path;
    ~Cleanup() { std::filesystem::remove_all(path); }
  } cleanup{directory};
  History history(directory / "history.sqlite");
  for (const bool partial : {true, false}) {
    SavedInputGroup group{"in", true, {}, partial};
    history.write_sync([&](sql::Db& db) {
      History::put_last_input(db, {"card"}, "run", 1, {group});
      History::put_last_port_input(db, {"card"}, "run", 1, group);
    });
    history.read([&](sql::Db& db) {
      const auto all = History::last_input(db, {"card"});
      const auto port = History::last_port_input(db, {"card"}, "in");
      ASSERT_TRUE(all);
      ASSERT_TRUE(port);
      EXPECT_EQ(all->groups.at(0).partial_result, partial);
      EXPECT_EQ(port->groups.at(0).partial_result, partial);
    });
  }
}

TEST(RunHistory, RetriedDeletionReturnsEachRunOnce) {
  const auto directory = std::filesystem::temp_directory_path() /
                         ("tsugumi-history-" + crypto::uuid4());
  std::filesystem::create_directories(directory);
  struct Cleanup {
    std::filesystem::path path;
    ~Cleanup() { std::filesystem::remove_all(path); }
  } cleanup{directory};
  int commits = 0;
  History history(directory / "history.sqlite");
  history.write_sync([&](sql::Db& db) {
    RunSummaryData run;
    run.status.run_id = "1";
    run.status.state = RunState::succeeded;
    History::insert_run(db, run);
    sqlite3_commit_hook(
        db.get(),
        [](void* data) -> int {
          // Commit this setup, roll back the deletion batch, then allow retry.
          return ++*static_cast<int*>(data) == 2;
        },
        &commits);
  });

  {
    std::vector<std::string> deleted;
    history.write_sync([&](sql::Db& db) { deleted = History::delete_runs(db, std::nullopt); });
    EXPECT_EQ(deleted, (std::vector<std::string>{"1"}));
  }
  EXPECT_EQ(commits, 3);
  history.read([](sql::Db& db) { EXPECT_FALSE(History::run(db, "1")); });
}

TEST(RunHistory, DeletionTakesOnlyFinishedRunsBeforeTheCutoff) {
  const auto directory = std::filesystem::temp_directory_path() /
                         ("tsugumi-history-" + crypto::uuid4());
  std::filesystem::create_directories(directory);
  struct Cleanup {
    std::filesystem::path path;
    ~Cleanup() { std::filesystem::remove_all(path); }
  } cleanup{directory};
  History history(directory / "history.sqlite");
  RunSummaryData old, recent, running;
  old.status.run_id = "1";
  old.status.state = RunState::succeeded;
  old.status.ended_at = 10;
  recent = old;
  recent.status.run_id = "2";
  recent.status.ended_at = 30;
  running.status.run_id = "3";
  running.status.state = RunState::running;
  history.write_sync([&](sql::Db& db) {
    for (const auto& run : {old, recent, running})
      History::insert_run(db, run);
  });
  {
    std::vector<std::string> deleted;
    history.write_sync([&](sql::Db& db) { deleted = History::delete_runs(db, 20); });
    EXPECT_EQ(deleted, std::vector<std::string>{*old.status.run_id});
  }
  // The UI's all-runs request still deletes only finished runs.
  {
    std::vector<std::string> deleted;
    history.write_sync([&](sql::Db& db) { deleted = History::delete_runs(db, std::nullopt); });
    EXPECT_EQ(deleted, std::vector<std::string>{*recent.status.run_id});
  }
  history.read([&](sql::Db& db) {
    EXPECT_TRUE(History::run(db, *running.status.run_id));
  });
}

}  // namespace
}  // namespace tsugumi
