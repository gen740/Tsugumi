import Darwin
import Foundation
@_exported import TsugumiVMTypes
@_exported import TsugumiAgentClient
import TsugumiRPC

/// Presentation and file-descriptor adapter for hostd's environment service.
public actor EnvironmentManager {
  public nonisolated let support: URL
  public nonisolated let vm: HostRuntimeSnapshot
  private let client: CoreHostClient
  private let runtimeArguments: [String]
  private var subscription: Task<UUID, Never>?
  private var states: [String: EnvironmentState] = [:]
  private var observers: [String: [UUID: @Sendable (EnvironmentState) -> Void]] = [:]
  private var pipes: [UInt64: TerminalPipe] = [:]
  private var pendingOutput: [UInt64: [String: Any]] = [:]
  private var openingTerminals = 0

  public init(support: URL? = nil, image: VMImage? = VMImage.find(),
              client: CoreHostClient? = nil) {
    let support = support ?? AppChannel.current.supportDirectory
    self.support = support
    self.client = client ?? CoreHostClient(support: support)
    runtimeArguments = HostRuntimeConfiguration.arguments(support: support, image: image)
    vm = HostRuntimeSnapshot(directory: support.appendingPathComponent("vm"))
  }
  public nonisolated func controlDir(_ project: ProjectIdentity) -> URL {
    support.appendingPathComponent("environments/\(project.id)/control")
  }
  deinit {
    if let subscription {
      Task { [client] in await client.removeHostObserver(subscription.value) }
    }
  }
  private func prepare() async {
    // Concurrent project opens share one subscription, including during setup.
    if subscription == nil {
      subscription = Task { [weak self, client, runtimeArguments] in
        await client.configureRuntime(runtimeArguments)
        return await client.observeHost { [weak self] event in Task { await self?.event(event) } }
      }
    }
    _ = await subscription?.value
  }
  private func set(_ key: String, _ state: EnvironmentState) {
    guard let listeners = observers[key] else { return }
    states[key] = state
    for handler in listeners.values { handler(state) }
  }
  public func observe(_ project: ProjectIdentity, _ handler: @escaping @Sendable (EnvironmentState) -> Void) async -> UUID {
    await prepare()
    let id = UUID(); observers[project.id, default: [:]][id] = handler
    handler(states[project.id] ?? .stopped)
    Task { _ = try? await environment(project, .state) }
    return id
  }
  public func stopObserving(_ project: ProjectIdentity, _ token: UUID) {
    observers[project.id]?[token] = nil
    if observers[project.id]?.isEmpty == true {
      observers[project.id] = nil
      states[project.id] = nil
    }
  }
  private func adopt(_ value: [String: Any]) -> EnvironmentState {
    let state: EnvironmentState
    switch value["phase"] as? Tsugumi_Host_EnvironmentPhase ?? .stopped {
    case .ready:
      if let url = (value["endpoint"] as? String).flatMap(URL.init(string:)), let token = value["token"] as? String,
         let id = value["project_id"] as? String {
        state = .ready(Endpoint(url: url, token: token, projectId: id))
      } else { state = .failed(message: "Invalid environment endpoint", log: "") }
    // hostd reports a starting environment once it starts the daemon.
    case .starting: state = .starting(.startingDaemon)
    case .failed:
      let diagnostic = value["startup_error"] as? [String: Any] ?? [:]
      let log = value["log"] as? String ?? ""
      if diagnostic["kind"] as? Tsugumi_State_StartupErrorKind == .staleProjectState {
        state = .staleProjectState(log: log)
      } else if diagnostic["kind"] as? Tsugumi_State_StartupErrorKind == .missingRunSettings {
        state = .missingRunSettings(path: diagnostic["path"] as? String ?? "",
                                    settings: diagnostic["missing_run_settings"] as? [String] ?? [],
                                    message: diagnostic["message"] as? String ?? "", log: log)
      } else if diagnostic["kind"] as? Tsugumi_State_StartupErrorKind == .invalidDocument {
        state = .invalidDocument(path: diagnostic["path"] as? String ?? "", message: diagnostic["message"] as? String ?? "", log: log)
      } else if let holders = value["slot_holders"] as? [[String: Any]] {
        state = .failed(message: Self.noProjectSlot(holders), log: log)
      } else { state = .failed(message: value["message"] as? String ?? "", log: log) }
    case .stopped: state = .stopped
    }
    if let key = value["key"] as? String { set(key, state) }
    return state
  }
  /// hostd's English no_project_slot failure, in the app's words.
  static func noProjectSlot(_ holders: [[String: Any]]) -> String {
    let list = holders.map { holder -> String in
      let name = holder["name"] as? String ?? ""
      switch holder["reason"] as? Tsugumi_Service_Holder {
      case .page: return String(localized: "\(name)（ウィンドウで表示中）", bundle: .main)
      case .session: return String(localized: "\(name)（MCP またはコマンドのセッションが開いています）", bundle: .main)
      default: return String(localized: "\(name)（実行中）", bundle: .main)
      }
    }.joined(separator: String(localized: "、", bundle: .main))
    return String(localized: "共有 VM のプロジェクト枠がすべて使われています: \(list)。そのどれかのウィンドウを閉じるか、開いたセッションで閉じる（tsugumi_close）かセッションを終えるか、実行が終わるのを待ってください。", bundle: .main)
  }
  private func event(_ event: [String: Any]) {
    switch event["type"] as? String {
    case "EnvironmentState": if let value = event["value"] as? [String: Any] { _ = adopt(value) }
    case "EnvironmentProgress":
      if let key = event["key"] as? String {
        let stage = event["stage"] as? Tsugumi_Host_EnvironmentStage ?? .unspecified
        set(key, event["preparing"] as? Bool == true ? .preparing(stage) : .starting(stage))
      }
    case "HostRuntime": if let value = event["value"] as? Tsugumi_Host_HostRuntimeT { vm.adopt(value) }
    case "HostTerminalData":
      if let value = event["value"] as? [String: Any], let session = value["session"] as? UInt64 {
        if let pipe = pipes[session] { pipe.receive(value) }
        else if openingTerminals > 0 {
          let previous = pendingOutput[session] ?? [:]
          let bytes = (previous["data"] as? [UInt8] ?? []) + (value["data"] as? [UInt8] ?? [])
          pendingOutput[session] = ["data": bytes, "closed": (previous["closed"] as? Bool ?? false) || (value["closed"] as? Bool ?? false)]
        }
      }
    case "Disconnected":
      for (key, state) in states { if case .ready = state { set(key, .reconnecting) } }
      for pipe in pipes.values { pipe.stop() }; pipes.removeAll()
      pendingOutput.removeAll()
    default: break
    }
  }
  private func environment(_ project: ProjectIdentity, _ action: Tsugumi_Host_EnvironmentAction) async throws -> EnvironmentState {
    await prepare()
    let reply = try await client.call("EnvironmentRequest", ["project": project.url.path, "action": action])
    return adopt(reply)
  }
  /// `action` is Start, MoveAsideAndOpen or AddRunSettingsAndOpen.
  @discardableResult public func start(_ project: ProjectIdentity, action: Tsugumi_Host_EnvironmentAction = .start) async throws -> Endpoint {
    switch try await environment(project, action) {
    case .ready(let endpoint): return endpoint
    case .failed(let message, let log, _), .invalidDocument(_, let message, let log), .missingRunSettings(_, _, let message, let log):
      throw LauncherError.startFailed(reason: message, log: log)
    default: throw LauncherError.notReady("the environment is not ready")
    }
  }
  public func stop(_ project: ProjectIdentity) async throws { _ = try await environment(project, .stop) }
  public func attachFolders(_ project: ProjectIdentity, _ paths: [String]) async throws -> (Endpoint, [(folder: String, resource: String)]) {
    await prepare()
    let request = Tsugumi_Host_AttachFoldersRequestT()
    request.project = project.url.path
    request.folders = paths.map(Optional.some)
    let reply: Tsugumi_Host_AttachedFoldersT = try await client.hostCall(.attachfoldersrequest, request)
    let state = reply.state
    guard let url = state.endpoint.flatMap(URL.init(string:)) else {
      throw LauncherError.notReady("Invalid environment endpoint")
    }
    let endpoint = Endpoint(url: url, token: state.token ?? "", projectId: state.projectId ?? "")
    set(state.key, .ready(endpoint))
    let folders = reply.folders.compactMap { $0.map { (folder: $0.folder, resource: $0.resource) } }
    return (endpoint, folders)
  }
  public func removeFolders(_ project: ProjectIdentity, _ paths: [String]) async throws {
    await prepare()
    _ = try await client.call("EnvironmentRequest", ["project": project.url.path, "action": Tsugumi_Host_EnvironmentAction.removefolders, "folders": paths])
  }
  private func runtime(_ action: Tsugumi_Host_RuntimeAction = .state, project: String? = nil, command: Tsugumi_Host_RuntimeCommand = .unspecified) async throws -> Tsugumi_Host_HostRuntimeT {
    await prepare()
    let request = Tsugumi_Host_HostRuntimeRequestT()
    request.action = action
    request.project = project
    request.command = command
    let reply: Tsugumi_Host_HostRuntimeT = try await client.hostCall(.hostruntimerequest, request)
    vm.adopt(reply)
    return reply
  }
  public func verifyStore() async throws -> String {
    try await runtime(.verifystore).message ?? ""
  }
  public func cleanupStore() async throws {
    _ = try await runtime(.cleanupstore)
  }
  public func deleteData(_ project: ProjectIdentity) async throws {
    _ = try await runtime(.deleteenvironment, project: project.url.path)
  }
  public func runtimeCommand(_ command: Tsugumi_Host_RuntimeCommand) async throws -> String {
    try await runtime(.command, command: command).message ?? ""
  }
  public func activityBeforeQuit() async throws -> Bool { try await client.activityBeforeQuit() }
  public func releaseForQuit() async { await client.releaseForQuit() }
  public func shutdownForUpdate() async { await client.stopResident() }
  /// The app's launch agent that runs hostd (nil for an isolated host).
  public nonisolated var hostAgent: HostAgent? { client.hostAgent }
  /// The shared VM's size: the defaults and limits of this Mac (hostd's), and
  /// the store disk file now (GiB).
  public struct VMSize: Sendable, Equatable {
    public var defaults: VMResources, limits: VMResources
    public var storeDiskGiB: Int
  }
  public func vmSize() async throws -> VMSize {
    let reply = try await runtime()
    func size(_ value: Tsugumi_Host_VMResourcesT?) -> VMResources {
      VMResources(cpus: Int(value?.cpus ?? 0), memoryGiB: Int(value?.memoryGib ?? 0), storeGiB: Int(value?.storeGib ?? 0))
    }
    return VMSize(defaults: size(reply.vmDefaultResources),
                  limits: size(reply.vmLimits), storeDiskGiB: Int(reply.storeDiskGib))
  }
  /// The reset policy hostd sends to the VM helper: whether a reset also
  /// deletes the other files of the VM folder.
  public func resetDeletesVMFolder() async throws -> Bool {
    try await runtime().resetDeletesVmFolder
  }
  public struct ResetReport: Sendable { public var environments = 0; public var vmRemoved = false; public init() {} }
  public func resetAll() async throws -> ResetReport {
    let reply = try await runtime(.reset)
    var report = ResetReport(); report.environments = Int(reply.environments); report.vmRemoved = reply.vmRemoved; return report
  }
  public enum SetupStatus: Sendable, Equatable {
    case checked(virtualizationSupported: Bool, imageAvailable: Bool, imageVersion: String?)
    case failed(String)
    case hostApprovalRequired(String)
    case hostServiceStopped(HostAgent.StartFailure)

    public var canRestartHost: Bool {
      switch self {
      case .hostServiceStopped, .hostApprovalRequired: true
      case .checked, .failed: false
      }
    }

    public var ready: Bool {
      switch self {
      case .checked(let supported, let image, _): return supported && image
      case .failed, .hostServiceStopped, .hostApprovalRequired: return false
      }
    }

    static func query(_ runtime: () async throws -> Tsugumi_Host_HostRuntimeT) async -> SetupStatus {
      do {
        let reply = try await runtime()
        return .checked(virtualizationSupported: reply.virtualizationSupported, imageAvailable: reply.imageAvailable, imageVersion: reply.imageVersion)
      } catch let failure as HostAgent.StartFailure {
        return .hostServiceStopped(failure)
      } catch {
        return .failed(String(describing: error))
      }
    }
  }
  public func setupStatus(recoverHost: Bool = false) async -> SetupStatus {
    let status = await SetupStatus.query {
      if recoverHost { try await self.client.recoverHostAgent() }
      return try await self.runtime()
    }
    if case .failed = status, let agent = hostAgent, agent.requiresApproval {
      return .hostApprovalRequired(agent.approvalNeeded.description)
    }
    return status
  }
  public func openTerminal(_ project: ProjectIdentity, rows: Int, cols: Int) async throws -> (fd: Int32, session: UInt64) {
    return try await openTerminal(id: project.url.path, rows: rows, cols: cols)
  }
  public func openTerminal(id: String, rows: Int, cols: Int) async throws -> (fd: Int32, session: UInt64) {
    await prepare()
    let request = Tsugumi_Host_HostTerminalRequestT()
    request.action = .open_
    request.project = id
    request.rows = UInt32(truncatingIfNeeded: rows)
    request.cols = UInt32(truncatingIfNeeded: cols)
    openingTerminals += 1
    defer { openingTerminals -= 1 }
    let reply: Tsugumi_Host_HostTerminalT = try await client.hostCall(.hostterminalrequest, request)
    let session = reply.session
    let pipe = try TerminalPipe(client: client, session: session) { [weak self] in Task { await self?.removeTerminal(session) } }
    pipes[session] = pipe
    if let value = pendingOutput.removeValue(forKey: session) { pipe.receive(value) }
    return (pipe.local, session)
  }
  private func removeTerminal(_ session: UInt64) { pipes[session] = nil }
  public func resizeTerminal(session: UInt64, rows: Int, cols: Int) async throws {
    _ = try await client.call("HostTerminalRequest", ["action": Tsugumi_Host_TerminalAction.resize, "session": session, "rows": rows, "cols": cols])
  }
}

/// Runtime state and console presentation; it has no VM control methods.
public final class HostRuntimeSnapshot: @unchecked Sendable {
  public let directory: URL
  public let console = ConsoleLog()
  private let lock = NSLock()
  private var current: VMState = .stopped
  private var observers: [UUID: @Sendable (VMState) -> Void] = [:]
  public init(directory: URL) { self.directory = directory }
  public var state: VMState { lock.withLock { current } }
  public func observe(_ handler: @escaping @Sendable (VMState) -> Void) -> UUID {
    let token = UUID(); let state = lock.withLock { observers[token] = handler; return current }; handler(state); return token
  }
  public func stopObserving(_ token: UUID) { lock.withLock { observers[token] = nil } }
  func adopt(_ value: Tsugumi_Host_HostRuntimeT) {
    let state: VMState
    switch value.vmState {
    case .running: state = .running
    case .starting: state = .starting(VMStage(value.stage) ?? .boot)
    case .failed: state = .failed(value.message ?? "")
    case .stopped, .unavailable, .unspecified: state = .stopped
    }
    let handlers = lock.withLock { current = state; return Array(observers.values) }
    for handler in handlers { handler(state) }
    for line in value.console.compactMap({ $0 }) { _ = console.feed(Data((line + "\n").utf8)) }
  }
}
