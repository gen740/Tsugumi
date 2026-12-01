import CryptoKit
import Darwin
import Foundation
import TsugumiRPC
@_exported import TsugumiVMTypes

/// Connection details for a ready environment. The token stays in memory and
/// in the 0600 control file only.
public struct Endpoint: Sendable, Equatable {
  public let url: URL
  public let token: String
  public let projectId: String
}

public enum EnvironmentState: Sendable, Equatable {
  case stopped
  case preparing(Tsugumi_Host_EnvironmentStage)  // first-time preparation (image load, volume)
  case starting(Tsugumi_Host_EnvironmentStage)
  case ready(Endpoint)
  case reconnecting
  case failed(message: String, log: String, recovery: String? = nil)
  case staleProjectState(log: String)
  case invalidDocument(path: String, message: String, log: String)
  /// The tsugumi.json at `path` is valid except that it leaves out these run
  /// settings; hostd can add them at a new project's values.
  case missingRunSettings(path: String, settings: [String], message: String, log: String)

  public var label: String {
    switch self {
    case .staleProjectState: return String(localized: "このプロジェクトの保存データは古い形式です。退避すると、新しい形式で開けます。")
    case .stopped: return "Stopped"
    case .preparing(let s): return "Preparing: \(s)"
    case .starting(let s): return "Starting: \(s)"
    case .ready: return "Ready"
    case .reconnecting: return "Reconnecting"
    case .failed(let m, _, _), .invalidDocument(_, let m, _), .missingRunSettings(_, _, let m, _): return "Failed: \(m)"
    }
  }
}

/// Identifies a project directory independent of the path used to open it.
public struct ProjectIdentity: Sendable, Hashable {
  public let id: String  // 16 hex chars derived from device + inode
  public let url: URL    // canonical path
  // Presentation hint; hostd independently authorizes the filesystem identity.
  public let supportsExternalExecution: Bool

  public init(url: URL) throws {
    let canonical = url.resolvingSymlinksInPath().standardizedFileURL
    var st = stat()
    guard stat(canonical.path, &st) == 0 else { throw LauncherError.invalidProject(url.path) }
    let key = "\(st.st_dev):\(st.st_ino)"
    id = SHA256.hash(data: Data(key.utf8)).prefix(8).map { String(format: "%02x", $0) }.joined()
    supportsExternalExecution = st.st_birthtimespec.tv_sec > 0
    self.url = canonical
  }
}

