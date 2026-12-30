import AppKit
import SwiftUI
import TsugumiRPC
import UniformTypeIdentifiers

/// Refresh history on state transitions even when a build prints no log bytes.
struct ExecutionHistoryRefresh: Equatable {
  let runId: String?
  let state: Tsugumi_Data_RunState?
  let card: CardRunState?
  let connected: Bool
  let remoteHistoryRevision: Int
  let recordingRevision: Int

  @MainActor init(session: ProjectSession, card: CardKey) {
    runId = session.currentRunId
    state = session.runStatus?.state
    self.card = session.executionBatch(card)?.executionList == true ? nil : session.cardStates[card]
    connected = session.connected
    remoteHistoryRevision = session.remoteHistoryRevision
    recordingRevision = session.recordingRevision
  }
}

/// Keep an explicit historical selection; a newly opened view prefers the live run.
enum ExecutionHistorySelection {
  static func run(_ selected: String?, available: [String], active: String?) -> String? {
    if let selected, available.contains(selected) { return selected }
    if let active, available.contains(active) { return active }
    return available.first
  }
}

/// Runs of one Card (filter by success/failure) → invocations → what one
/// invocation was (information first) and what it took and gave. Its log is
/// in the Log category; its environment comes from the Card's definition
/// (Dependencies).
struct CardExecutionView: View {
  let session: ProjectSession
  let model: CardEditorModel
  private var cardKey: CardKey { model.cardKey }
  @State private var runs: [Tsugumi_RPC_RunSummaryT] = []
  @State private var filter = Filter.all
  @State private var runId: String?
  @State private var calls = HistoryInvocationSelection()
  @State private var batches: [Tsugumi_RPC_RunBatchT]?
  @State private var batchRevision = 0
  private var invocation: UInt64? { calls.number }
  @State private var record: Tsugumi_RPC_RecordResultT?
  @State private var recordError: String?
  @State private var error: String?
  @State private var loaded = false

  enum Filter: String, CaseIterable, Identifiable {
    case all, succeeded, failed
    var id: String { rawValue }
    var title: String { self == .all ? String(localized: "すべて") : (self == .succeeded ? String(localized: "成功") : String(localized: "失敗")) }
  }

  /// Loading, failed and empty are said plainly, never as an empty split view.
  var body: some View {
    Group {
      if !loaded {
        ProgressView("履歴を読み込んでいます…").frame(maxWidth: .infinity, maxHeight: .infinity)
      } else if runs.isEmpty, let error {
        ContentUnavailableView {
          Label("履歴を読み込めませんでした", systemImage: "exclamationmark.triangle")
        } description: { Text(error) } actions: { Button("再試行") { Task { await loadRuns() } } }
      } else if runs.isEmpty {
        ContentUnavailableView("まだ実行していません", systemImage: "clock",
                               description: Text("この Card が実行されると、ここに実行ごとの情報と入出力が残ります。"))
      } else {
        content
      }
    }
    .navigationTitle(session.displayName(cardKey))
    .task(id: ExecutionHistoryRefresh(session: session, card: cardKey)) {
      await loadRuns()
    }
    .task { await observeBatchHistory(session) { batchRevision = $0 } }
  }

  private struct DetailRefresh: Equatable {
    let runId: String?
    let invocation: UInt64?
    let execution: ExecutionHistoryRefresh
    var batchRevision = 0
  }

  private var content: some View {
    VStack(spacing: 0) {
      if session.runActive, let active = session.currentRunId {
        HStack {
          Label(runId == active ? "進行中の実行を表示しています" : "過去の実行を表示しています。別の実行が進行中です。",
                systemImage: runId == active ? "play.circle" : "clock.arrow.circlepath")
            .help(runId == active ? "進行中の実行を表示しています" : "過去の実行を表示しています。別の実行が進行中です。")
          Spacer()
          if runId != active, runs.contains(where: { $0.status.runId == active }) {
            Button("進行中の実行を表示") { filter = .all; selectRun(active) }.fixedSize()
          }
        }
        .font(.callout).lineLimit(1).padding(8).fixedSize(horizontal: false, vertical: true)
        Divider()
      }
      ExecutionHistoryPanes {
        VStack(spacing: 0) {
          Picker("", selection: $filter) { ForEach(Filter.allCases) { Text($0.title).tag($0) } }
            .pickerStyle(.segmented).labelsHidden().padding(6)
          List(selection: Binding(get: { runId }, set: pickRun)) {
            ForEach(filtered, id: \.status.runId) { r in
              if let id = r.status.runId {
                Button { pickRun(id) } label: {
                  ExecutionHistoryRunRow(run: r, target: session.displayPath(r.target.path))
                    .frame(maxWidth: .infinity, alignment: .leading)
                    .contentShape(Rectangle())
                }
                .buttonStyle(.plain)
                .listRowInsets(EdgeInsets(top: 2, leading: 8, bottom: 2, trailing: 8))
                .tag(id)
              }
            }
          }
          .listStyle(.plain)
          .overlay {
            if loaded && filtered.isEmpty {
              ContentUnavailableView(runs.isEmpty ? "実行履歴はありません" : "条件に合う実行はありません", systemImage: "clock")
            } else if !loaded { ProgressView() }
          }
        }
      } detail: {
        VStack(spacing: 0) {
          if runId == nil {
            ContentUnavailableView("実行を選んでください", systemImage: "list.bullet.rectangle")
          } else {
            ExecutionHistoryDetailHeader {
              if waitingForInvocation {
                Label("呼び出しの記録を待っています", systemImage: "clock")
                  .lineLimit(1).help("呼び出しの記録を待っています")
              } else {
                ExecutionHistoryInvocationPicker(calls: $calls)
                if let batch = selectedBatch, batch.executionList {
                  Text(verbatim: "×\(batch.invocationCount)").font(.caption.monospaced()).lineLimit(1)
                    .help("実行リストの要素数")
                }
              }
            } trailing: {
              if let runId {
                DeleteRunCategory(session: session, runId: runId)
                Button("ログ") { model.openLog(runId: runId, invocation: invocation) }
                  .disabled(record?.exists != true).help("この呼び出しのログを「ログ」で開きます")
              }
            }
            Divider()
            if calls.rejected {
              Text("1 から \(calls.count) までの整数を入力してください。")
                .font(.caption).foregroundStyle(.red)
            }
            if waitingForInvocation {
              Text("呼び出しが記録されると表示します。")
                .font(.callout).foregroundStyle(.secondary).lineLimit(1)
                .help("呼び出しが記録されると表示します。")
                .padding(10).frame(maxWidth: .infinity, maxHeight: .infinity, alignment: .topLeading)
            } else if let recordError {
              ContentUnavailableView("履歴を読み込めませんでした", systemImage: "exclamationmark.triangle",
                                     description: Text(recordError))
            } else if (batches != nil && calls.count == 0) || record?.exists == false {
              ContentUnavailableView("この実行では呼び出されていません", systemImage: "circle.dotted",
                                     description: Text("実行の対象に含まれなかったか、入力がそろう前に実行が終わりました。"))
            } else if record == nil {
              ProgressView().frame(maxWidth: .infinity, maxHeight: .infinity)
            } else {
              detailForm
            }
          }
          if let error { Text(error).font(.caption).foregroundStyle(.red).padding(6) }
        }
      }
      .frame(maxWidth: .infinity, maxHeight: .infinity)
    }
    .task(id: DetailRefresh(runId: runId, invocation: nil, execution: ExecutionHistoryRefresh(session: session, card: cardKey), batchRevision: batchRevision)) {
      await loadInvocations()
    }
    .task(id: DetailRefresh(runId: runId, invocation: invocation, execution: ExecutionHistoryRefresh(session: session, card: cardKey), batchRevision: batchRevision)) {
      await loadRecord()
    }
  }

  private var waitingForInvocation: Bool {
    session.runActive && runId == session.currentRunId && calls.count == 0 && record?.record == nil
  }

  private var selectedBatch: Tsugumi_RPC_RunBatchT? {
    if let id = record?.record?.summary.batchActivation {
      return batches?.first { $0.activation == id }
    }
    return batches?.last
  }

  private var filtered: [Tsugumi_RPC_RunSummaryT] {
    runs.filter { r in
      switch filter {
      case .all: return true
      case .succeeded: return r.status.state == .succeeded
      case .failed: return r.status.state == .failed || r.status.state == .cancelled
      }
    }
  }

  /// Not recorded is a setting of this Card, said as such: the section stays,
  /// greyed, instead of an empty one that looks lost.
  private var ioRecorded: Bool {
    !(record?.recordingDisabled == true || record?.record?.recordIo == false)
  }

  /// Information first, then inputs and outputs, in one scrolling form.
  @ViewBuilder private var detailForm: some View {
    if let r = record {
      Form {
        if let c = r.record?.checkpoint {
          Section("チェックポイント") {
            LabeledContent("届いた時刻", value: formatMillis(c.reachedAt))
            LabeledContent("タイトル", value: c.title)
            if !c.body.isEmpty { LabeledContent("本文") { Text(c.body).textSelection(.enabled) } }
            LabeledContent("音", value: CheckpointSounds.label(c.sound))
          }
        }
        infoSection(r)
        if !ioRecorded, r.record?.inputs.isEmpty != false, r.record?.outputs.isEmpty != false {
          Section {
            Label("この Card は入出力を記録しない設定です。値は残っていません。", systemImage: "nosign")
              .foregroundStyle(.secondary)
            Button("入出力の設定を開く") { model.category = .ports }
          } header: {
            Text("入出力（記録していません）").foregroundStyle(.tertiary)
          }
        } else if let rec = r.record {
          Section("入力") {
            if rec.inputs.isEmpty { Text("なし").foregroundStyle(.secondary) }
            ForEach(Array(rec.inputs.compactMap { $0 }.enumerated()), id: \.offset) { _, v in valueBox(v) }
          }
          Section("出力") {
            if rec.outputs.isEmpty { Text("なし").foregroundStyle(.secondary) }
            ForEach(Array(rec.outputs.compactMap { $0 }.enumerated()), id: \.offset) { _, v in valueBox(v) }
          }
        } else {
          Section("入出力") { Text("この呼び出しの記録はまだありません。").foregroundStyle(.secondary) }
        }
      }
      .formStyle(.grouped)
    } else {
      ProgressView().frame(maxWidth: .infinity, maxHeight: .infinity)
    }
  }

  private func valueBox(_ v: Tsugumi_Data_NamedValueT) -> some View {
    Text(describeValue(v))
      .font(.system(size: 11, design: .monospaced))
      .textSelection(.enabled)
      .frame(maxWidth: .infinity, alignment: .leading)
  }

  @ViewBuilder private func infoSection(_ r: Tsugumi_RPC_RecordResultT) -> some View {
    Section("情報") {
      LabeledContent("状態", value: r.status.state.label)
      if let mark = runMark(r.run.status) { LabeledContent("実行の種類", value: mark) }
      if let s = r.record?.summary {
        LabeledContent("呼び出し", value: invocationOrdinal(s, total: calls.count))
        if let index = s.batchIndex, let size = s.batchSize, size > 1 {
          LabeledContent("実行リスト", value: "\(index)/\(size)")
        }
        if let source = s.reusedRun, !source.isEmpty {
          LabeledContent("出力の再利用元", value: "Run \(source) · #\(s.reusedInvocation)")
        }
        if let label = s.implementationLabel, !label.isEmpty {
          LabeledContent("実装名", value: label)
        }
        LabeledContent("開始", value: formatMillis(s.startedAt))
        LabeledContent("終了", value: formatMillis(s.endedAt))
        if let d = s.durationMs { LabeledContent("所要時間", value: formatDuration(Double(d) / 1000)) }
        if let cpu = s.cpuMs { LabeledContent("CPU 時間", value: formatDuration(Double(cpu) / 1000)) }
        if let service = s.executionService, !service.isEmpty {
          LabeledContent("実行サービス", value: service == "local" ? String(localized: "プロジェクトの実行環境") : service)
        }
        if s.executionState != .unspecified { LabeledContent("実行サービスの状態", value: s.executionState.label) }
        if let service = s.executionService, !service.isEmpty, service != "local" {
          if r.run.status.failure?.kind == .interrupted {
            Text("Tsugumi の再起動により、この実行は中断されました。結果は回収されません。必要な Card を改めて実行してください。")
              .font(.caption).foregroundStyle(.secondary)
          }
        }
        // Card secret names handed to the process; their values are never recorded.
        let secrets = s.secrets.compactMap { $0 }
        if !secrets.isEmpty { LabeledContent("渡したシークレット", value: secrets.joined(separator: ", ")).textSelection(.enabled) }
        if !s.waitingInputs.isEmpty {
          LabeledContent("待っていた入力", value: s.waitingInputs.compactMap { $0?.port }.joined(separator: ", "))
        }
      }
      if let f = r.status.failure {
        if f.kind == .nixFailed {
          Text(f.plainText ?? "").textSelection(.enabled).foregroundStyle(.red)
          DisclosureGroup("詳細") {
            Text(f.diagnosticText ?? "").font(.caption).textSelection(.enabled)
          }
        } else {
          LabeledContent("失敗の種類", value: String(describing: f.kind))
          if let plain = f.plainText, plain != f.diagnosticText {
            Text(plain).textSelection(.enabled).foregroundStyle(.red)
            Text(f.diagnosticText ?? "").font(.caption).textSelection(.enabled).foregroundStyle(.secondary)
          } else {
            Text(f.diagnosticText ?? "").textSelection(.enabled).foregroundStyle(.red)
          }
        }
        let args = f.args.compactMap { $0 }
        if let source = args.first(where: { $0.key == "source" })?.value,
           let rawLine = args.first(where: { $0.key == "line" })?.value,
           let line = Int(rawLine), line > 0 {
          let cell = args.first(where: { $0.key == "cell" })?.value ?? source
          Button("\(cell) · \(source):\(line)") { model.openSource(source, line: line) }
        }
      }
      LabeledContent("この実行での集計", value: String(localized: "呼び出し \(r.aggregate.calls ?? 0) · 成功 \(r.aggregate.succeeded ?? 0) · 失敗 \(r.aggregate.failed ?? 0)"))
      if let srcs = r.record?.inputSources, !srcs.isEmpty {
        ForEach(Array(srcs.compactMap { $0 }.enumerated()), id: \.offset) { _, s in
          LabeledContent(String(localized: "入力元 \(s.port)"), value: "\(session.displayPath(s.card.path)) · \(String(localized: "\(s.invocation ?? 0) 回目"))")
        }
      }
      if r.orphaned == true { Text("この Card は文書から削除されています。").foregroundStyle(.secondary) }
    }
  }

  private func invocationOrdinal(_ s: Tsugumi_RPC_InvocationSummaryT, total: UInt64) -> String {
    let n = s.invocation ?? 0
    guard total > 1 else { return String(localized: "\(n) 回目（この実行で 1 回だけ）") }
    return String(localized: "\(n) 回目（この実行で \(total) 回）")
  }

  private func loadRuns() async {
    guard let rpc = session.rpc else { error = String(localized: "実行環境に接続していません"); loaded = true; return }
    do {
      let page = try await rpc.history(card: path(cardKey), limit: 100).runs.compactMap { $0 }
      guard !Task.isCancelled else { return }
      runs = page
      selectRun(ExecutionHistorySelection.run(runId ?? model.logSelection?.runId, available: runs.compactMap { $0.status.runId },
                                             active: session.runActive ? session.currentRunId : nil))
      error = nil
    } catch {
      guard !Task.isCancelled else { return }
      self.error = String(localized: "履歴を読み込めません: \(String(describing: error))")
    }
    loaded = true
  }

  /// A person chose the run: the views show the pictures it kept of them.
  private func pickRun(_ id: String?) {
    selectRun(id)
    model.logSelection = id.map { CardLogSelection(runId: $0, invocation: nil) }
    guard let id, !(session.runActive && id == session.currentRunId) else { return }
    Task { await session.showRunPictures(id) }
  }

  private func selectRun(_ id: String?) {
    guard runId != id else { return }
    runId = id
    calls = HistoryInvocationSelection()
    batches = nil
    record = nil
    recordError = nil
  }

  private func loadInvocations() async {
    guard let rpc = session.rpc, let selectedRun = runId else { return }
    do {
      let page = try await rpc.latestInvocations(runId: selectedRun)
      guard !Task.isCancelled, runId == selectedRun else { return }
      let latest = page.records.compactMap { $0 }.first { key($0.card.path) == cardKey }
      calls.update(latest: latest?.invocation ?? 0, record: record)
      batches = page.batches.compactMap { $0 }.filter { key($0.card.path) == cardKey }
    } catch {
      guard !Task.isCancelled, runId == selectedRun else { return }
      self.error = String(localized: "履歴を読み込めません: \(String(describing: error))")
    }
  }

  private func loadRecord() async {
    guard let rpc = session.rpc, let selectedRun = runId else { record = nil; return }
    guard let selectedInvocation = invocation else { record = nil; return }
    if selectedInvocation != record?.selectedInvocation { record = nil }
    do {
      let next = try await rpc.record(runId: selectedRun, card: path(cardKey), invocation: selectedInvocation)
      guard !Task.isCancelled, runId == selectedRun, invocation == selectedInvocation else { return }
      record = next
      if next.run.status.endedAt != nil { calls.update(latest: calls.count, record: next) }
      recordError = nil
    } catch {
      guard !Task.isCancelled, runId == selectedRun, invocation == selectedInvocation else { return }
      record = nil
      recordError = String(describing: error)
    }
  }
}

struct ExecutionHistoryRunRow: View {
  let run: Tsugumi_RPC_RunSummaryT
  let target: String

  var body: some View {
    HStack {
      Image(systemName: run.status.state.symbol)
        .foregroundStyle(run.status.state.color)
        .frame(width: 18)
      VStack(alignment: .leading) {
        if let id = run.status.runId {
          Text("実行 ID \(id)").font(.callout.monospacedDigit().weight(.medium)).lineLimit(1)
        }
        Text(formatMillis(run.status.acceptedAt)).font(.caption).foregroundStyle(.secondary).lineLimit(1)
        if let mark = runMark(run.status) { Text(mark).font(.caption).lineLimit(1) }
        Text("\(run.status.state.label) · 対象 \(target)")
          .font(.caption).foregroundStyle(.secondary).lineLimit(1).help(target)
      }
    }
  }
}

/// The Card sidebar consumes 161 pt; the remaining pane must also fit at 620 pt.
struct ExecutionHistoryPanes<Runs: View, Detail: View>: View {
  @ViewBuilder var runs: () -> Runs
  @ViewBuilder var detail: () -> Detail

  var body: some View {
    GeometryReader { geometry in
      if geometry.size.width >= 640 {
        HSplitView {
          runs().frame(minWidth: 220, idealWidth: 240, maxWidth: 280, maxHeight: .infinity)
          detail().frame(minWidth: 320, maxWidth: .infinity, maxHeight: .infinity)
        }
      } else {
        VStack(spacing: 0) {
          runs().frame(height: min(160, geometry.size.height * 0.35))
          Divider()
          detail().frame(maxWidth: .infinity, maxHeight: .infinity)
        }
      }
    }
  }
}

/// The invocation controls on one row, with room kept for the trailing actions.
struct ExecutionHistoryDetailHeader<InvocationControls: View, Trailing: View>: View {
  @ViewBuilder var invocationControls: () -> InvocationControls
  @ViewBuilder var trailing: () -> Trailing

  var body: some View {
    HStack(spacing: 6) {
      invocationControls()
      Spacer(minLength: 4)
      trailing()
    }
    .lineLimit(1)
    .padding(6).fixedSize(horizontal: false, vertical: true)
  }
}

/// Retained outputs of one Card: run/invocation → outputs → files → preview.
private struct DeleteRunCategory: View {
  let session: ProjectSession
  let runId: String
  private struct Selection {
    let runId: String
    let category: Tsugumi_RPC_RunRecordCategory
    let label: String
  }
  @State private var selection: Selection?
  @State private var confirming = false
  @State private var busy = false
  @State private var error: String?

  var body: some View {
    Menu("記録を削除…") {
      Button("標準出力と標準エラー") { prepare(.logs, String(localized: "標準出力と標準エラー")) }
      Button("値") { prepare(.values, String(localized: "値")) }
      Button("成果物") { prepare(.artifacts, String(localized: "成果物")) }
      Button("ビューの画像") { prepare(.views, String(localized: "ビューの画像")) }
    }
    .disabled(busy || session.runActive || !session.connected)
    .confirmationDialog(
      Text("実行 \(selection?.runId ?? "") の「\(selection?.label ?? "")」を削除しますか？"),
      isPresented: $confirming, titleVisibility: .visible, presenting: selection
    ) { selection in
      Button("削除", role: .destructive) {
        busy = true
        Task {
          defer { busy = false }
          do { try await session.deleteRunCategory(selection.runId, selection.category) }
          catch let failure { error = String(describing: failure) }
        }
      }
      Button("キャンセル", role: .cancel) {}
    } message: { selection in
      if selection.category == .artifacts {
        Text("この実行が作った成果物の中身を削除します。値に含まれる成果物の ID は利用できなくなります。元に戻せません。")
      }
    }
    if let error {
      Text("削除できませんでした: \(error)").font(.caption).foregroundStyle(.red).textSelection(.enabled)
    }
  }

  private func prepare(_ category: Tsugumi_RPC_RunRecordCategory, _ label: String) {
    error = nil
    selection = Selection(runId: runId, category: category, label: label)
    confirming = true
  }
}

struct CardArtifactsView: View {
  let session: ProjectSession
  let cardKey: CardKey
  var model: CardEditorModel? = nil

  @State private var runs: [String] = []
  @State private var currentRun: String?
  @State private var cursor: String?
  @State private var loaded = false
  @State private var loadingMore = false
  @State private var error: String?
  @State private var downloading = false
  @State private var downloadNotice: String?

  var body: some View {
    Group {
      if !loaded {
        ProgressView("Artifacts を読み込んでいます…")
      } else if runs.isEmpty {
        if let error {
          ContentUnavailableView {
            Label("Artifacts を読み込めませんでした", systemImage: "exclamationmark.triangle")
          } description: { Text(error) } actions: { Button("再試行") { Task { await loadRuns() } } }
        } else {
          ContentUnavailableView("この Card の Artifacts はありません", systemImage: "shippingbox")
        }
      } else {
        VStack(spacing: 0) {
          HStack {
            Picker("実行", selection: Binding(get: { currentRun }, set: { id in
              currentRun = id
              model?.logSelection = id.map { CardLogSelection(runId: $0, invocation: nil) }
            })) {
              ForEach(runs, id: \.self) { id in Text("実行 ID \(id)").tag(id) }
            }
            .fixedSize()
            if let cursor {
              Button("さらに表示") { Task { await loadRuns(after: cursor) } }.disabled(loadingMore)
            }
            Spacer()
            VStack(alignment: .trailing, spacing: 3) {
              Button {
                Task { await downloadAll() }
              } label: {
                Label("すべてダウンロード…", systemImage: "arrow.down.to.line")
              }
              .disabled(downloading || session.rpc == nil)
              Text("この Card のすべての実行")
                .font(.caption)
                .foregroundStyle(.secondary)
            }
          }
          .padding(8)
          Divider()
          if let currentRun {
            ArtifactFilesView(session: session, cardKey: cardKey, runId: currentRun).id(currentRun)
          }
          if downloading {
            Divider()
            ProgressView("成果物をまとめています…").controlSize(.small).padding(6)
          }
          if let error { Text(error).font(.caption).foregroundStyle(.red).padding(6) }
        }
      }
    }
    .frame(maxWidth: .infinity, maxHeight: .infinity)
    .navigationTitle(session.displayName(cardKey))
    .task(id: ExecutionHistoryRefresh(session: session, card: cardKey)) { await loadRuns() }
    .alert("成果物のダウンロード", isPresented: Binding(
      get: { downloadNotice != nil }, set: { if !$0 { downloadNotice = nil } }
    )) {
      Button("OK") {}
    } message: {
      if let downloadNotice { Text(verbatim: downloadNotice) }
    }
  }

  private func downloadAll() async {
    guard let rpc = session.rpc, !downloading else { return }
    downloading = true
    defer { downloading = false }

    let panel = NSSavePanel()
    panel.nameFieldStringValue = "artifacts.zip"
    panel.allowedContentTypes = [.zip]
    guard await panel.begin() == .OK, let destination = panel.url else { return }

    do {
      let result = try await ArtifactBulkDownload.save(rpc: rpc, card: path(cardKey), to: destination)
      if result.included == 0 {
        downloadNotice = String(localized: "ダウンロードできる成果物はありません。")
      } else if result.skipped > 0 {
        downloadNotice = String(localized: "ZIP を保存しました。破損した成果物 \(result.skipped) 件を除外しました。")
      }
    } catch {
      downloadNotice = String(localized: "成果物をダウンロードできませんでした。") + "\n" + error.localizedDescription
    }
  }

  private func loadRuns(after previous: String? = nil) async {
    guard let rpc = session.rpc else {
      error = String(localized: "実行環境に接続していません")
      loaded = true
      return
    }
    if previous != nil { loadingMore = true }
    defer { if previous != nil { loadingMore = false } }
    do {
      // Refresh the current results without discarding the loaded pages.
      let limit = UInt32(previous == nil ? min(500, max(50, runs.count)) : 50)
      let page = try await rpc.history(card: path(cardKey), artifactsOnly: true, cursor: previous, limit: limit)
      guard !Task.isCancelled, previous == nil || previous == cursor else { return }
      let ids = page.runs.compactMap { $0?.status.runId }
      runs = previous == nil ? ids : runs + ids.filter { !runs.contains($0) }
      cursor = page.nextCursor
      // An explicitly chosen run may have no artifacts. Never silently show another run's files.
      if let chosen = model?.logSelection?.runId, !runs.contains(chosen) { runs.insert(chosen, at: 0) }
      if currentRun.flatMap({ runs.contains($0) ? $0 : nil }) == nil { currentRun = model?.logSelection?.runId ?? runs.first }
      error = nil
    } catch {
      guard !Task.isCancelled else { return }
      self.error = String(describing: error)
    }
    loaded = true
  }
}

/// A browser of the host's sealed artifacts, with each file relative to its artifact.
struct ArtifactFilesView: View {
  let session: ProjectSession
  let cardKey: CardKey
  let runId: String

  @State private var artifacts: [Tsugumi_RPC_ArtifactInfoT] = []
  @State private var loaded = false
  @State private var error: String?
  @State private var search = ""
  @State private var selection: FileSelection?
  @State private var approved: FileSelection?
  @State private var brokenEvidence: EvidenceTarget?
  @State private var choice: BrokenArtifactChoice?
  @State private var exporting = false

  private struct FileSelection: Hashable {
    let artifactID: String
    let path: String
  }

  var body: some View {
    let selectedArtifact = artifacts.first { $0.artifactId == selection?.artifactID }
    let member = selectedArtifact?.members.compactMap { $0 }.first { $0.path == selection?.path }

    VStack(spacing: 0) {
      if !loaded {
        ProgressView().frame(maxWidth: .infinity, maxHeight: .infinity)
      } else if artifacts.isEmpty && error == nil {
        ContentUnavailableView("この実行の Artifacts にファイルはありません", systemImage: "shippingbox")
      } else {
        HSplitView {
          fileList.frame(minWidth: 210, idealWidth: 280)
          Group {
            if let selectedArtifact, let member, let selection {
              previewPane(selectedArtifact, member: member, selection: selection)
            } else {
              ContentUnavailableView("ファイルを選んでください", systemImage: "doc")
            }
          }
          .frame(minWidth: 260, maxWidth: .infinity, maxHeight: .infinity)
        }
      }
      if let error {
        Text(error).font(.caption).foregroundStyle(.red).textSelection(.enabled).padding(8)
      }
    }
    .sheet(item: $brokenEvidence) { EvidenceView(session: session, target: $0) }
    .brokenArtifactDialog($choice, session: session, onDeleted: { Task { await loadFiles() } },
                          onError: { error = $0.localizedDescription })
    .task(id: ExecutionHistoryRefresh(session: session, card: cardKey)) { await loadFiles() }
  }

  private var fileList: some View {
    let byCall = Dictionary(grouping: artifacts) { $0.invocation ?? 0 }
    let multipleCalls = artifacts.contains { ($0.invocationCount ?? 0) > 1 }

    return VStack(spacing: 0) {
      HStack {
        Image(systemName: "magnifyingglass").foregroundStyle(.secondary)
        TextField("ファイルを検索", text: $search)
          .textFieldStyle(.plain)
        if !search.isEmpty {
          Button { search = "" } label: { Image(systemName: "xmark.circle.fill") }
            .buttonStyle(.plain)
            .foregroundStyle(.secondary)
            .accessibilityLabel("検索をクリア")
        }
      }
      .padding(8)
      Divider()
      List(selection: $selection) {
        ForEach(byCall.keys.sorted(), id: \.self) { invocation in
          let entries = (byCall[invocation] ?? []).filter { search.isEmpty || !matchingMembers($0).isEmpty }
          if !entries.isEmpty && multipleCalls && invocation > 0 {
            Text("\(invocation) 回目")
              .font(.headline)
              .accessibilityAddTraits(.isHeader)
              .listRowSeparator(.hidden)
          }
          ForEach(entries, id: \.artifactId) { artifact in
            Section {
              let members = matchingMembers(artifact)
              if members.isEmpty {
                Text("ファイルはありません").foregroundStyle(.secondary)
              }
              ForEach(members, id: \.path) { member in
                fileRow(member)
                  .tag(FileSelection(artifactID: artifact.artifactId, path: member.path))
              }
            } header: {
              artifactHeading(artifact)
            }
          }
        }
      }
      .listStyle(.sidebar)
      .overlay {
        if !search.isEmpty && !artifacts.contains(where: { !matchingMembers($0).isEmpty }) {
          ContentUnavailableView.search(text: search)
        }
      }
    }
    .onChange(of: selection) { _, _ in approved = nil }
  }

  private func matchingMembers(_ artifact: Tsugumi_RPC_ArtifactInfoT) -> [Tsugumi_RPC_ArtifactMemberT] {
    artifact.members.compactMap { $0 }.filter { search.isEmpty || $0.path.localizedCaseInsensitiveContains(search) }
  }

  private func previewPane(_ artifact: Tsugumi_RPC_ArtifactInfoT, member: Tsugumi_RPC_ArtifactMemberT,
                           selection: FileSelection) -> some View {
    let openAnyway = approved == selection
    return VStack(spacing: 0) {
      HStack {
        VStack(alignment: .leading, spacing: 3) {
          Text(verbatim: (member.path as NSString).lastPathComponent)
            .font(.headline).lineLimit(1).truncationMode(.middle)
          Text(verbatim: member.path)
            .font(.caption).foregroundStyle(.secondary).lineLimit(1).truncationMode(.middle)
        }
        .help(member.path)
        Spacer()
        Button {
          if artifact.broken == true && !openAnyway {
            askToOpen(artifact, member: member.path)
          } else {
            Task { await download(artifact, member: member.path, openAnyway: openAnyway) }
          }
        } label: {
          Label("コピーを保存…", systemImage: "arrow.down.to.line")
        }
        .disabled(exporting)
      }
      .padding(10)
      Divider()
      if artifact.broken == true && !openAnyway {
        ContentUnavailableView {
          Label("壊れています", systemImage: "exclamationmark.triangle")
        } actions: {
          Button("開く") { askToPreview(artifact, selection: selection) }
        }
      } else if let rpc = session.rpc {
        ArtifactMemberPreview(rpc: rpc, artifact: artifact, member: member, openAnyway: openAnyway) {
          artifact.broken = true
          askToPreview(artifact, selection: selection)
        }
        .id(selection)
      }
    }
  }

  private func askToPreview(_ artifact: Tsugumi_RPC_ArtifactInfoT, selection: FileSelection) {
    choice = BrokenArtifactChoice(runId: artifact.runId) {
      guard self.selection == selection else { return }
      approved = selection
    }
  }

  private func artifactHeading(_ artifact: Tsugumi_RPC_ArtifactInfoT) -> some View {
    let outputs = artifact.outputs.compactMap { output in output.map { $0.port + $0.valuePath } }
    return HStack(spacing: 8) {
      if outputs.isEmpty {
        Text("対応する出力の記録なし")
      } else {
        Text(verbatim: outputs.joined(separator: ", ")).font(.body.monospaced())
      }
      if artifact.broken == true {
        Button { brokenEvidence = EvidenceTarget.parse("artifact:\(artifact.artifactId)") } label: {
          Label("壊れています", systemImage: "exclamationmark.triangle")
        }.buttonStyle(.borderless)
      }
      if let label = artifact.label {
        Text(verbatim: label).font(.caption.monospacedDigit()).foregroundStyle(.secondary)
      }
    }
    .help(artifact.relativeLocation ?? "")
  }

  private func fileRow(_ member: Tsugumi_RPC_ArtifactMemberT) -> some View {
    HStack(spacing: 8) {
      Image(systemName: ArtifactMemberPreview.icon(for: member.path))
        .foregroundStyle(.secondary)
        .frame(width: 16)
      Text(verbatim: member.path).lineLimit(1).truncationMode(.middle)
      Spacer(minLength: 6)
      Text(ByteCountFormatter.string(fromByteCount: Int64(clamping: member.sizeBytes ?? 0), countStyle: .file))
        .font(.caption).foregroundStyle(.secondary)
    }
    .help(member.path)
  }

  private func loadFiles() async {
    guard let rpc = session.rpc else {
      error = String(localized: "実行環境に接続していません")
      loaded = true
      return
    }
    do {
      let result = try await rpc.artifacts(runId: runId, card: path(cardKey))
        .sorted { ($0.invocation ?? 0) < ($1.invocation ?? 0) }
      guard !Task.isCancelled else { return }
      artifacts = result
      approved = nil
      if !result.contains(where: { artifact in
        artifact.artifactId == selection?.artifactID && artifact.members.contains { $0?.path == selection?.path }
      }) {
        let first = result.first(where: { $0.broken != true && $0.members.contains { $0 != nil } })
        selection = first.flatMap { artifact in
          artifact.members.compactMap { $0 }.first.map { FileSelection(artifactID: artifact.artifactId, path: $0.path) }
        }
      }
      error = nil
    } catch {
      guard !Task.isCancelled else { return }
      self.error = error.localizedDescription
    }
    loaded = true
  }

  private func askToOpen(_ artifact: Tsugumi_RPC_ArtifactInfoT, member: String) {
    choice = BrokenArtifactChoice(runId: artifact.runId) {
      Task { await download(artifact, member: member, openAnyway: true) }
    }
  }

  private func download(_ artifact: Tsugumi_RPC_ArtifactInfoT, member: String, openAnyway: Bool = false) async {
    guard let rpc = session.rpc, !exporting else { return }
    exporting = true
    defer { exporting = false }
    let panel = NSSavePanel()
    panel.nameFieldStringValue = (member as NSString).lastPathComponent
    guard await panel.begin() == .OK, let destination = panel.url else { return }
    do {
      try await rpc.readArtifact(id: artifact.artifactId, member: member, openAnyway: openAnyway).write(to: destination, options: .atomic)
    } catch let failure as RPCFailure where failure.kind == .integrityError && !openAnyway {
      await loadFiles()
      askToOpen(artifact, member: member)
    } catch { self.error = error.localizedDescription }
  }
}
