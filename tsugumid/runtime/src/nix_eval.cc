// The core's side of the Nix evaluator: it starts the evaluator process
// (nix_evaluator_process.cc), queues callers on its one connection, and holds
// the store paths of the results. The Nix headers are confined to the
// Nix-linked targets; the rest of the core never includes a Nix header.
#include "nix_eval.hh"

#include <signal.h>
#include <sys/socket.h>
#include <unistd.h>
#ifdef __APPLE__
#include <mach-o/dyld.h>
#endif

#include <algorithm>
#include <condition_variable>
#include <filesystem>
#include <list>
#include <mutex>
#include <nix/expr/eval-gc.hh>
#include <nix/store/remote-store.hh>
#include <nix/store/store-api.hh>
#include <nix/store/store-open.hh>
#include <nix/util/file-descriptor.hh>
#include <nix/util/finally.hh>
#include <nix/util/logging.hh>
#include <nix/util/serialise.hh>
#include <nix/util/signals.hh>
#include <optional>
#include <span>
#include <stdexcept>
#include <thread>

#include "nix_build.hh"
#include "nix_call_scope.hh"
#include "nix_evaluator_wire.hh"
#include "tsugumi/util/fs.hh"
#include "tsugumi/util/process.hh"
#include "tsugumi/workerd/nix_log.hh"
#include "tsugumi/workerd/store.hh"

extern char** environ;

namespace tsugumi {

namespace {

namespace E = Tsugumi::NixEvaluator;

using nix_eval::build_derivation;
using nix_eval::CallScope;
using nix_eval::g_logger;
using nix_eval::interrupted;
using nix_eval::interruption;
using nix_eval::kBuildLogTail;
using nix_eval::kCoreLifetime;
using nix_eval::kEvaluatorSocket;
using nix_eval::kExpressionBytes;
using nix_eval::pack_scope;
using nix_eval::pack_source;
using nix_eval::receive;
using nix_eval::runtime_closure;
using nix_eval::send;
using nix_eval::translated;
using nix_eval::WakeOnStop;

constexpr size_t kExpressionEntries = 2000;

void on_usr1(int) {}  // interrupts a blocking read of the daemon connection

}  // namespace

auto NixEvaluator::init_process() -> void {
  static bool done = false;
  if (done) return;
  done = true;
  NixStore::init_process();  // nix.conf: substituters, the daemon socket, ...
  nix::initGC();
  ::signal(SIGPIPE, SIG_IGN);
  auto logger = std::make_unique<NixLogSink>();
  g_logger = logger.get();
  nix::logger = std::move(logger);
  struct sigaction sa{};
  sa.sa_handler = on_usr1;  // no SA_RESTART: the read returns EINTR and Nix
                            // checks for interrupts
  sigemptyset(&sa.sa_mask);
  ::sigaction(SIGUSR1, &sa, nullptr);
}

namespace {

auto executable_path() -> std::filesystem::path {
#ifdef __APPLE__
  uint32_t size = 0;
  _NSGetExecutablePath(nullptr, &size);
  std::string path(size, '\0');
  _NSGetExecutablePath(path.data(), &size);
  return std::filesystem::canonical(path.c_str());
#else
  return std::filesystem::read_symlink("/proc/self/exe");
#endif
}

}  // namespace

// Nix's initGC expands the Boehm heap at start to a quarter of physical
// memory, up to 384 MiB, so that small evaluations never collect. The
// evaluator then fills that heap instead of collecting, and a project's
// evaluator stayed around 505 MiB RSS after a few runs. With a 64 MiB start
// it held 287 MiB after the same four runs, in the same run time (19-20 s);
// the heap still grows when an evaluation needs more. An explicit
// GC_INITIAL_HEAP_SIZE in the core's environment is kept.
auto nix_evaluator_environment(char** env) -> std::vector<std::string> {
  constexpr std::string_view heap = "GC_INITIAL_HEAP_SIZE=";
  std::vector<std::string> out;
  bool heap_set = false;
  for (auto e = env; *e; ++e) {
    const std::string_view entry(*e);
    if (entry.starts_with("NIX_PATH=")) continue;
    heap_set = heap_set || entry.starts_with(heap);
    out.emplace_back(entry);
  }
  if (!heap_set) out.push_back(std::string(heap) + std::to_string(64u << 20));
  return out;
}

// One process keeps the evaluator and its cache warm. The front waiter owns
// the connection. Cancelling a queued caller removes only that waiter.
// After idle_stop without waiters or holds, the idle thread stops the process
// under the same lock, so a request either finds it running or starts it.
struct NixEvaluator::Impl {
  std::string entry;
  NixEvaluatorOptions options;
  std::mutex mu;
  std::condition_variable_any changed;
  std::list<int> waiters;
  size_t holds = 0;
  std::chrono::steady_clock::time_point last_used =
      std::chrono::steady_clock::now();
  nix::AutoCloseFD socket, lifetime;
  pid_t pid = -1;
  uint64_t last_epoch = 0;
  // Evaluated derivations can still be in use when a later evaluation is
  // stopped. The core holds their roots across evaluator process lifetimes.
  std::shared_ptr<nix::Store> roots;
  std::jthread idle;

  ~Impl() {
    idle.request_stop();
    if (idle.joinable()) idle.join();
    close();
  }

  // Waiters own the process without the lock, so this thread reads `pid`
  // only while the queue is empty. A stopped process leaves nothing behind
  // that a request needs: results are rooted by the core (`roots` and the
  // project's build roots), and the next process starts with a later epoch,
  // so an earlier result is evaluated again instead of reused.
  auto stop_when_idle(std::stop_token stop) -> void {
    std::unique_lock lock(mu);
    const auto idle_running = [&] {
      return waiters.empty() && holds == 0 && pid >= 0;
    };
    while (!stop.stop_requested()) {
      if (!idle_running()) {
        changed.wait(lock, stop, idle_running);
        continue;
      }
      const auto due = last_used + options.idle_stop;
      if (std::chrono::steady_clock::now() < due) {
        // A request or hold meanwhile only moves `due` later; recheck then.
        changed.wait_until(lock, stop, due, [] { return false; });
        continue;
      }
      if (options.stopping) options.stopping();
      close();
    }
  }

  auto release() -> void {
    std::lock_guard lock(mu);
    --holds;
    last_used = std::chrono::steady_clock::now();
    changed.notify_all();
  }

  auto close() -> void {
    if (pid < 0) return;
    proc::kill_group(pid, SIGKILL);
    proc::wait(pid);
    pid = -1;
    socket = nix::AutoCloseFD{};
    lifetime = nix::AutoCloseFD{};
  }

  auto open() -> void {
    int pair[2];
    if (::socketpair(AF_UNIX, SOCK_STREAM, 0, pair) != 0)
      throw std::runtime_error("cannot open Nix evaluator socket");
    nix::AutoCloseFD parent(pair[0]), child(pair[1]);
    nix::unix::closeOnExec(parent.get());
    nix::unix::closeOnExec(child.get());
    int pipe[2];
    if (::pipe(pipe) != 0)
      throw std::runtime_error("cannot watch the core's lifetime");
    nix::AutoCloseFD reader(pipe[0]), writer(pipe[1]);
    nix::unix::closeOnExec(reader.get());
    nix::unix::closeOnExec(writer.get());

    proc::Spec spec;
    spec.argv = {executable_path(), "--nix-evaluator"};
    spec.env = nix_evaluator_environment(environ);
    spec.stderr_fd = STDERR_FILENO;
    spec.fds.emplace_back(kEvaluatorSocket, child.get());
    spec.fds.emplace_back(kCoreLifetime, reader.get());
    pid = proc::spawn(spec);
    lifetime = std::move(writer);
    socket = std::move(parent);
  }

  auto hold(std::string_view path) -> void {
    if (!roots) roots = nix::openStore().get_ptr();
    roots->addTempRoot(roots->parseStorePath(path));
  }

  template <class Request, class Result>
  auto exchange(const NixCall& call, Request request, Result result)
      -> decltype(result(std::declval<E::ReplyBodyUnion&>())) {
    std::unique_lock lock(mu);
    const auto waiter = waiters.emplace(waiters.end());
    Finally dequeue([&] {
      if (!lock.owns_lock()) lock.lock();
      waiters.erase(waiter);
      last_used = std::chrono::steady_clock::now();
      changed.notify_all();
    });
    lock.unlock();
    if (call.on_phase) call.on_phase(false);
    lock.lock();
    auto ready = [&] { return waiter == waiters.begin(); };
    if (call.deadline)
      changed.wait_until(lock, call.cancel, *call.deadline, ready);
    else
      changed.wait(lock, call.cancel, ready);
    if (interrupted(call, nullptr)) throw interruption(call);
    lock.unlock();

    E::ReplyT reply;
    try {
      const bool start = pid < 0;
      if (start) open();
      WakeOnStop wake(call, [pid = pid] { proc::kill_group(pid, SIGKILL); });
      if (interrupted(call, nullptr)) throw interruption(call);
      nix::FdSink sink(socket.get());
      nix::FdSource source(socket.get());
      if (start) {
        E::InitializeT settings;
        settings.entry = entry;
        settings.epoch = last_epoch + 1;
        send<E::Request>(sink, std::move(settings));
      }
      send<E::Request>(sink, std::move(request), call.system);
      for (;;) {
        reply = receive<E::Reply>(source);
        if (const auto* build = reply.body.AsBuild()) {
          if (call.on_build) call.on_build(build->drv, build->active);
          continue;
        }
        if (reply.body.AsProbeDeclared()) {
          if (call.on_probe_declared) call.on_probe_declared();
          continue;
        }
        const auto* log = reply.body.AsLog();
        if (!log) break;
        if (call.log) call.log({std::span(&log->line, 1)});
      }
    } catch (const std::exception& e) {
      close();
      if (interrupted(call, nullptr)) throw interruption(call);
      throw std::runtime_error("Nix evaluator connection failed: " +
                               std::string(e.what()));
    }
    if (interrupted(call, nullptr)) {
      close();
      throw interruption(call);
    }
    if (const auto* error = reply.body.AsError()) {
      if (error->limit) throw NixImplementationLimit(error->message);
      throw std::runtime_error(error->message);
    }
    CallScope scope(call);
    return translated(call, [&] { return result(reply.body); });
  }
};

NixEvaluator::NixEvaluator(std::string entry, NixEvaluatorOptions options)
    : impl_(std::make_shared<Impl>()) {
  impl_->entry = std::move(entry);
  impl_->options = std::move(options);
  impl_->idle = std::jthread([impl = impl_.get()](std::stop_token stop) {
    impl->stop_when_idle(stop);
  });
}

NixEvaluator::~NixEvaluator() = default;

auto NixEvaluator::busy() -> std::shared_ptr<void> {
  {
    std::lock_guard lock(impl_->mu);
    ++impl_->holds;
  }
  return {nullptr, [impl = impl_](void*) { impl->release(); }};
}

auto NixEvaluator::process_id() -> pid_t {
  std::unique_lock lock(impl_->mu);
  // A waiter owns `pid`; read it once none does.
  impl_->changed.wait(lock, [&] { return impl_->waiters.empty(); });
  return impl_->pid;
}

auto NixEvaluator::evaluate(const NixCall& call) -> NixResult {
  if (call.system.empty())
    throw std::runtime_error("execution target system is unknown");
  E::EvaluateT request;
  request.scope = pack_scope(call);
  request.core_nixpkgs = std::make_unique<Tsugumi::Document::LockEntryT>(
      pack_source("nixpkgs", call.core_nixpkgs));
  request.nix_dir = call.nix_dir.string();
  request.needs_worker = call.needs_worker;
  request.probe_only = call.probe_only;
  request.args = call.args;
  request.max_implementations = call.max_implementations;
  return impl_->exchange(call, std::move(request), [&](auto& reply) {
    const auto* data = reply.AsEvaluation();
    if (!data) throw std::runtime_error("missing Nix evaluation reply");
    NixResult result;
    result.derivation = {data->drv, data->out, call.system};
    result.execution_list = data->execution_list;
    result.implementation_count = data->implementation_count;
    result.implementation_labels = data->implementation_labels;
    result.evaluation_epoch = data->epoch;
    result.used_definitions = data->used_definitions;
    impl_->last_epoch = std::max(impl_->last_epoch, result.evaluation_epoch);
    if (!result.derivation.path.empty()) impl_->hold(result.derivation.path);
    return result;
  });
}

auto NixEvaluator::reuse(const NixCall& call, const NixResult& result,
                         bool allow_unbuilt) -> bool {
  E::ReuseT request;
  request.scope = pack_scope(call);
  request.epoch = result.evaluation_epoch;
  request.drv = result.derivation.path;
  request.out = result.derivation.output;
  request.allow_unbuilt = allow_unbuilt;
  return impl_->exchange(call, std::move(request), [&](auto& reply) {
    const auto* data = reply.AsReusable();
    if (!data) throw std::runtime_error("missing Nix reuse reply");
    if (data->value) {
      if (!result.derivation.path.empty()) impl_->hold(result.derivation.path);
      if (!result.derivation.output.empty())
        impl_->hold(result.derivation.output);
    }
    return data->value;
  });
}

auto NixEvaluator::lock_source(const std::string& url) -> NixSource {
  E::LockSourceT request;
  request.url = url;
  return impl_->exchange(NixCall{}, std::move(request), [&](auto& reply) {
    const auto* source = reply.AsResolvedSource();
    if (!source) throw std::runtime_error("missing nixPath lock reply");
    return NixSource{url, source->rev, source->narHash,
                     source->immutableUrl};
  });
}

auto NixEvaluator::expression(const NixCall& call,
                              const std::string& expression, bool build)
    -> ExpressionResult {
  E::ExpressionT request;
  request.scope = pack_scope(call);
  request.args = call.args;
  request.card = call.card;
  request.definition_dir = call.definition_dir.string();
  request.text = expression;
  request.build = build;
  const auto value =
      impl_->exchange(call, std::move(request), [&](auto& reply) {
        auto* data = reply.AsExpressionValue();
        if (!data) throw std::runtime_error("missing Nix expression reply");
        if (build && !data->drv.empty()) impl_->hold(data->drv);
        return std::move(*data);
      });
  ExpressionResult result;
  if (!build || value.drv.empty()) {
    result.json = value.json;
    return result;
  }

  auto building = call;
  auto tail = [&](std::string_view text) {
    text = text.substr(text.size() > kBuildLogTail ? text.size() - kBuildLogTail
                                                   : 0);
    if (text.size() + result.log_tail.size() > kBuildLogTail)
      result.log_tail.erase(
          0, text.size() + result.log_tail.size() - kBuildLogTail);
    result.log_tail.append(text);
  };
  building.log = [&](proc::LineChunk chunk) {
    for (const auto& line : chunk.lines) {
      tail(line);
      tail("\n");
    }
    if (call.log) call.log(chunk);
  };
  namespace fsys = std::filesystem;
  auto store = nix::openStore();
  translated(building, [&] {
    CallScope scope(building, dynamic_cast<nix::RemoteStore*>(&*store));
    const auto drv = store->parseStorePath(value.drv);
    const auto output = [&]() -> std::optional<nix::StorePath> {
      const auto outputs = store->queryPartialDerivationOutputMap(drv);
      const auto found = outputs.find(value.output_name);
      if (found == outputs.end() || !found->second) return std::nullopt;
      store->addTempRoot(*found->second);
      if (!store->isValidPath(*found->second)) return std::nullopt;
      return found->second;
    };
    auto out = output();
    try {
      if (!out) {
        build_derivation(building, value.drv, true);
        out = output();
      }
      if (!out)
        throw std::runtime_error(
            "Nix build did not realize the requested output");
    } catch (const NixInterrupted&) {
      throw;
    } catch (const std::exception& error) {
      result.build_error = error.what();
      if (!result.log_tail.ends_with(error.what())) tail(error.what());
      return;
    }
    result.log_tail.clear();
    const fsys::path path(store->printStorePath(*out));
    size_t bytes = 0;
    auto add = [&](const fsys::path& root, const fsys::path& relative,
                   const std::string& name) {
      const auto size = fsys::file_size(root / relative);
      if (name.size() > kExpressionBytes - bytes ||
          size > kExpressionBytes - bytes - name.size()) {
        result.truncated = true;
        return false;
      }
      ExpressionFile file{name, {}};
      file.bytes.reserve(size);
      bytes += name.size() + fs::stream_beneath(root, relative, size,
                                                [&](std::string_view chunk) {
                                                  nix::checkInterrupt();
                                                  file.bytes += chunk;
                                                });
      result.files.push_back(std::move(file));
      return true;
    };
    const auto status = fsys::symlink_status(path);
    if (fsys::is_regular_file(status)) {
      add(path.parent_path(), path.filename(), path.filename().string());
    } else if (fsys::is_directory(status)) {
      size_t entries = 0;
      for (const auto& item : fsys::recursive_directory_iterator(path)) {
        nix::checkInterrupt();
        if (++entries > kExpressionEntries) {
          result.truncated = true;
          break;
        }
        if (!fsys::is_regular_file(item.symlink_status())) continue;
        const auto relative = item.path().lexically_relative(path);
        if (!add(path, relative, relative.string())) break;
      }
      std::ranges::sort(result.files, {}, &ExpressionFile::path);
    }
  });
  return result;
}

auto NixEvaluator::make_available(const NixCall& call,
                                  const DerivationClosureTransport& transport,
                                  const WorkerDerivation& derivation) -> void {
  CallScope scope(call);
  translated(call, [&] { transport.send(derivation); });
}

auto NixEvaluator::realised_closure(const NixCall& call,
                                    const NixResult& result)
    -> std::optional<std::vector<std::string>> {
  return translated(call, [&]() -> std::optional<std::vector<std::string>> {
    auto store = nix::openStore();
    CallScope scope(call, dynamic_cast<nix::RemoteStore*>(&*store));
    const auto out = store->parseStorePath(result.derivation.output);
    store->addTempRoot(out);
    if (!store->isValidPath(out)) return std::nullopt;
    return runtime_closure(*store, out);
  });
}

auto NixEvaluator::realise_native(const NixCall& call, NixResult result)
    -> NixResult {
  return translated(
      call, [&] { return nix_eval::realise_native(call, std::move(result)); });
}

}  // namespace tsugumi
