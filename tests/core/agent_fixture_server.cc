#include "tsugumi/protocol/host_generated.h"
#include "tsugumi/protocol/runtime_state_generated.h"
#include "tsugumi/util/flat_file.hh"
#include "tsugumi/util/json_object.hh"
#include "agent_fixture_server.hh"

#include <arpa/inet.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <poll.h>
#include <spawn.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <unistd.h>
#ifdef __APPLE__
#include <sys/event.h>
#else
#include <sys/inotify.h>
#include <sys/syscall.h>
#endif

#include <algorithm>
#include <cerrno>
#include <charconv>
#include <csignal>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iterator>
#include <stdexcept>

extern char** environ;

namespace tsugumi::test {
namespace {

struct Descriptor {
  int fd;
  ~Descriptor() {
    if (fd >= 0) ::close(fd);
  }
};

auto WaitForEvent(const std::filesystem::path& directory, int pid,
                  const std::function<bool()>& done, int timeout = -1) -> bool {
#ifdef __APPLE__
  Descriptor queue{::kqueue()};
  Descriptor watched{directory.empty()
                         ? -1
                         : ::open(directory.c_str(), O_EVTONLY | O_CLOEXEC)};
  if (queue.fd < 0 || (!directory.empty() && watched.fd < 0))
    throw std::runtime_error("cannot open fixture event sources");
  struct kevent registrations[2];
  int count = 0;
  if (watched.fd >= 0) {
    EV_SET(&registrations[count], watched.fd, EVFILT_VNODE, EV_ADD | EV_CLEAR,
           NOTE_WRITE | NOTE_RENAME | NOTE_DELETE, 0, nullptr);
    ++count;
  }
  if (pid > 0) {
    EV_SET(&registrations[count], pid, EVFILT_PROC, EV_ADD | EV_ONESHOT,
           NOTE_EXIT, 0, nullptr);
    ++count;
  }
  if (::kevent(queue.fd, registrations, count, nullptr, 0, nullptr) < 0) {
    if (errno == ESRCH) return done();
    throw std::runtime_error("cannot register fixture events");
  }
  const timespec limit{timeout / 1000, (timeout % 1000) * 1000000L};
  while (!done()) {
    struct kevent event{};
    const auto received = ::kevent(queue.fd, nullptr, 0, &event, 1,
                                   timeout < 0 ? nullptr : &limit);
    if (received < 0 && errno == EINTR) continue;
    if (received < 0) throw std::runtime_error("cannot read fixture event");
    if (received == 0 || event.filter == EVFILT_PROC) return done();
  }
#else
  Descriptor process{pid > 0 ? static_cast<int>(::syscall(SYS_pidfd_open, pid, 0))
                             : -1};
  if (pid > 0 && process.fd < 0) {
    if (errno == ESRCH) return done();
    throw std::runtime_error("cannot watch fixture process");
  }
  Descriptor files{directory.empty() ? -1 : ::inotify_init1(IN_CLOEXEC)};
  if (!directory.empty() &&
      (files.fd < 0 ||
       ::inotify_add_watch(files.fd, directory.c_str(),
                           IN_CREATE | IN_MOVED_TO | IN_CLOSE_WRITE |
                               IN_DELETE | IN_MOVED_FROM) < 0))
    throw std::runtime_error("cannot watch fixture directory");
  pollfd fds[]{{process.fd, POLLIN, 0}, {files.fd, POLLIN, 0}};
  while (!done()) {
    const auto received = ::poll(fds, 2, timeout);
    if (received < 0 && errno == EINTR) continue;
    if (received < 0) throw std::runtime_error("cannot read fixture event");
    if (received == 0 || fds[0].revents) return done();
    char bytes[4096];
    if (::read(files.fd, bytes, sizeof bytes) < 0 && errno != EINTR)
      throw std::runtime_error("cannot read fixture file event");
  }
#endif
  return true;
}

template <class T>
auto ReadField(std::string_view text, std::string_view pointer,
               std::string_view type) -> T {
  const auto doc = schema::capture(text);
  if (auto result = schema::lookup(doc, pointer).as<T>())
    return std::move(*result);
  throw std::runtime_error("RPC reply has no " + std::string(type) + " at " +
                           std::string(pointer));
}

}  // namespace

ChildProcess::~ChildProcess() { Stop(); }

auto ChildProcess::Start(const std::vector<std::string>& arguments,
                         const std::filesystem::path& log) -> void {
  if (pid_ != -1) throw std::runtime_error("child process already started");
  if (arguments.empty())
    throw std::runtime_error("child process needs an executable");
  std::filesystem::create_directories(log.parent_path());
  posix_spawn_file_actions_t actions;
  posix_spawn_file_actions_init(&actions);
  posix_spawn_file_actions_addopen(&actions, STDIN_FILENO, "/dev/null",
                                   O_RDONLY, 0);
  posix_spawn_file_actions_addopen(&actions, STDOUT_FILENO, log.c_str(),
                                   O_CREAT | O_WRONLY | O_TRUNC, 0600);
  posix_spawn_file_actions_adddup2(&actions, STDOUT_FILENO, STDERR_FILENO);
  std::vector<char*> argv;
  for (const auto& argument : arguments)
    argv.push_back(const_cast<char*>(argument.c_str()));
  argv.push_back(nullptr);
  pid_t pid = -1;
  const auto result =
      posix_spawn(&pid, argv.front(), &actions, nullptr, argv.data(), environ);
  posix_spawn_file_actions_destroy(&actions);
  if (result)
    throw std::runtime_error("cannot start child process: " +
                             std::string(std::strerror(result)));
  pid_ = pid;
}

auto ChildProcess::Alive() -> bool {
  if (pid_ == -1) return false;
  int status = 0;
  const auto found = ::waitpid(pid_, &status, WNOHANG);
  if (found == 0) return true;
  if (found == -1 && errno == EINTR) return true;
  pid_ = -1;
  return false;
}

auto ChildProcess::Stop(bool crash) -> void {
  if (!Alive()) return;
  ::kill(pid_, crash ? SIGKILL : SIGTERM);
  if (!crash) {
    // Escalate if a broken fixture does not honor graceful shutdown.
    try {
      (void)WaitForEvent({}, pid_, [&] { return !Alive(); }, 5000);
    } catch (const std::exception&) {
      // The destructor still owns this process if the OS cannot watch it.
    }
  }
  if (pid_ != -1) {
    ::kill(pid_, SIGKILL);
    int status = 0;
    while (::waitpid(pid_, &status, 0) == -1 && errno == EINTR) {
    }
    pid_ = -1;
  }
}

TemporaryDirectory::TemporaryDirectory() {
  // Keep Unix socket names below sockaddr_un.sun_path on macOS.
  std::string pattern =
      (std::filesystem::path(std::getenv("TSUGUMI_SOCKET_DIR")
                                 ? std::getenv("TSUGUMI_SOCKET_DIR")
                                 : "/tmp") /
       "th-XXXXXX")
          .string();
  if (!::mkdtemp(pattern.data()))
    throw std::runtime_error("cannot create temporary project");
  path = pattern;
}

TemporaryDirectory::~TemporaryDirectory() {
  std::error_code ignored;
  std::filesystem::remove_all(path, ignored);
}

auto Write(const std::filesystem::path& path, std::string_view text) -> void {
  std::filesystem::create_directories(path.parent_path());
  std::ofstream file(path, std::ios::binary);
  file << text;
  if (!file) throw std::runtime_error("cannot write test resource");
}

auto Read(const std::filesystem::path& path) -> std::string {
  std::ifstream file(path, std::ios::binary);
  return {std::istreambuf_iterator<char>(file),
          std::istreambuf_iterator<char>()};
}

auto WaitForExit(int pid, int timeout) -> bool {
  // An orphan stays a zombie until its new parent reaps it, so the exit
  // event, not kill(pid, 0), says that it has ended.
#ifdef __APPLE__
  Descriptor queue{::kqueue()};
  if (queue.fd < 0) throw std::runtime_error("cannot open a process watch");
  struct kevent registration{};
  EV_SET(&registration, pid, EVFILT_PROC, EV_ADD | EV_ONESHOT, NOTE_EXIT, 0,
         nullptr);
  if (::kevent(queue.fd, &registration, 1, nullptr, 0, nullptr) < 0) {
    if (errno == ESRCH) return true;
    throw std::runtime_error("cannot watch a fixture process");
  }
  const timespec limit{timeout / 1000, (timeout % 1000) * 1000000L};
  while (true) {
    struct kevent event{};
    const auto received = ::kevent(queue.fd, nullptr, 0, &event, 1, &limit);
    if (received < 0 && errno == EINTR) continue;
    if (received < 0) throw std::runtime_error("cannot read a process event");
    return received > 0;
  }
#else
  Descriptor process{static_cast<int>(::syscall(SYS_pidfd_open, pid, 0))};
  if (process.fd < 0) {
    if (errno == ESRCH) return true;
    throw std::runtime_error("cannot watch a fixture process");
  }
  pollfd fds[]{{process.fd, POLLIN, 0}};
  while (true) {
    const auto received = ::poll(fds, 1, timeout);
    if (received < 0 && errno == EINTR) continue;
    if (received < 0) throw std::runtime_error("cannot read a process event");
    return received > 0;
  }
#endif
}

auto WaitForPath(const std::filesystem::path& path,
                 const std::function<bool()>& ready, int pid) -> bool {
  auto directory = path.parent_path();
  while (!std::filesystem::exists(directory)) directory = directory.parent_path();
  while (true) {
    auto next = directory;
    const auto done = [&] {
      if (ready()) return true;
      next = path.parent_path();
      while (!std::filesystem::exists(next)) next = next.parent_path();
      return next != directory;
    };
    if (!WaitForEvent(directory, pid, done)) return false;
    if (next == directory) return true;
    directory = std::move(next);
  }
}

auto Readiness(ChildProcess& process, const std::filesystem::path& path,
               const std::filesystem::path& log) -> std::string {
  if (WaitForPath(path, [&] { return std::filesystem::is_regular_file(path); },
                  process.Pid())) {
    const auto bytes = Read(path);
    if (path.filename() == "host.ready") {
      const auto host = flat::decode<Tsugumi::Host::HostReady>(bytes);
      if (!host) throw std::runtime_error("invalid host readiness");
      return json::Encode(json::Members{
          {"endpoint", json::Quote(host->endpoint)},
          {"unix_socket", json::Quote(host->unix_socket)},
          {"host_socket", json::Quote(host->host_socket)},
          {"execution_broker", json::Quote(host->execution_broker)},
          {"user_token", json::Quote(host->user_token)},
          {"external_token", json::Quote(host->external_token)},
          {"server_id", json::Quote(host->server_id)},
          {"pid", std::to_string(host->pid)},
      });
    }
    if (path.filename() != "server.ready") return bytes;
    const auto ready = flat::decode<Tsugumi::State::ServerReady>(bytes);
    if (!ready) throw std::runtime_error("invalid project readiness");
    return json::Encode(json::Members{
        {"endpoint", json::Quote(ready->endpoint)},
        {"token", json::Quote(ready->token)},
        {"project_id", json::Quote(ready->project_id)},
        {"unix_socket", json::Quote(ready->unix_socket)},
        {"pid", std::to_string(ready->pid)},
    });
  }
  throw std::runtime_error("daemon exited during startup:\n" + Read(log));
}

auto Quote(std::string_view text) -> std::string { return json::Quote(text); }

auto JsonString(std::string_view json, std::string_view pointer)
    -> std::string {
  return ReadField<std::string>(json, pointer, "string");
}

auto JsonBool(std::string_view json, std::string_view pointer) -> bool {
  return ReadField<bool>(json, pointer, "boolean");
}

auto JsonUInt(std::string_view json, std::string_view pointer) -> uint64_t {
  return ReadField<uint64_t>(json, pointer, "integer");
}

}  // namespace tsugumi::test
