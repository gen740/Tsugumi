// How a Card worker process is isolated: the Seatbelt profile on macOS, the
// bubblewrap command and private cgroup on Linux.
#include "worker_sandbox.hh"

#include <fcntl.h>
#include <limits.h>
#include <unistd.h>

#include <algorithm>
#include <cerrno>
#include <set>
#include <system_error>

#include "tsugumi/rpc/trace.hh"
#include "tsugumi/util/crypto.hh"
#include "worker_host.hh"

#ifndef TSUGUMI_BWRAP
#define TSUGUMI_BWRAP ""
#endif
#ifndef TSUGUMI_CACERT
#define TSUGUMI_CACERT ""
#endif

namespace tsugumi {

#ifdef __APPLE__
// Seatbelt checks host paths after symlink resolution (/tmp -> /private/tmp).
auto seatbelt_profile(const WorkerSpawn& sp, const std::string& scratch,
                      const std::filesystem::path& artifacts) -> std::string {
  const bool restrict_files = sp.sandbox.filesystem || sp.sandbox.identity;
  const bool restrict_processes = sp.sandbox.pid || sp.sandbox.identity;
  const bool restrict_services =
      restrict_files || restrict_processes || sp.sandbox.ipc;
  if (!restrict_services && sp.network) return {};

  std::string profile = "(version 1)\n";
  if (restrict_files) {
    profile +=
        "(deny default)\n"
        "(allow process-fork sysctl-read file-read-metadata)\n"
        "(allow signal (target same-sandbox))\n"
        "(allow ipc-posix-shm)\n";
  } else {
    profile += "(allow default)\n";
  }
  if (!sp.network) {
    profile += "(deny network*)\n";
  } else if (restrict_services) {
    profile += "(allow network*)\n";
    if (restrict_files)
      profile += "(deny network-outbound (remote ip \"localhost:*\"))\n";
  }
  if (restrict_services) {
    profile += "(deny mach-lookup mach-register)\n";
    if (sp.network)
      profile +=
          "(allow mach-lookup (global-name \"com.apple.trustd.agent\"))\n";
  }
  if (restrict_files || sp.sandbox.ipc) {
    profile += "(deny network-outbound (remote unix-socket))\n";
    // The worker's data and control sockets are inherited socketpairs.
    if (sp.sandbox.ipc)
      profile += "(deny network-bind (local unix-socket))\n";
    // System DNS uses this socket even when IPC isolation is enabled.
    if (sp.network)
      profile +=
          "(allow network-outbound (remote unix-socket "
          "(path-literal \"/private/var/run/mDNSResponder\")))\n";
  }
  if (restrict_processes) {
    profile +=
        "(deny process-info* signal mach-task* system-socket)\n"
        "(allow process-info* signal (target self) (target children))\n"
        "(deny process-info-listpids)\n"
        "(deny sysctl-read (sysctl-name-prefix \"kern.proc\" \"net.local\" "
        "\"net.inet.tcp.pcblist\" \"net.inet.udp.pcblist\"))\n"
        "(allow syscall-unix)\n"
        "(deny syscall-unix (syscall-number SYS_getppid SYS_getpgid "
        "SYS_getsid))\n";
  }
  if (sp.sandbox.ipc)
    profile +=
        "(deny ipc-posix-shm* ipc-posix-sem* "
        "ipc-sysv-shm ipc-sysv-sem ipc-sysv-msg)\n";
  if (!restrict_files) return profile;

  auto real = [](const std::string& p) {
    std::error_code ec;
    auto c = std::filesystem::weakly_canonical(p, ec);
    return ec ? p : c.string();
  };
  auto quote = [&](const std::string& p) {
    std::string out = "\"";
    for (char ch : real(p)) {
      if (ch == '"' || ch == '\\') out += '\\';
      out += ch;
    }
    return out + "\"";
  };
  // No /bin or /usr/bin: the Card gets no implicit shell or system tools.
  // What it may run are store paths (the tools it declared), the worker, and
  // files in its own folders and grants.
  std::string read =
      "(literal \"/\") (subpath \"/usr/lib\") "
      "(subpath \"/usr/share\") (subpath \"/System/Library\")"
      " (subpath \"/private/var/db/timezone\")";
  std::string devices;
  for (const auto* p :
       {"/dev/null", "/dev/zero", "/dev/random", "/dev/urandom"})
    devices += " (literal " + quote(p) + ")";
  read += devices;
  for (const auto* p :
       {"/etc/hosts", "/etc/resolv.conf", "/etc/protocols", "/etc/services",
        "/etc/group", "/etc/passwd", "/etc/localtime"})
    read += " (literal " + quote(p) + ")";
  std::string exec = "(literal " + quote(sp.worker_binary) + ") (subpath " +
                     quote(scratch) + ")";
  if (sp.packed) {
    for (const auto& path : sp.closure) {
      const auto rule = " (subpath " + quote(path) + ")";
      read += rule;
      exec += rule;
    }
  } else {
    read += " (subpath \"/nix/store\")";
    exec += " (subpath \"/nix/store\")";
  }
  if (std::string_view(TSUGUMI_CACERT).size())
    read += " (literal " + quote(TSUGUMI_CACERT) + ")";
  read += " (literal " + quote(sp.worker_binary) + ") (subpath " +
          quote(scratch) + ")";
  std::string write =
      "(literal \"/dev/null\") (subpath " + quote(scratch) + ")";
  for (const auto& p : sp.ro_paths) {
    read += " (subpath " + quote(p) + ")";
    exec += " (subpath " + quote(p) + ")";
  }
  if (!artifacts.empty()) {
    const auto rule = " (subpath " + quote(artifacts.string()) + ")";
    read += rule;
    write += " (subpath " + quote((artifacts / "outputs").string()) + ")";
  }
  std::string read_only_grants;
  if (!artifacts.empty())
    read_only_grants = " (require-all (subpath " + quote(artifacts.string()) +
                       ") (require-not (subpath " +
                       quote((artifacts / "outputs").string()) + ")))";
  std::string private_paths;
  if (!sp.artifact_store.empty()) {
    private_paths =
        "(deny file-read* file-write* (subpath " + quote(sp.artifact_store) +
        ")"
        " (require-all (subpath " +
        quote(sp.artifact_staging.string()) + ") (require-not (subpath " +
        quote(artifacts.string()) + "))))\n";
  }
  // A granted device: exactly its node, with the ioctls a serial port needs
  // (termios). The path is the node itself, never a folder of devices.
  for (const auto& device : sp.devices) {
    const auto rule = " (literal " + quote(device.source) + ")";
    read += rule;
    write += rule;
    devices += rule;
  }
  for (const auto& bind : sp.binds) {
    const auto rule = " (subpath " + quote(bind.source) + ")";
    read += rule;
    exec += rule;
    if (bind.write)
      write += rule;
    else
      read_only_grants += rule;
  }
  return profile + "(allow process-exec " + exec + ")\n(allow file-read* " +
         read + ")\n(allow file-write* " + write + ")\n(allow file-ioctl " +
         devices + ")\n" +
         (read_only_grants.empty()
              ? ""
              : "(deny file-write* " + read_only_grants + ")\n") +
         private_paths;
}

auto permission_repair(std::string profile, std::optional<uid_t> uid,
                       std::optional<gid_t> gid)
    -> std::function<void(int, const char*)> {
  return [profile, uid, gid](int parent, const char* name) {
    std::filesystem::path target(name);
    if (parent != AT_FDCWD) {
      char path[PATH_MAX];
      if (::fcntl(parent, F_GETPATH, path) != 0)
        throw std::system_error(errno, std::generic_category(),
                                "cannot locate staging directory");
      target = std::filesystem::path(path) / name;
    }
    proc::Spec repair;
    repair.cwd = "/";
    // The Card's own profile, plus exactly the one system tool the repair
    // runs; the Card itself never gets /bin.
    if (!profile.empty())
      repair.argv = {"/usr/bin/sandbox-exec", "-p",
                     profile +
                         "(allow file-read* process-exec (literal "
                         "\"/bin/chmod\"))\n"};
    repair.argv.insert(repair.argv.end(),
                       {"/bin/chmod", "-h", "u+rwx", target.string()});
    repair.uid = uid;
    repair.gid = gid;
    const auto result = proc::run(repair, nullptr, std::nullopt, {});
    if (!proc::exited_ok(result.status))
      throw std::system_error(
          EACCES, std::generic_category(),
          "cannot restore staging directory permissions: " + target.string());
  };
}
#endif

auto card_launch(const WorkerSpawn& sp, const std::string& scratch,
                 [[maybe_unused]] const std::filesystem::path& artifact_scratch,
                 [[maybe_unused]] const std::string& profile) -> CardLaunch {
  CardLaunch launch;
  auto& spec = launch.spec;
  const auto work_dir = scratch + "/work";
  const auto tmp_dir = scratch + "/tmp";
  std::string certificate = TSUGUMI_CACERT;
  std::string temporary = tmp_dir;
  std::vector<std::string> gui_env;
#ifdef __APPLE__
  if (sp.gui || sp.sandbox.limits.limited())
    throw Failed(FailureKind::unsupported,
                 "native macOS does not support GUI grants or sandbox limits");
  if (!sp.devices.empty() && !sp.sandbox.filesystem && !sp.sandbox.identity)
    throw Failed(FailureKind::unsupported,
                 "device grants require filesystem isolation");
  if (!profile.empty()) {
    if (!worker_has_seatbelt())
      throw Failed(FailureKind::permission_denied, "Seatbelt is unavailable");
    spec.argv = {"/usr/bin/sandbox-exec", "-p", profile};
  }
  spec.argv.push_back(sp.worker_binary);
  spec.uid = sp.uid;
  spec.gid = sp.gid;
#else
  const bool bwrap = worker_has_bwrap();
  const bool filesystem = sp.sandbox.filesystem;
  // Never the plain worker in place of isolation or a grant it cannot enforce.
  if (!bwrap && (filesystem || !sp.hidden_paths.empty() || sp.gui ||
                 sp.sandbox.limits.limited() || !sp.network ||
                 sp.sandbox.pid || sp.sandbox.ipc || sp.sandbox.identity))
    throw Failed(FailureKind::unsupported,
                 "the requested Card isolation requires bubblewrap");
  if (!sp.devices.empty() && !filesystem)
    throw Failed(FailureKind::unsupported,
                 "device grants require filesystem isolation");
  if (bwrap) {
    auto& argv = spec.argv;
    argv = {TSUGUMI_BWRAP, "--unshare-user", "--die-with-parent"};
    if (sp.sandbox.pid)
      argv.insert(argv.end(), {"--unshare-pid", "--new-session"});
    if (sp.sandbox.ipc) argv.push_back("--unshare-ipc");
    if (!sp.network) argv.push_back("--unshare-net");
    if (sp.sandbox.identity) {
      argv.insert(argv.end(),
                  {"--uid", "65534", "--gid", "65534", "--cap-drop", "ALL"});
    }
    if (filesystem) {
      argv.insert(argv.end(), {"--dir", "/nix/store", "--dev", "/dev"});
      for (const auto& item : std::set(sp.closure.begin(), sp.closure.end())) {
        const std::filesystem::path member(item);
        if (member.parent_path() != "/nix/store" || member.filename() == "." ||
            member.filename() == "..")
          throw Failed(FailureKind::worker_failed,
                       "invalid realized closure path");
        const auto source =
            (std::filesystem::path(sp.store_path) / member.filename()).string();
        argv.insert(argv.end(), {"--ro-bind", source, item});
      }
      if (!sp.worker_binary.starts_with("/nix/store/"))
        argv.insert(argv.end(),
                    {"--ro-bind", sp.worker_binary, sp.worker_binary});
    } else {
      argv.insert(argv.end(), {"--dev-bind", "/", "/"});
      for (const auto& path : sp.hidden_paths)
        argv.insert(argv.end(), {"--tmpfs", path});
      if (!delegated_root().empty())
        argv.insert(argv.end(), {"--tmpfs", "/sys/fs/cgroup"});
    }
    if (sp.sandbox.pid)
      argv.insert(argv.end(), {"--proc", "/proc"});
    else if (!sp.hidden_paths.empty() && !filesystem)
      // Keep the project mount namespace inaccessible through /proc/PID/root.
      argv.insert(argv.end(), {"--tmpfs", "/proc"});
    if (sp.sandbox.ipc && !filesystem) {
      if (::access("/dev/shm", F_OK) == 0)
        argv.insert(argv.end(), {"--tmpfs", "/dev/shm"});
      if (::access("/dev/mqueue", F_OK) == 0)
        argv.insert(argv.end(), {"--tmpfs", "/dev/mqueue"});
    } else if (sp.sandbox.ipc) {
      argv.insert(argv.end(), {"--tmpfs", "/dev/shm"});
    }
    const auto gui = sp.gui && !sp.shared_vm ? gui_socket() : std::nullopt;
    // Paths under the original /tmp must remain visible after mounting scratch.
    const auto under_tmp = [](const std::string& path) {
      return path == "/tmp" || path.starts_with("/tmp/");
    };
    const bool preserve_tmp =
        !filesystem &&
        (std::ranges::any_of(
             sp.binds,
             [&](const auto& grant) { return under_tmp(grant.source); }) ||
         (gui && gui->variable == "WAYLAND_DISPLAY" && under_tmp(gui->source)));
    if (!preserve_tmp && !under_tmp(scratch) && !under_tmp(sp.worker_binary) &&
        !std::ranges::any_of(sp.ro_paths, under_tmp)) {
      argv.insert(argv.end(), {"--bind", tmp_dir, "/tmp"});
      temporary = "/tmp";
    }
    for (const auto& path : sp.ro_paths)
      argv.insert(argv.end(), {"--ro-bind", path, path});
    if (filesystem || !sp.hidden_paths.empty())
      argv.insert(argv.end(), {"--bind", scratch, scratch});
    if (!filesystem && !sp.hidden_paths.empty() && !artifact_scratch.empty()) {
      const auto root = artifact_scratch.string();
      argv.insert(argv.end(), {"--bind", root, root});
    }
    if (filesystem) {
      for (const auto& bind : sp.binds) {
        std::vector<std::filesystem::path> hidden;
        if (!sp.artifact_store.empty()) {
          const auto source = std::filesystem::canonical(bind.source);
          for (const auto& private_path :
               {std::filesystem::path(sp.artifact_store),
                sp.artifact_staging}) {
            const auto root = std::filesystem::weakly_canonical(private_path);
            const auto relative = source.lexically_relative(root);
            if (!relative.empty() && *relative.begin() != "..")
              throw Failed(FailureKind::permission_denied,
                           "host grant points into private artifact storage");
            const auto child = root.lexically_relative(source);
            if (!child.empty() && *child.begin() != ".." &&
                std::filesystem::exists(root))
              hidden.push_back(std::filesystem::path(bind.target) / child);
          }
        }
        argv.insert(argv.end(), {bind.write ? "--bind" : "--ro-bind",
                                 bind.source, bind.target});
        for (const auto& path : hidden)
          argv.insert(argv.end(), {"--tmpfs", path.string()});
      }
      // Only the granted nodes: --dev gave the worker a /dev of its own.
      for (const auto& device : sp.devices) {
        argv.insert(argv.end(), {"--dev-bind", device.source, device.target});
        // libusb finds a USB device through sysfs: its own directory, read
        // only, and the link the bus lists it by.
        if (!device.sysfs.empty())
          argv.insert(argv.end(), {"--ro-bind", device.sysfs, device.sysfs,
                                   "--symlink", device.sysfs,
                                   device.sysfs_link});
      }
      if (!artifact_scratch.empty()) {
        const auto root = artifact_scratch.string();
        argv.insert(argv.end(), {"--ro-bind", root, root});
        const auto outputs = artifact_scratch / "outputs";
        argv.insert(argv.end(), {"--bind", outputs.string(), outputs.string()});
      }
      if (sp.network)
        for (const char* path :
             {"/etc/resolv.conf", "/etc/hosts", "/etc/nsswitch.conf"})
          argv.insert(argv.end(), {"--ro-bind-try", path, path});
      if (!certificate.empty()) {
        argv.insert(argv.end(),
                    {"--ro-bind", certificate, "/tsugumi-ca-bundle.crt"});
        certificate = "/tsugumi-ca-bundle.crt";
      }
    }
    if (sp.gui) {
      const auto& socket = gui;
      if (!socket)
        throw Failed(FailureKind::unsupported,
                     "grants.gui needs a native Linux GUI socket");
      auto value = socket->value;
      if (socket->variable == "WAYLAND_DISPLAY" && filesystem) {
        value = "/run/tsugumi-wayland";
        argv.insert(argv.end(), {"--bind", socket->source, value});
      }
      if (socket->variable == "DISPLAY" &&
          (filesystem || temporary == "/tmp")) {
        argv.insert(argv.end(), {"--bind", socket->source, socket->source});
        launch.x11_mounted = temporary == "/tmp";
      }
      if (filesystem)
        argv.insert(argv.end(), {"--dev-bind-try", "/dev/dri", "/dev/dri"});
      gui_env.push_back(socket->variable + "=" + value);
    }
    argv.insert(argv.end(), {"--chdir", work_dir, "--", sp.worker_binary});
  } else {
    spec.argv = {sp.worker_binary};
    spec.uid = sp.uid;
    spec.gid = sp.gid;
  }
  if (sp.sandbox.limits.limited()) {
    auto group = sp.cgroup;
    if (group.empty()) {
      if (!worker_limits_available())
        throw Failed(FailureKind::unsupported,
                     "sandbox.limits requires a delegated cgroup v2 subtree");
      group = delegated_root() / ("tsugumi-card-" + crypto::uuid4());
    }
    if (!std::filesystem::create_directory(group))
      throw Failed(FailureKind::unsupported,
                   "cannot create a private Card cgroup");
    try {
      const auto& limits = sp.sandbox.limits;
      if (limits.cpu_millis)
        cgroup_write(group / "cpu.max",
                     std::to_string(limits.cpu_millis * 1000ull) + " 1000000");
      if (limits.memory_bytes)
        cgroup_write(group / "memory.max", std::to_string(limits.memory_bytes));
      spec.cgroup_procs = (group / "cgroup.procs").string();
    } catch (...) {
      remove_card_cgroup(group);
      throw;
    }
    launch.cgroup = std::move(group);
  }
#endif
  spec.argv.insert(spec.argv.end(), {"--package", sp.package});
  if (sp.card_probe) spec.argv.emplace_back("--probe");
  if (sp.packed)
    spec.argv.emplace_back(sp.packed_debug ? "--packed-debug" : "--packed");
  spec.env = {"LANG=C.UTF-8",
              "HOME=" + work_dir,
              "XDG_CONFIG_HOME=" + work_dir + "/.config",
              "XDG_CACHE_HOME=" + work_dir + "/.cache",
              "TMPDIR=" + temporary};
  if (sp.card_probe)
    spec.env.push_back(sp.remote ? "TSUGUMI_WORKER_KIND=remote"
                                 : "TSUGUMI_WORKER_KIND=local");
  // No implicit PATH: only the tools the Card declared to its SDK builder,
  // which the builder installs in the package's bin directory.
  {
    constexpr std::string_view store = "/nix/store";
    auto on_host = sp.package;
    if (on_host.starts_with(store))
      on_host = sp.store_path + on_host.substr(store.size());
    std::error_code ec;
    if (std::filesystem::is_directory(on_host + "/bin", ec))
      spec.env.push_back("PATH=" + sp.package + "/bin");
  }
  for (const auto& bind : sp.binds) {
    auto path = bind.source;
#ifdef __linux__
    if (sp.sandbox.filesystem) path = bind.target;
#endif
    if (!bind.name.empty())
      spec.env.push_back(grant_environment(bind.name) + "=" + path);
  }
  for (const auto& device : sp.devices) {
    auto path = device.source;
#ifdef __linux__
    path = device.target;
#endif
    spec.env.push_back(device_environment(device.name) + "=" + path);
  }
  spec.env.insert(spec.env.end(), gui_env.begin(), gui_env.end());
  if (trace::LaunchEnabled())
    spec.env.push_back(std::string(trace::kLaunchVariable) + "=1");
  if (!certificate.empty()) {
    spec.env.push_back("SSL_CERT_FILE=" + certificate);
    spec.env.push_back("NIX_SSL_CERT_FILE=" + certificate);
  }
  // Not where tsugumid runs, which the sandbox does not let it read (getcwd
  // fails): libraries ask for the current directory while they are imported.
  spec.cwd = work_dir;
  return launch;
}

}  // namespace tsugumi
