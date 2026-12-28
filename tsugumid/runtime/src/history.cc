#include "history.hh"

#include <fcntl.h>
#include <flatbuffers/reflection.h>
#include <unistd.h>
#include <zstd.h>

#include <algorithm>
#include <array>
#include <cerrno>
#include <charconv>
#include <cstdio>
#include <functional>
#include <set>
#include <system_error>

#include "history_copy.hh"
#include "history_files.hh"
#include "history_keys.hh"
#include "history_log.hh"
#include "history_terminal.hh"
#include "history_zstd.hh"
#include "nix_eval.hh"
#include "tsugumi/document/checkpoint.hh"
#include "tsugumi/document/graph.hh"
#include "tsugumi/document/schema_id.hh"
#include "tsugumi/protocol/runtime_state_generated.h"
#include "tsugumi/util/crypto.hh"
#include "tsugumi/util/flat_file.hh"
#include "tsugumi/util/fs.hh"
#include "tsugumi/util/log.hh"
#include "tsugumi/util/text.hh"
#include "tsugumi/workerd/log_limits.hh"
#include "wire.hh"

namespace tsugumi {
namespace R = Tsugumi::RPC;

namespace {

namespace S = Tsugumi::State;
namespace keys = history_keys;
#define RUN_KEY TSUGUMI_RUN_KEY
#define CARD_KEY TSUGUMI_CARD_KEY
// The run_cards row `c` has records in its run: an invocation or a batch.
#define RECORDED_CARD                                                      \
  "(EXISTS(SELECT 1 FROM invocations WHERE run=c.run AND card=c.card) OR " \
  "EXISTS(SELECT 1 FROM run_batches WHERE run=c.run AND card=c.card))"

constexpr size_t kInlineHistoryBytes = 4096;

// Lowercase hexadecimal text kept as its bytes ("" stays empty).
auto hex_bytes(std::string_view hex) -> std::string {
  if (hex.size() % 2 ||
      hex.find_first_not_of("0123456789abcdef") != std::string_view::npos)
    throw sql::Error("invalid hexadecimal identifier");
  std::string bytes(hex.size() / 2, '\0');
  for (size_t i = 0; i < bytes.size(); ++i)
    std::from_chars(hex.data() + 2 * i, hex.data() + 2 * i + 2,
                    reinterpret_cast<uint8_t&>(bytes[i]), 16);
  return bytes;
}

auto bytes_hex(std::string_view bytes) -> std::string {
  return crypto::hex(bytes.data(), bytes.size());
}

// A SHA-256 kept as its 32 bytes.
auto digest_bytes(std::string_view hex) -> std::string {
  if (!crypto::is_sha256_hex(hex)) throw sql::Error("invalid SHA-256");
  std::string bytes(32, '\0');
  for (size_t i = 0; i < bytes.size(); ++i)
    std::from_chars(hex.data() + 2 * i, hex.data() + 2 * i + 2,
                    reinterpret_cast<uint8_t&>(bytes[i]), 16);
  return bytes;
}

auto digest_hex(std::string_view bytes) -> std::string {
  if (bytes.size() != 32) throw sql::Error("invalid SHA-256");
  return crypto::hex(bytes.data(), bytes.size());
}

auto diagnostic_path(const std::string& run, std::string_view digest)
    -> std::string {
  return "runs/" + run + "/diagnostics/" + std::string(digest) + ".txt";
}

// Returns the diagnostic's SHA-256, which names its file.
auto put_diagnostic(sql::Db& db, const std::string& run, std::string_view bytes)
    -> std::string {
  const auto digest = crypto::sha256_hex(bytes);
  const auto path = diagnostic_path(run, digest);
  if (!history_files::size(db, path)) history_files::create(db, path, bytes);
  return digest;
}

// The run's Card list (run_cards), read and extended through one statement
// or request. A Card is named by its index in the run and a port by its
// index in the Card's declared order. The declared names come from the run's
// commit (principle 5: rebuilt from the definition, not recorded); only the
// ports its records name beyond them are recorded.
class RunCards {
 public:
  explicit RunCards(sql::Db& db) : db_(db) {}
  RunCards(const RunCards&) = delete;

  struct Entry {
    std::string path;
    S::RunCardT def;  // inputs and outputs: the recorded names only
    // The declared names followed by the recorded ones.
    std::vector<std::string> inputs;
    std::vector<std::string> outputs;
    // False when the run's definition could not be read: its indexes have no
    // names here, and nothing may be recorded against them.
    bool named = true;
    bool dirty = false;
  };

  auto get(int64_t run, int64_t card) -> Entry& {
    auto [it, inserted] = cards_.try_emplace({run, card});
    if (inserted) {
      if (card == 0) return it->second;
      auto row = db_.prepare_cached(
          "SELECT path, definition FROM run_cards WHERE run=? AND card=?");
      if (!row.bind(1, run).bind(2, card).step()) {
        cards_.erase(it);
        throw sql::Error("unknown Card index");
      }
      auto& entry = it->second;
      entry.path = row.text(0);
      if (!row.is_null(1)) {
        auto def = flat::decode<S::RunCard>(row.blob(1));
        if (!def) throw sql::Error("broken run Card definition");
        entry.def = std::move(*def);
      }
      const auto& definition = defined(run);
      entry.named = definition != nullptr;
      if (const auto* node = definition
                                 ? definition->find(path_from_key(entry.path))
                                 : nullptr) {
        for (const auto& port : node->inputs) entry.inputs.push_back(port.name);
        for (const auto& port : node->outputs)
          entry.outputs.push_back(port.name);
      }
      entry.inputs.insert(entry.inputs.end(), entry.def.inputs.begin(),
                          entry.def.inputs.end());
      entry.outputs.insert(entry.outputs.end(), entry.def.outputs.begin(),
                           entry.def.outputs.end());
    }
    return it->second;
  }

  // The Card's index, entering it in the run's list on first use.
  auto index(int64_t run, const CardPath& path) -> uint32_t {
    return static_cast<uint32_t>(keys::card(db_, run, path_key(path)));
  }

  auto path(int64_t run, int64_t card) -> CardPath {
    return path_from_key(get(run, card).path);
  }

  // The port's index, recording a port the Card did not declare.
  auto port(int64_t run, int64_t card, bool output, const std::string& name)
      -> uint32_t {
    auto& entry = get(run, card);
    if (!entry.named) {
      // Only the placeholders port_name gave go back to their indexes.
      uint32_t index = 0;
      const auto* end = name.data() + name.size();
      if (name.size() > 1 && name.front() == '#' &&
          std::from_chars(name.data() + 1, end, index).ptr == end)
        return index;
      throw sql::Error("the run's definition cannot be read");
    }
    auto& names = output ? entry.outputs : entry.inputs;
    const auto found = std::ranges::find(names, name);
    if (found != names.end())
      return static_cast<uint32_t>(found - names.begin());
    names.push_back(name);
    (output ? entry.def.outputs : entry.def.inputs).push_back(name);
    entry.dirty = true;
    return static_cast<uint32_t>(names.size() - 1);
  }

  auto port_name(int64_t run, int64_t card, bool output, uint32_t index)
      -> std::string {
    const auto& entry = get(run, card);
    if (!entry.named) return "#" + std::to_string(index);
    const auto& names = output ? entry.outputs : entry.inputs;
    if (index >= names.size()) throw sql::Error("unknown port index");
    return names[index];
  }

  // The Card's ports in declared order.
  auto ports(int64_t run, int64_t card, bool output)
      -> const std::vector<std::string>& {
    const auto& entry = get(run, card);
    return output ? entry.outputs : entry.inputs;
  }

  auto save() -> void {
    for (auto& [key, entry] : cards_) {
      if (!entry.dirty) continue;
      db_.prepare_cached(
             "UPDATE run_cards SET definition=? WHERE run=? AND card=?")
          .bind_blob(1, flat::encode<S::RunCard>(entry.def))
          .bind(2, key.first)
          .bind(3, key.second)
          .run();
      entry.dirty = false;
    }
  }

 private:
  // The resolved definition of the run's commit (null when it cannot be
  // read).
  auto defined(int64_t run) -> const std::shared_ptr<const Resolution>& {
    auto [it, inserted] = definitions_.try_emplace(run);
    if (inserted) {
      std::optional<std::string> commit;
      auto row =
          db_.prepare_cached("SELECT commit_id FROM run_commits WHERE run=?");
      if (row.bind(1, run).step()) commit = bytes_hex(row.blob(0));
      if (const auto* history = History::of(db_))
        it->second = history->definition(commit);
    }
    return it->second;
  }

  sql::Db& db_;
  std::map<std::pair<int64_t, int64_t>, Entry> cards_;
  std::map<int64_t, std::shared_ptr<const Resolution>> definitions_;
};

auto waiting_bytes(RunCards& cards, int64_t run, int64_t card,
                   const std::vector<WaitingInputData>& w) -> std::string {
  S::WaitingInputsT list;
  for (const auto& wi : w) {
    auto j = std::make_unique<S::WaitingInputT>();
    j->port = cards.port(run, card, false, wi.port);
    for (const auto& u : wi.upstream) {
      const auto from = cards.index(run, u.card);
      j->upstream.emplace_back(from, cards.port(run, from, true, u.port));
    }
    list.inputs.push_back(std::move(j));
  }
  return flat::encode<S::WaitingInputs>(list);
}

auto waiting_from(RunCards& cards, int64_t run, int64_t card,
                  const std::string& s) -> std::vector<WaitingInputData> {
  std::vector<WaitingInputData> out;
  const auto list = flat::decode<S::WaitingInputs>(s);
  if (!list) throw sql::Error("broken waiting inputs");
  for (const auto& wi : list->inputs) {
    WaitingInputData w;
    w.port = cards.port_name(run, card, false, wi->port);
    for (const auto& u : wi->upstream)
      w.upstream.push_back({cards.path(run, u.card()),
                            cards.port_name(run, u.card(), true, u.port())});
    out.push_back(std::move(w));
  }
  return out;
}

constexpr std::array<Phase, 3> kReusedBuild{Phase::prepare, Phase::evaluate,
                                            Phase::build};

// The three stages a Card whose build an earlier invocation of the run kept
// records at one instant.
auto reused_build_at(const std::vector<StageTimeData>& stages)
    -> std::optional<int64_t> {
  if (stages.size() < kReusedBuild.size()) return std::nullopt;
  for (size_t i = 0; i < kReusedBuild.size(); ++i) {
    const auto& st = stages[i];
    if (st.phase != kReusedBuild[i] || st.outcome != StageOutcome::reused ||
        st.end != st.start || st.start != stages.front().start)
      return std::nullopt;
  }
  return stages.front().start;
}

auto detail_bytes(RunCards& cards, int64_t run, int64_t card,
                  const InvocationSummaryData& s,
                  std::vector<S::InputSource> sources = {}) -> std::string {
  auto& entry = cards.get(run, card);
  auto& def = entry.def;
  const int64_t base = s.started_at.value_or(0);
  S::InvocationDetailT d;
  const auto reused = reused_build_at(s.stages);
  if (reused) d.reused_build_at = *reused - base;
  const auto first = reused ? kReusedBuild.size() : 0;
  d.stages.reserve(s.stages.size() - first);
  for (size_t i = first; i < s.stages.size(); ++i) {
    const auto& st = s.stages[i];
    d.stages.emplace_back(st.phase, st.outcome, !st.end, st.start - base,
                          st.end ? *st.end - base : 0);
  }
  d.outputs_sent.reserve(s.outputs_sent.size());
  for (const auto& port : s.outputs_sent)
    d.outputs_sent.push_back(cards.port(run, card, true, port));
  if (!s.ready_at)
    d.no_ready_at = true;
  else if (s.stages.empty() || *s.ready_at != s.stages.front().start)
    d.ready_at = *s.ready_at - base;
  if (s.execution_service.empty()) {
    d.execution = S::ExecutionKind::none;
  } else if (s.execution_service == kLocalExecutionService) {
    d.execution = S::ExecutionKind::local;
  } else {
    d.execution = S::ExecutionKind::remote;
    if (def.execution_service.empty()) {
      def.execution_service = s.execution_service;
      entry.dirty = true;
    }
    if (s.execution_service != def.execution_service)
      d.execution_service = s.execution_service;
  }
  d.batch_index = s.batch_index.value_or(0);
  d.batch_size = s.batch_size.value_or(0);
  d.implementation_index = s.implementation_index.value_or(0);
  d.secrets_handed = s.secrets_handed || !s.secrets.empty();
  {
    auto& labels = def.implementation_labels;
    const auto index = s.implementation_index.value_or(0);
    if (index > labels.size()) {
      labels.resize(index);
      labels[index - 1] = s.implementation_label;
      entry.dirty = true;
    }
    if ((index ? labels[index - 1] : std::string()) != s.implementation_label) {
      d.implementation_label = s.implementation_label;
      d.has_implementation_label = true;
    }
  }
  d.reused_run = s.reused_run;
  d.reused_invocation = s.reused_invocation;
  if (s.cpu_ms) d.cpu_ms = *s.cpu_ms;
  d.artifact_outputs.reserve(s.artifact_outputs.size());
  for (const auto& artifact : s.artifact_outputs) {
    auto output = std::make_unique<S::InvocationArtifactOutputT>();
    if (artifact.id.size() != 16) throw sql::Error("invalid artifact ID");
    output->artifact_id = std::make_unique<S::ArtifactKey>(
        flatbuffers::span<const uint8_t, 16>(
            reinterpret_cast<const uint8_t*>(artifact.id.data()), 16));
    output->port = cards.port(run, card, true, artifact.port);
    output->value_path = artifact.value_path;
    d.artifact_outputs.push_back(std::move(output));
  }
  d.input_sources = std::move(sources);
  flatbuffers::FlatBufferBuilder builder;
  builder.Finish(S::InvocationDetail::Pack(builder, &d));
  return history_zstd::compress(
      {reinterpret_cast<const char*>(builder.GetBufferPointer()), builder.GetSize()},
      1);
}

auto decode_detail(const std::string& bytes) -> S::InvocationDetailT {
  const auto size = ZSTD_getFrameContentSize(bytes.data(), bytes.size());
  // Unknown and invalid frame sizes also exceed the FlatBuffer size limit.
  if (size >= FLATBUFFERS_MAX_BUFFER_SIZE)
    throw sql::Error("invalid invocation detail size");
  const auto plain =
      history_zstd::decompress(bytes, size, "broken invocation detail");
  auto decoded = flat::decode<S::InvocationDetail>(plain);
  if (!decoded) throw sql::Error("broken invocation detail");
  return std::move(*decoded);
}

auto detail_into(RunCards& cards, int64_t run, int64_t card,
                 const std::string& bytes, InvocationSummaryData& s,
                 std::vector<InputSourceData>* sources = nullptr) -> void {
  const auto d = decode_detail(bytes);
  const auto& def = cards.get(run, card).def;
  if (sources)
    for (const auto& x : d.input_sources)
      sources->push_back({cards.port_name(run, card, false, x.port()),
                          cards.path(run, x.card()), x.invocation()});
  const int64_t base = s.started_at.value_or(0);
  s.stages.clear();
  if (d.reused_build_at)
    for (const auto phase : kReusedBuild)
      s.stages.push_back({phase, StageOutcome::reused,
                          *d.reused_build_at + base,
                          *d.reused_build_at + base});
  for (const auto& j : d.stages) {
    StageTimeData st;
    st.phase = j.phase();
    st.outcome = j.outcome();
    st.start = j.start() + base;
    if (!j.open()) st.end = j.end() + base;
    s.stages.push_back(st);
  }
  s.outputs_sent.clear();
  for (const auto port : d.outputs_sent)
    s.outputs_sent.push_back(cards.port_name(run, card, true, port));
  if (d.ready_at)
    s.ready_at = *d.ready_at + base;
  else if (!d.no_ready_at && !s.stages.empty())
    s.ready_at = s.stages.front().start;
  switch (d.execution) {
    case S::ExecutionKind::none:
      break;
    case S::ExecutionKind::local:
      s.execution_service = kLocalExecutionService;
      break;
    case S::ExecutionKind::remote:
      s.execution_service = d.execution_service.empty() ? def.execution_service
                                                        : d.execution_service;
      break;
    default:
      throw sql::Error("invalid execution kind");
  }
  if (d.batch_index) s.batch_index = d.batch_index;
  if (d.batch_size) s.batch_size = d.batch_size;
  if (d.implementation_index) s.implementation_index = d.implementation_index;
  s.secrets_handed = d.secrets_handed;
  if (d.has_implementation_label)
    s.implementation_label = d.implementation_label;
  else if (d.implementation_index &&
           d.implementation_index <= def.implementation_labels.size())
    s.implementation_label =
        def.implementation_labels[d.implementation_index - 1];
  s.reused_run = d.reused_run;
  s.reused_invocation = d.reused_invocation;
  if (d.cpu_ms) s.cpu_ms = *d.cpu_ms;
  s.artifact_outputs.clear();
  for (const auto& artifact : d.artifact_outputs) {
    const auto& id = *artifact->artifact_id->bytes();
    s.artifact_outputs.push_back(
        {ArtifactKey(reinterpret_cast<const char*>(id.data()), id.size()),
         cards.port_name(run, card, true, artifact->port),
         artifact->value_path});
  }
}

auto source_structs(RunCards& cards, int64_t run, int64_t card,
                    const std::vector<InputSourceData>& sources)
    -> std::vector<S::InputSource> {
  std::vector<S::InputSource> out;
  out.reserve(sources.size());
  for (const auto& x : sources)
    out.emplace_back(cards.port(run, card, false, x.port),
                     cards.index(run, x.card), x.invocation);
  return out;
}

auto bind_failure(sql::Db& db, sql::Stmt& st, int i, const std::string& run,
                  const std::optional<FailureData>& failure) -> void {
  if (!failure) {
    st.bind_null(i);
    return;
  }
  S::RecordedFailureT record;
  auto fields = *failure;
  if (fields.diagnostic && fields.diagnostic->size() > kInlineHistoryBytes) {
    const auto digest = digest_bytes(put_diagnostic(db, run, *fields.diagnostic));
    record.diagnostic.assign(digest.begin(), digest.end());
    fields.diagnostic.reset();
  }
  const auto bytes = fields.to_bytes();
  record.fields.assign(bytes.begin(), bytes.end());
  st.bind_blob(i, flat::encode<S::RecordedFailure>(record));
}

auto col_failure(sql::Db& db, const sql::Stmt& st, int c,
                 const std::string& run) -> std::optional<FailureData> {
  if (st.is_null(c)) return std::nullopt;
  const auto record = flat::decode<S::RecordedFailure>(st.blob(c));
  if (!record) throw sql::Error("broken recorded failure");
  auto failure =
      FailureData::from_bytes({record->fields.begin(), record->fields.end()});
  if (!failure) throw sql::Error("broken failure fields");
  if (!record->diagnostic.empty())
    failure->diagnostic = history_files::read_registered(
        db, diagnostic_path(run, digest_hex({reinterpret_cast<const char*>(
                                                 record->diagnostic.data()),
                                             record->diagnostic.size()})));
  return failure;
}

auto schema_path(const std::string& hash) -> std::string {
  return "schemas/" + hash + ".bfbs";
}

// Where a recorded port value lives; a value written again for the same
// invocation and port gets the next generation.
auto value_path(const std::string& run_id, const CardPath& card,
                uint64_t invocation, int64_t side, int64_t port,
                int64_t generation) -> std::string {
  auto path = "runs/" + run_id + "/values/" + path_key(card) + "/@" +
              std::to_string(invocation) + (side ? "/out/" : "/in/") +
              std::to_string(port) + ".fb";
  if (generation) path += "." + std::to_string(generation);
  return path;
}

auto put_schema(sql::Db& db, const types::Type& t) -> std::string;

// The value type row of a recorded value's schema and root type.
auto value_type(sql::Db& db, const types::Type& t) -> int64_t {
  const auto schema = digest_bytes(put_schema(db, t));
  auto st = db.prepare(
      "SELECT id FROM value_types WHERE schema=? AND root_type=?");
  if (st.bind_blob(1, schema).bind(2, t.root_type).step()) return st.i64(0);
  auto insert = db.prepare(
      "INSERT INTO value_types(schema, root_type) VALUES(?,?) RETURNING id");
  insert.bind_blob(1, schema).bind(2, t.root_type).step();
  return insert.i64(0);
}

struct StoredValueRow {
  std::string port;
  std::string schema;  // hex SHA-256, "" for an untyped value
  std::string root_type;
  std::string path;
  std::string hash;  // hex SHA-256 of the bytes
};

// The recorded values of one side of an invocation, by port name.
auto stored_values(sql::Db& db, const std::string& run_id,
                   const CardPath& card, uint64_t invocation, int side,
                   const std::optional<std::string>& port = std::nullopt)
    -> std::vector<StoredValueRow> {
  auto st = db.prepare(
      "SELECT v.run, v.card, v.port, t.schema, t.root_type, v.generation, "
      "v.hash FROM ivalues v LEFT JOIN value_types t ON t.id=v.type "
      "WHERE v.run=" TSUGUMI_RUN_KEY(1) " AND v.card=" TSUGUMI_CARD_KEY(1, 2)
      " AND v.invocation=?3 AND v.side=?4");
  st.bind(1, run_id).bind(2, path_key(card)).bind(3, invocation).bind(4, side);
  std::unique_ptr<RunCards> cards;
  std::vector<StoredValueRow> out;
  while (st.step()) {
    if (!cards) cards = std::make_unique<RunCards>(db);
    auto name = cards->port_name(st.i64(0), st.i64(1), side != 0,
                                 static_cast<uint32_t>(st.i64(2)));
    if (port && name != *port) continue;
    StoredValueRow row;
    row.path =
        value_path(run_id, card, invocation, side, st.i64(2), st.i64(5));
    row.port = std::move(name);
    if (!st.is_null(3)) {
      row.schema = digest_hex(st.blob(3));
      row.root_type = st.text(4);
    }
    row.hash = digest_hex(st.blob(6));
    out.push_back(std::move(row));
  }
  std::ranges::sort(out, {}, &StoredValueRow::port);
  return out;
}

auto put_schema(sql::Db& db, const types::Type& t) -> std::string {
  const auto hash = t.hash.empty() ? crypto::sha256_hex(t.bfbs) : t.hash;
  const auto path = schema_path(hash);
  if (!history_files::size(db, path)) history_files::create(db, path, t.bfbs);
  return hash;
}

constexpr const char* kRunSummaryColumns =
    "run_id, state, accepted_at, started_at, ended_at, target, propagate, "
    "(SELECT commit_id FROM run_commits c WHERE c.run = runs.seq), "
    "partial_run, uses_partial_result";
constexpr int kRunSummaryColumnCount = 10;

// The document revisions a run executed are the live document's: history
// keeps its commit instead.
auto run_row(const sql::Stmt& st) -> RunSummaryData {
  RunSummaryData s;
  s.status.run_id = st.text(0);
  s.status.state = static_cast<RunState>(st.i64(1));
  s.status.accepted_at = st.opt_i64(2);
  s.status.started_at = st.opt_i64(3);
  s.status.ended_at = st.opt_i64(4);
  s.target = path_from_key(st.text(5));
  s.propagate = st.i64(6) != 0;
  if (!st.is_null(7)) s.status.commit = bytes_hex(st.blob(7));
  s.status.partial_run = st.i64(8) != 0;
  s.status.uses_partial_result = st.i64(9) != 0;
  return s;
}

auto read_run(sql::Db& db, sql::Stmt& st) -> std::optional<RunSummaryData> {
  if (!st.step()) return std::nullopt;
  auto row = run_row(st);
  row.status.failure =
      col_failure(db, st, kRunSummaryColumnCount, *row.status.run_id);
  return row;
}

auto is_file_db(sql::Db& db) -> bool {
  const auto* file = sqlite3_db_filename(db.get(), "main");
  return file && *file;
}

auto log_truncated_at(sql::Db& db, const std::string& run_id,
                      const CardPath& card, uint64_t invocation,
                      bool build = false) -> std::optional<uint64_t> {
  // The existing table has one row per invocation key. Build and journal
  // share a separate budget, represented by the negative invocation number.
  // A live run's temporary database names the run and Card as text.
  auto st = db.prepare(
      is_file_db(db) ? "SELECT limit_bytes FROM log_truncations WHERE "
                       "run=" RUN_KEY(1) " AND card=" CARD_KEY(1, 2)
                       " AND invocation=?3"
                     : "SELECT limit_bytes FROM log_truncations WHERE "
                       "run_id=?1 AND card=?2 AND invocation=?3");
  st.bind(1, run_id)
      .bind(2, path_key(card))
      .bind(3, build ? -static_cast<int64_t>(invocation)
                     : static_cast<int64_t>(invocation));
  return st.step() ? st.opt_u64(0) : std::nullopt;
}

// The columns inv_row reads, from `invocations i JOIN run_cards c`.
constexpr const char* kInvocationColumns =
    "c.path AS card, i.invocation, i.state, i.started_at, i.ended_at, "
    "NULL, i.failure, i.waiting, i.record, i.build_cached, "
    "i.detail, i.run, i.card AS card_index, i.activation";
constexpr const char* kInvocationFrom =
    " FROM invocations i JOIN run_cards c ON c.run=i.run AND c.card=i.card ";

// ?1 is the run ID in each selection. Output truncation takes precedence
// over truncation of the build stream stored under the negative invocation.
auto invocation_rows(sql::Db& db, const std::string& where,
                     const std::string& order = {}) -> sql::Stmt {
  return db.prepare(
      std::string("SELECT r.*, coalesce("
      "(SELECT limit_bytes FROM log_truncations WHERE run=r.run AND card=r.card_index AND invocation=r.invocation),"
      "(SELECT limit_bytes FROM log_truncations WHERE run=r.run AND card=r.card_index AND invocation=-r.invocation)) "
      "FROM (SELECT ") + kInvocationColumns + kInvocationFrom + where +
      ") AS r " + order);
}

constexpr int kTruncationColumn = 14;

// invocations.record: how far the invocation's record got.
enum class Record : int {
  started = 0,       // its final record has not committed
  finished = 1,      // finished, without recorded values
  with_values = 2,   // finished, with its input and output values
};

auto inv_row(sql::Db& db, RunCards& cards, const sql::Stmt& st,
             const std::string& run_id,
             std::vector<InputSourceData>* sources = nullptr)
    -> InvocationSummaryData {
  InvocationSummaryData s;
  s.run_id = run_id;
  s.card = path_from_key(st.text(0));
  s.invocation = st.u64(1);
  s.log_truncated_at_bytes = st.opt_u64(kTruncationColumn);
  s.state = static_cast<CardState>(st.i64(2));
  s.started_at = st.opt_i64(3);
  s.ended_at = st.opt_i64(4);
  // The duration is derived from the stored start and end.
  if (s.started_at && s.ended_at)
    s.duration_ms =
        static_cast<uint64_t>(std::max<int64_t>(0, *s.ended_at - *s.started_at));
  s.failure = col_failure(db, st, 6, run_id);
  const auto run = st.i64(11);
  const auto card = st.i64(12);
  if (!st.is_null(7)) s.waiting = waiting_from(cards, run, card, st.blob(7));
  if (!st.is_null(9)) s.build_cached = st.i64(9) != 0;
  s.batch_activation = st.opt_u64(13);
  if (!st.is_null(10)) detail_into(cards, run, card, st.blob(10), s, sources);
  if (st.i64(8) == static_cast<int>(Record::with_values)) {
    auto ports = db.prepare(
        "SELECT side, port FROM ivalues WHERE run=? AND card=? AND invocation=?");
    ports.bind(1, run).bind(2, card).bind(3, s.invocation);
    while (ports.step()) {
      const bool output = ports.i64(0) != 0;
      const auto port = static_cast<uint32_t>(ports.i64(1));
      s.add_recorded_port(output, cards.port_name(run, card, output, port));
    }
  }
  return s;
}

constexpr std::string_view kLiveLogTables = R"SQL(
CREATE TABLE IF NOT EXISTS log_truncations(
  run_id TEXT NOT NULL, card TEXT NOT NULL, invocation INTEGER NOT NULL,
  limit_bytes INTEGER NOT NULL, PRIMARY KEY(run_id, card, invocation));
CREATE TABLE IF NOT EXISTS logs(
  run_id TEXT NOT NULL, card TEXT NOT NULL,
  invocation INTEGER NOT NULL, stream INTEGER NOT NULL,
  run_off INTEGER NOT NULL, card_off INTEGER NOT NULL, inv_off INTEGER NOT NULL,
  run_lf INTEGER NOT NULL, card_lf INTEGER NOT NULL, inv_lf INTEGER NOT NULL,
  lf_count INTEGER NOT NULL, data BLOB NOT NULL, continues_entry INTEGER NOT NULL);
CREATE INDEX IF NOT EXISTS logs_run ON logs(run_id, stream, run_off);
CREATE INDEX IF NOT EXISTS logs_card ON logs(run_id, card, stream, card_off);
CREATE INDEX IF NOT EXISTS logs_inv ON logs(run_id, card, invocation, stream, inv_off);
CREATE TABLE IF NOT EXISTS log_terminal_ends(
  run_id TEXT NOT NULL, card TEXT NOT NULL, invocation INTEGER NOT NULL, stream INTEGER NOT NULL,
  end_cell INTEGER NOT NULL, cursor INTEGER NOT NULL, line_start INTEGER NOT NULL,
  newlines INTEGER NOT NULL, redrawn_at INTEGER NOT NULL,
  PRIMARY KEY (run_id, card, invocation, stream)) WITHOUT ROWID;
CREATE TABLE IF NOT EXISTS log_terminal_tiles(
  run_id TEXT NOT NULL, card TEXT NOT NULL, invocation INTEGER NOT NULL, stream INTEGER NOT NULL,
  tile INTEGER NOT NULL, line INTEGER NOT NULL, starts_line INTEGER NOT NULL, data BLOB NOT NULL,
  PRIMARY KEY (run_id, card, invocation, stream, tile)) WITHOUT ROWID;
)SQL";

}  // namespace

auto History::open_live_logs() -> std::unique_ptr<sql::Db> {
  // SQLite owns and removes the temporary database when the run releases it.
  auto db = std::make_unique<sql::Db>("", false);
  db->exec(kLiveLogTables);
  return db;
}

History::History(HistoryPlace place, std::string fault)
    : place_(std::move(place)), path_(place_.database), fault_(std::move(fault)) {
  writer_db_ = std::make_unique<sql::Db>(path_.string());
  attach(*writer_db_);
  // Single process owns the database (guarded by the project lock).
  writer_db_->exec("PRAGMA journal_mode=WAL");
  writer_db_->exec("PRAGMA synchronous=NORMAL");
  writer_db_->exec("PRAGMA foreign_keys=ON");
  writer_db_->initialize(init_schema, {}, sql::Db::MissingTables::Report);
  // After the database was chosen (history_copy::place), so the tails it
  // trims are the ones the database that opens does not list.
  history_files::recover(*writer_db_);
  if (place_.copy.empty()) {
    // The project's own database: a copy made by another environment
    // (history_copy) no longer describes it.
    writer_db_->exec("DELETE FROM history_copies");
  } else if (!std::filesystem::exists(place_.copy)) {
    // A new database gets its copy now, so the project always has one.
    write_copy(false);
  }
  writer_ = std::thread([this] { writer_loop(); });
  if (!place_.copy.empty()) copier_ = std::thread([this] { copier_loop(); });
}

void History::copy_soon() {
  if (place_.copy.empty()) return;
  {
    std::lock_guard lock(copy_mu_);
    copy_requested_ = true;
  }
  copy_cv_.notify_all();
}

void History::copier_loop() {
  std::unique_lock lock(copy_mu_);
  while (!copy_stopping_) {
    copy_cv_.wait_for(lock, kCopyInterval,
                      [&] { return copy_requested_ || copy_stopping_; });
    if (copy_stopping_) return;
    copy_requested_ = false;
    if (commits_.load() == copied_commits_) continue;
    lock.unlock();
    try {
      write_copy(true);
    } catch (const std::exception& error) {
      log::error(std::string("cannot copy the run history to the project: ") +
                 error.what());
    }
    lock.lock();
  }
}

void History::write_copy(bool writer) {
  // A new mark, committed before the snapshot so the copy holds it: the
  // database that holds a copy's newest mark is that copy or newer.
  // Marks older than the project's current copy name copies it no longer
  // has; the current one stays until the new copy replaces it.
  const auto mark = history_files::uuid_bytes(crypto::uuid4());
  int64_t seq = 0;
  const auto put = [&](sql::Db& db) {
    db.prepare("DELETE FROM history_copies WHERE seq<?")
        .bind(1, copied_seq_)
        .run();
    auto insert = db.prepare(
        "INSERT INTO history_copies(token) VALUES(?) RETURNING seq");
    insert.bind_blob(1, mark);
    if (!insert.step()) throw sql::Error("cannot mark the history copy");
    seq = insert.i64(0);
  };
  if (writer)
    write_sync(put);
  else
    put(*writer_db_);
  const auto commits = commits_.load();
  history_copy::write(place_.database, place_.copy);
  copied_commits_ = commits;
  copied_seq_ = seq;
}

namespace {
constexpr char kHistoryClient[] = "tsugumi.history";
}  // namespace

void History::attach(sql::Db& db) {
  sqlite3_set_clientdata(db.get(), kHistoryClient, this, nullptr);
  history_files::set_root(db, &place_.state);
}

auto History::of(sql::Db& db) -> History* {
  return static_cast<History*>(sqlite3_get_clientdata(db.get(), kHistoryClient));
}

History::~History() {
  if (copier_.joinable()) {
    {
      std::lock_guard lock(copy_mu_);
      copy_stopping_ = true;
    }
    copy_cv_.notify_all();
    copier_.join();
  }
  {
    std::lock_guard<std::mutex> l(wmu_);
    stopping_ = true;
  }
  wcv_.notify_all();
  if (writer_.joinable()) writer_.join();
  if (place_.copy.empty()) return;
  // The environment stops: every commit reaches the project's copy, and the
  // copy is marked as matching the database for the next start.
  try {
    if (commits_.load() != copied_commits_) write_copy(false);
    history_copy::mark_copied(place_);
  } catch (const std::exception& error) {
    log::error(std::string("cannot copy the run history to the project: ") +
               error.what());
  }
}

void History::init_schema(sql::Db& db) {
  history_files::initialize(db);
  history_log::initialize(db);
  db.exec(R"SQL(
CREATE TABLE IF NOT EXISTS runs(
  seq INTEGER PRIMARY KEY AUTOINCREMENT,
  run_id CHAR(36) NOT NULL UNIQUE,
  state INTEGER NOT NULL,
  accepted_at INTEGER, started_at INTEGER, ended_at INTEGER, failure BLOB,
  target TEXT NOT NULL, propagate INTEGER NOT NULL,
  partial_run INTEGER NOT NULL, uses_partial_result INTEGER NOT NULL);
CREATE TABLE IF NOT EXISTS run_cards(
  run INTEGER NOT NULL, card INTEGER NOT NULL, path TEXT NOT NULL, definition BLOB,
  PRIMARY KEY(run, card), UNIQUE(run, path)) WITHOUT ROWID;
CREATE INDEX IF NOT EXISTS run_cards_by_path ON run_cards(path, run);
CREATE TABLE IF NOT EXISTS run_batches(
  run INTEGER NOT NULL, card INTEGER NOT NULL, activation INTEGER NOT NULL,
  first_invocation INTEGER NOT NULL, invocation_count INTEGER NOT NULL,
  execution_list INTEGER NOT NULL, complete INTEGER NOT NULL, failed INTEGER NOT NULL, outputs BLOB NOT NULL,
  PRIMARY KEY(run, card, activation)) WITHOUT ROWID;
CREATE TABLE IF NOT EXISTS run_commits(run INTEGER PRIMARY KEY, commit_id BLOB NOT NULL);
CREATE TABLE IF NOT EXISTS invocations(
  run INTEGER NOT NULL, card INTEGER NOT NULL, invocation INTEGER NOT NULL,
  activation INTEGER, state INTEGER NOT NULL, started_at INTEGER, ended_at INTEGER,
  failure BLOB, waiting BLOB, record INTEGER NOT NULL,
  build_cached INTEGER, detail BLOB,
  PRIMARY KEY(run, card, invocation)) WITHOUT ROWID;
CREATE TABLE IF NOT EXISTS value_types(
  id INTEGER PRIMARY KEY, schema BLOB NOT NULL, root_type TEXT NOT NULL,
  UNIQUE(schema, root_type));
CREATE TABLE IF NOT EXISTS ivalues(
  run INTEGER NOT NULL, card INTEGER NOT NULL, invocation INTEGER NOT NULL, side INTEGER NOT NULL,
  port INTEGER NOT NULL, type INTEGER, generation INTEGER NOT NULL, hash BLOB NOT NULL,
  PRIMARY KEY(run, card, invocation, side, port)) WITHOUT ROWID;
CREATE TABLE IF NOT EXISTS artifacts(
  id BLOB NOT NULL, run INTEGER NOT NULL, card INTEGER NOT NULL,
  invocation INTEGER NOT NULL, sequence INTEGER NOT NULL, counter INTEGER NOT NULL,
  keep INTEGER NOT NULL, tree_hash BLOB NOT NULL,
  PRIMARY KEY (id)) WITHOUT ROWID;
CREATE INDEX IF NOT EXISTS artifacts_run ON artifacts(run, card, invocation, counter);
CREATE TABLE IF NOT EXISTS view_pictures(
  run INTEGER NOT NULL, card INTEGER NOT NULL, implementation_index INTEGER NOT NULL,
  implementation_label TEXT NOT NULL, name TEXT NOT NULL, session BLOB NOT NULL,
  mode INTEGER NOT NULL, width INTEGER NOT NULL, height INTEGER NOT NULL,
  PRIMARY KEY(run, card, implementation_index, implementation_label, name),
  UNIQUE(run, session)) WITHOUT ROWID;
CREATE TABLE IF NOT EXISTS checkpoints(
  run INTEGER NOT NULL, card INTEGER NOT NULL, invocation INTEGER NOT NULL,
  reached_at INTEGER NOT NULL, title TEXT NOT NULL, body TEXT NOT NULL,
  PRIMARY KEY(run, card, invocation));
CREATE TABLE IF NOT EXISTS invocation_counter(
  singleton INTEGER PRIMARY KEY CHECK(singleton=1), value INTEGER NOT NULL);
INSERT OR IGNORE INTO invocation_counter VALUES(1,0);
CREATE TABLE IF NOT EXISTS remote_jobs(
  job_id BLOB PRIMARY KEY, run INTEGER NOT NULL, card INTEGER NOT NULL, invocation INTEGER NOT NULL,
  instance TEXT NOT NULL, fingerprint BLOB NOT NULL,
  UNIQUE(run, card, invocation));
CREATE TABLE IF NOT EXISTS remote_releases(
  job_id BLOB PRIMARY KEY, service TEXT NOT NULL,
  instance TEXT NOT NULL, fingerprint BLOB NOT NULL);
CREATE TABLE IF NOT EXISTS recorded_batches(
  run INTEGER NOT NULL, card INTEGER NOT NULL, activation INTEGER NOT NULL,
  signature BLOB NOT NULL, first_invocation INTEGER NOT NULL, count INTEGER NOT NULL,
  execution_list INTEGER NOT NULL, PRIMARY KEY(run,card,activation)) WITHOUT ROWID;
CREATE TABLE IF NOT EXISTS pending_history_deletions(
  op_id TEXT PRIMARY KEY, digest BLOB NOT NULL, ids TEXT NOT NULL,
  artifact_bytes INTEGER NOT NULL, database_bytes INTEGER NOT NULL);
CREATE TABLE IF NOT EXISTS history_copies(
  seq INTEGER PRIMARY KEY, token BLOB NOT NULL);
CREATE TABLE IF NOT EXISTS receipts(
  op_id TEXT PRIMARY KEY, kind INTEGER NOT NULL, digest BLOB NOT NULL, result BLOB NOT NULL, file BLOB, size INTEGER NOT NULL);
)SQL");
}

History::ReaderLease History::acquire_reader() {
  std::unique_ptr<sql::Db> db;
  {
    std::lock_guard<std::mutex> l(rmu_);
    if (!reader_pool_.empty()) {
      db = std::move(reader_pool_.back());
      reader_pool_.pop_back();
    }
  }
  if (!db) {
    db = std::make_unique<sql::Db>(path_.string(), true);
    db->exec("PRAGMA query_only=ON");
    attach(*db);
  }
  return ReaderLease{this, std::move(db)};
}

void History::release_reader(std::unique_ptr<sql::Db> db) {
  std::lock_guard<std::mutex> l(rmu_);
  constexpr size_t kMaxIdleReaders = 16;
  if (reader_pool_.size() < kMaxIdleReaders) {
    reader_pool_.push_back(std::move(db));
  }
}

void History::submit(Work work, std::function<void(bool)> done, Sync sync) {
  std::unique_lock<std::mutex> l(wmu_);
  wspace_.wait(l, [&] { return wq_.size() < 1024 || stopping_; });
  wq_.push_back({std::move(work), std::move(done), sync});
  if (wq_.size() == 1) wcv_.notify_one();
}

void History::flush() {
  try {
    write_sync({});
  } catch (const Failed&) {
  }
}

void History::write_sync(const Work& work, Sync sync) {
  std::mutex m;
  std::condition_variable cv;
  bool finished = false;
  bool ok = false;
  submit(
      work,
      [&](bool r) {
        std::lock_guard<std::mutex> l(m);
        ok = r;
        finished = true;
        cv.notify_one();
      },
      sync);
  std::unique_lock<std::mutex> l(m);
  cv.wait(l, [&] { return finished; });
  if (!ok)
    throw Failed(FailureKind::persistence_failed, "history write failed");
}

void History::writer_loop() {
  std::vector<Queued> batch;
  while (true) {
    batch.clear();
    {
      std::unique_lock<std::mutex> l(wmu_);
      wcv_.wait(l, [&] { return stopping_ || !wq_.empty(); });
      if (wq_.empty() && stopping_) return;
      // Group a few queued writes into one transaction; each keeps its order.
      while (!wq_.empty() && batch.size() < 64) {
        batch.push_back(std::move(wq_.front()));
        wq_.pop_front();
      }
      wspace_.notify_all();
    }
    // The safety level can only change between transactions.
    const bool durable = std::ranges::any_of(
        batch, [](const auto& q) { return q.sync != Sync::normal; });
    struct Level {
      sql::Db& db;
      bool durable;
      Level(sql::Db& d, bool on) : db(d), durable(on) {
        if (durable) db.exec("PRAGMA synchronous=FULL");
      }
      ~Level() {
        if (!durable) return;
        try {
          db.exec("PRAGMA synchronous=NORMAL");
        } catch (const std::exception& e) {
          log::error(std::string("cannot restore history sync level: ") +
                     e.what());
        }
      }
    } level(*writer_db_, durable);
    auto commit = [&](std::span<Queued> writes) {
      // Progress and flush barriers keep their place without starting a
      // transaction or marking the copy dirty. Reclamation still runs.
      if (std::ranges::none_of(writes, [](const auto& q) {
            return q.work || q.sync != Sync::normal;
          }))
        return true;
      bool reclaimed = true;
      try {
        history_files::write(*writer_db_, file_readers_, [&] {
          for (auto& queued : writes)
            if (queued.work) queued.work(*writer_db_);
        });
      } catch (const history_files::ReclamationError& error) {
        // The database already committed. Its copy must advance even when
        // physical removal is pending. Only deletion acknowledgements fail.
        log::error(std::string("history file deletion pending: ") +
                   error.what());
        reclaimed = false;
      }
      commits_.fetch_add(1);
      return reclaimed;
    };
    bool reclaimed;
    try {
      reclaimed = commit(batch);
    } catch (const std::exception& e) {
      log::error(std::string("history batch failed, retrying individually: ") +
                 e.what());
      // Retry one by one so a single bad write does not lose the others.
      for (auto& item : batch) {
        bool one;
        try {
          one = commit({&item, 1}) || item.sync != Sync::reclaim;
        } catch (const std::exception& e) {
          log::error(std::string("history write failed: ") + e.what());
          one = false;
        }
        if (item.done) item.done(one);
      }
      continue;
    }
    for (auto& queued : batch)
      if (queued.done) queued.done(reclaimed || queued.sync != Sync::reclaim);
  }
}

void History::insert_run(sql::Db& db, const RunSummaryData& s) {
  db.prepare(
        "INSERT INTO runs(run_id, state, accepted_at, started_at, "
        "ended_at, failure, target, propagate, "
        "partial_run, uses_partial_result) "
        "VALUES(?,?,?,?,?,?,?,?,?,?)")
      .bind(1, *s.status.run_id)
      .bind(2, static_cast<int>(s.status.state))
      .bind(3, s.status.accepted_at)
      .bind(4, s.status.started_at)
      .bind(5, s.status.ended_at)
      .bind_null(6)
      .bind(7, path_key(s.target))
      .bind(8, s.propagate)
      .bind(9, s.status.partial_run)
      .bind(10, s.status.uses_partial_result)
      .run();
  if (s.status.commit)
    db.prepare(
          "INSERT OR REPLACE INTO run_commits(run, commit_id) VALUES(?,?)")
        .bind(1, keys::run(db, *s.status.run_id))
        .bind_blob(2, hex_bytes(*s.status.commit))
        .run();
  if (s.status.failure) update_run(db, s.status);
}

void History::update_run(sql::Db& db, const RunStatusData& s) {
  if (s.terminal()) history_log::seal(db, *s.run_id);
  auto st = db.prepare(
      "UPDATE runs SET state=?, started_at=?, ended_at=?, failure=?, "
      "partial_run=?, uses_partial_result=? WHERE run_id=?");
  st.bind(1, static_cast<int>(s.state))
      .bind(2, s.started_at)
      .bind(3, s.ended_at);
  bind_failure(db, st, 4, *s.run_id, s.failure);
  st.bind(5, s.partial_run)
      .bind(6, s.uses_partial_result)
      .bind(7, *s.run_id)
      .run();
}

namespace {

// A skipped Card or a preparation failure can have just a final record.
auto put_invocation(sql::Db& db, RunCards& cards,
                    const InvocationSummaryData& s,
                    const InvocationRecordData* record)
    -> std::pair<int64_t, int64_t> {
  const auto run = keys::run(db, s.run_id);
  const auto card = keys::card(db, run, path_key(s.card));
  auto st = db.prepare_cached(R"SQL(
    INSERT INTO invocations(run, card, invocation, state, started_at,
      ended_at, failure, waiting, record, build_cached, detail, activation)
    VALUES(?,?,?,?,?,?,?,?,?,?,?,?)
    ON CONFLICT(run, card, invocation) DO UPDATE SET
      activation=excluded.activation,
      state=excluded.state, started_at=excluded.started_at,
      ended_at=excluded.ended_at, failure=excluded.failure,
      waiting=excluded.waiting, record=excluded.record,
      build_cached=excluded.build_cached, detail=excluded.detail
  )SQL");
  st.bind(1, run)
      .bind(2, card)
      .bind(3, s.invocation)
      .bind(4, static_cast<int>(s.state))
      .bind(5, s.started_at)
      .bind(6, s.ended_at);
  bind_failure(db, st, 7, s.run_id, s.failure);
  if (s.waiting.empty())
    st.bind_null(8);
  else
    st.bind_blob(8, waiting_bytes(cards, run, card, s.waiting));
  std::vector<S::InputSource> sources;
  auto stage = Record::started;
  if (record) {
    stage = record->record_io ? Record::with_values : Record::finished;
    st.bind(10, s.build_cached);
    sources = source_structs(cards, run, card, record->input_sources);
  }
  st.bind(9, static_cast<int>(stage))
      .bind_blob(11, detail_bytes(cards, run, card, s, std::move(sources)))
      .bind(12, s.batch_activation)
      .run();
  return {run, card};
}

}  // namespace

auto History::put_status(sql::Db& db, const InvocationSummaryData& s) -> void {
  RunCards cards(db);
  put_invocation(db, cards, s, nullptr);
  cards.save();
}

auto History::start_execution(sql::Db& db, const InvocationSummaryData& s)
    -> uint64_t {
  auto next = db.prepare_cached(
      "UPDATE invocation_counter SET value=value+1 WHERE singleton=1 "
      "AND value<9223372036854775807 RETURNING value");
  if (!next.step()) throw std::runtime_error("invocation sequences exhausted");
  const auto sequence = next.u64(0);
  put_status(db, s);
  return sequence;
}

namespace {

// The batch a finished plain activation's invocation row stands for: one
// invocation, not an execution list, its outputs those the Card declares.
auto plain_batch(RunCards& cards, int64_t run, int64_t card,
                 const sql::Stmt& row) -> RunBatchData {
  // Columns: invocation, activation, state, started_at, detail.
  RunBatchData batch;
  batch.card = cards.path(run, card);
  batch.first_invocation = row.u64(0);
  batch.activation = row.u64(1);
  batch.invocation_count = 1;
  batch.complete = true;
  batch.failed = static_cast<CardState>(row.i64(2)) != CardState::succeeded;
  if (batch.failed) return batch;
  InvocationSummaryData s;
  s.started_at = row.opt_i64(3);
  if (!row.is_null(4)) detail_into(cards, run, card, row.blob(4), s);
  for (const auto& port : cards.ports(run, card, true))
    batch.outputs.push_back(
        {port, std::ranges::contains(s.outputs_sent, port) ? 1u : 0u, false});
  return batch;
}

constexpr const char* kPlainBatchColumns =
    "SELECT invocation, activation, state, started_at, detail FROM invocations ";

auto same_batch(const RunBatchData& a, const RunBatchData& b) -> bool {
  const auto output = [](const RunBatchOutputData& o) {
    return std::tie(o.port, o.count, o.execution_list);
  };
  return a.card == b.card && a.activation == b.activation &&
         a.invocation_count == b.invocation_count &&
         a.execution_list == b.execution_list && a.complete == b.complete &&
         a.failed == b.failed &&
         std::ranges::equal(a.outputs, b.outputs, {}, output, output);
}

}  // namespace

// Only an activation the invocation row cannot stand for keeps a row: an
// execution list, an activation still running, or one whose outcome differs
// from its invocation's (a cancelled run, for example).
auto History::put_batch(sql::Db& db, const RunBatchData& batch) -> void {
  const auto run = keys::run(db, batch.run_id);
  const auto card = keys::card(db, run, path_key(batch.card));
  RunCards cards(db);
  if (batch.complete && !batch.execution_list && batch.invocation_count == 1) {
    auto row = db.prepare_cached(std::string(kPlainBatchColumns) +
                                 "WHERE run=? AND card=? AND invocation=? AND "
                                 "activation=? AND record<>0");
    row.bind(1, run)
        .bind(2, card)
        .bind(3, batch.first_invocation)
        .bind(4, batch.activation);
    if (row.step() && same_batch(plain_batch(cards, run, card, row), batch)) {
      db.prepare_cached(
            "DELETE FROM run_batches WHERE run=? AND card=? AND activation=?")
          .bind(1, run)
          .bind(2, card)
          .bind(3, batch.activation)
          .run();
      return;
    }
  }
  S::BatchOutputsT outputs;
  for (const auto& output : batch.outputs)
    outputs.outputs.emplace_back(cards.port(run, card, true, output.port),
                                 output.count);
  db.prepare_cached(
        "INSERT OR REPLACE INTO run_batches VALUES(?,?,?,?,?,?,?,?,?)")
      .bind(1, run)
      .bind(2, card)
      .bind(3, batch.activation)
      .bind(4, batch.first_invocation)
      .bind(5, static_cast<uint64_t>(batch.invocation_count))
      .bind(6, batch.execution_list)
      .bind(7, batch.complete)
      .bind(8, batch.failed)
      .bind_blob(9, flat::encode<S::BatchOutputs>(outputs))
      .run();
  cards.save();
}

auto History::interrupt_batches(sql::Db& db, const std::string& run_id)
    -> void {
  db.prepare(
        "UPDATE run_batches SET complete=1, failed=1, outputs=? WHERE "
        "run=" RUN_KEY(2) " AND complete=0")
      .bind_blob(1, flat::encode<S::BatchOutputs>({}))
      .bind(2, run_id)
      .run();
}

auto History::put_remote_job(sql::Db& db, const RemoteJobRecord& job) -> void {
  const auto& inv = job.invocation;
  const auto run = keys::run(db, inv.run_id);
  // The job ID and the spec's fingerprint are SHA-256 digests the core
  // computes; the instance is the worker's own identifier, kept as it sent it.
  db.prepare("INSERT INTO remote_jobs VALUES(?,?,?,?,?,?)")
      .bind_blob(1, digest_bytes(inv.execution_job_id))
      .bind(2, run)
      .bind(3, keys::card(db, run, path_key(inv.card)))
      .bind(4, inv.invocation)
      .bind(5, job.instance)
      .bind_blob(6, digest_bytes(crypto::sha256_hex(job.spec)))
      .run();
}

auto History::has_remote_jobs(sql::Db& db) -> bool {
  auto st = db.prepare("SELECT 1 FROM remote_jobs LIMIT 1");
  return st.step();
}

void History::record_unfinished(sql::Db& db, const InvocationRecordData& r) {
  history_log::seal(db, r.summary.run_id);
  RunCards cards(db);
  put_invocation(db, cards, r.summary, &r);
  cards.save();
}

auto History::commit_invocation(
    const InvocationRecordData& record,
    const std::vector<std::pair<LogStream, std::string>>& auxiliary,
    bool truncated) -> std::map<LogStream, std::vector<LogEnd>> {
  const auto& s = record.summary;
  std::map<LogStream, std::vector<LogEnd>> ends;
  write_sync(
      [&](sql::Db& db) {
        for (const auto& [stream, text] : auxiliary)
          ends[stream] =
              append_log(db, s.run_id, s.card, s.invocation, stream, text);
        if (truncated)
          mark_log_truncated(db, s.run_id, s.card, s.invocation,
                             kInvocationLogLimitBytes, true);
        complete_invocation(db, record);
      },
      s.execution_job_id.empty() ? Sync::normal : Sync::durable);
  return ends;
}

void History::complete_invocation(sql::Db& db,
                                  const InvocationRecordData& r) const {
  if (fault_ == "history_invocation")
    throw sql::Error("injected fault: invocation record write failed");
  const auto& s = r.summary;
  history_log::seal(db, s.run_id);
  RunCards cards(db);
  const auto [run, card] = put_invocation(db, cards, s, &r);
  if (!s.execution_job_id.empty()) {
    auto pending = db.prepare(
        "SELECT instance,fingerprint FROM remote_jobs WHERE "
        "job_id=?");
    const auto job = digest_bytes(s.execution_job_id);
    pending.bind_blob(1, job);
    // The job's scratch on the worker goes with the invocation's end, an
    // interruption included. Scratch is tmp and is cleaned up by design; to
    // keep files, a Card mounts a host folder (grants.hostPaths).
    if (pending.step())
      db.prepare("INSERT OR REPLACE INTO remote_releases VALUES(?,?,?,?)")
          .bind_blob(1, job)
          .bind(2, s.execution_service)
          .bind(3, pending.text(0))
          .bind_blob(4, pending.blob(1))
          .run();
    db.prepare("DELETE FROM remote_jobs WHERE job_id=?")
        .bind_blob(1, job)
        .run();
  }
  if (!r.inputs.empty() || !r.outputs.empty()) {
    auto old = db.prepare_cached(
        "SELECT generation FROM ivalues WHERE run=? AND card=? AND "
        "invocation=? AND side=? AND port=?");
    auto insert = db.prepare_cached(
        "INSERT OR REPLACE INTO ivalues(run, card, invocation, side, port, "
        "type, generation, hash) VALUES(?,?,?,?,?,?,?,?)");
    auto put = [&](const Value& v, int side) {
      const int64_t port = cards.port(run, card, side != 0, v.name);
      int64_t generation = 0;
      if (old.bind(1, run)
              .bind(2, card)
              .bind(3, s.invocation)
              .bind(4, side)
              .bind(5, port)
              .step()) {
        history_files::retire(db, value_path(s.run_id, s.card, s.invocation,
                                              side, port, old.i64(0)));
        generation = old.i64(0) + 1;
      }
      old.reset();
      history_files::create(
          db, value_path(s.run_id, s.card, s.invocation, side, port, generation),
          v.bytes);
      insert.bind(1, run)
          .bind(2, card)
          .bind(3, s.invocation)
          .bind(4, side)
          .bind(5, port)
          .bind(7, generation)
          .bind_blob(8, digest_bytes(crypto::sha256_hex(v.bytes)));
      if (v.type) insert.bind(6, value_type(db, *v.type));
      insert.run();
      insert.reset();
    };
    for (const auto& v : r.inputs) put(v, 0);
    for (const auto& v : r.outputs) put(v, 1);
  }
  cards.save();
}

namespace {
auto receipt_path(std::string_view uuid) -> std::string {
  return "receipts/" + history_files::uuid_text(uuid);
}
}  // namespace

namespace {
constexpr std::string_view kTreeHashPrefix = "tree:";
}  // namespace

auto History::artifact_location(const std::string& run_id, const CardPath& card,
                                uint64_t invocation, uint64_t counter)
    -> std::string {
  auto location = ".tsugumi/artifacts/" + run_id;
  for (const auto& segment : card) location += "/" + segment;
  return location + "/@" + std::to_string(invocation) + "/" +
         std::to_string(counter);
}

// The location is derived from the keys (artifact_location); the tree hash
// is kept as its 32 bytes.
void History::put_artifact(sql::Db& db, const ArtifactData& a) {
  if (!a.tree_hash.starts_with(kTreeHashPrefix))
    throw sql::Error("invalid artifact tree hash");
  if (a.location != artifact_location(a.run_id, a.card, a.invocation, a.counter))
    throw sql::Error("artifact outside its derived location");
  const auto run = keys::run(db, a.run_id);
  db.prepare(
        "INSERT INTO artifacts(id, run, card, invocation, sequence, counter, "
        "keep, tree_hash) VALUES(?,?,?,?,?,?,?,?)")
      .bind_blob(1, a.id)
      .bind(2, run)
      .bind(3, keys::card(db, run, path_key(a.card)))
      .bind(4, a.invocation)
      .bind(5, a.sequence)
      .bind(6, a.counter)
      .bind(7, a.keep)
      .bind_blob(8, digest_bytes(a.tree_hash.substr(kTreeHashPrefix.size())))
      .run();
}

namespace {
// receipts.kind: the operations whose replies the run history keeps.
constexpr std::array<std::string_view, 7> kReceiptKinds{
    "run",     "version",        "checkout",
    "cache_clear", "history_delete", "history_category_delete",
    "shell"};

auto receipt_kind(std::string_view kind) -> int {
  const auto found = std::ranges::find(kReceiptKinds, kind);
  if (found == kReceiptKinds.end())
    throw sql::Error("unknown receipt kind " + std::string(kind));
  return static_cast<int>(found - kReceiptKinds.begin()) + 1;
}

auto receipt_kind_name(int64_t kind) -> std::string {
  if (kind < 1 || kind > static_cast<int64_t>(kReceiptKinds.size()))
    throw sql::Error("invalid receipt kind");
  return std::string(kReceiptKinds[kind - 1]);
}
}  // namespace

auto History::digest_blob(const std::string& hex) -> std::string {
  return hex_bytes(hex);
}

void History::put_receipt(sql::Db& db, const std::string& op_id,
                          const std::string& kind, const std::string& digest,
                          const std::string& bytes) {
  auto old = db.prepare(
      "SELECT file FROM receipts WHERE op_id=? AND file IS NOT NULL");
  if (old.bind(1, op_id).step())
    history_files::retire(db, receipt_path(old.blob(0)));
  std::optional<std::string> file;
  if (bytes.size() > kInlineHistoryBytes) {
    file = history_files::uuid_bytes(crypto::uuid4());
    history_files::create(db, receipt_path(*file), bytes);
  }
  auto insert = db.prepare(
      "INSERT OR REPLACE INTO receipts(op_id, kind, digest, result, file, "
      "size) VALUES(?,?,?,?,?,?)");
  insert.bind(1, op_id)
      .bind(2, receipt_kind(kind))
      .bind_blob(3, hex_bytes(digest))
      .bind_blob(4, file ? std::string_view("") : std::string_view(bytes))
      .bind(6, static_cast<uint64_t>(bytes.size()));
  if (file)
    insert.bind_blob(5, *file);
  else
    insert.bind_null(5);
  insert.run();

  // Bound replay payloads the same way as document receipts. Shell
  // uncertainty markers must remain durable because replaying the operation
  // could repeat an external side effect.
  constexpr int kReceiptCount = 2000;
  constexpr int kReceiptBytes = 2 << 20;
  std::vector<int64_t> expired;
  {
    auto rows = db.prepare(R"sql(
      SELECT rowid, kind, CASE WHEN kind = ?3 THEN result END, file FROM receipts
      WHERE rowid IN (
        SELECT rowid FROM (
          SELECT rowid, row_number() OVER recent AS count,
            sum(size + length(CAST(op_id AS BLOB)) +
                length(digest) + 1) OVER recent AS size
          FROM receipts WHERE size > 0
          WINDOW recent AS (ORDER BY rowid DESC)
        ) WHERE count > 1 AND (count > ?1 OR size > ?2)
      )
    )sql");
    rows.bind(1, kReceiptCount)
        .bind(2, kReceiptBytes)
        .bind(3, receipt_kind("shell"));
    while (rows.step()) {
      if (rows.i64(1) == receipt_kind("shell")) {
        const auto result =
            rows.is_null(3) ? rows.blob(2)
                            : history_files::read_registered(
                                  db, receipt_path(rows.blob(3)));
        flatbuffers::Verifier verifier(
            reinterpret_cast<const uint8_t*>(result.data()), result.size());
        if (!verifier.VerifyBuffer<R::OperationReceipt>(nullptr)) continue;
        const auto* receipt =
            flatbuffers::GetRoot<R::OperationReceipt>(result.data());
        const auto* failure = receipt->result_as_Failure();
        if (failure && failure->kind() == FailureKind::interrupted) continue;
      }
      if (!rows.is_null(3))
        history_files::retire(db, receipt_path(rows.blob(3)));
      expired.push_back(rows.i64(0));
    }
  }
  // Keep the idempotency key even after discarding the reply payload.
  auto remove = db.prepare(
      "UPDATE receipts SET result=X'', file=NULL, size=0 WHERE rowid=?");
  for (const auto row : expired) {
    remove.reset();
    remove.bind(1, row).run();
  }
}

std::vector<LogEnd> History::append_log(sql::Db& db, const std::string& run_id,
                                        const CardPath& card,
                                        uint64_t invocation, LogStream stream,
                                        const std::string& text) {
  if (text.empty()) return {};
  if (auto* file = sqlite3_db_filename(db.get(), "main"); file && *file)
    return history_log::append(db, run_id, card, invocation, stream, text);
  int s = static_cast<int>(stream);
  std::string ck = path_key(card);
  auto load = [&](const char* sql_text, bool with_card, bool with_inv) {
    auto st = db.prepare(sql_text);
    int i = 1;
    st.bind(i++, run_id);
    if (with_card) st.bind(i++, ck);
    if (with_inv) st.bind(i++, invocation);
    st.bind(i++, s);
    return st.step() ? LogPosition{st.u64(0), st.u64(1)} : LogPosition{};
  };
  auto r0 = load(
      "SELECT run_off + length(data), run_lf + lf_count FROM logs "
      "WHERE run_id=? AND stream=? ORDER BY run_off DESC LIMIT 1",
      false, false);
  LogPosition c0, i0;
  if (!card.empty()) {
    c0 = load(
        "SELECT card_off + length(data), card_lf + lf_count FROM logs "
        "WHERE run_id=? AND card=? AND stream=? "
        "ORDER BY card_off DESC LIMIT 1",
        true, false);
    i0 = load(
        "SELECT inv_off + length(data), inv_lf + lf_count FROM logs "
        "WHERE run_id=? AND card=? AND invocation=? AND stream=? "
        "ORDER BY inv_off DESC LIMIT 1",
        true, true);
  }
  auto insert = db.prepare(
      "INSERT INTO logs(run_id, card, invocation, stream, run_off, "
      "card_off, inv_off, run_lf, card_lf, inv_lf, lf_count, data, "
      "continues_entry) "
      "VALUES(?,?,?,?,?,?,?,?,?,?,?,?,?)");
  // Bound the extra bytes read and counted around a page boundary, even
  // when one remote log entry is larger than the requested page.
  constexpr size_t chunk_bytes = 64 * 1024;
  for (std::string_view rest(text); !rest.empty();) {
    const auto chunk = rest.substr(0, chunk_bytes);
    const auto lf_count =
        static_cast<uint64_t>(std::ranges::count(chunk, '\n'));
    insert.bind(1, run_id)
        .bind(2, ck)
        .bind(3, invocation)
        .bind(4, s)
        .bind(5, r0.offset)
        .bind(6, c0.offset)
        .bind(7, i0.offset)
        .bind(8, r0.newlines)
        .bind(9, c0.newlines)
        .bind(10, i0.newlines)
        .bind(11, lf_count)
        .bind_blob(12, chunk)
        .bind(13, rest.size() > chunk.size())
        .run();
    insert.reset();
    for (auto* position : {&r0, &c0, &i0}) {
      position->offset += chunk.size();
      position->newlines += lf_count;
    }
    rest.remove_prefix(chunk.size());
  }
  if (stream != LogStream::journal) {
    append_terminal(db, {run_id, "", 0, s}, text, r0.offset);
    if (!card.empty()) {
      append_terminal(db, {run_id, ck, 0, s}, text, c0.offset);
      append_terminal(db, {run_id, ck, invocation, s}, text, i0.offset);
    }
  }
  std::vector<LogEnd> ends{
      {run_id, std::nullopt, std::nullopt, stream, r0.offset}};
  if (!card.empty())
    ends.push_back({run_id, card, invocation, stream, i0.offset});
  return ends;
}

auto History::mark_log_truncated(sql::Db& db, const std::string& run_id,
                                 const CardPath& card, uint64_t invocation,
                                 uint64_t limit_bytes, bool build) -> void {
  auto insert = db.prepare(
      "INSERT OR IGNORE INTO log_truncations VALUES(?,?,?,?)");
  if (is_file_db(db)) {
    const auto run = keys::run(db, run_id);
    insert.bind(1, run).bind(2, keys::card(db, run, path_key(card)));
  } else {
    insert.bind(1, run_id).bind(2, path_key(card));
  }
  insert.bind(3, build ? -static_cast<int64_t>(invocation)
                     : static_cast<int64_t>(invocation))
      .bind(4, limit_bytes)
      .run();
}

std::optional<RunSummaryData> History::run(sql::Db& db,
                                           const std::string& run_id) {
  auto st = db.prepare(std::string("SELECT ") + kRunSummaryColumns +
                       ", failure FROM runs WHERE run_id=?");
  st.bind(1, run_id);
  return read_run(db, st);
}

std::optional<RunSummaryData> History::latest_run(sql::Db& db) {
  auto st = db.prepare(std::string("SELECT ") + kRunSummaryColumns +
                       ", failure FROM runs ORDER BY seq DESC LIMIT 1");
  return read_run(db, st);
}

std::optional<History::ReceiptRow> History::receipt(sql::Db& db,
                                                    const std::string& op_id) {
  auto st = db.prepare(
      "SELECT kind, digest, result, file FROM receipts WHERE op_id=?1 "
      "UNION ALL SELECT ?2, digest, NULL, NULL "
      "FROM pending_history_deletions WHERE op_id=?1");
  st.bind(1, op_id).bind(2, receipt_kind("history_delete"));
  if (!st.step()) return std::nullopt;
  const auto kind = receipt_kind_name(st.i64(0));
  const auto digest = bytes_hex(st.blob(1));
  if (st.is_null(2)) return ReceiptRow{kind, digest, {}, true};
  auto bytes = st.is_null(3) ? st.blob(2)
                             : history_files::read_registered(
                                   db, receipt_path(st.blob(3)));
  if (bytes.empty()) {
    flatbuffers::FlatBufferBuilder builder;
    const auto failure = wire::failure(
        builder,
        FailureData::make(FailureKind::operation_conflict,
                          "the operation was applied and its reply expired"));
    builder.Finish(
        R::CreateOperationReceipt(builder, builder.CreateString(op_id),
                                  R::ReceiptValue::Failure, failure.Union()));
    bytes.assign(reinterpret_cast<const char*>(builder.GetBufferPointer()),
                 builder.GetSize());
  }
  return ReceiptRow{kind, digest, std::move(bytes)};
}

std::vector<InvocationSummaryData> History::latest_invocations(
    sql::Db& db, const std::string& run_id) {
  // Look up the last key once per Card, including unfinished invocations.
  // Correlating MAX with i instead scans the entire invocation history.
  auto st = invocation_rows(
      db,
      "WHERE c.run=" RUN_KEY(1) " AND i.invocation=(SELECT MAX(invocation) "
      "FROM invocations WHERE run=c.run AND card=c.card)",
      "ORDER BY card");
  st.bind(1, run_id);
  RunCards cards(db);
  std::vector<InvocationSummaryData> out;
  while (st.step()) out.push_back(inv_row(db, cards, st, run_id));
  return out;
}

namespace {

// Columns: activation, first_invocation, invocation_count, execution_list,
// complete, failed, outputs.
auto batch_row(RunCards& cards, int64_t run, int64_t card,
               const sql::Stmt& row) -> RunBatchData {
  RunBatchData batch;
  batch.card = cards.path(run, card);
  batch.activation = row.u64(0);
  batch.first_invocation = row.u64(1);
  const auto count = row.u64(2);
  if (count > UINT32_MAX)
    throw std::runtime_error("invalid invocation count in run batch history");
  batch.invocation_count = static_cast<uint32_t>(count);
  batch.execution_list = row.i64(3) != 0;
  batch.complete = row.i64(4) != 0;
  batch.failed = row.i64(5) != 0;
  const auto outputs = flat::decode<S::BatchOutputs>(row.blob(6));
  if (!outputs)
    throw std::runtime_error("invalid outputs in run batch history");
  for (const auto& entry : outputs->outputs)
    batch.outputs.push_back(
        {cards.port_name(run, card, true, entry.port()), entry.count(),
         batch.execution_list});
  return batch;
}

}  // namespace

auto History::latest_batches(sql::Db& db, const std::string& run_id,
                             const std::optional<CardPath>& card)
    -> std::vector<RunBatchData> {
  auto list = db.prepare(
      "SELECT run, card FROM run_cards WHERE run=" RUN_KEY(1)
      " AND (?2 IS NULL OR path=?2) ORDER BY path");
  list.bind(1, run_id);
  if (card)
    list.bind(2, path_key(*card));
  else
    list.bind_null(2);
  RunCards cards(db);
  auto stored = db.prepare(
      "SELECT activation, first_invocation, invocation_count, execution_list, "
      "complete, failed, outputs FROM run_batches WHERE run=? AND card=? "
      "ORDER BY activation DESC LIMIT 1");
  // A later plain activation, if any: its invocation follows the stored
  // batch's first member.
  auto plain = db.prepare(std::string(kPlainBatchColumns) +
                          "WHERE run=?1 AND card=?2 AND invocation>=?3 AND "
                          "activation>?4 AND record<>0 ORDER BY "
                          "invocation DESC LIMIT 1");
  std::vector<RunBatchData> out;
  while (list.step()) {
    const auto run = list.i64(0);
    const auto index = list.i64(1);
    stored.reset();
    plain.reset();
    std::optional<RunBatchData> latest;
    if (stored.bind(1, run).bind(2, index).step())
      latest = batch_row(cards, run, index, stored);
    plain.bind(1, run)
        .bind(2, index)
        .bind(3, latest ? latest->first_invocation : 0)
        .bind(4, latest ? latest->activation : 0);
    if (plain.step()) latest = plain_batch(cards, run, index, plain);
    if (!latest) continue;
    latest->run_id = run_id;
    out.push_back(std::move(*latest));
  }
  return out;
}

std::vector<InvocationSummaryData> History::invocations(
    sql::Db& db, const std::string& run_id, const CardPath& card,
    uint64_t after, uint64_t limit) {
  auto st = invocation_rows(
      db,
      "WHERE i.run=" RUN_KEY(1) " AND i.card=" CARD_KEY(1, 2)
      " AND i.invocation>?3 ORDER BY i.invocation LIMIT ?4",
      "ORDER BY invocation");
  st.bind(1, run_id).bind(2, path_key(card)).bind(3, after).bind(4, limit);
  RunCards cards(db);
  std::vector<InvocationSummaryData> out;
  while (st.step()) out.push_back(inv_row(db, cards, st, run_id));
  return out;
}

auto History::saved_inputs(sql::Db& db, const CardPath& card, std::string run,
                           std::optional<uint64_t> number)
    -> InvocationRecordData {
  if (!number) number = latest_completed(db, run, card);
  auto record = number ? invocation(db, run, card, *number) : std::nullopt;
  if (!record || !record->record_io)
    throw Failed(FailureKind::input_missing,
                 "No recorded inputs for " + path_key(card) + " in run " + run +
                     ". Choose a recorded invocation or run the workflow with "
                     "recordIO enabled.");
  for (const auto& stored : stored_values(db, run, card, *number, 0)) {
    auto bytes = history_files::read_registered(db, stored.path);
    auto type = std::make_shared<types::Type>();
    type->bfbs = history_files::read_registered(db, schema_path(stored.schema));
    type->hash = stored.schema;
    type->root_type = stored.root_type;
    if (crypto::sha256_hex(bytes) != stored.hash ||
        crypto::sha256_hex(type->bfbs) != stored.schema || !type->root())
      throw Failed(FailureKind::input_invalid,
                   "Damaged recorded input " + stored.port);
    record->inputs.push_back(
        {stored.port, type, std::move(bytes), schema_id(*type)});
  }
  return std::move(*record);
}

std::optional<InvocationRecordData> History::invocation(
    sql::Db& db, const std::string& run_id, const CardPath& card, uint64_t n) {
  auto st = invocation_rows(
      db,
      "WHERE i.run=" RUN_KEY(1) " AND i.card=" CARD_KEY(1, 2)
      " AND i.invocation=?3 AND i.record<>0");
  st.bind(1, run_id).bind(2, path_key(card)).bind(3, n);
  if (!st.step()) return std::nullopt;
  RunCards cards(db);
  InvocationRecordData r;
  r.summary = inv_row(db, cards, st, run_id, &r.input_sources);
  r.record_io = st.i64(8) == static_cast<int>(Record::with_values);
  return r;
}

std::optional<InvocationSummaryData> History::status(sql::Db& db,
                                                     const std::string& run_id,
                                                     const CardPath& card,
                                                     uint64_t n) {
  auto st = invocation_rows(
      db,
      "WHERE i.run=" RUN_KEY(1) " AND i.card=" CARD_KEY(1, 2)
      " AND i.invocation=?3 AND i.record=0");
  st.bind(1, run_id).bind(2, path_key(card)).bind(3, n);
  if (!st.step()) return std::nullopt;
  RunCards cards(db);
  return inv_row(db, cards, st, run_id);
}

std::optional<uint64_t> History::latest_invocation(sql::Db& db,
                                                   const std::string& run_id,
                                                   const CardPath& card,
                                                   bool include_status) {
  std::string q =
      "SELECT MAX(invocation) FROM invocations WHERE run=" RUN_KEY(1)
      " AND card=" CARD_KEY(1, 2);
  if (!include_status) q += " AND record<>0";
  auto st = db.prepare(q);
  st.bind(1, run_id).bind(2, path_key(card));
  if (!st.step() || st.is_null(0)) return std::nullopt;
  return st.u64(0);
}

std::optional<uint64_t> History::latest_completed(sql::Db& db,
                                                  const std::string& run_id,
                                                  const CardPath& card) {
  return latest_invocation(db, run_id, card, false);
}

bool History::run_has_card(sql::Db& db, const std::string& run_id,
                           const CardPath& card) {
  auto st = db.prepare(
      "SELECT 1 FROM run_cards c WHERE c.run=" RUN_KEY(1) " AND c.path=?2 "
      "AND " RECORDED_CARD " UNION ALL SELECT 1 FROM runs WHERE run_id=?1 AND target=?2 LIMIT 1");
  st.bind(1, run_id).bind(2, path_key(card));
  return st.step();
}

std::vector<std::string> History::inner_cards(sql::Db& db,
                                              const std::string& run_id,
                                              const CardPath& card) {
  const auto prefix = path_key(card) + "/";
  auto st = db.prepare(
      "SELECT c.path FROM run_cards c WHERE c.run=" RUN_KEY(1)
      " AND substr(c.path,1,length(?2))=?2 AND " RECORDED_CARD
      " ORDER BY c.path");
  st.bind(1, run_id).bind(2, prefix);
  std::vector<std::string> cards;
  while (st.step()) cards.push_back(st.text(0));
  return cards;
}

History::Aggregate History::aggregate(sql::Db& db, const std::string& run_id,
                                      const CardPath& card) {
  auto st = db.prepare(
      "SELECT COUNT(*), SUM(state=?3), SUM(state=?4), "
      "SUM(state=?5) "
      "FROM invocations WHERE run=" RUN_KEY(1) " AND card=" CARD_KEY(1, 2)
      " AND record<>0");
  st.bind(1, run_id)
      .bind(2, path_key(card))
      .bind(3, static_cast<int>(CardState::succeeded))
      .bind(4, static_cast<int>(CardState::failed))
      .bind(5, static_cast<int>(CardState::cancelled));
  Aggregate a;
  if (st.step()) {
    a.calls = st.u64(0);
    a.succeeded = st.is_null(1) ? 0 : st.u64(1);
    a.failed = st.is_null(2) ? 0 : st.u64(2);
    a.cancelled = st.is_null(3) ? 0 : st.u64(3);
  }
  return a;
}

std::optional<FailureData> History::latest_failure(sql::Db& db,
                                                   const std::string& run_id,
                                                   const CardPath& card) {
  auto st = db.prepare(
      "SELECT failure FROM invocations WHERE run=" RUN_KEY(1)
      " AND card=" CARD_KEY(1, 2) " AND state=?3 AND record<>0 "
      "ORDER BY invocation DESC LIMIT 1");
  st.bind(1, run_id)
      .bind(2, path_key(card))
      .bind(3, static_cast<int>(CardState::failed));
  if (!st.step()) return std::nullopt;
  return col_failure(db, st, 0, run_id);
}

namespace {

using ArtifactValuePaths = std::set<std::pair<ArtifactKey, std::string>>;

auto value_artifact_paths(const reflection::Schema& schema,
                          const reflection::Object& root, const uint8_t* data,
                          std::map<size_t, ArtifactKey>* offsets = nullptr)
    -> ArtifactValuePaths {
  if (!schema.objects()->LookupByKey("tsugumi.ArtifactId")) return {};
  ArtifactValuePaths paths;
  std::set<std::pair<const uint8_t*, const reflection::Object*>> visited;
  const auto visit = [&](const auto& self, const reflection::Object& object,
                         const uint8_t* address,
                         const std::string& path) -> void {
    if (!address || !visited.emplace(address, &object).second) return;
    const auto* table = reinterpret_cast<const flatbuffers::Table*>(address);
    if (object.is_struct() && object.bytesize() == 16 &&
        object.name()->string_view() == "tsugumi.ArtifactId") {
      if (offsets)
        offsets->emplace(
            address - data,
            ArtifactKey(reinterpret_cast<const char*>(address), 16));
      paths.emplace(ArtifactKey(reinterpret_cast<const char*>(address), 16),
                    path);
      return;
    }
    for (const auto* field : *object.fields()) {
      if (field->deprecated()) continue;
      const auto field_path =
          field->name()->string_view() == "id" &&
                  object.name()->string_view() == "tsugumi.Artifact"
              ? path
              : path + "." + field->name()->str();
      const auto& type = *field->type();
      if (type.base_type() == reflection::Obj) {
        const auto& child = *schema.objects()->Get(type.index());
        if (object.is_struct()) {
          self(self, child, address + field->offset(), field_path);
        } else if (child.is_struct()) {
          self(self, child, table->GetAddressOf(field->offset()), field_path);
        } else {
          self(self, child, table->GetPointer<const uint8_t*>(field->offset()),
               field_path);
        }
      } else if (type.base_type() == reflection::Array &&
                 type.element() == reflection::Obj) {
        const auto& child = *schema.objects()->Get(type.index());
        for (size_t i = 0; i < type.fixed_length(); ++i)
          self(self, child, address + field->offset() + i * child.bytesize(),
               field_path + "[" + std::to_string(i) + "]");
      } else if (type.base_type() == reflection::Vector &&
                 type.element() == reflection::Obj) {
        const auto* vector = flatbuffers::GetFieldAnyV(*table, *field);
        if (!vector) continue;
        const auto& child = *schema.objects()->Get(type.index());
        for (size_t i = 0; i < vector->size(); ++i)
          self(self, child,
               child.is_struct()
                   ? flatbuffers::GetAnyVectorElemAddressOf<const uint8_t>(
                         vector, i, child.bytesize())
                   : flatbuffers::GetAnyVectorElemPointer<const uint8_t>(vector,
                                                                         i),
               field_path + "[" + std::to_string(i) + "]");
      } else if (type.base_type() == reflection::Union) {
        const auto* tag = object.fields()->LookupByKey(
            (field->name()->str() + "_type").c_str());
        if (!tag) continue;
        const auto* member =
            schema.enums()
                ->Get(type.index())
                ->values()
                ->LookupByKey(flatbuffers::GetFieldI<uint8_t>(*table, *tag));
        if (!member || !member->union_type() ||
            member->union_type()->base_type() != reflection::Obj)
          continue;
        self(self, *schema.objects()->Get(member->union_type()->index()),
             table->GetPointer<const uint8_t*>(field->offset()), field_path);
      }
    }
  };
  visit(visit, root,
        reinterpret_cast<const uint8_t*>(
            flatbuffers::GetRoot<flatbuffers::Table>(data)),
        "");
  return paths;
}

auto recorded_artifact_paths(const std::string& bfbs, const std::string& bytes)
    -> ArtifactValuePaths {
  const auto* schema_data = reinterpret_cast<const uint8_t*>(bfbs.data());
  flatbuffers::Verifier verifier(schema_data, bfbs.size());
  if (!reflection::VerifySchemaBuffer(verifier)) return {};
  const auto& schema = *reflection::GetSchema(schema_data);
  const auto* root = schema.root_table();
  const auto* data = reinterpret_cast<const uint8_t*>(bytes.data());
  if (!root || !flatbuffers::Verify(schema, *root, data, bytes.size()))
    return {};
  return value_artifact_paths(schema, *root, data);
}

}  // namespace

// Hash UUID slots by sealed tree content, keeping all other bytes literal.
auto History::value_fingerprint(sql::Db& db, const Value& value)
    -> std::string {
  const std::string_view bytes = value.bytes;
  crypto::Sha256 hash;
  hash.update(value.schema);
  std::map<size_t, ArtifactKey> offsets;
  if (value.type &&
      value.type->schema()->objects()->LookupByKey("tsugumi.ArtifactId")) {
    const auto* data = reinterpret_cast<const uint8_t*>(bytes.data());
    if (!flatbuffers::Verify(*value.type->schema(), *value.type->root(), data,
                             bytes.size()))
      return {};
    value_artifact_paths(*value.type->schema(), *value.type->root(), data,
                         &offsets);
  }
  size_t start = 0;
  for (const auto& [offset, id] : offsets) {
    const auto a = artifact(db, id);
    if (!a) return {};
    hash.update(std::to_string(offset) + ":");
    hash.update(bytes.substr(start, offset - start));
    hash.update(a->tree_hash);
    start = offset + id.size();
  }
  hash.update(bytes.substr(start));
  return hash.finish_hex();
}

auto History::index_recording(sql::Db& db, const RunBatchData& batch,
                              const std::string& signature) -> void {
  const auto run = keys::run(db, batch.run_id);
  db.prepare("INSERT INTO recorded_batches VALUES(?,?,?,?,?,?,?)")
      .bind(1, run)
      .bind(2, keys::card(db, run, path_key(batch.card)))
      .bind(3, batch.activation)
      .bind_blob(4, digest_bytes(signature))
      .bind(5, batch.first_invocation)
      .bind(6, static_cast<uint64_t>(batch.invocation_count))
      .bind(7, batch.execution_list)
      .run();
}

// Preview the first activation without reading payloads. Just like recording(),
// a newer run that reached the activation supersedes an older recording.
auto History::has_first_recording(sql::Db& db, const CardPath& card) -> bool {
  auto row = db.prepare(
      "SELECT b.count FROM run_cards c LEFT JOIN recorded_batches b "
      "ON b.run=c.run AND b.card=c.card AND b.activation=1 "
      "WHERE c.path=?1 AND (EXISTS(SELECT 1 FROM invocations i "
      "WHERE i.run=c.run AND i.card=c.card AND i.activation=1) OR EXISTS(SELECT 1 FROM "
      "run_batches a WHERE a.run=c.run AND a.card=c.card AND a.activation=1)) "
      "ORDER BY c.run DESC LIMIT 1");
  return row.bind(1, path_key(card)).step() && !row.is_null(0) && row.u64(0) > 0;
}

auto History::recording(sql::Db& db, const RunBatchData& batch,
                        const std::string& signature)
    -> std::optional<Recording> {
  // Only the latest run that reached this activation is a candidate. A
  // newer failed step or one whose values were deleted masks an older hit.
  auto row = db.prepare(
      "SELECT r.run_id,b.first_invocation,b.count,b.execution_list,b.signature "
      "FROM run_cards c JOIN runs r ON r.seq=c.run LEFT JOIN recorded_batches b "
      "ON b.run=c.run AND b.card=c.card AND b.activation=?3 "
      "WHERE c.path=?1 AND c.run<" RUN_KEY(2) " AND (EXISTS(SELECT 1 FROM invocations i "
      "WHERE i.run=c.run AND i.card=c.card AND i.activation=?3) OR EXISTS(SELECT 1 FROM "
      "run_batches a WHERE a.run=c.run AND a.card=c.card AND a.activation=?3)) "
      "ORDER BY c.run DESC LIMIT 1");
  row.bind(1, path_key(batch.card))
      .bind(2, batch.run_id)
      .bind(3, batch.activation);
  if (!row.step() || row.is_null(4) || row.blob(4) != digest_bytes(signature))
    return {};
  Recording result{row.text(0), row.i64(3) != 0, {}};
  const auto count = row.u64(2);
  if (!count || count > kMaxExecutionBatchSize) return {};
  for (uint64_t i = 0; i < count; ++i) {
    const auto n = row.u64(1) + i;
    auto member = invocation(db, result.run, batch.card, n);
    if (!member || !member->record_io ||
        member->summary.state != CardState::succeeded)
      return {};
    for (int side : {0, 1}) {
      for (const auto& stored :
           stored_values(db, result.run, batch.card, n, side)) {
        auto bytes = history_files::read_registered(db, stored.path);
        if (crypto::sha256_hex(bytes) != stored.hash) return {};
        if (side == 0) {
          member->inputs.emplace_back().name = stored.port;
          continue;
        }
        auto type = std::make_shared<types::Type>();
        type->bfbs =
            history_files::read_registered(db, schema_path(stored.schema));
        if (crypto::sha256_hex(type->bfbs) != stored.schema) return {};
        type->hash = stored.schema;
        type->root_type = stored.root_type;
        if (!type->root()) return {};
        member->outputs.push_back(
            {stored.port, type, std::move(bytes), schema_id(*type)});
      }
    }
    if (member->outputs.size() != member->summary.outputs_sent.size())
      return {};
    result.members.push_back(std::move(*member));
  }
  return result;
}

auto History::output_artifact_ids(const types::Type& type,
                                  std::string_view bytes)
    -> std::set<ArtifactKey> {
  const auto& schema = *type.schema();
  if (bytes.size() < sizeof(flatbuffers::uoffset_t) &&
      schema.objects()->LookupByKey("tsugumi.ArtifactId"))
    throw Failed(FailureKind::output_invalid,
                 "cannot read artifact UUIDs from a truncated output");
  std::set<ArtifactKey> ids;
  for (const auto& [id, _] :
       value_artifact_paths(schema, *type.root(),
                            reinterpret_cast<const uint8_t*>(bytes.data())))
    ids.insert(id);
  return ids;
}

auto History::output_artifacts(std::span<const Value> values)
    -> std::vector<OutputArtifactData> {
  std::vector<OutputArtifactData> outputs;
  for (const auto& value : values) {
    if (!value.type) continue;
    const auto& schema = *value.type->schema();
    if (!schema.objects()->LookupByKey("tsugumi.ArtifactId")) continue;
    const std::string_view bytes = value.bytes;
    const auto* data = reinterpret_cast<const uint8_t*>(bytes.data());
    if (!flatbuffers::Verify(schema, *value.type->root(), data, bytes.size()))
      continue;
    for (const auto& [id, path] :
         value_artifact_paths(schema, *value.type->root(), data))
      outputs.push_back({id, value.name, path});
  }
  return outputs;
}

auto History::artifact_outputs(sql::Db& db, const ArtifactData& a)
    -> std::vector<std::pair<std::string, std::string>> {
  std::vector<std::pair<std::string, std::string>> outputs;
  const auto inv = invocation(db, a.run_id, a.card, a.invocation);
  if (!inv) return outputs;
  for (const auto& artifact : inv->summary.artifact_outputs)
    if (artifact.id == a.id)
      outputs.emplace_back(artifact.port, artifact.value_path);
  if (!inv->summary.artifact_outputs.empty() || !inv->record_io) return outputs;

  for (const auto& value :
       stored_values(db, a.run_id, a.card, a.invocation, 1)) {
    if (value.schema.empty()) continue;
    for (const auto& [id, path] : recorded_artifact_paths(
             history_files::read_registered(db, schema_path(value.schema)),
             history_files::read_registered(db, value.path)))
      if (id == a.id) outputs.emplace_back(value.port, path);
  }
  return outputs;
}

auto History::value_metas(sql::Db& db, const std::string& run_id,
                          const CardPath& card, uint64_t n, bool input,
                          size_t& inline_budget) -> std::vector<StoredValueMeta> {
  std::vector<StoredValueMeta> out;
  for (const auto& value : stored_values(db, run_id, card, n, input ? 0 : 1)) {
    const auto size = history_files::size(db, value.path);
    if (!size) continue;
    StoredValueMeta m;
    m.name = value.port;
    if (!value.schema.empty())
      m.bfbs = history_files::read_registered(db, schema_path(value.schema));
    m.root_type = value.root_type;
    m.size_bytes = *size;
    const bool inspect = m.bfbs.contains("tsugumi.ArtifactId");
    const bool fits = m.size_bytes <= inline_budget;
    std::optional<std::string> bytes;
    if (inspect || fits)
      bytes = history_files::read(db, value.path, m.size_bytes);
    if (inspect && bytes) {
      std::set<ArtifactKey> ids;
      for (const auto& [id, _] : recorded_artifact_paths(m.bfbs, *bytes))
        ids.insert(id);
      for (const auto& id : ids) {
        auto record = artifact(db, id);
        auto label = record ? std::to_string(record->sequence) + "." +
                                  std::to_string(record->counter)
                            : "";
        const auto state = record ? Tsugumi::Data::ArtifactState::available
                                  : Tsugumi::Data::ArtifactState::unavailable;
        m.artifacts.push_back({id, std::move(record), std::move(label), state});
      }
    }
    if (fits && bytes && bytes->size() <= inline_budget) {
      inline_budget -= bytes->size();
      m.inline_bytes = std::move(bytes);
    }
    m.hash = value.hash;
    out.push_back(std::move(m));
  }
  return out;
}

std::optional<History::ValuePage> History::value_page(
    sql::Db& db, const std::string& run_id, const CardPath& card, uint64_t n,
    bool input, const std::string& port, uint64_t offset, uint64_t limit) {
  const auto values = stored_values(db, run_id, card, n, input ? 0 : 1, port);
  if (values.empty()) return std::nullopt;
  const auto size = history_files::size(db, values.front().path);
  if (!size) return std::nullopt;
  ValuePage p;
  p.bytes = history_files::read(db, values.front().path, *size, offset, limit);
  p.size = *size;
  p.hash = values.front().hash;
  return p;
}

namespace {
std::string live_key(const InvocationSummaryData& s) {
  return s.run_id + "|" + path_key(s.card) + "|" + std::to_string(s.invocation);
}
}  // namespace

void History::set_live(const InvocationSummaryData& s) {
  std::lock_guard<std::mutex> l(live_mu_);
  live_[live_key(s)] = s;
}

void History::clear_live(const InvocationSummaryData& s) {
  std::lock_guard<std::mutex> l(live_mu_);
  live_.erase(live_key(s));
  last_output_.erase(live_key(s));
}

void History::note_output(const std::string& run_id, const CardPath& card,
                          uint64_t invocation) {
  const auto at = now_ms();
  std::lock_guard<std::mutex> l(live_mu_);
  last_output_[run_id + "|" + path_key(card) + "|" + std::to_string(invocation)] =
      at;
}

auto History::with_output(InvocationSummaryData s) -> InvocationSummaryData {
  std::lock_guard<std::mutex> l(live_mu_);
  if (const auto it = last_output_.find(live_key(s)); it != last_output_.end())
    s.last_output_at = it->second;
  return s;
}

std::vector<InvocationSummaryData> History::live(const std::string& run_id) {
  std::lock_guard<std::mutex> l(live_mu_);
  std::vector<InvocationSummaryData> out;
  for (const auto& [k, s] : live_)
    if (s.run_id == run_id) {
      out.push_back(s);
      if (const auto it = last_output_.find(k); it != last_output_.end())
        out.back().last_output_at = it->second;
    }
  return out;
}

void History::overlay(InvocationSummaryData& s) {
  if (s.state != CardState::running && s.state != CardState::preparing) return;
  std::lock_guard<std::mutex> l(live_mu_);
  if (auto it = live_.find(live_key(s)); it != live_.end()) {
    const auto truncated_at = s.log_truncated_at_bytes;
    s = it->second;
    s.log_truncated_at_bytes = truncated_at;
    if (const auto at = last_output_.find(it->first); at != last_output_.end())
      s.last_output_at = at->second;
  }
}

void History::update_detail(sql::Db& db, const InvocationSummaryData& s) {
  const auto run = keys::run(db, s.run_id);
  const auto card = keys::card(db, run, path_key(s.card));
  RunCards cards(db);
  std::vector<S::InputSource> sources;
  auto old = db.prepare(
      "SELECT detail FROM invocations WHERE run=? AND card=? AND invocation=?");
  if (old.bind(1, run).bind(2, card).bind(3, s.invocation).step() &&
      !old.is_null(0))
    sources = decode_detail(old.blob(0)).input_sources;
  db.prepare(
        "UPDATE invocations SET detail=? WHERE run=? AND card=? AND "
        "invocation=?")
      .bind_blob(1, detail_bytes(cards, run, card, s, std::move(sources)))
      .bind(2, run)
      .bind(3, card)
      .bind(4, s.invocation)
      .run();
  cards.save();
}

namespace {
constexpr char kArtifactSelect[] =
    "SELECT a.id, r.run_id, c.path, a.invocation, a.sequence, a.counter, "
    "a.keep, a.tree_hash FROM artifacts a JOIN runs r ON "
    "r.seq=a.run JOIN run_cards c ON c.run=a.run AND c.card=a.card ";

ArtifactData artifact_row(const sql::Stmt& st) {
  ArtifactData a;
  a.id = st.blob(0);
  a.run_id = st.text(1);
  a.card = path_from_key(st.text(2));
  a.invocation = st.u64(3);
  a.sequence = st.u64(4);
  a.counter = st.u64(5);
  a.keep = st.i64(6) != 0;
  a.location =
      History::artifact_location(a.run_id, a.card, a.invocation, a.counter);
  a.tree_hash = std::string(kTreeHashPrefix) + digest_hex(st.blob(7));
  return a;
}
}  // namespace

std::optional<ArtifactData> History::artifact(sql::Db& db,
                                              const std::string& artifact_id) {
  auto st = db.prepare(std::string(kArtifactSelect) + "WHERE a.id=?");
  st.bind_blob(1, artifact_id);
  if (!st.step()) return std::nullopt;
  return artifact_row(st);
}

auto History::transient_artifacts(sql::Db& db, const std::string& run_id)
    -> std::vector<ArtifactData> {
  auto st =
      db.prepare(std::string(kArtifactSelect) + "WHERE r.run_id=? AND a.keep=0");
  st.bind(1, run_id);
  std::vector<ArtifactData> rows;
  while (st.step()) rows.push_back(artifact_row(st));
  return rows;
}

std::vector<ArtifactData> History::artifacts(
    sql::Db& db, const std::string& run_id, const std::optional<CardPath>& card,
    std::optional<uint64_t> invocation, const std::string& after,
    uint64_t limit) {
  auto st =
      db.prepare(std::string(kArtifactSelect) +
                 "WHERE r.run_id=?1 "
                 "AND (?2 IS NULL OR c.path=?2) AND (?3 IS NULL "
                 "OR a.invocation=?3) AND "
                 "(c.path || '\x1f' || printf('%020d', a.invocation) || '\x1f' || "
                 "printf('%020d', a.counter)) > ?4 "
                 "ORDER BY c.path, a.invocation, a.counter LIMIT ?5");
  st.bind(1, run_id);
  if (card)
    st.bind(2, path_key(*card));
  else
    st.bind_null(2);
  if (invocation)
    st.bind(3, *invocation);
  else
    st.bind_null(3);
  st.bind(4, after).bind(5, limit);
  std::vector<ArtifactData> out;
  while (st.step()) out.push_back(artifact_row(st));
  return out;
}

std::vector<RunSummaryData> History::runs_page(sql::Db& db,
                                               std::optional<CardPath> card,
                                               bool artifacts_only,
                                               int64_t below_seq,
                                               int64_t max_seq, uint64_t limit,
                                               std::vector<int64_t>* seqs) {
  std::string q = std::string("SELECT ") + kRunSummaryColumns +
                  ", seq FROM runs WHERE seq<=?1 AND seq<?2 AND (?3=0 OR "
                  "EXISTS(SELECT 1 FROM artifacts a WHERE a.run=runs.seq "
                  "AND (?4 IS NULL OR a.card=(SELECT card FROM run_cards WHERE run=runs.seq AND path=?4)))) AND "
                  "(?4 IS NULL OR target=?4 OR EXISTS(SELECT 1 FROM run_cards "
                  "c WHERE c.run=runs.seq AND c.path=?4 AND " RECORDED_CARD ")) "
                  "ORDER BY seq DESC LIMIT ?5";
  auto st = db.prepare(q);
  st.bind(1, max_seq).bind(2, below_seq).bind(3, artifacts_only);
  if (card)
    st.bind(4, path_key(*card));
  else
    st.bind_null(4);
  st.bind(5, limit);
  std::vector<RunSummaryData> out;
  while (st.step()) {
    out.push_back(run_row(st));
    if (seqs) seqs->push_back(st.i64(kRunSummaryColumnCount));
  }
  return out;
}

int64_t History::max_run_seq(sql::Db& db) {
  auto st = db.prepare("SELECT COALESCE(MAX(seq), 0) FROM runs");
  st.step();
  return st.i64(0);
}

std::vector<std::string> History::unfinished_runs(sql::Db& db) {
  auto st = db.prepare("SELECT run_id FROM runs WHERE state IN (?,?,?,?)");
  st.bind(1, static_cast<int>(RunState::queued))
      .bind(2, static_cast<int>(RunState::preparing))
      .bind(3, static_cast<int>(RunState::running))
      .bind(4, static_cast<int>(RunState::cancelling));
  std::vector<std::string> out;
  while (st.step()) out.push_back(st.text(0));
  return out;
}

LogRead History::read_log(sql::Db& db, const std::string& run_id,
                          const std::optional<CardPath>& card,
                          std::optional<uint64_t> invocation, LogStream stream,
                          uint64_t offset, bool tail, uint64_t limit,
                          std::optional<uint64_t> before, bool terminal,
                          std::optional<uint64_t> since) {
  int s = static_cast<int>(stream);
  const char* col = !card ? "run_off" : (invocation ? "inv_off" : "card_off");
  const char* lf_col = !card ? "run_lf" : (invocation ? "inv_lf" : "card_lf");
  std::string where = "run_id=?1 AND stream=?2";
  if (card) where += " AND card=?3";
  if (card && invocation) where += " AND invocation=?4";
  auto bind = [&](sql::Stmt& st) {
    st.bind(1, run_id).bind(2, s);
    if (card) st.bind(3, path_key(*card));
    if (card && invocation) st.bind(4, *invocation);
  };
  LogRead out;
  if (card && invocation) {
    const bool build = stream == LogStream::build || stream == LogStream::journal;
    out.log_truncated_at_bytes =
        log_truncated_at(db, run_id, *card, *invocation, build);
    if (!out.log_truncated_at_bytes && stream == LogStream::journal)
      out.log_truncated_at_bytes = log_truncated_at(db, run_id, *card, *invocation);
  }
  if (auto* file = sqlite3_db_filename(db.get(), "main"); file && *file) try {
      return history_log::page(db, run_id, card, invocation, stream, offset,
                               tail, limit, before, terminal, since,
                               std::move(out));
    } catch (const Failed&) {
      throw;
    } catch (const std::exception& error) {
      throw Failed(FailureKind::persistence_failed, error.what());
    }
  {
    auto st = db.prepare(std::string("SELECT ") + col +
                         " + length(data) FROM logs WHERE " + where +
                         " ORDER BY " + col + " DESC LIMIT 1");
    bind(st);
    out.exists = st.step();
    if (out.exists) out.size = st.u64(0);
  }
  if (terminal && stream == LogStream::journal) {
    auto rows = db.prepare(std::string("SELECT ") + col +
                           ",data,continues_entry FROM logs WHERE " + where +
                           " ORDER BY " + col);
    return read_journal_terminal(rows, bind, std::move(out), offset, tail,
                                 limit, before, since);
  }
  if (terminal) {
    const auto card_key = card ? path_key(*card) : "";
    const TerminalScope scope{run_id, card_key, invocation.value_or(0), s};
    return read_terminal(db, scope, std::move(out), offset, tail, limit,
                         before, since);
  }
  const uint64_t edge = tail ? out.size : before.value_or(offset);
  if (edge > out.size)
    throw Failed(FailureKind::invalid_range,
                 "offset is past the end of the log");
  if (tail || before) offset = edge > limit ? edge - limit : 0;
  const uint64_t stop_at =
      (tail || before) ? edge : std::min(out.size, offset + limit);
  // Include the preceding byte to identify line starts, and the next byte
  // to check the exclusive end's UTF-8 boundary.
  const uint64_t scan_from = offset == 0 ? 0 : offset - 1;
  const uint64_t scan_end = std::min(out.size, stop_at + 1);
  std::string buf;
  uint64_t buf_start = offset;
  {
    auto st = db.prepare(std::string("SELECT ") + col + ", data, " + lf_col +
                         " FROM logs WHERE " + where + " AND " + col +
                         " >= (SELECT " + col + " FROM logs WHERE " + where +
                         " AND " + col + " <= ?5 ORDER BY " + col +
                         " DESC LIMIT 1) AND " + col + " < ?6 ORDER BY " + col);
    bind(st);
    st.bind(5, scan_from).bind(6, scan_end);
    bool first = true;
    while (st.step()) {
      uint64_t o = st.u64(0);
      std::string d = st.blob(1);
      if (first) {
        buf_start = o;
        out.line_number += st.u64(2);
        first = false;
      }
      if (o != buf_start + buf.size())
        throw Failed(FailureKind::persistence_failed,
                     "discontinuous log chunks");
      buf += d;
    }
  }
  if (scan_from < scan_end &&
      (buf_start > scan_from || buf_start + buf.size() < scan_end))
    throw Failed(FailureKind::persistence_failed, "discontinuous log chunks");
  auto at = [&](uint64_t pos) -> int {
    if (pos < buf_start || pos - buf_start >= buf.size()) return -1;
    return static_cast<unsigned char>(buf[pos - buf_start]);
  };
  auto inside_character = [&](uint64_t pos) {
    const auto byte = at(pos);
    return byte >= 0 && text::is_utf8_continuation(byte);
  };
  uint64_t stop = stop_at;
  if (tail || before) {
    while (offset < stop && inside_character(offset)) ++offset;
    if (before && inside_character(stop))
      throw Failed(FailureKind::invalid_range,
                   "before is not on a UTF-8 character boundary");
  } else {
    if (inside_character(offset))
      throw Failed(FailureKind::invalid_range,
                   "offset is not on a UTF-8 character boundary");
    while (stop > offset && inside_character(stop)) --stop;
  }
  const auto prefix = offset - buf_start;
  out.line_number += std::count(buf.begin(), buf.begin() + prefix, '\n');
  out.starts_line = offset == 0 || at(offset - 1) == '\n';
  out.text = buf.substr(prefix, stop - offset);
  out.offset = offset;
  out.next_offset = stop;
  out.truncated = ((tail || before) && offset > 0) || stop < out.size;
  return out;
}

std::string History::make_cursor(int64_t hi, const std::string& after) const {
  S::CursorT c;
  c.hi = hi;
  c.after = after;
  return crypto::base64(flat::encode<S::Cursor>(c));
}

std::pair<int64_t, std::string> History::open_cursor(
    const std::string& cursor) const {
  std::string raw;
  const auto c = crypto::base64_decode(cursor, raw)
                     ? flat::decode<S::Cursor>(raw)
                     : std::nullopt;
  if (!c) throw Failed(FailureKind::invalid_cursor, "malformed cursor");
  return {c->hi, c->after};
}

auto History::delete_category(sql::Db& db, const std::string& run_id,
                              R::RunRecordCategory category) -> void {
  {
    const auto run = keys::run(db, run_id);
    switch (category) {
      case R::RunRecordCategory::Logs:
        history_files::retire_run(db, run, history_files::Category::logs);
        break;
      case R::RunRecordCategory::Values:
        history_files::retire_run(db, run, history_files::Category::values);
        break;
      case R::RunRecordCategory::Views:
        history_files::retire_run(db, run, history_files::Category::views);
        break;
      default:
        break;
    }
  }
  switch (category) {
    case R::RunRecordCategory::Logs:
      for (const auto* scope :
           {"log_frames WHERE run=" RUN_KEY(1), "log_tails WHERE run=" RUN_KEY(1),
            "log_ends WHERE run=" RUN_KEY(1)})
        db.prepare(std::string("DELETE FROM ") + scope + " AND stream=?2")
            .bind(1, run_id)
            .bind(2, static_cast<int>(LogStream::output))
            .run();
      db.prepare("DELETE FROM log_truncations WHERE run=" RUN_KEY(1)
                 " AND invocation>0")
          .bind(1, run_id)
          .run();
      break;
    case R::RunRecordCategory::Values:
      db.prepare("DELETE FROM recorded_batches WHERE run=" RUN_KEY(1))
          .bind(1, run_id)
          .run();
      db.prepare("DELETE FROM ivalues WHERE run=" RUN_KEY(1))
          .bind(1, run_id)
          .run();
      break;
    case R::RunRecordCategory::Artifacts:
      db.prepare("DELETE FROM artifacts WHERE run=" RUN_KEY(1))
          .bind(1, run_id)
          .run();
      break;
    case R::RunRecordCategory::Views:
      db.prepare("DELETE FROM view_pictures WHERE run=" RUN_KEY(1))
          .bind(1, run_id)
          .run();
      break;
    default:
      throw sql::Error("invalid run record category");
  }
}

auto History::put_checkpoint(sql::Db& db, const Checkpoint& checkpoint)
    -> void {
  const auto run = keys::run(db, checkpoint.run_id);
  auto insert =
      db.prepare("INSERT OR REPLACE INTO checkpoints VALUES(?,?,?,?,?,?)");
  insert.bind(1, run)
      .bind(2, keys::card(db, run, path_key(checkpoint.card)))
      .bind(3, static_cast<int64_t>(checkpoint.invocation))
      .bind(4, checkpoint.reached_at)
      .bind(5, checkpoint.title)
      .bind(6, checkpoint.body)
      .run();
}

namespace {
auto checkpoint_row(sql::Stmt& row, const std::string& run_id)
    -> History::Checkpoint {
  return {run_id,
          path_from_key(row.text(0)),
          static_cast<uint64_t>(row.i64(1)),
          row.i64(2),
          row.text(3),
          row.text(4),
          {}};
}
}  // namespace

auto History::checkpoints(sql::Db& db, const std::string& run_id)
    -> std::vector<Checkpoint> {
  auto rows = db.prepare(
      "SELECT c.path, k.invocation, k.reached_at, k.title, k.body "
      "FROM checkpoints k JOIN run_cards c ON c.run=k.run AND c.card=k.card "
      "WHERE k.run=" RUN_KEY(1)
      " ORDER BY k.reached_at, c.path, k.invocation");
  rows.bind(1, run_id);
  std::vector<Checkpoint> out;
  while (rows.step()) out.push_back(checkpoint_row(rows, run_id));
  return out;
}

auto History::checkpoint(sql::Db& db, const std::string& run_id,
                         const CardPath& card, uint64_t invocation)
    -> std::optional<Checkpoint> {
  auto row = db.prepare(
      "SELECT ?2, invocation, reached_at, title, body FROM "
      "checkpoints WHERE run=" RUN_KEY(1) " AND card=" CARD_KEY(1, 2)
      " AND invocation=?3");
  row.bind(1, run_id).bind(2, path_key(card)).bind(
      3, static_cast<int64_t>(invocation));
  if (!row.step()) return std::nullopt;
  return checkpoint_row(row, run_id);
}

namespace {
auto picture_path(const std::string& run_id, const std::string& session)
    -> std::string {
  return "runs/" + run_id + "/pictures/" + session + ".png";
}
}  // namespace

auto History::put_view_picture(sql::Db& db, const ViewPicture& picture)
    -> bool {
  // The entry's index and label tell apart the views of a Card's run list
  // entries: each keeps its own first picture.
  auto run = db.prepare("SELECT seq FROM runs WHERE run_id=?");
  if (!run.bind(1, picture.run_id).step()) return false;
  const auto seq = run.i64(0);
  db.prepare(
        "INSERT OR IGNORE INTO view_pictures VALUES(?,?,?,?,?,?,?,?,?)")
      .bind(1, seq)
      .bind(2, keys::card(db, seq, picture.card))
      .bind(3, static_cast<int64_t>(picture.implementation_index))
      .bind(4, picture.implementation_label)
      .bind(5, picture.name)
      .bind_blob(6, history_files::uuid_bytes(picture.session))
      .bind(7, static_cast<int64_t>(picture.mode))
      .bind(8, static_cast<int64_t>(picture.width))
      .bind(9, static_cast<int64_t>(picture.height))
      .run();
  if (!db.changes()) return false;
  history_files::create(db, picture_path(picture.run_id, picture.session),
                        picture.png);
  return true;
}

auto History::view_pictures(sql::Db& db, const std::string& run_id)
    -> std::vector<ViewPicture> {
  auto rows = db.prepare(
      "SELECT v.session, c.path, v.name, v.mode, v.width, v.height FROM "
      "view_pictures v JOIN run_cards c ON c.run=v.run AND c.card=v.card "
      "WHERE v.run=" RUN_KEY(1) " ORDER BY c.path, v.implementation_index, "
      "v.implementation_label, v.name");
  rows.bind(1, run_id);
  std::vector<ViewPicture> out;
  while (rows.step()) {
    auto& picture = out.emplace_back();
    picture.session = history_files::uuid_text(rows.blob(0));
    picture.card = rows.text(1);
    picture.name = rows.text(2);
    picture.mode = static_cast<uint32_t>(rows.i64(3));
    picture.width = static_cast<uint32_t>(rows.i64(4));
    picture.height = static_cast<uint32_t>(rows.i64(5));
  }
  return out;
}

auto History::view_picture(sql::Db& db, const std::string& run_id,
                           const std::string& session)
    -> std::optional<std::string> {
  auto row = db.prepare("SELECT 1 FROM view_pictures WHERE run=" RUN_KEY(1)
                        " AND session=?2");
  row.bind(1, run_id).bind_blob(2, history_files::uuid_bytes(session));
  if (!row.step()) return std::nullopt;
  return history_files::read_registered(db, picture_path(run_id, session));
}

// Delete the finished runs selected by the cutoff, in the primary database.
auto History::delete_runs(sql::Db& db, std::optional<int64_t> ended_before,
                          uint64_t* file_bytes) -> std::vector<std::string> {
  std::vector<std::string> selected_ids;
  db.exec(
      "CREATE TEMP TABLE IF NOT EXISTS deleting_runs(run_id TEXT PRIMARY "
      "KEY, seq INTEGER NOT NULL UNIQUE); DELETE FROM temp.deleting_runs");
  const auto states =
      std::to_string(static_cast<int>(RunState::succeeded)) + "," +
      std::to_string(static_cast<int>(RunState::failed)) + "," +
      std::to_string(static_cast<int>(RunState::cancelled));
  auto select = db.prepare(
      "INSERT INTO temp.deleting_runs SELECT runs.run_id, runs.seq FROM runs "
      "WHERE state IN (" +
      states + ")" + (ended_before ? " AND ended_at < ?1" : "") +
      " AND runs.seq NOT IN (SELECT run FROM remote_jobs)");
  if (ended_before) select.bind(1, *ended_before);
  select.run();
  auto selected = db.prepare("SELECT run_id FROM temp.deleting_runs");
  while (selected.step()) selected_ids.push_back(selected.text(0));
  {
    std::vector<int64_t> runs;
    auto seqs = db.prepare("SELECT seq FROM temp.deleting_runs");
    while (seqs.step()) runs.push_back(seqs.i64(0));
    uint64_t total = 0;
    for (const auto run : runs) {
      total += history_files::run_size(db, run);
      history_files::retire_run(db, run, std::nullopt);
    }
    if (file_bytes) *file_bytes = total;
  }
  for (const auto* table :
       {"recorded_batches", "run_cards", "run_batches", "invocations",
        "ivalues", "log_ends", "checkpoints", "run_commits", "artifacts",
        "log_frames", "log_tails", "log_truncations", "view_pictures"})
    db.exec(std::string("DELETE FROM ") + table +
            " WHERE run IN (SELECT seq FROM temp.deleting_runs)");
  for (const auto* table :
       {"runs"})
    db.exec(std::string("DELETE FROM ") + table +
            " WHERE run_id IN (SELECT run_id FROM temp.deleting_runs)");
  return selected_ids;
}

}  // namespace tsugumi
