// Run, Nix evaluation, history, value, artifact, declared view file and log
// handlers.
#include <flatbuffers/reflection.h>
#include <sys/stat.h>

#include <algorithm>
#include <charconv>
#include <format>
#include <mutex>
#include <set>
#include <stop_token>

#include "execution_service.hh"
#include "nix.hh"
#include "nix_params.hh"
#include "run_scratch.hh"
#include "scheduler.hh"
#include "service.hh"
#include "tsugumi/document/schema_id.hh"
#include "tsugumi/protocol/log_range.hh"
#include "tsugumi/protocol/worker_generated.h"
#include "tsugumi/util/crypto.hh"
#include "tsugumi/util/fs.hh"
#include "tsugumi/util/json_object.hh"
#include "tsugumi/util/log.hh"
#include "tsugumi/util/text.hh"
#include "tsugumi/workerd/artifact_id.hh"
#include "tsugumi/workerd/frame.hh"
#include "tsugumi/workerd/staging.hh"
#include "tsugumi/workerd/store.hh"

namespace tsugumi {

namespace R = Tsugumi::RPC;
namespace D = Tsugumi::Data;
using FBB = flatbuffers::FlatBufferBuilder;
namespace stdfs = std::filesystem;

namespace {
// A Card in Card has no record of its own: name its recorded inner Cards.
auto no_record(sql::Db& db, const std::string& run_id, const CardPath& card)
    -> Failed {
  const auto inner = History::inner_cards(db, run_id, card);
  if (inner.empty())
    return Failed(FailureKind::not_found,
                  "the run has no record of " + path_key(card),
                  {{"card", path_key(card)}});
  std::string list;
  for (const auto& path : inner) list += (list.empty() ? "" : ", ") + path;
  std::string segments;
  for (size_t at = 0; at <= inner.front().size();) {
    const auto end = std::min(inner.front().find('/', at), inner.front().size());
    segments += (segments.empty() ? "\"" : ", \"") +
                inner.front().substr(at, end - at) + "\"";
    at = end + 1;
  }
  return Failed(FailureKind::not_found,
                path_key(card) +
                    " is a Card in Card: the run recorded its inner Cards " +
                    list + "; ask for one by its path, for example card " +
                    "{\"segments\": [" + segments + "]}",
                {{"card", path_key(card)}, {"inner_cards", list}});
}
auto artifact_label(const ArtifactData& artifact) -> std::string {
  return std::to_string(artifact.sequence) + "." +
         std::to_string(artifact.counter);
}

constexpr uint32_t kInlineLimit = 256u << 10;
constexpr size_t kMaxRunPageBytes = 1u << 20;

template <class Integer>
auto cursor_position(std::string_view text) -> Integer {
  if (text.empty())
    throw Failed(FailureKind::invalid_cursor, "missing cursor position");
  Integer value{};
  const auto end = text.data() + text.size();
  const auto [next, error] = std::from_chars(text.data(), end, value);
  if (error != std::errc{} || next != end || value <= 0)
    throw Failed(FailureKind::invalid_cursor, "invalid cursor position");
  return value;
}

uint32_t page_limit(std::optional<uint32_t> v) {
  uint32_t x = v.value_or(100);
  if (x < 1 || x > 500)
    throw Failed(FailureKind::invalid_request,
                 "limit must be between 1 and 500");
  return x;
}

// The size of a page of file or value content.
uint64_t content_limit(std::optional<uint32_t> limit_arg) {
  uint32_t limit = limit_arg.value_or(1u << 20);
  if (limit < 1 || limit > (1u << 20))
    throw Failed(FailureKind::invalid_request,
                 "limit_bytes must be 1..1048576");
  return limit;
}

auto require_run_id(const flatbuffers::String& s, const char* what) -> void {
  if (!crypto::is_run_id(s.string_view()))
    throw Failed(FailureKind::invalid_request,
                 std::string(what) + " must be a lowercase run UUID");
}

auto input_type(const Resolution& graph, size_t to, const std::string& port,
                const std::string& schema) -> types::TypeRef {
  types::TypeRef type;
  if (const auto* edge = graph.input_edge(to, port)) {
    const auto& producer = graph.nodes[edge->from];
    if (producer.kind == CardType::Merge ||
        producer.kind == CardType::Checkpoint) {
      const auto candidates =
          graph.merge_candidates(edge->from, edge->from_port);
      if (auto found = candidates.find(schema); found != candidates.end())
        type = found->second;
    } else if (const auto* output = producer.output(edge->from_port);
               output && output->type && schema_id(*output->type) == schema) {
      type = output->type;
    }
  }
  if (!type)
    throw Failed(FailureKind::input_invalid,
                 "starting input has a different schema: " + port);
  return type;
}

auto start_without_inputs(const Resolution& graph, const CardPath& path)
    -> bool {
  const auto index = graph.index.find(path_key(path));
  if (index == graph.index.end()) return false;
  const auto& node = graph.nodes[index->second];
  return node.kind == CardType::Code && !node.is_virtual &&
         node.input_edges.empty();
}

auto recorded_start(History& history, const Resolution& graph,
                    const CardPath& path, const std::string& run,
                    std::optional<uint64_t> number) -> InvocationRecordData {
  const auto* card = graph.find(path);
  if (!card || card->kind != CardType::Code || card->is_virtual)
    throw Failed(FailureKind::invalid_request,
                 "Saved inputs require a Code Card");
  auto record = history.read([&](sql::Db& db) {
    return History::saved_inputs(db, path, run, number);
  });
  const auto to = graph.index.at(path_key(path));
  std::set<std::string_view> connected;
  for (const auto& edge : graph.incoming(to)) connected.insert(edge.to_port);
  for (auto& value : record.inputs) {
    if (!connected.erase(value.name))
      throw Failed(FailureKind::input_invalid,
                   "Unexpected recorded input " + value.name);
    value.type = input_type(graph, to, value.name, value.schema);
  }
  if (!connected.empty())
    throw Failed(FailureKind::input_missing,
                 "Recorded inputs do not cover the current wiring");
  return record;
}

auto packed_inputs(
    const Resolution& graph, const CardPath& path,
    const flatbuffers::Vector<flatbuffers::Offset<R::PackedRunInput>>& inputs)
    -> std::vector<RunParams::InjectedInput> {
  const auto* card = graph.find(path);
  if (!card || card->kind == CardType::Draft)
    throw Failed(FailureKind::invalid_request,
                 "typed inputs require an implemented Card");
  std::map<std::string, std::pair<size_t, std::string>> connected;
  for (const auto& port : card->inputs) {
    auto end = graph.endpoint(path, port.name, false);
    if (end && graph.input_edge(end->first, end->second))
      connected.emplace(port.name, std::move(*end));
  }
  std::vector<RunParams::InjectedInput> values;
  size_t remaining = TSUGUMI_MESSAGE_MAX;
  for (const auto* input : inputs) {
    const auto name = input->name()->str();
    const auto target = connected.extract(name);
    if (!target)
      throw Failed(FailureKind::input_invalid,
                   "unknown or duplicate starting input " + name);
    const auto& [to, port] = target.mapped();
    const auto schema = input->schema()->str();
    auto type = input_type(graph, to, port, schema);
    const auto* bytes = input->bytes();
    if (bytes->size() > remaining)
      throw Failed(FailureKind::resource_limit,
                   "starting input payloads exceed 16 MiB");
    remaining -= bytes->size();
    if (!flatbuffers::Verify(*type->schema(), *type->root(), bytes->data(),
                             bytes->size()))
      throw Failed(FailureKind::input_invalid,
                   "starting input is not a valid FlatBuffer: " + name);
    values.push_back({
        graph.nodes[to].path,
        {port, std::move(type),
         std::string(reinterpret_cast<const char*>(bytes->data()), bytes->size()),
         schema},
    });
  }
  if (card->kind == CardType::Merge) {
    if (values.size() != 1)
      throw Failed(FailureKind::input_invalid,
                   "Merge requires exactly one starting input");
  } else if (!connected.empty()) {
    throw Failed(FailureKind::input_missing,
                 "missing starting input " + connected.begin()->first);
  }
  return values;
}

auto artifact_location(const stdfs::path& state, const ArtifactData& artifact)
    -> stdfs::path;

}  // namespace

// ---------------------------------------------------------------------------
// Mutation lane

void Service::run(RequestIn& req) {
  const auto* r = project_request(req)->value_as_RunRequest();
  std::string op_id = r->op_id()->str();
  std::string digest = request_digest(project_request(req));
  // Replays come before any base_rev or busy check.
  if (replay_or_join(req, op_id, "run", digest)) return;
  try {
    auto doc = require_base(r->base_rev());
    RunParams p;
    p.op_id = op_id;
    p.digest = digest;
    p.card = wire::card_arg(r->card());
    p.propagate = r->propagate().value_or(true);
    // The project's settings as of the run's revision. The document
    // requires them and checks maxConcurrency (1..64); how many CPUs Nix may
    // use depends on this environment.
    const auto& project = doc->project();
    if (const auto reuse = r->reuse_recorded()) {
      p.reuse_recorded = *reuse;
    } else if (!packed_builds() && project.reuseWorkflowOutputs().value_or(false) &&
               p.propagate && p.card.size() == 1) {
      const auto* start = doc->resolution->find(p.card);
      p.reuse_recorded = start && start->kind == CardType::Trigger;
    }
    p.max_concurrency = static_cast<uint32_t>(*project.maxConcurrency());
    const auto nix_setting = [&](uint64_t value, const char* name)
        -> std::optional<uint32_t> {
      if (value > opts_.env_cpus)
        throw Failed(FailureKind::validation_failed,
                     std::format("{} {} exceeds the environment's {} CPUs (0 "
                                 "keeps its Nix configuration)",
                                 name, value, opts_.env_cpus));
      if (value == 0) return std::nullopt;
      return static_cast<uint32_t>(value);
    };
    p.nix_jobs = nix_setting(*project.nixJobs(), "nixJobs");
    p.nix_cores = nix_setting(*project.nixCores(), "nixCores");
    if (store_->halted())
      throw Failed(FailureKind::persistence_failed,
                   "changes are halted after a persistence failure");
    if (const auto* inputs = r->inputs(); inputs && inputs->size() != 0) {
      if (!packed_debug())
        throw Failed(FailureKind::unsupported,
                     "typed starting values require a packed debug app");
      p.injected_inputs = packed_inputs(*doc->resolution, p.card, *inputs);
    }
    if (const auto* run = r->from_run()) {
      if (p.injected_inputs || !p.reuse_recorded || run->size() == 0)
        throw Failed(FailureKind::invalid_request,
                     "Saved inputs require an experiment");
      if (!start_without_inputs(*doc->resolution, p.card)) {
        auto record = recorded_start(*history_, *doc->resolution, p.card,
                                     run->str(), r->invocation());
        p.input_run = record.summary.run_id;
        p.input_invocation = record.summary.invocation;
        p.injected_inputs.emplace();
        for (auto& value : record.inputs)
          p.injected_inputs->push_back({p.card, std::move(value)});
      }
    } else if (r->invocation()) {
      throw Failed(FailureKind::invalid_request,
                   "invocation requires from_run");
    }
    std::string receipt = scheduler_->accept(doc, p);
    reply(req, receipt_reply(req.request_id, receipt, false));
    finish_op(op_id, receipt);
  } catch (const Failed& f) {
    store_failure_receipt(op_id, "run", digest, f.failure);
    throw;
  } catch (const std::exception& e) {
    // Any other error ends the operation too (retryable under the same id).
    auto f = FailureData::make(FailureKind::internal_error, e.what());
    store_failure_receipt(op_id, "run", digest, f);
    throw Failed(f);
  }
}

// ---------------------------------------------------------------------------
// Read pool

void Service::probe(RequestIn& req) {
  const auto* r = project_request(req)->value_as_ProbeRequest();
  namespace W = Tsugumi::Worker;
  if (packed_builds() || !r->base_rev() || !r->script()->size() ||
      r->script()->size() > 65536 || r->script()->string_view().contains('\0'))
    throw Failed(FailureKind::invalid_request,
                 "A project probe needs base_rev and 1..65536 bytes of Bash");
  std::vector<std::string> packages;
  if (const auto* names = r->pkgs()) {
    for (const auto* name : *names) {
      const auto attr = name->string_view();
      if (attr.empty() || attr.starts_with('.') || attr.ends_with('.') ||
          attr.contains("..") ||
          attr.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRS"
                                 "TUVWXYZ0123456789_.+-") != attr.npos)
        throw Failed(FailureKind::invalid_request,
                     "Expected a nixpkgs attribute path");
      packages.emplace_back(attr);
    }
  }
  const auto doc = store_->current();
  check_at_rev(r->base_rev(), *doc);
  const auto path = wire::card_arg(r->card());
  require_run_id(*r->run_id(), "run_id");
  auto record = recorded_start(*history_, *doc->resolution, path,
                               r->run_id()->str(), r->invocation());
  Node node = *doc->resolution->find(path);
  W::TrialT trial;
  trial.script = r->script()->str();
  json::Members params;
  for (const auto& param : node.settings.params)
    params.emplace(param.parameter.name, param.recorded_value);
  trial.params_json = json::Encode(params);
  const auto source = history_->read([&](sql::Db& db) {
    return History::run(db, record.summary.run_id);
  });
  if (source)
    with_definition(run_definition(source->status.commit).get(), record.summary,
                    true);
  for (const auto& value : record.inputs) {
    auto input = std::make_unique<W::TrialInputT>();
    input->bfbs.assign_range(value.type->bfbs);
    for (const auto& ref : History::output_artifacts({&value, 1})) {
      auto artifact = std::make_unique<W::TrialArtifactT>();
      artifact->id =
          std::make_unique<ArtifactId>(flatbuffers::span<const uint8_t, 16>(
              reinterpret_cast<const uint8_t*>(ref.id.data()), 16));
      artifact->field = ref.value_path;
      input->artifacts.push_back(std::move(artifact));
    }
    trial.inputs.push_back(std::move(input));
  }
  // Only the Nix environment and explicit inputs carry over. A snippet
  // cannot inherit a Card's grants, secrets, resident process or outputs.
  node.outputs.clear();
  auto& settings = node.settings;
  settings.secrets.clear();
  settings.grants = {};
  settings.sandbox = SandboxOptions{.limits = settings.sandbox.limits};
  settings.reuse_worker = false;
  settings.push_outputs = false;
  settings.timeout_seconds =
      std::min<uint64_t>(60, settings.timeout_seconds.value_or(60));
  settings.build_timeout_seconds =
      std::min<uint64_t>(600, settings.build_timeout_seconds.value_or(600));
  std::stop_source stop;
  std::atomic<bool> cancelled{false};
  const auto cancel = [&] {
    cancelled = true;
    stop.request_stop();
  };
  std::stop_callback disconnected(req.connection_stop, cancel);
  std::stop_callback shutdown(shutdown_stop_.get_token(), cancel);
  InvocationSummaryData invocation;
  invocation.card = path;
  invocation.invocation = 1;
  invocation.run_id = "trial-" + crypto::uuid4();
  const auto scratch =
      private_disk_scratch(run_scratch() / "runs") / invocation.run_id;
  struct Cleanup {
    LocalExecutionService& workers;
    const stdfs::path& path;
    const std::string& id;
    ~Cleanup() {
      workers.end_run(id);
      remove_run_scratch(path);
    }
  } cleanup{*execution_service_, scratch, invocation.run_id};
  stdfs::create_directories(scratch);
  BuildRequest request;
  request.node = &node;
  request.doc = doc;
  request.timeout_seconds = settings.build_timeout_seconds;
  request.cancel = stop.get_token();
  request.max_implementations = 1;
  auto prepared = prepare_execution(node, scratch, request);
  request.trial_packages = std::move(packages);
  const auto plan = nix().build(request);
  prepared->stage(cancelled);
  const RunSecrets secrets;
  std::mutex mutex;
  std::string output;
  bool truncated = false;
  constexpr size_t limit = 256 << 10;
  const auto result =
      prepared->execute({node,
                         secrets,
                         plan.implementation(0),
                         record.inputs,
                         {},
                         invocation,
                         scratch,
                         cancelled,
                         [&] { return cancelled.load(); },
                         stop.get_token(),
                         [&](LogStream stream, const std::string& text) {
                           if (stream != LogStream::output) return;
                           std::lock_guard lock(mutex);
                           const auto n =
                               std::min(limit - output.size(), text.size());
                           output.append(text, 0, n);
                           truncated |= n < text.size();
                         },
                         {},
                         [](int64_t, int64_t) {},
                         [](const auto&) {},
                         [] {},
                         {},
                         limit + 1,
                         {},
                         {},
                         stop.get_token(),
                         {},
                         &trial});
  FBB b;
  const auto failure = result.failure ? wire::failure(b, *result.failure)
                                      : flatbuffers::Offset<D::Failure>{};
  // Compare the exact JSON literals handed to the script. Missing values
  // distinguish additions and removals from the literal null.
  std::vector<flatbuffers::Offset<R::ParameterChange>> changes;
  if (record.summary.params) {
    for (const auto& [name, saved] : *record.summary.params) {
      auto current = params.extract(name);
      if (current && current.mapped() == saved) continue;
      changes.push_back(R::CreateParameterChange(
          b, b.CreateString(name), b.CreateString(saved),
          current ? b.CreateString(current.mapped()) : 0));
    }
    for (const auto& [name, current] : params)
      changes.push_back(R::CreateParameterChange(
          b, b.CreateString(name), 0, b.CreateString(current)));
  }
  const auto value = R::CreateProbeResult(
      b, b.CreateString(record.summary.run_id), record.summary.invocation,
      b.CreateString(invocation.execution_service),
      b.CreateString(text::replace_invalid_utf8(output)), truncated, failure,
      record.summary.params ? b.CreateVector(changes) : 0);
  reply(req, wire::reply(b, req.request_id, R::ReplyPayload::ProbeResult,
                         value.Union()));
}

void Service::evaluate_nix(RequestIn& req) {
  const auto* r = project_request(req)->value_as_EvaluateNixRequest();
  auto doc = store_->current();
  check_at_rev(r->at_rev(), *doc);
  auto card = wire::card_arg(r->card());
  const auto* node = doc->resolution->find(card);
  if (!node)
    throw Failed(FailureKind::not_found, "unknown card " + path_key(card),
                 {{"card", path_key(card)}});
  if (node->kind != CardType::Code && node->kind != CardType::Draft)
    throw Failed(FailureKind::invalid_request,
                 "Nix evaluation requires a Code or Draft Card",
                 {{"card", path_key(card)}});
  if (r->expression()->size() == 0)
    throw Failed(FailureKind::invalid_request, "expression is empty");

  std::stop_source stop;
  std::stop_callback disconnected(req.connection_stop,
                                  [&] { stop.request_stop(); });
  std::stop_callback shutdown(shutdown_stop_.get_token(),
                              [&] { stop.request_stop(); });
  constexpr size_t kLogLimit = 256u << 10;
  std::mutex log_mutex;
  std::string log_tail;
  const auto append_log = [&](std::string_view line) {
    line = line.substr(line.size() > kLogLimit ? line.size() - kLogLimit : 0);
    if (log_tail.size() + line.size() > kLogLimit)
      log_tail.erase(0, log_tail.size() + line.size() - kLogLimit);
    log_tail.append(line);
  };
  ExpressionRequest call{
      .doc = doc,
      .card = std::move(card),
      .expression = r->expression()->str(),
      .build = r->build(),
      .cancel = stop.get_token(),
      .deadline = std::nullopt,
      .log =
          [&](proc::LineChunk chunk) {
            std::lock_guard lock(log_mutex);
            for (const auto& line : chunk.lines) {
              append_log(line);
              if (!line.ends_with('\n')) append_log("\n");
            }
          },
  };
  if (auto timeout = node->settings.build_timeout_seconds) {
    const auto now = std::chrono::steady_clock::now();
    const auto remaining = std::chrono::duration_cast<std::chrono::seconds>(
        std::chrono::steady_clock::time_point::max() - now);
    call.deadline = *timeout > static_cast<uint64_t>(remaining.count())
                        ? std::chrono::steady_clock::time_point::max()
                        : now + std::chrono::seconds(*timeout);
  }

  ExpressionResult result;
  auto failure_kind = FailureKind::nix_failed;
  try {
    result = nix_->evaluate_expression(call);
  } catch (const NixInterrupted& e) {
    if (!e.timed_out) throw Failed(FailureKind::cancelled, e.what());
    failure_kind = FailureKind::timeout;
    result.build_error = e.what();
  } catch (const Failed&) {
    throw;
  } catch (const std::exception& e) {
    result.build_error = e.what();
  }

  FBB b;
  std::vector<flatbuffers::Offset<R::NixOutputFile>> files;
  files.reserve(result.files.size());
  for (const auto& file : result.files) {
    // Wire paths are UTF-8. Skip names that cannot be represented losslessly.
    if (text::replace_invalid_utf8(file.path) != file.path) {
      result.truncated = true;
      continue;
    }
    files.push_back(R::CreateNixOutputFile(
        b, b.CreateString(file.path),
        b.CreateVector(reinterpret_cast<const uint8_t*>(file.bytes.data()),
                       file.bytes.size())));
  }
  flatbuffers::Offset<D::Failure> failure;
  flatbuffers::Offset<flatbuffers::String> log;
  if (result.build_error) {
    failure =
        wire::failure(b, FailureData::make(failure_kind, *result.build_error));
    std::lock_guard lock(log_mutex);
    auto tail = text::replace_invalid_utf8(
        result.log_tail.empty() ? log_tail : result.log_tail);
    if (tail.size() > kLogLimit) {
      auto start = tail.size() - kLogLimit;
      while (text::is_utf8_continuation(tail[start])) ++start;
      tail.erase(0, start);
    }
    if (!tail.empty()) log = b.CreateString(tail);
  }
  auto res = R::CreateEvaluateNixResult(
      b, doc->rev, result.json ? b.CreateString(*result.json) : 0,
      call.build && failure.IsNull() ? b.CreateVector(files) : 0,
      result.truncated, failure, log);
  reply(req, wire::reply(b, req.request_id, R::ReplyPayload::EvaluateNixResult,
                         res.Union()));
}

namespace {
auto experiment_preview(FBB& b, const Resolution& graph, const RunPlanData& plan,
                        const CardPath& selected, sql::Db& db, bool packed) {
  using Reason = R::ExperimentReuse;
  std::vector<std::optional<Reason>> reasons(graph.nodes.size());
  std::vector<size_t> pending;
  for (const auto& path : plan.targets) {
    const auto i = graph.index.at(path_key(path));
    auto reason = Scheduler::reuse_policy(graph.nodes[i], packed);
    if (reason == Reason::candidate) {
      if (path == selected)
        reason = Reason::rerun_selected;
      else if (!History::has_first_recording(db, path))
        reason = Reason::rerun_no_recording;
    }
    reasons[i] = reason;
    // The trigger always emits the same empty value, even with recording off.
    if (reason != Reason::candidate && graph.nodes[i].kind != CardType::Trigger)
      pending.push_back(i);
  }
  for (size_t i = 0; i < pending.size(); ++i) {
    for (const auto& edge : graph.outgoing(pending[i])) {
      const auto to = edge.to;
      if (reasons[to] != Reason::candidate) continue;
      reasons[to] = Reason::pending_upstream;
      pending.push_back(to);
    }
  }
  std::vector<flatbuffers::Offset<R::CardReusePreview>> rows;
  for (const auto& path : plan.targets)
    rows.push_back(R::CreateCardReusePreview(
        b, wire::path(b, path), *reasons[graph.index.at(path_key(path))]));
  return b.CreateVector(rows);
}
}  // namespace

void Service::run_plan(RequestIn& req) {
  const auto* r = project_request(req)->value_as_RunPlanRequest();
  auto doc = store_->current();
  check_at_rev(r->at_rev(), *doc);
  const auto card = wire::card_arg(r->card());
  const bool fresh = start_without_inputs(*doc->resolution, card);
  FBB b;
  flatbuffers::Offset<flatbuffers::String> input_run;
  std::optional<uint64_t> input_invocation;
  if (const auto* run = r->from_run()) {
    if (!fresh) {
      require_run_id(*run, "from_run");
      const auto record = recorded_start(*history_, *doc->resolution, card,
                                         run->str(), r->invocation());
      for (const auto& ref : History::output_artifacts(record.inputs))
        if (resolve_artifact(ref.id).empty())
          throw Failed(FailureKind::input_missing,
                       "Recorded input artifact is no longer available");
      input_run = b.CreateString(record.summary.run_id);
      input_invocation = record.summary.invocation;
    }
  } else if (r->invocation()) {
    throw Failed(FailureKind::invalid_request, "invocation requires from_run");
  }
  auto plan = Scheduler::plan(*doc->resolution, card,
                              r->propagate().value_or(true));
  const auto services = remote_targets();
  for (const auto& path : plan.targets)
    if (auto diagnostic =
            execution_diagnostic(*doc->resolution->find(path), services))
      plan.diagnostics.push_back(std::move(*diagnostic));
  auto paths = [&](const std::vector<CardPath>& v) {
    std::vector<flatbuffers::Offset<D::CardPath>> o;
    for (const auto& p : v) o.push_back(wire::path(b, p));
    return b.CreateVector(o);
  };
  auto t = paths(plan.targets);
  auto s = paths(plan.starts);
  auto c = paths(plan.build_candidates);
  auto d = wire::diagnostics(b, plan.diagnostics);
  const auto preview = r->preview_reuse().value_or(false)
      ? history_->read([&](sql::Db& db) {
          return experiment_preview(b, *doc->resolution, plan, card, db,
                                    packed_builds() != nullptr);
        })
      : 0;
  R::RunPlanResultBuilder pb(b);
  pb.add_start_without_inputs(fresh);
  pb.add_input_run(input_run);
  if (input_invocation) pb.add_input_invocation(*input_invocation);
  pb.add_experiment(preview);
  pb.add_rev(doc->rev);
  pb.add_targets(t);
  pb.add_starts(s);
  pb.add_build_candidates(c);
  pb.add_diagnostics(d);
  auto off = pb.Finish();
  reply(req, wire::reply(b, req.request_id, R::ReplyPayload::RunPlanResult,
                         off.Union()));
}

void Service::run_cancel(RequestIn& req) {
  const auto* r = project_request(req)->value_as_RunCancelRequest();
  require_run_id(*r->run_id(), "run_id");
  auto st = scheduler_->cancel(r->run_id()->str());
  // A run already in history: only a run of this process has revisions.
  if (!st.execution_rev) st = recorded_status({.status = st, .target = {}});
  FBB b;
  auto off = wire::run_status(b, st);
  reply(req, wire::reply(b, req.request_id, R::ReplyPayload::RunStatus,
                         off.Union()));
}

void Service::run_status(RequestIn& req) {
  const auto* r = project_request(req)->value_as_RunStatusRequest();
  RunStatusData st;
  std::vector<InvocationSummaryData> live;
  if (r->run_id()) {
    require_run_id(*r->run_id(), "run_id");
    auto active = scheduler_->active_status();
    if (active && active->run_id == r->run_id()->str()) {
      st = *active;
      live = history_->live(*st.run_id);
    } else {
      auto run = history_->read(
          [&](sql::Db& db) { return History::run(db, r->run_id()->str()); });
      if (!run)
        throw Failed(FailureKind::not_found, "unknown run",
                     {{"run_id", r->run_id()->str()}});
      st = recorded_status(*run);
    }
  } else {
    st = current_run_status();
    if (st.run_id && !st.terminal()) live = history_->live(*st.run_id);
  }
  FBB b;
  auto off = wire::run_status(b, st, live);
  reply(req, wire::reply(b, req.request_id, R::ReplyPayload::RunStatus,
                         off.Union()));
}

void Service::run_history(RequestIn& req) {
  const auto* r = project_request(req)->value_as_RunHistoryRequest();
  std::optional<CardPath> card;
  if (r->card()) card = wire::card_arg(r->card());
  bool artifacts_only = r->artifacts_only().value_or(false);
  uint32_t limit = page_limit(r->limit());
  auto [hi, after] = r->cursor() ? history_->open_cursor(r->cursor()->str())
                                 : std::pair<int64_t, std::string>{-1, ""};
  const auto below = r->cursor() ? cursor_position<int64_t>(after) : INT64_MAX;
  if (r->cursor() && (hi < 0 || below > hi))
    throw Failed(FailureKind::invalid_cursor, "invalid run history cursor");
  std::vector<int64_t> seqs;
  int64_t top = hi;
  auto runs = history_->read([&](sql::Db& db) {
    if (top < 0) top = History::max_run_seq(db);
    return History::runs_page(db, card, artifacts_only, below, top,
                              limit + 1, &seqs);
  });
  if (auto active = scheduler_->active_status()) {
    for (auto& run : runs) {
      if (active->run_id == run.status.run_id) {
        active->failure.reset();
        run.status = std::move(*active);
        break;
      }
    }
  }
  // The row count bounds the query. The encoded size bounds the reply,
  // including variable-length Card paths, the cursor and the RPC envelope.
  size_t count = std::min<size_t>(limit, runs.size());
  for (;;) {
    FBB b;
    std::vector<flatbuffers::Offset<R::RunSummary>> out;
    for (size_t i = 0; i < count; ++i)
      out.push_back(wire::run_summary(b, runs[i]));
    const auto cursor = count < runs.size()
                            ? b.CreateString(history_->make_cursor(
                                  top, std::to_string(seqs[count - 1])))
                            : flatbuffers::Offset<flatbuffers::String>();
    auto page = R::CreateRunPage(b, b.CreateVector(out), cursor);
    auto frame =
        wire::reply(b, req.request_id, R::ReplyPayload::RunPage, page.Union());
    if (frame.size() <= kMaxRunPageBytes) {
      reply(req, std::move(frame));
      return;
    }
    if (count <= 1)
      throw Failed(FailureKind::resource_limit,
                   "run summary exceeds the page limit");
    count /= 2;
  }
}

auto Service::run_definition(const std::optional<std::string>& commit)
    -> std::shared_ptr<const Resolution> {
  // A packed app runs the definition fixed at its export.
  if (packed_builds_) return store_->current()->resolution;
  if (!commit) return nullptr;
  const auto definition = load_run_definition(*commit);
  return definition ? definition->resolution : nullptr;
}

void Service::hold_run_definition(const std::string& commit,
                                  const Document& doc) {
  auto definition = std::make_shared<RunDefinition>(
      RunDefinition{doc.resolution, doc.execution_fingerprint});
  std::lock_guard lock(run_definitions_mu_);
  held_definition_ = {commit, std::move(definition)};
}

auto Service::definition_is_current(const RunSummaryData& run) -> bool {
  if (packed_builds_) return true;
  if (!run.status.commit) return false;
  const auto definition = load_run_definition(*run.status.commit);
  return definition &&
         definition->fingerprint == store_->current()->execution_fingerprint;
}

auto Service::recorded_status(const RunSummaryData& run) -> RunStatusData {
  auto status = run.status;
  if (definition_is_current(run))
    status.execution_rev = store_->current()->execution_rev;
  return status;
}

void Service::with_sound(const RunSummaryData& run,
                         std::span<CheckpointData> reached) {
  if (reached.empty()) return;
  const auto definition = run_definition(run.status.commit);
  for (auto& checkpoint : reached) {
    const auto* node =
        definition ? definition->find(checkpoint.card) : nullptr;
    checkpoint.sound = node ? node->settings.notice.sound : "";
  }
}

auto Service::load_run_definition(const std::string& commit_id)
    -> std::shared_ptr<const RunDefinition> {
  const auto* commit = &commit_id;
  {
    std::lock_guard lock(run_definitions_mu_);
    if (held_definition_.first == commit_id) return held_definition_.second;
    if (const auto found = run_definitions_.find(*commit);
        found != run_definitions_.end())
      return found->second;
  }
  struct Folder {
    std::filesystem::path path = std::filesystem::temp_directory_path() /
                                 ("tsugumi-run-definition-" + crypto::uuid4());
    ~Folder() {
      std::error_code error;
      std::filesystem::remove_all(path, error);
    }
  } folder;
  std::filesystem::create_directory(folder.path);
  auto definition = std::make_shared<RunDefinition>();
  try {
    versions().export_commit(*commit, folder.path);
    const auto doc = load_from_disk(folder.path);
    definition->fingerprint = execution_fingerprint(*doc);
    definition->resolution = resolve(
        *doc,
        [&](const std::string& rel) -> std::optional<std::string> {
          const auto source = doc->sources.find(rel);
          if (source == doc->sources.end()) return std::nullopt;
          auto bytes = fs::read_file(folder.path / rel);
          if (!bytes || crypto::sha256_hex(*bytes) != source->second.hash)
            return std::nullopt;
          return bytes;
        },
        evaluate_literal_params);
  } catch (const std::exception& error) {
    log::error("cannot read the definition of version " + *commit + ": " +
               error.what());
    return nullptr;
  }
  std::lock_guard lock(run_definitions_mu_);
  constexpr size_t kCachedDefinitions = 8;
  if (run_definitions_.size() >= kCachedDefinitions) run_definitions_.clear();
  run_definitions_.emplace(*commit, definition);
  return definition;
}

void Service::with_definition(const Resolution* definition,
                              InvocationSummaryData& s, bool params) {
  const auto* node = definition ? definition->find(s.card) : nullptr;
  if (!node) return;
  if (s.secrets_handed && s.secrets.empty()) s.secrets = node->settings.secrets;
  if (params && !s.params) {
    auto& values = s.params.emplace();
    for (const auto& param : node->settings.params)
      values.emplace_back(param.parameter.name, param.recorded_value);
  }
}

void Service::run_latest_invocations(RequestIn& req) {
  const auto* r = project_request(req)->value_as_RunLatestInvocationsRequest();
  require_run_id(*r->run_id(), "run_id");
  std::string run_id = r->run_id()->str();
  const auto active = scheduler_->active_status();
  const bool running = active && active->run_id == run_id;
  auto [rows, batches, run] = history_->read([&](sql::Db& db) {
    auto run = History::run(db, run_id);
    if (!run)
      throw Failed(FailureKind::not_found, "unknown run", {{"run_id", run_id}});
    return std::tuple{History::latest_invocations(db, run_id),
                      History::latest_batches(db, run_id), std::move(*run)};
  });
  // The active run keeps its batches after a later revision is saved.
  if (!running && !definition_is_current(run)) batches.clear();
  const auto& commit = run.status.commit;
  const auto definition = run_definition(commit);
  for (auto& s : rows) {
    with_definition(definition.get(), s, false);
    history_->overlay(s);
  }
  reply(req, wire::invocation_page(req.request_id, rows, batches));
}

void Service::run_definition_paths(RequestIn& req) {
  const auto* r = project_request(req)->value_as_RunDefinitionPathsRequest();
  require_run_id(*r->run_id(), "run_id");
  const auto card = r->card() ? path_key(wire::card_arg(r->card())) : "";
  // The Cards the run was accepted for are the plan of its target in the
  // definition at its commit, with their enclosing Cards.
  const auto run = history_->read([&](sql::Db& db) {
    return History::run(db, r->run_id()->str());
  });
  if (!run)
    throw Failed(FailureKind::not_found, "unknown run",
                 {{"run_id", r->run_id()->str()}});
  const auto definition = run_definition(run->status.commit);
  std::set<std::string> accepted;
  if (definition) {
    const auto include = [&](CardPath path) {
      while (!path.empty() && accepted.insert(path_key(path)).second)
        path.pop_back();
    };
    include(run->target);
    for (const auto& target :
         Scheduler::plan(*definition, run->target, run->propagate).targets)
      include(target);
  }
  std::set<std::string> found_paths;
  bool found = false;
  for (const auto& logical : accepted) {
    const auto* node = definition->find(path_from_key(logical));
    if (!node) continue;
    const auto file = node->def_dir + "_card.json";
    if (logical == card || card.empty()) found = true;
    if (card.empty() || logical == card || card.starts_with(logical + '/'))
      found_paths.insert(file);
  }
  if (!found)
    throw Failed(FailureKind::not_found, "No recorded Card definition");
  const std::vector paths(found_paths.begin(), found_paths.end());
  FBB b;
  auto result = R::CreateRunDefinitionPaths(b, b.CreateVectorOfStrings(paths));
  reply(req, wire::reply(b, req.request_id, R::ReplyPayload::RunDefinitionPaths,
                         result.Union()));
}

void Service::run_invocations(RequestIn& req) {
  const auto* r = project_request(req)->value_as_RunInvocationsRequest();
  require_run_id(*r->run_id(), "run_id");
  std::string run_id = r->run_id()->str();
  auto card = wire::card_arg(r->card());
  uint32_t limit = page_limit(r->limit());
  uint64_t after = 0;
  if (r->cursor())
    after = cursor_position<uint64_t>(
        history_->open_cursor(r->cursor()->str()).second);
  auto [rows, batches, commit] = history_->read([&](sql::Db& db) {
    const auto run = History::run(db, run_id);
    if (!run)
      throw Failed(FailureKind::not_found, "unknown run", {{"run_id", run_id}});
    if (!History::run_has_card(db, run_id, card))
      throw no_record(db, run_id, card);
    return std::tuple{History::invocations(db, run_id, card, after, limit + 1),
                      History::latest_batches(db, run_id, card),
                      run->status.commit};
  });
  const auto definition = run_definition(commit);
  for (auto& s : rows) {
    with_definition(definition.get(), s, false);
    history_->overlay(s);
  }
  std::string cursor;
  if (rows.size() > limit) {
    rows.resize(limit);
    cursor = history_->make_cursor(0, std::to_string(rows.back().invocation));
  }
  reply(req, wire::invocation_page(req.request_id, rows, batches, cursor));
}

void Service::run_record(RequestIn& req) {
  const auto* r = project_request(req)->value_as_RunRecordRequest();
  require_run_id(*r->run_id(), "run_id");
  std::string run_id = r->run_id()->str();
  auto card = wire::card_arg(r->card());
  bool follow = r->follow_latest().value_or(false);
  if (follow && r->invocation())
    throw Failed(FailureKind::invalid_request,
                 "invocation and follow_latest cannot be combined");
  auto active = scheduler_->active_status();
  struct Out {
    RunSummaryData run;
    std::optional<uint64_t> selected;
    std::optional<InvocationRecordData> record;
    std::optional<InvocationSummaryData> status;
    std::optional<CheckpointData> checkpoint;
    std::vector<StoredValueMeta> in_meta;
    std::vector<StoredValueMeta> out_meta;
    History::Aggregate agg;
    std::optional<FailureData> past_failure;
  };
  auto o = history_->read([&](sql::Db& db) {
    Out o;
    auto run = History::run(db, run_id);
    if (!run)
      throw Failed(FailureKind::not_found, "unknown run", {{"run_id", run_id}});
    if (!History::run_has_card(db, run_id, card))
      throw no_record(db, run_id, card);
    o.run = *run;
    if (r->invocation())
      o.selected = *r->invocation();
    else if (follow)
      o.selected = History::latest_invocation(db, run_id, card, true);
    else
      o.selected = History::latest_completed(db, run_id, card);
    if (o.selected) {
      o.record = History::invocation(db, run_id, card, *o.selected);
      o.status = History::status(db, run_id, card, *o.selected);
      o.checkpoint = History::checkpoint(db, run_id, card, *o.selected);
      if (o.status) history_->overlay(*o.status);
      if (o.record) {
        size_t budget = kInlineLimit;
        o.in_meta = History::value_metas(db, run_id, card, *o.selected, true, budget);
        o.out_meta = History::value_metas(db, run_id, card, *o.selected, false, budget);
      }
    }
    o.agg = History::aggregate(db, run_id, card);
    if (follow) o.past_failure = History::latest_failure(db, run_id, card);
    return o;
  });
  if (o.checkpoint) with_sound(o.run, {&*o.checkpoint, 1});
  if (active && active->run_id == o.run.status.run_id) o.run.status = *active;
  // HistoryState chosen by the core.
  CardState state = CardState::not_started;
  std::optional<FailureData> failure;
  std::optional<int64_t> time;
  if (o.selected) {
    if (follow && o.status) {
      state = o.status->state;
      failure = o.status->failure;
      time = o.status->started_at;
    } else if (o.record) {
      state = o.record->summary.state;
      failure = o.record->summary.failure;
      time = o.record->summary.ended_at ? o.record->summary.ended_at
                                        : o.record->summary.started_at;
    } else if (o.status) {
      state = o.status->state;
      failure = o.status->failure;
      time = o.status->started_at;
    }
    if (follow && !o.status && !o.record && o.run.status.terminal() &&
        (o.run.status.state == RunState::failed ||
         o.run.status.state == RunState::cancelled)) {
      state = o.run.status.state == RunState::cancelled ? CardState::cancelled
                                                        : CardState::failed;
      failure = o.run.status.failure;
      time = o.run.status.ended_at;
    }
  }
  if (follow && o.past_failure && state != CardState::running &&
      state != CardState::preparing) {
    state = CardState::failed;
    failure = o.past_failure;
  }
  bool exists = o.record.has_value() || o.status.has_value();
  bool truncated = false;
  auto doc = store_->current();
  bool orphaned = doc->resolution->find(card) == nullptr;
  FBB b(1 << 16);
  flatbuffers::Offset<R::InvocationRecord> rec;
  if (exists) {
    InvocationSummaryData summary = o.record ? o.record->summary : *o.status;
    with_definition(run_definition(o.run.status.commit).get(), summary, true);
    auto values = [&](const std::vector<StoredValueMeta>& metas) {
      std::vector<flatbuffers::Offset<D::NamedValue>> v;
      for (const auto& m : metas) {
        auto name = b.CreateString(m.name);
        auto bfbs = b.CreateVector(
            reinterpret_cast<const uint8_t*>(m.bfbs.data()), m.bfbs.size());
        auto root = b.CreateString(m.root_type);
        flatbuffers::Offset<flatbuffers::Vector<uint8_t>> inl;
        const bool include = m.inline_bytes.has_value();
        if (include) {
          inl =
              b.CreateVector(reinterpret_cast<const uint8_t*>(m.inline_bytes->data()),
                             m.inline_bytes->size());
        } else {
          truncated = true;
        }
        std::vector<flatbuffers::Offset<D::ValueArtifact>> artifacts;
        for (const auto& [id, record, label, state] : m.artifacts) {
          // The size of the sealed tree, summed when asked.
          flatbuffers::Optional<uint64_t> size = flatbuffers::nullopt;
          if (record) try {
              size = fs::directory_size(
                  artifact_location(store_->state_dir(), *record));
            } catch (const Failed&) {
            }
          artifacts.push_back(D::CreateValueArtifact(
              b, b.CreateString(artifact_id_text(id)), size,
              label.empty() ? 0 : b.CreateString(label), state));
        }
        const auto ids = b.CreateVector(artifacts);
        const auto hash = b.CreateString(m.hash);
        D::NamedValueBuilder nb(b);
        nb.add_name(name);
        nb.add_schema_bfbs(bfbs);
        nb.add_root_type(root);
        nb.add_size_bytes(m.size_bytes);
        if (include) nb.add_inline_bytes(inl);
        nb.add_artifacts(ids);
        nb.add_content_hash(hash);
        v.push_back(nb.Finish());
      }
      return b.CreateVector(v);
    };
    auto ins = values(o.in_meta);
    auto outs = values(o.out_meta);
    std::vector<flatbuffers::Offset<R::InputSource>> srcs;
    if (o.record)
      for (const auto& s : o.record->input_sources)
        srcs.push_back(R::CreateInputSource(
            b, b.CreateString(s.port), wire::path(b, s.card), s.invocation));
    auto srcv = b.CreateVector(srcs);
    auto sum = wire::invocation(b, summary);
    flatbuffers::Offset<D::InvocationParams> params;
    if (summary.params) {
      std::vector<flatbuffers::Offset<D::InvocationParam>> entries;
      for (const auto& [name, value] : *summary.params)
        entries.push_back(D::CreateInvocationParam(b, b.CreateString(name),
                                                   b.CreateString(value)));
      params = D::CreateInvocationParams(b, b.CreateVector(entries));
    }
    const auto reached =
        o.checkpoint ? wire::checkpoint(b, *o.checkpoint)
                     : flatbuffers::Offset<R::CheckpointReached>();
    R::InvocationRecordBuilder rb(b);
    if (!reached.IsNull()) rb.add_checkpoint(reached);
    rb.add_summary(sum);
    rb.add_inputs(ins);
    rb.add_outputs(outs);
    rb.add_input_sources(srcv);
    rb.add_record_io(o.record ? o.record->record_io : false);
    if (!params.IsNull()) rb.add_params(params);
    rec = rb.Finish();
  }
  auto run = wire::run_summary(b, o.run);
  auto fo =
      failure ? wire::failure(b, *failure) : flatbuffers::Offset<D::Failure>();
  R::HistoryStateBuilder hb(b);
  hb.add_state(state);
  if (failure) hb.add_failure(fo);
  if (time) hb.add_time(*time);
  auto hs = hb.Finish();
  auto agg = R::CreateAggregate(b, o.agg.calls, o.agg.succeeded, o.agg.failed,
                                o.agg.cancelled);
  R::RecordResultBuilder res(b);
  if (o.selected && exists) res.add_selected_invocation(*o.selected);
  if (exists) res.add_record(rec);
  res.add_run(run);
  res.add_status(hs);
  res.add_aggregate(agg);
  res.add_exists(exists);
  res.add_recording_disabled(o.record && !o.record->record_io);
  res.add_truncated(truncated);
  res.add_orphaned(orphaned);
  auto off = res.Finish();
  std::string out = wire::reply(b, req.request_id,
                                R::ReplyPayload::RecordResult, off.Union());
  if (out.size() > kMaxFrameBytes)
    throw Failed(FailureKind::resource_limit,
                 "the record metadata exceeds the frame limit");
  reply(req, std::move(out));
}

void Service::run_value_read(RequestIn& req) {
  const auto* r = project_request(req)->value_as_RunValueReadRequest();
  require_run_id(*r->run_id(), "run_id");
  std::string run_id = r->run_id()->str();
  auto card = wire::card_arg(r->card());
  if (!r->invocation())
    throw Failed(FailureKind::invalid_request,
                 "invocation is required; run_invocations lists the Card's "
                 "invocations in this run");
  if (r->side() != D::ValueSide::input && r->side() != D::ValueSide::output)
    throw Failed(FailureKind::invalid_request, "side must be input or output");
  bool input = r->side() == D::ValueSide::input;
  std::string port = r->port()->str();
  uint64_t offset = r->offset().value_or(0);
  uint64_t limit = content_limit(r->limit_bytes());
  auto page = history_->read([&](sql::Db& db) {
    if (!History::run(db, run_id))
      throw Failed(FailureKind::not_found, "unknown run", {{"run_id", run_id}});
    auto rec = History::invocation(db, run_id, card, *r->invocation());
    if (!rec) throw Failed(FailureKind::not_found, "unknown invocation");
    auto p = History::value_page(db, run_id, card, *r->invocation(), input,
                                 port, offset, limit);
    if (!p)
      throw Failed(rec->record_io ? FailureKind::not_found
                                  : FailureKind::recording_disabled,
                   "no stored value for port " + port,
                   {{"port", port}});
    return *p;
  });
  if (offset > page.size)
    throw Failed(FailureKind::invalid_range, "offset is past the end");
  reply(req, wire::file_page(req.request_id, port, page.bytes, offset,
                             page.size, page.hash));
}

namespace {
auto artifact_invocation_path(const std::string& run, const CardPath& card,
                              uint64_t invocation) -> stdfs::path {
  stdfs::path relative = run;
  for (const auto& segment : card) relative /= segment;
  return relative / ("@" + std::to_string(invocation));
}

auto artifact_location(const stdfs::path& state, const ArtifactData& artifact)
    -> stdfs::path {
  const auto root = state / "artifacts";
  constexpr std::string_view prefix = ".tsugumi/artifacts/";
  std::error_code ec;
  const auto status = stdfs::symlink_status(root, ec);
  if (artifact.location.starts_with(prefix) &&
      fs::valid_relative_path(artifact.location) &&
      stdfs::status_known(status) && !stdfs::is_symlink(status)) {
    const auto path = root / artifact.location.substr(prefix.size());
    if (fs::resolves_inside(root, path)) return path;
  }
  throw Failed(FailureKind::integrity_error, "invalid artifact location");
}

auto artifact_stamp(const stdfs::path& root) -> std::string {
  crypto::Sha256 stamp;
  const auto add = [&](const std::string& member) {
    struct stat st{};
    const auto path = member.empty() ? root : root / member;
    if (::lstat(path.c_str(), &st) != 0)
      throw Failed(FailureKind::integrity_error,
                   "artifact changed during read");
#ifdef __APPLE__
    const auto modified = st.st_mtimespec;
    const auto changed = st.st_ctimespec;
#else
    const auto modified = st.st_mtim;
    const auto changed = st.st_ctim;
#endif
    stamp.update(std::string_view(member.c_str(), member.size() + 1));
    for (const auto value :
         {int64_t(st.st_dev), int64_t(st.st_ino), int64_t(st.st_mode),
          int64_t(st.st_size), int64_t(modified.tv_sec),
          int64_t(modified.tv_nsec), int64_t(changed.tv_sec),
          int64_t(changed.tv_nsec)})
      stamp.update(std::to_string(value) + ":");
  };
  add("");
  const auto listing = fs::list_beneath(root, "");
  for (const auto* paths :
       {&listing.directories, &listing.files, &listing.links, &listing.special})
    for (const auto& path : *paths) add(path);
  return stamp.finish_hex();
}

auto artifact_key(std::string_view text) -> ArtifactKey {
  if (auto id = parse_artifact_id(text)) return std::move(*id);
  throw Failed(FailureKind::invalid_request, "invalid artifact UUID");
}

auto remove_artifact_tree(const stdfs::path& tree, bool measure = true)
    -> uint64_t {
  const auto status = stdfs::symlink_status(tree);
  if (!stdfs::exists(status)) return 0;
  if (!stdfs::is_directory(status))
    throw Failed(FailureKind::invalid_path,
                 "artifact storage is not a directory");
  const auto size = measure ? fs::directory_size(tree) : 0;
  fs::clear_staging(tree);
  stdfs::remove(tree);
  return size;
}
}  // namespace

auto Service::recorded_artifact_available(const ArtifactKey& id) -> bool {
  const auto a =
      history_->read([&](sql::Db& db) { return History::artifact(db, id); });
  if (!a) return false;
  const auto path = artifact_location(store_->state_dir(), *a);
  return stdfs::is_directory(stdfs::symlink_status(path)) &&
         inspect_artifact(id, path)->tree_hash == a->tree_hash;
}

auto Service::resolve_artifact(const ArtifactKey& id) -> stdfs::path {
  return history_->read([&](sql::Db& db) -> stdfs::path {
    const auto record = History::artifact(db, id);
    if (!record) return {};
    const auto path = artifact_location(store_->state_dir(), *record);
    return stdfs::is_directory(stdfs::symlink_status(path)) ? path
                                                            : stdfs::path{};
  });
}

auto Service::expire_artifacts(sql::Db& db, const std::string& run_id,
                               DetachedArtifacts& detached) -> void {
  const auto state = store_->state_dir();
  for (const auto& artifact : History::transient_artifacts(db, run_id)) {
    db.prepare("DELETE FROM artifacts WHERE id=?")
        .bind_blob(1, artifact.id)
        .run();
    const auto original = artifact_location(state, artifact);
    const auto status = stdfs::symlink_status(original);
    if (!stdfs::exists(status)) continue;
    if (!stdfs::is_directory(status))
      throw Failed(FailureKind::invalid_path,
                   "artifact storage is not a directory");
    auto target = original.parent_path() / (".delete-" + crypto::uuid4());
    detached.emplace_back(original, std::move(target));
    stdfs::rename(original, detached.back().second);
  }
}

auto Service::finish_artifact_expiry(const DetachedArtifacts& detached,
                                     bool committed) -> void {
  for (const auto& [original, target] : detached) {
    try {
      if (committed)
        remove_artifact_tree(target, false);
      else if (stdfs::exists(stdfs::symlink_status(target)))
        stdfs::rename(target, original);
    } catch (const std::exception& error) {
      log::warn("artifact expiry: " + std::string(error.what()));
    }
  }
}

auto Service::detach_run_artifacts(const std::string& run_id) -> stdfs::path {
  const auto artifacts = store_->state_dir() / "artifacts";
  const auto dir = artifacts / run_id;
  const auto detached = artifacts / (".delete-" + run_id);
  if (stdfs::is_symlink(artifacts) || stdfs::is_symlink(dir) ||
      stdfs::is_symlink(detached))
    throw Failed(FailureKind::invalid_path,
                 "artifact storage is a symbolic link");
  if (stdfs::exists(dir)) stdfs::rename(dir, detached);
  return detached;
}

auto Service::remove_run_artifacts(const std::string& run_id) -> uint64_t {
  return remove_artifact_tree(detach_run_artifacts(run_id));
}

auto Service::collect_interrupted_artifacts(
    const std::vector<std::string>& runs) -> void {
  const auto state = store_->state_dir();
  const auto artifacts = state / "artifacts";
  const auto is_directory = [](const stdfs::path& path) {
    return stdfs::is_directory(stdfs::symlink_status(path));
  };
  if (!is_directory(state) || !is_directory(artifacts)) return;
  const auto is_counter = [](std::string_view name) {
    uint64_t number = 0;
    const auto end = name.data() + name.size();
    const auto [parsed, error] = std::from_chars(name.data(), end, number);
    return error == std::errc{} && parsed == end &&
           (name.size() == 1 || name.front() != '0');
  };
  size_t count = 0;
  const auto remove_artifact = [&](const stdfs::path& path) {
    remove_artifact_tree(path, false);
    ++count;
  };
  constexpr std::string_view prefix = ".delete-";
  const auto visit_card = [&](const auto& visit, const stdfs::path& card,
                              bool has_card,
                              const std::set<std::string>& locations) -> void {
    for (const auto& entry : stdfs::directory_iterator(card)) {
      if (!is_directory(entry.path())) continue;
      const auto name = entry.path().filename().string();
      if (has_card && name.starts_with('@') &&
          is_counter(std::string_view(name).substr(1))) {
        for (const auto& leaf : stdfs::directory_iterator(entry.path())) {
          if (!is_directory(leaf.path())) continue;
          const auto leaf_name = leaf.path().filename().string();
          if (leaf_name.starts_with(prefix) &&
              crypto::is_uuid(leaf_name.substr(prefix.size()))) {
            remove_artifact(leaf.path());
            continue;
          }
          if (!is_counter(leaf_name)) continue;
          const auto location = ".tsugumi/" +
              leaf.path().lexically_relative(state).generic_string();
          if (!locations.contains(location)) remove_artifact(leaf.path());
        }
      } else if (valid_id(name)) {
        visit(visit, entry.path(), true, locations);
      }
    }
  };
  for (const auto& entry : stdfs::directory_iterator(artifacts)) {
    const auto name = entry.path().filename().string();
    if (name.starts_with(prefix) &&
        crypto::is_run_id(std::string_view(name).substr(prefix.size())) &&
        is_directory(entry.path()))
      remove_artifact(entry.path());
  }
  // A directory absent from this database may still belong to a history
  // moved aside by an older Host. Only inspect directories we own.
  for (const auto& run : runs) {
    const auto dir = artifacts / run;
    if (!crypto::is_run_id(run) || !is_directory(dir)) continue;
    const auto locations = history_->read([&](sql::Db& db) {
      std::set<std::string> recorded;
      for (const auto& artifact : History::artifacts(db, run, std::nullopt,
                                                      std::nullopt, "",
                                                      UINT64_MAX >> 1))
        recorded.insert(artifact.location);
      return recorded;
    });
    visit_card(visit_card, dir, false, locations);
  }
  if (count)
    log::info("history: removed " + std::to_string(count) +
              " unfinished artifact directories");
}

auto Service::artifact_destination(const InvocationSummaryData& invocation)
    -> stdfs::path {
  const auto state = store_->state_dir();
  const auto destination =
      state / "artifacts" /
      artifact_invocation_path(invocation.run_id, invocation.card,
                               invocation.invocation);
  if (!fs::resolves_inside(state, destination))
    throw Failed(FailureKind::invalid_path, "artifact destination escapes the project");
  return destination;
}

auto Service::record_artifacts(const InvocationSummaryData& invocation,
                               std::span<const CreatedArtifact> created)
    -> void {
  if (created.empty()) return;
  const auto destination = artifact_destination(invocation);
  std::vector<ArtifactData> records;
  for (size_t counter = 0; counter < created.size(); ++counter) {
    const auto& artifact = created[counter];
    const auto target = destination / std::to_string(counter);
    records.push_back(
        {artifact.id, invocation.run_id, invocation.card, invocation.invocation,
         invocation.artifact_sequence, counter, artifact.keep,
         target.lexically_relative(store_->state_dir().parent_path())
             .generic_string(),
         "tree:" + fs::sha256_tree(target)});
  }
  std::vector<stdfs::path> expired;
  history_->write_sync([&](sql::Db& db) {
    const auto run = History::run(db, invocation.run_id);
    for (const auto& artifact : records) {
      if (!artifact.keep && (!run || run->status.terminal())) {
        expired.push_back(artifact_location(store_->state_dir(), artifact));
        continue;
      }
      if (artifact.id.size() != 16 || History::artifact(db, artifact.id))
        throw Failed(FailureKind::output_invalid,
                     "invalid or duplicate artifact UUID");
      History::put_artifact(db, artifact);
    }
  });
  for (const auto& path : expired) remove_artifact_tree(path, false);
}

auto Service::inspect_artifact(const ArtifactKey& id, const stdfs::path& root)
    -> std::shared_ptr<const VerifiedArtifact> try {
  const auto stamp = artifact_stamp(root);
  {
    std::lock_guard lock(artifact_verification_mu_);
    const auto found = verified_artifacts_.find(id);
    if (found != verified_artifacts_.end() && found->second->stamp == stamp)
      return found->second;
  }
  auto check = std::make_shared<VerifiedArtifact>();
  check->stamp = stamp;
  check->tree_hash = "tree:" + fs::sha256_tree(root, &check->members);
  if (artifact_stamp(root) != stamp)
    throw Failed(FailureKind::integrity_error,
                 "the artifact content is corrupt");
  std::lock_guard lock(artifact_verification_mu_);
  if (verified_artifacts_.size() >= 64 && !verified_artifacts_.contains(id))
    verified_artifacts_.erase(verified_artifacts_.begin());
  verified_artifacts_[id] = check;
  return check;
} catch (const fs::Error& error) {
  throw Failed(FailureKind::integrity_error, error.what());
}

void Service::artifact_list(RequestIn& req) {
  const auto* r = project_request(req)->value_as_ArtifactListRequest();
  const auto* ids = r->artifact_ids();
  const bool by_run = r->run_id() || r->card() || r->invocation() ||
                      r->cursor() || r->limit();
  if (by_run && ids && ids->size() != 0)
    throw Failed(FailureKind::invalid_request,
                 "artifact_ids cannot be combined with run filters");
  const bool by_id = ids && !by_run;
  if (by_id && ids->size() > 500)
    throw Failed(FailureKind::invalid_request,
                 "at most 500 artifact ids may be requested");
  std::string run_id;
  if (!by_id) {
    if (!r->run_id())
      throw Failed(FailureKind::invalid_request, "run_id is required");
    require_run_id(*r->run_id(), "run_id");
    run_id = r->run_id()->str();
  }
  std::optional<CardPath> card;
  if (r->card()) card = wire::card_arg(r->card());
  if (r->invocation() && !card)
    throw Failed(FailureKind::invalid_request, "invocation requires card");
  std::optional<uint64_t> inv;
  if (r->invocation()) inv = *r->invocation();
  uint32_t limit = page_limit(r->limit());
  std::string after;
  if (r->cursor()) after = history_->open_cursor(r->cursor()->str()).second;
  auto rows = history_->read([&](sql::Db& db) {
    if (by_id) {
      std::vector<ArtifactData> found;
      std::set<ArtifactKey> seen;
      for (const auto* text : *ids) {
        auto key = artifact_key(text->string_view());
        if (!seen.insert(key).second) continue;
        if (auto artifact = History::artifact(db, key))
          found.push_back(std::move(*artifact));
      }
      return found;
    }
    if (!History::run(db, run_id))
      throw Failed(FailureKind::not_found, "unknown run", {{"run_id", run_id}});
    return History::artifacts(db, run_id, card, inv, after, limit + 1);
  });
  bool more = !by_id && rows.size() > limit;
  if (more) rows.resize(limit);
  const auto details = history_->read([&](sql::Db& db) {
    std::map<std::pair<std::string, CardPath>, uint64_t> call_counts;
    std::vector<
        std::pair<uint64_t, std::vector<std::pair<std::string, std::string>>>>
        result;
    for (const auto& artifact : rows) {
      auto [count, inserted] =
          call_counts.try_emplace({artifact.run_id, artifact.card}, 0);
      if (inserted)
        count->second =
            History::aggregate(db, artifact.run_id, artifact.card).calls;
      result.emplace_back(count->second,
                          History::artifact_outputs(db, artifact));
    }
    return result;
  });
  FBB b;
  std::vector<flatbuffers::Offset<R::ArtifactInfo>> out;
  for (size_t i = 0; i < rows.size(); ++i) {
    const auto& a = rows[i];
    const auto& [calls, output_paths] = details[i];
    std::vector<flatbuffers::Offset<R::ArtifactOutput>> outputs;
    for (const auto& [port, path] : output_paths)
      outputs.push_back(R::CreateArtifactOutput(b, b.CreateString(port),
                                                b.CreateString(path)));
    std::vector<flatbuffers::Offset<R::ArtifactMember>> members;
    bool broken = true;
    // The size comes from the sealed tree, which the listing inspects anyway.
    std::optional<uint64_t> size;
    try {
      const auto current = inspect_artifact(a.id, artifact_location(store_->state_dir(), a));
      broken = current->tree_hash != a.tree_hash;
      size = 0;
      for (const auto& [name, file] : current->members) {
        *size += file.size;
        members.push_back(R::CreateArtifactMember(
            b, b.CreateString(name), file.size, b.CreateString(file.hash)));
      }
    } catch (const Failed&) {
      // Keep the record visible even when its directory cannot be inspected.
    }
    out.push_back(R::CreateArtifactInfo(
        b, b.CreateString(artifact_id_text(a.id)), b.CreateString(a.run_id),
        wire::path(b, a.card), a.invocation,
        size ? flatbuffers::Optional<uint64_t>(*size) : flatbuffers::nullopt,
        b.CreateString(a.tree_hash), b.CreateVector(members),
        b.CreateString(artifact_label(a)), a.keep, b.CreateVector(outputs),
        calls, b.CreateString(a.location), broken));
  }
  auto v = b.CreateVector(out);
  flatbuffers::Offset<flatbuffers::String> cur;
  if (more) {
    const auto& l = rows.back();
    cur = b.CreateString(history_->make_cursor(
        0, std::format("{}\x1f{:020}\x1f{:020}", path_key(l.card), l.invocation,
                       l.counter)));
  }
  R::ArtifactPageBuilder pb(b);
  pb.add_artifacts(v);
  if (more) pb.add_next_cursor(cur);
  auto off = pb.Finish();
  reply(req, wire::reply(b, req.request_id, R::ReplyPayload::ArtifactPage,
                         off.Union()));
}

void Service::artifact_read(RequestIn& req) {
  const auto* r = project_request(req)->value_as_ArtifactReadRequest();
  const auto id = artifact_key(r->artifact_id()->string_view());
  auto a = history_->read([&](sql::Db& db) { return History::artifact(db, id); });
  if (!a) throw Failed(FailureKind::not_found, "unknown artifact");
  if (!r->member() || !fs::valid_relative_path(r->member()->string_view()))
    throw Failed(FailureKind::invalid_path, "invalid artifact member");
  const auto root = artifact_location(store_->state_dir(), *a);
  const auto member = r->member()->str();
  const auto file = root / member;
  if (!fs::resolves_inside(root, file))
    throw Failed(FailureKind::invalid_path, "invalid artifact member");

  const auto offset = r->offset().value_or(0);
  const auto limit = content_limit(r->limit_bytes());
  const auto missing = [] {
    throw Failed(FailureKind::not_found, "the artifact content is missing");
  };
  const auto verified = inspect_artifact(id, root);
  const bool broken = verified->tree_hash != a->tree_hash;
  if (broken && !r->open_anyway())
    throw Failed(FailureKind::integrity_error, "the artifact content is corrupt",
                 {{"broken", "true"}});
  const auto hash = verified->members.find(member);
  if (hash == verified->members.end() ||
      !stdfs::is_regular_file(stdfs::symlink_status(file))) missing();
  const auto page = fs::read_range_inside(root, file, offset, limit);
  if (!page) missing();
  if (offset > page->size)
    throw Failed(FailureKind::invalid_range, "offset is past the end");
  if (artifact_stamp(root) != verified->stamp)
    throw Failed(FailureKind::integrity_error, "artifact changed during read");
  reply(req,
        wire::file_page(req.request_id, stdfs::path(member).filename().string(),
                        page->bytes, offset, page->size, hash->second.hash, broken));
}

void Service::card_view_read(RequestIn& req) {
  const auto* r = project_request(req)->value_as_CardViewReadRequest();
  const auto session = view_uuid(*r->session());
  std::shared_ptr<const ViewBlob> blob;
  std::string name;
  {
    std::lock_guard lock(subs_mu_);
    const auto* view = presented_view(req, session);
    if (!view) throw Failed(FailureKind::not_found, "unknown view session");
    blob = view->blob;
    name = view->key->first.name;
  }
  const auto offset = r->offset().value_or(0);
  const auto bytes = blob->read(offset, content_limit(r->limit_bytes()));
  reply(req, wire::file_page(req.request_id, name, bytes, offset, blob->size,
                             blob->path));
}

void Service::log_range(RequestIn& req) {
  const auto* r = project_request(req)->value_as_LogRangeRequest();
  require_run_id(*r->run_id(), "run_id");
  std::string run_id = r->run_id()->str();
  std::optional<CardPath> card;
  if (r->card()) card = wire::card_arg(r->card());
  std::optional<uint64_t> inv;
  if (r->invocation()) {
    if (!card)
      throw Failed(FailureKind::invalid_request, "invocation requires card");
    inv = *r->invocation();
  }
  auto stream = r->stream();
  if (stream != LogStream::output && stream != LogStream::journal &&
      stream != LogStream::build)
    throw Failed(FailureKind::invalid_request,
                 "stream must be output, build or journal");
  bool tail = r->tail().value_or(false);
  uint64_t offset = r->offset().value_or(0);
  const auto before = r->before();
  if (before && (tail || offset != 0))
    throw Failed(FailureKind::invalid_request,
                 "before cannot be combined with tail or offset");
  if (tail && offset != 0)
    throw Failed(FailureKind::invalid_request,
                 "tail and offset cannot be combined");
  uint32_t limit = r->limit_bytes().value_or(65536);
  if (limit < protocol::kMinLogRangeBytes ||
      limit > protocol::kMaxLogRangeBytes)
    throw Failed(FailureKind::invalid_request,
                 "limit_bytes must be " +
                     std::to_string(protocol::kMinLogRangeBytes) + ".." +
                     std::to_string(protocol::kMaxLogRangeBytes));
  if (r->terminal_since() && (!r->terminal() || tail || before))
    throw Failed(FailureKind::invalid_request,
                 "terminal_since requires a forward terminal read");
  const auto read = [&](sql::Db& db) {
    return History::read_log(db, run_id, card, inv, stream, offset, tail,
                             limit, before, r->terminal(), r->terminal_since());
  };
  auto slice = r->live() && stream == LogStream::output
      ? scheduler_->live_log(run_id, read)
      : history_->read([&](sql::Db& db) {
    if (!History::run(db, run_id))
      throw Failed(FailureKind::not_found, "unknown run", {{"run_id", run_id}});
    return read(db);
  });
  FBB b(slice.text.size() + 512);
  auto t = b.CreateString(slice.text);
  R::LogSliceBuilder lb(b);
  lb.add_text(t);
  lb.add_offset(slice.offset);
  lb.add_next_offset(slice.next_offset);
  lb.add_size_bytes(slice.size);
  lb.add_line_number(slice.line_number);
  lb.add_starts_line(slice.starts_line);
  if (slice.raw_size) lb.add_raw_size_bytes(*slice.raw_size);
  lb.add_reset(slice.reset);
  lb.add_exists(slice.exists);
  lb.add_truncated(slice.truncated);
  if (slice.log_truncated_at_bytes)
    lb.add_log_truncated_at_bytes(*slice.log_truncated_at_bytes);
  auto off = lb.Finish();
  reply(req,
        wire::reply(b, req.request_id, R::ReplyPayload::LogSlice, off.Union()));
}

}  // namespace tsugumi
