// Remote reception and detached supervision share one binary. Only --invoke
// initialises Nix; listeners and carriers operate on bounded protocol frames.
#include <arpa/inet.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <openssl/rand.h>
#include <poll.h>
#include <signal.h>
#include <spawn.h>
#include <sys/file.h>
#include <sys/inotify.h>
#include <sys/mman.h>
#include <sys/prctl.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/statfs.h>
#include <sys/syscall.h>
#include <sys/un.h>
#include <sys/utsname.h>
#include <sys/wait.h>
#include <termios.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cctype>
#include <chrono>
#include <condition_variable>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iostream>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <set>
#include <span>
#include <sstream>
#include <system_error>
#include <thread>
#include <utility>
#include <vector>

#include "admin_password.hh"
#include "cache_file_relay.hh"
#include "daemon.hh"
#include "dashboard.hh"
#include "display_channel.hh"
#include "fd.hh"
#include "job_display.hh"
#include "jobs_command.hh"
#include "journal.hh"
#include "remote_log.hh"
#include "store_command.hh"
#include "supervisor.hh"
#include "tsugumi/rpc/frame.hh"
#include "tsugumi/rpc/password.hh"
#include "tsugumi/rpc/peer_tls.hh"
#include "tsugumi/rpc/unix_socket.hh"
#include "tsugumi/util/crypto.hh"
#include "tsugumi/util/flat_file.hh"
#include "tsugumi/util/fs.hh"
#include "tsugumi/workerd/frame.hh"
#include "tsugumi/workerd/invocation.hh"
#include "tsugumi/workerd/path_ids.hh"
#include "tsugumi/workerd/worker_proc.hh"
#include "worker_settings.hh"

extern char** environ;
namespace tsugumi::workerd {
namespace {
constexpr size_t kConnections = 64;
auto stop(int) -> void { stopping = 1; }

auto default_root() -> stdfs::path {
  if (const char* value = std::getenv("TSUGUMI_REMOTE_STATE_DIR")) return value;
  if (const char* value = std::getenv("XDG_STATE_HOME");
      value && stdfs::path(value).is_absolute())
    return stdfs::path(value) / "tsugumi/remote-execution";
  const char* home = std::getenv("HOME");
  if (!home) throw std::runtime_error("HOME is not set");
  return stdfs::path(home) / ".local/state/tsugumi/remote-execution";
}
auto unix_listener(const stdfs::path& path) -> int {
  if (!path.is_absolute())
    throw std::runtime_error("Unix socket path must be absolute: " +
                             path.string());
  const auto address = unix_socket::Address(path.string());
  // The singleton lock owns this private endpoint; never unlink arbitrary
  // files.
  struct stat st{};
  if (::lstat(path.c_str(), &st) == 0) {
    if (!S_ISSOCK(st.st_mode) || st.st_uid != ::geteuid())
      throw std::runtime_error("Unix endpoint is not an owned socket");
    ::unlink(path.c_str());
  }
  int fd = ::socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
  if (fd < 0 ||
      ::bind(fd, reinterpret_cast<const sockaddr*>(&address), sizeof address) !=
          0 ||
      ::listen(fd, 64) != 0)
    throw std::runtime_error("cannot listen on Unix socket");
  ::chmod(path.c_str(), 0600);
  return fd;
}
// Binds `address` (an IP literal) and `port`, 0 for any free port, which is
// replaced with the bound one.
auto tcp_listener(const std::string& address, uint16_t& port) -> int {
  const bool v6 = address.contains(':');
  int fd = ::socket(v6 ? AF_INET6 : AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0);
  const int one = 1;
  ::setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);
  sockaddr_in a{};
  sockaddr_in6 b{};
  a.sin_family = AF_INET;
  a.sin_port = htons(port);
  const bool ipv4 = ::inet_pton(AF_INET, address.c_str(), &a.sin_addr) == 1;
  b.sin6_family = AF_INET6;
  b.sin6_port = htons(port);
  const bool ipv6 = ::inet_pton(AF_INET6, address.c_str(), &b.sin6_addr) == 1;
  if (!(v6 ? ipv6 : ipv4))
    throw std::runtime_error("listen_address must be an IP address");
  if (fd < 0 ||
      ::bind(fd,
             v6 ? reinterpret_cast<sockaddr*>(&b)
                : reinterpret_cast<sockaddr*>(&a),
             v6 ? sizeof b : sizeof a) != 0 ||
      ::listen(fd, 64) != 0)
    throw std::runtime_error("cannot listen on " + address + " port " +
                             std::to_string(port) + ": " +
                             std::strerror(errno));
  sockaddr_storage bound{};
  socklen_t size = sizeof bound;
  if (::getsockname(fd, reinterpret_cast<sockaddr*>(&bound), &size) != 0)
    throw std::runtime_error("cannot read the listener's port");
  port = ntohs(v6 ? reinterpret_cast<sockaddr_in6*>(&bound)->sin6_port
                  : reinterpret_cast<sockaddr_in*>(&bound)->sin_port);
  return fd;
}
// Returns true when the dashboard asked the listener to start again.
auto run(Config config) -> bool {
  private_directory(config.root);
  Fd singleton(::open((config.root / "worker.lock").c_str(),
                      O_RDWR | O_CREAT | O_CLOEXEC | O_NOFOLLOW, 0600));
  if (singleton.value < 0 || ::flock(singleton.value, LOCK_EX | LOCK_NB) != 0)
    throw std::runtime_error(
        "another tsugumi-workerd is already running with the state directory " +
        config.root.string() + "; run one worker per user");
  if (config.unix_socket.empty())
    config.unix_socket = config.root / "worker.sock";
  peer_tls::Identity identity(config.root / "identity.pem");
  if (config.print_key) {
    std::cout << identity.public_key() << '\n';
    return false;
  }
  WorkerSettings settings(config.root);
  const auto& started = settings.started();
  const auto authorized_keys = config.root / "authorized_keys";
  if (!stdfs::exists(authorized_keys))
    fs::write_atomic(authorized_keys, "# One ed25519: SPKI key per line.\n",
                     0600);
  peer_tls::Context tls(identity, true, [&](std::string_view key) {
    return peer_tls::Authorized(authorized_keys, key);
  });
  // Browsers refuse Ed25519 server certificates, so the dashboard has a
  // P-256 certificate of its own. Hosts learn its hash over the pinned link.
  peer_tls::WebIdentity web_identity(config.root / "dashboard-identity.pem");
  peer_tls::Context web(web_identity);
  int shutdown_pipe[2];
  if (::pipe2(shutdown_pipe, O_CLOEXEC) != 0)
    throw std::runtime_error("cannot create shutdown pipe");
  Fd shutdown_reader(shutdown_pipe[0]), shutdown_writer(shutdown_pipe[1]);
  Daemon daemon(config, settings, web_identity.certificate_sha256(),
                shutdown_reader.value);
  Fd unixfd(unix_listener(config.unix_socket));
  uint16_t port = started.port, dashboard_port = started.dashboard_port;
  Fd tcpfd(tcp_listener(started.listen_address, port));
  Fd webfd(tcp_listener(started.listen_address, dashboard_port));
  daemon.listening(port, dashboard_port);
  ::signal(SIGTERM, stop);
  ::signal(SIGINT, stop);
  ::signal(SIGPIPE, SIG_IGN);
  daemon.recover();
  initialize_admin_password(config.root);
  Tsugumi::RemoteWorker::WorkerReadyT ready;
  ready.port = port;
  ready.pid = static_cast<uint64_t>(::getpid());
  ready.dashboard_port = dashboard_port;
  fs::write_atomic(config.root / "worker.ready",
                   flat::encode<Tsugumi::RemoteWorker::WorkerReady>(ready),
                   0600);
  std::atomic<size_t> active{0};
  struct Client {
    std::thread thread;
    std::shared_ptr<std::atomic<bool>> done;
  };
  std::vector<Client> clients;
  const auto host = !started.listen_address.contains(':')
                        ? started.listen_address
                        : "[" + started.listen_address + "]";
  std::string fingerprint;
  for (const auto c : web_identity.certificate_sha256()) {
    if (!fingerprint.empty() && fingerprint.size() % 3 == 2) fingerprint += ':';
    fingerprint += static_cast<char>(std::toupper(c));
  }
  log("public key: " + identity.public_key());
  const auto revision = build_revision();
  log("worker contract " + std::to_string(kContract) + ", revision " +
      (revision.empty() ? std::string("unknown") : revision));
  log("listening with TLS 1.3 on unix:" + config.unix_socket.string() +
      " and tls://" + host + ":" + std::to_string(port));
  log("dashboard: https://" + host + ":" + std::to_string(dashboard_port) +
      "/ (certificate SHA-256 " + fingerprint + ")");
  bool restarting = false;
  while (!stopping && !(restarting = daemon.restart_due())) {
    for (auto i = clients.begin(); i != clients.end();) {
      if (i->done->load()) {
        i->thread.join();
        i = clients.erase(i);
      } else
        ++i;
    }
    std::vector<pollfd> fds{{unixfd.value, POLLIN, 0},
                            {tcpfd.value, POLLIN, 0},
                            {webfd.value, POLLIN, 0}};
    daemon.watch_events(fds);
    if (::poll(fds.data(), fds.size(), 100) < 0) continue;
    const auto descriptors = std::span(fds);
    daemon.tick(descriptors.subspan(3));
    for (const auto& listener : descriptors.first(3))
      if (listener.revents & POLLIN) {
        const bool page = listener.fd == webfd.value;
        const int fd = ::accept4(listener.fd, nullptr, nullptr, SOCK_CLOEXEC);
        if (fd < 0) continue;
        if (active.load() >= kConnections) {
          ::close(fd);
          continue;
        }
        ++active;
        auto done = std::make_shared<std::atomic<bool>>(false);
        clients.push_back({std::thread([&, fd, done, page] {
                             Fd connection(fd);
                             try {
                               peer_tls::ConfigureSocket(fd, 30);
                               peer_tls::Stream stream(page ? web : tls, fd,
                                                       true);
                               if (page)
                                 daemon.serve_dashboard(stream);
                               else
                                 daemon.serve_stream(stream);
                             } catch (const std::exception&) {
                             }
                             --active;
                             done->store(true);
                           }),
                           done});
      }
  }
  // Closing the writer wakes every in-flight secret delivery.
  ::close(std::exchange(shutdown_writer.value, -1));
  for (auto& client : clients) client.thread.join();
  ::unlink(config.unix_socket.c_str());
  // Detached supervisors and their namespaces continue through listener
  // restarts.
  if (restarting) log("restarting as the dashboard asked");
  return restarting;
}
}  // namespace
}  // namespace tsugumi::workerd

auto remote_workerd_main(int argc, char** argv) -> int {
  using namespace tsugumi::workerd;
  ::umask(0077);
  try {
    if (argc == 2 && std::string_view(argv[1]) == "--check-namespace")
      return ::getpid() == 1 ? 0 : 1;
    if (argc == 8 && std::string_view(argv[1]) == "--invoke") {
      invoke(argv[2], argv[3], argv[4], argv[5], {argv[6], argv[7]});
      return 0;
    }
    if (argc >= 2 && std::string_view(argv[1]) == "jobs")
      return jobs_main(default_root(),
                       std::span(argv + 2, static_cast<size_t>(argc - 2)));
    if (argc >= 2 && std::string_view(argv[1]) == "store")
      return store_main(default_root(),
                        std::span(argv + 2, static_cast<size_t>(argc - 2)));
    if (argc >= 2 && std::string_view(argv[1]) == "admin-password")
      return admin_password_main(
          default_root(), std::span(argv + 2, static_cast<size_t>(argc - 2)));
    const auto self = stdfs::canonical("/proc/self/exe").string();
    if (argc == 9 && std::string_view(argv[1]) == "--supervise")
      return supervise(self, argv[2], require_sha256_hex(argv[3], "job ID"),
                       std::stoi(argv[4]), argv[5], argv[6], argv[7], argv[8]);
    Config c;
    c.root = default_root();
    c.executable = self;
    c.arguments.assign(argv, argv + argc);
    for (int i = 1; i < argc; ++i) {
      const std::string_view option(argv[i]);
      if (option == "--public-key") {
        c.print_key = true;
        continue;
      }
      if (++i >= argc) throw std::runtime_error("expected option and value");
      const std::string value(argv[i]);
      if (option == "--state-dir")
        c.root = value;
      else if (option == "--socket")
        c.unix_socket = value;
      else if (option == "--cgroup-root")
        c.cgroup = value;
      else
        throw std::runtime_error(
            "unknown remote worker option " + std::string(option) +
            "; listen address, ports and concurrency are in the state "
            "directory's settings.json");
    }
    if (!c.root.is_absolute())
      throw std::runtime_error("the state directory must be an absolute path");
    auto arguments = c.arguments;
    if (!run(std::move(c))) return 0;
    // The dashboard's restart: the same command, so the new listener reads
    // settings.json again and adopts the running supervisors.
    std::vector<char*> exec;
    for (auto& argument : arguments) exec.push_back(argument.data());
    exec.push_back(nullptr);
    ::execv(self.c_str(), exec.data());
    throw std::runtime_error("cannot start the listener again: " +
                             std::string(std::strerror(errno)));
  } catch (const std::exception& e) {
    std::cerr << e.what() << '\n';
    return 1;
  }
}
