import SwiftUI
import TsugumiRPC

/// Call numbers start at one. An unpinned selection follows the newest call.
struct HistoryInvocationSelection {
  private(set) var count: UInt64 = 0
  private var pinned: UInt64?
  private var draft: String?
  private(set) var rejected = false

  var number: UInt64? { pinned ?? (count > 0 ? count : nil) }
  var plainLabel: String? {
    if count == 0 { return String(localized: "呼び出しなし") }
    if count == 1 { return String(localized: "この実行で 1 回だけ") }
    return nil
  }
  var previous: UInt64? { number.flatMap { $0 > 1 ? $0 - 1 : nil } }
  var next: UInt64? { number.flatMap { $0 < count ? $0 + 1 : nil } }
  var text: String {
    get { draft ?? number.map { String($0) } ?? "" }
    set { draft = newValue; rejected = false }
  }

  mutating func update(latest: UInt64, record: Tsugumi_RPC_RecordResultT?) {
    // The aggregate counts completed records. An active run can already
    // have a numbered invocation that has not finished.
    count = record?.run.status.endedAt == nil ? latest : record?.aggregate.calls ?? 0
    if let pinned, pinned >= count { self.pinned = nil }
  }

  mutating func commit() {
    guard let draft else { return }
    self.draft = nil
    guard draft.utf8.allSatisfy({ (48...57).contains($0) }),
          let value = UInt64(draft), value > 0, value <= count else {
      rejected = true
      return
    }
    select(value)
  }

  mutating func select(_ value: UInt64) {
    pinned = value == count ? nil : value
    draft = nil
    rejected = false
  }
}

struct ExecutionHistoryInvocationPicker: View {
  @Binding var calls: HistoryInvocationSelection
  @FocusState private var focused: Bool

  var body: some View {
    Text("呼び出し").fixedSize().accessibilityHidden(true)
      .anchorPreference(key: ExecutionHistoryControlBounds.self, value: .bounds) { ["label": $0] }
    HStack(spacing: 4) {
      if let label = calls.plainLabel {
        Text(verbatim: label)
          .lineLimit(1).truncationMode(.tail)
      } else {
        TextField("呼び出し", text: $calls.text)
          .labelsHidden().monospacedDigit().frame(minWidth: 32, idealWidth: 46, maxWidth: 60)
          .focused($focused)
          .onSubmit { calls.commit() }
          .onChange(of: focused) { _, active in if !active { calls.commit() } }
        Text("/ \(calls.count) 回").font(.caption).foregroundStyle(.secondary).fixedSize()
        Button {
          if let previous = calls.previous { calls.select(previous) }
        } label: { Image(systemName: "chevron.left") }
          .disabled(calls.previous == nil).help("前の呼び出し").accessibilityLabel("前の呼び出し")
        Button {
          if let next = calls.next { calls.select(next) }
        } label: { Image(systemName: "chevron.right") }
          .disabled(calls.next == nil).help("次の呼び出し").accessibilityLabel("次の呼び出し")
      }
    }
    .controlSize(.small)
    .help("Card は入力がそろうたびに 1 回呼び出されます（実行リストなら要素ごと）。ほかの実行の呼び出しは左の一覧で実行を選びます。")
    .anchorPreference(key: ExecutionHistoryControlBounds.self, value: .bounds) { ["invocation": $0] }
  }
}

/// Offscreen layout tests use these anchors to check the header controls.
struct ExecutionHistoryControlBounds: PreferenceKey {
  static var defaultValue: [String: Anchor<CGRect>] { [:] }
  static func reduce(value: inout [String: Anchor<CGRect>], nextValue: () -> [String: Anchor<CGRect>]) {
    value.merge(nextValue(), uniquingKeysWith: { _, next in next })
  }
}
