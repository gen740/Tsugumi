import Foundation
import TsugumiRPC

/// What a failure says to a person. A Card that never started because no
/// worker could be chosen is said in plain words: the core names each
/// worker's reason in the failure's `worker:<id>` arguments (and a timed-out
/// probe's limit in `timeout:<id>`); its diagnostic stays the full text.
extension Tsugumi_Data_FailureT {
  var plainText: String? {
    if kind == .nixFailed { return String(localized: "実行に必要な環境を準備できませんでした。") }
    guard let reasons = workerSelectionReasons else { return diagnosticText }
    let head = String(localized: "worker を選べなかったため、この Card は開始していません")
    return reasons.isEmpty ? head : head + ": " + reasons.joined(separator: String(localized: "、"))
  }

  /// The diagnostic as text (no terminal control).
  var diagnosticText: String? { diagnostic.map(strippingTerminalControls) }

  /// The reasons in a line (for the Card's hover), when the Card never started
  /// because no worker could be chosen; nil for any other failure.
  var notStartedText: String? {
    workerSelectionReasons.map { $0.joined(separator: String(localized: "、")) }
  }

  /// Each worker's reason, when no worker could be chosen.
  private var workerSelectionReasons: [String]? {
    let args = self.args.compactMap { $0 }
    guard args.contains(where: { $0.key == "stage" && $0.value == "worker_selection" }) else { return nil }
    return args.compactMap { a -> String? in
      guard a.key.hasPrefix("worker:") else { return nil }
      let id = String(a.key.dropFirst("worker:".count))
      let name = id == "local" ? String(localized: "プロジェクトの実行環境") : id
      switch a.value {
      case "timeout":
        if let limit = args.first(where: { $0.key == "timeout:" + id })?.value {
          return String(localized: "\(name) の probe が時間切れ（\(limit) 秒）")
        }
        return String(localized: "\(name) の probe が時間切れ")
      case "failed": return String(localized: "\(name) の probe が失敗")
      case "not_positive": return String(localized: "\(name) の probe のスコアが 0 以下")
      case "outdated":
        // Built from another revision: its contract in `contract:<id>`, this Tsugumi's in `contract`.
        let worker = args.first(where: { $0.key == "contract:" + id })?.value ?? "?"
        let current = args.first(where: { $0.key == "contract" })?.value ?? "?"
        return String(localized: "\(name) は古い版です（契約 \(worker)、この Tsugumi は \(current)）。ワーカーを同じ版で作り直してください")
      default: return String(localized: "\(name) は使えません")
      }
    }
  }
}
