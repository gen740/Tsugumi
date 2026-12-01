#include <fcntl.h>
#include <pthread.h>
#include <pwd.h>
#include <sys/stat.h>
#include <unistd.h>

#include <cerrno>
#include <chrono>
#include <csignal>
#include <iostream>
#include <thread>

#ifdef __APPLE__
#include <mach-o/dyld.h>
#endif

#include "host/process_lock.hh"
#include "host/service.hh"
#include "host/web_pages.hh"
#include "host/wire_endpoint.hh"
#include "tsugumi/protocol/host_generated.h"
#include "tsugumi/util/crypto.hh"
#include "tsugumi/util/flat_file.hh"
#include "tsugumi/util/fs.hh"
#include "tsugumi/util/log.hh"

namespace tsugumi::host {
namespace H = Tsugumi::Host;
namespace {
// The answer of --ensure on stdout: one size-prefixed EnsureReply.
auto PrintEnsureReply(H::EnsureOutcomeUnion outcome) -> void {
  H::EnsureReplyT reply;
  reply.outcome = std::move(outcome);
  flatbuffers::FlatBufferBuilder b;
  b.FinishSizePrefixed(H::EnsureReply::Pack(b, &reply));
  std::cout.write(reinterpret_cast<const char*>(b.GetBufferPointer()),
                  static_cast<std::streamsize>(b.GetSize()));
  std::cout.flush();
}

// This program's own file, as it was started. Under launchd (the Mac app's
// launch agent) argv[0] is only the name the job gives it, not a path.
auto SelfExecutable(const char* argv0) -> std::filesystem::path {
#ifdef __APPLE__
  if (!std::string_view(argv0).contains('/')) {
    uint32_t size = 0;
    _NSGetExecutablePath(nullptr, &size);
    std::string path(size, '\0');
    if (_NSGetExecutablePath(path.data(), &size) == 0)
      return std::filesystem::absolute(path.c_str());
  }
#endif
  return std::filesystem::absolute(argv0);
}

auto HomeDirectory() -> std::filesystem::path {
  if (const auto* home = std::getenv("HOME"); home && *home) return home;
  if (const auto* entry = ::getpwuid(::getuid()); entry && entry->pw_dir)
    return entry->pw_dir;
  throw std::runtime_error("Cannot find the home folder");
}

// --launch-agent FOLDER: the Mac app's own host, started by launchd from the
// app's launch agent (Contents/Library/LaunchAgents, registered by the app with
// SMAppService) and not by any client, so that no client is responsible for it
// or for the VM. The job's arguments are fixed in the bundle; everything else
// follows from where this program is (<app>/Contents/MacOS) and from the
// channel's support folder ~/Library/Application Support/FOLDER, as the app and
// the tsugumi command bundled in it derive the same paths for an isolated host
// (HostRuntimeConfiguration.swift, cli/src/launch.cc).
struct LaunchAgent {
  std::filesystem::path socket_dir;  // created here, removed at exit
};

auto ApplyLaunchAgent(const std::string& folder,
                      const std::filesystem::path& self, HostOptions& options,
                      ServerOptions& listener, std::filesystem::path& web_root)
    -> LaunchAgent {
  if (folder.empty() || folder.find('/') != std::string::npos ||
      folder == "." || folder == "..")
    throw std::runtime_error("--launch-agent requires a support folder name");
  const auto macos = self.parent_path();
  const auto resources = macos.parent_path() / "Resources";
  const auto support =
      HomeDirectory() / "Library" / "Application Support" / folder;
  if (options.state_dir.empty()) options.state_dir = support / "host-core";
  if (options.vm.binary.empty()) options.vm.binary = macos / "tsugumi-vmhost";
  if (options.vm.support.empty()) options.vm.support = support;
  if (options.vm.image.empty()) options.vm.image = resources / "tsugumi-vm";
  if (options.repo_root.empty()) options.repo_root = resources;
  if (options.demos_dir.empty() &&
      std::filesystem::exists(resources / "demos"))
    options.demos_dir = resources / "demos";
  if (web_root.empty()) web_root = resources / "web";
  // launchd keeps no log for the job: hostd writes its own, where a client
  // that starts it would put it.
  std::filesystem::create_directories(options.state_dir);
  ::chmod(options.state_dir.parent_path().c_str(), 0700);
  ::chmod(options.state_dir.c_str(), 0700);
  const auto log_path = options.state_dir / "host.log";
  const int log =
      ::open(log_path.c_str(), O_WRONLY | O_CREAT | O_APPEND | O_CLOEXEC, 0600);
  const int null = ::open("/dev/null", O_RDWR | O_CLOEXEC);
  if (log < 0 || null < 0) throw std::runtime_error("Cannot open host.log");
  ::dup2(null, STDIN_FILENO);
  ::dup2(null, STDOUT_FILENO);
  ::dup2(log, STDERR_FILENO);
  ::close(null);
  ::close(log);
  LaunchAgent agent;
  if (listener.unix_path.empty()) {
    // A short private folder for the RPC sockets, as clients make for the
    // hosts they start (sun_path is 104 bytes on macOS).
    const auto* root = std::getenv("TSUGUMI_SOCKET_DIR");
    auto pattern = (std::filesystem::path(root && *root ? root : "/private/tmp") /
                    "tsugumi-host-XXXXXXXX")
                       .string();
    if (!::mkdtemp(pattern.data()))
      throw std::runtime_error("Cannot create the host socket folder");
    agent.socket_dir = pattern;
    listener.unix_path = (agent.socket_dir / "agent.sock").string();
  }
  return agent;
}

class HostContract final : public RequestSink {
 public:
  explicit HostContract(Service& host) : host_(host) {}
  auto hello(const RequestIn& r) -> std::pair<std::string, bool> override {
    return host_.hello(r);
  }
  auto dispatch(RequestIn r) -> void override { host_.dispatch(std::move(r)); }
  auto disconnected(ConnId connection) -> void override {
    host_.host_disconnected(connection);
  }

 private:
  Service& host_;
};

class StateDirectory {
 public:
  explicit StateDirectory(const std::filesystem::path& path)
      : path_(path),
        fd_(::open(path.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC)) {
    if (fd_ < 0) throw std::runtime_error("Cannot open host state directory");
  }
  StateDirectory(const StateDirectory&) = delete;
  auto operator=(const StateDirectory&) -> StateDirectory& = delete;
  ~StateDirectory() { ::close(fd_); }

  auto IsCurrent() const -> bool {
    struct stat original{}, current{};
    return ::fstat(fd_, &original) == 0 &&
           ::stat(path_.c_str(), &current) == 0 &&
           original.st_dev == current.st_dev &&
           original.st_ino == current.st_ino;
  }

  auto Remove(const std::filesystem::path& file) const -> void {
    if (!IsCurrent()) return;
    // Even if the path is renamed after the check, unlink in the opened
    // directory. A new host at the original path owns different files.
    if (::unlinkat(fd_, file.filename().c_str(), 0) != 0 && errno != ENOENT)
      throw std::runtime_error("Cannot remove " + file.string());
    ::fsync(fd_);
  }

 private:
  const std::filesystem::path& path_;
  int fd_;
};
}  // namespace

auto RunHost(int argc, char** argv) -> int {
  try {
    HostOptions options;
    const auto self = SelfExecutable(argv[0]);
    if (const auto* cache = std::getenv("TSUGUMI_CACHED"))
      options.cache_executable = cache;
    else {
      const auto bin = self.parent_path();
      options.cache_executable = bin / "tsugumi-cached";
#ifdef __APPLE__
      if (!std::filesystem::exists(options.cache_executable))
        options.cache_executable =
            (bin / "../Resources/cache/tsugumi-cached").lexically_normal();
#endif
    }
    if (const auto* agentd = std::getenv("TSUGUMI_AGENTD"))
      options.agent_executable = agentd;
    else
      options.agent_executable = self.parent_path() / "tsugumi-agentd";
    ServerOptions listener;
    AgentEndpoint(listener);
    listener.tcp_host = "127.0.0.1";
    listener.tcp_port = 0;
    listener.allow_missing_origin = true;
    std::filesystem::path broker_dir;
    bool ensure = false;
    std::optional<std::string> launch_agent;
    std::filesystem::path web_root;
    int web_port = 8780;
    bool web_port_chosen = false;
    for (int i = 1; i < argc; ++i) {
      const std::string arg = argv[i];
      auto next = [&]() -> std::string {
        if (++i == argc) throw std::runtime_error(arg + " requires a value");
        return argv[i];
      };
      if (arg == "--ensure")
        ensure = true;
      else if (arg == "--launch-agent")
        launch_agent = next();
      else if (arg == "--state-dir")
        options.state_dir = next();
      else if (arg == "--application-name")
        options.application = next();
      else if (arg == "--unix")
        listener.unix_path = next();
      else if (arg == "--vmhost")
        options.vm.binary = next();
      else if (arg == "--vm-support")
        options.vm.support = next();
      else if (arg == "--vm-image")
        options.vm.image = next();
      else if (arg == "--tsugumid")
        options.environment.tsugumid = next();
      else if (arg == "--worker")
        options.environment.worker = next();
      else if (arg == "--nix-dir")
        options.environment.nix_dir = next();
      else if (arg == "--environment-dir")
        options.environment.directory = next();
      else if (arg == "--socket-dir")
        broker_dir = next();
      else if (arg == "--run-scratch-root")
        options.environment.run_scratch_directory = next();
      else if (arg == "--repo-root")
        options.repo_root = next();
      else if (arg == "--demos-dir")
        options.demos_dir = next();
      else if (arg == "--web-root")
        web_root = next();
      else if (arg == "--web-port") {
        web_port = std::stoi(next());
        web_port_chosen = true;
      } else if (arg == "--allow-origin")
        listener.allowed_origins.push_back(next());
      else if (arg == "--listen") {
        const auto address = next();
        const auto colon = address.rfind(':');
        if (colon == std::string::npos)
          throw std::runtime_error("--listen requires HOST:PORT");
        listener.tcp_host = address.substr(0, colon);
        listener.tcp_port = std::stoi(address.substr(colon + 1));
      } else if (arg == "--no-websocket")
        listener.tcp_port = -1;
      else
        throw std::runtime_error("unknown option " + arg);
    }
    std::optional<LaunchAgent> agent;
    if (launch_agent) {
      if (ensure)
        throw std::runtime_error("--launch-agent and --ensure exclude each other");
      agent = ApplyLaunchAgent(*launch_agent, self, options, listener, web_root);
    }
    if (options.state_dir.empty())
      throw std::runtime_error("--state-dir is required");
    std::filesystem::create_directories(options.state_dir);
    ::chmod(options.state_dir.c_str(), 0700);
    const StateDirectory state(options.state_dir);
    // The startup lock is released on publication and held again from the
    // start of shutdown until exit.
    auto starting = std::optional{
        fs::FileLock::acquire(options.state_dir / "host.starting")};
    std::optional<LockHolder> holder;
    auto lock = ProcessLock::TryAcquire(options.state_dir / "host.lock",
                                        options.application, holder);
    if (!state.IsCurrent())
      throw std::runtime_error(
          "The host state directory moved. Retry startup.");
    const auto ready_file = options.state_dir / "host.ready";
    if (!lock) {
      const auto message = holder ? holder->Description() +
                                        " holds the host state directory. "
                                        "Quit it and retry."
                                  : "Another Tsugumi host holds the state "
                                    "directory. Quit that host and retry.";
      if (agent) {
        // Another host (one a client started for this folder) serves it.
        log::info(message);
        std::filesystem::remove_all(agent->socket_dir);
      }
      if (!ensure) return 4;
      const auto raw = fs::read_file(ready_file);
      if (auto ready = raw ? flat::decode<H::HostReady>(*raw) : std::nullopt) {
        H::EnsureOutcomeUnion outcome;
        outcome.Set(std::move(*ready));
        PrintEnsureReply(std::move(outcome));
        return 0;
      }
      H::HostStateLockedT locked;
      locked.message = message;
      if (holder) {
        locked.holder = std::make_unique<H::LockOwnerT>();
        locked.holder->pid = holder->pid;
        locked.holder->application = holder->application;
      }
      H::EnsureOutcomeUnion outcome;
      outcome.Set(std::move(locked));
      PrintEnsureReply(std::move(outcome));
      return 1;
    }
    state.Remove(ready_file);
    if (listener.unix_path.empty())
      listener.unix_path = (options.state_dir / "agent.sock").string();
    options.user_token = crypto::random_token(32);
    options.external_token = crypto::random_token(32);
    options.server_id = crypto::uuid4();
    ::signal(SIGPIPE, SIG_IGN);
    sigset_t signals;
    sigemptyset(&signals);
    sigaddset(&signals, SIGTERM);
    sigaddset(&signals, SIGINT);
    sigaddset(&signals, SIGHUP);
    ::pthread_sigmask(SIG_BLOCK, &signals, nullptr);
    // Detached project daemons must reconnect to the same broker after a
    // hostd restart, even when its UI RPC sockets get a new temp directory.
    if (broker_dir.empty()) {
      const auto* root = std::getenv("TSUGUMI_SOCKET_DIR");
      const auto key =
          crypto::sha256_hex(
              std::filesystem::canonical(options.state_dir).string())
              .substr(0, 16);
      broker_dir =
          std::filesystem::path(root ? root : "/tmp") /
          ((root ? "e-" : "tsugumi-exec-" + std::to_string(::getuid()) + "-") +
           key);
    }
    if (::mkdir(broker_dir.c_str(), 0700) != 0 && errno != EEXIST)
      throw std::runtime_error("Cannot create execution broker directory");
    struct stat broker_stat{};
    if (::lstat(broker_dir.c_str(), &broker_stat) != 0 ||
        !S_ISDIR(broker_stat.st_mode) || broker_stat.st_uid != ::getuid() ||
        (broker_stat.st_mode & 0077))
      throw std::runtime_error("Execution broker directory must be private");
    const auto binary_dir = self.parent_path();
    if (options.environment.tsugumid.empty())
      options.environment.tsugumid = binary_dir / "tsugumid";
    if (options.environment.worker.empty())
      options.environment.worker = binary_dir / "tsugumi-worker";
    if (options.environment.nix_dir.empty())
      options.environment.nix_dir = binary_dir.parent_path() / "share/tsugumi/nix";
    if (options.environment.directory.empty())
      options.environment.directory = options.state_dir / "environments";
    options.environment.socket_directory = broker_dir / "env";
    // A selected run storage: --run-scratch-root, else the environment's.
    if (options.environment.run_scratch_directory.empty())
      if (const auto* root = std::getenv("TSUGUMI_RUN_SCRATCH_DIR");
          root && *root)
        options.environment.run_scratch_directory = root;
    if (!options.vm.binary.empty()) {
      if (options.vm.support.empty() || options.vm.image.empty())
        throw std::runtime_error(
            "VM helper support and image paths are required");
      options.environment.directory = options.vm.support / "environments";
    }
    options.broker_socket = (broker_dir / "s").string();
    // The stop the main thread waits for below, as TERM from outside does.
    options.request_exit = [] { ::kill(::getpid(), SIGTERM); };
    if (web_root.empty())
      web_root = binary_dir.parent_path() / "share/tsugumi/ui/web/dist/public";
    const bool have_web = std::filesystem::exists(web_root / "index.html");
    const auto web_key = crypto::random_token(32);
    Service host(options);
    TransportServer server(listener, &host);
    auto host_listener = listener;
    HostEndpoint(host_listener);
    host_listener.unix_path += ".host";
    // Host RPC is reached only through its Unix socket (HostReady.host_socket).
    host_listener.tcp_port = -1;
    HostContract host_contract(host);
    TransportServer host_server(host_listener, &host_contract);
    host.Attach(&server, &host_server);
    server.start();
    host_server.start();
    // The Web UI is served whenever its built page is in place: the one given,
    // else an installation's share/tsugumi/ui/web/dist/public.
    if (have_web)
      host.web().Serve(web_root, web_port, web_port_chosen, web_key);
    else
      log::info("No Web UI at " + web_root.string() + "; not serving it");
    const auto endpoint = listener.tcp_port < 0
                              ? ""
                              : "ws://" + listener.tcp_host + ":" +
                                    std::to_string(server.bound_tcp_port()) +
                                    "/rpc";
    if (!state.IsCurrent())
      throw std::runtime_error(
          "The host state directory moved. Retry startup.");
    H::HostReadyT ready;
    ready.endpoint = endpoint;
    ready.unix_socket = listener.unix_path;
    ready.host_socket = host_listener.unix_path;
    ready.execution_broker = "unix:" + options.broker_socket;
    ready.user_token = options.user_token;
    ready.external_token = options.external_token;
    ready.server_id = options.server_id;
    ready.pid = ::getpid();
    fs::write_atomic(ready_file, flat::encode<H::HostReady>(ready), 0600);
    starting.reset();
    if (ensure) {
      H::EnsureOutcomeUnion outcome;
      outcome.Set(std::move(ready));
      PrintEnsureReply(std::move(outcome));
    }
    int signal = 0;
    sigwait(&signals, &signal);
    // A host start that arrives while this host stops (a relaunched app, a
    // CLI call) waits on host.starting until this process has exited, which
    // includes the guest's orderly poweroff, and then starts the next host.
    // Without it, the start found host.lock held and no host.ready.
    if (state.IsCurrent())
      starting.emplace(fs::FileLock::acquire(options.state_dir / "host.starting"));
    state.Remove(ready_file);
    host.Shutdown();
    server.stop();
    host_server.stop();
    if (agent) std::filesystem::remove_all(agent->socket_dir);
    return 0;
  } catch (const std::exception& error) {
    log::error(std::string("Host service: ") + error.what());
    return 1;
  }
}

}  // namespace tsugumi::host

auto main(int argc, char** argv) -> int {
  return tsugumi::host::RunHost(argc, argv);
}
