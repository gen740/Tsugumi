import Foundation
import TsugumiRPC

/// What a remote job waits for or does now on its worker, in words.
struct ExecutionActivityText: Equatable {
  let activity: Tsugumi_Data_ExecutionActivity
  let detail: String

  init?(_ state: CardRunState) {
    guard state.state == .running || state.state == .preparing else { return nil }
    if state.executionState == .queued {
      activity = .waitingStore
      detail = ""
      queued = true
      return
    }
    guard state.executionActivity != .unspecified, state.executionActivity != .running else { return nil }
    activity = state.executionActivity
    detail = state.executionActivityDetail ?? ""
    queued = false
  }

  /// Waiting for the worker (a free slot, or its Nix store) rather than running.
  let queued: Bool
  var waiting: Bool { queued || activity == .waitingStore }

  /// The log view's wording.
  var text: String {
    if queued { return String(localized: "ワーカーの空きを待っています") }
    switch activity {
    case .waitingStore: return String(localized: "ワーカーの Nix ストアを待っています（別の実行が使用中）")
    case .preparing: return String(localized: "ワーカーで準備中")
    case .building: return String(localized: "ワーカーで Nix ビルド中: \(detail)")
    case .substituting: return String(localized: "ワーカーで取得中: \(detail)")
    case .pushing: return String(localized: "ビルド出力をキャッシュへ送信中: \(detail)")
    default: return String(localized: "実行中")
    }
  }

  /// The Card's status row: short, one line.
  var short: String {
    if queued { return String(localized: "待機中（ワーカーの空き）") }
    switch activity {
    case .waitingStore: return String(localized: "待機中（Nix ストア）")
    case .preparing: return String(localized: "ワーカーで準備中")
    case .building: return String(localized: "ビルド中: \(detail)")
    case .substituting: return String(localized: "取得中: \(detail)")
    case .pushing: return String(localized: "キャッシュへ送信中: \(detail)")
    default: return String(localized: "実行中")
    }
  }
}

extension Tsugumi_Data_RemoteExecutionState {
  var label: String {
    switch self {
    case .queued: return String(localized: "実行サービスで待機中")
    case .running: return String(localized: "実行中")
    case .disconnected: return String(localized: "接続断（結果未確認）")
    case .cancelling: return String(localized: "取り消し確認中")
    case .succeeded: return String(localized: "成功")
    case .failed: return String(localized: "失敗")
    case .cancelled: return String(localized: "停止済み")
    case .interrupted: return String(localized: "中断")
    default: return String(localized: "不明")
    }
  }

  var pendingLabel: String? {
    switch self {
    case .queued, .disconnected, .cancelling: return label
    default: return nil
    }
  }
}

extension CardRunState {
  /// Whether a running invocation is working: "CPU 12m · 最後の出力 4 分前";
  /// once it ended, the CPU time it used.
  func livenessText(now: @autoclosure () -> Int64) -> String? {
    guard state == .running || state == .preparing else {
      return cpuMs.map { String(localized: "CPU \(formatDuration(Double($0) / 1000))") }
    }
    var parts: [String] = []
    if let cpu = cpuMs { parts.append(String(localized: "CPU \(formatDuration(Double(cpu) / 1000))")) }
    if let at = lastOutputAt {
      parts.append(String(localized: "最後の出力 \(formatDuration(Double(max(0, now() - at)) / 1000)) 前"))
    } else if stages.contains(where: { $0.stage == .execute }) {
      parts.append(String(localized: "出力はまだありません"))
    }
    return parts.isEmpty ? nil : parts.joined(separator: " · ")
  }
}
