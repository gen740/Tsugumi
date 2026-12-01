// The dashboard administrator's password: set by a person on the command
// line, or generated once and printed when the listener first starts.
#include "admin_password.hh"

#include <openssl/rand.h>
#include <termios.h>
#include <unistd.h>

#include <array>
#include <iostream>
#include <stdexcept>
#include <string>
#include <string_view>

#include "journal.hh"
#include "tsugumi/rpc/password.hh"
#include "tsugumi/util/fs.hh"

namespace tsugumi::workerd {

namespace {
// Reads the new administrator password: twice without echo from a terminal,
// otherwise one line from standard input.
auto read_password() -> std::string {
  const auto line = [] {
    std::string text;
    if (!std::getline(std::cin, text))
      throw std::runtime_error("no password was given");
    if (!text.empty() && text.back() == '\r') text.pop_back();
    return text;
  };
  if (!::isatty(STDIN_FILENO)) return line();
  termios saved{};
  if (::tcgetattr(STDIN_FILENO, &saved) != 0)
    throw std::runtime_error("cannot read the terminal settings");
  auto quiet = saved;
  quiet.c_lflag &= ~static_cast<tcflag_t>(ECHO);
  struct Restore {
    termios value;
    ~Restore() { ::tcsetattr(STDIN_FILENO, TCSANOW, &value); }
  } restore{saved};
  ::tcsetattr(STDIN_FILENO, TCSANOW, &quiet);
  std::cerr << "New administrator password: " << std::flush;
  auto first = line();
  std::cerr << "\nRepeat it: " << std::flush;
  const auto second = line();
  std::cerr << '\n';
  if (first != second) throw std::runtime_error("the passwords differ");
  return first;
}
}  // namespace

auto admin_password_main(stdfs::path root, std::span<char*> args) -> int {
  for (size_t i = 0; i < args.size(); ++i) {
    if (std::string_view(args[i]) == "--state-dir" && i + 1 < args.size())
      root = args[++i];
    else
      throw std::runtime_error(
          "usage: tsugumi-workerd admin-password [--state-dir DIR]");
  }
  if (!root.is_absolute())
    throw std::runtime_error("the state directory must be an absolute path");
  private_directory(root);
  const auto chosen = read_password();
  if (chosen.size() < 8 || chosen.size() > 1024)
    throw std::runtime_error("use a password of 8 to 1024 bytes");
  const auto lock = fs::FileLock::acquire(root / "admin-password.lock");
  fs::write_atomic(root / "admin-password",
                   tsugumi::password::Hash(chosen) + "\n", 0600);
  std::cout << "The administrator password is set. Log in on the dashboard.\n";
  return 0;
}
auto initialize_admin_password(const stdfs::path& root) -> void {
  const auto lock = fs::FileLock::acquire(root / "admin-password.lock");
  const auto path = root / "admin-password";
  if (stdfs::exists(path)) return;

  constexpr std::string_view kAlphabet = "23456789ABCDEFGHJKLMNPQRSTUVWXYZ";
  static_assert(kAlphabet.size() == 32);
  std::array<unsigned char, 20> random{};
  if (RAND_bytes(random.data(), static_cast<int>(random.size())) != 1)
    throw std::runtime_error(
        "cannot generate the initial administrator password");
  std::string initial;
  for (const auto byte : random) initial += kAlphabet[byte % kAlphabet.size()];
  fs::write_atomic(path, tsugumi::password::Hash(initial) + "\n", 0600);
  std::cout
      << "Initial administrator password: " << initial << '\n'
      << "Change it on the dashboard or with tsugumi-workerd admin-password.\n"
      << std::flush;
}

}  // namespace tsugumi::workerd
