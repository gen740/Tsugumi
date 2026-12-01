import SwiftUI
import TsugumiRPC

/// The Card window's Log: the latest invocation of this Card (the running one
/// while it runs), or the one opened from the execution history.
struct CardLogView: View {
  let session: ProjectSession
  @Bindable var model: CardEditorModel
  /// The newest run in this Card's history, when the Card is not running.
  @State private var latest: Tsugumi_RPC_RunSummaryT?
  @State private var loaded = false
  @State private var error: String?

  private var cardKey: CardKey { model.cardKey }
  /// The Card takes part in the run going on now.
  private var inActiveRun: Bool { session.runActive && session.cardStates[cardKey] != nil }

  private var shown: CardLogSelection? {
    if let s = model.logSelection { return s }
    if inActiveRun, let run = session.currentRunId { return CardLogSelection(runId: run, invocation: nil) }
    return latest?.status.runId.map { CardLogSelection(runId: $0, invocation: nil) }
  }

  var body: some View {
    VStack(spacing: 0) {
      HStack(spacing: 8) {
        Image(systemName: model.logSelection == nil ? (inActiveRun ? "play.circle" : "clock") : "pin")
          .foregroundStyle(.secondary)
        Text(caption).lineLimit(1).truncationMode(.middle)
        Spacer()
        if model.logSelection != nil {
          Button("最新の呼び出しに戻る") { model.logSelection = nil }
        }
        Button("実行履歴") { model.category = .executions }
      }
      .font(.callout).padding(.horizontal, 8).padding(.vertical, 6)
      Divider()
      if let shown {
        StageLogView(session: session, runId: shown.runId, card: path(cardKey), invocation: shown.invocation)
      } else if !loaded {
        ProgressView().frame(maxWidth: .infinity, maxHeight: .infinity)
      } else if let error {
        ContentUnavailableView("履歴を読み込めませんでした", systemImage: "exclamationmark.triangle", description: Text(error))
      } else {
        ContentUnavailableView("まだ実行していません", systemImage: "text.alignleft",
                               description: Text("この Card が実行されると、ここに段階ごとのログが出ます。実行中は出力をそのまま追います。"))
      }
    }
    .task(id: ExecutionHistoryRefresh(session: session, card: cardKey)) { await loadLatest() }
  }

  private var caption: String {
    if let s = model.logSelection {
      let inv = s.invocation.map { String(localized: "\($0) 回目") } ?? String(localized: "最後の呼び出し")
      return String(localized: "実行履歴から開いた呼び出し: \(runTime(s.runId)) · \(inv)")
    }
    if inActiveRun { return String(localized: "進行中の実行（最新の呼び出しを追います）") }
    if let latest { return String(localized: "最後の実行: \(formatMillis(latest.status.acceptedAt))") }
    return ""
  }

  private func runTime(_ id: String) -> String {
    if id == latest?.status.runId, let latest { return formatMillis(latest.status.acceptedAt) }
    if id == session.currentRunId, let s = session.runStatus { return formatMillis(s.acceptedAt) }
    return id
  }

  private func loadLatest() async {
    defer { if !Task.isCancelled { loaded = true } }
    guard let rpc = session.rpc else { error = String(localized: "実行環境に接続していません"); return }
    do {
      let page = try await rpc.history(card: path(cardKey), limit: 1)
      guard !Task.isCancelled else { return }
      latest = page.runs.first ?? nil
      error = nil
    } catch {
      guard !Task.isCancelled else { return }
      self.error = "\(error)"
    }
  }
}

struct DependenciesCategory: View {
  @Bindable var model: CardEditorModel
  @State private var showDependencies = false
  private var hasDefinition: Bool { model.files.contains { $0.hasSuffix("/default.nix") } }

  var body: some View {
    ScrollView {
      VStack(alignment: .leading, spacing: 14) {
        Text("この Card が使う SDK、nixpkgs の package、上流 Card の Nix exports は、Nix 定義（default.nix）で決まります。変えるときは default.nix を編集します。")
          .font(.callout).foregroundStyle(.secondary).fixedSize(horizontal: false, vertical: true)
        HStack {
          if hasDefinition {
            Button("default.nix を開く") { model.openDefinition() }
          } else if model.kind == .code {
            Text("default.nix がありません").foregroundStyle(.secondary)
          }
        }
        if model.session.kind(model.cardKey) == .code {
          DisclosureGroup("依存を表示", isExpanded: $showDependencies) {
            if showDependencies {
              CardDependencyView(model: model)
            }
          }
        }
      }
      .padding(12)
      .frame(maxWidth: .infinity, alignment: .leading)
    }
  }
}

enum CardDependencyInspection {
  struct Plan {
    let system: String
    let derivation: String
    let output: String
    /// Nil until the output is built.
    let paths: [String]?

    func matchingPaths(_ query: String) -> [String]? {
      paths.map { query.isEmpty ? $0 : $0.filter { $0.localizedCaseInsensitiveContains(query) } }
    }
  }

  case ready(Plan), unsupported(String), failed(String)

  static func load(_ request: () async throws -> Tsugumi_RPC_CardDependenciesResultT) async -> Self {
    do {
      let result = try await request()
      return .ready(Plan(system: result.system, derivation: result.derivation, output: result.output,
                         paths: result.built ? result.paths.compactMap { $0 } : nil))
    } catch let error as RPCFailure where error.kind == .unsupported {
      return .unsupported(error.localizedDescription)
    } catch {
      return .failed(error.localizedDescription)
    }
  }
}

private struct CardDependencyView: View {
  let model: CardEditorModel
  @State private var inspection: CardDependencyInspection?
  @State private var query = ""

  var body: some View {
    VStack(alignment: .leading, spacing: 8) {
      switch inspection {
      case nil: ProgressView().controlSize(.small)
      case .failed(let message): Text(message)
      case .unsupported(let reason):
        Text("この Card の依存を照会できません")
        Text(reason).foregroundStyle(.secondary).textSelection(.enabled)
      case .ready(let plan):
        LabeledContent("システム") { Text(verbatim: plan.system) }
        LabeledContent("Derivation パス") { Text(verbatim: plan.derivation) }
        LabeledContent("出力パス") { Text(verbatim: plan.output) }
        if let paths = plan.matchingPaths(query) {
          TextField("依存パスを検索", text: $query)
          if paths.isEmpty { Text("一致するパスがありません").foregroundStyle(.secondary) }
          LazyVStack(alignment: .leading, spacing: 4) {
            ForEach(paths, id: \.self) { path in
              HStack {
                Text(verbatim: path).font(.system(.callout, design: .monospaced))
                Spacer()
                Button {
                  NSPasteboard.general.clearContents()
                  NSPasteboard.general.setString(path, forType: .string)
                } label: {
                  Label("パスをコピー", systemImage: "doc.on.doc").labelStyle(.iconOnly)
                }
                .help("パスをコピー")
              }
            }
          }
        } else {
          Text("この Card はまだビルドされていません。ビルド後に依存一覧を表示できます。")
        }
      }
    }
    .textSelection(.enabled)
    .task {
      guard let rpc = model.session.rpc else {
        inspection = .failed(String(localized: "実行環境に接続していません"))
        return
      }
      let result = await CardDependencyInspection.load { try await rpc.cardDependencies(card: path(model.cardKey)) }
      if !Task.isCancelled { inspection = result }
    }
  }
}
