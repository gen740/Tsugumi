// The dashboard administrator's password: set by a person on the command
// line, or generated once and printed when the listener first starts.
#pragma once

#include <filesystem>
#include <span>

namespace tsugumi::workerd {

// `tsugumi-workerd admin-password [--state-dir DIR]`.
auto admin_password_main(std::filesystem::path root, std::span<char*> args)
    -> int;
// Writes a random initial password and prints it, unless one is set.
auto initialize_admin_password(const std::filesystem::path& root) -> void;

}  // namespace tsugumi::workerd
