#include "wire.hh"
#include "server.hh"

#include <flatbuffers/reflection.h>

#include <algorithm>
#include <cmath>

extern const unsigned char tsugumi_rpc_bfbs[];
extern const unsigned long tsugumi_rpc_bfbs_size;

namespace tsugumi {
namespace wire {

static Note run_event_note(std::string run_id, auto body) {
  Note n;
  n.kind = Note::Kind::Run;
  n.approx_bytes = 512;
  n.build = std::make_shared<const Note::Build>(
      [run_id = std::move(run_id), body = std::move(body)](FBB& b) {
        const auto run = b.CreateString(run_id);
        auto [type, value] = body(b, run);
        auto ev = R::CreateRunEvent(b, run, type, value);
        return std::make_pair(R::NotificationPayload::RunEvent, ev.Union());
      });
  return n;
}

Note status_note(const RunStatusData& s, bool accepted) {
  return run_event_note(*s.run_id, [s, accepted](FBB& b, auto) {
    auto st = run_status(b, s);
    if (accepted)
      return std::make_pair(R::RunEventValue::RunAcceptedEvent,
                            R::CreateRunAcceptedEvent(b, st).Union());
    return std::make_pair(R::RunEventValue::RunStatusChanged,
                          R::CreateRunStatusChanged(b, st).Union());
  });
}

Note card_note(InvocationSummaryData s) {
  bool final = s.state == CardState::succeeded ||
               s.state == CardState::failed ||
               s.state == CardState::cancelled ||
               s.state == CardState::skipped || s.state == CardState::blocked;
  auto id = std::move(s.run_id);
  std::string key;
  // Progress may be collapsed to its latest state. Never collapse final states.
  if (!final)
    key = "card|" + id + "|" + path_key(s.card) + "|" +
          std::to_string(s.invocation);
  Note n = run_event_note(std::move(id), [s = std::move(s)](FBB& b, auto run) {
    auto inv = invocation(b, s, run);
    return std::make_pair(R::RunEventValue::RunCardChanged,
                          R::CreateRunCardChanged(b, inv).Union());
  });
  n.coalesce_key = std::move(key);
  return n;
}

Note timeline_note(const std::string& run_id, const CardPath& card,
                   uint64_t inv, Phase phase, uint32_t lane, int64_t start,
                   std::optional<int64_t> end) {
  Note n = run_event_note(run_id, [=](FBB& b, auto) {
    auto cp = path(b, card);
    R::RunTimelineBuilder tb(b);
    tb.add_card(cp);
    tb.add_invocation(inv);
    tb.add_phase(phase);
    tb.add_lane(lane);
    tb.add_start(start);
    if (end) tb.add_end(*end);
    return std::make_pair(R::RunEventValue::RunTimeline, tb.Finish().Union());
  });
  n.coalesce_key = "timeline|" + run_id + "|" + path_key(card) + "|" +
                   std::to_string(int(phase));
  return n;
}

Note checkpoint_note(const CheckpointData& c) {
  return run_event_note(c.run_id, [c](FBB& b, auto) {
    const auto reached = checkpoint(b, c);
    return std::make_pair(R::RunEventValue::RunCheckpointReached,
                          R::CreateRunCheckpointReached(b, reached).Union());
  });
}

Note finished_note(const RunSummaryData& s) {
  return run_event_note(*s.status.run_id, [s](FBB& b, auto) {
    auto sum = run_summary(b, s);
    return std::make_pair(R::RunEventValue::RunFinished,
                          R::CreateRunFinished(b, sum).Union());
  });
}

Note log_note(const LogEnd& e) {
  Note n;
  n.kind = Note::Kind::Log;
  n.coalesce_key = "log|" + e.run_id + "|" + (e.card ? path_key(*e.card) : "") +
                   "|" + (e.invocation ? std::to_string(*e.invocation) : "") +
                   "|" + std::to_string(int(e.stream)) +
                   (e.live ? "|live" : "");
  n.approx_bytes = 256;
  n.build = std::make_shared<const Note::Build>([e](FBB& b) {
    auto run = b.CreateString(e.run_id);
    auto card = e.card ? path(b, *e.card) : flatbuffers::Offset<D::CardPath>();
    R::LogAvailableBuilder lb(b);
    lb.add_run_id(run);
    if (e.card) lb.add_card(card);
    if (e.invocation) lb.add_invocation(*e.invocation);
    lb.add_stream(e.stream);
    lb.add_live(e.live);
    if (e.end_offset) lb.add_end_offset(*e.end_offset);
    return std::make_pair(R::NotificationPayload::LogAvailable,
                          lb.Finish().Union());
  });
  return n;
}

Note batch_note(const RunBatchData& batch) {
  return run_event_note(batch.run_id, [batch](FBB& b, auto) {
    const auto data = run_batch(b, batch);
    return std::make_pair(R::RunEventValue::RunBatchChanged,
                          R::CreateRunBatchChanged(b, data).Union());
  });
}

auto run_receipt(const std::string& op_id, const RunStatusData& status)
    -> std::string {
  FBB b;
  const auto operation = b.CreateString(op_id);
  const auto accepted =
      R::CreateRunAccepted(b, operation, run_status(b, status), false);
  b.Finish(R::CreateOperationReceipt(b, operation, R::ReceiptValue::RunAccepted,
                                     accepted.Union()));
  return {reinterpret_cast<const char*>(b.GetBufferPointer()), b.GetSize()};
}

CardPath card_arg(const D::CardPath* p, const char* field) {
  if (!p)
    throw Failed(FailureKind::invalid_request,
                 std::string(field) + " is required");
  auto out = path(p);
  if (out.empty())
    throw Failed(FailureKind::invalid_request,
                 std::string(field) + " must not be empty");
  for (const auto& s : out)
    if (!valid_name(s))
      throw Failed(
          FailureKind::invalid_request,
          std::string(field) + " has an invalid segment \"" + s + "\"");
  return out;
}

Off<D::Diagnostic> diagnostic(FBB& b, const Diag& d) {
  auto msg = b.CreateString(d.message);
  auto card = d.card ? path(b, *d.card) : Off<D::CardPath>();
  auto p = d.path ? b.CreateString(*d.path) : Off<flatbuffers::String>();
  D::DiagnosticBuilder db(b);
  db.add_severity(d.error ? D::Severity::error : D::Severity::warning);
  db.add_code(d.code);
  db.add_message(msg);
  if (d.card) db.add_card(card);
  if (d.path) db.add_path(p);
  if (d.offset) db.add_offset(*d.offset);
  return db.Finish();
}

Off<flatbuffers::Vector<Off<D::Diagnostic>>> diagnostics(
    FBB& b, const std::vector<Diag>& d) {
  std::vector<Off<D::Diagnostic>> v;
  v.reserve(d.size());
  for (const auto& x : d) v.push_back(diagnostic(b, x));
  return b.CreateVector(v);
}

auto resolved_port(FBB& b, const types::PortType& port) -> Off<D::Port> {
  const auto name = b.CreateString(port.name);
  Off<flatbuffers::Vector<uint8_t>> bfbs;
  Off<flatbuffers::String> root;
  if (port.type) {
    bfbs = b.CreateVector(
        reinterpret_cast<const uint8_t*>(port.type->bfbs.data()),
        port.type->bfbs.size());
    root = b.CreateString(port.type->root_type);
  }
  auto members = port.merge_member_types.empty()
                     ? Off<flatbuffers::Vector<Off<flatbuffers::String>>>()
                     : b.CreateVectorOfStrings(port.merge_member_types);
  return D::CreatePort(b, name, bfbs, root, members);
}

Off<R::ResolvedCard> resolved(FBB& b, const Node& n) {
  std::vector<Off<D::Port>> ins;
  std::vector<Off<D::Port>> outs;
  for (const auto& p : n.inputs) ins.push_back(resolved_port(b, p));
  for (const auto& p : n.outputs) outs.push_back(resolved_port(b, p));
  auto diags = n.diags;
  diags.insert(diags.end(), n.exec_diags.begin(), n.exec_diags.end());
  for (auto& d : diags)
    if (!d.card) d.card = n.path;
  std::vector<Off<R::CardNixReference>> refs;
  for (const auto& ref : n.nix_references)
    refs.push_back(R::CreateCardNixReference(
        b, path(b, ref.target), b.CreateString(ref.name)));
  std::vector<Off<R::CardParameter>> parameters;
  for (const auto& param : n.settings.params)
    parameters.push_back(R::CardParameter::Pack(b, &param.parameter));
  return R::CreateResolvedCard(
      b, path(b, n.path), b.CreateVector(ins), b.CreateVector(outs),
      diagnostics(b, diags), b.CreateVector(refs), b.CreateVector(parameters));
}

Off<flatbuffers::Vector<Off<R::ResolvedCard>>> resolution(FBB& b,
                                                          const Resolution& r) {
  std::vector<Off<R::ResolvedCard>> v;
  v.reserve(r.nodes.size());
  for (const auto& n : r.nodes) v.push_back(resolved(b, n));
  return b.CreateVector(v);
}

Off<R::SourceInfo> source_info(FBB& b, const std::string& p, D::SourceKind kind,
                               bool exists,
                               const std::optional<std::string>& hash,
                               std::optional<uint64_t> size,
                               const std::string* document) {
  auto ps = b.CreateString(p);
  auto hs = hash ? b.CreateString(*hash) : Off<flatbuffers::String>();
  const auto bytes =
      document ? b.CreateVector(
                     reinterpret_cast<const uint8_t*>(document->data()),
                     document->size())
               : Off<flatbuffers::Vector<uint8_t>>();
  R::SourceInfoBuilder sb(b);
  sb.add_path(ps);
  sb.add_kind(kind);
  sb.add_exists(exists);
  if (hash) sb.add_hash(hs);
  if (size) sb.add_size_bytes(*size);
  if (document) sb.add_document(bytes);
  return sb.Finish();
}

namespace {
// Copy the table as stored. Unpacking to the native object API would collapse
// absent and explicitly empty document vectors, changing the editor's file.
template <class T>
auto copy_document(FBB& b, const char* name, const T& table) -> Off<T> {
  return Off<T>(copy_table(b, name, reinterpret_cast<const flatbuffers::Table*>(&table)).o);
}
}  // namespace

auto project(FBB& b, const Document& doc) -> Off<Tsugumi::Document::Project> {
  return copy_document(b, "Tsugumi.Document.Project", doc.project());
}

Off<R::Definition> definition(FBB& b, const std::string& id,
                              const DefinitionDoc& d) {
  namespace Doc = Tsugumi::Document;
  Off<Doc::Comments> comments;
  if (d.comments_json) {
    comments = copy_document(b, "Tsugumi.Document.Comments",
                             document_text::root<Doc::Comments>(d.comments_buffer));
  }
  return R::CreateDefinition(b, b.CreateString(id),
      copy_document(b, "Tsugumi.Document.Card", d.card()),
      d.readme ? b.CreateString(*d.readme) : Off<flatbuffers::String>(), comments);
}

Off<R::RunStatus> run_status(FBB& b, const RunStatusData& s,
                             const std::vector<InvocationSummaryData>& active) {
  const auto now = now_ms();
  const auto since = [&](int64_t t) {
    return static_cast<uint64_t>(std::max<int64_t>(0, now - t));
  };
  std::vector<Off<R::ActiveInvocation>> cards;
  cards.reserve(active.size());
  for (const auto& inv : active) {
    std::vector<Off<R::BuildActivity>> building;
    building.reserve(inv.building.size());
    for (const auto& a : inv.building)
      building.push_back(R::CreateBuildActivity(b, b.CreateString(a.derivation),
                                                since(a.start)));
    auto bv = b.CreateVector(building);
    auto card = path(b, inv.card);
    const auto detail = inv.execution_activity_detail.empty()
                            ? Off<flatbuffers::String>()
                            : b.CreateString(inv.execution_activity_detail);
    R::ActiveInvocationBuilder ab(b);
    ab.add_card(card);
    ab.add_invocation(inv.invocation);
    if (!inv.stages.empty()) ab.add_stage(inv.stages.back().phase);
    ab.add_building(bv);
    ab.add_execution_activity(inv.execution_activity);
    if (!detail.IsNull()) ab.add_execution_activity_detail(detail);
    if (inv.cpu_ms) ab.add_cpu_ms(*inv.cpu_ms);
    cards.push_back(ab.Finish());
  }
  auto av = active.empty()
                ? Off<flatbuffers::Vector<Off<R::ActiveInvocation>>>()
                : b.CreateVector(cards);
  auto id = s.run_id ? b.CreateString(*s.run_id) : Off<flatbuffers::String>();
  auto f = s.failure ? failure(b, *s.failure) : Off<D::Failure>();
  auto commit =
      s.commit ? b.CreateString(*s.commit) : Off<flatbuffers::String>();
  R::RunStatusBuilder rb(b);
  if (s.run_id) rb.add_run_id(id);
  rb.add_state(s.state);
  if (s.rev) rb.add_rev(*s.rev);
  if (s.execution_rev) rb.add_execution_rev(*s.execution_rev);
  if (s.accepted_at) rb.add_accepted_at(*s.accepted_at);
  if (s.started_at) rb.add_started_at(*s.started_at);
  if (s.ended_at) rb.add_ended_at(*s.ended_at);
  if (s.failure) rb.add_failure(f);
  if (s.commit) rb.add_commit(commit);
  rb.add_partial_run(s.partial_run);
  rb.add_uses_partial_result(s.uses_partial_result);
  if (!active.empty()) rb.add_active(av);
  return rb.Finish();
}

Off<R::RunSummary> run_summary(FBB& b, const RunSummaryData& s) {
  auto st = run_status(b, s.status);
  auto t = path(b, s.target);
  R::RunSummaryBuilder rb(b);
  rb.add_status(st);
  rb.add_target(t);
  rb.add_propagate(s.propagate);
  return rb.Finish();
}

auto checkpoint(FBB& b, const CheckpointData& c) -> Off<R::CheckpointReached> {
  const auto card = path(b, c.card);
  const auto title = b.CreateString(c.title);
  const auto body = b.CreateString(c.body);
  const auto sound = b.CreateString(c.sound);
  return R::CreateCheckpointReached(b, card, c.invocation, c.reached_at, title,
                                    body, sound);
}

Off<R::InvocationSummary> invocation(FBB& b, const InvocationSummaryData& s,
                                     Off<flatbuffers::String> run) {
  if (run.IsNull()) run = b.CreateString(s.run_id);
  auto card = path(b, s.card);
  auto f = s.failure ? failure(b, *s.failure) : Off<D::Failure>();
  std::vector<Off<R::WaitingInput>> waits;
  waits.reserve(s.waiting.size());
  for (const auto& w : s.waiting) {
    std::vector<Off<R::UpstreamPort>> ups;
    ups.reserve(w.upstream.size());
    for (const auto& u : w.upstream)
      ups.push_back(
          R::CreateUpstreamPort(b, path(b, u.card), b.CreateString(u.port)));
    waits.push_back(
        R::CreateWaitingInput(b, b.CreateString(w.port), b.CreateVector(ups)));
  }
  auto wv = b.CreateVector(waits);
  std::vector<Off<R::StageTime>> stages;
  stages.reserve(s.stages.size());
  for (const auto& st : s.stages) {
    R::StageTimeBuilder sb(b);
    sb.add_phase(st.phase);
    sb.add_outcome(st.outcome);
    sb.add_start(st.start);
    if (st.end) sb.add_end(*st.end);
    stages.push_back(sb.Finish());
  }
  auto sv = b.CreateVector(stages);
  auto ov = b.CreateVectorOfStrings(s.outputs_sent.begin(), s.outputs_sent.end());
  const auto inputs = b.CreateVectorOfStrings(s.recorded_inputs.begin(),
                                              s.recorded_inputs.end());
  const auto outputs = b.CreateVectorOfStrings(s.recorded_outputs.begin(),
                                               s.recorded_outputs.end());
  auto execution = s.execution_service.empty()
                       ? Off<flatbuffers::String>()
                       : b.CreateString(s.execution_service);
  auto job = s.execution_job_id.empty() ? Off<flatbuffers::String>()
                                        : b.CreateString(s.execution_job_id);
  auto label = s.implementation_label.empty()
                   ? Off<flatbuffers::String>()
                   : b.CreateString(s.implementation_label);
  auto transfer_name = b.CreateString(s.transfer_name);
  auto secrets = s.secrets.empty()
                     ? Off<flatbuffers::Vector<Off<flatbuffers::String>>>()
                     : b.CreateVectorOfStrings(s.secrets.begin(), s.secrets.end());
  const auto activity_detail =
      s.execution_activity_detail.empty()
          ? Off<flatbuffers::String>()
          : b.CreateString(s.execution_activity_detail);
  const auto reused = s.reused_run.empty() ? Off<flatbuffers::String>()
                                           : b.CreateString(s.reused_run);
  R::InvocationSummaryBuilder ib(b);
  ib.add_reused_run(reused);
  ib.add_reused_invocation(s.reused_invocation);
  ib.add_transfer_name(transfer_name);
  ib.add_transfer_direction(s.transfer_direction);
  ib.add_transfer_done(s.transfer_done);
  ib.add_transfer_total(s.transfer_total);
  if (s.log_truncated_at_bytes)
    ib.add_log_truncated_at_bytes(*s.log_truncated_at_bytes);
  ib.add_run_id(run);
  ib.add_card(card);
  ib.add_invocation(s.invocation);
  ib.add_state(s.state);
  if (s.started_at) ib.add_started_at(*s.started_at);
  if (s.ended_at) ib.add_ended_at(*s.ended_at);
  if (s.duration_ms) ib.add_duration_ms(*s.duration_ms);
  if (s.failure) ib.add_failure(f);
  ib.add_waiting_inputs(wv);
  if (s.build_cached) ib.add_build_cached(*s.build_cached);
  ib.add_stages(sv);
  ib.add_outputs_sent(ov);
  ib.add_recorded_inputs(inputs);
  ib.add_recorded_outputs(outputs);
  if (s.ready_at) ib.add_ready_at(*s.ready_at);
  if (!execution.IsNull()) ib.add_execution_service(execution);
  if (!job.IsNull()) ib.add_execution_job_id(job);
  if (s.execution_state) ib.add_execution_state(*s.execution_state);
  ib.add_execution_activity(s.execution_activity);
  ib.add_execution_last_activity(s.execution_last_activity);
  if (!activity_detail.IsNull())
    ib.add_execution_activity_detail(activity_detail);
  if (s.cpu_ms) ib.add_cpu_ms(*s.cpu_ms);
  if (s.last_output_at) ib.add_last_output_at(*s.last_output_at);
  if (s.batch_activation) ib.add_batch_activation(*s.batch_activation);
  if (s.batch_index) ib.add_batch_index(*s.batch_index);
  if (s.batch_size) ib.add_batch_size(*s.batch_size);
  if (s.implementation_index)
    ib.add_implementation_index(*s.implementation_index);
  if (!label.IsNull()) ib.add_implementation_label(label);
  if (!secrets.IsNull()) ib.add_secrets(secrets);
  return ib.Finish();
}

auto run_batch(FBB& b, const RunBatchData& batch) -> Off<R::RunBatch> {
  std::vector<Off<R::RunBatchOutput>> outputs;
  outputs.reserve(batch.outputs.size());
  for (const auto& output : batch.outputs)
    outputs.push_back(R::CreateRunBatchOutput(
        b, b.CreateString(output.port), output.count, output.execution_list));
  return R::CreateRunBatch(b, path(b, batch.card), batch.activation,
                           batch.invocation_count, batch.execution_list,
                           batch.complete, batch.failed,
                           b.CreateVector(outputs));
}

auto invocation_page(uint64_t request_id,
                     const std::vector<InvocationSummaryData>& rows,
                     const std::vector<RunBatchData>& batches,
                     const std::string& cursor) -> std::string {
  FBB b;
  // A page belongs to one run. Encode its ID once for all records.
  std::vector<Off<R::InvocationSummary>> records;
  if (!rows.empty()) {
    const auto run = b.CreateString(rows.front().run_id);
    records.reserve(rows.size());
    for (const auto& row : rows) records.push_back(invocation(b, row, run));
  }
  std::vector<Off<R::RunBatch>> groups;
  groups.reserve(batches.size());
  for (const auto& batch : batches) groups.push_back(run_batch(b, batch));
  const auto next =
      cursor.empty() ? Off<flatbuffers::String>() : b.CreateString(cursor);
  const auto page = R::CreateInvocationPage(b, b.CreateVector(records), next,
                                            b.CreateVector(groups));
  return reply(b, request_id, R::ReplyPayload::InvocationPage, page.Union());
}

auto finish_reply(FBB& b, uint64_t request_id, R::ReplyPayload type,
                  Off<void> value) -> void {
  auto r = R::CreateReply(b, type, value);
  R::MessageBuilder mb(b);
  mb.add_request_id(request_id);
  mb.add_payload_type(R::Payload::Reply);
  mb.add_payload(r.Union());
  R::FinishMessageBuffer(b, mb.Finish());
}

std::string reply(FBB& b, uint64_t request_id, R::ReplyPayload type,
                  Off<void> value) {
  finish_reply(b, request_id, type, value);
  return std::string(reinterpret_cast<const char*>(b.GetBufferPointer()),
                     b.GetSize());
}

std::string file_page(uint64_t request_id, const std::string& name,
                      std::string_view slice, uint64_t offset, uint64_t total,
                      const std::string& hash, std::optional<bool> broken) {
  FBB b(slice.size() + 1024);
  auto nm = b.CreateString(name);
  auto h = b.CreateString(hash);
  auto bytes = b.CreateVector(reinterpret_cast<const uint8_t*>(slice.data()),
                              slice.size());
  R::FileContentBuilder fb(b);
  fb.add_name(nm);
  fb.add_hash(h);
  fb.add_size_bytes(total);
  fb.add_offset(offset);
  fb.add_next_offset(offset + slice.size());
  fb.add_bytes(bytes);
  fb.add_eof(offset + slice.size() == total);
  if (broken) fb.add_broken(*broken);
  auto off = fb.Finish();
  return reply(b, request_id, R::ReplyPayload::FileContent, off.Union());
}

std::string_view page_of(std::string_view data, uint64_t offset,
                         uint64_t limit) {
  if (offset > data.size())
    throw Failed(FailureKind::invalid_range, "offset is past the end");
  return data.substr(offset, std::min<uint64_t>(limit, data.size() - offset));
}

std::string failure_reply(uint64_t request_id, const FailureData& f) {
  FBB b;
  auto off = failure(b, f);
  return reply(b, request_id, R::ReplyPayload::Failure, off.Union());
}

Off<void> copy_table(FBB& b, const char* type_name,
                     const flatbuffers::Table* table) {
  const auto* schema = reflection::GetSchema(tsugumi_rpc_bfbs);
  const auto* obj = schema->objects()->LookupByKey(type_name);
  if (!obj)
    throw std::logic_error(std::string("unknown schema type ") + type_name);
  return flatbuffers::CopyTable(b, *schema, *obj, *table).o;
}

}  // namespace wire
}  // namespace tsugumi
