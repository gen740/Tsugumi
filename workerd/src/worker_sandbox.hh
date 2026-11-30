// How a Card worker process is isolated: the Seatbelt profile on macOS, the
// bubblewrap command and private cgroup on Linux.
#pragma once

#include <sys/types.h>

#include <filesystem>
#include <functional>
#include <optional>
#include <string>

#include "tsugumi/util/process.hh"
#include "tsugumi/workerd/worker_proc.hh"

namespace tsugumi {

#ifdef __APPLE__
// Empty when the Card runs without any Seatbelt restriction.
auto seatbelt_profile(const WorkerSpawn& sp, const std::string& scratch,
                      const std::filesystem::path& artifacts) -> std::string;
// Makes an unreadable staging directory readable again with exactly the
// Card's identity and profile.
auto permission_repair(std::string profile, std::optional<uid_t> uid,
                       std::optional<gid_t> gid)
    -> std::function<void(int, const char*)>;
#endif

struct CardLaunch {
  // The isolated worker command, its identity, environment and directory.
  proc::Spec spec;
  // The private cgroup created for sandbox limits; the caller owns it.
  std::filesystem::path cgroup;
  // The X11 socket folder is bound into the worker's own /tmp.
  bool x11_mounted = false;
};

// Throws Failed when the requested isolation or grant cannot be enforced.
// `profile` is the Seatbelt profile on macOS and unused elsewhere.
auto card_launch(const WorkerSpawn& sp, const std::string& scratch,
                 const std::filesystem::path& artifact_scratch,
                 const std::string& profile) -> CardLaunch;

}  // namespace tsugumi
