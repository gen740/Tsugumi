// The process's view relay: display sinks, the reverse view events it
// forwards to the Card and their credits.
#include <algorithm>
#include <map>
#include <utility>

#include "display_channel.hh"
#include "tsugumi/card_abi.h"
#include "tsugumi/workerd/worker_proc.hh"

namespace tsugumi {

auto WorkerProc::set_display(DisplaySink display) -> void {
  auto sink =
      display ? std::make_shared<DisplaySink>(std::move(display)) : nullptr;
  std::lock_guard lock(data_mutex_);
  display_ = std::move(sink);
}

auto WorkerProc::set_view_control(ViewControl control) -> void {
  auto handler =
      control ? std::make_shared<ViewControl>(std::move(control)) : nullptr;
  std::lock_guard lock(data_mutex_);
  view_control_ = std::move(handler);
}

auto WorkerProc::ViewReceiver::send(const WorkerViewEvent& event,
                                    DisplayCredit complete) -> ViewDelivery {
  std::lock_guard lock(mutex);
  if (remote) return remote(event, std::move(complete));
  return worker ? worker->send_display(event, std::move(complete))
                : ViewDelivery::closed;
}

auto WorkerProc::ViewReceiver::close() -> void {
  std::function<void()> notify;
  {
    std::lock_guard lock(mutex);
    worker = nullptr;
    remote = nullptr;
    notify = std::exchange(on_close, {});
  }
  if (notify) notify();
}

auto WorkerProc::ViewReceiver::reply(const WorkerViewReply& reply) -> bool {
  std::lock_guard lock(mutex);
  return worker && worker->reply_view(reply);
}

auto WorkerProc::view_receiver() -> std::weak_ptr<ViewReceiver> {
  if (!view_receiver_) {
    view_receiver_ = std::make_shared<ViewReceiver>();
    view_receiver_->worker = this;
  }
  return view_receiver_;
}

auto WorkerProc::send_display(const WorkerViewEvent& event,
                              DisplayCredit complete) -> ViewDelivery {
  if (!workerd::valid_view_event(event)) return ViewDelivery::full;
  std::lock_guard lock(display_mutex_);
  if (data_stop_.stop_requested()) return ViewDelivery::closed;
  auto& route = control_views_[event.route];
  if (route.closed) return ViewDelivery::closed;
  if (event.kind == ViewEventKind::close) {
    route.closed = true;
  } else {
    if (route.pending_bytes > workerd::kViewBudget - TSUGUMI_MESSAGE_MAX)
      return ViewDelivery::full;
    route.pending_bytes += workerd::message_cost(event.bytes.size());
  }
  route.pending.emplace_back(event, std::move(complete));
  display_ready_.notify_one();
  return ViewDelivery::accepted;
}

auto WorkerProc::reply_view(const WorkerViewReply& reply) -> bool {
  std::lock_guard lock(display_mutex_);
  if (data_stop_.stop_requested() || !awaiting_view_reply_ ||
      view_request_id_ != reply.request_id || view_reply_)
    return false;
  view_reply_ = reply;
  display_ready_.notify_one();
  return true;
}

auto WorkerProc::return_display_credit(const ViewUuid& session, size_t bytes)
    -> void {
  std::lock_guard lock(display_mutex_);
  if (data_stop_.stop_requested()) return;
  forward_credits_[session] += bytes;
  display_ready_.notify_one();
}

auto WorkerProc::write_display() -> void {
  ViewUuid previous{};
  const auto has_capacity = [](const ControlView& route) {
    return route.reverse_credit <= workerd::kViewBudget - TSUGUMI_MESSAGE_MAX;
  };
  const auto ready = [&](const auto& entry) {
    const auto& route = entry.second;
    return !route.pending.empty() &&
           (route.pending.front().first.kind == ViewEventKind::close ||
            has_capacity(route));
  };
  try {
    for (;;) {
      flatbuffers::FlatBufferBuilder b;
      DisplayCredit complete;
      {
        std::unique_lock lock(display_mutex_);
        display_ready_.wait(lock, [&] {
          return data_stop_.stop_requested() || view_reply_ ||
                 !forward_credits_.empty() ||
                 std::ranges::any_of(control_views_, ready);
        });
        if (data_stop_.stop_requested()) break;
        if (view_reply_) {
          workerd::build_view_reply(b, *view_reply_);
          view_reply_.reset();
          awaiting_view_reply_ = false;
        } else if (!forward_credits_.empty()) {
          auto credit = forward_credits_.extract(forward_credits_.begin());
          workerd::build_display_credit(b, credit.key(), credit.mapped());
        } else {
          const auto end = control_views_.end();
          auto next =
              std::find_if(control_views_.upper_bound(previous), end, ready);
          if (next == end)
            next = std::find_if(control_views_.begin(), end, ready);
          previous = next->first;
          auto& route = next->second;
          auto [event, done] = std::move(route.pending.front());
          route.pending.pop_front();
          if (event.kind == ViewEventKind::message) {
            const auto charge = workerd::message_cost(event.bytes.size());
            route.pending_bytes -= charge;
            route.reverse_credit += charge;
          }
          complete = std::move(done);
          workerd::build_view_event(b, event);
        }
      }
      try {
        std::lock_guard write(control_mutex_);
        send(control_fd_,
             {reinterpret_cast<const char*>(b.GetBufferPointer()), b.GetSize()},
             false);
      } catch (const std::exception&) {
        if (complete) complete();
        throw;
      }
      if (complete) complete();
    }
  } catch (const std::exception&) {
    {
      std::lock_guard lock(display_mutex_);
      data_stop_.request_stop();
    }
    ::shutdown(control_fd_, SHUT_RDWR);
    ::shutdown(data_fd_, SHUT_RDWR);
  }
  std::map<ViewUuid, ControlView> discarded;
  {
    std::lock_guard lock(display_mutex_);
    discarded.swap(control_views_);
  }
  for (auto& [_, route] : discarded)
    for (auto& [_, done] : route.pending)
      if (done) done();
}

}  // namespace tsugumi
