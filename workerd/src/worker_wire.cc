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

namespace {

#ifdef MSG_NOSIGNAL
constexpr int kSendFlags = MSG_NOSIGNAL | MSG_DONTWAIT;
#else
constexpr int kSendFlags = MSG_DONTWAIT;  // SO_NOSIGPIPE on macOS
#endif

auto throw_if_stopped(std::stop_token cancel, Deadline deadline) -> void {
  if (cancel.stop_requested())
    throw Failed(FailureKind::cancelled, "the invocation was cancelled");
  if (deadline && std::chrono::steady_clock::now() >= *deadline)
    throw Failed(FailureKind::timeout, "the Card exceeded timeoutSeconds");
}

// After EAGAIN: waits briefly for room in the socket buffer. False when the
// socket cannot be polled.
auto await_writable(int fd) -> bool {
  pollfd ready{fd, POLLOUT, 0};
  return ::poll(&ready, 1, 20) >= 0 || errno == EINTR;
}

}  // namespace

auto allocate_shared_result()
    -> std::pair<PackedDescriptor, std::shared_ptr<const SharedBuffer>> {
  // Darwin limits POSIX shared-memory names to 31 characters. No name survives
  // descriptor creation, so workers can use only the capabilities we send.
  const auto name = "/tsg-" + crypto::uuid4().substr(0, 24);
  PackedDescriptor writer(
      ::shm_open(name.c_str(), O_RDWR | O_CREAT | O_EXCL, 0600));
  if (writer.get() < 0)
    throw Failed(FailureKind::worker_failed,
                 std::string("create packed result: ") + std::strerror(errno));
  PackedDescriptor reader(::shm_open(name.c_str(), O_RDONLY, 0));
  const auto unlinked = ::shm_unlink(name.c_str());
  if (reader.get() < 0 || unlinked != 0 ||
      ::ftruncate(writer.get(), TSUGUMI_MESSAGE_MAX) != 0)
    throw Failed(FailureKind::worker_failed,
                 std::string("allocate packed result: ") + std::strerror(errno));
  return {std::move(writer), std::make_shared<SharedBuffer>(std::move(reader))};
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
  for (;;) {
    throw_if_stopped(cancel, deadline);
    const auto sent = ::sendmsg(socket, &message, kSendFlags);
    if (sent == 1) return;
    if (sent < 0 && errno == EINTR) continue;
    if (sent < 0 && (errno == EAGAIN || errno == EWOULDBLOCK) &&
        await_writable(socket))
      continue;
    throw Failed(FailureKind::worker_failed,
                 "cannot send packed Card descriptor");
  }
}

auto send_frame(trace::Link& link, int fd, std::string_view frame,
                std::stop_token cancel, Deadline deadline, bool observe)
    -> void {
  rpc::frame::CheckSize(frame.size(), kMaxWorkerFrameBytes);
  auto prefix = rpc::frame::EncodePrefix(static_cast<uint32_t>(frame.size()));
  // sendmsg only reads its iovecs. A short write can stop in either part.
  iovec parts[] = {{prefix.data(), prefix.size()},
                   {const_cast<char*>(frame.data()), frame.size()}};
  msghdr message{};
  message.msg_iov = parts;
  message.msg_iovlen = 2;
  while (message.msg_iovlen) {
    throw_if_stopped(cancel, deadline);
    const auto count = ::sendmsg(fd, &message, kSendFlags);
    if (count > 0) {
      auto sent = static_cast<size_t>(count);
      while (sent) {
        auto& part = *message.msg_iov;
        if (sent < part.iov_len) {
          part.iov_base = static_cast<char*>(part.iov_base) + sent;
          part.iov_len -= sent;
          break;
        }
        sent -= part.iov_len;
        ++message.msg_iov;
        --message.msg_iovlen;
      }
      continue;
    }
    if (count < 0 && errno == EINTR) continue;
    if (count < 0 && (errno == EAGAIN || errno == EWOULDBLOCK) &&
        await_writable(fd))
      continue;
    throw Failed(FailureKind::worker_failed, "worker connection broken");
  }
  if (observe)
    trace::Observe(link, "project core", "Card worker", true, frame,
                   &trace::kFlatBufferCodec);
}

auto build_worker_call(
    uint64_t call_id, const WorkerProc::CallInputs& invocation,
    const std::vector<W::WorkerSharedInput>* shared_inputs)
    -> flatbuffers::DetachedBuffer {
  flatbuffers::FlatBufferBuilder b;
  // The Card reads each nested message in place.
  auto message = [&](std::string_view s) {
    b.ForceVectorAlignment(s.size(), sizeof(uint8_t),
                           FLATBUFFERS_MAX_ALIGNMENT);
    return b.CreateVector(reinterpret_cast<const uint8_t*>(s.data()),
                          s.size());
  };
  std::vector<flatbuffers::Offset<C::CardPort>> ins;
  ins.reserve(invocation.values.size());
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
  outs.reserve(invocation.outputs.size());
  for (const auto& p : invocation.outputs)
    outs.push_back(W::CreateWorkerPort(b, b.CreateString(p.name), p.required));
  const auto artifact_root =
      invocation.artifact_directory.empty()
          ? flatbuffers::Offset<flatbuffers::String>{}
          : b.CreateString(invocation.artifact_directory.string());
  auto outsv = b.CreateVector(outs);
  flatbuffers::Offset<flatbuffers::Vector<const W::WorkerSharedInput*>> shared;
  if (shared_inputs) shared = b.CreateVectorOfStructs(*shared_inputs);
  const auto trial = invocation.trial ? W::Trial::Pack(b, invocation.trial)
                                      : flatbuffers::Offset<W::Trial>{};
  W::WorkerCallBuilder cb(b);
  cb.add_trial(trial);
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
  if (b.GetSize() > kMaxWorkerFrameBytes)
    throw Failed(FailureKind::resource_limit, "the worker call exceeds the frame limit");
  return b.Release();
}

}  // namespace workerd

auto worker_call_frame(uint64_t call_id, std::span<const Value> inputs,
                       const std::vector<types::PortType>& outputs,
                       std::optional<uint64_t> deadline_ms,
                       const std::filesystem::path& artifact_directory,
                       bool drain_display, const Tsugumi::Worker::TrialT* trial)
    -> std::string {
  const auto frame = workerd::build_worker_call(
      call_id,
      {inputs, outputs, deadline_ms, artifact_directory, drain_display, trial});
  return {reinterpret_cast<const char*>(frame.data()), frame.size()};
}

}  // namespace tsugumi
