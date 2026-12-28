#include "agent/link.hh"

#include <sys/socket.h>
#include <unistd.h>

#include <vector>

#include "agent/provider.hh"
#include "host/failure.hh"
#include "tsugumi/protocol/agent_link_generated.h"
#include "tsugumi/rpc/frame.hh"
#include "tsugumi/util/log.hh"

namespace tsugumi::agent {
namespace L = Tsugumi::AgentLink;
namespace {
constexpr size_t kMaxFrame = 64u << 20;
auto Text(const flatbuffers::String* value) -> std::string {
  return value ? value->str() : "";
}
}  // namespace

Link::Link(int fd, Handler handler) : fd_(fd), handler_(std::move(handler)) {}

Link::~Link() {
  Close();
  if (reader_.joinable()) reader_.join();
  std::unique_lock lock(mutex_);
  changed_.wait(lock, [&] { return serving_.empty(); });
  ::close(fd_);
}

auto Link::Start() -> void {
  reader_ = std::jthread([this] { Read(); });
}

auto Link::Open() const -> bool {
  std::lock_guard lock(mutex_);
  return open_;
}

auto Link::Close() -> void {
  // Outside the lock: the hook's stop callbacks may send on this link.
  if (closing && Open()) closing();
  std::vector<std::stop_source> stops;
  {
    std::lock_guard lock(mutex_);
    if (!open_) return;
    open_ = false;
    for (auto& [id, pending] : pending_) {
      pending->done = pending->failed = true;
      pending->code = FailureCode::unavailable;
      pending->body = "The Agent process is not running";
    }
    stops.reserve(serving_.size());
    for (const auto& [id, stop] : serving_) stops.push_back(stop);
  }
  changed_.notify_all();
  ::shutdown(fd_, SHUT_RDWR);
  for (auto& stop : stops) stop.request_stop();
}

auto Link::Send(uint64_t id, uint8_t kind, Method method,
                std::string_view body, FailureCode code,
                std::string_view message, std::string_view request) -> void {
  flatbuffers::FlatBufferBuilder builder;
  const auto frame = L::CreateFrame(
      builder, id, static_cast<L::Kind>(kind),
      method,
      builder.CreateVector(reinterpret_cast<const uint8_t*>(body.data()),
                           body.size()),
      code, message.empty() ? 0 : builder.CreateString(message),
      request.empty() ? 0 : builder.CreateString(request));
  L::FinishFrameBuffer(builder, frame);
  std::lock_guard lock(write_);
  rpc::frame::Write(
      fd_,
      std::string_view(reinterpret_cast<const char*>(builder.GetBufferPointer()),
                       builder.GetSize()),
      kMaxFrame);
}

auto Link::Call(Method method, std::string body,
                std::stop_token stop) -> std::string {
  auto pending = std::make_shared<Pending>();
  uint64_t id;
  {
    std::lock_guard lock(mutex_);
    if (!open_)
      throw host::Failure(FailureCode::unavailable,
                          "The Agent process is not running");
    id = next_++;
    pending_[id] = pending;
  }
  struct Forget {
    Link& link;
    uint64_t id;
    ~Forget() {
      std::lock_guard lock(link.mutex_);
      link.pending_.erase(id);
    }
  } forget{*this, id};
  try {
    Send(id, static_cast<uint8_t>(L::Kind::Call), method, body);
  } catch (const std::exception&) {
    Close();
    throw host::Failure(FailureCode::unavailable,
                        "The Agent process is not running");
  }
  std::stop_callback cancel(stop, [this, id] {
    try {
      Send(id, static_cast<uint8_t>(L::Kind::Cancel), Method::unspecified, {});
    } catch (const std::exception&) {
    }
  });
  std::unique_lock lock(mutex_);
  changed_.wait(lock, [&] { return pending->done; });
  if (pending->failed) {
    if (pending->code == FailureCode::cancelled) throw Cancelled();
    throw host::Failure(pending->code, pending->body, pending->request);
  }
  return std::move(pending->body);
}

auto Link::Serve(uint64_t id, Method method, std::string body,
                 std::stop_token stop) -> void {
  uint8_t kind = static_cast<uint8_t>(L::Kind::Reply);
  std::string result, request;
  FailureCode code{};
  try {
    result = handler_(method, body, stop);
  } catch (const host::Failure& failure) {
    kind = static_cast<uint8_t>(L::Kind::Failure);
    code = failure.code;
    result = failure.what();
    request = failure.request_id;
  } catch (const Cancelled&) {
    kind = static_cast<uint8_t>(L::Kind::Failure);
    code = FailureCode::cancelled;
    result = "cancelled";
  } catch (const std::exception& error) {
    kind = static_cast<uint8_t>(L::Kind::Failure);
    code = FailureCode::internal_error;
    result = error.what();
  }
  try {
    if (kind == static_cast<uint8_t>(L::Kind::Reply))
      Send(id, kind, Method::unspecified, result);
    else
      Send(id, kind, Method::unspecified, {}, code, result, request);
  } catch (const std::exception&) {
  }
  std::lock_guard lock(mutex_);
  serving_.erase(id);
  changed_.notify_all();
}

auto Link::Read() -> void {
  for (;;) {
    std::optional<std::string> frame;
    try {
      frame = rpc::frame::Read(fd_, kMaxFrame);
    } catch (const std::exception& error) {
      log::warn(std::string("Agent link closed: ") + error.what());
    }
    if (!frame) break;
    flatbuffers::Verifier verifier(
        reinterpret_cast<const uint8_t*>(frame->data()), frame->size());
    if (!L::VerifyFrameBuffer(verifier)) {
      log::error("Agent link received an invalid frame");
      break;
    }
    const auto* in = L::GetFrame(frame->data());
    auto body =
        in->body() ? std::string(reinterpret_cast<const char*>(in->body()->data()),
                                 in->body()->size())
                   : std::string{};
    switch (in->kind()) {
      case L::Kind::Call: {
        // The next frame can cancel this call before its thread ever runs.
        // Register on the reader, in wire order, and retain until Serve exits.
        std::stop_token stop;
        {
          std::lock_guard lock(mutex_);
          if (!open_) break;
          const auto [it, inserted] = serving_.try_emplace(in->id());
          if (!inserted) break;
          stop = it->second.get_token();
        }
        std::thread(&Link::Serve, this, in->id(), in->method(), std::move(body),
                    std::move(stop)).detach();
        break;
      }
      case L::Kind::Cancel: {
        std::stop_source stop(std::nostopstate);
        {
          std::lock_guard lock(mutex_);
          if (auto found = serving_.find(in->id()); found != serving_.end())
            stop = found->second;
        }
        stop.request_stop();
        break;
      }
      case L::Kind::Reply:
      case L::Kind::Failure: {
        {
          std::lock_guard lock(mutex_);
          const auto found = pending_.find(in->id());
          if (found == pending_.end()) break;
          auto& pending = *found->second;
          pending.done = true;
          pending.failed = in->kind() == L::Kind::Failure;
          pending.code = in->code();
          pending.body = pending.failed ? Text(in->message()) : std::move(body);
          pending.request = Text(in->request());
        }
        changed_.notify_all();
        break;
      }
    }
  }
  Close();
  if (closed) closed();
}
}  // namespace tsugumi::agent
