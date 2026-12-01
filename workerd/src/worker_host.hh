// Host facilities behind Card isolation, shared by the worker's launch code.
// The probes other components use are declared in worker_proc.hh.
#pragma once

#include <filesystem>
#include <optional>
#include <string>

namespace tsugumi {

// Whether a Card worker runs as its own uid on the host (folders it writes are
// then handed to that uid when tsugumid is root): not under bubblewrap, whose
// user namespace maps the Card's uid to tsugumid's own.
auto worker_uid_on_host() -> bool;

#ifndef __APPLE__
// The delegated cgroup v2 subtree Card limits live in, or empty.
auto delegated_root() -> std::filesystem::path;
auto cgroup_write(const std::filesystem::path& path, const std::string& value)
    -> void;

struct GuiSocket {
  std::string variable;
  std::string value;
  std::string source;
};
// The native Wayland or X11 socket a GUI grant can reach.
auto gui_socket() -> std::optional<GuiSocket>;
#endif

}  // namespace tsugumi
