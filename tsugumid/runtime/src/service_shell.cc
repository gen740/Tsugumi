#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <cerrno>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <memory>
#include <stdexcept>

#include "service.hh"
#include "shell.hh"
#include "tsugumi/util/fs.hh"
#include "tsugumi/protocol/vm_project_generated.h"
#include "tsugumi/util/process.hh"
#include "tsugumi/util/unix_rights.hh"

namespace tsugumi {
namespace {

namespace R = Tsugumi::RPC;
using FBB = flatbuffers::FlatBufferBuilder;
using Clock = std::chrono::steady_clock;

struct Pipe {
  int read = -1;
  int write = -1;
  Pipe() {
    int fds[2];
    if (::pipe(fds) != 0)
      throw std::runtime_error("cannot create shell output pipe");
    read = fds[0];
    write = fds[1];
    ::fcntl(read, F_SETFD, FD_CLOEXEC);
    ::fcntl(write, F_SETFD, FD_CLOEXEC);
    ::fcntl(read, F_SETFL, ::fcntl(read, F_GETFL) | O_NONBLOCK);
  }
  Pipe(const Pipe&) = delete;
  auto operator=(const Pipe&) -> Pipe& = delete;
  ~Pipe() {
    if (read >= 0) ::close(read);
    if (write >= 0) ::close(write);
  }
  auto CloseWriter() -> void {
    ::close(write);
    write = -1;
  }
};

// A running command: its wait status once it ended, and how to end it early.
class Command {
 public:
  virtual ~Command() = default;
  virtual auto Status() -> std::optional<int> = 0;
  virtual auto Terminate() -> void = 0;  // once, on cancellation
  virtual auto Kill() -> void = 0;       // 250 ms later
  virtual auto Ended() -> void = 0;      // after the status
};

// A child of this process, as this process's user (outside the shared VM:
// the tests' native service).
class LocalCommand final : public Command {
 public:
  explicit LocalCommand(const proc::Spec& spec) : pid_(proc::spawn(spec)) {}
  ~LocalCommand() override {
    if (!reaped_) {
      proc::kill_group(pid_, SIGKILL);
      proc::wait(pid_);
    }
  }
  auto Status() -> std::optional<int> override {
    auto status = proc::try_wait(pid_);
    if (!status) return std::nullopt;
    reaped_ = true;
    if (*status < 0) throw std::runtime_error(proc::describe(*status));
    return status;
  }
  auto Terminate() -> void override { proc::kill_group(pid_, SIGTERM); }
  auto Kill() -> void override { proc::kill_group(pid_, SIGKILL); }
  // Background children do not outlive a command. A pipe inherited by
  // another process cannot keep the RPC waiting indefinitely either.
  auto Ended() -> void override { proc::kill_group(pid_, SIGKILL); }

 private:
  pid_t pid_;
  bool reaped_ = false;
};

// In the shared VM, tsugumi-vmd runs the command as the project's shell
// user, which cannot open this service's private files (its RPC socket, the
// broker capability, run history and scratch). One connection is one
// command (protocol/vm_project.fbs): closing it for writing ends the command,
// and vmd ends its process group whenever it ends.
class VmCommand final : public Command {
 public:
  VmCommand(const std::string& socket, const std::string& command,
            const std::string& cwd, int out, int err) {
    sockaddr_un address{};
    if (socket.size() >= sizeof address.sun_path)
      throw std::runtime_error("invalid VM shell socket");
    address.sun_family = AF_UNIX;
    std::memcpy(address.sun_path, socket.c_str(), socket.size() + 1);
    fd_ = ::socket(AF_UNIX, SOCK_STREAM, 0);
    if (fd_ < 0) throw std::runtime_error("cannot open the VM shell socket");
    ::fcntl(fd_, F_SETFD, FD_CLOEXEC);
#ifdef SO_NOSIGPIPE
    const int on = 1;
    ::setsockopt(fd_, SOL_SOCKET, SO_NOSIGPIPE, &on, sizeof on);
#endif
    if (::connect(fd_, reinterpret_cast<sockaddr*>(&address),
                  sizeof address) != 0) {
      ::close(fd_);
      throw std::runtime_error("cannot reach the VM's shell service");
    }
    flatbuffers::FlatBufferBuilder builder;
    builder.FinishSizePrefixed(Tsugumi::VMProject::CreateShellRequestDirect(
        builder, command.c_str(), cwd.c_str()));
    const std::string frame(
        reinterpret_cast<const char*>(builder.GetBufferPointer()),
        builder.GetSize());
    if (!unix_rights::Send(fd_, frame, {out, err})) {
      ::close(fd_);
      throw std::runtime_error("cannot send the command to the VM");
    }
    ::fcntl(fd_, F_SETFL, ::fcntl(fd_, F_GETFL) | O_NONBLOCK);
  }
  ~VmCommand() override { ::close(fd_); }
  auto Status() -> std::optional<int> override {
    char buffer[512];
    for (;;) {
      const auto count = ::read(fd_, buffer, sizeof buffer);
      if (count > 0) {
        reply_.append(buffer, static_cast<size_t>(count));
        continue;
      }
      if (count < 0 && errno == EINTR) continue;
      if (count < 0 && errno == EAGAIN) break;
      if (count < 0) throw std::runtime_error("lost the VM's shell service");
      // End of stream: the reply is complete or never comes.
      if (!Complete())
        throw std::runtime_error("the VM ended the command without a status");
      break;
    }
    if (!Complete()) return std::nullopt;
    flatbuffers::Verifier verifier(
        reinterpret_cast<const uint8_t*>(reply_.data()), reply_.size());
    if (!verifier.VerifySizePrefixedBuffer<Tsugumi::VMProject::ShellReply>(
            nullptr))
      throw std::runtime_error("invalid reply from the VM's shell service");
    const auto* reply =
        flatbuffers::GetSizePrefixedRoot<Tsugumi::VMProject::ShellReply>(
            reply_.data());
    if (reply->error() && reply->error()->size())
      throw std::runtime_error(reply->error()->str());
    return reply->status();
  }
  auto Terminate() -> void override { ::shutdown(fd_, SHUT_WR); }
  auto Kill() -> void override {}   // vmd sends KILL 250 ms after TERM
  auto Ended() -> void override {}  // vmd ends the process group

 private:
  auto Complete() const -> bool {
    if (reply_.size() < sizeof(uint32_t)) return false;
    const auto size = flatbuffers::ReadScalar<uint32_t>(reply_.data());
    if (size == 0 || size > 4096)
      throw std::runtime_error("invalid reply from the VM's shell service");
    return reply_.size() >= sizeof(uint32_t) + size;
  }
  int fd_ = -1;
  std::string reply_;
};

}  // namespace

auto shell::Execute(const std::string& command, const std::string& cwd,
                    const std::atomic<bool>& cancelled,
                    const std::filesystem::path& output_prefix) -> Output {
  Pipe out;
  Pipe err;
  proc::Spec spec;
  spec.argv = {TSUGUMI_BASH, "--noprofile", "--norc", "-c", command};
  spec.cwd = cwd;
  spec.stdout_fd = out.write;
  spec.stderr_fd = err.write;
  // The command has no sandbox of its own: the shared VM and the permissions
  // inside it are the boundary (docs/design/security.md). In the VM, vmd runs
  // it as the project's shell user with the VM's environment for a project
  // (Nix through the daemon). Elsewhere it runs as this process's user with
  // the same variables, and none of the service's own settings.
  spec.env = {std::string("PATH=") +
              (std::getenv("PATH") ? std::getenv("PATH") : "/usr/bin:/bin")};
  for (const char* key :
       {"HOME", "TMPDIR", "USER", "LANG", "NIX_REMOTE", "NIX_SSL_CERT_FILE",
        "SSL_CERT_FILE", "TSUGUMI_PROJECT_ID"})
    if (const char* value = std::getenv(key))
      spec.env.push_back(std::string(key) + "=" + value);
  std::array<std::ofstream, 2> logs;
  if (!output_prefix.empty()) {
    for (size_t index = 0; index < 2; ++index) {
      logs[index].open(
          output_prefix.string() + (index ? ".stderr" : ".stdout"),
          std::ios::binary | std::ios::trunc);
      if (!logs[index])
        throw std::runtime_error("cannot preserve shell output");
    }
  }
  std::unique_ptr<Command> child;
  if (const char* vm = std::getenv("TSUGUMI_VM_SHELL"); vm && *vm)
    child = std::make_unique<VmCommand>(vm, command, cwd, out.write, err.write);
  else
    child = std::make_unique<LocalCommand>(spec);
  bool reaped = false;
  out.CloseWriter();
  err.CloseWriter();
  Output result;
  std::optional<Clock::time_point> kill_at;
  std::optional<Clock::time_point> drain_until;
  std::array<bool, 2> open{true, true};
  constexpr size_t kOutputLimit = 262144;
  while (true) {
    const auto now = Clock::now();
    if (!kill_at && !reaped && cancelled.load()) {
      result.cancelled = true;
      child->Terminate();
      // A command can ignore TERM.
      kill_at = now + std::chrono::milliseconds(250);
    }
    if (!reaped && kill_at && now >= *kill_at) child->Kill();
    if (!reaped) {
      if (auto status = child->Status()) {
        reaped = true;
        result.status = *status;
        child->Ended();
        drain_until = now + std::chrono::milliseconds(100);
      }
    }
    if (reaped && !open[0] && !open[1]) break;
    if (reaped && now >= *drain_until) {
      for (size_t index = 0; index < 2; ++index)
        result.truncated[index] = result.truncated[index] || open[index];
      break;
    }
    pollfd fds[2] = {{open[0] ? out.read : -1, POLLIN, 0},
                     {open[1] ? err.read : -1, POLLIN, 0}};
    if (::poll(fds, 2, 20) < 0 && errno != EINTR)
      throw std::runtime_error("shell output poll failed");
    for (size_t index = 0; index < 2; ++index) {
      if (!open[index] || !(fds[index].revents & (POLLIN | POLLHUP | POLLERR)))
        continue;
      // Read at most one chunk per stream per iteration: a writer flooding a
      // pipe must not starve cancellation checks.
      char buffer[8192];
      const auto count = ::read(fds[index].fd, buffer, sizeof buffer);
      if (count == 0)
        open[index] = false;
      else if (count > 0) {
        auto& output = result.streams[index];
        const auto length = static_cast<size_t>(count);
        if (logs[index].is_open()) {
          logs[index].write(buffer, count);
          if (!logs[index])
            throw std::runtime_error("cannot preserve shell output");
        }
        if (output.size() + length <= kOutputLimit)
          output.append(buffer, length);
        else {
          // Keep the beginning and the most recent end, even without newlines.
          const auto head = kOutputLimit / 2;
          std::string tail = output.substr(head);
          tail.append(buffer, length);
          if (tail.size() > head) tail.erase(0, tail.size() - head);
          output.resize(head);
          output += tail;
          result.truncated[index] = true;
        }
      } else if (errno != EAGAIN && errno != EINTR) {
        throw std::runtime_error("cannot read shell output");
      }
    }
  }
  return result;
}

namespace {

auto ShellReceipt(FBB& b, const std::string& operation, R::ReceiptValue type,
                  flatbuffers::Offset<void> value) -> std::string {
  const auto receipt =
      R::CreateOperationReceipt(b, b.CreateString(operation), type, value);
  b.Finish(receipt);
  return {reinterpret_cast<const char*>(b.GetBufferPointer()), b.GetSize()};
}

}  // namespace

auto Service::dispatch_shell(RequestIn req) -> void {
  const auto key = std::make_pair(req.conn, req.request_id);
  auto cancelled = std::make_shared<std::atomic<bool>>(false);
  {
    std::lock_guard lock(cancellations_mu_);
    if (shell_stopping_) {
      fail(req, FailureData::make(FailureKind::cancelled,
                                  "the project is stopping"));
      return;
    }
    shell_cancellations_[key] = cancelled;
  }
  const bool accepted = req.submit(*shell_lane_, [this, req, cancelled,
                                                  key]() mutable {
    auto cleanup = [&](void*) {
      std::lock_guard lock(cancellations_mu_);
      shell_cancellations_.erase(key);
    };
    std::unique_ptr<void, decltype(cleanup)> guard(this, cleanup);
    try {
      if (cancelled->load())
        throw Failed(FailureKind::cancelled,
                     "the shell request was cancelled before starting");
      project_shell(req, *cancelled);
    } catch (const Failed& error) {
      fail(req, error.failure);
    } catch (const std::exception& error) {
      fail(req, FailureData::make(FailureKind::internal_error, error.what()));
    }
  });
  if (!accepted) {
    std::lock_guard lock(cancellations_mu_);
    shell_cancellations_.erase(key);
    fail(req, FailureData::make(FailureKind::busy,
                                "the shell request queue is full"));
  }
}

auto Service::project_shell(RequestIn& req, const std::atomic<bool>& cancelled)
    -> void {
  if (!opts_.project_shell)
    throw Failed(FailureKind::unsupported,
                 "shell commands are available only in a launcher-enabled "
                 "isolated project environment");
  if (::geteuid() == 0)
    throw Failed(FailureKind::permission_denied,
                 "shell commands must run as an unprivileged project user");
  const auto* request = project_request(req)->value_as_ProjectShellRequest();
  const auto command = request->command()->str();
  // No time limit of its own: a command ends when it exits or is cancelled
  // (a command that wants a limit runs under `timeout`).
  if (command.empty() || command.size() > 65536 || command.contains('\0'))
    throw Failed(FailureKind::invalid_request,
                 "command must contain 1 to 65536 bytes without NUL");
  const auto operation = request->op_id()->str();
  const auto digest = request_digest(project_request(req));
  if (replay_or_join(req, operation, "shell", digest)) return;
  // Save an uncertainty receipt BEFORE spawning. If this daemon crashes, a
  // retry can report uncertainty but can never execute the command twice.
  FBB marker;
  const auto failure = wire::failure(
      marker, FailureData::make(
                  FailureKind::interrupted,
                  "shell command started but no final result was recorded; "
                  "inspect its effects before starting a new operation"));
  const auto started = ShellReceipt(marker, operation, R::ReceiptValue::Failure,
                                    failure.Union());
  bool recorded = false;
  try {
    history_->write_sync([&](sql::Db& db) {
      History::put_receipt(db, operation, "shell", digest, started);
    });
    recorded = true;
    auto cwd = opts_.root;
    std::filesystem::path output_prefix;
    if (request->working_directory()) {
      const auto relative = request->working_directory()->str();
      if (!fs::valid_relative_path(relative) ||
          !fs::resolves_inside(opts_.root, opts_.root / relative))
        throw Failed(FailureKind::invalid_path, "invalid shell workspace");
      cwd /= relative;
    }
    if (request->output_prefix()) {
      const auto path = request->output_prefix()->str();
      if (!fs::valid_relative_path(path) ||
          !fs::resolves_inside(opts_.root, opts_.root / path))
        throw Failed(FailureKind::invalid_path, "invalid shell output path");
      output_prefix = opts_.root / path;
    }
    struct SymlinkCleanup {
      std::vector<std::filesystem::path> links;
      ~SymlinkCleanup() {
        std::error_code ec;
        for (const auto& link : links) std::filesystem::remove(link, ec);
      }
    } symlink_cleanup;
    // Named folders (attached folders, scratch) appear in the workspace as
    // links while the command runs.
    if (request->mounts())
      for (const auto* mount : *request->mounts()) {
        auto source = mount->project_relative()
                          ? opts_.root / mount->path()->str()
                          : std::filesystem::path(mount->path()->str());
        source = std::filesystem::canonical(source);
        const auto name = mount->name()->str();
        if (!fs::valid_relative_path(name) ||
            !fs::resolves_inside(cwd, cwd / name))
          throw Failed(FailureKind::invalid_path, "invalid shell mount name");
        const auto target = cwd / name;
        std::filesystem::remove(target);
        std::filesystem::create_directory_symlink(source, target);
        symlink_cleanup.links.push_back(target);
      }
    const auto output =
        shell::Execute(command, cwd.string(), cancelled, output_prefix);
    FBB builder;
    const auto out = builder.CreateVector(
        reinterpret_cast<const uint8_t*>(output.streams[0].data()),
        output.streams[0].size());
    const auto err = builder.CreateVector(
        reinterpret_cast<const uint8_t*>(output.streams[1].data()),
        output.streams[1].size());
    const auto result = R::CreateProjectShellResult(
        builder, out, err,
        WIFEXITED(output.status) ? WEXITSTATUS(output.status) : -1,
        WIFSIGNALED(output.status) ? WTERMSIG(output.status) : 0,
        output.cancelled, output.truncated[0],
        output.truncated[1],
        request->output_prefix()
            ? builder.CreateString(request->output_prefix()->str())
            : 0);
    const auto bytes =
        ShellReceipt(builder, operation, R::ReceiptValue::ProjectShellResult,
                     result.Union());
    history_->write_sync([&](sql::Db& db) {
      History::put_receipt(db, operation, "shell", digest, bytes);
    });
    finish_op(operation, bytes);
    reply(req, receipt_reply(req.request_id, bytes, false));
  } catch (...) {
    // Once spawning was possible, keep the durable uncertainty marker even
    // if saving the final result failed. Do not make this operation retryable.
    if (recorded)
      finish_op(operation, started);
    else
      store_failure_receipt(
          operation, "shell", digest,
          FailureData::make(FailureKind::persistence_failed,
                            "cannot record shell operation before execution"));
    throw;
  }
}

}  // namespace tsugumi
