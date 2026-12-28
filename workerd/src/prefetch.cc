#include "tsugumi/workerd/prefetch.hh"

#include <fcntl.h>
#include <sys/file.h>

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <cstdlib>
#include <stdexcept>
#include <thread>
#include <utility>

#include "tsugumi/util/fd.hh"
#include "tsugumi/util/json_object.hh"
#include "tsugumi/util/process.hh"
#include "tsugumi/util/text.hh"

namespace tsugumi::workerd {
namespace D = Tsugumi::Data;
namespace {
auto store_name(const std::string& url) -> std::string {
  const auto authority_end = url.find_first_of("/?#", 8);
  if (!url.starts_with("https://") || url.size() > 4096 || url.size() == 8 ||
      authority_end == 8 || url.substr(8, authority_end - 8).contains('@') ||
      std::ranges::any_of(url, [](unsigned char c) {
        return c <= 32 || c == 127 || c == '\\';
      }))
    throw std::invalid_argument(
        "Expected a public HTTPS URL without credentials");
  const auto path = url.substr(0, url.find_first_of("?#"));
  auto name = path.substr(path.rfind('/') + 1);
  if (authority_end == std::string::npos || name.empty() ||
      name.starts_with('.'))
    return "source";
  name.resize(std::min<size_t>(name.size(), 180));
  for (auto& c : name)
    if (!std::string_view("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ"
                          "0123456789+-._?=")
             .contains(c))
      c = '_';
  return name;
}

auto command() -> proc::Spec {
  const auto* path = std::getenv("PATH");
  proc::Spec spec;
  spec.argv = {proc::executable("nix", path ? path : ""),
               "--extra-experimental-features",
               "nix-command",
               "--option",
               "netrc-file",
               "/dev/null",
               "--option",
               "access-tokens",
               ""};
  for (const auto* key :
       {"HOME", "PATH", "TMPDIR", "SSL_CERT_FILE", "NIX_SSL_CERT_FILE",
        "NIX_REMOTE", "NIX_CONF_DIR", "XDG_CACHE_HOME"})
    if (const auto* value = std::getenv(key))
      spec.env.push_back(std::string(key) + "=" + value);
  return spec;
}

auto execute(const proc::Spec& spec, const std::atomic<bool>& stop)
    -> std::string {
  std::string diagnostic;
  const auto result = proc::run(
      spec, &stop, std::chrono::steady_clock::now() + std::chrono::hours(2),
      [&](proc::LineChunk chunk) {
        for (const auto& line : chunk.lines) {
          diagnostic += line;
          if (diagnostic.size() > 512)
            diagnostic.erase(0, diagnostic.size() - 512);
        }
      },
      4096);
  if (!proc::exited_ok(result.status) || result.cancelled || result.timed_out)
    throw std::runtime_error(result.timed_out ? "Nix prefetch timed out"
                             : diagnostic.empty()
                                 ? "Nix prefetch failed"
                                 : text::replace_invalid_utf8(diagnostic));
  return result.out;
}

auto download(proc::Spec spec, const std::string& url, const std::string& name,
              const std::atomic<bool>& stop) -> std::string {
  spec.argv.insert(spec.argv.end(),
                   {"store", "prefetch-file", "--json", "--hash-type", "sha256",
                    "--name", name, url});
  auto hash = json::Text(json::Object(execute(spec, stop)), "hash");
  if (!hash.starts_with("sha256-") || hash.size() != 51)
    throw std::runtime_error("Nix returned no SHA-256 SRI hash");
  return hash;
}

auto lock_store(const std::filesystem::path& path, int mode,
                const std::atomic<bool>& stop) -> Fd {
  Fd fd(::open(path.c_str(), O_RDWR | O_CREAT | O_CLOEXEC | O_NOFOLLOW, 0600));
  while (fd.value >= 0 && !stop) {
    if (::flock(fd.value, mode | LOCK_NB) == 0) return fd;
    if (errno != EWOULDBLOCK && errno != EINTR) break;
    std::this_thread::sleep_for(std::chrono::milliseconds(50));
  }
  throw std::runtime_error("Cannot lock the worker's Nix store");
}
}  // namespace

auto PrefetchQueue::private_store(std::filesystem::path root) -> Fetch {
  return [root = std::move(root), ready = std::make_shared<std::once_flag>()](
             const std::string& url, const std::string& name,
             const std::atomic<bool>& stop) {
    // Match OpenWorkerStore: exclude collection while downloading and
    // serialize database creation with the first supervisor opening it.
    const auto collection = lock_store(root / "collect.lock", LOCK_SH, stop);
    auto spec = command();
    spec.argv.insert(spec.argv.end(),
                     {"--store", root.string(), "--option", "build-users-group",
                      "", "--option", "min-free", "0"});
    std::call_once(*ready, [&] {
      const auto open = lock_store(root / "realise.lock", LOCK_EX, stop);
      auto init = spec;
      init.argv.insert(init.argv.end(), {"store", "info", "--json"});
      execute(init, stop);
    });
    return download(std::move(spec), url, name, stop);
  };
}

struct PrefetchQueue::Job {
  std::string scope, id;
  std::mutex mutex;
  std::vector<D::PrefetchEntryT> entries;
  uint32_t completed = 0, failed = 0;
  size_t next = 0;
  std::atomic<bool> stop{false};
  std::vector<std::jthread> workers;

  ~Job() { stop = true; }

  auto process(const Fetch& fetch) -> void {
    while (!stop) {
      size_t index;
      {
        std::lock_guard lock(mutex);
        while (next < entries.size() && !entries[next].hash.empty()) ++next;
        if (next == entries.size()) return;
        index = next++;
      }
      auto& entry = entries[index];
      std::string error, hash;
      try {
        hash = fetch(entry.url, entry.name, stop);
      } catch (const std::exception& e) {
        error = e.what();
      }
      std::lock_guard lock(mutex);
      entry.hash = std::move(hash);
      entry.error = std::move(error);
      ++completed;
      if (entry.hash.empty()) ++failed;
    }
  }
};

PrefetchQueue::PrefetchQueue(Fetch fetch) : fetch_(std::move(fetch)) {
  if (!fetch_)
    fetch_ = [](const auto& url, const auto& name, const auto& stop) {
      return download(command(), url, name, stop);
    };
}
PrefetchQueue::~PrefetchQueue() = default;

auto PrefetchQueue::request(const std::string& scope,
                            const D::PrefetchBatchT& batch)
    -> D::PrefetchPageT {
  if (batch.job_id.empty() || batch.job_id.size() > 128 || !batch.concurrency ||
      batch.concurrency > 16 || !batch.limit || batch.limit > 512 ||
      batch.urls.size() > 50000 || (batch.retry_failed && !batch.urls.empty()))
    throw std::invalid_argument(
        "Invalid prefetch batch, concurrency or page size");
  std::lock_guard guard(mutex_);
  auto it = std::ranges::find_if(jobs_, [&](const auto& job) {
    return job->scope == scope && job->id == batch.job_id;
  });
  if (!batch.urls.empty()) {
    if (it != jobs_.end())
      throw std::invalid_argument("Prefetch job already exists");
    auto job = std::make_unique<Job>();
    job->id = batch.job_id;
    job->scope = scope;
    for (const auto& url : batch.urls) {
      auto& entry = job->entries.emplace_back();
      entry.name = store_name(url);
      entry.url = url;
    }
    // Bound retained manifests and evict only completed jobs.
    if (jobs_.size() >= 8) {
      const auto finished = std::ranges::find_if(jobs_, [](const auto& prior) {
        std::lock_guard lock(prior->mutex);
        return prior->completed == prior->entries.size();
      });
      if (finished == jobs_.end())
        throw std::runtime_error("Prefetch queue is busy");
      jobs_.erase(finished);
    }
    jobs_.push_back(std::move(job));
    it = std::prev(jobs_.end());
  }
  if (it == jobs_.end())
    throw std::invalid_argument("Unknown prefetch job on this worker");
  auto& job = **it;
  if (batch.retry_failed) {
    {
      std::lock_guard lock(job.mutex);
      if (job.completed != job.entries.size())
        throw std::invalid_argument(
            "Wait until the batch finishes before retrying");
    }
    job.workers.clear();
    job.completed -= job.failed;
    job.failed = 0;
    job.next = 0;
    for (auto& entry : job.entries) entry.error.clear();
  }
  std::lock_guard lock(job.mutex);
  if (batch.retry_failed || !batch.urls.empty()) {
    const auto count =
        std::min<size_t>(batch.concurrency, job.entries.size() - job.completed);
    for (size_t i = 0; i < count; ++i)
      job.workers.emplace_back([this, &job] { job.process(fetch_); });
  }
  D::PrefetchPageT page;
  page.job_id = job.id;
  page.completed = job.completed;
  page.total = static_cast<uint32_t>(job.entries.size());
  page.failed = job.failed;
  page.offset = batch.offset;
  for (size_t i = batch.offset;
       i < job.entries.size() && page.entries.size() < batch.limit; ++i)
    page.entries.push_back(std::make_unique<D::PrefetchEntryT>(job.entries[i]));
  return page;
}
}  // namespace tsugumi::workerd
