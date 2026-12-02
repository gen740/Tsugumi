#include "shell.hh"

#include <fcntl.h>
#include <gtest/gtest.h>
#include <signal.h>
#include <sys/resource.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <unistd.h>

#include <cerrno>
#include <cstring>
#include <functional>
#include <thread>

#include "../../vm/guest/src/shell_launch.hh"
#include "tsugumi/util/fs.hh"
#include "tsugumi/util/process.hh"
#include "tsugumi/util/unix_rights.hh"

namespace tsugumi::shell {
namespace {
auto Quote(const std::string& value) -> std::string {
  std::string quoted = "'";
  for (const char c : value)
    quoted += c == '\'' ? std::string("'\\''") : std::string(1, c);
  return quoted + "'";
}
class ShellTest : public testing::Test {
 protected:
  std::filesystem::path root;
  std::atomic<bool> cancelled = false;
  auto SetUp() -> void override {
    auto pattern =
        (std::filesystem::temp_directory_path() / "tsugumi-shell-test-XXXXXX")
            .string();
    ASSERT_NE(::mkdtemp(pattern.data()), nullptr);
    root = std::filesystem::canonical(pattern);
    fs::write_atomic(root / "note", "original");
    std::filesystem::create_directory(root / "control");
    fs::write_atomic(root / "control/token", "secret");
  }
  auto TearDown() -> void override {
    std::filesystem::remove_all(root);
  }
  auto Run(const std::string& command) -> Output {
    return Execute(command, root.string(), cancelled);
  }
  // Runs `command`, cancelling it after `delay` as a person or turn would.
  auto RunCancelled(const std::string& command,
                    std::chrono::milliseconds delay) -> Output {
    std::thread cancel([&] {
      std::this_thread::sleep_for(delay);
      cancelled = true;
    });
    auto output = Run(command);
    cancel.join();
    return output;
  }
};
// The command has no sandbox of its own: it runs as this process's user and
// reaches what that user can, here its own control folder.
TEST_F(ShellTest, RunsAsTheServicesUserWithItsAccess) {
  const auto output = Run("printf changed > note; cat control/token; id -u");
  EXPECT_EQ(WEXITSTATUS(output.status), 0) << output.streams[1];
  EXPECT_EQ(output.streams[0], "secret" + std::to_string(::getuid()) + "\n");
  EXPECT_EQ(fs::read_file(root / "note"), "changed");
}
// The environment is the VM's for a project: PATH and Nix through the
// daemon, not the service's own settings.
TEST_F(ShellTest, PassesTheProjectEnvironmentOnly) {
  ASSERT_EQ(::setenv("NIX_REMOTE", "daemon", 1), 0);
  ASSERT_EQ(::setenv("TSUGUMI_EXECUTION_BROKER", "vsock:1027", 1), 0);
  const auto output = Run(
      "test \"$NIX_REMOTE\" = daemon && test -z \"$TSUGUMI_EXECUTION_BROKER\" "
      "&& test \"$PATH\" = " + Quote(std::getenv("PATH")));
  ::unsetenv("TSUGUMI_EXECUTION_BROKER");
  EXPECT_EQ(WEXITSTATUS(output.status), 0) << output.streams[1];
}
// A command has no time limit of its own; cancelling ends it, even one that
// ignores TERM, and one that wants a limit uses `timeout`.
TEST_F(ShellTest, OnlyCancellingOrItsOwnTimeoutEndsACommand) {
  const auto ignoring = RunCancelled("trap '' TERM; while :; do :; done",
                                     std::chrono::milliseconds(300));
  EXPECT_TRUE(ignoring.cancelled);
  ASSERT_TRUE(WIFSIGNALED(ignoring.status));
  EXPECT_EQ(WTERMSIG(ignoring.status), SIGKILL);
  cancelled = false;
  const auto limited = Run("timeout 0.2 sleep 20");
  EXPECT_FALSE(limited.cancelled);
  ASSERT_TRUE(WIFEXITED(limited.status));
  EXPECT_EQ(WEXITSTATUS(limited.status), 124);
}
// A command not on PATH runs through Nix. It fetches nixpkgs, so it runs only
// when asked: TSUGUMI_TEST_NIX_SHELL=1 (and a nix-daemon on this machine).
TEST_F(ShellTest, NixShellRunsACommandNotOnPath) {
  if (!std::getenv("TSUGUMI_TEST_NIX_SHELL"))
    GTEST_SKIP() << "Set TSUGUMI_TEST_NIX_SHELL=1 to fetch through Nix";
  const auto output =
      Run("nix --extra-experimental-features 'nix-command flakes' shell "
          "nixpkgs#hello -c hello");
  ASSERT_TRUE(WIFEXITED(output.status)) << output.streams[1];
  EXPECT_EQ(WEXITSTATUS(output.status), 0) << output.streams[1];
  EXPECT_EQ(output.streams[0], "Hello, world!\n") << output.streams[1];
}
// tsugumi-vmd's side of /run/tsugumi-shell (shell_launch.hh) for one
// command, without what only the guest has (its namespaces and the switch to
// the project's shell user): the request, the two descriptors and the reply.
class FakeVmd {
 public:
  using Serve = std::function<void(int, vm_guest::ShellCall&)>;
  FakeVmd(const std::filesystem::path& socket, Serve serve) : path_(socket) {
    listener_ = ::socket(AF_UNIX, SOCK_STREAM, 0);
    sockaddr_un address{};
    address.sun_family = AF_UNIX;
    std::strncpy(address.sun_path, path_.c_str(), sizeof address.sun_path - 1);
    EXPECT_EQ(::bind(listener_, reinterpret_cast<sockaddr*>(&address),
                     sizeof address),
              0);
    EXPECT_EQ(::listen(listener_, 1), 0);
    EXPECT_EQ(::setenv("TSUGUMI_VM_SHELL", path_.c_str(), 1), 0);
    thread_ = std::thread([this, serve = std::move(serve)] {
      const int conn = ::accept(listener_, nullptr, nullptr);
      if (conn < 0) return;
      auto call = vm_guest::ReadShellCall(conn);
      received_ = call.has_value();
      if (call) serve(conn, *call);
      ::close(conn);
    });
  }
  ~FakeVmd() {
    ::unsetenv("TSUGUMI_VM_SHELL");
    ::shutdown(listener_, SHUT_RDWR);
    thread_.join();
    ::close(listener_);
    std::filesystem::remove(path_);
  }
  auto Received() const -> bool { return received_; }
  static auto Reply(int conn, int status, const std::string& error = "")
      -> void {
    vm_guest::shell_wire::ShellReplyT reply;
    reply.status = status;
    reply.error = error;
    const auto bytes = vm_guest::EncodeShellReply(reply);
    ASSERT_EQ(::write(conn, bytes.data(), bytes.size()),
              static_cast<ssize_t>(bytes.size()));
  }

 private:
  std::filesystem::path path_;
  int listener_ = -1;
  std::thread thread_;
  std::atomic<bool> received_ = false;
};

// In the shared VM the core never runs a command itself: vmd runs it as the
// project's shell user and writes to the core's pipes.
TEST_F(ShellTest, InTheVmTheShellServiceRunsTheCommand) {
  FakeVmd vmd(root / "s", [&](int conn, vm_guest::ShellCall& call) {
    EXPECT_EQ(call.request.command, "printf x");
    EXPECT_EQ(call.request.cwd, root.string());
    EXPECT_EQ(::write(call.out, "out", 3), 3);
    EXPECT_EQ(::write(call.err, "err", 3), 3);
    ::close(call.out);
    ::close(call.err);
    FakeVmd::Reply(conn, 3 << 8);
  });
  const auto output = Run("printf x");
  EXPECT_TRUE(vmd.Received());
  ASSERT_TRUE(WIFEXITED(output.status));
  EXPECT_EQ(WEXITSTATUS(output.status), 3);
  EXPECT_EQ(output.streams[0], "out");
  EXPECT_EQ(output.streams[1], "err");
  EXPECT_FALSE(output.cancelled);
}

// The core ends a command by closing its side for writing; vmd ends the
// process group and still answers with the status.
TEST_F(ShellTest, InTheVmCancellingClosesTheConnectionAndKeepsTheStatus) {
  FakeVmd vmd(root / "s", [&](int conn, vm_guest::ShellCall& call) {
    char byte;
    EXPECT_EQ(::read(conn, &byte, 1), 0);
    ::close(call.out);
    ::close(call.err);
    FakeVmd::Reply(conn, SIGTERM);
  });
  const auto output =
      RunCancelled("sleep 20", std::chrono::milliseconds(300));
  EXPECT_TRUE(output.cancelled);
  ASSERT_TRUE(WIFSIGNALED(output.status));
  EXPECT_EQ(WTERMSIG(output.status), SIGTERM);
}

TEST_F(ShellTest, InTheVmACommandThatDidNotRunFails) {
  FakeVmd vmd(root / "s", [&](int conn, vm_guest::ShellCall& call) {
    ::close(call.out);
    ::close(call.err);
    FakeVmd::Reply(conn, -1, "the command did not start");
  });
  EXPECT_THROW(Run("true"), std::runtime_error);
}

// vmd takes a command only with both of its descriptors, and only from a
// running project's core.
TEST(ShellLaunch, ARequestNeedsItsTwoDescriptorsAndACoreCaller) {
  int pair[2];
  ASSERT_EQ(::socketpair(AF_UNIX, SOCK_STREAM, 0, pair), 0);
  flatbuffers::FlatBufferBuilder builder;
  builder.FinishSizePrefixed(
      vm_guest::shell_wire::CreateShellRequestDirect(builder, "true", "/"));
  const std::string frame(
      reinterpret_cast<const char*>(builder.GetBufferPointer()),
      builder.GetSize());
  const int null = ::open("/dev/null", O_WRONLY);
  ASSERT_TRUE(unix_rights::Send(pair[0], frame, {null}));
  EXPECT_FALSE(vm_guest::ReadShellCall(pair[1]).has_value());
  ASSERT_TRUE(unix_rights::Send(pair[0], frame, {null, null}));
  const auto call = vm_guest::ReadShellCall(pair[1]);
  ASSERT_TRUE(call.has_value());
  EXPECT_EQ(call->request.command, "true");
  ::close(call->out);
  ::close(call->err);
  ::close(null);
  ::close(pair[0]);
  ::close(pair[1]);
  EXPECT_TRUE(vm_guest::IsProjectCore("0::/tsugumi/abc/core", "abc"));
  EXPECT_FALSE(vm_guest::IsProjectCore("0::/tsugumi/abc/card-1", "abc"));
  EXPECT_FALSE(vm_guest::IsProjectCore("0::/tsugumi/abcd/core", "abc"));
}

TEST_F(ShellTest, ChildSetupFailuresReportTheOperationPathAndErrno) {
  const auto diagnostic = root / "setup-error";
  const auto missing = (root / "missing").string();
  for (const bool missing_cwd : {true, false}) {
    const int fd = ::open(diagnostic.c_str(),
                          O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
    ASSERT_GE(fd, 0);
    proc::Spec spec;
    spec.argv = {missing};
    spec.cwd = missing_cwd ? missing : root.string();
    spec.stderr_fd = fd;
    EXPECT_THROW(proc::spawn(spec), std::runtime_error);
    ::close(fd);
    const auto text = fs::read_file_or_throw(diagnostic);
    EXPECT_TRUE(text.contains(missing_cwd ? "chdir " : "execve "));
    EXPECT_TRUE(text.contains(missing));
    EXPECT_TRUE(text.contains(std::strerror(ENOENT)));
  }
}
#ifdef __linux__
TEST_F(ShellTest, ReportsStartupErrorWithHighMappedDescriptor) {
  constexpr int child_fd = 1100;
  rlimit limit{};
  ASSERT_EQ(::getrlimit(RLIMIT_NOFILE, &limit), 0);
  const auto required = static_cast<rlim_t>(child_fd + 3);
  struct RestoreLimit {
    rlimit old;
    bool changed = false;
    ~RestoreLimit() {
      if (changed) EXPECT_EQ(::setrlimit(RLIMIT_NOFILE, &old), 0);
    }
  } restore{limit};
  if (limit.rlim_cur < required) {
    if (limit.rlim_max < required) GTEST_SKIP() << "descriptor limit too low";
    limit.rlim_cur = required;
    ASSERT_EQ(::setrlimit(RLIMIT_NOFILE, &limit), 0);
    restore.changed = true;
  }
  const auto diagnostic = root / "startup-error";
  const int fd = ::open(diagnostic.c_str(), O_WRONLY | O_CREAT | O_CLOEXEC, 0600);
  ASSERT_GE(fd, 0);
  proc::Spec spec;
  spec.argv = {(root / "missing-executable").string()};
  spec.stderr_fd = fd;
  spec.fds = {{child_fd, fd}};
  EXPECT_THROW({ proc::wait(proc::spawn(spec)); }, std::runtime_error);
  ::close(fd);
  EXPECT_TRUE(fs::read_file_or_throw(diagnostic).contains("execve "));
}
#endif

TEST(Process, LostChildHasNoExitStatus) {
  const auto pid = getpid();  // This process is never its own child.
  EXPECT_EQ(proc::try_wait(pid), -1);
  EXPECT_EQ(proc::wait(pid), -1);
  EXPECT_FALSE(proc::exited_ok(proc::wait(pid)));
}

TEST(Process, EnforcesDeadlineAfterOutputCloses) {
  using namespace std::chrono_literals;
  proc::Spec spec;
  spec.argv = {"/bin/sh", "-c",
               "trap '' TERM; exec 1>&- 2>&-; exec /bin/sleep 3"};
  const auto result = proc::run(spec, nullptr,
                                std::chrono::steady_clock::now() + 500ms,
                                {}, std::nullopt, 50ms);
  EXPECT_TRUE(result.timed_out);
  ASSERT_TRUE(WIFSIGNALED(result.status));
  EXPECT_EQ(WTERMSIG(result.status), SIGKILL);
}

TEST(Process, AStoppedChildWithClosedOutputStillHasADeadline) {
  using namespace std::chrono_literals;
  proc::Spec spec;
  // The helper resumes the child eventually so a regression fails the
  // assertions without leaving a stopped process behind.
  spec.argv = {"/bin/sh", "-c",
               "trap '' TERM; "
               "(/bin/sleep 2; kill -CONT \"$$\") >/dev/null 2>&1 & "
               "exec 1>&- 2>&-; kill -STOP \"$$\"; exit 42"};
  const auto result =
      proc::run(spec, nullptr, std::chrono::steady_clock::now() + 500ms, {},
                std::nullopt, 50ms);
  EXPECT_TRUE(result.timed_out);
  ASSERT_TRUE(WIFSIGNALED(result.status));
  EXPECT_EQ(WTERMSIG(result.status), SIGKILL);
}

}  // namespace
}  // namespace tsugumi::shell
