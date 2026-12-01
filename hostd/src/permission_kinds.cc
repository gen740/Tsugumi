#include "host/permission_kinds.hh"

namespace tsugumi::host {
auto PermissionKinds() -> Tsugumi::Host::PermissionKindsT {
  using enum Tsugumi::Service::PermissionKind;
  return {.kinds = {network, sandbox_off, sandbox_options, gui,
                    host_folder_read, host_folder_write, nix_source, secret,
                    device}};
}
}  // namespace tsugumi::host
