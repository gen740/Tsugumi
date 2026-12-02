import FlatBuffers
import Darwin
import Foundation
import TsugumiRPC

public struct AgentProject: Sendable {
  public let id: String
  public init(id: String) { self.id = id }
}

/// Why a Host or Agent call failed (Service.FailureCode); the client's own
/// connection failures use disconnected, protocol_error and host_state_locked.
public typealias FailureCode = Tsugumi_Service_FailureCode

public struct CoreHostFailure: LocalizedError, CustomStringConvertible, Sendable {
  public let code: FailureCode
  public let message: String
  /// The model provider's own code when code is provider_error.
  public var providerCode: String? = nil
  public init(code: FailureCode, message: String, providerCode: String? = nil) {
    self.code = code; self.message = message; self.providerCode = providerCode
  }
  public var description: String {
    switch code {
    case .staleState: return String(localized: "ホストの保存データが古い形式です。設定を開いて対象を確認してください。")
    case .internalError where message == "The service could not complete the request":
      return String(localized: "サービスが要求を処理できませんでした。")
    case .conversationIdentityMismatch: return String(localized: "このプロジェクトの会話記録は別のプロジェクト ID に属しています。バックアップから対応する .tsugumi フォルダを復元してください。新しい会話を始める場合は、プロジェクトを閉じ、sessions フォルダを .tsugumi の外に移動して保管してから開き直してください。会話の記録は削除していません。")
    default: return ChatGPTError.localizedMessage(message, code: code)
    }
  }
  public var errorDescription: String? { description }

  static func conversationLock(application: String?, pid: UInt32) -> Self {
    let message: String
    if let application, !application.isEmpty, pid > 1 {
      message = String(format: String(localized: "%@（PID %@）がこのプロジェクトの会話を開いています。そのプロセスを終了してから再読込してください。"), application, String(pid))
    } else {
      message = String(localized: "別の Tsugumi のホストサービスがこのプロジェクトの会話を開いています。そのホストサービスを終了してから再読込してください。")
    }
    return Self(code: .busy, message: message)
  }

  static func hostStateLocked(_ locked: Tsugumi_Host_HostStateLockedT) -> Self {
    let message: String
    if let application = locked.holder?.application, !application.isEmpty,
       let pid = locked.holder?.pid, pid > 1 {
      message = String(format: String(localized: "%@（PID %@）がホストの状態フォルダを使用しています。そのプロセスを終了してから再試行してください。"), application, String(pid))
    } else {
      message = String(localized: "別の Tsugumi のホストサービスが状態フォルダを使用しています。そのホストサービスを終了してから再試行してください。")
    }
    return Self(code: .hostStateLocked, message: message)
  }
}

/// A presentation snapshot of hostd's catalogs. Persistence and refresh policy
/// belong to hostd; this lets an open native menu draw without an actor hop.
public final class ModelCatalogSnapshot: @unchecked Sendable {
  public static let shared = ModelCatalogSnapshot()
  private let lock = NSLock()
  private var availability: [String: Bool] = [:]
  public func usable(_ id: String) -> Bool {
    lock.lock(); defer { lock.unlock() }
    return availability[id] ?? false
  }
  fileprivate func showAvailability(_ id: String, _ usable: Bool) {
    lock.lock(); defer { lock.unlock() }; availability[id] = usable
  }
  private var catalogs: [String: [(id: String, name: String)]] = [:]
  public func models(_ id: String) -> [(id: String, name: String)] {
    lock.lock(); defer { lock.unlock() }
    return catalogs[id] ?? []
  }
  fileprivate func show(_ id: String, _ models: [(id: String, name: String)]) {
    lock.lock(); defer { lock.unlock() }
    catalogs[id] = models
  }
}

// Read observers normally reconnect across host restarts. Once this process
// starts an update/exit, none of its client actors may spawn the old host again.
private final class HostProcessLifetime: @unchecked Sendable {
  static let shared = HostProcessLifetime()
  private let lock = NSLock()
  private var ending = false
  private var starting: Set<Int32> = []
  private var signalled: Set<Int32> = []
  var isEnding: Bool { lock.withLock { ending } }
  func launched(_ pid: Int32) {
    let stopping = lock.withLock { starting.insert(pid); return ending }
    if stopping { requestStop(pid) }
  }
  func becameReady(_ pid: Int32) { _ = lock.withLock { starting.remove(pid) } }
  func end() {
    let pending = lock.withLock { ending = true; return starting }
    for pid in pending { requestStop(pid) }
  }
  func requestStop(_ pid: Int32) {
    // A launch completing during Quit shares the stopResident signal.
    if lock.withLock({ signalled.insert(pid).inserted }) { _ = kill(pid, SIGTERM) }
  }
}

/// Binary Agent and Host connections share the project's C ABI byte transport.
/// Framing, verification, deadlines and pending requests belong to client/.
public actor CoreHostClient {
  public static let shared = CoreHostClient()
  private let supportOverride: URL?

  public init(support: URL? = nil) { supportOverride = support }
  private var transports: [Bool: NativeByteTransport] = [:]
  private var connectionID = UUID()
  private var hostConnected = false
  private var opening: Task<Void, Error>?
  private var nextID: UInt64 = 0
  private var runtimeArguments: [String]?
  private var hostObservers: [UUID: @Sendable ([String: Any]) -> Void] = [:]
  public func configureRuntime(_ arguments: [String]) { runtimeArguments = arguments }
  public func observeHost(_ handler: @escaping @Sendable ([String: Any]) -> Void) -> UUID {
    let token = UUID(); hostObservers[token] = handler; return token
  }
  func signInChanges(profile: String) async -> AsyncStream<Void> {
    let (events, continuation) = AsyncStream<Void>.makeStream(bufferingPolicy: .bufferingNewest(1))
    let token = observeHost { event in
      switch event["type"] as? String {
      case "SignInChanged" where event["profile"] as? String == profile, "Disconnected":
        continuation.yield(())
      default: break
      }
    }
    continuation.onTermination = { [weak self] _ in
      Task { await self?.removeHostObserver(token) }
    }
    return events
  }

  /// A new identity restarts a panel even if SwiftUI coalesces a disconnect
  /// and a reconnect into one update.
  public func hostConnectionChanges() -> AsyncStream<UUID?> {
    let (stream, continuation) = AsyncStream<UUID?>.makeStream()
    continuation.yield(hostConnected ? connectionID : nil)
    let observer = observeHost { event in
      switch event["type"] as? String {
      case "Connected": continuation.yield(UUID())
      case "Disconnected": continuation.yield(nil)
      default: break
      }
    }
    continuation.onTermination = { [weak self] _ in
      Task { await self?.removeHostObserver(observer) }
    }
    return stream
  }

  public func removeHostObserver(_ observer: UUID) {
    hostObservers.removeValue(forKey: observer)
  }

  private func hostEvent(_ data: Data, identity: UUID) {
    guard connectionID == identity, let event = try? ServiceWire.decodeEvent(data) else { return }
    for handler in hostObservers.values { handler(event) }
  }

  private nonisolated var stateDirectory: URL {
    if let path = ProcessInfo.processInfo.environment["TSUGUMI_HOST_STATE"] { return URL(fileURLWithPath: path) }
    if let supportOverride { return supportOverride.appendingPathComponent("host-core") }
    let folder = Bundle.main.object(forInfoDictionaryKey: "TsugumiChannel") as? String == "release" ? "Tsugumi" : "Tsugumi-dev"
    let support = ProcessInfo.processInfo.environment["TSUGUMI_SUPPORT_DIR"].map { URL(fileURLWithPath: $0) }
      ?? FileManager.default.homeDirectoryForCurrentUser.appendingPathComponent("Library/Application Support/" + folder)
    return support.appendingPathComponent("host-core")
  }

  private static var repository: URL {
    #if DEBUG
    return URL(fileURLWithPath: #filePath).deletingLastPathComponent().appendingPathComponent("../../../..", isDirectory: true).standardizedFileURL
    #else
    return Bundle.main.bundleURL
    #endif
  }

  private func executable(_ name: String, environment: String, component: String) throws -> URL {
    if let p = ProcessInfo.processInfo.environment[environment] { return URL(fileURLWithPath: p) }
    if let bundled = Bundle.main.url(forAuxiliaryExecutable: name) { return bundled }
    let build = ProcessInfo.processInfo.environment["TSUGUMI_BUILD_DIR"].map { URL(fileURLWithPath: $0) }
      ?? Self.repository.appendingPathComponent("build")
    let built = build.appendingPathComponent(component).appendingPathComponent(name)
    guard FileManager.default.isExecutableFile(atPath: built.path) else {
      throw CoreHostFailure(code: .unavailable, message: "The host service executable is missing: \(name)")
    }
    return built
  }

  /// Observe the resident service without starting one just to quit it.
  public func activityBeforeQuit() async throws -> Bool {
    guard Self.liveHost(stateDirectory) != nil else { return false }
    let activity: Tsugumi_Host_HostActivityT = try await hostCall(
      .hostactivityrequest, Tsugumi_Host_HostActivityRequestT(), existingOnly: true)
    return activity.busy
  }

  /// Quit: this app no longer uses the host, and hostd decides whether it
  /// ends. Another client's held project, page or work in flight (an
  /// external Agent's run) keeps the host, its project daemons and the VM;
  /// hostd ends once nobody uses it. A host that is still starting is stopped.
  public func releaseForQuit() async {
    if Self.liveHost(stateDirectory) != nil {
      let _: Tsugumi_Service_AcknowledgementT? = try? await hostCall(
        .hostreleaserequest, Tsugumi_Host_HostReleaseRequestT(), timeout: .seconds(2), existingOnly: true)
    }
    HostProcessLifetime.shared.end()
  }

  /// The app's launch agent that runs this client's host, or nil for a host
  /// of another state folder, which this client spawns itself (HostAgent).
  public nonisolated var hostAgent: HostAgent? { HostAgent.of(bundle: .main, state: stateDirectory) }

  /// An update: the host ends under every client before the app is replaced,
  /// and the app's launch agent is unregistered; the new app registers its own.
  public func stopResident() async {
    HostProcessLifetime.shared.end()
    let state = stateDirectory
    if let value = Self.liveHost(state) {
      let pid = Int32(value.pid)
      await withCheckedContinuation { continuation in
        let exit = DispatchSource.makeProcessSource(identifier: pid, eventMask: .exit, queue: .global())
        exit.setEventHandler { exit.cancel() }
        exit.setCancelHandler { continuation.resume() }
        exit.activate()
        if kill(pid, 0) == 0 { HostProcessLifetime.shared.requestStop(pid) }
        else { exit.cancel() }
      }
    }
    hostAgent?.withdraw()
  }

  /// host.ready in the state folder, only while the process that wrote it
  /// still holds host.lock. A file left by a crash, a power loss or an unclean
  /// shutdown names a PID that is gone or, after a reboot, belongs to another
  /// process; the socket paths in it lead nowhere.
  ///
  /// hostd keeps an OS record lock on host.lock-owner for as long as it holds
  /// host.lock (ProcessLock), and the kernel drops it when the process ends.
  /// F_GETLK only asks who holds it, so this never competes with a starting
  /// hostd. When it answers no, `--ensure` decides: it takes over a free lock
  /// and removes the stale files, or prints the live host's publication.
  static func liveHost(_ state: URL) -> Tsugumi_Host_HostReadyT? {
    guard let bytes = try? Data(contentsOf: state.appendingPathComponent("host.ready")),
          let value = hostReady(bytes), value.pid > 1, value.pid <= Int64(Int32.max) else { return nil }
    let pid = Int32(value.pid)
    let fd = open(state.appendingPathComponent("host.lock-owner").path, O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK)
    guard fd >= 0 else { return nil }
    defer { Darwin.close(fd) }
    var writer = flock()
    writer.l_type = Int16(F_WRLCK)
    writer.l_whence = Int16(SEEK_SET)
    guard fcntl(fd, F_GETLK, &writer) == 0, writer.l_type == Int16(F_WRLCK), writer.l_pid == pid else { return nil }
    return value
  }

  /// The readiness a host publishes, or nil when the bytes are not one.
  public static func hostReady(_ bytes: Data) -> Tsugumi_Host_HostReadyT? {
    var buffer = ByteBuffer(data: bytes)
    guard let ready: Tsugumi_Host_HostReady = try? getCheckedRoot(byteBuffer: &buffer) else { return nil }
    return ready.unpack()
  }

  /// The size-prefixed EnsureReply that `tsugumi-hostd --ensure` prints, or nil
  /// when the process ended before it answered.
  static func ensureReply(_ output: FileHandle) async throws -> Tsugumi_Host_EnsureReplyT? {
    // The prefix stays in front of the buffer: its tables are aligned
    // counting the 4 bytes of the size.
    var bytes = Data()
    var size: Int?
    for try await byte in output.bytes {
      bytes.append(byte)
      if size == nil, bytes.count == 4 {
        let length = bytes.withUnsafeBytes { Int(UInt32(littleEndian: $0.loadUnaligned(as: UInt32.self))) }
        guard length > 0, length <= 1 << 20 else { return nil }
        size = 4 + length
      }
      if let size, bytes.count == size { break }
    }
    guard let size, bytes.count == size else { return nil }
    var buffer = ByteBuffer(data: bytes)
    guard let reply: Tsugumi_Host_EnsureReply = try? getPrefixedSizeCheckedRoot(byteBuffer: &buffer) else { return nil }
    return reply.unpack()
  }

  /// The host service was not reached. Callers that wait for a restart treat
  /// the code like a closed connection.
  static var hostUnreachable: CoreHostFailure {
    CoreHostFailure(code: .disconnected, message: String(localized: "ホストサービスに接続できませんでした"))
  }

  private func ready(existingOnly: Bool = false) async throws -> Tsugumi_Host_HostReadyT {
    let state = stateDirectory
    if let existing = Self.liveHost(state) { return existing }
    if existingOnly { throw Self.hostUnreachable }
    if let agent = hostAgent { return try await Self.startAgent(agent, state: state) }
    return try await spawn(state)
  }

  /// Recover a stopped launch agent from Setup without closing the app.
  public func recoverHostAgent() async throws {
    if let opening { _ = try? await opening.value }
    guard let agent = hostAgent, Self.liveHost(stateDirectory) == nil else { return }
    _ = try await Self.startAgent(agent, state: stateDirectory, recoverRegistration: true)
  }

  /// The app's own host: launchd runs it from the app's launch agent. A host
  /// that starts or stops (any client's) holds host.starting; once it is free,
  /// the folder has a ready host, a holder without readiness, or nobody, and
  /// only then is the agent started. Its process either publishes host.ready
  /// or ends before readiness, possibly before hostd itself could run.
  static func startAgent(_ agent: HostAgent, state: URL, recoverRegistration: Bool = false) async throws -> Tsugumi_Host_HostReadyT {
    try agent.prepare()
    var attempts = 0
    var mayRenew = recoverRegistration
    var failure: HostAgent.StartFailure?
    while true {
      guard !HostProcessLifetime.shared.isEnding else { throw CancellationError() }
      switch HostStartingLock.quiet(state) {
      case nil:
        try await Task.sleep(for: .milliseconds(100))
        continue
      case .ready(let ready)?: return ready
      case .locked(let locked)?: throw CoreHostFailure.hostStateLocked(locked)
      case .empty?: break
      }
      if let failure {
        if mayRenew {
          // The previous job is absent or has exited and no host owns the folder.
          try agent.renewRegistration()
          mayRenew = false
        } else if failure == .missingJob || attempts >= 3 {
          throw failure
        }
      }
      attempts += 1
      let pid: Int32
      do { pid = try agent.kickstart(agent.label) }
      catch HostAgent.StartFailure.missingJob { failure = .missingJob; continue }
      HostProcessLifetime.shared.launched(pid)
      defer { HostProcessLifetime.shared.becameReady(pid) }
      while kill(pid, 0) == 0 || errno == EPERM {
        if let ready = liveHost(state) { return ready }
        guard !HostProcessLifetime.shared.isEnding else { throw CancellationError() }
        try await Task.sleep(for: .milliseconds(100))
      }
      failure = .exitedBeforeReady
    }
  }

  /// A host of another state folder (TSUGUMI_HOST_STATE, TSUGUMI_SUPPORT_DIR,
  /// `swift run`, tests): this client starts it with `--ensure`.
  private func spawn(_ state: URL) async throws -> Tsugumi_Host_HostReadyT {
    let socketRoot = ProcessInfo.processInfo.environment["TSUGUMI_SOCKET_DIR"] ?? "/private/tmp"
    let directory = URL(fileURLWithPath: socketRoot, isDirectory: true).appendingPathComponent("tsugumi-host-\(UUID().uuidString.prefix(8))")
    try FileManager.default.createDirectory(at: directory, withIntermediateDirectories: true, attributes: [.posixPermissions: 0o700])
    let daemon = Process()
    daemon.executableURL = try executable("tsugumi-hostd", environment: "TSUGUMI_HOSTD", component: "hostd")
    let bundledDemos = Bundle.main.url(forResource: "demos", withExtension: nil)
    let demos = bundledDemos?.path ?? ProcessInfo.processInfo.environment["TSUGUMI_DEMOS_DIR"]
    let root = bundledDemos?.deletingLastPathComponent() ?? Self.repository
    let application = Bundle.main.object(forInfoDictionaryKey: "CFBundleDisplayName") as? String
      ?? Bundle.main.object(forInfoDictionaryKey: "CFBundleName") as? String ?? "Tsugumi"
    daemon.arguments = ["--ensure", "--state-dir", state.path, "--application-name", application,
                        "--unix", directory.appendingPathComponent("agent.sock").path,
                        "--listen", "127.0.0.1:0", "--repo-root", root.path]
    if let demos, !demos.isEmpty { daemon.arguments! += ["--demos-dir", demos] }
    daemon.arguments! += runtimeArguments ?? HostRuntimeConfiguration.arguments(support: state.deletingLastPathComponent())
    // The built Web UI the app carries: the host serves it whichever client started it.
    let web = ProcessInfo.processInfo.environment["TSUGUMI_WEB_ROOT"].map { URL(fileURLWithPath: $0) }
      ?? Bundle.main.url(forResource: "web", withExtension: nil) ?? Self.repository.appendingPathComponent("ui/web/dist/public")
    if FileManager.default.fileExists(atPath: web.appendingPathComponent("index.html").path) {
      daemon.arguments! += ["--web-root", web.path]
    }
    // The service creates and numbers its state folder. Until then, its usual
    // stderr log lives beside state (on the same filesystem) until startup succeeds.
    let stateLog = state.appendingPathComponent("host.log")
    let parent = state.deletingLastPathComponent()
    try FileManager.default.createDirectory(at: parent, withIntermediateDirectories: true, attributes: [.posixPermissions: 0o700])
    let log = FileManager.default.fileExists(atPath: state.path) ? stateLog : parent.appendingPathComponent(".host-startup-\(UUID().uuidString).log")
    if !FileManager.default.fileExists(atPath: log.path) { FileManager.default.createFile(atPath: log.path, contents: nil, attributes: [.posixPermissions: 0o600]) }
    let handle = try FileHandle(forWritingTo: log)
    try handle.seekToEnd()
    let output = Pipe()
    daemon.standardOutput = output
    daemon.standardError = handle
    daemon.standardInput = FileHandle.nullDevice
    try daemon.run()
    HostProcessLifetime.shared.launched(daemon.processIdentifier)
    defer { HostProcessLifetime.shared.becameReady(daemon.processIdentifier) }
    try handle.close()
    let reply = try await Self.ensureReply(output.fileHandleForReading)
    if let locked = reply?.outcome?.value as? Tsugumi_Host_HostStateLockedT {
      throw CoreHostFailure.hostStateLocked(locked)
    }
    guard let value = reply?.outcome?.value as? Tsugumi_Host_HostReadyT else {
      throw CoreHostFailure(code: .unavailable, message: "The host service exited during startup; see \(log.path)")
    }
    if log != stateLog, value.pid == Int64(daemon.processIdentifier) {
      if rename(log.path, stateLog.path) != 0 {
        throw POSIXError(POSIXErrorCode(rawValue: errno) ?? .EIO)
      }
    }
    return value
  }

  public func traceConnection() async throws -> HostTraceConnection {
    let ready = try await ready(existingOnly: true)
    guard let socket = ready.hostSocket, let token = ready.userToken else {
      throw CoreHostFailure(code: .protocolError, message: "Invalid service endpoints")
    }
    return await HostTraceConnection(socket: socket, token: token)
  }

  private func connect(existingOnly: Bool = false) async throws {
    guard !HostProcessLifetime.shared.isEnding else { throw CancellationError() }
    if let opening { return try await opening.value }
    if !transports.isEmpty { return }
    let task = Task { try await self.start(existingOnly: existingOnly) }
    opening = task
    do { try await task.value; opening = nil }
    catch RPCError.disconnected { opening = nil; close(); throw Self.hostUnreachable }
    catch { opening = nil; close(); throw error }
  }

  private func start(existingOnly: Bool = false) async throws {
    let ready = try await ready(existingOnly: existingOnly)
    // Quit may have started while the launched process was publishing readiness.
    if HostProcessLifetime.shared.isEnding {
      if ready.pid > 1, ready.pid <= Int64(Int32.max) { HostProcessLifetime.shared.requestStop(Int32(ready.pid)) }
      throw CancellationError()
    }
    guard let agentSocket = ready.unixSocket, let hostSocket = ready.hostSocket,
          let token = ready.userToken else {
      throw CoreHostFailure(code: .protocolError, message: "Invalid service endpoints")
    }
    let identity = UUID()
    connectionID = identity
    for host in [false, true] {
      let transport = NativeByteTransport(endpoint: "unix:" + (host ? hostSocket : agentSocket), contract: host ? .host : .agent)
      transports[host] = transport
      transport.observe(receive: { [weak self] data in
        if host { Task { await self?.hostEvent(data, identity: identity) } }
      }, closed: { [weak self] in
        Task { await self?.closed(identity) }
      })
      try await transport.start()
      _ = try await exchange("HelloRequest", ["token": token], host: host)
    }
    hostConnected = true
    for handler in hostObservers.values { handler(["type": "Connected"]) }
  }

  private func close() {
    hostConnected = false
    connectionID = UUID()
    let previous = transports
    transports.removeAll()
    for transport in previous.values { transport.close() }
  }

  /// Releases both connections before switching to another service instance.
  func disconnect() async {
    _ = try? await opening?.value
    close()
  }

  private func closed(_ identity: UUID) {
    guard identity == connectionID else { return }
    close()
    for handler in hostObservers.values { handler(["type": "Disconnected"]) }
  }

  private func exchange(_ method: String, _ fields: [String: Any], host: Bool) async throws -> [String: Any] {
    try await ServiceWire.decode(exchangeFrame(method, fields, host: host), host: host)
  }

  private func exchangeFrame(_ method: String, _ fields: [String: Any], host: Bool) async throws -> Data {
    guard let transport = transports[host], nextID < UInt64.max else {
      throw CoreHostFailure(code: .disconnected, message: "The service connection is closed")
    }
    nextID += 1
    let frame = try ServiceWire.encode(method, fields: fields, id: nextID, host: host)
    return try await send(frame, via: transport, timeout: .zero)
  }

  private func send(_ frame: Data, via transport: NativeByteTransport, timeout: Duration) async throws -> Data {
    let identity = connectionID
    do {
      return try await withCheckedThrowingContinuation { continuation in
        transport.call(frame, timeout: timeout, continuation: continuation)
      }
    } catch RPCError.disconnected {
      // The pending reply can fail before the close observer reaches this
      // actor. A snapshot read after restart must open a fresh connection.
      closed(identity)
      throw RPCError.disconnected
    }
  }

  public func call(_ method: String, _ fields: [String: Any] = [:]) async throws -> [String: Any] {
    try await connect()
    return try await exchange(method, fields, host: ServiceWire.hostMethod(method))
  }

  func agentReply(_ method: String, _ fields: [String: Any]) async throws -> NativeObject {
    try await connect()
    return try await ServiceWire.decodeReply(exchangeFrame(method, fields, host: false), host: false)
  }

  public func agentCall<T: NativeObject>(_ method: String, _ fields: [String: Any]) async throws -> T {
    guard let result = try await agentReply(method, fields) as? T else {
      throw RPCError.unexpectedReply(method)
    }
    return result
  }

  public func createConversation(projectID: String) async throws -> String {
    let result: Tsugumi_Agent_ConversationResultT = try await agentCall("ConversationCreateRequest", ["project_id": projectID])
    return result.conversation.id
  }

  /// Stateless presentation operations use the host contract, independently of a project socket.
  public func hostCall<T: NativeObject>(_ type: Tsugumi_Host_RequestPayload, _ value: NativeObject,
                                          timeout: Duration = .zero, existingOnly: Bool = false) async throws -> T {
    try await connect(existingOnly: existingOnly)
    guard let transport = transports[true], nextID < UInt64.max else { throw RPCError.disconnected }
    nextID += 1
    let frame = ServiceWire.encodeHost(type, value, id: nextID)
    let data = try await send(frame, via: transport, timeout: timeout)
    let result = try ServiceWire.decodeReply(data, host: true)
    guard let result = result as? T else { throw CoreHostFailure(code: .protocolError, message: "Invalid Host reply") }
    return result
  }

  /// Tells hostd what one of this app's windows shows (nil: Home), or that it
  /// closed. The windows share this connection; each names its page.
  public func reportPage(_ page: String, project: String?, closed: Bool = false) async throws {
    let request = Tsugumi_Host_HostPageRequestT()
    request.page = page; request.project = project; request.closed = closed
    let _: Tsugumi_Service_AcknowledgementT = try await hostCall(.hostpagerequest, request)
  }

  public func completeLayout(project: String, layout: String, definitions: [String: String]) async throws -> String {
    let request = Tsugumi_Host_LayoutCompleteRequestT()
    var view = try JSONValue.parse(layout)
    var cards = view["cards"] ?? .object([])
    request.projectJson = project
    request.positions = (cards.object ?? []).map { id, entry in
      let p = Tsugumi_Host_CardPositionT()
      p.id = id
      p.x = entry["x"]?.double
      p.y = entry["y"]?.double
      return p
    }
    request.notes = (view["notes"]?.array ?? []).map { entry in
      let note = Tsugumi_Host_LayoutBoxT()
      note.id = entry["id"]?.string ?? ""
      note.x = entry["x"]?.double ?? 0
      note.y = entry["y"]?.double ?? 0
      note.width = entry["width"]?.double ?? 240
      note.height = entry["height"]?.double ?? 160
      return note
    }
    request.definitions = definitions.map { id, document in
      let definition = Tsugumi_Host_LayoutDefinitionT()
      definition.id = id
      definition.document = document
      return definition
    }
    let result: Tsugumi_Host_LayoutCompletedT = try await hostCall(.layoutcompleterequest, request)
    guard !result.positions.isEmpty else { return layout }
    for case let p? in result.positions {
      var entry = cards[p.id] ?? .object([])
      if let x = p.x { entry["x"] = .real(x) }
      if let y = p.y { entry["y"] = .real(y) }
      cards[p.id] = entry
    }
    view["cards"] = cards
    return view.serialized()
  }

  public func operateProject(_ request: Tsugumi_Host_ProjectOperateRequestT) async throws -> Tsugumi_RPC_SaveResultT {
    let result: Tsugumi_Host_ProjectOperationResultT = try await hostCall(.projectoperaterequest, request)
    if let failure = result.reply.value?.value as? Tsugumi_Data_FailureT { throw RPCFailure(failure) }
    guard let saved = result.reply.value?.value as? Tsugumi_RPC_SaveResultT else {
      throw RPCError.protocolViolation("Missing operation result")
    }
    return saved
  }

  public func configure(_ config: ProviderConfig, conversationID: String) async throws {
    _ = try await call("ConfigureRequest", ["provider": try await provider(config), "conversation_id": conversationID])
  }

  public func provider(_ config: ProviderConfig) async throws -> Tsugumi_Service_ProviderSelectionT {
    let value = Tsugumi_Service_ProviderSelectionT()
    value.model = config.model
    value.purpose = config.purpose
    value.useChoices = config.usesChoices
    value.profile = "desktop"
    value.providerId = config.provider
    value.accountProfile = "desktop"
    return value
  }

  public func format(path: String, text: String) async throws -> Tsugumi_Host_FileFormatResultT {
    let request = Tsugumi_Host_FileFormatRequestT(); request.path = path; request.text = text
    return try await hostCall(.fileformatrequest, request)
  }

  public func versionGraph(project: String, language: Tsugumi_Host_Language) async throws -> Tsugumi_RPC_VersionGraphT {
    let request = Tsugumi_Host_HostVersionGraphRequestT(); request.project = project; request.language = language
    return try await hostCall(.hostversiongraphrequest, request)
  }

  /// The permissions hostd asks about; each UI names and draws them.
  public func permissionKinds() async throws -> [Tsugumi_Service_PermissionKind] {
    let result: Tsugumi_Host_PermissionKindsT = try await hostCall(.permissionkindsrequest, Tsugumi_Host_PermissionKindsRequestT())
    return result.kinds
  }

  public func modelSelection(_ purpose: ModelPurpose) async throws -> Tsugumi_Service_ProviderSelectionT {
    let request = Tsugumi_Host_ModelSelectionRequestT(); request.profile = "desktop"; request.purpose = purpose
    let result: Tsugumi_Host_ModelSelectionT = try await hostCall(.modelselectionrequest, request)
    return result.provider
  }

  public func usable(_ config: ProviderConfig) async throws -> Bool {
    try await availability(config).usable
  }

  public func availability(_ config: ProviderConfig) async throws -> (usable: Bool, code: FailureCode) {
    let request = Tsugumi_Host_ProviderStatusRequestT(); request.profile = "desktop"; request.id = config.provider
    let reply: Tsugumi_Host_ProviderStatusT = try await hostCall(.providerstatusrequest, request)
    ModelCatalogSnapshot.shared.showAvailability(config.provider.name, reply.configured)
    return (reply.configured, reply.code)
  }

  public func versionComments(project: String, commit: String) async throws -> [Tsugumi_RPC_VersionCommentT] {
    let request = Tsugumi_Host_VersionCommentsRequestT(); request.project = project; request.commit = commit
    let result: Tsugumi_RPC_VersionCommentsT = try await hostCall(.versioncommentsrequest, request)
    return result.comments.compactMap { $0 }
  }

  /// The version's change record, rendered by hostd in `language`.
  public func versionNote(project: String, commit: String, language: Tsugumi_Host_Language) async throws -> String {
    let request = Tsugumi_Host_VersionNoteRequestT(); request.projectId = project; request.commit = commit
    request.language = language
    let result: Tsugumi_Service_TextResultT = try await hostCall(.versionnoterequest, request)
    return result.text ?? ""
  }

  /// Stores (or with nil removes) a provider's API key in hostd.
  public func saveKey(_ key: String?, id: ProviderId) async throws {
    let request = Tsugumi_Host_ProviderSetRequestT(); request.profile = "desktop"; request.id = id
    request.remove = key == nil
    if let key { let input = Tsugumi_Host_ProviderInputT(); input.apiKey = key; request.provider = input }
    let result: Tsugumi_Host_ProviderStatusT = try await hostCall(.providersetrequest, request)
    ModelCatalogSnapshot.shared.showAvailability(id.name, result.configured)
  }

  public func storedModels(_ id: ProviderId) async throws -> [(id: String, name: String)] {
    try await modelList(id: id)
  }

  private func modelList(id: ProviderId, refresh: Bool = false) async throws -> [(id: String, name: String)] {
    let request = Tsugumi_Host_ModelsListRequestT(); request.providerId = id; request.refresh = refresh; request.profile = "desktop"
    let result: Tsugumi_Host_ModelListT = try await hostCall(.modelslistrequest, request)
    let list: [(id: String, name: String)] = result.models.compactMap { item in
      guard let item, let id = item.id else { return nil }
      return (id, item.name ?? id)
    }
    ModelCatalogSnapshot.shared.show(id.name, list)
    return list
  }

  public func models(_ config: ProviderConfig) async throws -> [(id: String, name: String)] {
    try await modelList(id: config.provider, refresh: true)
  }
}

/// A view owns this connection so cancelling the view also ends its subscription.
@MainActor
public final class HostTraceConnection {
  private nonisolated let transport: NativeByteTransport
  private let token: String
  private var nextID: UInt64 = 0

  fileprivate init(socket: String, token: String) {
    transport = NativeByteTransport(endpoint: "unix:" + socket, contract: .host)
    self.token = token
  }

  public func connect(changed: @escaping @Sendable (String?) -> Void,
                      closed: @escaping @Sendable () -> Void) async throws {
    transport.observe(receive: { data in
      guard let event = try? ServiceWire.hostEventValue(data),
            let notice = event as? Tsugumi_Trace_TraceChangedT else { return }
      changed(notice.catalog ? nil : notice.source ?? "")
    }, closed: closed)
    try await transport.start()
    let hello = Tsugumi_Service_HelloRequestT()
    hello.token = token
    hello.client = .trace
    _ = try await call(.hellorequest, hello)
  }

  public nonisolated func close() { transport.close() }

  public func query(mode: Tsugumi_Trace_Mode? = nil, source: String? = nil,
                    generation: UInt64 = 0, after: UInt64 = 0) async throws -> Tsugumi_Trace_HostTraceT {
    let request = Tsugumi_Trace_HostTraceRequestT()
    request.mode = mode?.rawValue
    request.source = source
    request.generation = generation
    request.after = after
    guard let result = try await call(.hosttracerequest, request) as? Tsugumi_Trace_HostTraceT else {
      throw RPCError.unexpectedReply("HostTrace")
    }
    return result
  }

  private func call(_ type: Tsugumi_Host_RequestPayload, _ value: NativeObject) async throws -> NativeObject {
    nextID += 1
    let frame = ServiceWire.encodeHost(type, value, id: nextID)
    let data = try await withCheckedThrowingContinuation { continuation in
      transport.call(frame, timeout: .zero, continuation: continuation)
    }
    return try ServiceWire.decodeReply(data, host: true)
  }
}
