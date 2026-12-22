import Foundation
import TsugumiRPC

func isRunID(_ value: String) -> Bool {
  UUID(uuidString: value)?.uuidString.lowercased() == value
}

enum RunMarkLabel {
  static var partial: String { String(localized: "実験モード") }
  static var derived: String { String(localized: "保存済みの入出力を使用") }
}

/// Show the requested mode and actual reuse independently.
func runMark(_ run: Tsugumi_RPC_RunStatusT?) -> String? {
  guard let run else { return nil }
  let marks = [run.partialRun ? RunMarkLabel.partial : nil,
               run.usesPartialResult ? RunMarkLabel.derived : nil].compactMap { $0 }
  return marks.isEmpty ? nil : marks.joined(separator: " · ")
}
