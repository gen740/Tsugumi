// The Card isolation this host offers: bubblewrap, Seatbelt, delegated
// cgroups, GUI sockets, and the capacity Cards can be limited to.
#include "worker_host.hh"

#include <unistd.h>

#include <algorithm>
#include <cerrno>
#include <fstream>
#include <set>
#include <sstream>

#ifdef __APPLE__
#include <sys/sysctl.h>
#else
#include <linux/magic.h>
#include <sys/vfs.h>
#endif

#include "tsugumi/util/fs.hh"
#include "tsugumi/util/log.hh"
#include "tsugumi/workerd/worker_proc.hh"

#ifndef TSUGUMI_BWRAP
#define TSUGUMI_BWRAP ""
#endif

namespace tsugumi {

#ifndef __APPLE__
auto delegated_root() -> std::filesystem::path {
  const auto* root = ::getenv("TSUGUMI_CARD_CGROUP_ROOT");
  return root ? std::filesystem::path(root) : std::filesystem::path{};
}

auto cgroup_write(const std::filesystem::path& path, const std::string& value)
    -> void {
  std::ofstream file(path);
  file << value;
  file.close();
  if (!file)
    throw Failed(FailureKind::unsupported,
                 "cannot configure delegated Card cgroup " + path.string());
}

auto gui_socket() -> std::optional<GuiSocket> {
  namespace fs = std::filesystem;
  if (const auto* display = ::getenv("WAYLAND_DISPLAY"); display && *display) {
    fs::path socket = display;
    if (!socket.is_absolute()) {
      const auto* root = ::getenv("XDG_RUNTIME_DIR");
      if (root && fs::path(root).is_absolute() && socket == socket.filename())
        socket = fs::path(root) / socket;
    }
    std::error_code error;
    if (socket.is_absolute() && fs::is_socket(socket, error))
      return GuiSocket{"WAYLAND_DISPLAY", socket.string(), socket.string()};
  }
  if (const auto* display = ::getenv("DISPLAY"); display && display[0] == ':') {
    std::string number = display + 1;
    number.erase(!number.contains('.') ? number.size() : number.find('.'));
    std::error_code error;
    if (!number.empty() &&
        number.find_first_not_of("0123456789") == std::string::npos &&
        fs::is_socket("/tmp/.X11-unix/X" + number, error))
      return GuiSocket{"DISPLAY", display, "/tmp/.X11-unix"};
  }
  return std::nullopt;
}
#endif

auto worker_has_bwrap() -> bool {
#ifdef __linux__
  return *TSUGUMI_BWRAP && ::access(TSUGUMI_BWRAP, X_OK) == 0;
#else
  return false;
#endif
}

#ifdef __APPLE__
auto worker_has_seatbelt() -> bool {
  return ::access("/usr/bin/sandbox-exec", X_OK) == 0;
}
#endif

auto worker_capacity(const std::filesystem::path& cgroup)
    -> ExecutionResources {
  ExecutionResources capacity;
  const auto cpus = ::sysconf(_SC_NPROCESSORS_ONLN);
  if (cpus > 0) capacity.cpu_millis = cpus * 1000;
#ifdef __linux__
  const auto pages = ::sysconf(_SC_PHYS_PAGES);
  const auto page_size = ::sysconf(_SC_PAGESIZE);
  if (pages > 0 && page_size > 0)
    capacity.memory_bytes = static_cast<uint64_t>(pages) * page_size;

  // Card processes inherit the daemon's affinity and enter a child of the
  // delegated group. Its cpuset can differ from the daemon's own cpuset.
  const auto cpu_set = [](std::string list) {
    std::replace(list.begin(), list.end(), ',', ' ');
    std::istringstream input(list);
    std::set<unsigned> result;
    for (unsigned first; input >> first;) {
      auto last = first;
      if (input.peek() == '-') {
        input.get();
        input >> last;
      }
      for (auto cpu = first; cpu <= last; ++cpu) result.insert(cpu);
    }
    return result;
  };
  std::ifstream status("/proc/thread-self/status");
  std::string line;
  std::set<unsigned> allowed;
  while (std::getline(status, line))
    if (line.starts_with("Cpus_allowed_list:"))
      allowed = cpu_set(line.substr(line.find(':') + 1));
  auto group = cgroup;
  if (group.empty()) {
    group = "/sys/fs/cgroup";
    std::ifstream membership("/proc/self/cgroup");
    while (std::getline(membership, line)) {
      if (!line.starts_with("0::/")) continue;
      auto member = group / line.substr(4);
      if (std::ifstream(member / "cgroup.controllers")) group = member;
      break;
    }
  }
  std::ifstream cpuset(group / "cpuset.cpus.effective");
  if (cpuset >> line) {
    const auto effective = cpu_set(line);
    std::erase_if(allowed, [&](auto cpu) { return !effective.contains(cpu); });
  }
  capacity.cpu_millis = allowed.size() * 1000;
  // Both max files constrain all descendants. A child can say "max" while
  // its parent limits it to a fraction of a CPU or of physical RAM.
  std::error_code error;
  group = std::filesystem::canonical(group, error);
  while (!group.empty() && std::ifstream(group / "cgroup.controllers")) {
    uint64_t quota, period, bytes;
    if (std::ifstream(group / "cpu.max") >> quota >> period && period)
      capacity.cpu_millis =
          std::min<uint64_t>(capacity.cpu_millis, quota * 1000 / period);
    if (std::ifstream(group / "memory.max") >> bytes)
      capacity.memory_bytes = std::min(capacity.memory_bytes, bytes);
    if (group == group.root_path()) break;
    group = group.parent_path();
  }
#else
  (void)cgroup;
  size_t size = sizeof capacity.memory_bytes;
  ::sysctlbyname("hw.memsize", &capacity.memory_bytes, &size, nullptr, 0);
#endif
  return capacity;
}

auto local_worker_capacity() -> ExecutionResources {
#ifdef __linux__
  return worker_capacity(delegated_root());
#else
  return worker_capacity({});
#endif
}

auto worker_limits_available() -> bool {
#ifdef __linux__
  const auto root = delegated_root();
  struct statfs kind{};
  if (!worker_has_bwrap() || !root.is_absolute() ||
      ::statfs(root.c_str(), &kind) != 0 ||
      kind.f_type != CGROUP2_SUPER_MAGIC ||
      ::access(root.c_str(), W_OK | X_OK) != 0 ||
      ::access((root / "cgroup.procs").c_str(), W_OK) != 0)
    return false;
  const auto enabled = fs::read_file(root / "cgroup.subtree_control");
  return enabled && enabled->find("cpu") != std::string::npos &&
         enabled->find("memory") != std::string::npos;
#else
  return false;
#endif
}

auto worker_gui_available() -> bool {
#ifdef __linux__
  return worker_has_bwrap() && gui_socket().has_value();
#else
  return false;
#endif
}

auto remove_card_cgroup(const std::filesystem::path& path) -> void {
#ifdef __linux__
  if (path.empty()) return;
  std::error_code error;
  if (!std::filesystem::exists(path, error)) return;
  try {
    cgroup_write(path / "cgroup.kill", "1");
  } catch (const Failed&) {
  }
  for (int i = 0; i < 50; ++i) {
    if (::rmdir(path.c_str()) == 0 || errno == ENOENT) return;
    if (errno != EBUSY) break;
    ::usleep(10000);
  }
  log::warn("could not remove Card cgroup " + path.string());
#else
  (void)path;
#endif
}

auto worker_uid_on_host() -> bool { return !worker_has_bwrap(); }

}  // namespace tsugumi
