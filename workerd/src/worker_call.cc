// One call on the worker's data connection: sending it, reading the
// worker's messages until its result, cancellation and deadlines.
#include <poll.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <map>

#include "display_channel.hh"
#include "tsugumi/card_abi.h"
#include "tsugumi/protocol/trace_codec.hh"
#include "tsugumi/rpc/frame.hh"
#include "tsugumi/util/crypto.hh"
#include "tsugumi/util/log.hh"
#include "tsugumi/workerd/artifact_id.hh"
#include "tsugumi/workerd/frame.hh"
#include "tsugumi/workerd/value_wire.hh"
#include "tsugumi/workerd/worker_proc.hh"
#include "worker_wire.hh"

namespace tsugumi {

namespace W = Tsugumi::Worker;
namespace C = Tsugumi::Card;

auto WorkerProc::read_data() -> void {
  // Do not use a blocking exact read: teardown must interrupt partial frames
  // while another owner still holds a copy of the worker socket.
  const auto read = [&](char* bytes, size_t size) {
    size_t offset = 0;
    while (offset < size) {
      pollfd ready[] = {{data_fd_, POLLIN, 0}, {data_wake_[0], POLLIN, 0}};
      if (::poll(ready, 2, -1) < 0) {
        if (errno == EINTR) continue;
        return false;
      }
      if (ready[1].revents) return false;
      const auto count = ::read(data_fd_, bytes + offset, size - offset);
      if (count < 0 && (errno == EINTR || errno == EAGAIN)) continue;
      if (count <= 0) return false;
      offset += static_cast<size_t>(count);
    }
    return true;
  };
  std::string diagnostic = "the worker exited before returning a result";
  try {
    std::array<char, rpc::frame::kPrefixBytes> prefix{};
    alignas(FLATBUFFERS_MAX_ALIGNMENT) std::array<char, 1024> small;
    while (read(prefix.data(), prefix.size())) {
      const auto size = rpc::frame::DecodePrefix(prefix.data(),
                                                 workerd::kMaxWorkerFrameBytes);
      std::shared_ptr<char[]> storage;
      if (size > small.size())
        storage = std::make_shared_for_overwrite<char[]>(size);
      char* data = storage ? storage.get() : small.data();
      if (!read(data, size)) break;
      const std::string_view frame(data, size);
      flatbuffers::Verifier verifier(
          reinterpret_cast<const uint8_t*>(frame.data()), frame.size());
      if (!W::VerifyWorkerMessageBuffer(verifier)) {
        diagnostic = "worker sent a buffer that does not verify";
        break;
      }
      const auto* message = W::GetWorkerMessage(frame.data());
      if (const auto* update = message->value_as_WorkerDisplay()) {
        if (message->call_id() != 0 ||
            workerd::view_uuid(update->session()) == ViewUuid{} ||
            update->bytes()->size() > TSUGUMI_MESSAGE_MAX)
          throw Failed(FailureKind::worker_failed, "invalid worker display message");
        std::shared_ptr<DisplaySink> sink;
        {
          std::lock_guard lock(data_mutex_);
          sink = display_;
        }
        auto credit = [receiver = std::weak_ptr(view_receiver_),
                       session = workerd::view_uuid(update->session()),
                       cost = workerd::message_cost(update->bytes()->size())] {
          if (const auto target = receiver.lock()) {
            std::lock_guard lock(target->mutex);
            if (target->worker)
              target->worker->return_display_credit(session, cost);
          }
        };
        if (!sink)
          credit();
        else
          (*sink)({workerd::view_uuid(update->session()),
                   workerd::view_bytes(update->bytes()),
                   update->view_request_id(), view_receiver_},
                  std::move(credit));
        continue;
      }
      if (const auto* update = message->value_as_WorkerDisplayCredit()) {
        std::lock_guard lock(display_mutex_);
        const auto found =
            control_views_.find(workerd::view_uuid(update->address()));
        if (message->call_id() != 0 || found == control_views_.end() ||
            update->bytes() > found->second.reverse_credit)
          throw Failed(FailureKind::worker_failed, "invalid worker display credit");
        found->second.reverse_credit -= update->bytes();
        display_ready_.notify_one();
        continue;
      }
      if (const auto* raw = message->value_as_WorkerViewRequest()) {
        const auto request = workerd::view_request(*raw);
        {
          std::lock_guard lock(display_mutex_);
          if (message->call_id() != 0 || awaiting_view_reply_ ||
              request.request_id <= view_request_id_ ||
              raw->kind() > W::ViewControlKind::Close)
            throw Failed(FailureKind::worker_failed,
                         "invalid worker view request");
          view_request_id_ = request.request_id;
          awaiting_view_reply_ = true;
        }
        std::shared_ptr<ViewControl> handler;
        {
          std::lock_guard lock(data_mutex_);
          handler = view_control_;
        }
        auto reply = handler
                         ? (*handler)(request)
                         : std::optional{WorkerViewReply{request.request_id}};
        if (reply) {
          reply->request_id = request.request_id;
          reply_view(*reply);
        }
        continue;
      }
      if (message->value_as_WorkerViewEvent() ||
          message->value_as_WorkerViewReply())
        throw Failed(FailureKind::worker_failed,
                     "unexpected worker view relay direction");
      std::unique_lock lock(data_mutex_);
      if (!awaiting_ || message->call_id() != awaiting_ || pending_) {
        log::warn("discarding a worker reply for inactive call " +
                  std::to_string(message->call_id().value_or(0)));
        continue;
      }
      trace::Observe(trace_link_, "Card worker", "project core", false, frame,
                     &trace::kFlatBufferCodec);
      if (const auto* create = message->value_as_WorkerArtifactCreate()) {
        flatbuffers::FlatBufferBuilder b;
        const auto counter = created_artifacts_.size();
        std::optional<::tsugumi::ArtifactId> id;
        if (create_artifacts_ && !(create->flags() & ~TSUGUMI_ARTIFACT_KEEP)) {
          auto key = *parse_artifact_id(crypto::uuid4());
          id = wire::artifact_struct(key);
          created_artifacts_.push_back(
              {std::move(key), bool(create->flags() & TSUGUMI_ARTIFACT_KEEP)});
        }
        const auto response =
            W::CreateWorkerArtifactCreated(b, id ? &*id : nullptr, counter);
        W::FinishWorkerMessageBuffer(
            b, W::CreateWorkerMessage(b, *message->call_id(),
                                      W::WorkerPayload::WorkerArtifactCreated,
                                      response.Union()));
        send(data_fd_, {reinterpret_cast<const char*>(b.GetBufferPointer()),
                        b.GetSize()});
        continue;
      }
      if (const auto* open = message->value_as_WorkerArtifactOpen()) {
        const auto key = wire::artifact_id(*open->id());
        const bool unsealed = std::ranges::contains(created_artifacts_, key,
                                                    &CreatedArtifact::id);
        const auto open_artifact = open_artifact_;
        const auto call_id = *message->call_id();
        lock.unlock();
        const auto path = open_artifact && !unsealed
                              ? open_artifact(key, data_stop_.get_token())
                              : "";
        lock.lock();
        if (awaiting_ != call_id) continue;
        flatbuffers::FlatBufferBuilder b;
        const auto response = W::CreateWorkerArtifactOpened(
            b, path.empty() ? 0 : b.CreateString(path));
        W::FinishWorkerMessageBuffer(
            b, W::CreateWorkerMessage(b, call_id,
                                      W::WorkerPayload::WorkerArtifactOpened,
                                      response.Union()));
        send(data_fd_, {reinterpret_cast<const char*>(b.GetBufferPointer()),
                        b.GetSize()});
        continue;
      }
      WorkerOutcome outcome;
      if (const auto* result = message->value_as_WorkerResult()) {
        if (packed_)
          throw Failed(FailureKind::worker_failed,
                       "unexpected inline packed result");
        outcome.outputs.reserve(result->outputs()->size());
        for (const auto* output : *result->outputs()) {
          PayloadBytes payload;
          if (const auto* bytes = output->bytes()) {
            const std::string_view view(
                reinterpret_cast<const char*>(bytes->data()), bytes->size());
            // Keep a large payload in place without pinning a whole reply
            // for a small output that outlives its siblings.
            payload = storage && view.size() >= frame.size() / 2
                          ? PayloadBytes::borrow(view, storage)
                          : PayloadBytes(view);
          }
          outcome.outputs.push_back({output->name()->str(), std::move(payload)});
        }
      } else if (const auto* result = message->value_as_WorkerSharedResult()) {
        if (!packed_result_ || result->size() < sizeof(flatbuffers::uoffset_t) ||
            result->size() > TSUGUMI_MESSAGE_MAX)
          throw Failed(FailureKind::output_invalid,
                       "invalid packed result length");
        const auto buffer = packed_result_->bytes().substr(0, result->size());
        const auto* root = flatbuffers::GetRoot<C::CardResult>(buffer.data());
        if (const auto* outputs = root->outputs()) {
          for (const auto* output : *outputs) {
            PayloadBytes bytes;
            if (const auto* wire = output->bytes()) {
              const auto* data = reinterpret_cast<const char*>(wire->Data());
              const auto offset = reinterpret_cast<uintptr_t>(data) -
                                  reinterpret_cast<uintptr_t>(buffer.data());
              if (offset > buffer.size() || wire->size() > buffer.size() - offset)
                throw Failed(FailureKind::output_invalid,
                             "packed output exceeds its result mapping");
              bytes = PayloadBytes::shared({data, wire->size()}, packed_result_);
            }
            outcome.outputs.push_back({output->name()->str(), std::move(bytes)});
          }
        }
      } else if (const auto* failure = message->value_as_WorkerFailure()) {
        outcome.failure = wire::failure(failure->failure());
      } else {
        diagnostic = "unexpected message from worker";
        break;
      }
      outcome.created = std::move(created_artifacts_);
      pending_ = std::move(outcome);
      data_ready_.notify_one();
    }
  } catch (const std::exception& error) {
    diagnostic = error.what();
  }
  {
    std::lock_guard lock(data_mutex_);
    data_closed_ = true;
    display_.reset();
    view_control_.reset();
    if (awaiting_ && !pending_) {
      pending_.emplace();
      pending_->failure =
          FailureData::make(FailureKind::worker_failed, diagnostic);
    }
  }
  {
    std::lock_guard lock(display_mutex_);
    data_stop_.request_stop();
  }
  view_receiver_->close();
  display_ready_.notify_all();
  data_ready_.notify_one();
}

auto WorkerProc::call(
    std::string frame, uint64_t call_id, std::stop_token cancel,
    std::optional<std::chrono::steady_clock::time_point> deadline,
    ArtifactOpen open_artifact, bool create_artifacts) -> WorkerOutcome {
  return call_frame(std::move(frame), call_id, cancel, deadline,
                    std::move(open_artifact), create_artifacts, {}, {});
}

template <typename Frame>
auto WorkerProc::call_frame(
    Frame frame, uint64_t call_id, std::stop_token cancel,
    std::optional<std::chrono::steady_clock::time_point> deadline,
    ArtifactOpen open_artifact, bool create_artifacts,
    std::span<const int> descriptors,
    std::shared_ptr<const workerd::SharedBuffer> result,
    const std::function<void()>& on_progress) -> WorkerOutcome {
  // Release the serialized call as soon as the socket owns all its bytes.
  struct Outgoing {
    Frame storage;
    auto bytes() -> std::span<char> {
      return {reinterpret_cast<char*>(storage.data()), storage.size()};
    }
    ~Outgoing() { workerd::wipe_secret(bytes()); }
  };
  try {
    Outgoing outgoing{std::move(frame)};
    {
      std::lock_guard lock(data_mutex_);
      if (data_closed_)
        return {{},
                FailureData::make(FailureKind::worker_failed,
                                  "worker data channel closed")};
      awaiting_ = call_id;
      packed_result_ = std::move(result);
      open_artifact_ = std::move(open_artifact);
      create_artifacts_ = create_artifacts;
      created_artifacts_.clear();
    }
    const auto bytes = outgoing.bytes();
    workerd::send_frame(trace_link_, data_fd_, {bytes.data(), bytes.size()},
                        cancel, deadline);
    for (const auto descriptor : descriptors)
      workerd::send_packed_descriptor(data_fd_, descriptor, cancel, deadline);
  } catch (const Failed& error) {
    // A partially sent call cannot be resumed or reused.
    terminate_after_failure();
    return {{}, error.failure};
  }
  std::optional<std::chrono::steady_clock::time_point> kill_at;
  bool timed_out = false;
  const auto stopped = [&](std::string extra = {}) {
    return FailureData::make(
        timed_out ? FailureKind::timeout : FailureKind::cancelled,
        (timed_out ? "the Card exceeded timeoutSeconds"
                   : "the invocation was cancelled") +
            extra);
  };
  while (true) {
    {
      std::unique_lock lock(data_mutex_);
      const auto ready = [&] { return pending_.has_value(); };
      if (kill_at)
        data_ready_.wait_until(lock, *kill_at, ready);
      else if (on_progress) {
        const auto tick =
            std::chrono::steady_clock::now() + std::chrono::seconds(2);
        data_ready_.wait_until(lock, cancel,
                               deadline ? std::min(*deadline, tick) : tick, ready);
      } else if (deadline)
        data_ready_.wait_until(lock, cancel, *deadline, ready);
      else
        data_ready_.wait(lock, cancel, ready);
      if (pending_) {
        auto outcome = std::move(*pending_);
        const bool disconnected = data_closed_;
        pending_.reset();
        awaiting_ = 0;
        open_artifact_ = {};
        packed_result_.reset();
        lock.unlock();
        if (disconnected) terminate_after_failure();
        read_logs(false);
        if (kill_at) {
          std::string extra;
          if (!disconnected && outcome.failure &&
              outcome.failure->kind != FailureKind::cancelled &&
              outcome.failure->kind != FailureKind::timeout) {
            const auto& reported = *outcome.failure;
            extra = std::string("; the worker then reported ") +
                    failure_kind_name(reported.kind);
            if (reported.diagnostic && !reported.diagnostic->empty())
              extra += ": " + *reported.diagnostic;
          }
          outcome.failure = stopped(std::move(extra));
        }
        return outcome;
      }
    }
    const auto now = std::chrono::steady_clock::now();
    if (!kill_at &&
        (cancel.stop_requested() || (deadline && now >= *deadline))) {
      timed_out = !cancel.stop_requested();
      flatbuffers::FlatBufferBuilder b;
      const auto value = W::CreateWorkerCancel(b);
      W::FinishWorkerMessageBuffer(
          b, W::CreateWorkerMessage(b, call_id, W::WorkerPayload::WorkerCancel,
                                    value.Union()));
      try {
        std::lock_guard lock(control_mutex_);
        send(control_fd_, {reinterpret_cast<const char*>(b.GetBufferPointer()),
                           b.GetSize()});
      } catch (const Failed&) {
      }
      kill_at = now + std::chrono::seconds(1);
    } else if (!kill_at && on_progress) {
      // Progress can publish a summary. Never hold the data lock here.
      on_progress();
    }
    if (kill_at && now >= *kill_at) {
      terminate_after_failure(true);
      return {{}, stopped()};
    }
  }
}

auto WorkerProc::call_inputs(CallInputs inputs, uint64_t call_id,
                             std::stop_token cancel, workerd::Deadline deadline,
                             ArtifactOpen open_artifact,
                             const std::function<void()>& on_progress)
    -> WorkerOutcome {
  const bool create_artifacts = !inputs.artifact_directory.empty();
  if (!packed_)
    return call_frame(workerd::build_worker_call(call_id, inputs), call_id,
                      cancel, deadline, std::move(open_artifact),
                      create_artifacts, {}, {}, on_progress);

  auto [writer, result] = workerd::allocate_shared_result();
  std::vector<int> descriptors{writer.get()};
  std::vector<W::WorkerSharedInput> shared_inputs;
  std::map<const workerd::SharedBuffer*, uint32_t> sources;
  size_t total = 0;
  for (uint32_t port = 0; port < inputs.values.size(); ++port) {
    const auto& bytes = inputs.values[port].bytes;
    if (bytes.size() > TSUGUMI_MESSAGE_MAX - total)
      throw Failed(FailureKind::input_invalid, "inputs exceed 16 MiB");
    total += bytes.size();
    const auto source = bytes.shared_buffer();
    if (!source) continue;
    // A descriptor's producer is retained by inputs until the call returns.
    const auto [entry, inserted] =
        sources.try_emplace(source.get(), sources.size());
    if (inserted) descriptors.push_back(source->descriptor());
    const auto mapping = source->bytes();
    const auto offset = reinterpret_cast<uintptr_t>(bytes.data()) -
                        reinterpret_cast<uintptr_t>(mapping.data());
    if (offset > mapping.size() || bytes.size() > mapping.size() - offset)
      throw Failed(FailureKind::input_invalid,
                   "packed input exceeds its mapping");
    shared_inputs.emplace_back(port, entry->second, offset, bytes.size());
  }
  return call_frame(workerd::build_worker_call(call_id, inputs, &shared_inputs),
                    call_id, cancel, deadline, std::move(open_artifact),
                    create_artifacts, descriptors, std::move(result),
                    on_progress);
}

}  // namespace tsugumi
