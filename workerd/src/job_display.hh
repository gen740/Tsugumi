// The listener's end of a running job's live display channel, which the
// host's status polls and view sends drain and feed.
#pragma once

#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <map>
#include <mutex>
#include <optional>
#include <thread>

#include "display_channel.hh"
#include "tsugumi/util/fd.hh"
#include "tsugumi/workerd/protocol.hh"

namespace tsugumi::workerd {

// The adapter and the project each have independent credit windows per
// session and route.
class JobDisplay {
 public:
  // Relays the listener's end of the job's socket pair.
  explicit JobDisplay(Fd&& descriptor);
  ~JobDisplay();

  // Answers a status poll: takes the host's credits and view reply, and adds
  // the next display message, a pending view request and input credits.
  auto take(R::JobStatusT& status, const R::StatusRequestT& query) -> void;
  // Queues one view event from the host; false when it is not accepted.
  auto send(const R::ViewSendRequestT& request) -> bool;
  // Closed for over ten seconds, with nothing left for the host.
  auto expired() -> bool;

 private:
  struct Outbound {
    size_t queued = 0;
    size_t credit = 0;
    uint64_t sent = 0;
    uint64_t released = 0;
  };
  struct Inbound {
    std::deque<WorkerViewEvent> pending;
    size_t queued = 0;
    size_t in_flight = 0;
    uint64_t accepted = 0, released = 0;
    bool closed = false;
  };

  auto read() -> void;
  auto write() -> void;

  Fd socket_;
  std::mutex mutex_;
  std::condition_variable ready_;
  std::deque<W::WorkerDisplayT> pending_;
  std::optional<W::WorkerDisplayT> replay_;
  uint64_t sequence_ = 0;
  std::map<ViewUuid, Outbound> outbound_;
  std::map<ViewUuid, Inbound> inbound_;
  uint64_t request_id_ = 0;
  std::optional<W::WorkerViewRequestT> request_;
  std::optional<W::WorkerViewReplyT> response_;
  bool input_ready_ = false;
  std::optional<std::chrono::steady_clock::time_point> closed_;
  std::thread reader_;
  std::thread writer_;
};

}  // namespace tsugumi::workerd
