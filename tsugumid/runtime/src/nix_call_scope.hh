// How a NixEvaluator call reaches libnix on the calling thread: its log and
// build callbacks, cancellation and deadline as Nix interrupts, and Nix's
// errors translated into the exceptions NixEvaluator promises.
#pragma once

#include <pthread.h>
#include <signal.h>

#include <condition_variable>
#include <functional>
#include <mutex>
#include <nix/store/remote-store.hh>
#include <nix/util/signals.hh>
#include <span>
#include <stop_token>
#include <string>
#include <thread>
#include <utility>

#include "nix_eval.hh"
#include "tsugumi/workerd/nix_log.hh"

namespace tsugumi::nix_eval {

// The process logger, installed by NixEvaluator::init_process.
extern NixLogSink* g_logger;

auto message(const nix::BaseError& e) -> std::string;

auto interrupted(const NixCall& c, bool* timed_out) -> bool;

auto interruption(const NixCall& call) -> NixInterrupted;

class WakeOnStop {
 public:
  WakeOnStop(const NixCall& call, std::function<void()> wake)
      : wake_(std::move(wake)), stop_(call.cancel, wake_) {
    if (call.deadline) {
      timer_ =
          std::jthread([this, deadline = *call.deadline](std::stop_token stop) {
            std::unique_lock lock(timer_mu_);
            timer_cv_.wait_until(lock, stop, deadline, [] { return false; });
            if (!stop.stop_requested()) wake_();
          });
    }
  }

 private:
  std::function<void()> wake_;
  std::stop_callback<std::function<void()>> stop_;
  std::mutex timer_mu_;
  std::condition_variable_any timer_cv_;
  std::jthread timer_;
};

class InterruptScope {
 public:
  explicit InterruptScope(std::function<bool()> check)
      : previous_(std::exchange(nix::unix::interruptCheck, std::move(check))) {}
  InterruptScope(const InterruptScope&) = delete;
  auto operator=(const InterruptScope&) -> InterruptScope& = delete;
  ~InterruptScope() { nix::unix::interruptCheck = std::move(previous_); }

 private:
  std::function<bool()> previous_;
};

class CallScope {
 public:
  explicit CallScope(const NixCall& call,
                     nix::RemoteStore* build_store = nullptr)
      : interrupt_([&call] { return interrupted(call, nullptr); }),
        wake_(call,
              [thread = pthread_self(), build_store] {
                if (build_store) build_store->shutdownConnections();
                pthread_kill(thread, SIGUSR1);
              }),
        log_line_([&call](const std::string& line) {
          call.log({std::span(&line, 1)});
        }) {
    g_logger->set_thread(call.log ? &log_line_ : nullptr);
    g_logger->set_thread_builds(call.on_build ? &call.on_build : nullptr);
  }

  ~CallScope() {
    g_logger->set_thread(nullptr);
    g_logger->set_thread_builds(nullptr);
  }

 private:
  InterruptScope interrupt_;
  WakeOnStop wake_;
  const std::function<void(const std::string&)> log_line_;
};

// Nix's errors as NixEvaluator promises them.
template <class F>
auto translated(const NixCall& call, F f) -> decltype(f()) {
  if (interrupted(call, nullptr)) throw interruption(call);
  try {
    return f();
  } catch (const nix::Interrupted&) {
    throw interruption(call);
  } catch (const nix::BaseError& e) {
    if (interrupted(call, nullptr)) throw interruption(call);
    throw std::runtime_error(message(e));
  }
}

}  // namespace tsugumi::nix_eval
