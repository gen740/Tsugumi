import SwiftUI
import TsugumiRPC

/// A run-scoped index. Only recorded input sources establish edges.
struct InvocationTrace {
  struct ID: Hashable {
    let card: CardKey
    let number: UInt64
  }

  struct Link: Hashable {
    let id: ID
    let port: String
  }

  enum Role: Int {
    case consumer, producer, focus
    var color: Color {
      switch self {
      case .focus: .orange
      case .producer: .blue
      case .consumer: .green
      }
    }
  }

  private(set) var inputs: [ID: [Link]] = [:]
  private(set) var outputs: [ID: [Link]] = [:]

  mutating func insert(_ id: ID, sources: [Link]) {
    guard inputs[id] == nil else { return }
    inputs[id] = sources
    for source in sources {
      outputs[source.id, default: []].append(Link(id: id, port: source.port))
    }
  }

  func highlights(_ focus: ID) -> [CardKey: Role] {
    var result: [CardKey: Role] = [:]
    func add(_ id: ID, _ role: Role) {
      var parts = path(id.card)
      while !parts.isEmpty {
        result[key(parts)] = role
        parts.removeLast()
      }
    }
    for link in outputs[focus] ?? [] { add(link.id, .consumer) }
    for link in inputs[focus] ?? [] { add(link.id, .producer) }
    add(focus, .focus)
    return result
  }
}

private struct TraceHighlightsKey: EnvironmentKey {
  static let defaultValue: [CardKey: InvocationTrace.Role] = [:]
}

extension EnvironmentValues {
  var invocationHighlights: [CardKey: InvocationTrace.Role] {
    get { self[TraceHighlightsKey.self] }
    set { self[TraceHighlightsKey.self] = newValue }
  }
}

struct InvocationTracePanel: View {
  typealias ID = InvocationTrace.ID
  let session: ProjectSession
  let run: String
  let selectedCard: CardKey?
  @Binding var highlights: [CardKey: InvocationTrace.Role]
  let log: (ID) -> Void
  let close: () -> Void

  private struct Row: Identifiable {
    let id: ID
    let label: String
    let state: String
  }
  @State private var rows: [Row] = []
  @State private var index = InvocationTrace()
  @State private var focus: ID?
  @State private var query = ""
  @State private var scanned = 0
  @State private var limit = 128
  @State private var missing = 0
  @State private var problem: String?
  @State private var loading = true

  var body: some View {
    VStack(alignment: .leading, spacing: 10) {
      HStack {
        Text("呼び出しを追跡").font(.headline)
        Text(verbatim: "#\(run)").foregroundStyle(.secondary)
        Spacer()
        Button(action: close) { Image(systemName: "xmark") }
          .buttonStyle(.plain).accessibilityLabel("閉じる")
      }
      if let problem {
        Text(problem).foregroundStyle(.red).textSelection(.enabled)
      }
      if loading { ProgressView().controlSize(.small) }
      if !rows.isEmpty {
        HStack {
          Text("接続の確認").font(.caption)
          Text(verbatim: "\(scanned) / \(rows.count)").monospacedDigit()
          Spacer()
          if !loading && scanned < rows.count && problem == nil {
            Button("続きを読み込む") { limit += 128 }.controlSize(.small)
          }
        }
        if scanned < rows.count || missing > 0 || problem != nil {
          Text("一部の接続は未確認です。").font(.caption).foregroundStyle(.secondary)
        }
      } else if !loading && problem == nil {
        Text("記録なし")
      }
      if let focus {
        Divider()
        HStack {
          item(focus).foregroundStyle(InvocationTrace.Role.focus.color)
          Spacer()
          Button { log(focus) } label: { Image(systemName: "text.alignleft") }.help("実行ログを開く")
        }
        if let row = rows.first(where: { $0.id == focus }), !row.label.isEmpty {
          Text(verbatim: row.label).font(.caption).textSelection(.enabled).lineLimit(2).help(row.label)
        }
        ScrollView {
          LazyVStack(alignment: .leading, spacing: 6) {
            links("入力元の呼び出し", index.inputs[focus] ?? [], .producer)
            links("出力先の呼び出し", index.outputs[focus] ?? [], .consumer)
          }
        }.frame(maxHeight: 190)
      }
      Divider()
      TextField("Card・ラベル・番号で検索", text: $query).textFieldStyle(.roundedBorder)
      List(rows.filter(matches)) { row in
        Button { select(row.id) } label: {
          VStack(alignment: .leading, spacing: 2) {
            item(row.id)
            HStack {
              Text(verbatim: row.label).lineLimit(1).help(row.label)
              Spacer()
              Text(row.state)
            }.font(.caption).foregroundStyle(.secondary)
          }.frame(maxWidth: .infinity, alignment: .leading).contentShape(Rectangle())
        }.buttonStyle(.plain)
          .listRowBackground(row.id == focus ? Color.orange.opacity(0.16) : Color.clear)
      }.listStyle(.plain)
    }
    .padding(12).frame(width: 310).background(.regularMaterial)
    .task(id: limit) { await load() }
    .onChange(of: selectedCard) { _, card in
      guard let card, let row = rows.first(where: { $0.id.card == card }) else { return }
      if focus?.card != card { select(row.id) }
    }
  }

  private func matches(_ row: Row) -> Bool {
    query.isEmpty || "\(row.id.card) #\(row.id.number) \(row.label) \(session.displayName(row.id.card))".localizedCaseInsensitiveContains(query)
  }

  private func item(_ id: ID) -> some View {
    HStack {
      Text(verbatim: session.displayName(id.card)).lineLimit(1).truncationMode(.middle).help(id.card)
      Text(verbatim: "#\(id.number)").monospacedDigit()
    }
  }

  private func links(_ title: LocalizedStringKey, _ values: [InvocationTrace.Link], _ role: InvocationTrace.Role) -> some View {
    Section {
      ForEach(Array(values.enumerated()), id: \.offset) { _, link in
        Button { select(link.id) } label: {
          HStack { item(link.id); Spacer(); Text(verbatim: link.port).font(.caption) }
            .contentShape(Rectangle())
        }.buttonStyle(.plain)
      }
    } header: {
      HStack { Text(title); Text(verbatim: "· \(values.count)") }.foregroundStyle(role.color).font(.callout.bold())
    }
  }

  private func select(_ id: ID) {
    focus = id
    highlights = index.highlights(id)
  }

  private func load() async {
    guard let rpc = session.rpc else {
      problem = String(localized: "実行環境に接続していません")
      loading = false
      return
    }
    loading = true
    defer { if !Task.isCancelled { loading = false } }
    do {
      if rows.isEmpty {
        let latest = try await rpc.latestInvocations(runId: run)
        var all: [Row] = []
        for summary in latest.records.compactMap({ $0 }) {
          let card = summary.card.path
          var cursor: String?
          repeat {
            try Task.checkCancellation()
            let page = try await rpc.invocations(runId: run, card: card, cursor: cursor)
            for case let entry? in page.records {
              guard let number = entry.invocation else { continue }
              all.append(Row(id: ID(card: key(card), number: number),
                             label: entry.implementationLabel ?? "", state: entry.state.label))
            }
            cursor = page.nextCursor
          } while cursor != nil
        }
        try Task.checkCancellation()
        if let selectedCard {
          all = all.filter { $0.id.card == selectedCard } + all.filter { $0.id.card != selectedCard }
        }
        rows = all
        if let first = all.first { select(first.id) }
      }
      // Avoid unbounded record requests for large sweeps.
      while scanned < min(limit, rows.count) {
        try Task.checkCancellation()
        let id = rows[scanned].id
        let result = try await rpc.record(runId: run, card: path(id.card), invocation: id.number)
        try Task.checkCancellation()
        if let record = result.record {
          let links = record.inputSources.compactMap { source -> InvocationTrace.Link? in
            guard let source, let n = source.invocation else { return nil }
            return .init(id: ID(card: key(source.card.path), number: n), port: source.port)
          }
          index.insert(id, sources: links)
        } else { missing += 1 }
        scanned += 1
        if let focus, focus == id || index.inputs[id]?.contains(where: { $0.id == focus }) == true {
          highlights = index.highlights(focus)
        }
      }
    } catch {
      if !Task.isCancelled { problem = error.localizedDescription }
    }
  }
}
