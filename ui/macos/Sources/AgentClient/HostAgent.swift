import Darwin
import FlatBuffers
import Foundation
import ServiceManagement
import TsugumiRPC

/// What the app needs of its launch agent's registration (SMAppService), a
/// seam for tests.
public protocol HostAgentRegistration {
  var status: SMAppService.Status { get }
  func register() throws
  func unregister() throws
}

extension SMAppService: HostAgentRegistration {}

/// The Mac app's own hostd, run by launchd from the launch agent in the bundle
/// (Contents/Library/LaunchAgents/<label>.plist, ui/macos/tools/host-agent-plist.sh).
///
/// hostd owns the VM's lifecycle and the app is only one of its clients (the
/// tsugumi command and its MCP server are others). A hostd the app spawned
/// would have the app as its responsible process, and macOS ends an app's
/// subordinate processes with it, killing the VM helper in the middle of the
/// guest's shutdown. launchd is the parent of the agent's process, so Quit ends
/// only the app and hostd stops the VM in order once nobody uses it.
///
/// The app registers the agent (SMAppService) and starts it with
/// `launchctl kickstart`; the agent's process then publishes host.ready like
/// any host. A host for another state folder (TSUGUMI_HOST_STATE,
/// TSUGUMI_SUPPORT_DIR: isolated checks, `swift run`, tests) has no agent: the
/// client spawns that hostd itself (CoreHostClient).
public struct HostAgent: @unchecked Sendable {
  public let label: String
  /// The app's name, for the Login Items entry the person looks for.
  public let application: String
  let registration: HostAgentRegistration
  let kickstart: (String) throws -> Int32

  init(label: String, application: String, registration: HostAgentRegistration,
       kickstart: @escaping (String) throws -> Int32 = HostAgent.launchctlKickstart) {
    self.label = label; self.application = application
    self.registration = registration; self.kickstart = kickstart
  }

  /// The agent of the app in `bundle` when `state` is that agent's state
  /// folder (`~/Library/Application Support/<channel folder>/host-core`, as
  /// hostd's --launch-agent derives it), else nil.
  public static func of(bundle: Bundle, state: URL,
                        home: URL = FileManager.default.homeDirectoryForCurrentUser) -> HostAgent? {
    guard let label = bundle.object(forInfoDictionaryKey: "TsugumiHostAgent") as? String, !label.isEmpty else { return nil }
    let folder = bundle.object(forInfoDictionaryKey: "TsugumiChannel") as? String == "release" ? "Tsugumi" : "Tsugumi-dev"
    let own = home.appendingPathComponent("Library/Application Support/\(folder)/host-core")
    guard own.standardizedFileURL.path == state.standardizedFileURL.path else { return nil }
    let application = bundle.object(forInfoDictionaryKey: "CFBundleDisplayName") as? String
      ?? bundle.object(forInfoDictionaryKey: "CFBundleName") as? String ?? "Tsugumi"
    return HostAgent(label: label, application: application,
                     registration: SMAppService.agent(plistName: label + ".plist"))
  }

  /// Registers the agent when it is not. Registration needs no approval by
  /// default; a person who turned the app off under Login Items has to turn it
  /// on again, which the app cannot do for them.
  public func prepare() throws {
    switch registration.status {
    case .enabled: return
    case .requiresApproval: throw approvalNeeded
    default:
      // An agent never registered reports notFound as well as notRegistered;
      // register() then says whether the bundle carries it.
      do { try registration.register() } catch {
        if registration.status == .requiresApproval { throw approvalNeeded }
        throw CoreHostFailure(code: .unavailable, message: "The host service agent could not be registered: \(error.localizedDescription)")
      }
      if registration.status == .requiresApproval { throw approvalNeeded }
    }
  }

  /// Whether the person has to allow the agent under Login Items.
  public var requiresApproval: Bool { registration.status == .requiresApproval }

  /// The update path: the host has stopped; the new app registers its own
  /// agent (a changed definition takes effect only on a new registration).
  /// Unregistering stops a process of the agent that runs.
  public func withdraw() {
    do { try registration.unregister() } catch { NSLog("Tsugumi host agent not unregistered: \(error)") }
  }

  /// Starts the agent's process, or finds the one that runs; its PID.
  func start(recoverMissingJob: Bool = false) throws -> Int32 {
    do { return try kickstart(label) }
    catch is MissingJob where recoverMissingJob {
      // An approved login item can still have no job in the GUI domain.
      // Restore this registration only when launchd says the job is absent.
      guard registration.status == .enabled else { try prepare(); return try kickstart(label) }
      try registration.unregister()
      try prepare()
      return try kickstart(label)
    }
  }

  public struct MissingJob: LocalizedError, CustomStringConvertible {
    public var description: String { String(localized: "ホストサービスが停止しています") }
    public var errorDescription: String? { description }
  }

  public var approvalNeeded: CoreHostFailure {
    CoreHostFailure(code: .unavailable, message: String(format: String(localized: "システム設定の「一般」→「ログイン項目と機能拡張」で、%@ のバックグラウンド実行を許可してください。\nこの画面に戻り、「ホストサービスを再起動」を押してください。"), application))
  }

  public static func openLoginItems() { SMAppService.openSystemSettingsLoginItems() }

  static func launchctlKickstart(_ label: String) throws -> Int32 {
    let process = Process()
    process.executableURL = URL(fileURLWithPath: "/bin/launchctl")
    process.arguments = ["kickstart", "-p", "gui/\(getuid())/\(label)"]
    let output = Pipe(), errors = Pipe()
    process.standardOutput = output
    process.standardError = errors
    process.standardInput = FileHandle.nullDevice
    try process.run()
    let out = output.fileHandleForReading.readDataToEndOfFile()
    let err = errors.fileHandleForReading.readDataToEndOfFile()
    process.waitUntilExit()
    // launchctl's service-not-found status in the selected domain.
    if process.terminationStatus == 113 { throw MissingJob() }
    guard process.terminationStatus == 0,
          let pid = Int32(String(decoding: out, as: UTF8.self).trimmingCharacters(in: .whitespacesAndNewlines)), pid > 1 else {
      let reason = String(decoding: err, as: UTF8.self).trimmingCharacters(in: .whitespacesAndNewlines)
      throw CoreHostFailure(code: .unavailable, message: "launchd did not start the host service \(label): \(reason)")
    }
    return pid
  }
}

/// The startup lock of a host state folder (host.starting): a host holds it
/// while it starts and again from the start of its shutdown until it exits.
enum HostStartingLock {
  /// What the folder holds while no host starts or stops: nil when the lock is
  /// taken (try again shortly).
  enum Quiet { case ready(Tsugumi_Host_HostReadyT), locked(Tsugumi_Host_HostStateLockedT), empty }

  static func quiet(_ state: URL) -> Quiet? {
    let fd = open(state.appendingPathComponent("host.starting").path, O_RDONLY | O_CLOEXEC | O_NOFOLLOW)
    // No such file: no host starts or stops here.
    if fd < 0 && errno != ENOENT { return nil }
    defer { if fd >= 0 { Darwin.close(fd) } }
    guard fd < 0 || flock(fd, LOCK_EX | LOCK_NB) == 0 else { return nil }
    if let ready = CoreHostClient.liveHost(state) { return .ready(ready) }
    // Neither starting nor stopping, yet holding the folder without readiness.
    if let holder = lockHolder(state) {
      let locked = Tsugumi_Host_HostStateLockedT()
      locked.message = "Another process holds the host state directory"
      locked.holder = holder
      return .locked(locked)
    }
    return .empty
  }

  /// Who holds host.lock, from its owner record, while it holds the record's lock.
  static func lockHolder(_ state: URL) -> Tsugumi_Host_LockOwnerT? {
    let path = state.appendingPathComponent("host.lock-owner").path
    let fd = open(path, O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK)
    guard fd >= 0 else { return nil }
    defer { Darwin.close(fd) }
    var writer = flock()
    writer.l_type = Int16(F_WRLCK)
    writer.l_whence = Int16(SEEK_SET)
    guard fcntl(fd, F_GETLK, &writer) == 0, writer.l_type == Int16(F_WRLCK), writer.l_pid > 1 else { return nil }
    let owner = Tsugumi_Host_LockOwnerT()
    owner.pid = Int64(writer.l_pid)
    if let bytes = try? Data(contentsOf: URL(fileURLWithPath: path)), bytes.count < 4096 {
      var buffer = ByteBuffer(data: bytes)
      if let record: Tsugumi_Host_LockOwner = try? getCheckedRoot(byteBuffer: &buffer),
         record.pid == Int64(writer.l_pid) {
        owner.application = record.application
      }
    }
    return owner
  }
}
