import Foundation
import Observation
import Testing

/// Each predicate read subscribes to its observable dependencies.
@MainActor func waitForModel(_ reason: String = "model transition",
                            timeout: Duration? = nil,
                            _ predicate: @escaping @MainActor () -> Bool) async throws {
  let updates = AsyncStream<Void>.makeStream(bufferingPolicy: .bufferingNewest(1))
  let watchdog = timeout.map { duration in
    Task {
      try await Task.sleep(for: duration)
      updates.continuation.finish()
    }
  }
  defer {
    watchdog?.cancel()
    updates.continuation.finish()
  }
  var iterator = updates.stream.makeAsyncIterator()
  while true {
    let ready = withObservationTracking { predicate() } onChange: { updates.continuation.yield() }
    if ready { return }
    if await iterator.next() == nil {
      Issue.record("Observation ended before \(reason)")
      throw CancellationError()
    }
  }
}
