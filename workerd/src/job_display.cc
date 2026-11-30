// The listener's end of a running job's live display channel, which the
// host's status polls and view sends drain and feed.
#include "job_display.hh"

#include <sys/socket.h>
#include <unistd.h>

#include <algorithm>
#include <exception>
#include <string>
#include <utility>

namespace tsugumi::workerd {

using namespace std::chrono_literals;

DisplayChannel::DisplayChannel(Fd&& descriptor)
    : socket_(std::move(descriptor)), reader_([this] { read(); }) {
  try {
    writer_ = std::thread([this] { write(); });
  } catch (...) {
    ::shutdown(socket_.value, SHUT_RDWR);
    reader_.join();
    throw;
  }
}

DisplayChannel::~DisplayChannel() {
  ::shutdown(socket_.value, SHUT_RDWR);
  reader_.join();
  writer_.join();
}

auto DisplayChannel::take(R::JobStatusT& status, const R::StatusRequestT& query)
    -> void {
  std::lock_guard lock(mutex_);
  if (query.display_after == sequence_) replay_.reset();
  if (!closed_ && request_ && query.view_reply &&
      query.view_reply->request_id == request_->request_id) {
    response_ = *query.view_reply;
    request_.reset();
    ready_.notify_all();
  }
  if (!closed_ && request_)
    status.view_request = std::make_unique<W::WorkerViewRequestT>(*request_);
  for (const auto& credit : query.display_credits) {
    const auto view = outbound_.find(view_uuid(credit->address.get()));
    if (view != outbound_.end() && credit->released <= view->second.sent)
      view->second.released =
          std::max(view->second.released, credit->released);
  }
  if (!replay_) {
    const auto next = std::ranges::find_if(pending_, [&](const auto& item) {
      const auto& view = outbound_.at(view_uuid(item.session.get()));
      return view.sent - view.released <= kViewBudget - TSUGUMI_MESSAGE_MAX;
    });
    if (next != pending_.end()) {
      auto& view = outbound_.at(view_uuid(next->session.get()));
      const auto size = message_cost(next->bytes.size());
      view.queued -= size;
      view.sent += size;
      if (!closed_) {
        view.credit += size;
        ready_.notify_all();
      }
      replay_.emplace(std::move(*next));
      pending_.erase(next);
      ++sequence_;
    }
  }
  if (replay_) {
    status.displays.push_back(std::make_unique<W::WorkerDisplayT>(*replay_));
    status.display_sequence = sequence_;
  }
  status.view_input_ready = input_ready_ && !closed_;
  for (const auto& [route, view] : inbound_) {
    auto credit = std::make_unique<R::DisplayCreditT>();
    credit->address = std::make_unique<W::ViewUuid>(view_uuid(route));
    credit->released = view.released;
    status.view_input_credits.push_back(std::move(credit));
  }
  status.display_pending =
      !pending_.empty() ||
      (status.state == R::JobState::Succeeded && !closed_);
}

auto DisplayChannel::send(const R::ViewSendRequestT& request) -> bool {
  const auto& raw = *request.event;
  WorkerViewEvent event{static_cast<ViewEventKind>(raw.kind),
                        view_uuid(raw.route.get()),
                        view_uuid(raw.session.get()),
                        std::string(raw.bytes.begin(), raw.bytes.end())};
  if (!valid_view_event(event)) return false;
  std::lock_guard lock(mutex_);
  if (!input_ready_ || closed_) return false;
  auto& route = inbound_[event.route];
  if (event.kind == ViewEventKind::close) {
    if (std::exchange(route.closed, true)) return true;
  } else {
    if (request.offset < route.accepted)
      return true;  // Retried after a lost reply.
    if (route.closed || request.offset != route.accepted ||
        route.queued > kViewBudget - TSUGUMI_MESSAGE_MAX)
      return false;
    const auto cost = message_cost(event.bytes.size());
    route.queued += cost;
    route.accepted += cost;
  }
  route.pending.push_back(std::move(event));
  ready_.notify_all();
  return true;
}

auto DisplayChannel::expired() -> bool {
  std::lock_guard lock(mutex_);
  return closed_ && std::chrono::steady_clock::now() - *closed_ > 10s &&
         pending_.empty() && !replay_;
}

auto DisplayChannel::read() -> void {
  try {
    char ready = 0;
    if (::read(socket_.value, &ready, 1) == 1 && ready == 1) {
      {
        std::lock_guard lock(mutex_);
        input_ready_ = true;
      }
      while (auto frame = read_display(socket_.value)) {
        const auto* envelope = W::GetWorkerMessage(frame->data());
        std::lock_guard lock(mutex_);
        if (const auto* request = envelope->value_as_WorkerViewRequest()) {
          if (request_ || response_ || request->request_id() <= request_id_ ||
              request->kind() > W::ViewControlKind::Close)
            break;
          request_id_ = request->request_id();
          request_.emplace();
          request->UnPackTo(&*request_);
          continue;
        }
        if (const auto* credit = envelope->value_as_WorkerDisplayCredit()) {
          const auto view = inbound_.find(view_uuid(credit->address()));
          if (view == inbound_.end() || credit->bytes() > view->second.in_flight)
            break;
          view->second.in_flight -= credit->bytes();
          ready_.notify_all();
          continue;
        }
        const auto* message = envelope->value_as_WorkerDisplay();
        if (!message || view_uuid(message->session()) == ViewUuid{} ||
            message->bytes()->size() > TSUGUMI_MESSAGE_MAX)
          break;
        const auto size = message_cost(message->bytes()->size());
        auto& view = outbound_[view_uuid(message->session())];
        if (view.queued > kViewBudget - TSUGUMI_MESSAGE_MAX) break;
        view.queued += size;
        pending_.emplace_back();
        message->UnPackTo(&pending_.back());
      }
    }
  } catch (const std::exception&) {
  }
  std::lock_guard lock(mutex_);
  closed_ = std::chrono::steady_clock::now();
  ready_.notify_all();
  ::shutdown(socket_.value, SHUT_RDWR);
}

auto DisplayChannel::write() -> void {
  ViewUuid last{};
  const auto has_credit = [](const auto& entry) {
    return entry.second.credit != 0;
  };
  const auto has_capacity = [](const Inbound& route) {
    return route.in_flight <= kViewBudget - TSUGUMI_MESSAGE_MAX;
  };
  const auto can_send = [&](const auto& entry) {
    const auto& route = entry.second;
    return !route.pending.empty() &&
           (route.pending.front().kind == ViewEventKind::close ||
            has_capacity(route));
  };
  try {
    for (;;) {
      std::unique_lock lock(mutex_);
      ready_.wait(lock, [&] {
        return closed_ || response_ ||
               std::ranges::any_of(outbound_, has_credit) ||
               std::ranges::any_of(inbound_, can_send);
      });
      if (closed_) return;
      if (response_) {
        const auto response = std::exchange(response_, std::nullopt);
        lock.unlock();
        flatbuffers::FlatBufferBuilder b;
        build_view_reply(b, {response->request_id, response->status,
                             view_uuid(response->session.get()),
                             view_uuid(response->route.get())});
        write_display_frame(socket_.value, b);
        continue;
      }
      // Credit can unblock the other direction even when data cannot move.
      const auto credit_entry = std::ranges::find_if(outbound_, has_credit);
      if (credit_entry != outbound_.end()) {
        const auto view = credit_entry->first;
        const auto credit = std::exchange(credit_entry->second.credit, 0);
        lock.unlock();
        write_display_credit(socket_.value, view, credit);
        continue;
      }
      const auto end = inbound_.end();
      auto next = std::find_if(inbound_.upper_bound(last), end, can_send);
      if (next == end) next = std::find_if(inbound_.begin(), end, can_send);
      last = next->first;
      auto& route = next->second;
      auto event = std::move(route.pending.front());
      route.pending.pop_front();
      if (event.kind == ViewEventKind::message) {
        const auto cost = message_cost(event.bytes.size());
        route.queued -= cost;
        route.released += cost;
        route.in_flight += cost;
      }
      lock.unlock();
      flatbuffers::FlatBufferBuilder b;
      build_view_event(b, event);
      write_display_frame(socket_.value, b);
    }
  } catch (const std::exception&) {
    ::shutdown(socket_.value, SHUT_RDWR);
  }
}

}  // namespace tsugumi::workerd
