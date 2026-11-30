import Foundation

/// Why starting, using or removing an execution environment failed.
public enum LauncherError: LocalizedError, CustomStringConvertible, Sendable {
  case imageMissing
  case startFailed(reason: String, log: String)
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
    case .notReady(let s): return "The environment could not get ready: \(s)"
    case .invalidProject(let s): return "Not a Tsugumi project: \(s)"
    case .noProjectSlot(let count): return "the shared VM runs at most \(count) projects at once"
    }
  }

  /// What localizedDescription shows: without it the app printed a generic
  /// "The operation couldn't be completed (LauncherError error 1)".
  public var errorDescription: String? { description }

  /// A failure hostd acts on (VMHost.FailureCode no_project_slot): it lets
  /// hostd free a slot.
  public var noSlot: Bool {
    if case .noProjectSlot = self { return true }
    return false
  }

  private static func reasonText(_ r: String) -> String {
    switch r {
    case "tsugumid exited during startup": return String(localized: "このプロジェクトの tsugumid が起動中に終了しました", bundle: .main)
    case "no readiness signal within 90 s": return String(localized: "90 秒たっても準備ができませんでした", bundle: .main)
    default: return r
    }
  }
}
