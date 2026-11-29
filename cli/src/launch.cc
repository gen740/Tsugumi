#include "launch.hh"

#include <fcntl.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#ifdef __APPLE__
#include <CoreFoundation/CoreFoundation.h>
#endif

#include <cerrno>
#include <cstdlib>
#include <cstring>
#include <optional>
#include <random>
#include <stdexcept>

#include "rpc.hh"
#include "tsugumi/protocol/agent_generated.h"
#include "tsugumi/protocol/host_generated.h"

namespace tsugumi::cli {
namespace f = std::filesystem;
namespace {

auto Env(const char* name) -> std::string {
  const auto* value = std::getenv(name);
  return value ? value : "";
}

auto Home() -> f::path {
  const auto home = Env("HOME");
  if (home.empty()) throw std::runtime_error("HOME is not set");
  return home;
}

auto FirstExisting(const std::vector<f::path>& candidates) -> f::path {
  for (const auto& candidate : candidates)
    if (f::exists(candidate)) return candidate;
  return candidates.front();
}

auto RandomName() -> std::string {
  std::random_device device;
  std::string out;
  for (int i = 0; i < 12; ++i) out += "0123456789abcdef"[device() % 16];
  return out;
}

#ifdef __APPLE__
// The Mac app a command at <name>.app/Contents/Helpers/tsugumi belongs to
// (build-app.sh puts it there): its channel and name from its Info.plist.
struct AppBundle {
  f::path app;
  bool release = false;
  std::string name;
  std::string version;
};

auto InfoString(CFBundleRef bundle, const char* key) -> std::string {
  const auto name = CFStringCreateWithCString(nullptr, key, kCFStringEncodingUTF8);
  const auto value = CFBundleGetValueForInfoDictionaryKey(bundle, name);
  CFRelease(name);
  if (!value || CFGetTypeID(value) != CFStringGetTypeID()) return "";
  char text[1024];
  if (!CFStringGetCString(static_cast<CFStringRef>(value), text, sizeof text, kCFStringEncodingUTF8)) return "";
  return text;
}

auto BundleOf(const f::path& self) -> std::optional<AppBundle> {
  const auto contents = self.parent_path().parent_path();
  const auto app = contents.parent_path();
  if (self.parent_path().filename() != "Helpers" || contents.filename() != "Contents" || app.extension() != ".app" ||
      !f::exists(contents / "Info.plist"))
    return std::nullopt;
  const auto path = app.string();
  const auto url = CFURLCreateFromFileSystemRepresentation(nullptr, reinterpret_cast<const UInt8*>(path.data()),
                                                           static_cast<CFIndex>(path.size()), true);
  const auto bundle = url ? CFBundleCreate(nullptr, url) : nullptr;
  if (url) CFRelease(url);
  if (!bundle) return std::nullopt;
  AppBundle out{app, InfoString(bundle, "TsugumiChannel") == "release", InfoString(bundle, "CFBundleDisplayName"), {}};
  if (out.name.empty()) out.name = InfoString(bundle, "CFBundleName");
  out.version = InfoString(bundle, "CFBundleShortVersionString");
  CFRelease(bundle);
  if (out.name.empty()) out.name = "Tsugumi";
  return out;
}
#endif

}  // namespace

auto LaunchFromEnvironment(const f::path& executable, std::string application)
    -> Launch {
  Launch launch;
  launch.application = std::move(application);
  const auto self = f::weakly_canonical(executable);
#ifdef __APPLE__
  if (const auto bundle = BundleOf(self)) {
    // Inside the Mac app: its own host, started as the app starts it
    // (CoreHostClient.swift, HostRuntimeConfiguration.swift), in the support
    // folder of the app's channel (AppChannel.swift).
    const auto resources = bundle->app / "Contents" / "Resources";
    const auto macos = bundle->app / "Contents" / "MacOS";
    const auto support = !Env("TSUGUMI_SUPPORT_DIR").empty()
                             ? f::path(Env("TSUGUMI_SUPPORT_DIR"))
                             : Home() / "Library" / "Application Support" / (bundle->release ? "Tsugumi" : "Tsugumi-dev");
    launch.app = bundle->app;
    launch.application = bundle->name;
    launch.version = bundle->version;
    launch.root = resources;
    launch.hostd = !Env("TSUGUMI_HOSTD").empty() ? f::path(Env("TSUGUMI_HOSTD")) : macos / "tsugumi-hostd";
    launch.web_root = !Env("TSUGUMI_WEB_ROOT").empty() ? f::path(Env("TSUGUMI_WEB_ROOT")) : resources / "web";
    launch.demos = resources / "demos";
    if (!Env("TSUGUMI_WEB_PORT").empty()) launch.web_port = std::stoi(Env("TSUGUMI_WEB_PORT"));
    launch.state = !Env("TSUGUMI_HOST_STATE").empty() ? f::absolute(Env("TSUGUMI_HOST_STATE")) : support / "host-core";
    launch.runtime = {"--vmhost", !Env("TSUGUMI_VMHOST").empty() ? Env("TSUGUMI_VMHOST") : (macos / "tsugumi-vmhost").string(),
                      "--vm-support", support.string(),
                      "--vm-image", !Env("TSUGUMI_VM_IMAGE").empty() ? Env("TSUGUMI_VM_IMAGE") : (resources / "tsugumi-vm").string()};
    return launch;
  }
#endif
  // A checkout's build/cli/tsugumi, or an installed runtime's bin/tsugumi.
  launch.root = !Env("TSUGUMI_REPO").empty() ? f::path(Env("TSUGUMI_REPO"))
                                              : self.parent_path().parent_path();
  if (!f::exists(launch.root / "VERSION") && f::exists(launch.root.parent_path() / "VERSION"))
    launch.root = launch.root.parent_path();
  const auto build = !Env("TSUGUMI_BUILD_DIR").empty() ? f::path(Env("TSUGUMI_BUILD_DIR"))
                                                        : launch.root / "build";
  launch.hostd = !Env("TSUGUMI_HOSTD").empty()
                     ? f::path(Env("TSUGUMI_HOSTD"))
                     : FirstExisting({self.parent_path() / "tsugumi-hostd", launch.root / "bin" / "tsugumi-hostd",
                                      build / "hostd" / "tsugumi-hostd"});
  launch.web_root = !Env("TSUGUMI_WEB_ROOT").empty() ? f::path(Env("TSUGUMI_WEB_ROOT"))
                                                      : launch.root / "ui" / "web" / "dist" / "public";
  if (!Env("TSUGUMI_WEB_PORT").empty()) launch.web_port = std::stoi(Env("TSUGUMI_WEB_PORT"));
#ifdef __APPLE__
  // The support folder of the Mac app of the same channel (AppChannel.swift):
  // a release shares the release app's, a build from source the dev app's.
#ifdef TSUGUMI_RELEASE
  constexpr auto kSupportFolder = "Tsugumi";
#else
  constexpr auto kSupportFolder = "Tsugumi-dev";
#endif
  const auto support = !Env("TSUGUMI_SUPPORT_DIR").empty()
                           ? f::path(Env("TSUGUMI_SUPPORT_DIR"))
                           : Home() / "Library" / "Application Support" / kSupportFolder;
  const auto data = !Env("TSUGUMI_WEB_DATA").empty() ? f::path(Env("TSUGUMI_WEB_DATA")) : support / "web";
  // The desktop app's host: the same VM, store, settings and recent projects.
  launch.state = support / "host-core";
#else
  const auto xdg = !Env("XDG_DATA_HOME").empty() ? f::path(Env("XDG_DATA_HOME")) : Home() / ".local" / "share";
  const auto data = !Env("TSUGUMI_WEB_DATA").empty() ? f::path(Env("TSUGUMI_WEB_DATA")) : xdg / "tsugumi-web";
  launch.state = data / "host-core";
#endif
  if (!Env("TSUGUMI_HOST_STATE").empty()) launch.state = f::absolute(Env("TSUGUMI_HOST_STATE"));
  launch.demos = Env("TSUGUMI_DEMOS_DIR");
  if (!Env("TSUGUMI_VMHOST").empty()) {
    // The shared Mac VM's helper (a stand-in for it in checks).
    const auto vm_support = !Env("TSUGUMI_SUPPORT_DIR").empty() ? f::path(Env("TSUGUMI_SUPPORT_DIR")) : data.parent_path();
    launch.runtime = {"--vmhost", Env("TSUGUMI_VMHOST"), "--vm-support", vm_support.string(),
                      "--vm-image", Env("TSUGUMI_VM_IMAGE")};
  } else {
    const auto pick = [&](const char* name, const f::path& fallback) {
      return !Env(name).empty() ? Env(name) : fallback.string();
    };
    launch.runtime = {"--tsugumid", pick("TSUGUMID", FirstExisting({self.parent_path() / "tsugumid", build / "tsugumid" / "tsugumid"})),
                      "--worker", pick("TSUGUMI_WORKER", FirstExisting({self.parent_path() / "tsugumi-worker", build / "workerd" / "tsugumi-worker"})),
                      "--environment-dir", (data / "env").string()};
    if (const auto dir = Env("TSUGUMI_NIX_DIR"); !dir.empty())
      launch.runtime.insert(launch.runtime.end(), {"--nix-dir", dir});
  }
  return launch;
}

namespace {
// The size-prefixed EnsureReply `tsugumi-hostd --ensure` prints, or nothing
// when the host ended before it answered.
auto ReadEnsureReply(int fd) -> std::optional<Tsugumi::Host::EnsureReplyT> {
  const auto read_exactly = [fd](std::string& bytes, size_t count) {
    bytes.resize(count);
    for (size_t done = 0; done < count;) {
      const auto n = ::read(fd, bytes.data() + done, count - done);
      if (n < 0 && errno == EINTR) continue;
      if (n <= 0) return false;
      done += static_cast<size_t>(n);
    }
    return true;
  };
  constexpr uint32_t kLimit = 1 << 20;
  std::string bytes;
  if (!read_exactly(bytes, sizeof(uint32_t))) return std::nullopt;
  const auto size = flatbuffers::ReadScalar<uint32_t>(bytes.data());
  if (size == 0 || size > kLimit) return std::nullopt;
  std::string body;
  if (!read_exactly(body, size)) return std::nullopt;
  bytes += body;
  flatbuffers::Verifier::Options options;
  options.check_alignment = false;  // bytes in a std::string need not be aligned
  flatbuffers::Verifier verifier(reinterpret_cast<const uint8_t*>(bytes.data()), bytes.size(), options);
  if (!verifier.VerifySizePrefixedBuffer<Tsugumi::Host::EnsureReply>(nullptr)) return std::nullopt;
  Tsugumi::Host::EnsureReplyT reply;
  flatbuffers::GetSizePrefixedRoot<Tsugumi::Host::EnsureReply>(bytes.data())->UnPackTo(&reply);
  return reply;
}
}  // namespace

auto EnsureHost(const Launch& launch) -> Ready {
  if (!f::exists(launch.hostd))
    throw std::runtime_error("tsugumi-hostd not found: " + launch.hostd.string() + " (build the core first)");
  // Each start gets a short private socket folder; the host keeps its own
  // stable broker folder.
  const f::path sockets_root = !Env("TSUGUMI_SOCKET_DIR").empty() ? f::path(Env("TSUGUMI_SOCKET_DIR")) : f::path("/tmp");
  const auto sockets = sockets_root / ("tsugumi-host-" + RandomName());
  if (::mkdir(sockets.c_str(), 0700) != 0)
    throw std::runtime_error("cannot create " + sockets.string() + ": " + std::strerror(errno));
  // hostd creates and numbers its state folder. Until it published
  // readiness, its log lives beside the state folder.
  const auto parent = launch.state.parent_path();
  f::create_directories(parent);
  ::chmod(parent.c_str(), 0700);
  const auto state_log = launch.state / "host.log";
  const auto log_path = f::exists(launch.state) ? state_log : parent / (".host-startup-" + RandomName() + ".log");
  std::vector<std::string> args = {launch.hostd.string(),
                                   "--ensure",
                                   "--state-dir",
                                   launch.state.string(),
                                   "--application-name",
                                   launch.application,
                                   "--unix",
                                   (sockets / "agent.sock").string(),
                                   "--repo-root",
                                   launch.root.string()};
  if (!launch.demos.empty()) args.insert(args.end(), {"--demos-dir", launch.demos.string()});
  args.insert(args.end(), launch.runtime.begin(), launch.runtime.end());
  if (f::exists(launch.web_root / "index.html")) {
    args.insert(args.end(), {"--web-root", launch.web_root.string()});
    if (launch.web_port) args.insert(args.end(), {"--web-port", std::to_string(launch.web_port)});
  }
  int out[2];
  if (::pipe(out) != 0) throw std::runtime_error("pipe failed");
  const int log = ::open(log_path.c_str(), O_WRONLY | O_CREAT | O_APPEND | O_CLOEXEC, 0600);
  if (log < 0) throw std::runtime_error("cannot open " + log_path.string());
  const pid_t child = ::fork();
  if (child < 0) throw std::runtime_error("fork failed");
  if (child == 0) {
    // Its own session: the host outlives this command and its terminal.
    ::setsid();
    const int null = ::open("/dev/null", O_RDONLY);
    ::dup2(null, 0);
    ::dup2(out[1], 1);
    ::dup2(log, 2);
    std::vector<char*> argv;
    for (auto& a : args) argv.push_back(a.data());
    argv.push_back(nullptr);
    ::execv(argv[0], argv.data());
    _exit(127);
  }
  ::close(out[1]);
  ::close(log);
  const auto reply = ReadEnsureReply(out[0]);
  ::close(out[0]);
  const auto* published = reply ? reply->outcome.AsHostReady() : nullptr;
  if (!published) {
    ::waitpid(child, nullptr, 0);
    f::remove(sockets);
    const auto* locked = reply ? reply->outcome.AsHostStateLocked() : nullptr;
    throw std::runtime_error(locked ? locked->message
                                    : "the Tsugumi host did not start; see " + log_path.string());
  }
  Ready ready = *published;
  if (ready.pid == child) {
    if (log_path != state_log) f::rename(log_path, state_log);
  } else {
    // Another host runs: this child only reported it.
    ::waitpid(child, nullptr, 0);
    f::remove(sockets);
    std::error_code ignored;
    if (log_path != state_log && f::file_size(log_path, ignored) == 0) f::remove(log_path, ignored);
  }
  return ready;
}

auto ConnectAgent(const Ready& ready, bool user) -> std::unique_ptr<client::Connection> {
  client::Options options;
  options.protocol = client::Protocol::Agent;
  options.endpoint = "unix:" + ready.unix_socket;
  auto connection = std::make_unique<client::Connection>(options);
  if (auto error = connection->Start().get()) throw std::runtime_error(error.message);
  Tsugumi::Service::HelloRequestT hello;
  hello.token = user ? ready.user_token : ready.external_token;
  AgentCall<Tsugumi::Service::HelloResult>(*connection, std::move(hello));
  return connection;
}

}  // namespace tsugumi::cli
