import Darwin
import Foundation
import Testing
@testable import TsugumiAgentClient
import TsugumiRPC
import TsugumiTestSupport
@testable import TsugumiApp
@testable import TsugumiLauncher

/// Project and MCP adapters using an isolated host service.
@MainActor
@Suite(.serialized, .hostService) struct ProjectHostTests {
  @MainActor final class Fixture {
    let directory = URL(fileURLWithPath: ProcessInfo.processInfo.environment["TSUGUMI_SOCKET_DIR"] ?? "/tmp").appendingPathComponent("ui-\(UUID().uuidString.prefix(8))")
    var core = Process()
    private let environment = HostServiceEnvironment()
    private var project: URL?
    private var daemon: SyncTests.Daemon?
    private var sessions: [ProjectSession] = []
    private var servicePID: Int32?

    var session: ProjectSession { sessions[0] }

    func start() async throws {
      try FileManager.default.createDirectory(at: directory, withIntermediateDirectories: true)
      let state = directory.appendingPathComponent("state")
      await environment.install(state: state, support: directory.appendingPathComponent("support"))
      let build = ProcessInfo.processInfo.environment["TSUGUMI_BUILD_DIR"].map { URL(fileURLWithPath: $0) }
        ?? SyncTests.root.appendingPathComponent("build")
      core.executableURL = ProcessInfo.processInfo.environment["TSUGUMI_HOSTD"].map { URL(fileURLWithPath: $0) }
        ?? build.appendingPathComponent("hostd/tsugumi-hostd")
      core.arguments = ["--state-dir", state.path,
                        "--socket-dir", directory.appendingPathComponent("b").path,
                        "--run-scratch-root", canonicalDirectory(directory).appendingPathComponent("scratch").path,
                        "--unix", directory.appendingPathComponent("agent.sock").path,
                        "--listen", "127.0.0.1:0"]
      core.standardOutput = FileHandle.nullDevice
      core.standardError = FileHandle.nullDevice
      try core.run()
      try await waitForHost()
      let project = try SyncTests.project()
      self.project = project
      let daemon = try SyncTests.Daemon(project: project)
      self.daemon = daemon
      _ = try makeSession()
      let endpoint = daemon.endpoint
      // Match the host folder registered by EnvironmentManager's Ready state.
      _ = try await CoreHostClient.shared.call("RegisterProjectRequest", ["project_id": endpoint.projectId,
        "endpoint": endpoint.url.absoluteString, "token": endpoint.token, "title": "Project fixture",
        "path": project.standardizedFileURL.path])
    }

    private func waitForHost() async throws {
      let readyFile = directory.appendingPathComponent("state/host.ready")
      // An observing client can win the startup lock. Status 4 means wait for
      // that service, not that the replacement service failed to start.
      let replacement = core
      func read() -> Tsugumi_Host_HostReadyT? {
        guard let bytes = try? Data(contentsOf: readyFile),
              let value = CoreHostClient.hostReady(bytes), value.pid > 1,
              kill(Int32(value.pid), 0) == 0,
              value.unixSocket != nil, value.hostSocket != nil,
              value.userToken != nil else { return nil }
        return value
      }
      var ready = try fixtureReadiness(readyFile, pid: replacement.processIdentifier, read: read)
      if ready == nil {
        replacement.waitUntilExit()
        if replacement.terminationStatus == 4 {
          ready = try fixtureReadiness(readyFile, pid: nil, read: read)
        }
      }
      let value = try #require(ready, "The host service did not become ready")
      servicePID = Int32(truncatingIfNeeded: value.pid)
    }

    func makeSession() throws -> ProjectSession {
      let project = try #require(project)
      let daemon = try #require(daemon)
      let session = ProjectSession(identity: try ProjectIdentity(url: project),
        environments: EnvironmentManager(support: directory.appendingPathComponent("support"), image: nil))
      session.endpointOverride = daemon.endpoint
      sessions.append(session)
      return session
    }

    func stop() async {
      for session in sessions { await session.close() }
      if let pid = servicePID, pid != core.processIdentifier {
        // The lock winner belongs to this fixture even when the client launched it.
        try? finishFixtureProcess(pid, signal: SIGTERM)
      }
      if core.isRunning {
        try? finishFixtureProcess(core.processIdentifier, signal: SIGTERM)
        core.waitUntilExit()
      }
      daemon?.stop()
      await environment.restore()
      if let project { try? FileManager.default.removeItem(at: project) }
      try? FileManager.default.removeItem(at: directory)
    }
  }

  func withFixture(_ body: (Fixture) async throws -> Void) async throws {
    let fixture = Fixture()
    do {
      try await fixture.start()
      try await body(fixture)
      await fixture.stop()
    } catch {
      await fixture.stop()
      throw error
    }
  }

  func until(_ what: String, _ ok: @escaping @MainActor () -> Bool) async throws {
    try await waitForModel(what, timeout: .seconds(10), ok)
  }

  @Test func aScriptedTourOffersRunInItsOwnProjectWithoutStartingIt() async throws {
    try await withFixture { fixture in
      let s = fixture.session
      s.start()
      try await SyncTests.connected(s)
      let guide = GuideController()
      guide.startTour(DemoEntry(id: "report", title: "Data to report", description: ""), copy: s.identity.url)
      try await until("the host remembers the selected demo") { guide.touring(s) }
      let tab = WorkflowTab(scope: [])
      guide.observe(s, tab: tab)
      try await until("the first step is ready") { guide.bubble != nil }
      #expect(guide.points(at: "run"))
      #expect(guide.bubble?.actions.first?.kind == .run)
      #expect(guide.speaks(in: s.identity.url.path) && !guide.speaks(in: nil))
      #expect(!s.runActive && s.currentRunId == nil)
      guide.endTour()
      try await until("the host ends the tour") { guide.tour == nil }
      #expect(guide.bubble == nil)
    }
  }

  @Test func aDraftRequestNotifiesTheHostWithoutRunningAToolOrChangingTheProject() async throws {
    try await withFixture { fixture in
      let session = fixture.session
      session.start()
      try await SyncTests.connected(session)
      let card = try await session.addCard(template: .draft, in: [], at: .zero)
      await session.save()
      let tab = WorkflowTab(scope: [], selection: [card])
      let request = try #require(McpHandoff(.draft, session: session, tab: tab))
      let revision = session.rev
      try await request.register()
      let log: Tsugumi_Agent_EventsPageT = try await CoreHostClient.shared.agentCall(
        "EventsRequest", ["conversation_id": "external-" + request.projectId])
      #expect(!log.busy && log.events.isEmpty)
      #expect(session.rev == revision && session.kind(card) == .draft)
    }
  }

  @Test func hostPreferencesReloadAfterReconnectIncludingAFreshStore() async throws {
    let shared = CoreHostClient.shared
    let preferences = CorePreferences.shared
    func readRevision(_ client: CoreHostClient) async throws -> String {
      let before = try await client.call("SettingsGetRequest", ["profile": "desktop"])
      return try #require(before["revision"] as? String)
    }
    func setAnimation(_ enabled: Bool, on client: CoreHostClient, expected: String? = nil) async throws {
      let revision: String
      if let expected { revision = expected } else { revision = try await readRevision(client) }
      _ = try await client.call("SettingsUpdateRequest", [
        "profile": "desktop", "revision": revision,
        "changes": [["key": "agent.animateWork", "value": enabled]],
      ])
    }
    try await withFixture { _ in
      // Animation is on by default, so each edit turns it off first.
      try await setAnimation(false, on: shared)
      try await until("preferences display the edited setting") { !preferences.bool(forKey: "agent.animateWork") }
      await shared.disconnect()
      let editor = CoreHostClient()
      try await setAnimation(true, on: editor)
      await editor.disconnect()
      _ = try await shared.call("SettingsGetRequest", ["profile": "desktop"])
      try await until("preferences display the edit made while disconnected") { preferences.bool(forKey: "agent.animateWork") }
      try await setAnimation(false, on: shared)
      try await until("preferences display the previous host's final revision") { !preferences.bool(forKey: "agent.animateWork") }
      let stale = try await readRevision(shared)
      try await withFixture { _ in
        try await until("preferences display the fresh host's lower revision") { preferences.bool(forKey: "agent.animateWork") }
        for enabled in [true, false, true] { try await setAnimation(enabled, on: shared) }
        do {
          try await setAnimation(false, on: shared, expected: stale)
          Issue.record("Accepted an edit from the previous store")
        } catch let failure as CoreHostFailure {
          #expect(failure.code == .conflict)
        }
        let current = try await shared.call("SettingsGetRequest", ["profile": "desktop"])
        let values = try #require(current["values"] as? [[String: Any]])
        #expect(values.first { $0["key"] as? String == "agent.animateWork" }?["value"] as? Bool == true)
      }
    }
  }
}
