#pragma once

#include <cstddef>
#include <optional>
#include <span>

namespace tsugumi {
struct WorkerCandidate {
  bool free;
  bool supported;
  std::optional<double> score;
};
struct WorkerSelection {
  bool matches = false;
  std::optional<size_t> index;
};

// A measured Card waits for the highest-ranked worker, including ties resolved
// in registration order. Without a probe, take the first free match.
inline auto select_worker(std::span<const WorkerCandidate> workers,
                          bool measured) -> WorkerSelection {
  WorkerSelection result;
  std::optional<size_t> best;
  for (size_t i = 0; i < workers.size(); ++i) {
    const auto& worker = workers[i];
    if (!worker.supported ||
        (measured && (!worker.score || *worker.score <= 0)))
      continue;
    result.matches = true;
    if (!measured && !worker.free) continue;
    if (!best || (measured && *worker.score > *workers[*best].score)) best = i;
  }
  if (best && workers[*best].free) result.index = best;
  return result;
}
}  // namespace tsugumi
