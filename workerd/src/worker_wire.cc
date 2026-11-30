// The worker's data connection: frames, packed descriptors and the call
// message.
#include "worker_wire.hh"

#include <fcntl.h>
#include <poll.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <unistd.h>

#include <cerrno>
#include <cstring>

#include "tsugumi/protocol/trace_codec.hh"
#include "tsugumi/rpc/frame.hh"
#include "tsugumi/util/crypto.hh"
#include "tsugumi/workerd/frame.hh"
#include "tsugumi/workerd/protocol.hh"

namespace tsugumi {
namespace workerd {

namespace C = Tsugumi::Card;

auto allocate_shared_result()
    -> std::pair<workerd::PackedDescriptor,
                 std::shared_ptr<const workerd::SharedBuffer>> {
  // Darwin limits POSIX shared-memory names to 31 characters. No name survives
  // descriptor creation, so workers can use only the capabilities we send.
  const auto name = "/tsg-" + crypto::uuid4().substr(0, 24);
  workerd::PackedDescriptor writer(
      ::shm_open(name.c_str(), O_RDWR | O_CREAT | O_EXCL, 0600));
  if (writer.get() < 0)
    throw Failed(FailureKind::worker_failed,
                 std::string("create packed result: ") + std::strerror(errno));
  workerd::PackedDescriptor reader(::shm_open(name.c_str(), O_RDONLY, 0));
  const auto unlinked = ::shm_unlink(name.c_str());
  if (reader.get() < 0 || unlinked != 0 ||
      ::ftruncate(writer.get(), TSUGUMI_MESSAGE_MAX) != 0)
    throw Failed(FailureKind::worker_failed,
                 std::string("allocate packed result: ") + std::strerror(errno));
  return {std::move(writer),
          std::make_shared<workerd::SharedBuffer>(std::move(reader))};
}

auto send_packed_descriptor(int socket, int descriptor, std::stop_token cancel,
                            Deadline deadline) -> void {
  char marker = 1;
  iovec bytes{&marker, 1};
  alignas(cmsghdr) char control[CMSG_SPACE(sizeof(int))]{};
  msghdr message{};
  message.msg_iov = &bytes;
  message.msg_iovlen = 1;
  message.msg_control = control;
  message.msg_controllen = sizeof(control);
  auto* header = CMSG_FIRSTHDR(&message);
  header->cmsg_level = SOL_SOCKET;
  header->cmsg_type = SCM_RIGHTS;
  header->cmsg_len = CMSG_LEN(sizeof(descriptor));
  std::memcpy(CMSG_DATA(header), &descriptor, sizeof(descriptor));
#ifdef MSG_NOSIGNAL
  constexpr int flags = MSG_NOSIGNAL | MSG_DONTWAIT;
#else
  constexpr int flags = MSG_DONTWAIT;  // SO_NOSIGPIPE on macOS
#endif
  for (;;) {
    if (cancel.stop_requested())
      throw Failed(FailureKind::cancelled, "the invocation was cancelled");
    if (deadline && std::chrono::steady_clock::now() >= *deadline)
      throw Failed(FailureKind::timeout, "the Card exceeded timeoutSeconds");
    const auto sent = ::sendmsg(socket, &message, flags);
    if (sent == 1) return;
    if (sent < 0 && errno == EINTR) continue;
    if (sent < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) {
      pollfd ready{socket, POLLOUT, 0};
      if (::poll(&ready, 1, 20) >= 0 || errno == EINTR) continue;
    }
    throw Failed(FailureKind::worker_failed,
                 "cannot send packed Card descriptor");
  }
}

auto send_frame(trace::Link& link, int fd, const std::string& frame,
                std::stop_token cancel, Deadline deadline, bool observe)
    -> void {
  rpc::frame::CheckSize(frame.size(), workerd::kMaxWorkerFrameBytes);
  const auto prefix =
      rpc::frame::EncodePrefix(static_cast<uint32_t>(frame.size()));
  std::string buf(prefix.data(), prefix.size());
  buf += frame;
  struct Wipe {
    std::string& data;
    ~Wipe() { workerd::clear_secret(data); }
  } wipe{buf};
  size_t offset = 0;
  while (offset < buf.size()) {
    if (cancel.stop_requested())
      throw Failed(FailureKind::cancelled, "the invocation was cancelled");
    if (deadline && std::chrono::steady_clock::now() >= *deadline)
      throw Failed(FailureKind::timeout, "the Card exceeded timeoutSeconds");
#ifdef MSG_NOSIGNAL
    constexpr int flags = MSG_NOSIGNAL | MSG_DONTWAIT;
#else
    constexpr int flags = MSG_DONTWAIT;  // SO_NOSIGPIPE on macOS
#endif
    const auto count =
        ::send(fd, buf.data() + offset, buf.size() - offset, flags);
    if (count > 0) {
      offset += static_cast<size_t>(count);
      continue;
    }
    if (count < 0 && errno == EINTR) continue;
    if (count < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) {
      pollfd ready{fd, POLLOUT, 0};
      if (::poll(&ready, 1, 20) >= 0 || errno == EINTR) continue;
    }
    throw Failed(FailureKind::worker_failed, "worker connection broken");
  }
  if (observe)
    trace::Observe(link, "project core", "Card worker", true, frame,
                   &trace::kFlatBufferCodec);
}

auto build_worker_call(
    uint64_t call_id, const WorkerProc::CallInputs& invocation,
    const std::vector<W::WorkerSharedInput>* shared_inputs)
    -> std::string {
  flatbuffers::FlatBufferBuilder b(64 * 1024);
  // The Card reads each nested message in place.
  auto message = [&](std::string_view s) {
    b.ForceVectorAlignment(s.size(), sizeof(uint8_t),
                           FLATBUFFERS_MAX_ALIGNMENT);
    return b.CreateVector(reinterpret_cast<const uint8_t*>(s.data()),
                          s.size());
  };
  std::vector<flatbuffers::Offset<C::CardPort>> ins;
  size_t shared_index = 0;
  for (size_t port = 0; port < invocation.values.size(); ++port) {
    const auto& v = invocation.values[port];
    flatbuffers::Offset<flatbuffers::Vector<uint8_t>> bytes;
    if (shared_inputs && shared_index < shared_inputs->size() &&
        (*shared_inputs)[shared_index].port() == port)
      ++shared_index;
    else
      bytes = message(v.bytes);
    ins.push_back(C::CreateCardPort(
        b, b.CreateString(v.name), b.CreateString(v.schema), bytes));
  }
  auto insv = b.CreateVector(ins);
  std::vector<flatbuffers::Offset<W::WorkerPort>> outs;
  for (const auto& p : invocation.outputs)
    outs.push_back(W::CreateWorkerPort(b, b.CreateString(p.name), p.required));
  const auto artifact_root =
      invocation.artifact_directory.empty()
          ? flatbuffers::Offset<flatbuffers::String>{}
          : b.CreateString(invocation.artifact_directory.string());
  auto outsv = b.CreateVector(outs);
  flatbuffers::Offset<flatbuffers::Vector<const W::WorkerSharedInput*>> shared;
  if (shared_inputs) shared = b.CreateVectorOfStructs(*shared_inputs);
  W::WorkerCallBuilder cb(b);
  cb.add_inputs(insv);
  cb.add_artifact_directory(artifact_root);
  cb.add_drain_display(invocation.drain_display);
  cb.add_outputs(outsv);
  if (invocation.timeout_ms) cb.add_deadline_ms(*invocation.timeout_ms);
  cb.add_shared_inputs(shared);
  auto call = cb.Finish();
  W::WorkerMessageBuilder mb(b);
  mb.add_call_id(call_id);
  mb.add_value_type(W::WorkerPayload::WorkerCall);
  mb.add_value(call.Union());
  W::FinishWorkerMessageBuffer(b, mb.Finish());
  if (b.GetSize() > workerd::kMaxWorkerFrameBytes)
    throw Failed(FailureKind::resource_limit, "the worker call exceeds the frame limit");
  return std::string(reinterpret_cast<const char*>(b.GetBufferPointer()),
                     b.GetSize());
}

}  // namespace workerd

std::string worker_call_frame(uint64_t call_id, std::span<const Value> inputs,
                              const std::vector<types::PortType>& outputs,
                              std::optional<uint64_t> deadline_ms,
                              const std::filesystem::path& artifact_directory,
                              bool drain_display) {
  return workerd::build_worker_call(
      call_id,
      {inputs, outputs, deadline_ms, artifact_directory, drain_display});
}

}  // namespace tsugumi
