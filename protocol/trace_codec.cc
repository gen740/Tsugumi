#include "tsugumi/protocol/trace_codec.hh"

#include <flatbuffers/idl.h>
#include <flatbuffers/reflection.h>

#include <array>
#include <cstring>

#include "tsugumi/protocol/agent_generated.h"
#include "tsugumi/protocol/host_generated.h"
#include "tsugumi/protocol/local_worker_generated.h"
#include "tsugumi/protocol/remote_worker_generated.h"
#include "tsugumi/protocol/vm_host_generated.h"
#include "tsugumi/protocol/worker_generated.h"

#define SCHEMA(symbol)                 \
  extern const unsigned char symbol[]; \
  extern const unsigned long symbol##_size
SCHEMA(tsugumi_rpc_bfbs);
SCHEMA(tsugumi_host_bfbs);
SCHEMA(tsugumi_agent_bfbs);
SCHEMA(tsugumi_worker_bfbs);
SCHEMA(tsugumi_local_worker_bfbs);
SCHEMA(tsugumi_remote_worker_bfbs);
SCHEMA(tsugumi_vm_host_bfbs);
#undef SCHEMA

namespace tsugumi::trace {
namespace {
namespace A = Tsugumi::Agent;
namespace D = Tsugumi::Data;
namespace H = Tsugumi::Host;
namespace L = Tsugumi::LocalWorker;
namespace R = Tsugumi::RPC;
namespace V = Tsugumi::VMHost;
namespace W = Tsugumi::Worker;
namespace X = Tsugumi::RemoteWorker;

auto RequestId(uint64_t id) -> std::optional<uint64_t> {
  if (id) return id;
  return std::nullopt;
}

template <class Reply>
auto Failure(const Reply& reply) -> std::string_view {
  if (const auto* error = reply.value_as_Failure()) {
    if constexpr (requires { error->kind(); }) {
      return D::EnumNameFailureKind(error->kind());
    } else if constexpr (requires { error->code(); }) {
      // Service and VM helper failure codes; found by argument lookup.
      if (static_cast<int>(error->code()) == 0) return "failure";
      return EnumNameFailureCode(error->code());
    } else {
      return "failure";
    }
  }
  return {};
}

template <class Message, class RequestName, class ReplyName>
auto Envelope(const Message* message, std::optional<uint64_t> id,
              RequestName request_name, ReplyName reply_name) -> Metadata {
  if (const auto* request = message->payload_as_Request())
    return {Direction::Request, request_name(request->value_type()), id};
  if (const auto* reply = message->payload_as_Reply())
    return {Direction::Reply, reply_name(reply->value_type()), id,
            Failure(*reply)};
  return {};
}

auto Describe(std::string_view bytes, bool outgoing) -> Metadata {
  if (bytes.size() < 8) return {};
  const auto* data = bytes.data();
  if (R::MessageBufferHasIdentifier(data)) {
    const auto* message = R::GetMessage(data);
    if (const auto* note = message->payload_as_Notification()) {
      if (note->value_as_TraceChanged()) return {};
      return {Direction::Notification,
              R::EnumNameNotificationPayload(note->value_type())};
    }
    return Envelope(message, message->request_id(), R::EnumNameRequestPayload,
                    R::EnumNameReplyPayload);
  }
  if (H::MessageBufferHasIdentifier(data)) {
    const auto* message = H::GetMessage(data);
    if (const auto* event = message->payload_as_Event()) {
      if (event->value_as_TraceChanged()) return {};
      return {Direction::Event, H::EnumNameEventPayload(event->value_type())};
    }
    return Envelope(message, RequestId(message->request_id()),
                    H::EnumNameRequestPayload, H::EnumNameReplyPayload);
  }
  if (A::MessageBufferHasIdentifier(data)) {
    const auto* message = A::GetMessage(data);
    return Envelope(message, RequestId(message->request_id()),
                    A::EnumNameRequestPayload, A::EnumNameReplyPayload);
  }
  if (V::MessageBufferHasIdentifier(data)) {
    const auto* message = V::GetMessage(data);
    if (const auto* event = message->payload_as_Event())
      return {Direction::Event, V::EnumNameEventPayload(event->value_type())};
    return Envelope(message, RequestId(message->request_id()),
                    V::EnumNameRequestPayload, V::EnumNameReplyPayload);
  }
  if (W::WorkerMessageBufferHasIdentifier(data)) {
    const auto* message = W::GetWorkerMessage(data);
    const auto tag = message->value_type();
    const auto direction =
        tag == W::WorkerPayload::WorkerCall      ? Direction::Request
        : tag == W::WorkerPayload::WorkerDisplay ? Direction::Event
        : tag == W::WorkerPayload::WorkerCancel  ? Direction::Notification
                                                 : Direction::Reply;
    const auto* error = message->value_as_WorkerFailure();
    return {direction, W::EnumNameWorkerPayload(tag), message->call_id(),
            error ? D::EnumNameFailureKind(error->failure()->kind()) : ""};
  }
  if (L::MessageBufferHasIdentifier(data)) {
    const auto* message = L::GetMessage(data);
    return {
        outgoing ? Direction::Request : Direction::Reply,
        L::EnumNameAction(message->action()),
        {},
        message->error() ? D::EnumNameFailureKind(message->error_kind()) : ""};
  }
  if (X::MessageBufferHasIdentifier(data)) {
    const auto* message = X::GetMessage(data);
    if (const auto* broker = message->payload_as_BrokerRequest())
      return {Direction::Request,
              X::EnumNameRequestBody(broker->request()->body_type())};
    if (const auto* request = message->payload_as_Request())
      return {Direction::Request, X::EnumNameRequestBody(request->body_type())};
    if (const auto* reply = message->payload_as_Reply()) {
      const auto* error = reply->body_as_Failure();
      return {Direction::Reply,
              X::EnumNameReplyBody(reply->body_type()),
              {},
              error ? X::EnumNameErrorCode(error->code()) : ""};
    }
  }
  return {};
}

struct Schema {
  const char* identifier;
  const unsigned char* bfbs;
  size_t size;
  bool (*verify)(flatbuffers::Verifier&);
};

const std::array kSchemas{
    Schema{"TSG0", tsugumi_rpc_bfbs, tsugumi_rpc_bfbs_size,
           R::VerifyMessageBuffer},
    Schema{"TSH0", tsugumi_host_bfbs, tsugumi_host_bfbs_size,
           H::VerifyMessageBuffer},
    Schema{"TSA0", tsugumi_agent_bfbs, tsugumi_agent_bfbs_size,
           A::VerifyMessageBuffer},
    Schema{"TSW0", tsugumi_worker_bfbs, tsugumi_worker_bfbs_size,
           W::VerifyWorkerMessageBuffer},
    Schema{"TSL0", tsugumi_local_worker_bfbs, tsugumi_local_worker_bfbs_size,
           L::VerifyMessageBuffer},
    Schema{"TSR0", tsugumi_remote_worker_bfbs, tsugumi_remote_worker_bfbs_size,
           X::VerifyMessageBuffer},
    Schema{"TSV0", tsugumi_vm_host_bfbs, tsugumi_vm_host_bfbs_size,
           V::VerifyMessageBuffer},
};

// Clear annotated strings/byte vectors in a transient buffer before passing
// it to FlatBuffers' text generator. Discovery uses the original verified
// graph, so an aliased field can't disappear from the traversal after a write.
struct SecretField {
  size_t offset;
  size_t size;
};

auto Secrets(const reflection::Schema& schema, const reflection::Object& object,
             const flatbuffers::Table& table, const uint8_t* base,
             std::vector<SecretField>& fields) -> bool {
  namespace F = flatbuffers;
  for (const auto* field : *object.fields()) {
    if (!table.CheckField(field->offset())) continue;
    const auto type = field->type()->base_type();
    const auto index = field->type()->index();
    if (field->attributes() &&
        field->attributes()->LookupByKey("trace_secret")) {
      if (type != reflection::String &&
          (type != reflection::Vector ||
           field->type()->element() != reflection::UByte))
        return false;
      const auto* value = table.GetPointer<const uint8_t*>(field->offset());
      fields.push_back({static_cast<size_t>(value - base),
                        sizeof(F::uoffset_t) +
                            F::ReadScalar<F::uoffset_t>(value) +
                            (type == reflection::String ? 1 : 0)});
    } else if (type == reflection::Obj &&
               !schema.objects()->Get(index)->is_struct()) {
      if (!Secrets(schema, *schema.objects()->Get(index),
                   *F::GetFieldT(table, *field), base, fields))
        return false;
    } else if (type == reflection::Union) {
      const auto* tag = object.fields()->LookupByKey(
          (field->name()->str() + F::UnionTypeFieldSuffix()).c_str());
      const auto* member = schema.enums()->Get(index)->values()->LookupByKey(
          F::GetFieldI<uint8_t>(table, *tag));
      if (!member || !member->union_type() ||
          member->union_type()->base_type() != reflection::Obj)
        return false;
      const auto* child = schema.objects()->Get(member->union_type()->index());
      if (!Secrets(schema, *child, *F::GetFieldT(table, *field), base, fields))
        return false;
    } else if (type == reflection::Vector &&
               field->type()->element() == reflection::Obj &&
               !schema.objects()->Get(index)->is_struct()) {
      const auto* list = F::GetFieldAnyV(table, *field);
      for (size_t i = 0; i < list->size(); ++i)
        if (!Secrets(schema, *schema.objects()->Get(index),
                     *F::GetAnyVectorElemPointer<const F::Table>(list, i), base,
                     fields))
          return false;
    } else if (type == reflection::Vector &&
               field->type()->element() == reflection::Union) {
      // Fail closed until the sanitizer supports vector unions.
      return false;
    }
  }
  return true;
}

auto Decode(std::string_view bytes) -> Content {
  namespace F = flatbuffers;
  for (const auto& spec : kSchemas) {
    if (!F::BufferHasIdentifier(bytes.data(), spec.identifier)) continue;
    const auto& schema = *reflection::GetSchema(spec.bfbs);
    const auto* data = reinterpret_cast<const uint8_t*>(bytes.data());
    // The generated verifier handles sparse union tags in the project
    // protocol. Limit traversal before expanding the graph into JSON.
    auto verify = [&](const uint8_t* frame) {
      F::Verifier::Options limits;
      limits.max_depth = 32;
      limits.max_tables = 512;
      F::Verifier verifier(frame, bytes.size(), limits);
      return spec.verify(verifier);
    };
    if (!verify(data)) break;
    std::vector<SecretField> fields;
    if (!Secrets(schema, *schema.root_table(), *F::GetAnyRoot(data), data,
                 fields))
      return {.bytes = {}, .omission = Omission::secret};
    Content result{.bytes = std::string(bytes)};
    if (!fields.empty()) {
      for (const auto& field : fields) {
        // FlatBuffers stores a uint32 length before the bytes.
        std::memset(result.bytes.data() + field.offset, 0, field.size);
      }
      data = reinterpret_cast<const uint8_t*>(result.bytes.data());
      if (!verify(data)) return {.bytes = {}, .omission = Omission::secret};
      result.omission = Omission::redacted;
    }
    return result;
  }
  return {.bytes = {}, .omission = Omission::decode};
}
}  // namespace

auto Render(std::string_view frame) -> std::optional<std::string> {
  namespace F = flatbuffers;
  for (const auto& spec : kSchemas) {
    if (frame.size() < 8 ||
        !F::BufferHasIdentifier(frame.data(), spec.identifier))
      continue;
    // A captured frame is aligned only when the reader copied it so.
    const std::string aligned(frame);
    F::Verifier::Options limits;
    limits.max_depth = 32;
    limits.max_tables = 512;
    limits.check_alignment = false;
    F::Verifier verifier(reinterpret_cast<const uint8_t*>(aligned.data()),
                         aligned.size(), limits);
    if (!spec.verify(verifier)) return std::nullopt;
    F::IDLOptions options;
    options.strict_json = true;
    options.natural_utf8 = true;
    F::Parser parser(options);
    std::string text;
    if (!parser.Deserialize(spec.bfbs, spec.size) ||
        F::GenerateText(parser, aligned.data(), &text))
      return std::nullopt;
    return text;
  }
  return std::nullopt;
}

constinit const Codec kFlatBufferCodec{Describe, Decode};

auto ClientName(Tsugumi::Trace::Client client) -> const char* {
  using C = Tsugumi::Trace::Client;
  switch (client) {
    case C::MacOS:
      return "macOS app";
    case C::Web:
      return "Web client";
    case C::Host:
      return "hostd";
    case C::Trace:
      return "RPC trace";
    default:
      return nullptr;
  }
}

auto ToWire(Snapshot snapshot) -> Tsugumi::Trace::SnapshotT {
  namespace T = Tsugumi::Trace;
  T::SnapshotT result;
  result.mode = static_cast<T::Mode>(snapshot.mode);
  result.first_sequence = snapshot.first_sequence;
  result.cleared_through = snapshot.cleared_through;
  result.evicted_through = snapshot.evicted_through;
  for (auto& entry : snapshot.entries) {
    auto value = std::make_unique<T::EntryT>();
    value->sequence = entry.sequence;
    value->unix_micros = entry.unix_micros;
    value->from = entry.from;
    value->to = entry.to;
    value->direction = static_cast<T::Direction>(entry.direction);
    value->message_type = std::move(entry.type);
    value->request_id = entry.request_id;
    value->bytes = entry.bytes;
    value->elapsed_micros = entry.elapsed_micros;
    value->failure = std::move(entry.failure);
    value->content.assign(entry.content.bytes.begin(),
                          entry.content.bytes.end());
    value->content_omission =
        static_cast<T::ContentOmission>(entry.content.omission);
    result.entries.push_back(std::move(value));
  }
  return result;
}

}  // namespace tsugumi::trace
