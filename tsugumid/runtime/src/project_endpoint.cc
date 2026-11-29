#include "server.hh"

#include "tsugumi/protocol/trace_codec.hh"
#include "tsugumi/workerd/frame.hh"
#include "tsugumi/workerd/value_wire.hh"
namespace tsugumi {
auto ProjectEndpoint(ServerOptions& options) -> void {
  namespace R = Tsugumi::RPC;
  options.limits.max_frame_bytes = workerd::kMaxWorkerFrameBytes;
  options.subprotocol = "tsugumi.rpc.v1";
  options.trace_endpoint = "project core";
  options.trace_codec = &trace::kFlatBufferCodec;
  options.codec.inspect = [](std::string_view bytes,
                             uint32_t limit) -> std::optional<FrameInfo> {
    flatbuffers::Verifier::Options vo;
    vo.max_size = limit;
    flatbuffers::Verifier v(reinterpret_cast<const uint8_t*>(bytes.data()),
                            bytes.size(), vo);
    if (!R::VerifyMessageBuffer(v)) return std::nullopt;
    const auto* m = R::GetMessage(bytes.data());
    const auto* r = m->payload_as_Request();
    if (!r || !r->value() || !m->request_id() || !*m->request_id() ||
        r->value_type() == R::RequestPayload::NONE ||
        r->value_type() > R::RequestPayload::MAX)
      return std::nullopt;
    const auto* hello = r->value_as_SessionHelloRequest();
    // Neither trace records the display path: view lifecycle and view file
    // reads stay out of it like the live display notifications, and their
    // replies follow the request.
    const auto type = r->value_type();
    const bool display = type == R::RequestPayload::CardViewReadRequest ||
                         type == R::RequestPayload::ViewSendRequest ||
                         type == R::RequestPayload::ViewCreditRequest;
    // Allow for the page content and envelope while the transport counts
    // requests that have been dispatched but not answered.
    const bool bulk = type == R::RequestPayload::RunValueReadRequest ||
                      type == R::RequestPayload::ArtifactReadRequest ||
                      type == R::RequestPayload::CardViewReadRequest ||
                      type == R::RequestPayload::ViewPictureRequest ||
                      type == R::RequestPayload::RunViewPictureReadRequest ||
                      type == R::RequestPayload::RunHistoryRequest ||
                      type == R::RequestPayload::RunEnvironmentsRequest ||
                      type == R::RequestPayload::RunEnvironmentPathsRequest ||
                      type == R::RequestPayload::RunEnvironmentUsesRequest ||
                      type == R::RequestPayload::LogRangeRequest;
    return FrameInfo{
        *m->request_id(),
        hello != nullptr,
        hello ? trace::ClientName(hello->client()) : nullptr,
        !display && type != R::RequestPayload::CoreTraceRequest &&
            (!hello || hello->client() != Tsugumi::Trace::Client::Trace),
        type == R::RequestPayload::RunCancelRequest,
        bulk ? 2u << 20 : 0u};
  };
  options.codec.completed = [](std::string_view bytes) {
    return R::GetMessage(bytes.data())->request_id().value_or(0);
  };
  options.codec.failure = [](uint64_t id, AdmissionFailure reason) {
    using K = Tsugumi::Data::FailureKind;
    const auto kind =
        reason == AdmissionFailure::AlreadyHello      ? K::invalid_request
        : reason == AdmissionFailure::Unauthenticated ? K::unauthenticated
        : reason == AdmissionFailure::ReplyTooLarge   ? K::resource_limit
                                                      : K::busy;
    const auto* message =
        reason == AdmissionFailure::AlreadyHello
            ? "Hello was already sent on this connection"
        : reason == AdmissionFailure::Unauthenticated
            ? "SessionHello must succeed first"
        : reason == AdmissionFailure::ReplyTooLarge
            ? "the reply exceeds the connection's frame limit; ask for less"
            : "too many requests in flight on this connection";
    flatbuffers::FlatBufferBuilder b;
    auto f = wire::failure(b, FailureData::make(kind, message));
    auto reply = R::CreateReply(b, R::ReplyPayload::Failure, f.Union());
    R::FinishMessageBuffer(
        b, R::CreateMessage(b, id, R::Payload::Reply, reply.Union()));
    return std::string(reinterpret_cast<const char*>(b.GetBufferPointer()),
                       b.GetSize());
  };
}
}  // namespace tsugumi
