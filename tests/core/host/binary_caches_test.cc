#include "host/binary_caches.hh"

#include <fcntl.h>
#include <gtest/gtest.h>
#include <signal.h>
#include <unistd.h>

#include <cstdio>
#include <cstdlib>
#ifdef __APPLE__
#include <crt_externs.h>
#endif
#include <filesystem>
#include <initializer_list>
#include <ranges>
#include <string>
#include <vector>

#include "tsugumi/protocol/binary_caches_generated.h"
#include "tsugumi/util/fs.hh"
#include "tsugumi/util/process.hh"

namespace tsugumi::host {
namespace {
namespace H = Tsugumi::Host;
constexpr auto kId = "01234567-89ab-cdef-0123-456789abcdef";
auto Cache(std::string url = "https://cache.example.org/team")
    -> H::BinaryCacheEditT {
  H::BinaryCacheEditT cache;
  cache.id = kId;
  cache.name = "Research";
  cache.url = std::move(url);
  cache.public_key = "research:BwcHBwcHBwcHBwcHBwcHBwcHBwcHBwcHBwcHBwcHBwc=";
  return cache;
}
auto List(std::initializer_list<H::BinaryCacheEditT> caches)
    -> H::BinaryCachesPutRequestT {
  H::BinaryCachesPutRequestT request;
  for (const auto& cache : caches)
    request.caches.push_back(std::make_unique<H::BinaryCacheEditT>(cache));
  return request;
}
class BinaryCaches : public testing::Test {
 protected:
  void SetUp() override {
    std::string pattern =
        (std::filesystem::temp_directory_path() / "binary-caches-XXXXXX")
            .string();
    ASSERT_NE(::mkdtemp(pattern.data()), nullptr);
    root = pattern;
  }
  void TearDown() override { std::filesystem::remove_all(root); }
  std::filesystem::path root;
};
TEST_F(BinaryCaches, RejectsInjectedSettingsAndCredentials) {
  for (const auto* url :
       {"file:///tmp/cache", "https://user:secret@example.org",
        "https://example.org?token=x", "https://example.org\ntrusted-users = *",
        "https://example.org/#fragment"})
    EXPECT_THROW(SaveBinaryCaches(root, List({Cache(url)})),
                 std::runtime_error);
  auto cache = Cache();
  cache.public_key = "research:not-a-key\ntrusted-users = *";
  EXPECT_THROW(SaveBinaryCaches(root, List({cache})), std::runtime_error);
  cache = Cache("http://cache.example.org/team");
  cache.username = "token";
  cache.password = "secret";
  EXPECT_THROW(SaveBinaryCaches(root, List({cache})), std::runtime_error);
  cache.url = "https://cache.example.org/team";
  cache.password = "secret\nmachine elsewhere password secret";
  EXPECT_THROW(SaveBinaryCaches(root, List({cache})), std::runtime_error);
  cache = Cache();
  cache.id = "not-a-uuid";
  EXPECT_THROW(SaveBinaryCaches(root, List({cache})), std::runtime_error);
  EXPECT_THROW(SaveBinaryCaches(root, List({Cache(), Cache()})),
               std::runtime_error);
  EXPECT_FALSE(std::filesystem::exists(root / "binary-caches.bin"));
}
TEST_F(BinaryCaches, StoresPrivateSettingsAndFreezesBootSnapshot) {
  auto cache = Cache();
  cache.id = "01234567-89AB-CDEF-0123-456789ABCDEF";
  cache.username = "token";
  cache.password = "secret-for-test";
  const auto saved = SaveBinaryCaches(root, List({cache}));
  for (const auto& reply : {saved, LoadBinaryCaches(root)}) {
    ASSERT_EQ(reply.caches.size(), 1u);
    const auto& entry = *reply.caches.front();
    EXPECT_EQ(entry.id, kId);
    EXPECT_EQ(entry.name, "Research");
    EXPECT_EQ(entry.url, "https://cache.example.org/team");
    EXPECT_EQ(entry.public_key, cache.public_key);
    EXPECT_EQ(entry.username, "token");
    EXPECT_TRUE(entry.has_password);
  }
  // The reply never carries the password, in any field.
  flatbuffers::FlatBufferBuilder builder;
  builder.Finish(H::BinaryCaches::Pack(builder, &saved));
  const std::string_view bytes(
      reinterpret_cast<const char*>(builder.GetBufferPointer()),
      builder.GetSize());
  EXPECT_EQ(bytes.find("secret-for-test"), std::string_view::npos);
  const auto file = fs::read_file_or_throw(root / "binary-caches.bin");
  EXPECT_TRUE(Tsugumi::BinaryCaches::CachesBufferHasIdentifier(file.data()));
  const auto snapshot = PrepareBinaryCaches(root);
  EXPECT_TRUE(snapshot.problem.empty());
  EXPECT_NE(snapshot.configuration.find(
                "extra-substituters = https://cache.example.org/team"),
            std::string::npos);
  EXPECT_EQ(snapshot.configuration.find("secret-for-test"), std::string::npos);
  EXPECT_EQ(snapshot.netrc,
            "machine cache.example.org login token password secret-for-test\n");
  EXPECT_EQ(
      std::filesystem::status(root / "binary-caches.bin").permissions() &
          std::filesystem::perms::mask,
      std::filesystem::perms::owner_read | std::filesystem::perms::owner_write);
  SaveBinaryCaches(root, List({}));
  EXPECT_EQ(snapshot.netrc,
            "machine cache.example.org login token password secret-for-test\n");
  EXPECT_TRUE(LoadBinaryCaches(root).caches.empty());
  EXPECT_TRUE(PrepareBinaryCaches(root).configuration.empty());
  EXPECT_TRUE(PrepareBinaryCaches(root).netrc.empty());
}
TEST_F(BinaryCaches, AStoredPasswordStaysUntilReplacedOrCleared) {
  auto cache = Cache();
  cache.username = "token";
  cache.password = "first-secret";
  SaveBinaryCaches(root, List({cache}));
  // The screens send the username without the password they never received.
  cache.password.clear();
  cache.name = "Renamed";
  EXPECT_TRUE(
      SaveBinaryCaches(root, List({cache})).caches.front()->has_password);
  EXPECT_EQ(PrepareBinaryCaches(root).netrc,
            "machine cache.example.org login token password first-secret\n");
  // Another entry never receives it.
  auto other = Cache("https://other.example.org/team");
  other.id = "01234567-89ab-cdef-0123-456789abcdee";
  other.username = "token";
  EXPECT_THROW(SaveBinaryCaches(root, List({cache, other})),
               std::runtime_error);
  cache.password = "second-secret";
  SaveBinaryCaches(root, List({cache}));
  EXPECT_EQ(PrepareBinaryCaches(root).netrc,
            "machine cache.example.org login token password second-secret\n");
  // An empty username removes the credentials.
  cache.username.clear();
  cache.password.clear();
  EXPECT_FALSE(
      SaveBinaryCaches(root, List({cache})).caches.front()->has_password);
  EXPECT_TRUE(PrepareBinaryCaches(root).netrc.empty());
  cache.username = "token";
  EXPECT_THROW(SaveBinaryCaches(root, List({cache})), std::runtime_error);
}
TEST_F(BinaryCaches, InvalidSettingsApplyNothingAndNeverEchoCredentials) {
  namespace B = Tsugumi::BinaryCaches;
  auto stored = [](std::vector<B::CacheT> caches) {
    B::CachesT file;
    for (auto& cache : caches)
      file.caches.push_back(std::make_unique<B::CacheT>(std::move(cache)));
    flatbuffers::FlatBufferBuilder builder;
    B::FinishCachesBuffer(builder, B::Caches::Pack(builder, &file));
    return std::string(
        reinterpret_cast<const char*>(builder.GetBufferPointer()),
        builder.GetSize());
  };
  B::CacheT good;
  good.id = kId;
  good.name = "Research";
  good.url = "https://cache.example.org/team";
  good.public_key = Cache().public_key;
  good.username = "token";
  good.password = "secret-for-test";
  auto bad = good;
  bad.id = "01234567-89ab-cdef-0123-456789abcdee";
  bad.url = "https://other.example.org/team";
  bad.public_key = "research:not-a-key";
  for (const auto& bytes :
       {stored({good, bad}), std::string("secret-for-test"), std::string()}) {
    fs::write_atomic(root / "binary-caches.bin", bytes, 0600);
    EXPECT_THROW(LoadBinaryCaches(root), std::runtime_error);
    const auto snapshot = PrepareBinaryCaches(root);
    EXPECT_TRUE(snapshot.configuration.empty());
    EXPECT_TRUE(snapshot.netrc.empty());
    EXPECT_FALSE(snapshot.problem.empty());
    EXPECT_EQ(snapshot.problem.find("secret-for-test"), std::string::npos);
  }
  // Saving again replaces the unreadable file; its passwords are not kept.
  auto cache = Cache();
  cache.username = "token";
  EXPECT_THROW(SaveBinaryCaches(root, List({cache})), std::runtime_error);
  cache.password = "new-secret";
  EXPECT_NO_THROW(SaveBinaryCaches(root, List({cache})));
  EXPECT_TRUE(PrepareBinaryCaches(root).problem.empty());
}
}  // namespace
}  // namespace tsugumi::host

namespace tsugumi::host {
namespace {
TEST_F(BinaryCaches, OneHostHasOneCredential) {
  auto first = Cache("https://attic.example.org/one");
  first.username = "token";
  first.password = "first";
  auto second = Cache("https://attic.example.org/two");
  second.id = "01234567-89ab-cdef-0123-456789abcdee";
  second.username = "token";
  second.password = "second";
  EXPECT_THROW(SaveBinaryCaches(root, List({first, second})),
               std::runtime_error);
  second.password = first.password;
  EXPECT_NO_THROW(SaveBinaryCaches(root, List({first, second})));
}
}  // namespace
}  // namespace tsugumi::host

#ifndef __APPLE__
extern char** environ;
#endif
namespace tsugumi::host {
namespace {
TEST_F(BinaryCaches, NixDownloadsFromAPrivateCacheWithTheHostSnapshot) {
  int input[2], output[2];
  ASSERT_EQ(::pipe(input), 0);
  ASSERT_EQ(::pipe(output), 0);
  for (const auto fd : {input[0], input[1], output[0], output[1]})
    ::fcntl(fd, F_SETFD, FD_CLOEXEC);
  const auto errors = root / "stderr";
  const auto stderr_fd =
      ::open(errors.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0600);
  ASSERT_GE(stderr_fd, 0);
  proc::Spec spec;
  spec.argv = {"/usr/bin/env", "python3", TSUGUMI_CACHE_PROBE, "--interactive"};
#ifdef __APPLE__
  auto** environment = *_NSGetEnviron();
#else
  auto** environment = ::environ;
#endif
  for (; *environment; ++environment) spec.env.emplace_back(*environment);
  spec.fds = {{0, input[0]}};
  spec.stdout_fd = output[1];
  spec.stderr_fd = stderr_fd;
  const auto child = proc::spawn(spec);
  ::close(input[0]);
  ::close(output[1]);
  ::close(stderr_fd);
  struct Process {
    pid_t pid;
    ~Process() {
      if (pid > 0) {
        proc::kill_group(pid, SIGTERM);
        proc::wait(pid);
      }
    }
  } process{child};
  std::string offered;
  char byte;
  while (::read(output[0], &byte, 1) == 1 && byte != '\n') offered += byte;
  ASSERT_FALSE(offered.empty()) << fs::read_file_or_throw(errors);
  // url, public key, username and password, separated by tabs.
  std::vector<std::string> fields;
  for (const auto field : offered | std::views::split('\t'))
    fields.emplace_back(field.begin(), field.end());
  ASSERT_EQ(fields.size(), 4u) << offered;
  auto cache = Cache(fields[0]);
  cache.name = "Probe";
  cache.public_key = fields[1];
  cache.username = fields[2];
  cache.password = fields[3];
  SaveBinaryCaches(root, List({cache}));
  const auto snapshot = PrepareBinaryCaches(root);
  ASSERT_TRUE(snapshot.problem.empty()) << snapshot.problem;
  const auto directory = root / "snapshot";
  std::filesystem::create_directory(directory);
  fs::write_atomic(directory / "nix.conf", snapshot.configuration, 0600);
  fs::write_atomic(directory / "netrc", snapshot.netrc, 0600);
  const auto request = directory.string() + '\n';
  ASSERT_EQ(::write(input[1], request.data(), request.size()),
            static_cast<ssize_t>(request.size()));
  ::close(input[1]);
  while (::read(output[0], &byte, 1) == 1) {
  }
  ::close(output[0]);
  const auto status = proc::wait(child);
  process.pid = -1;
  EXPECT_TRUE(proc::exited_ok(status)) << fs::read_file_or_throw(errors);
}
}  // namespace
}  // namespace tsugumi::host
