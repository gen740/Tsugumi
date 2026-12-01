#include "tsugumi/client/host_views.hh"

#include "tsugumi/protocol/host_generated.h"

namespace tsugumi::client {
namespace {
namespace H = Tsugumi::Host;

auto Frame(flatbuffers::FlatBufferBuilder& builder, uint64_t id,
           H::RequestPayload type, flatbuffers::Offset<void> value) -> Bytes {
  const auto request = H::CreateRequest(builder, type, value);
  H::FinishMessageBuffer(
      builder,
      H::CreateMessage(builder, id, H::Payload::Request, request.Union()));
  return {builder.GetBufferPointer(),
          builder.GetBufferPointer() + builder.GetSize()};
}

auto ActionFrame(flatbuffers::FlatBufferBuilder& builder, uint64_t id,
                 std::string_view project, std::string_view session,
                 H::ViewAction type, flatbuffers::Offset<void> value) -> Bytes {
  const auto request =
      H::CreateViewActionRequest(builder, builder.CreateString(project),
                                 builder.CreateString(session), type, value);
  return Frame(builder, id, H::RequestPayload::ViewActionRequest,
               request.Union());
}
}  // namespace

auto ListViews(Connection& host, std::string_view project,
               std::chrono::milliseconds timeout) -> std::future<Result> {
  return host.Call(
      [project](uint64_t id) {
        flatbuffers::FlatBufferBuilder builder;
        const auto request =
            H::CreateViewWindowsRequest(builder, builder.CreateString(project));
        return Frame(builder, id, H::RequestPayload::ViewWindowsRequest,
                     request.Union());
      },
      timeout);
}

auto SnapshotView(Connection& host, std::string_view project,
                  std::string_view session, std::chrono::milliseconds timeout)
    -> std::future<Result> {
  return host.Call(
      [project, session](uint64_t id) {
        flatbuffers::FlatBufferBuilder builder;
        const auto snapshot = H::CreateViewSnapshot(builder);
        return ActionFrame(builder, id, project, session,
                           H::ViewAction::ViewSnapshot, snapshot.Union());
      },
      timeout);
}

}  // namespace tsugumi::client
