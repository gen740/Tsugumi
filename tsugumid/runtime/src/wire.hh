// FlatBuffers encoding/decoding between native data and the RPC schema.
#pragma once

#include <flatbuffers/flatbuffers.h>

#include <string>

#include "model.hh"
#include "tsugumi/document/graph.hh"
#include "tsugumi/protocol/tsugumi_generated.h"
#include "tsugumi/workerd/value_wire.hh"

namespace tsugumi {
struct Note;
}

namespace tsugumi::wire {

Note status_note(const RunStatusData& status, bool accepted);
Note card_note(InvocationSummaryData summary);
Note batch_note(const RunBatchData& batch);
Note checkpoint_note(const CheckpointData& checkpoint);
Note finished_note(const RunSummaryData& summary);
Note log_note(const LogEnd& end);
Note timeline_note(const std::string& run_id, const CardPath& card,
                   uint64_t invocation, Phase phase, uint32_t lane,
                   int64_t start, std::optional<int64_t> end);
auto run_receipt(const std::string& op_id, const RunStatusData& status)
    -> std::string;

namespace R = Tsugumi::RPC;
// Validates a CardPath from the wire: non-empty, valid ids. Throws Failed.
CardPath card_arg(const D::CardPath* p, const char* field = "card");

Off<D::Diagnostic> diagnostic(FBB& b, const Diag& d);
Off<flatbuffers::Vector<Off<D::Diagnostic>>> diagnostics(
    FBB& b, const std::vector<Diag>& d);
auto resolved_port(FBB& b, const types::PortType& port) -> Off<D::Port>;
Off<R::ResolvedCard> resolved(FBB& b, const Node& n);
Off<flatbuffers::Vector<Off<R::ResolvedCard>>> resolution(FBB& b,
                                                          const Resolution& r);
Off<R::SourceInfo> source_info(FBB& b, const std::string& path,
                               D::SourceKind kind, bool exists,
                               const std::optional<std::string>& hash,
                               std::optional<uint64_t> size,
                               const std::string* document = nullptr);
auto project(FBB& b, const Document& doc) -> Off<Tsugumi::Document::Project>;
Off<R::Definition> definition(FBB& b, const std::string& id,
                              const DefinitionDoc& d);
Off<R::RunStatus> run_status(
    FBB& b, const RunStatusData& s,
    const std::vector<InvocationSummaryData>& active = {});
Off<R::RunSummary> run_summary(FBB& b, const RunSummaryData& s);
Off<R::InvocationSummary> invocation(FBB& b, const InvocationSummaryData& s,
                                     Off<flatbuffers::String> run = {});
auto invocation_page(uint64_t request_id,
                     const std::vector<InvocationSummaryData>& rows,
                     const std::vector<RunBatchData>& batches,
                     const std::string& cursor = {}) -> std::string;
auto run_batch(FBB& b, const RunBatchData& batch) -> Off<R::RunBatch>;
auto checkpoint(FBB& b, const CheckpointData& c) -> Off<R::CheckpointReached>;
// Finishes a reply Message.
auto finish_reply(FBB& b, uint64_t request_id, R::ReplyPayload type,
                  Off<void> value) -> void;
std::string reply(FBB& b, uint64_t request_id, R::ReplyPayload type,
                  Off<void> value);
std::string failure_reply(uint64_t request_id, const FailureData& f);
// One page of a file or value: `slice` is the bytes from `offset` of
// `total`, and `hash` the SHA-256 of all of it (computed once by the caller).
std::string file_page(uint64_t request_id, const std::string& name,
                      std::string_view slice, uint64_t offset, uint64_t total,
                      const std::string& hash, std::optional<bool> broken = {});
// The page [offset, offset + limit) of `data` held in memory.
std::string_view page_of(std::string_view data, uint64_t offset,
                         uint64_t limit);

// Reflection based deep copy of a table of the RPC schema into `b`.
Off<void> copy_table(FBB& b, const char* type_name,
                     const flatbuffers::Table* table);

}  // namespace tsugumi::wire
