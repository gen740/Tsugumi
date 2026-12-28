// Job supervision: the detached supervisor each running job has, its identity
// and lock, and the namespaces and cgroup its invocation runs in.
#pragma once

#include <sys/types.h>

#include <cstdint>
#include <string>

#include "tsugumi/util/fd.hh"
#include "journal.hh"
#include "tsugumi/util/sha256_hex.hh"
#include "tsugumi/workerd/protocol.hh"

namespace tsugumi::workerd {

// The descriptor a supervisor inherits its job's lock on.
inline constexpr int kSupervisorLockFd = 5;

// This boot's identity; a recorded supervisor pid is only valid within it.
auto boot() -> std::string;
// When `pid` started, in clock ticks since boot, to tell a reused pid apart.
auto process_start(pid_t pid) -> uint64_t;
auto process_fd(pid_t pid) -> Fd;
// A pidfd of the supervisor `state` records, while that process still runs.
auto supervisor_process(const Record& state) -> Fd;
// Wakes the supervisor of a job that is cancelling.
auto notify_cancel(const Record& state) -> void;
// Requires an owned delegated cgroup v2 subtree (none when `root` is empty)
// and enables its CPU and memory controllers for the job groups below it.
auto check_cgroups(const stdfs::path& root) -> void;
// The job's cgroup below `root`, or empty without a root.
auto cgroup_path(const stdfs::path& root, const Journal& journal,
                 const Sha256Hex& job) -> stdfs::path;
// The job's supervisor lock file; writable when its closing must also wake
// the listener.
auto supervisor_lock(const Journal& journal, const Sha256Hex& job,
                     bool notify_on_exit = false) -> Fd;
// Takes the lock without waiting; false while a supervisor holds it.
auto try_supervisor_lock(const Fd& lock) -> bool;
// Fails unless unprivileged user, mount and PID namespaces are available.
auto check_namespace(const std::string& self) -> void;
// `--supervise`: runs the job's invocation in namespaces of its own, holding
// the inherited lock `lockfd`, and records how the job ended.
auto supervise(const std::string& self, const stdfs::path& root,
               const Sha256Hex& job, int lockfd, const stdfs::path& store,
               const stdfs::path& cgroup_root, const std::string& nix_max_jobs,
               const std::string& nix_cores) -> int;
// `--invoke` (invocation.cc): realises and runs the job inside them.
auto invoke(const stdfs::path& directory, const stdfs::path& blobs,
            const stdfs::path& store, const stdfs::path& group,
            const NixBuildLimits& limits) -> void;

}  // namespace tsugumi::workerd
