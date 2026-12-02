// tsugumi-vmd's side of /run/tsugumi-shell (protocol/vm_project.fbs): a
// project's core asks for one project_shell command, which vmd runs as the
// project's shell user. That user is not the core's, so the core's private
// files (its RPC socket, the execution-broker capability, run history and
// scratch) stay out of the command's reach by the VM's own permissions.
#pragma once

#include <unistd.h>

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

#include "tsugumi/protocol/vm_project_generated.h"
#include "tsugumi/util/unix_rights.hh"

namespace tsugumi::vm_guest {
namespace shell_wire = Tsugumi::VMProject;

// A command is at most 64 KiB (the project_shell limit), with its folder.
inline constexpr uint32_t kMaxShellFrame = 80 * 1024;

struct ShellCall {
  shell_wire::ShellRequestT request;
  int out = -1;
  int err = -1;
};

// The first line of /proc/<pid>/cgroup for a process in `id`'s core leaf.
inline auto IsProjectCore(const std::string& cgroup_line, const std::string& id)
    -> bool {
  return cgroup_line == "0::/tsugumi/" + id + "/core";
}

// One request with its two descriptors, or nothing (every descriptor that
// arrived is closed then).
inline auto ReadShellCall(int fd) -> std::optional<ShellCall> {
  std::vector<int> fds;
  const auto fail = [&]() -> std::optional<ShellCall> {
    for (const int received : fds) ::close(received);
    return std::nullopt;
  };
  std::string frame(sizeof(uint32_t), '\0');
  if (!unix_rights::Receive(fd, frame.data(), frame.size(), fds)) return fail();
  const auto size = flatbuffers::ReadScalar<uint32_t>(frame.data());
  if (size == 0 || size > kMaxShellFrame) return fail();
  frame.resize(sizeof(uint32_t) + size);
  if (!unix_rights::Receive(fd, frame.data() + sizeof(uint32_t), size, fds) ||
      fds.size() != 2)
    return fail();
  flatbuffers::Verifier verifier(
      reinterpret_cast<const uint8_t*>(frame.data()), frame.size());
  if (!verifier.VerifySizePrefixedBuffer<shell_wire::ShellRequest>(nullptr))
    return fail();
  ShellCall call;
  flatbuffers::GetSizePrefixedRoot<shell_wire::ShellRequest>(frame.data())
      ->UnPackTo(&call.request);
  if (call.request.command.empty() || !call.request.cwd.starts_with('/') ||
      call.request.command.find('\0') != std::string::npos ||
      call.request.cwd.find('\0') != std::string::npos)
    return fail();
  call.out = fds[0];
  call.err = fds[1];
  return call;
}

inline auto EncodeShellReply(const shell_wire::ShellReplyT& reply)
    -> std::string {
  flatbuffers::FlatBufferBuilder builder;
  builder.FinishSizePrefixed(shell_wire::ShellReply::Pack(builder, &reply));
  return {reinterpret_cast<const char*>(builder.GetBufferPointer()),
          builder.GetSize()};
}

}  // namespace tsugumi::vm_guest
