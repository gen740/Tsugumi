import Foundation
import Observation
import Testing
import TsugumiRPC
@testable import TsugumiApp
@testable import TsugumiAgentClient

@MainActor @Observable private final class HomeReplies {
  var pending: [String: CheckedContinuation<[String: Any], Error>] = [:]
  var calls: [String: Int] = [:]
  func request(_ method: String, _ fields: [String: Any]) async throws -> [String: Any] {
    calls[method, default: 0] += 1
    return try await withCheckedThrowingContinuation { pending[method] = $0 }
  }
  func answer(_ method: String, _ value: [String: Any]) throws {
    let reply = pending.removeValue(forKey: method)
    let continuation = try #require(reply, "No pending request for \(method)")
    continuation.resume(returning: value)
  }
}

@MainActor @Test func homeReadsRunConcurrentlyAndPublishRecentsBeforeCatalog() async throws {
  let replies = HomeReplies()
  let model = AppModel(refreshOnInit: false, requestHome: replies.request)
  #expect(!model.homeLoaded && !model.demosLoaded)
  let first = Task { await model.refreshHome() }
  for method in ["HostRecentListRequest", "HostDemoListRequest", "HostProjectDefaultsRequest"] {
    try await waitForModel(method, timeout: .seconds(5)) { replies.pending[method] != nil }
  }
  let answers = Task {
    let project = Tsugumi_Host_RecentProjectT()
    project.path = "/project"
    project.name = "Project"
    project.openedAt = 1_700_000_000_125
    try replies.answer("HostRecentListRequest", ["value": [project]])
    defer {
      // Release the other requests even if observing publication times out.
      do {
        try replies.answer("HostDemoListRequest", ["value": []])
        try replies.answer("HostProjectDefaultsRequest", ["agentExclude": ["private"]])
      } catch { Issue.record(error) }
    }
    try await waitForModel("recent projects", timeout: .seconds(5)) { model.homeLoaded }
    #expect(model.recents.first?.openedAt.timeIntervalSince1970 == 1_700_000_000.125)
    #expect(model.recents.first?.name == "Project" && !model.demosLoaded)
  }
  await model.refreshHome()
  try await answers.value
  await first.value
  #expect(model.demosLoaded && model.agentExcludeDefaults == ["private"])
  #expect(replies.calls.values.allSatisfy { $0 == 1 })
  #expect(!model.setupNeeded) // Unknown is never reported as missing.
}

@MainActor @Test func firstHomeJoinsEvenAnAlreadyCompletedInitialRead() async {
  var calls = 0
  let model = AppModel(requestHome: { method, _ in
    calls += 1
    return method == "HostProjectDefaultsRequest" ? ["agentExclude": ["private"]] : ["value": []]
  })
  await model.initialRefresh?.value
  await model.showHome()
  #expect(calls == 3)
  #expect(model.homeLoaded && model.demosLoaded && model.initialRefresh == nil)
}

@MainActor @Test func aFailedRecentListDoesNotPretendToBeEmptyOrBlockDemos() async {
  let model = AppModel(refreshOnInit: false, requestHome: { method, _ in
    if method == "HostRecentListRequest" { throw CocoaError(.fileReadNoPermission) }
    return method == "HostProjectDefaultsRequest" ? ["agentExclude": ["private"]] : ["value": []]
  })
  await model.refreshHome()
  #expect(!model.homeLoaded && model.recentsError != nil)
  #expect(model.demosLoaded && model.agentExcludeDefaults == ["private"])
  #expect(!model.setupNeeded)
}

@Test func conversationIdentityFailureExplainsHowToPreserveHistory() {
  #expect(!HostProjectError(code: "folder_not_empty").description.isEmpty)
  let failure = CoreHostFailure(code: "conversation_identity_mismatch", message: "internal diagnostic", requestID: nil)
  #expect(failure.description.contains(".tsugumi"))
  #expect(failure.description.contains("agent.sqlite"))
  #expect(failure.errorDescription == failure.description)
  #expect(!failure.description.contains("internal diagnostic"))
  let stale = CoreHostFailure(code: "stale_project", message: "internal diagnostic", requestID: nil)
  #expect(!stale.description.contains("internal diagnostic"))
}
