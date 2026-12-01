#include "shell.hh"

#include <fcntl.h>
#include <gtest/gtest.h>
#include <signal.h>
#include <sys/resource.h>
#include <sys/wait.h>
#include <unistd.h>

#include <cerrno>
#include <cstring>

#include "tsugumi/util/fs.hh"
#include "tsugumi/util/process.hh"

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
  auto Run(const std::string& command, uint32_t timeout = 5000) -> Output {
    return Execute(command, root.string(), timeout, cancelled);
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
// A command not on PATH runs through Nix. It fetches nixpkgs, so it runs only
// when asked: TSUGUMI_TEST_NIX_SHELL=1 (and a nix-daemon on this machine).
TEST_F(ShellTest, NixShellRunsACommandNotOnPath) {
  if (!std::getenv("TSUGUMI_TEST_NIX_SHELL"))
    GTEST_SKIP() << "Set TSUGUMI_TEST_NIX_SHELL=1 to fetch through Nix";
  const auto output =
      Run("nix --extra-experimental-features 'nix-command flakes' shell "
          "nixpkgs#hello -c hello",
          600000);
  ASSERT_TRUE(WIFEXITED(output.status)) << output.streams[1];
  EXPECT_EQ(WEXITSTATUS(output.status), 0) << output.streams[1];
  EXPECT_EQ(output.streams[0], "Hello, world!\n") << output.streams[1];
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
