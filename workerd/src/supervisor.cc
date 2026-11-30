// Job supervision: the detached supervisor each running job has, its identity
// and lock, and the namespaces and cgroup its invocation runs in.
#include "supervisor.hh"

#include <fcntl.h>
#include <linux/magic.h>
#include <signal.h>
#include <spawn.h>
#include <sys/file.h>
#include <sys/prctl.h>
#include <sys/stat.h>
#include <sys/statfs.h>
#include <sys/syscall.h>
#include <sys/wait.h>
#include <unistd.h>

#include <array>
#include <cerrno>
#include <cstring>
#include <fstream>
#include <sstream>
#include <stdexcept>
#include <system_error>
#include <vector>

#include "remote_log.hh"
#include "tsugumi/util/crypto.hh"
#include "tsugumi/util/fs.hh"
#include "tsugumi/workerd/worker_proc.hh"

extern char** environ;

namespace tsugumi::workerd {

namespace {
// Runs the rest of its command line as PID 1 of new user, mount and PID
// namespaces, which end with the process that started it.
constexpr std::array<const char*, 7> kUnshare{
    "unshare", "--map-current-user",   "--pid",
    "--fork",  "--kill-child=SIGKILL", "--mount-proc",
    "--"};
}  // namespace

auto boot() -> std::string {
  return fs::read_file_or_throw("/proc/sys/kernel/random/boot_id");
}
auto process_start(pid_t pid) -> uint64_t {
  const auto raw =
      fs::read_file_or_throw("/proc/" + std::to_string(pid) + "/stat");
  const auto close = raw.rfind(')');
  if (close == std::string::npos)
    throw std::runtime_error("invalid process identity");
  std::istringstream fields(raw.substr(close + 2));
  std::string field;
  for (unsigned i = 0; i < 20; ++i)
    if (!(fields >> field))
      throw std::runtime_error("invalid process identity");
  return std::stoull(field);
}
auto process_fd(pid_t pid) -> Fd {
  return Fd(static_cast<int>(::syscall(SYS_pidfd_open, pid, 0)));
}
auto supervisor_process(const Record& state) -> Fd {
  if (state.pid <= 1 || state.boot != boot()) return {};
  const auto pid = static_cast<pid_t>(state.pid);
  auto fd = process_fd(pid);
  if (fd.value >= 0) {
    try {
      if (process_start(pid) == state.start) return fd;
    } catch (const std::exception&) { /* The recorded process already exited. */
    }
  }
  return {};
}
auto notify_cancel(const Record& state) -> void {
  const auto pidfd = supervisor_process(state);
  if (pidfd.value >= 0 &&
      ::syscall(SYS_pidfd_send_signal, pidfd.value, SIGUSR1, nullptr, 0) != 0 &&
      errno != ESRCH)
    log("cannot notify execution supervisor: " +
        std::string(std::strerror(errno)));
}
namespace {
auto cgroup_write(const stdfs::path& path, const std::string& value) -> void {
  std::ofstream file(path);
  file << value;
  file.close();
  if (!file) throw std::runtime_error("cannot configure delegated job cgroup");
}
}  // namespace
auto check_cgroups(const stdfs::path& root) -> void {
  if (root.empty()) return;
  struct statfs s{};
  struct stat st{};
  if (!root.is_absolute() || ::statfs(root.c_str(), &s) != 0 ||
      s.f_type != CGROUP2_SUPER_MAGIC || ::stat(root.c_str(), &st) != 0 ||
      st.st_uid != ::geteuid())
    throw std::runtime_error(
        "--cgroup-root must be an owned delegated cgroup v2 subtree");
  cgroup_write(root / "cgroup.subtree_control", "+cpu +memory");
  const auto enabled = fs::read_file_or_throw(root / "cgroup.subtree_control");
  if (!enabled.contains("cpu") || !enabled.contains("memory"))
    throw std::runtime_error(
        "cgroup CPU and memory controllers were not enabled");
}
auto cgroup_path(const stdfs::path& root, const Journal& journal,
                 const Sha256Hex& job) -> stdfs::path {
  if (root.empty()) return {};
  return root / ("tsugumi-" + crypto::sha256_hex(journal.root().string() +
                                                 std::string(job.view()))
                                  .substr(0, 32));
}
auto supervisor_lock(const Journal& journal, const Sha256Hex& job,
                     bool notify_on_exit) -> Fd {
  const int mode = notify_on_exit ? O_RDWR : O_RDONLY;
  return Fd(::open(journal.supervisor_lock_path(job).c_str(),
                   mode | O_CREAT | O_CLOEXEC | O_NOFOLLOW, 0600));
}
auto try_supervisor_lock(const Fd& lock) -> bool {
  if (lock.value < 0) throw std::runtime_error("cannot open supervisor lock");
  int rc;
  do {
    rc = ::flock(lock.value, LOCK_EX | LOCK_NB);
  } while (rc != 0 && errno == EINTR);
  if (rc == 0) return true;
  if (errno == EWOULDBLOCK) return false;
  throw std::system_error(errno, std::generic_category(),
                          "cannot acquire supervisor lock");
}

auto check_namespace(const std::string& self) -> void {
  std::vector<std::string> args(kUnshare.begin(), kUnshare.end());
  args.insert(args.end(), {self, "--check-namespace"});
  std::vector<char*> argv;
  for (auto& arg : args) argv.push_back(arg.data());
  argv.push_back(nullptr);
  posix_spawn_file_actions_t actions;
  posix_spawn_file_actions_init(&actions);
  posix_spawn_file_actions_addopen(&actions, 0, "/dev/null", O_RDONLY, 0);
  posix_spawn_file_actions_addopen(&actions, 1, "/dev/null", O_WRONLY, 0);
  pid_t pid = -1;
  const auto rc =
      ::posix_spawnp(&pid, argv[0], &actions, nullptr, argv.data(), environ);
  posix_spawn_file_actions_destroy(&actions);
  if (rc != 0)
    throw std::runtime_error("cannot start the unshare namespace launcher");
  int status = 0;
  pid_t done;
  do {
    done = ::waitpid(pid, &status, 0);
  } while (done < 0 && errno == EINTR);
  if (done < 0) throw std::runtime_error("cannot wait for namespace check");
  if (!WIFEXITED(status) || WEXITSTATUS(status) != 0)
    throw std::runtime_error(
        "remote worker requires unprivileged user, mount and PID namespaces");
}

auto supervise(const std::string& self, const stdfs::path& root,
               const Sha256Hex& job, int lockfd, const stdfs::path& store,
               const stdfs::path& cgroup_root, const std::string& nix_max_jobs,
               const std::string& nix_cores) -> int {
  Journal journal(root);
  const auto expected = supervisor_lock(journal, job);
  struct stat held{}, named{};
  if (expected.value < 0 || ::fstat(lockfd, &held) != 0 ||
      ::fstat(expected.value, &named) != 0 || held.st_dev != named.st_dev ||
      held.st_ino != named.st_ino || ::flock(lockfd, LOCK_EX | LOCK_NB) != 0)
    throw std::runtime_error("supervisor requires its inherited job lock");
  ::fcntl(lockfd, F_SETFD, FD_CLOEXEC);
  auto state = journal.status(job);
  if (state.state != R::JobState::Running &&
      state.state != R::JobState::Cancelling)
    return 0;
  const auto directory = journal.job_path(job);
  const auto work = directory / "work";
  private_directory(work);
  const auto group = cgroup_path(cgroup_root, journal, job);
  pid_t child = -1;
  R::JobState outcome = R::JobState::Failed;
  std::string result, diagnostic;
  try {
    // Publish the identity only after Cancel can safely signal us. A Cancel
    // recorded before this point is picked up by the journal check below.
    sigset_t wake, inherited;
    sigemptyset(&wake);
    sigaddset(&wake, SIGUSR1);
    sigaddset(&wake, SIGCHLD);
    if (::sigprocmask(SIG_BLOCK, &wake, &inherited) != 0)
      throw std::runtime_error("cannot block supervisor signals");
    journal.supervisor_identity(job, static_cast<uint64_t>(::getpid()),
                                process_start(::getpid()), boot());
    if (journal.status(job).state == R::JobState::Cancelling)
      throw std::runtime_error("cancelled");
    const auto bytes = journal.spec(job);
    const auto spec = parse_spec(bytes);
    // The listener's pipe for the job's Card secrets; the supervisor only
    // passes it on to the invocation and never reads it.
    if (!spec->secrets.empty() && ::fcntl(kSecretChannelFd, F_GETFD) < 0)
      throw std::runtime_error("the job's Card secret channel is missing");
    fs::write_atomic(work / "spec.fb", bytes, 0600);
    Fd adapter(::open((work / "adapter.log").c_str(),
                      O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0600));
    if (adapter.value < 0) throw std::runtime_error("cannot open adapter log");
    const auto blobs = directory / "blobs";
    std::vector<const char*> invocation(kUnshare.begin(), kUnshare.end());
    invocation.insert(
        invocation.end(),
        {self.c_str(), "--invoke", work.c_str(), blobs.c_str(), store.c_str(),
         group.c_str(), nix_max_jobs.c_str(), nix_cores.c_str(), nullptr});
    const pid_t parent = ::getpid();
    child = ::fork();
    if (child < 0) throw std::runtime_error("cannot start isolated worker");
    if (child == 0) {
      ::sigprocmask(SIG_SETMASK, &inherited, nullptr);
      if (::prctl(PR_SET_PDEATHSIG, SIGKILL) != 0 || ::getppid() != parent)
        ::_exit(126);
      ::dup2(adapter.value, 1);
      ::dup2(adapter.value, 2);
      ::execvp(invocation.front(), const_cast<char* const*>(invocation.data()));
      ::_exit(127);
    }
    if (!spec->secrets.empty()) ::close(kSecretChannelFd);
    ::close(kCacheSettingsFd);
    ::close(kCacheRelayFd);
    ::close(kDisplayChannelFd);
    int status = 0;
    for (;;) {
      const auto current = journal.status(job);
      if (current.state == R::JobState::Cancelling)
        throw std::runtime_error("cancelled");
      const auto done = ::waitpid(child, &status, WNOHANG);
      if (done == child) {
        child = -1;
        break;
      }
      if (done < 0 && errno != EINTR)
        throw std::runtime_error("cannot wait for worker");
      if (::sigwaitinfo(&wake, nullptr) < 0 && errno != EINTR)
        throw std::runtime_error("cannot wait for supervisor event");
    }
    if (!WIFEXITED(status) || WEXITSTATUS(status) != 0) {
      const auto size = stdfs::file_size(work / "adapter.log");
      diagnostic = fs::read_range(work / "adapter.log",
                                  size > 2048 ? size - 2048 : 0, 2048)
                       .value_or("");
      throw std::runtime_error("worker failed: " + diagnostic);
    }
    result = journal.import_results(job);
    outcome = R::JobState::Succeeded;
  } catch (const std::exception& e) {
    diagnostic = e.what();
  }
  if (child > 0) {
    ::kill(child, SIGKILL);
    while (::waitpid(child, nullptr, 0) < 0 && errno == EINTR) {
    }
  }
  remove_card_cgroup(group);
  // Keep partial outputs and logs as well as imported blobs until release.
  // Stopping a supervisor frees its execution slot without deleting run data.
  journal.finish(job, outcome, result, diagnostic);
  return 0;
}

}  // namespace tsugumi::workerd
