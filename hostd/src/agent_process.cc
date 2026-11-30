#include "host/agent_process.hh"

#include <fcntl.h>
#include <signal.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <unistd.h>

#include <chrono>
#include <thread>

#include "host/failure.hh"
#include "tsugumi/util/log.hh"
#include "tsugumi/util/process.hh"

extern char** environ;

namespace tsugumi::host {
namespace {
constexpr auto kStopTimeout = std::chrono::seconds(30);
// The link descriptor in the Agent process.
constexpr int kLinkFd = 3;
}  // namespace

AgentProcess::AgentProcess(Options options, agent::Link::Handler handler,
                           std::function<void()> exited)
    : options_(std::move(options)),
      handler_(std::move(handler)),
      exited_(std::move(exited)) {}

AgentProcess::~AgentProcess() { Stop(); }

auto AgentProcess::Pid() const -> pid_t {
  std::lock_guard lock(mutex_);
  return pid_;
}

auto AgentProcess::Reap() -> void {
  if (pid_ <= 0) return;
  const auto until = std::chrono::steady_clock::now() + kStopTimeout;
  while (!proc::try_wait(pid_)) {
    if (std::chrono::steady_clock::now() > until) {
      log::warn("The Agent process did not stop; ending it");
      ::kill(pid_, SIGKILL);
      proc::wait(pid_);
      break;
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
  }
  pid_ = -1;
}

auto AgentProcess::Ensure() -> std::shared_ptr<agent::Link> {
  std::lock_guard lock(mutex_);
  if (stopped_)
    throw Failure(FailureCode::unavailable, "Host service is stopping");
  if (link_ && link_->Open()) return link_;
  if (link_) {
    // The previous Agent has gone away; it is started again below.
    link_.reset();
    Reap();
  }
  int ends[2];
  if (::socketpair(AF_UNIX, SOCK_STREAM, 0, ends) != 0)
    throw Failure(FailureCode::unavailable, "Cannot open the Agent link");
  ::fcntl(ends[0], F_SETFD, FD_CLOEXEC);
  ::fcntl(ends[1], F_SETFD, FD_CLOEXEC);
  proc::Spec spec;
  spec.argv = {options_.executable.string(), "--link-fd",
               std::to_string(kLinkFd), "--home-sessions",
               options_.home_sessions.string(), "--application-name",
               options_.application};
  for (char** entry = environ; entry && *entry; ++entry)
    spec.env.emplace_back(*entry);
  spec.fds = {{kLinkFd, ends[1]}};
  spec.stdout_fd = STDERR_FILENO;
  spec.stderr_fd = STDERR_FILENO;
  try {
    pid_ = proc::spawn(spec);
  } catch (const std::exception& error) {
    ::close(ends[0]);
    ::close(ends[1]);
    throw Failure(
        FailureCode::unavailable,
        std::string("Cannot start the Agent process: ") + error.what());
  }
  ::close(ends[1]);
  link_ = std::make_shared<agent::Link>(ends[0], handler_);
  link_->closed = [this] {
    if (exited_) exited_();
  };
  link_->Start();
  log::info("Started the Agent process (PID " + std::to_string(pid_) + ")");
  return link_;
}

auto AgentProcess::Start() -> void { Ensure(); }

auto AgentProcess::Call(agent::Link::Method method, std::string body,
                        std::stop_token stop) -> std::string {
  return Ensure()->Call(method, std::move(body), stop);
}

auto AgentProcess::CallRunning(agent::Link::Method method, std::string body)
    -> std::optional<std::string> {
  std::shared_ptr<agent::Link> link;
  {
    std::lock_guard lock(mutex_);
    if (!link_ || !link_->Open()) return std::nullopt;
    link = link_;
  }
  return link->Call(method, std::move(body));
}

auto AgentProcess::Stop() -> void {
  std::shared_ptr<agent::Link> link;
  {
    std::lock_guard lock(mutex_);
    if (stopped_ && !link_) return;
    stopped_ = true;
    link = std::move(link_);
  }
  if (link) link->Close();
  link.reset();
  std::lock_guard lock(mutex_);
  Reap();
}
}  // namespace tsugumi::host
