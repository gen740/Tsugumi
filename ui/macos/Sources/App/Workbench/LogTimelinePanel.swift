import AppKit
import SwiftUI
import TsugumiRPC

/// The timeline, logs and artifacts share a run selection. The terminal belongs to the project.
struct LogTimelinePanel: View {
  @Bindable var workspace: Workspace
  let session: ProjectSession
  let tab: WorkflowTab
  @State private var runs: [Tsugumi_RPC_RunSummaryT] = []
  private var runId: String? { workspace.logRunId }

  var body: some View {
    VStack(spacing: 0) {
      HStack(spacing: 8) {
        ForEach(BottomPanel.allCases) { panel in
          let selected = workspace.bottomPanel == panel
          Button {
            if panel == .artifacts, workspace.logCard == nil, tab.selection.count == 1 {
              workspace.logCard = tab.selection.first
              workspace.logInvocation = nil
              workspace.logStage = nil
            }
            workspace.bottomPanel = panel
          } label: {
            Image(systemName: panel.symbol).frame(width: 21, height: 17)
          }
          .buttonStyle(StatusButtonStyle(selected: selected))
          .accessibilityLabel(panel.title).help(panel.title)
          .accessibilityAddTraits(selected ? .isSelected : [])
          .guideTarget(panel == .log ? "logs" : panel.rawValue)
        }
        if workspace.bottomPanel != .terminal {
          Picker("実行", selection: Binding(get: { runId }, set: selectRun)) {
            if let runId, !runs.contains(where: { $0.status.runId == runId }) {
              Text("実行 ID \(runId)").tag(Optional(runId))
            } else if runs.isEmpty { Text("実行履歴なし").tag(String?.none) }
            ForEach(runs, id: \.status.runId) { r in
              Text("\(formatMillis(r.status.acceptedAt)) · \(r.status.state.label)").tag(Optional(r.status.runId))
            }
          }
          .frame(maxWidth: 320)
          if workspace.bottomPanel == .log || workspace.bottomPanel == .artifacts {
            Picker("Card", selection: Binding(get: { workspace.logCard }, set: {
              workspace.logInvocation = nil
              workspace.logStage = nil
              workspace.logCard = $0
            })) {
              Text(workspace.bottomPanel == .artifacts ? "Card を選択してください" : "全体").tag(CardKey?.none)
              ForEach(session.resolution.keys.sorted(), id: \.self) { k in Text(k).tag(Optional(k)) }
            }
            .frame(maxWidth: 240)
          }
        }
        Spacer()
        Button { workspace.showBottom = false } label: { Image(systemName: "xmark").font(.caption) }
          .buttonStyle(.borderless)
          .help(workspace.bottomPanel == .terminal ? String(localized: "パネルを隠します（ターミナルは開いたままで、実行中のコマンドは続きます）")
                                                : String(localized: "閉じる"))
      }
      .padding(6)
      Divider()
      switch workspace.bottomPanel {
      case .log:
        if let runId, let card = workspace.logCard {
          StageLogView(session: session, runId: runId, card: path(card), invocation: workspace.logInvocation, focus: workspace.logStage)
        } else if let runId {
          // The whole run: its own journal (Card logs are shown by stage).
          RunLogView(session: session, runId: runId)
        } else {
          ContentUnavailableView("実行履歴はありません", systemImage: "text.alignleft", description: Text("実行するとここにログが表示されます。"))
        }
      case .timeline:
        RunTimelineView(session: session, runId: runId, run: runs.first { $0.status.runId == runId }?.status, onSelect: { k, invocation in
          let scope = Array(path(k).dropLast())
          tab.enter(scope)
          tab.selection = [k]
          NotificationCenter.default.post(name: .canvasReveal, object: tab.id, userInfo: ["card": k])
          workspace.showLog(for: k, invocation: invocation, runId: runId)
        })
      case .artifacts:
        if let runId, let card = workspace.logCard {
          ArtifactFilesView(session: session, cardKey: card, runId: runId).id([runId, card])
        } else {
          ContentUnavailableView("Card を選択してください", systemImage: "shippingbox")
        }
      case .terminal:
        ProjectTerminalPanel(session: session)
      }
    }
    .task(id: session.lastFinished) { await loadRuns() }
    .onChange(of: session.runStatus?.runId) { _, id in
      if let id {
        selectRun(id)
        Task { await loadRuns() }
      }
    }
  }

  private func loadRuns() async {
    guard let rpc = session.rpc else { return }
    guard let page = try? await rpc.history(limit: 50), !Task.isCancelled else { return }
    runs = page.runs.compactMap { $0 }
    if runId == nil { selectRun(session.currentRunId ?? runs.first?.status.runId) }
  }

  private func selectRun(_ id: String?) {
    guard workspace.logRunId != id else { return }
    workspace.logInvocation = nil
    workspace.logStage = nil
    workspace.logRunId = id
  }
}

/// The run's own journal (what happened at each step of the run), read
/// incrementally with LogRange from where it stopped when LogAvailable
/// arrives. A Card's log is shown by stage (StageLogView).
struct RunLogView: View {
  let session: ProjectSession
  let runId: String
  @State private var reader = LogStreamReader(form: .journal)
  @State private var exportError: String?

  private var source: LogStreamReader.Source {
    LogStreamReader.Source(runId: runId, card: nil, invocation: nil, stream: .journal, live: false,
                           recordingRevision: session.recordingRevision)
  }

  var body: some View {
    VStack(alignment: .leading, spacing: 4) {
      HStack {
        Text("実行全体").font(.caption).foregroundStyle(.secondary)
        Spacer()
        Button("書き出す…") {
          let source = source
          Task {
            do { try await exportLog(session, [(String(localized: "実行全体"), source)], name: "\(runId)-journal.log") }
            catch { exportError = "\(error)" }
          }
        }
        .disabled(!reader.hasBytes)
      }
      .padding(.horizontal, 6)
      LogTextView(reader: reader, placeholder: emptyReason)
        .frame(maxWidth: .infinity, maxHeight: .infinity)
      if let limit = reader.truncatedAt {
        Text("ログはここで切り詰めました（上限 \(limit) バイト）").font(.caption.weight(.semibold)).padding(.horizontal, 6)
      }
      if let error = reader.error ?? exportError { Text(error).font(.caption).foregroundStyle(.red).padding(.horizontal, 6) }
    }
    .onChange(of: source, initial: true) { reader.show(source, form: .journal, session: session) }
    .onChange(of: session.connected) { reader.update() }
  }

  /// Why nothing is shown, so an empty pane is never ambiguous.
  private var emptyReason: String {
    if let error = reader.error { return String(localized: "ログを読み込めませんでした: ") + error }
    if !reader.loaded { return String(localized: "読み込んでいます…") }
    return String(localized: "記録された段階の出来事はありません。")
  }
}

/// Invocations of one run on a shared time axis, one row per Card, each bar
/// split into its stages. Drag over a time range to zoom into it, scroll
/// sideways to move along time, "All" to see the whole run again. Hover a bar
/// for its Card, invocation, stage and times; click it to show the Card.
struct RunTimelineView: View {
  let session: ProjectSession
  let runId: String?
  /// Status of the chosen run (past runs); the current run uses the session's.
  var run: Tsugumi_RPC_RunStatusT?
  /// The Card and invocation under a timeline bar or a checkpoint flag.
  let onSelect: (CardKey, UInt64?) -> Void
  @State private var entries: [CardKey: [TimelineEntry]] = [:]
  /// The checkpoints a past run reached; the current run's are the session's.
  @State private var reached: [Checkpoint] = []
  @State private var loading = false
  @State private var readError: String?
  /// Shown time range in ms from the start of the run (nil: the whole run).
  @State private var window: ClosedRange<Double>?
  @State private var dragFrom: CGFloat?
  @State private var dragTo: CGFloat?
  @State private var hoverPoint: CGPoint?

  private static let labelWidth: CGFloat = 170
  private static let rowHeight: CGFloat = 18

  var body: some View {
    let live = runId == session.currentRunId && session.runActive
    TimelineView(.animation(minimumInterval: 1.0 / 20, paused: !live)) { _ in
      timeline(live: live)
    }
    .task(id: live ? nil : runId) { window = nil; await load() }
    .task(id: runId) { await loadCheckpoints() }
  }

  private func timeline(live: Bool) -> some View {
    let list = live ? session.timeline : entries
    let rows = list.keys.sorted()
    // The axis starts when the run was accepted and ends when it ended (or
    // now, on the core's clock), like the elapsed time of the run control.
    let status = runId == session.currentRunId ? session.runStatus : run
    let now = session.coreNow()
    let start = status?.acceptedAt ?? list.values.joined().compactMap(\.startedAt).min() ?? 0
    let lastEnd = live ? now : list.values.joined().reduce(start) { max($0, $1.endedAt ?? $1.startedAt ?? start) }
    let end = max(start + 1, status?.endedAt ?? lastEnd, lastEnd)
    let total = Double(end - start)
    let shown = window ?? 0...total
    return Group {
      if let readError { Text(readError).foregroundStyle(.red) }
      else if list.isEmpty {
        if loading { ProgressView() } else {
          ContentUnavailableView("実行状況はありません", systemImage: "chart.bar.xaxis", description: Text("実行を選ぶか、実行してください。"))
        }
      } else {
        VStack(spacing: 0) {
          HStack(spacing: 8) {
            Text(formatDuration(shown.lowerBound / 1000)).font(.caption2.monospacedDigit()).foregroundStyle(.secondary)
              .frame(width: Self.labelWidth, alignment: .trailing)
            Spacer()

            Button("全体") { window = nil }.controlSize(.small).disabled(window == nil)
              .help("Run 全体（受付から終了まで \(formatDuration(total / 1000))）を表示")
            Text(formatDuration(shown.upperBound / 1000) + (live && window == nil ? String(localized: "（実行中）") : ""))
              .font(.caption2.monospacedDigit()).foregroundStyle(.secondary)
          }
          .padding(.horizontal, 8).padding(.vertical, 4)
          ScrollView(.vertical) {
            HStack(alignment: .top, spacing: 0) {
              VStack(alignment: .leading, spacing: 0) {
                ForEach(rows, id: \.self) { k in
                  let n = list[k]?.count ?? 0
                  HStack(spacing: 4) {
                    Text(session.displayPath(path(k))).lineLimit(1).truncationMode(.middle)
                    Spacer(minLength: 2)
                    if n > 1 { Text("×\(n)").foregroundStyle(.secondary).monospacedDigit() }
                  }
                  .font(.caption)
                  .frame(width: Self.labelWidth - 12, height: Self.rowHeight, alignment: .leading)
                  .padding(.leading, 8)
                  .help(k)
                  .onTapGesture { onSelect(k, nil) }
                }
              }
              GeometryReader { g in
                chart(list: list, rows: rows, start: start, live: live, now: now, shown: shown, total: total, width: g.size.width)
                  .overlay(alignment: .topLeading) {
                    flags(runId == session.currentRunId ? session.checkpoints : reached, start: start, shown: shown,
                          width: g.size.width, height: CGFloat(rows.count) * Self.rowHeight)
                  }
              }
              .frame(height: CGFloat(rows.count) * Self.rowHeight)
            }
          }
        }
      }
    }
  }

  /// A flag at the time each checkpoint was reached, labelled with its title;
  /// a click shows the checkpoint and that invocation's log.
  private func flags(_ points: [Checkpoint], start: Int64, shown: ClosedRange<Double>, width: CGFloat,
                     height: CGFloat) -> some View {
    let span = max(1, shown.upperBound - shown.lowerBound)
    return ZStack(alignment: .topLeading) {
      ForEach(points, id: \.self) { f in
        let fx = CGFloat((Double(f.reachedAt - start) - shown.lowerBound) / span) * width
        if fx >= 0, fx <= width {
          Button { onSelect(f.card, f.invocation) } label: {
            HStack(alignment: .top, spacing: 2) {
              Rectangle().fill(Color.accentColor).frame(width: 1.5, height: height)
              Label(f.title, systemImage: "flag.fill").labelStyle(.titleAndIcon).font(.caption2)
                .padding(.horizontal, 3).background(.background, in: RoundedRectangle(cornerRadius: 3))
            }
            .foregroundStyle(Color.accentColor)
          }
          .buttonStyle(.plain)
          .help([f.title, f.body].filter { !$0.isEmpty }.joined(separator: "\n"))
          .accessibilityLabel(String(localized: "チェックポイント \(f.title)"))
          .offset(x: fx)
        }
      }
    }
  }

  private func loadCheckpoints() async {
    reached = []
    guard let runId, runId != session.currentRunId, let rpc = session.rpc,
          let points = try? await rpc.checkpoints(runId: runId) else { return }
    reached = points.map { Checkpoint(run: runId, $0) }
  }

  private func chart(list: [CardKey: [TimelineEntry]], rows: [CardKey], start: Int64, live: Bool, now: Int64,
                     shown: ClosedRange<Double>, total: Double, width: CGFloat) -> some View {
    let span = max(1, shown.upperBound - shown.lowerBound)
    func x(_ t: Int64) -> CGFloat { CGFloat((Double(t - start) - shown.lowerBound) / span) * width }
    let hovered = hoverPoint.flatMap { p in hit(list, rows, p, now: live ? now : nil, x: x) }
    return ZStack(alignment: .topLeading) {
      Canvas { ctx, size in
        for (i, _) in rows.enumerated() where i % 2 == 1 {
          ctx.fill(Path(CGRect(x: 0, y: CGFloat(i) * Self.rowHeight, width: size.width, height: Self.rowHeight)),
                   with: .color(.secondary.opacity(0.06)))
        }
        for (row, card) in rows.enumerated() {
          let y = CGFloat(row) * Self.rowHeight + 3, h = Self.rowHeight - 6
          for e in list[card] ?? [] {
            guard let s = e.startedAt else { continue }
            let f = e.endedAt ?? (live ? now : s)
            let x0 = x(s), x1 = max(x0 + 2, x(f))
            guard x1 >= 0, x0 <= size.width else { continue }
            ctx.fill(Path(roundedRect: CGRect(x: x0, y: y, width: x1 - x0, height: h), cornerRadius: 2), with: .color(e.state.color.opacity(0.35)))
            // Stages inside the invocation, each in its own colour.
            for st in e.stages {
              guard let a = st.start else { continue }
              let b = st.end ?? (live ? now : a)
              let sx0 = x(a), sx1 = max(sx0 + 1, x(b))
              ctx.fill(Path(CGRect(x: sx0, y: y, width: sx1 - sx0, height: h)), with: .color(Self.color(st.stage).opacity(0.85)))
            }
          }
        }
        if let a = dragFrom, let b = dragTo {
          ctx.fill(Path(CGRect(x: min(a, b), y: 0, width: abs(b - a), height: size.height)), with: .color(Color.accentColor.opacity(0.18)))
        }
      }
      if let h = hovered, let p = hoverPoint {
        Text(description(h)).font(.caption).padding(6)
          .background(.regularMaterial, in: RoundedRectangle(cornerRadius: 6))
          .fixedSize()
          .offset(x: min(p.x + 12, max(0, width - 260)), y: p.y + 12)
          .allowsHitTesting(false)
      }
    }
    .contentShape(Rectangle())
    .onContinuousHover { phase in
      if case .active(let p) = phase { hoverPoint = p } else { hoverPoint = nil }
    }
    .gesture(DragGesture(minimumDistance: 4)
      .onChanged { v in dragFrom = v.startLocation.x; dragTo = v.location.x; hoverPoint = nil }
      .onEnded { v in
        let a = min(v.startLocation.x, v.location.x), b = max(v.startLocation.x, v.location.x)
        if b - a > 6 {
          let lo = shown.lowerBound + Double(a / width) * span, hi = shown.lowerBound + Double(b / width) * span
          window = max(0, lo)...max(lo + 1, hi)
        }
        dragFrom = nil
        dragTo = nil
      })
    .onTapGesture { if let h = hovered { onSelect(h.card, h.invocation) } }
    .overlay(HorizontalScrollCatcher { dx in
      // Sideways scroll moves along time (only when zoomed in).
      guard let w = window else { return }
      let shift = -Double(dx / max(width, 1)) * span
      let lo = min(max(0, w.lowerBound + shift), max(0, total - span))
      window = lo...(lo + span)
    })
  }

  private func hit(_ list: [CardKey: [TimelineEntry]], _ rows: [CardKey], _ p: CGPoint,
                   now: Int64?, x: (Int64) -> CGFloat) -> TimelineEntry? {
    let row = Int(p.y / Self.rowHeight)
    guard rows.indices.contains(row) else { return nil }
    return list[rows[row]]?.last { e in
      guard let s = e.startedAt else { return false }
      let x0 = x(s), x1 = max(x0 + 2, x(e.endedAt ?? now ?? s))
      return p.x >= x0 - 2 && p.x <= x1 + 2
    }
  }

  private func description(_ e: TimelineEntry) -> String {
    var lines = [String(localized: "\(session.displayName(e.card)) · 実行 #\(e.invocation) · \(e.state.label)")]
    if let s = e.startedAt, let f = e.endedAt { lines.append(String(localized: "全体 ") + formatDuration(Double(f - s) / 1000)) }
    for st in e.stages {
      if let a = st.start, let b = st.end { lines.append("\(st.stage.label): " + formatDuration(Double(b - a) / 1000)) }
    }
    return lines.joined(separator: "\n")
  }

  static func color(_ s: Stage) -> Color {
    switch s {
    case .prepare: return .indigo
    case .evaluate: return .cyan
    case .build: return .blue
    case .execute: return .green
    case .validate: return .mint
    case .save: return .teal
    default: return .gray
    }
  }

  /// A past run's invocations, read per Card with RunInvocations.
  private func load() async {
    // Keep the final live frame visible while the complete history loads.
    entries = runId == session.currentRunId && !session.runActive ? session.timeline : [:]
    readError = nil
    loading = false
    guard let runId, !(runId == session.currentRunId && session.runActive), let rpc = session.rpc else { return }
    loading = true
    defer { if !Task.isCancelled { loading = false } }
    do {
      var loaded: [CardKey: [TimelineEntry]] = [:]
      let latest = try await rpc.latestInvocations(runId: runId)
      for summary in latest.records.compactMap({ $0 }) {
        let card = summary.card.path
        var cursor: String?
        repeat {
          try Task.checkCancellation()
          let page = try await rpc.invocations(runId: runId, card: card, cursor: cursor)
          try Task.checkCancellation()
          loaded[key(card), default: []] += page.records.compactMap { $0 }.map { r in
            TimelineEntry(card: key(card), invocation: r.invocation ?? 0, state: r.state,
                          startedAt: r.startedAt, endedAt: r.endedAt, stages: TimelineEntry.stages(r.stages))
          }
          cursor = page.nextCursor
        } while cursor != nil
      }
      try Task.checkCancellation()
      entries = loaded
    } catch {
      if !Task.isCancelled { readError = error.localizedDescription }
    }
  }
}

/// Sideways two-finger (or shift + wheel) scroll, for the timeline.
struct HorizontalScrollCatcher: NSViewRepresentable {
  let onScroll: (CGFloat) -> Void
  func makeNSView(context: Context) -> NSView { V(onScroll) }
  func updateNSView(_ v: NSView, context: Context) { (v as? V)?.onScroll = onScroll }

  final class V: NSView {
    var onScroll: (CGFloat) -> Void
    init(_ f: @escaping (CGFloat) -> Void) { onScroll = f; super.init(frame: .zero) }
    required init?(coder: NSCoder) { fatalError() }
    override func hitTest(_ point: NSPoint) -> NSView? {
      // Only sideways scrolls; vertical ones scroll the rows, clicks pass through.
      guard let e = NSApp.currentEvent, e.type == .scrollWheel else { return nil }
      return abs(e.scrollingDeltaX) > abs(e.scrollingDeltaY) || e.modifierFlags.contains(.shift) ? self : nil
    }
    override func scrollWheel(with e: NSEvent) {
      onScroll(e.modifierFlags.contains(.shift) && e.scrollingDeltaX == 0 ? e.scrollingDeltaY : e.scrollingDeltaX)
    }
  }
}
