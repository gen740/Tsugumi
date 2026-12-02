import Darwin
import Foundation
import ServiceManagement
import Testing
import TsugumiRPC
import TsugumiTestSupport
@testable import TsugumiAgentClient

/// The app's own hostd runs from its launch agent (HostAgent): which host has
/// one, how the app registers it, and how a client starts it.
@Suite struct HostAgentTests {
  final class Registration: HostAgentRegistration {
    var status: SMAppService.Status
    var afterRegister: SMAppService.Status
    var registered = 0, unregistered = 0
    init(_ status: SMAppService.Status, afterRegister: SMAppService.Status = .enabled) {
      self.status = status; self.afterRegister = afterRegister
    }
    func register() throws {
      registered += 1
      status = afterRegister
      if status != .enabled { throw POSIXError(.EPERM) }
    }
    func unregister() throws { unregistered += 1; status = .notRegistered }
  }

  let root: URL
  init() throws {
    root = URL(fileURLWithPath: ProcessInfo.processInfo.environment["TSUGUMI_SOCKET_DIR"] ?? "/private/tmp")
      .appendingPathComponent("agent-\(UUID().uuidString.prefix(8))")
    try FileManager.default.createDirectory(at: root, withIntermediateDirectories: true,
                                            attributes: [.posixPermissions: 0o700])
  }

  func app(channel: String, agent: String?) throws -> Bundle {
    let contents = root.appendingPathComponent("\(UUID().uuidString).app/Contents")
    try FileManager.default.createDirectory(at: contents, withIntermediateDirectories: true)
    var info: [String: Any] = ["CFBundleIdentifier": "app.tsugumi.test", "CFBundleDisplayName": "Tsugumi Test",
                               "CFBundlePackageType": "APPL", "TsugumiChannel": channel]
    if let agent { info["TsugumiHostAgent"] = agent }
    try PropertyListSerialization.data(fromPropertyList: info, format: .xml, options: 0)
      .write(to: contents.appendingPathComponent("Info.plist"))
    return try #require(Bundle(url: contents.deletingLastPathComponent()))
  }

  func agent(_ registration: Registration, kickstart: @escaping (String) throws -> Int32 = { _ in 0 }) -> HostAgent {
    HostAgent(label: "app.tsugumi.test.hostd", application: "Tsugumi Test", registration: registration, kickstart: kickstart)
  }

  @Test func onlyTheAppsOwnStateFolderHasTheAgent() throws {
    defer { try? FileManager.default.removeItem(at: root) }
    let home = root.appendingPathComponent("home")
    let dev = home.appendingPathComponent("Library/Application Support/Tsugumi-dev/host-core")
    let release = home.appendingPathComponent("Library/Application Support/Tsugumi/host-core")
    let devApp = try app(channel: "dev", agent: "app.tsugumi.test.hostd")
    #expect(HostAgent.of(bundle: devApp, state: dev, home: home)?.label == "app.tsugumi.test.hostd")
    #expect(HostAgent.of(bundle: devApp, state: dev, home: home)?.application == "Tsugumi Test")
    // Another channel's folder, or an isolated one (TSUGUMI_HOST_STATE,
    // TSUGUMI_SUPPORT_DIR): the client spawns that host itself.
    #expect(HostAgent.of(bundle: devApp, state: release, home: home) == nil)
    #expect(HostAgent.of(bundle: devApp, state: root.appendingPathComponent("isolated/host-core"), home: home) == nil)
    #expect(HostAgent.of(bundle: try app(channel: "release", agent: "x.hostd"), state: release, home: home) != nil)
    // A bundle without the agent (swift run, test runners).
    #expect(HostAgent.of(bundle: try app(channel: "dev", agent: nil), state: dev, home: home) == nil)
  }

  @Test func anEnabledAgentIsNotRegisteredAgain() throws {
    let registration = Registration(.enabled)
    try agent(registration).prepare()
    #expect(registration.registered == 0)
  }

  @Test func theAppRegistersItsAgent() throws {
    let registration = Registration(.notRegistered)
    try agent(registration).prepare()
    #expect(registration.registered == 1)
    #expect(registration.status == .enabled)
  }

  /// Turned off under Login Items: the person is told where to turn it on,
  /// and the app does not try to get around it.
  @Test func anAgentTurnedOffIsReportedWithWhereToAllowIt() throws {
    for registration in [Registration(.requiresApproval), Registration(.notRegistered, afterRegister: .requiresApproval)] {
      let agent = agent(registration)
      #expect(throws: CoreHostFailure.self) { try agent.prepare() }
      #expect(agent.requiresApproval)
      do { try agent.prepare() } catch let failure as CoreHostFailure {
        #expect(failure.description == agent.approvalNeeded.description)
        #expect(failure.description.contains("Tsugumi Test"))
      }
    }
    #expect(Registration(.requiresApproval).registered == 0)
  }

  /// SMAppService reports an agent never registered as notFound too.
  @Test func aNeverRegisteredAgentReportedNotFoundIsRegistered() throws {
    let registration = Registration(.notFound)
    try agent(registration).prepare()
    #expect(registration.registered == 1)
  }

  @Test func anAppWithoutTheAgentFileFails() {
    #expect(throws: CoreHostFailure.self) {
      try agent(Registration(.notFound, afterRegister: .notFound)).prepare()
    }
  }

  @Test func retryRestoresAnApprovedJobMissingFromLaunchd() throws {
    let registration = Registration(.enabled)
    var starts = 0
    let host = agent(registration) { _ in
      starts += 1
      if starts < 3 { throw HostAgent.MissingJob() }
      return 42
    }
    #expect(throws: HostAgent.MissingJob.self) { try host.start() }
    #expect(registration.unregistered == 0)
    #expect(try host.start(recoverMissingJob: true) == 42)
    #expect(registration.unregistered == 1 && registration.registered == 1)
  }

  @Test func retryRespectsLoginItemsApproval() {
    let registration = Registration(.requiresApproval)
    let host = agent(registration) { _ in throw HostAgent.MissingJob() }
    #expect(throws: CoreHostFailure.self) { try host.start(recoverMissingJob: true) }
    #expect(registration.unregistered == 0 && registration.registered == 0)
  }

  @Test func theUpdateUnregistersTheAgent() {
    let registration = Registration(.enabled)
    agent(registration).withdraw()
    #expect(registration.unregistered == 1)
  }

  /// launchd's process publishes host.ready like any host; the client waits
  /// for it while that process lives.
  @Test(.timeLimit(.minutes(1))) func aStartedAgentIsReachedThroughItsReadiness() async throws {
    defer { try? FileManager.default.removeItem(at: root) }
    let state = root.appendingPathComponent("host-core")
    try FileManager.default.createDirectory(at: state, withIntermediateDirectories: true)
    var host: FixtureHostLock?
    var kicks = 0
    let started = agent(Registration(.enabled)) { _ in
      kicks += 1
      let lock = try FixtureHostLock(state: state)
      try hostReadyBytes(pid: lock.pid, unixSocket: "/nowhere/agent.sock", hostSocket: "/nowhere/host.sock", userToken: "t")
        .write(to: state.appendingPathComponent("host.ready"))
      host = lock
      return lock.pid
    }
    let ready = try await CoreHostClient.startAgent(started, state: state)
    #expect(ready.pid == Int64(try #require(host).pid))
    #expect(kicks == 1)
    // A running host is used as it is.
    _ = try await CoreHostClient.startAgent(started, state: state)
    #expect(kicks == 1)
    host?.release()
  }

  /// A process that holds the folder without readiness, while no host starts
  /// or stops, is named; the agent is not started against it.
  @Test(.timeLimit(.minutes(1))) func aHolderWithoutReadinessIsNamed() async throws {
    defer { try? FileManager.default.removeItem(at: root) }
    let state = root.appendingPathComponent("host-core")
    try FileManager.default.createDirectory(at: state, withIntermediateDirectories: true)
    let holder = try FixtureHostLock(state: state)
    defer { holder.release() }
    var kicks = 0
    let blocked = agent(Registration(.enabled)) { _ in kicks += 1; return 0 }
    await #expect {
      _ = try await CoreHostClient.startAgent(blocked, state: state)
    } throws: { error in
      (error as? CoreHostFailure)?.code == .hostStateLocked && "\(error)".contains("fixture")
    }
    #expect(kicks == 0)
  }

  /// A process that ends without readiness (host.log says why) is started a
  /// few times, then the client gives up with where to look.
  @Test(.timeLimit(.minutes(1))) func anAgentThatNeverBecomesReadyFails() async throws {
    defer { try? FileManager.default.removeItem(at: root) }
    let state = root.appendingPathComponent("host-core")
    try FileManager.default.createDirectory(at: state, withIntermediateDirectories: true)
    var kicks = 0
    let failing = agent(Registration(.enabled)) { _ in
      kicks += 1
      let process = Process()
      process.executableURL = URL(fileURLWithPath: "/usr/bin/true")
      try process.run()
      process.waitUntilExit()
      return process.processIdentifier
    }
    await #expect {
      _ = try await CoreHostClient.startAgent(failing, state: state)
    } throws: { error in
      "\(error)".contains("host.log")
    }
    #expect(kicks == 3)
  }
}
