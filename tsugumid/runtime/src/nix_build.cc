#include "nix_build.hh"

#include <sys/socket.h>
#include <sys/time.h>
#include <sys/un.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <condition_variable>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <nix/store/build-result.hh>
#include <nix/store/derived-path.hh>
#include <nix/store/globals.hh>
#include <nix/store/indirect-root-store.hh>
#include <nix/store/remote-store.hh>
#include <nix/store/store-open.hh>
#include <nix/util/current-process.hh>
#include <nix/util/environment-variables.hh>
#include <nix/util/file-descriptor.hh>
#include <nix/util/finally.hh>
#include <nix/util/logging.hh>
#include <nix/util/terminal.hh>
#include <optional>
#include <sstream>
#include <stdexcept>
#include <thread>

#include "nix_call_scope.hh"
#include "tsugumi/protocol/nix_evaluator_generated.h"
#include "tsugumi/protocol/vm_project_generated.h"
#include "tsugumi/util/process.hh"
#include "tsugumi/util/text.hh"
#include "tsugumi/workerd/log_limits.hh"
#include "tsugumi/workerd/nix_log.hh"
#include "tsugumi/workerd/store.hh"

namespace tsugumi {

namespace {

namespace E = Tsugumi::NixEvaluator;
namespace V = Tsugumi::VMProject;

using nix_eval::kBuildLogTail;

auto write_build_log(std::string_view line, bool truncated,
                     std::optional<bool> built = std::nullopt,
                     std::optional<uint64_t> cpu_ms = std::nullopt) -> void {
  flatbuffers::FlatBufferBuilder builder;
  const auto text = truncated || built || cpu_ms
                        ? flatbuffers::Offset<flatbuffers::String>{}
                        : builder.CreateString(line);
  builder.FinishSizePrefixed(
      E::CreateBuildLog(builder, text, truncated, built, cpu_ms));
  // Log lines and CPU samples come from different threads: one frame at a
  // time.
  static std::mutex writing;
  std::lock_guard lock(writing);
  nix::writeFull(STDOUT_FILENO,
                 {reinterpret_cast<const char*>(builder.GetBufferPointer()),
                  builder.GetSize()});
}

// The CPU time used for this build client's builds since it began: its own
// process tree, where a store it opens itself runs the builders, and the
// nix-daemon processes serving its connections, with the builders below them
// and those they reaped. It reads those itself where it sees the daemon's
// processes (the same PID namespace, a readable /proc). In the shared VM its
// core has a PID namespace of its own, and tsugumi-vmd, which sees the
// daemon, answers it on TSUGUMI_VM_BUILD_CPU (protocol/vm_project.fbs). A
// derivation another client builds meanwhile runs below that client's daemon
// process and counts there.
class BuildCpu {
 public:
  BuildCpu() : vmd_(connect_vmd()), start_(used()) {}

  // The CPU time so far when it grew since the last sample.
  auto sample() -> std::optional<uint64_t> {
    const auto now = used();
    if (now <= start_ || (last_ && now - start_ <= *last_)) return std::nullopt;
    last_ = now - start_;
    return last_;
  }

 private:
  auto used() -> uint64_t {
    return tsugumi::proc::tree_cpu_ms(::getpid()).value_or(0) +
           tsugumi::proc::nix_daemon_cpu_ms(::getpid()) + ask_vmd();
  }

  static auto connect_vmd() -> nix::AutoCloseFD {
    const auto path = nix::getEnv("TSUGUMI_VM_BUILD_CPU");
    if (!path || path->empty()) return {};
    sockaddr_un address{};
    if (path->size() >= sizeof address.sun_path) return {};
    address.sun_family = AF_UNIX;
    std::memcpy(address.sun_path, path->data(), path->size());
    nix::AutoCloseFD fd(::socket(AF_UNIX, SOCK_STREAM, 0));
    if (!fd) return {};
    nix::unix::closeOnExec(fd.get());
    // An answer is a /proc scan away; a vmd that does not answer in time
    // leaves the build uncounted rather than holding it up.
    const timeval timeout{2, 0};
    ::setsockopt(fd.get(), SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof timeout);
    ::setsockopt(fd.get(), SOL_SOCKET, SO_SNDTIMEO, &timeout, sizeof timeout);
#ifdef SO_NOSIGPIPE
    const int on = 1;
    ::setsockopt(fd.get(), SOL_SOCKET, SO_NOSIGPIPE, &on, sizeof on);
#endif
    if (::connect(fd.get(), reinterpret_cast<sockaddr*>(&address),
                  sizeof address) != 0)
      return {};
    return fd;
  }

  // vmd's count for this process. Without vmd, or once it failed, the last
  // answer stays, so a missing answer never shows as a drop.
  auto ask_vmd() -> uint64_t {
    if (!vmd_) return vmd_last_;
    try {
      flatbuffers::FlatBufferBuilder builder;
      builder.FinishSizePrefixed(V::CreateBuildCpuRequest(builder));
      nix::writeFull(vmd_.get(),
                     {reinterpret_cast<const char*>(builder.GetBufferPointer()),
                      builder.GetSize()},
                     false);
      std::vector<uint8_t> frame(sizeof(uint32_t));
      nix::readFull(vmd_.get(), reinterpret_cast<char*>(frame.data()),
                    frame.size());
      const auto size = flatbuffers::ReadScalar<uint32_t>(frame.data());
      if (size == 0 || size > 4096)
        throw std::runtime_error("invalid build CPU reply");
      frame.resize(sizeof(uint32_t) + size);
      nix::readFull(vmd_.get(),
                    reinterpret_cast<char*>(frame.data()) + sizeof(uint32_t),
                    size);
      // Verified with its prefix: the builder aligns the whole frame.
      flatbuffers::Verifier verifier(frame.data(), frame.size());
      if (!verifier.VerifySizePrefixedBuffer<V::BuildCpuReply>(nullptr))
        throw std::runtime_error("invalid build CPU reply");
      const auto* reply =
          flatbuffers::GetSizePrefixedRoot<V::BuildCpuReply>(frame.data());
      if (!reply->cpu_ms()) throw std::runtime_error("no build CPU time");
      vmd_last_ = std::max(vmd_last_, *reply->cpu_ms());
    } catch (const std::exception&) {
      vmd_.close();
    }
    return vmd_last_;
  }

  nix::AutoCloseFD vmd_;
  uint64_t vmd_last_ = 0;
  uint64_t start_;
  std::optional<uint64_t> last_;
};

// The project's permanent root: a symlink, recreated on every use (its age
// tells when the result was last needed).
void add_root(nix::Store& store, const std::string& out,
                     const std::filesystem::path& link) {
  static std::atomic<uint64_t> serial{0};
  std::filesystem::create_directories(link.parent_path());
  auto tmp = link;
  tmp +=
      ".tmp-" + std::to_string(::getpid()) + "-" + std::to_string(++serial);
  std::error_code ec;
  std::filesystem::remove(tmp, ec);
  std::filesystem::create_symlink(out, tmp);
  std::filesystem::rename(tmp, link);
  std::string l = link.string();
  if (!l.starts_with("/nix/var/nix/gcroots/")) {
    // Outside the GC root folder (a project on a development host): the
    // daemon records it as an indirect root.
    if (auto* ir = dynamic_cast<nix::IndirectRootStore*>(&store))
      ir->addIndirectRoot(link);
  }
}

}  // namespace

auto NixEvaluator::build_client(int argc, char** argv) -> std::optional<int> {
  if (argc < 2 || std::string_view(argv[1]) != "--nix-build-client")
    return std::nullopt;
  const bool sandboxed =
      argc == 6 && std::string_view(argv[5]) == "--sandboxed";
  if (argc != 5 && !sandboxed) return 2;

  try {
    NixStore::init_process();
    if (*argv[3])
      nix::settings.getWorkerSettings().maxBuildJobs.set(argv[3], false);
    if (*argv[4])
      nix::settings.getLocalSettings().buildCores.set(argv[4], false);
    if (sandboxed) {
      nix::settings.set("sandbox", "true");
      nix::settings.set("sandbox-fallback", "false");
      nix::settings.set("builders", "");
    }
    auto sink = std::make_unique<NixLogSink>(
        [sandboxed, truncated = false](const std::string& line) mutable {
          if (sandboxed) {
            const std::string_view text(line);
            write_build_log(text.substr(text.size() > kBuildLogTail
                                            ? text.size() - kBuildLogTail
                                            : 0),
                            false);
            return;
          }
          if (truncated) return;
          truncated = line.size() >= kInvocationLogLimitBytes;
          write_build_log(line, truncated);
        });
    auto store = nix::openStore();
    const auto drv = store->parseStorePath(argv[2]);
    nix::logger = std::move(sink);
    // Every second while it builds, and once more when it is done, the CPU
    // time its builds used so far.
    BuildCpu cpu;
    const auto report_cpu = [&cpu] {
      if (const auto used = cpu.sample())
        write_build_log("", false, std::nullopt, *used);
    };
    std::jthread sampler([&](std::stop_token stop) {
      std::mutex mutex;
      std::condition_variable_any tick;
      for (;;) {
        std::unique_lock lock(mutex);
        tick.wait_for(lock, stop, std::chrono::seconds(1), [] { return false; });
        if (stop.stop_requested()) return;
        report_cpu();
      }
    });
    const auto stop_sampler = [&] {
      if (!sampler.joinable()) return;
      sampler.request_stop();
      sampler.join();
      report_cpu();
    };
    Finally stop_sampling(stop_sampler);
    // Only guest vmd sets TSUGUMI_GUEST_NIX_SANDBOX=1. It selects the shared
    // daemon whose nix.conf enforces the settings above for untrusted clients.
    if (sandboxed && dynamic_cast<nix::RemoteStore*>(&*store) &&
        !sandboxed_daemon_build_allowed(
            store->isTrustedClient() == nix::Trusted,
            nix::getEnv("TSUGUMI_GUEST_NIX_SANDBOX").value_or("")))
      throw std::runtime_error(
          "the Nix daemon cannot enforce sandbox settings for this client");
    auto results = store->buildPathsWithResults(
        {nix::DerivedPath::Built{.drvPath = nix::makeConstantStorePathRef(drv),
                                 .outputs = nix::OutputsSpec::All{}}});
    // The daemon's process for this connection is still there.
    stop_sampler();
    if (results.size() != 1)
      throw std::runtime_error("missing Nix build result");
    results.front().tryThrowBuildError();
    const auto status = results.front().tryGetSuccess()->status;
    write_build_log("", false, status == nix::BuildResult::Success::Built);
    return 0;
  } catch (const std::exception& error) {
    auto diagnostic = tsugumi::text::replace_invalid_utf8(
        nix::filterANSIEscapes(error.what(), true));
    nix::logger->log(nix::lvlError, diagnostic);
    // Keep the build diagnostic available even if the history log filled up.
    if (diagnostic.size() < kInvocationLogLimitBytes)
      nix::writeFull(STDERR_FILENO, diagnostic);
    return 1;
  }
}

namespace nix_eval {

// The Nix client sends these options with its own daemon connection. The
// evaluator and the other builds can keep using their own settings.
auto build_derivation(const NixCall& c, const std::string& drv,
                      bool sandboxed) -> bool {
  const auto executable = nix::getSelfExe();
  if (!executable)
    throw std::runtime_error("cannot locate the Nix build client");
  proc::Spec spec;
  spec.argv = {executable->string(), "--nix-build-client", drv,
               c.jobs ? std::to_string(*c.jobs) : "",
               c.cores ? std::to_string(*c.cores) : ""};
  if (sandboxed) spec.argv.emplace_back("--sandboxed");
  // Use the same store, Nix configuration and environment as the evaluator.
  for (const auto& [key, value] : nix::getEnv())
    spec.env.push_back(key + "=" + value);

  // Stop ends the client's process group.
  std::atomic<bool> stopped{false};
  std::stop_callback on_stop(c.cancel, [&] { stopped = true; });
  bool built = true;
  const auto result = proc::run(
      spec, &stopped, c.deadline,
      [&](proc::LineChunk chunk) {
        std::vector<std::string> output;
        for (const auto& frame : chunk.lines) {
          const auto* start = reinterpret_cast<const uint8_t*>(frame.data());
          flatbuffers::Verifier verifier(start, frame.size());
          if (!verifier.VerifySizePrefixedBuffer<E::BuildLog>(nullptr))
            throw std::runtime_error("invalid Nix build log frame");
          const auto* log =
              flatbuffers::GetSizePrefixedRoot<E::BuildLog>(start);
          if (log->truncated()) chunk.truncated = true;
          if (log->line()) output.push_back(log->line()->str());
          if (log->built()) built = *log->built();
          if (log->cpu_ms() && c.on_build_cpu) c.on_build_cpu(*log->cpu_ms());
        }
        if (c.log) c.log({output, chunk.truncated});
      },
      kInvocationLogLimitBytes + 64, std::chrono::seconds(1),
      proc::LogFraming::stdout_size_prefixed);
  if (result.cancelled) throw NixInterrupted(false, "Nix cancelled");
  if (result.timed_out)
    throw NixInterrupted(true, "Nix exceeded buildTimeoutSeconds");
  if (!proc::exited_ok(result.status))
    throw std::runtime_error(
        result.out.empty()
            ? "Nix build failed: " + proc::describe(result.status)
            : tsugumi::text::replace_invalid_utf8(result.out));
  return built;
}

auto runtime_closure(nix::Store& store, const nix::StorePath& out)
    -> std::vector<std::string> {
  nix::StorePathSet closure;
  store.computeFSClosure(out, closure);
  std::vector<std::string> paths;
  for (const auto& path : closure)
    paths.push_back(store.printStorePath(path));
  std::ranges::sort(paths);
  return paths;
}

auto realise_native(const NixCall& c, NixResult r) -> NixResult {
  auto store = nix::openStore();
  CallScope scope(c, dynamic_cast<nix::RemoteStore*>(&*store));
  const auto out = store->parseStorePath(r.derivation.output);
  // Held by this connection from here: a concurrent GC never removes it
  // between the check, the build and the permanent root. The core's
  // evaluation roots connection holds the derivation.
  store->addTempRoot(out);
  // The daemon connection is now established even if Stop raced its setup.
  nix::checkInterrupt();
  r.built = false;
  if (!store->isValidPath(out)) {
    if (c.on_phase) c.on_phase(true);
    nix::checkInterrupt();
    r.built = build_derivation(c, r.derivation.path);
  }
  nix::checkInterrupt();
  r.closure = runtime_closure(*store, out);
  if (!c.root_dir.empty()) {
    add_root(*store, r.derivation.output,
             c.root_dir / (c.root_prefix + std::string(out.to_string())));
  }
  std::ifstream f(r.derivation.output, std::ios::binary);
  std::stringstream ss;
  ss << f.rdbuf();
  r.plan_json = ss.str();
  return r;
}

}  // namespace nix_eval

}  // namespace tsugumi
