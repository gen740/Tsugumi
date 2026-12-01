import Foundation
import Observation
import TsugumiAgentClient
import TsugumiRPC

/// The permissions hostd asks about, read when the host connects. Each is
/// named and drawn here; ids outside the list show as they are.
@MainActor @Observable final class PermissionCatalog {
  static let shared = PermissionCatalog()
  private(set) var kinds: [Tsugumi_Service_PermissionKind] = []
  private init() {
    Task {
      for await session in await CoreHostClient.shared.hostConnectionChanges() where session != nil && kinds.isEmpty {
        kinds = (try? await CoreHostClient.shared.permissionKinds()) ?? []
      }
    }
  }
}

struct CardPermission: RawRepresentable, Hashable {
  let rawValue: String
  init?(rawValue: String) {
    guard !rawValue.isEmpty else { return nil }
    self.rawValue = rawValue
  }
  private var kind: Tsugumi_Service_PermissionKind? {
    switch rawValue {
    case "network": return .network
    case "sandbox_off": return .sandboxOff
    case "sandbox_options": return .sandboxOptions
    case "gui": return .gui
    case "host_folder_read": return .hostFolderRead
    case "host_folder_write": return .hostFolderWrite
    case "nix_source": return .nixSource
    case "secret": return .secret
    case "device": return .device
    default: return nil
    }
  }
  @MainActor var known: Bool { kind.map(PermissionCatalog.shared.kinds.contains) ?? false }
  var label: String {
    switch kind {
    case .network?: return String(localized: "ネットワークへのアクセス")
    case .sandboxOff?: return String(localized: "ファイルシステムの隔離を解除")
    case .sandboxOptions?: return String(localized: "プロセスの隔離や上限を緩和")
    case .gui?: return String(localized: "GUI へのアクセス")
    case .hostFolderRead?: return String(localized: "このマシンのフォルダを読む")
    case .hostFolderWrite?: return String(localized: "このマシンのフォルダに書く")
    case .nixSource?: return String(localized: "外部の Nix ソースを読む")
    case .secret?: return String(localized: "ホストが保管するシークレットを受け取る")
    case .device?: return String(localized: "このマシンのデバイスを使う")
    default: return rawValue
    }
  }
  var symbol: String {
    switch kind {
    case .network?: return "network"
    case .sandboxOff?, .sandboxOptions?: return "shield.slash"
    case .gui?: return "macwindow"
    case .hostFolderRead?: return "folder"
    case .hostFolderWrite?: return "folder.badge.plus"
    case .nixSource?: return "shippingbox"
    case .secret?: return "key"
    case .device?: return "cable.connector"
    default: return "hand.raised"
    }
  }

  // These are only the properties shown as badges on a Card, not a catalog.
  static let network = CardPermission(rawValue: "network")!
  static let sandboxOff = CardPermission(rawValue: "sandbox_off")!
  static let hostFolderRead = CardPermission(rawValue: "host_folder_read")!
  static let hostFolderWrite = CardPermission(rawValue: "host_folder_write")!
  static let device = CardPermission(rawValue: "device")!

  struct Request: Identifiable, Hashable {
    let raw: String
    let kind: CardPermission
    let card: String
    let folder: String?
    var id: String { raw }

    init?(_ raw: String) {
      guard !raw.contains("operation_approval\n") else { return nil }
      let parts = raw.split(separator: " ", maxSplits: 2).map(String.init)
      guard let first = parts.first, let kind = CardPermission(rawValue: first) else { return nil }
      self.raw = raw
      self.kind = kind
      card = parts.count > 1 ? parts[1] : ""
      folder = parts.count > 2 ? parts[2] : nil
    }
  }

  /// What a Card's settings give it, for its badges.
  static func of(_ card: JSONValue?) -> [CardPermission] {
    guard let card else { return [] }
    var out: [CardPermission] = []
    let grants = card["grants"]
    let sandbox = card["sandbox"]
    if grants?["network"]?.bool == true { out.append(.network) }
    if grants?["gui"]?.bool == true { out.append(CardPermission(rawValue: "gui")!) }
    if ["pid", "ipc", "identity"].contains(where: { sandbox?[$0]?.bool == false }) {
      out.append(CardPermission(rawValue: "sandbox_options")!)
    }
    if sandbox?["filesystem"]?.bool == false { out.append(.sandboxOff) }
    let folders = grants?["hostPaths"]?.array ?? []
    if folders.contains(where: { $0["write"]?.bool == true }) { out.append(.hostFolderWrite) }
    else if !folders.isEmpty { out.append(.hostFolderRead) }
    if !(grants?["devices"]?.array ?? []).isEmpty { out.append(.device) }
    return out
  }
}
