import SwiftUI

/// A pending MCP operation and the permissions reported by the host.
struct OperationApproval {
  let name: String
  let targets: [String: Any]
  /// Every line hostd sent, JSON laid out to read.
  let detail: String

  private static let mark = "operation_approval\n"

  init?(_ asked: [String]) {
    guard let raw = asked.first(where: { $0.hasPrefix(Self.mark) }) else { return nil }
    let lines = String(raw.dropFirst(Self.mark.count)).components(separatedBy: "\n")
    func object(_ text: String?) -> [String: Any] {
      guard let data = text?.data(using: .utf8) else { return [:] }
      return (try? JSONSerialization.jsonObject(with: data)) as? [String: Any] ?? [:]
    }
    name = lines.first ?? ""
    targets = object(lines.count > 1 ? lines[1] : nil)
    detail = lines.map { line in
      guard let data = line.data(using: .utf8) else { return line }
      guard let value = try? JSONSerialization.jsonObject(with: data),
            let formatted = try? JSONSerialization.data(withJSONObject: value, options: [.prettyPrinted, .sortedKeys, .withoutEscapingSlashes]),
            let text = String(data: formatted, encoding: .utf8) else { return line }
      return text
    }.joined(separator: "\n")
  }

  private static func text(_ value: Any?) -> String {
    if let s = value as? String { return s }
    if let n = value as? NSNumber { return n.stringValue }
    return ""
  }

  /// What approving will do, in sentences; the detail keeps the exact request.
  @MainActor var summary: [String] {
    if let permissions = targets["permissions"] as? [Any] {
      var out: [String] = []
      var sources: [String] = []
      for raw in permissions.map(Self.text) where !raw.isEmpty {
        guard let request = CardPermission.Request(raw) else { out.append(raw); continue }
        let folder = request.folder.map { " (\($0))" } ?? ""
        if request.kind.rawValue == "nix_source" { sources.append(request.card + folder) }
        else { out.append("\(request.kind.label): \(request.card)\(folder)") }
      }
      if !sources.isEmpty {
        let list = sources.joined(separator: ", ")
        out.insert(String(localized: "Nix のソースを追加: \(list)"), at: 0)
      }
      return out
    }
    return []
  }
}

struct PermissionPrompt: Identifiable {
  var id = UUID().uuidString
  let raw: [String]
  var callId: String?
  var requests: [CardPermission.Request] { raw.compactMap(CardPermission.Request.init) }
  var operation: OperationApproval? { OperationApproval(raw) }
  @MainActor var defaultSelection: Set<String> {
    Set(requests.filter { $0.kind.known }.map(\.raw))
  }
}

/// Shows a decision the core waits for: one call's operation or what a save gives Cards.
struct PermissionPromptView: View {
  let prompt: PermissionPrompt
  let answer: (_ allow: Bool, _ selected: Set<String>) -> Void
  let reload: Bool
  var problem: String?
  @State private var selected: Set<String>
  @State private var showsDetail = false

  init(prompt: PermissionPrompt,
       problem: String? = nil, answer: @escaping (Bool, Set<String>) -> Void, reload: Bool = false) {
    self.prompt = prompt
    self.answer = answer
    self.reload = reload
    self.problem = problem
    _selected = State(initialValue: prompt.defaultSelection)
  }

  var body: some View {
    VStack(alignment: .leading, spacing: 12) {
      Label(reload ? "外部の変更が Card の権限を広げます" : prompt.operation != nil ? "Agent がこの操作の承認を求めています" : "Agent が Card の権限を広げようとしています", systemImage: "hand.raised")
        .font(.headline)
      Text(reload ? "表示された権限を許可して、外部の変更を読み込みますか？" : prompt.operation != nil ? "表示された対象への、この操作だけを承認します。次の操作には再び承認が必要です。拒否すると何も変更しません。" : "許可すると、表示された権限をすべて含めて保存します。拒否すると何も保存しません。")
        .font(.callout).foregroundStyle(.secondary).fixedSize(horizontal: false, vertical: true)
      VStack(alignment: .leading, spacing: 6) {
        if let operation = prompt.operation {
          Text(verbatim: operation.name).font(.subheadline.monospaced()).textSelection(.enabled)
          ForEach(Array(operation.summary.enumerated()), id: \.offset) { _, line in
            Text(verbatim: line).textSelection(.enabled).fixedSize(horizontal: false, vertical: true)
          }
          DisclosureGroup("詳細", isExpanded: $showsDetail) {
            ScrollView {
              Text(verbatim: [prompt.callId ?? "", operation.detail].filter { !$0.isEmpty }.joined(separator: "\n"))
                .font(.caption.monospaced()).textSelection(.enabled)
                .frame(maxWidth: .infinity, alignment: .leading)
            }.frame(maxHeight: 300)
          }.font(.caption)
        } else if let callId = prompt.callId, !callId.isEmpty {
          Text(callId).font(.caption.monospaced()).textSelection(.enabled)
        }
        ForEach(prompt.requests) { r in
          let row = HStack(alignment: .firstTextBaseline, spacing: 8) {
              Image(systemName: r.kind.symbol).frame(width: 18)
              VStack(alignment: .leading, spacing: 1) {
                Text("\(r.card): \(r.kind.label)")
                if let f = r.folder { Text(f).font(.caption.monospaced()).foregroundStyle(.secondary).textSelection(.enabled) }
              }
            }
          if reload {
            Toggle(isOn: Binding(get: { selected.contains(r.raw) }, set: { on in
              if on { selected.insert(r.raw) } else { selected.remove(r.raw) }
            })) { row }.toggleStyle(.checkbox)
          } else { row }
        }
      }
      .padding(10)
      .frame(maxWidth: .infinity, alignment: .leading)
      .background(.quaternary.opacity(0.5), in: RoundedRectangle(cornerRadius: 8))
      if let problem { Text(problem).foregroundStyle(.red).textSelection(.enabled) }
      HStack {
        Spacer()
        Button("許可しない") { answer(false, []) }.keyboardShortcut(.cancelAction)
        Button("許可する") { answer(true, reload ? selected : Set(prompt.raw)) }.keyboardShortcut(.defaultAction)
      }
    }
    .padding(20)
    .frame(width: 440)
    .interactiveDismissDisabled()
  }
}
