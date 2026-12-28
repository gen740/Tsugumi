#include "history.hh"
#include "history_files.hh"

#include <gtest/gtest.h>
#include <zstd.h>

#include "tsugumi/document/graph.hh"
#include "tsugumi/protocol/runtime_state_generated.h"
#include "tsugumi/util/crypto.hh"
#include "tsugumi/util/flat_file.hh"
#include "tsugumi/util/fs.hh"
#include "wire.hh"

namespace tsugumi {
namespace {

// The definition of a run's commit, here one that declares no ports: every
// port the run's records name is recorded after the declared ones.
auto declaring_nothing(History& history) -> History& {
  history.set_definitions([](const std::optional<std::string>&) {
    return std::make_shared<const Resolution>();
  });
  return history;
}

TEST(RunHistory, ReusedStatementsIsolateCursorsConnectionsAndBindings) {
  sql::Db first(":memory:"), second(":memory:");
  const auto rows = "SELECT ?, ? UNION ALL SELECT 'last', NULL";
  {
    auto outer = first.prepare_cached(rows);
    ASSERT_TRUE(outer.bind(1, "outer").bind(2, 42).step());
    auto inner = first.prepare_cached(rows);
    ASSERT_TRUE(inner.bind(1, "inner").step());
    EXPECT_EQ(inner.text(0), "inner");
    EXPECT_TRUE(inner.is_null(1));
    EXPECT_EQ(outer.text(0), "outer");
    EXPECT_EQ(outer.i64(1), 42);
    // Leave both cursors on a row. The next user starts at the beginning.
  }
  auto next = first.prepare_cached(rows);
  ASSERT_TRUE(next.bind(1, "next").step());
  EXPECT_EQ(next.text(0), "next");
  EXPECT_TRUE(next.is_null(1));

  first.exec("CREATE TABLE items (id INTEGER PRIMARY KEY)");
  second.exec("CREATE TABLE items (id INTEGER PRIMARY KEY)");
  const auto put = "INSERT INTO items VALUES(?)";
  first.prepare_cached(put).bind(1, 1).run();
  EXPECT_THROW(first.prepare_cached(put).bind(1, 1).run(), sql::Error);
  first.prepare_cached(put).bind(1, 2).run();
  second.prepare_cached(put).bind(1, 1).run();
  EXPECT_EQ(sqlite3_total_changes(first.get()), 2);
  EXPECT_EQ(sqlite3_total_changes(second.get()), 1);
}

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
    History::put_receipt(db, "uncertain", "shell", std::string(64, '1'), uncertain);
    History::put_receipt(db, "old", "run", std::string(64, '2'), large);
    History::put_receipt(db, "new", "version", std::string(64, '3'), large);
  });
  history.read([&](sql::Db& db) {
    const auto expired = History::receipt(db, "old");
    ASSERT_TRUE(expired);
    EXPECT_EQ(expired->digest, std::string(64, '2'));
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

TEST(RunHistory, InvocationsStoreOnlyNonemptyWaitingInputs) {
  const auto root = std::filesystem::temp_directory_path() /
                    ("tsugumi-waiting-" + crypto::uuid4());
  std::filesystem::create_directory(root);
  struct Cleanup {
    std::filesystem::path path;
    ~Cleanup() { std::filesystem::remove_all(path); }
  } cleanup{root};
  History history(root / "runs.sqlite");
  declaring_nothing(history);
  history.write_sync([&](sql::Db& db) {
    RunSummaryData run;
    run.status.state = RunState::succeeded;
    run.status.run_id = "1";
    History::insert_run(db, run);
    InvocationRecordData record;
    auto& s = record.summary;
    s.run_id = "1";
    s.card = {"work"};
    for (size_t i = 1; i <= 3; ++i) {
      s.invocation = i;
      if (i == 3) {
        s.waiting = {{"input", {{{"parent"}, "output"}}}};
      }
      History::put_status(db, s);
      history.complete_invocation(db, record);
    }
  });
  history.read([&](sql::Db& db) {
    for (size_t i = 1; i <= 3; ++i) {
      auto waiting = db.prepare(
          "SELECT waiting IS NULL FROM invocations WHERE "
          "run=(SELECT seq FROM runs WHERE run_id='1') AND "
          "card=(SELECT card FROM run_cards WHERE path='work') AND invocation=?");
      ASSERT_TRUE(waiting.bind(1, static_cast<int>(i)).step());
      EXPECT_EQ(waiting.i64(0), i < 3);
      const auto row = History::invocation(db, "1", {"work"}, i);
      ASSERT_TRUE(row);
      const auto& s = row->summary;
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
  declaring_nothing(history);
  InvocationRecordData record;
  auto& s = record.summary;
  s.run_id = "1";
  s.card = {"step"};
  s.invocation = 1;
  history.write_sync([&](sql::Db& db) {
    RunSummaryData run;
    run.status.run_id = "1";
    History::insert_run(db, run);
    History::put_status(db, s);
    s.ready_at = 100;
    History::update_detail(db, s);
    const auto status = History::status(db, "1", {"step"}, 1);
    ASSERT_TRUE(status);
    EXPECT_EQ(status->ready_at, s.ready_at);
    s.outputs_sent = {"next"};
    history.complete_invocation(db, record);
  });
  history.read([&](sql::Db& db) {
    S::InvocationDetailT detail;
    detail.ready_at = 100;
    // "next" is the first output port the run's Card list learned; the
    // invocation has no parameters and no batch position.
    detail.outputs_sent = {0};
    detail.batch_index = 0;
    detail.batch_size = 0;
    detail.implementation_index = 0;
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
  history->write_sync([](sql::Db& db) {
    RunSummaryData run;
    run.status.run_id = "1";
    History::insert_run(db, run);
  });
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
    auto row = db.prepare("SELECT tail FROM log_tails");
    row.step();
    return root / ("runs/1/logs/output.log.partial-" +
                   history_files::uuid_text(row.blob(0)));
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
    declaring_nothing(original);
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
                                 ".tsugumi/artifacts/1/card/@1/0",
                                 "tree:" + std::string(64, 'd')});
      original.complete_invocation(db, record);
    });
  }
  History restored(database);
  declaring_nothing(restored);
  restored.read([&](sql::Db& db) {
    for (const bool input : {false, true}) {
      size_t budget = 0;
      const auto values = History::value_metas(db, "1", {"card"}, 1, input, budget);
      ASSERT_EQ(values.size(), 1u);
      EXPECT_EQ(values[0].hash, crypto::sha256_hex(bytes));
      EXPECT_TRUE(values[0].artifacts.empty());
    }
    const auto artifact = History::artifact(db, id);
    ASSERT_TRUE(artifact);
    EXPECT_EQ(artifact->tree_hash, "tree:" + std::string(64, 'd'));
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
    // The live document's revisions are not history's.
    input.status.rev = 17;
    input.status.execution_rev = 13;
    input.status.accepted_at = 100;
    input.status.started_at = 200;
    input.status.ended_at = 300;
    input.status.commit = "a123456789012345678901234567890123456789";
    if (state != RunState::succeeded) {
      input.status.failure = FailureData::make(
          FailureKind::cancelled, "diagnostic", {{"reason", "test"}});
      input.status.failure->current_rev = 19;
      input.status.failure->retry_after_ms = 50;
    }
    input.target = {"scope", "card"};
    input.propagate = false;
    original.write_sync([&](sql::Db& db) {
      History::insert_run(db, input);
      History::put_artifact(
          db,
          {crypto::uuid4().substr(0, 16), *input.status.run_id, input.target, 1,
           1, 0, true,
           History::artifact_location(*input.status.run_id, input.target, 1, 0),
           "tree:" + std::string(64, 'd')});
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
    EXPECT_FALSE(after->status.rev);
    EXPECT_FALSE(after->status.execution_rev);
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

struct HistoryFolder {
  std::filesystem::path path = std::filesystem::temp_directory_path() /
                               ("tsugumi-history-" + crypto::uuid4());
  HistoryFolder() { std::filesystem::create_directory(path); }
  ~HistoryFolder() { std::filesystem::remove_all(path); }
};

struct TestCard {
  CardPath card;
  std::vector<std::string> inputs;
  std::vector<std::string> outputs;
};

// Each run's commit and the definition it resolves to, as the core reads
// it from Git.
auto commit_of(const std::string& run_id) -> std::string {
  return std::string(40 - run_id.size(), 'c') + run_id;
}

std::map<std::string, std::shared_ptr<const Resolution>> definitions;

auto with_definitions(History& history) -> History& {
  history.set_definitions([](const std::optional<std::string>& commit) {
    if (!commit) return std::shared_ptr<const Resolution>();
    const auto found = definitions.find(*commit);
    return found == definitions.end() ? nullptr : found->second;
  });
  return history;
}

auto accept_run(sql::Db& db, const std::string& run_id,
                const std::vector<TestCard>& cards) -> void {
  RunSummaryData run;
  run.status.run_id = run_id;
  run.status.state = RunState::running;
  run.status.commit = commit_of(run_id);
  History::insert_run(db, run);
  auto definition = std::make_shared<Resolution>();
  for (const auto& card : cards) {
    auto& node = definition->nodes.emplace_back();
    node.path = card.card;
    for (const auto& name : card.inputs) node.inputs.emplace_back().name = name;
    for (const auto& name : card.outputs) node.outputs.emplace_back().name = name;
    definition->index[path_key(card.card)] = definition->nodes.size() - 1;
  }
  definitions[*run.status.commit] = std::move(definition);
}

auto finished(const std::string& run_id, const CardPath& card,
              uint64_t invocation, uint64_t activation, CardState state,
              std::vector<std::string> sent) -> InvocationRecordData {
  InvocationRecordData record;
  auto& s = record.summary;
  s.run_id = run_id;
  s.card = card;
  s.invocation = invocation;
  s.batch_activation = activation;
  s.state = state;
  s.started_at = 1000 + static_cast<int64_t>(invocation);
  s.ended_at = *s.started_at + 5;
  s.stages = {{Phase::execute, StageOutcome::done, *s.started_at, s.ended_at}};
  s.outputs_sent = std::move(sent);
  s.params = {std::pair<std::string, std::string>{"limit", "3"}};
  return record;
}

auto batch_rows(sql::Db& db) -> int64_t {
  auto count = db.prepare("SELECT count(*) FROM run_batches");
  count.step();
  return count.i64(0);
}

auto expect_batch(const RunBatchData& actual, const RunBatchData& expected) {
  EXPECT_EQ(actual.card, expected.card);
  EXPECT_EQ(actual.activation, expected.activation);
  EXPECT_EQ(actual.invocation_count, expected.invocation_count);
  EXPECT_EQ(actual.execution_list, expected.execution_list);
  EXPECT_EQ(actual.complete, expected.complete);
  EXPECT_EQ(actual.failed, expected.failed);
  ASSERT_EQ(actual.outputs.size(), expected.outputs.size());
  for (size_t i = 0; i < actual.outputs.size(); ++i) {
    EXPECT_EQ(actual.outputs[i].port, expected.outputs[i].port);
    EXPECT_EQ(actual.outputs[i].count, expected.outputs[i].count);
    EXPECT_EQ(actual.outputs[i].execution_list,
              expected.outputs[i].execution_list);
  }
}

TEST(RunHistory, ProgressKeepsWriterOrderAcrossRollbackAndRetry) {
  HistoryFolder folder;
  History history(folder.path / "runs.sqlite");
  std::vector<int> order;
  history.submit([](sql::Db& db) { accept_run(db, "1", {}); },
                 [&](bool ok) {
                   EXPECT_TRUE(ok);
                   order.push_back(1);
                 });
  history.submit({}, [&](bool ok) {
    EXPECT_TRUE(ok);
    EXPECT_TRUE(history.read(
        [](sql::Db& db) { return History::run(db, "1").has_value(); }));
    order.push_back(2);
  });
  history.submit([](sql::Db& db) { accept_run(db, "1", {}); },
                 [&](bool ok) {
                   EXPECT_FALSE(ok);
                   order.push_back(3);
                 });
  history.submit({}, [&](bool ok) {
    EXPECT_TRUE(ok);
    order.push_back(4);
  });
  history.flush();
  EXPECT_EQ(order, (std::vector<int>{1, 2, 3, 4}));
}

TEST(RunHistory, PendingFileRemovalStillAdvancesTheProjectCopy) {
  HistoryFolder folder;
  const auto copy = folder.path / "copy.sqlite";
  int writes = 0;
  {
    History history(
        HistoryPlace{folder.path / "runs.sqlite", folder.path, copy});
    history.write_sync([&](sql::Db& db) {
      ++writes;
      RunSummaryData run;
      run.status.run_id = "1";
      History::insert_run(db, run);
      db.exec(
          "CREATE TEMP TRIGGER block_removal BEFORE DELETE ON "
          "pending_file_unlinks "
          "BEGIN SELECT RAISE(ABORT, 'test pending deletion'); END;"
          "INSERT INTO pending_file_unlinks "
          "VALUES('receipts/123e4567-e89b-12d3-a456-426614174000')");
    });
    // A deletion still reports failure while physical removal is pending.
    EXPECT_THROW(history.write_sync([](sql::Db&) {}, History::Sync::reclaim),
                 Failed);
  }
  EXPECT_EQ(writes, 1);
  sql::Db restored(copy.string(), true);
  EXPECT_TRUE(History::run(restored, "1").has_value());
}

TEST(RunHistory, SealsOnlyTheFinishingRunsOpenStreams) {
  HistoryFolder folder;
  History history(folder.path / "runs.sqlite");
  with_definitions(history);
  history.write_sync([&](sql::Db& db) {
    for (const auto& run : {"1", "2"}) {
      accept_run(db, run, {{{"step"}, {}, {}}});
      for (auto stream :
           {LogStream::output, LogStream::build, LogStream::journal})
        History::append_log(db, run, {"step"}, 1, stream, "line\n");
    }
    history.complete_invocation(
        db, finished("1", {"step"}, 1, 1, CardState::succeeded, {}));
  });
  history.read([](sql::Db& db) {
    auto streams = db.prepare(
        "SELECT run_id, count(*) FROM log_tails JOIN runs ON run=seq GROUP BY "
        "run_id");
    ASSERT_TRUE(streams.step());
    EXPECT_EQ(streams.text(0), "2");
    EXPECT_EQ(streams.i64(1), 3);
    EXPECT_FALSE(streams.step());
    auto frames = db.prepare(
        "SELECT run_id, count(*) FROM log_frames JOIN runs ON run=seq GROUP BY "
        "run_id");
    ASSERT_TRUE(frames.step());
    EXPECT_EQ(frames.text(0), "1");
    EXPECT_EQ(frames.i64(1), 3);
    EXPECT_FALSE(frames.step());
  });
}

TEST(RunHistory, OnlyExecutionListsAndUnusualActivationsKeepABatchRow) {
  HistoryFolder folder;
  History history(folder.path / "runs.sqlite");
  with_definitions(history);
  const CardPath step{"step"};
  RunBatchData batch;
  batch.run_id = "1";
  batch.card = step;
  // Publishes an activation's start and end around its members' records.
  auto activation = [&](uint64_t number, uint64_t first, uint32_t count,
                        bool list, bool failed,
                        std::vector<InvocationRecordData> members,
                        std::vector<RunBatchOutputData> outputs) {
    batch.activation = number;
    batch.first_invocation = first;
    batch.invocation_count = count;
    batch.execution_list = list;
    batch.complete = false;
    batch.failed = false;
    batch.outputs.clear();
    history.write_sync([&](sql::Db& db) {
      History::put_batch(db, batch);
      for (auto& member : members) {
        History::put_status(db, member.summary);
        history.complete_invocation(db, member);
      }
      EXPECT_EQ(History::latest_batches(db, "1", step).at(0).complete, false);
      batch.complete = true;
      batch.failed = failed;
      batch.outputs = std::move(outputs);
      History::put_batch(db, batch);
    });
    return batch;
  };
  history.write_sync([](sql::Db& db) {
    accept_run(db, "1", {{{"step"}, {"x"}, {"next", "done"}}});
  });

  // A plain activation leaves only its invocation row.
  auto plain = activation(1, 1, 1, false, false,
                          {finished("1", step, 1, 1, CardState::succeeded,
                                    {"next"})},
                          {{"next", 1, false}, {"done", 0, false}});
  history.read([&](sql::Db& db) {
    EXPECT_EQ(batch_rows(db), 0);
    const auto latest = History::latest_batches(db, "1");
    ASSERT_EQ(latest.size(), 1u);
    expect_batch(latest.front(), plain);
    const auto record = History::invocation(db, "1", step, 1);
    ASSERT_TRUE(record);
    EXPECT_EQ(record->summary.batch_activation, 1u);
    // Parameters come from the run's commit, not the history.
    EXPECT_FALSE(record->summary.params);
  });

  // An execution list keeps its row, and it is the latest.
  std::vector<InvocationRecordData> members;
  for (uint64_t n : {2, 3}) {
    members.push_back(finished("1", step, n, 2, CardState::succeeded, {}));
    members.back().summary.batch_index = static_cast<uint32_t>(n - 1);
    members.back().summary.batch_size = 2;
  }
  auto list = activation(2, 2, 2, true, false, members,
                         {{"next", 2, true}, {"done", 0, true}});
  history.read([&](sql::Db& db) {
    EXPECT_EQ(batch_rows(db), 1);
    expect_batch(History::latest_batches(db, "1", step).at(0), list);
  });

  // A later failed plain activation is derived past the list.
  auto failed = activation(
      3, 4, 1, false, true,
      {finished("1", step, 4, 3, CardState::failed, {})}, {});
  history.read([&](sql::Db& db) {
    EXPECT_EQ(batch_rows(db), 1);
    expect_batch(History::latest_batches(db, "1", step).at(0), failed);
  });

  // A batch that failed although its invocation succeeded (a cancelled run)
  // keeps its row.
  auto cancelled = activation(
      4, 5, 1, false, true,
      {finished("1", step, 5, 4, CardState::succeeded, {"done"})}, {});
  history.read([&](sql::Db& db) {
    EXPECT_EQ(batch_rows(db), 2);
    expect_batch(History::latest_batches(db, "1", step).at(0), cancelled);
  });

  // Run deletion removes the list's row with the run.
  history.write_sync([](sql::Db& db) {
    db.exec("UPDATE runs SET state=6");
    History::delete_runs(db, std::nullopt);
  });
  history.read([](sql::Db& db) {
    EXPECT_EQ(batch_rows(db), 0);
    EXPECT_FALSE(db.prepare("SELECT 1 FROM invocations").step());
    EXPECT_FALSE(db.prepare("SELECT 1 FROM run_cards").step());
  });
}

TEST(RunHistory, InputSourcesAndWaitingInputsRoundTripByIndex) {
  HistoryFolder folder;
  History history(folder.path / "runs.sqlite");
  with_definitions(history);
  const CardPath join{"group", "join"};
  auto record = finished("7", join, 2, 2, CardState::succeeded, {"out"});
  record.input_sources = {{"left", {"a"}, 3},
                          {"right", {"group", "b"}, 1},
                          {"left", {"late"}, 9}};
  record.summary.waiting = {{"right", {{{"group", "b"}, "result"},
                                       {{"late"}, "extra"}}}};
  history.write_sync([&](sql::Db& db) {
    accept_run(db, "7", {{{"a"}, {}, {"value"}},
                         {join, {"left", "right"}, {"out"}}});
    History::put_status(db, record.summary);
    history.complete_invocation(db, record);
  });
  history.read([&](sql::Db& db) {
    const auto stored = History::invocation(db, "7", join, 2);
    ASSERT_TRUE(stored);
    ASSERT_EQ(stored->input_sources.size(), record.input_sources.size());
    for (size_t i = 0; i < record.input_sources.size(); ++i) {
      EXPECT_EQ(stored->input_sources[i].port, record.input_sources[i].port);
      EXPECT_EQ(stored->input_sources[i].card, record.input_sources[i].card);
      EXPECT_EQ(stored->input_sources[i].invocation,
                record.input_sources[i].invocation);
    }
    const auto& waiting = stored->summary.waiting;
    ASSERT_EQ(waiting.size(), 1u);
    EXPECT_EQ(waiting.front().port, "right");
    ASSERT_EQ(waiting.front().upstream.size(), 2u);
    EXPECT_EQ(waiting.front().upstream[0].card, (CardPath{"group", "b"}));
    EXPECT_EQ(waiting.front().upstream[0].port, "result");
    EXPECT_EQ(waiting.front().upstream[1].card, CardPath{"late"});
    EXPECT_EQ(waiting.front().upstream[1].port, "extra");
    EXPECT_EQ(stored->summary.outputs_sent, std::vector<std::string>{"out"});
    // The row holds indexes, not names.
    auto row = db.prepare("SELECT waiting FROM invocations");
    ASSERT_TRUE(row.step());
    for (const auto* name : {"left", "right", "group", "late", "result"})
      EXPECT_FALSE(row.blob(0).contains(name)) << name;
    // The commit names the declared ports; the run's Card list keeps only
    // the ports its records name beyond them.
    auto cards = db.prepare(
        "SELECT path, definition FROM run_cards ORDER BY card");
    std::map<std::string, std::string> recorded;
    while (cards.step())
      recorded[cards.text(0)] = cards.is_null(1) ? "" : cards.blob(1);
    for (const auto* name : {"left", "right", "out", "value"})
      EXPECT_FALSE(recorded["group/join"].contains(name)) << name;
    EXPECT_TRUE(recorded["group/b"].contains("result"));
    EXPECT_TRUE(recorded["late"].contains("extra"));
  });
  // Rewriting the detail of a finished invocation keeps its sources.
  history.write_sync([&](sql::Db& db) {
    auto summary = record.summary;
    summary.outputs_sent.clear();
    History::update_detail(db, summary);
  });
  history.read([&](sql::Db& db) {
    const auto stored = History::invocation(db, "7", join, 2);
    EXPECT_EQ(stored->input_sources.size(), 3u);
    EXPECT_TRUE(stored->summary.outputs_sent.empty());
  });
  record.summary.invocation = 3;
  record.input_sources.clear();
  history.write_sync([&](sql::Db& db) { history.complete_invocation(db, record); });
  history.read([&](sql::Db& db) {
    EXPECT_TRUE(History::invocation(db, "7", join, 3)->input_sources.empty());
  });
}

TEST(RunHistory, PortsOfAnUnreadableCommitKeepTheirIndexes) {
  HistoryFolder folder;
  History history(folder.path / "runs.sqlite");
  with_definitions(history);
  auto record = finished("8", {"step"}, 1, 1, CardState::succeeded, {"done"});
  history.write_sync([&](sql::Db& db) {
    accept_run(db, "8", {{{"step"}, {"x"}, {"next", "done"}}});
    History::put_status(db, record.summary);
    history.complete_invocation(db, record);
  });
  // The commit is gone: its ports have no names, only their indexes.
  definitions.erase(commit_of("8"));
  history.read([&](sql::Db& db) {
    const auto stored = History::invocation(db, "8", {"step"}, 1);
    ASSERT_TRUE(stored);
    EXPECT_EQ(stored->summary.outputs_sent, std::vector<std::string>{"#1"});
  });
  // What was read back is written back to the same indexes.
  history.write_sync([&](sql::Db& db) {
    auto summary = History::invocation(db, "8", {"step"}, 1)->summary;
    History::update_detail(db, summary);
  });
  history.read([&](sql::Db& db) {
    EXPECT_EQ(History::invocation(db, "8", {"step"}, 1)->summary.outputs_sent,
              std::vector<std::string>{"#1"});
  });
}

TEST(RunHistory, CardIndexesBelongToTheirRun) {
  HistoryFolder folder;
  History history(folder.path / "runs.sqlite");
  with_definitions(history);
  history.write_sync([&](sql::Db& db) {
    // A Card's index is its order of first record in the run: the same
    // paths recorded in another order, and a Card that never runs.
    accept_run(db, "1", {{{"a"}, {}, {"out"}}, {{"b"}, {"in"}, {}}});
    accept_run(db, "2", {{{"b"}, {"in"}, {}},
                         {{"a"}, {}, {"out"}},
                         {{"idle"}, {}, {}}});
    for (const auto* run : {"1", "2"})
      for (const auto* card : std::string_view(run) == "1"
                                  ? std::vector<const char*>{"a", "b"}
                                  : std::vector<const char*>{"b", "a"}) {
        auto record = finished(run, {card}, 1, 1, CardState::succeeded, {});
        History::put_status(db, record.summary);
        history.complete_invocation(db, record);
      }
  });
  history.read([&](sql::Db& db) {
    auto key = db.prepare(
        "SELECT c.path FROM invocations i JOIN run_cards c ON c.run=i.run "
        "AND c.card=i.card WHERE i.run=(SELECT seq FROM runs WHERE "
        "run_id=?) AND i.card=1");
    EXPECT_TRUE(key.bind(1, "1").step());
    EXPECT_EQ(key.text(0), "a");
    key.reset();
    EXPECT_TRUE(key.bind(1, "2").step());
    EXPECT_EQ(key.text(0), "b");
    auto types = db.prepare(
        "SELECT DISTINCT typeof(run), typeof(card) FROM invocations");
    ASSERT_TRUE(types.step());
    EXPECT_EQ(types.text(0), "integer");
    EXPECT_EQ(types.text(1), "integer");
    EXPECT_FALSE(types.step());
    for (const auto* run : {"1", "2"}) {
      const auto latest = History::latest_invocations(db, run);
      ASSERT_EQ(latest.size(), 2u);
      EXPECT_EQ(latest[0].card, CardPath{"a"});
      EXPECT_EQ(latest[1].card, CardPath{"b"});
      EXPECT_TRUE(History::run_has_card(db, run, {"b"}));
      EXPECT_EQ(History::invocations(db, run, {"b"}, 0, 10).size(), 1u);
    }
    // A Card the run lists but never ran has no records.
    EXPECT_FALSE(History::run_has_card(db, "2", {"idle"}));
    EXPECT_FALSE(History::invocation(db, "1", {"idle"}, 1));
  });
}

TEST(RunHistory, LatestUsesEachCardsHighestInvocationInTheRequestedRun) {
  HistoryFolder folder;
  History history(folder.path / "runs.sqlite");
  with_definitions(history);
  history.write_sync([&](sql::Db& db) {
    for (const auto* run : {"1", "2"}) {
      accept_run(db, run, {{{"z"}, {}, {}}, {{"a"}, {}, {}}});
      InvocationSummaryData active;
      active.run_id = run;
      active.card = {"z"};
      active.state = CardState::running;
      active.invocation = std::string_view(run) == "1" ? 3 : 9;
      History::put_status(db, active);
      // A lower numbered batch member finishes after the latest one starts.
      for (const auto* card : {"z", "a"})
        history.complete_invocation(
            db, finished(run, {card}, 1, 1, CardState::succeeded, {}));
    }
    History::mark_log_truncated(db, "1", {"z"}, 3, 100, true);
    History::mark_log_truncated(db, "1", {"z"}, 3, 200);
    History::mark_log_truncated(db, "1", {"log_only"}, 1, 300);
  });
  history.read([&](sql::Db& db) {
    const auto latest = History::latest_invocations(db, "1");
    ASSERT_EQ(latest.size(), 2u);
    EXPECT_EQ(latest[0].card, CardPath{"a"});
    EXPECT_EQ(latest[0].invocation, 1u);
    EXPECT_EQ(latest[0].state, CardState::succeeded);
    EXPECT_EQ(latest[1].card, CardPath{"z"});
    EXPECT_EQ(latest[1].invocation, 3u);
    EXPECT_EQ(latest[1].state, CardState::running);
    EXPECT_EQ(latest[1].log_truncated_at_bytes, 200u);
  });
}

TEST(RunHistory, CheckpointsKeepTheReachedTextWithoutTheSound) {
  HistoryFolder folder;
  History history(folder.path / "runs.sqlite");
  history.write_sync([&](sql::Db& db) {
    accept_run(db, "1", {});
    History::put_checkpoint(db, {"1", {"gate"}, 1, 5, "t", "b", "dekita"});
  });
  history.read([&](sql::Db& db) {
    const auto stored = History::checkpoints(db, "1");
    ASSERT_EQ(stored.size(), 1u);
    EXPECT_EQ(stored[0].title, "t");
    EXPECT_EQ(stored[0].body, "b");
    // The sound comes from the run's definition.
    EXPECT_EQ(stored[0].sound, "");
  });
}

}  // namespace
}  // namespace tsugumi
