import Foundation

/// Why starting, using or removing an execution environment failed.
public enum LauncherError: Error, CustomStringConvertible, Sendable {
  case imageMissing
  case startFailed(reason: String, log: String)
  case incompatibleHistory(HistoryVersionMismatch)
  case notReady(String)
  case invalidProject(String)
  /// Every project slot of the shared VM is taken (at most this many).
  case noProjectSlot(Int)

  /// Shown in the app: Japanese source strings, English from the app's
  /// string table (ui/shared/i18n/en.json).
  public var description: String {
    switch self {
    case .imageMissing:
      return String(localized: "Tsugumi の実行環境のイメージが見つかりません。", bundle: .main)
    case .startFailed(let reason, _):
      return String(localized: "実行環境が起動の途中で止まりました: \(Self.reasonText(reason))", bundle: .main)
    case .incompatibleHistory(let issue):
      return String(localized: "実行履歴の形式は \(issue.found) です。このバージョンの Tsugumi には \(issue.expected) が必要です。", bundle: .main)
    case .notReady(let s):
      return String(localized: "実行環境の準備ができませんでした: \(s)", bundle: .main)
    case .invalidProject(let s):
      return String(localized: "Tsugumi のプロジェクトではありません: \(s)", bundle: .main)
    case .noProjectSlot(let count):
      return String(localized: "共有 VM で同時に動かせるプロジェクトは \(count) 個までです。", bundle: .main)
    }
  }

  /// What the VM helper reports to hostd: English, which each UI translates.
  public var english: String {
    switch self {
    case .imageMissing: return "The Tsugumi environment image is not available."
    case .startFailed(let reason, _): return reason
    case .incompatibleHistory(let issue): return "This run history uses format \(issue.found). This version of Tsugumi requires \(issue.expected)."
    case .notReady(let s): return "The environment could not get ready: \(s)"
    case .invalidProject(let s): return "Not a Tsugumi project: \(s)"
    case .noProjectSlot(let count): return "the shared VM runs at most \(count) projects at once"
    }
  }

  /// A failure hostd acts on: no_project_slot lets it free a slot.
  public var code: String? {
    if case .noProjectSlot = self { return "no_project_slot" }
    return nil
  }

  private static func reasonText(_ r: String) -> String {
    switch r {
    case "tsugumid exited during startup": return String(localized: "このプロジェクトの tsugumid が起動中に終了しました", bundle: .main)
    case "no readiness signal within 90 s": return String(localized: "90 秒たっても準備ができませんでした", bundle: .main)
    default: return r
    }
  }

  /// What the user can do about it, shown with the error.
  public var recovery: String {
    switch self {
    case .imageMissing:
      return String(localized: "nix run .#guest-image で用意し直すか、アプリを入れ直してください。", bundle: .main)
    case .startFailed:
      return String(localized: "下の原因とログを確かめてください。直したら再試行します。文書と実行履歴は消えません。", bundle: .main)
    case .incompatibleHistory:
      return String(localized: "プロジェクトを閉じ、.tsugumi/runs.sqlite を別の場所に保管してから開き直してください。", bundle: .main)
    case .notReady:
      return String(localized: "実行環境を停止してから再試行してください。続くときは実行環境のデータを削除します（文書は消えません）。", bundle: .main)
    case .invalidProject:
      return String(localized: "tsugumi.json のあるフォルダを選んでください。", bundle: .main)
    case .noProjectSlot:
      return String(localized: "ほかのプロジェクトのウィンドウを閉じるか、その実行環境を停止してから再試行してください。", bundle: .main)
    }
  }
}
