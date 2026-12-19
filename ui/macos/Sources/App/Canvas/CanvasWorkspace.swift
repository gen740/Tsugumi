import AppKit
import SwiftUI
import TsugumiRPC
import TsugumiViewPresentation

/// The canvas with its actions, notices and status bar.
struct CanvasWorkspace: View {
  @Bindable var workspace: Workspace
  let session: ProjectSession
  @Bindable var tab: WorkflowTab
  let showsCardViews: Bool
  @State private var bottomControlsHeight: CGFloat = 0
  @State private var topControlsHeight: CGFloat = 0

  @State private var tracedRun: String?
  @State private var highlights: [CardKey: InvocationTrace.Role] = [:]

  private func closeTrace() {
    tracedRun = nil
    highlights = [:]
  }

  var body: some View {
    HStack(spacing: 0) {
      canvas
      if let run = tracedRun, run == session.currentRunId, !session.runActive {
        InvocationTracePanel(session: session, run: run, selectedCard: tab.selection.count == 1 ? tab.selection.first : nil,
                             highlights: $highlights, log: { id in
          workspace.showLog(for: id.card, invocation: id.number, runId: run)
        }, close: closeTrace)
        .id(run)
      }
    }
    .onChange(of: session.currentRunId) { _, _ in closeTrace() }
    .onChange(of: session.runActive) { _, active in if active { closeTrace() } }
  }

  private var canvas: some View {
    // The canvas runs up to the window's top edge, under the title bar and the
    // top strip's capsules; the controls here stay in the area below them. The
    // strip's empty space moves the window (WindowDragArea over it), so the
    // canvas shows there but is not panned from there.
    ZStack {
      GraphCanvas(workspace: workspace, session: session, tab: tab, showsCardViews: showsCardViews,
                  topControlsHeight: topControlsHeight, bottomControlsHeight: bottomControlsHeight)
        .environment(\.invocationHighlights, highlights)
        .ignoresSafeArea(.container, edges: .top)
      Color.clear
        .overlay(alignment: .topTrailing) {
          VStack(alignment: .trailing, spacing: 8) {
            if let notice = session.notice {
              noticeBanner(notice) { session.notice = nil }
            }
            if let error = session.stopError {
              noticeBanner(.error(error))
            }
            HStack(spacing: 8) {
              if let run = session.currentRunId, !session.runActive {
                Button {
                  if tracedRun == nil { tracedRun = run } else { closeTrace() }
                } label: {
                  Label("呼び出しを追跡", systemImage: "point.3.connected.trianglepath.dotted")
                    .labelStyle(.iconOnly)
                }
                .help("呼び出しを追跡")
              }
              CanvasDraftControls(workspace: workspace, session: session, tab: tab).fixedSize()
              CanvasCommentControls(workspace: workspace, session: session, tab: tab).fixedSize()
            }
          }
          .padding(10)
        }
        // At narrow widths the status moves above the left controls.
        .overlay(alignment: .bottom) {
          CanvasBottomControls {
            viewControls.fixedSize()
          } status: {
            StatusBar(workspace: workspace, session: session, tab: tab)
          }
          .padding(10)
          .onGeometryChange(for: CGFloat.self) { $0.size.height } action: { bottomControlsHeight = $0 }
        }
    }
    // How far the window's top strip reaches over the canvas (0 under a tab bar).
    .onGeometryChange(for: CGFloat.self) { $0.safeAreaInsets.top } action: {
      topControlsHeight = $0 > 0 ? TopStrip.height(safeTop: $0) : 0
    }
  }

  private func noticeBanner(_ notice: WorkbenchNotice, dismiss: (() -> Void)? = nil) -> some View {
    HStack(alignment: .top, spacing: 8) {
      Label(notice.message, systemImage: notice.symbol)
        .foregroundStyle(notice.color)
        .lineLimit(3)
        .help(notice.message)
        .textSelection(.enabled)
      if let dismiss {
        Button(action: dismiss) { Image(systemName: "xmark") }
          .buttonStyle(.borderless)
          .accessibilityLabel("閉じる")
      }
    }
    .font(.caption)
    .padding(8)
    .background(.regularMaterial, in: RoundedRectangle(cornerRadius: 9))
    .frame(maxWidth: 420, alignment: .trailing)
  }

  private var viewControls: some View {
    let zoom = session.cameras[key(tab.scope)]?.zoom ?? 1
    return HStack(spacing: 2) {
      Text("\(Int((zoom * 100).rounded()))%").monospacedDigit().frame(minWidth: 42)
      Button { Task { await session.arrange(tab.scope) } } label: { Image(systemName: "rectangle.grid.2x2") }
        .help("整列（配置だけを変更）")
    }
    .buttonStyle(.borderless)
    .padding(.horizontal, 10).padding(.vertical, 5)
    .background(.regularMaterial, in: Capsule())
    .guideTarget("view", radius: 14)
  }
}

/// The project's title and where the canvas is (Card in Card), in one place.
struct CanvasBreadcrumbs: View {
  let session: ProjectSession
  @Bindable var tab: WorkflowTab

  var body: some View {
    HStack(spacing: 4) {
      if !(tab.scope.isEmpty && tab.back.isEmpty) {
        Button { goUp() } label: { Image(systemName: "chevron.backward") }
          .buttonStyle(.borderless)
          .help("戻る")
      }
      Button { tab.enter([]) } label: {
        // The whole name when it fits; cut in the middle only when it does not.
        ViewThatFits(in: .horizontal) {
          Text(session.scopeName([])).fontWeight(.semibold).fixedSize()
          Text(session.scopeName([])).fontWeight(.semibold).lineLimit(1).truncationMode(.middle)
            .frame(minWidth: 48)
          // No room for even part of a name: a mark, not a sliver of a letter.
          Text(verbatim: "…").fontWeight(.semibold).fixedSize()
        }
      }
        .buttonStyle(.plain)
        .help(session.identity.url.path)
      ForEach(Array(tab.scope.enumerated()), id: \.offset) { i, _ in
        Image(systemName: "chevron.right").font(.caption2).foregroundStyle(.secondary)
        Button { tab.enter(Array(tab.scope.prefix(i + 1))) } label: {
          Text(session.scopeName(Array(tab.scope.prefix(i + 1)))).lineLimit(1).truncationMode(.middle)
        }
        .buttonStyle(.link)
      }
    }
    .frame(maxWidth: 360, alignment: .leading)
    .fixedSize(horizontal: true, vertical: false)
    .font(.callout)
    .workbenchToolbarCapsule()
  }

  private func goUp() {
    if !tab.back.isEmpty { tab.goBack() } else if !tab.scope.isEmpty { tab.enter(Array(tab.scope.dropLast())) }
  }
}

extension View {
  func workbenchToolbarCapsule() -> some View {
    padding(.horizontal, 10).frame(height: TopStrip.capsuleHeight)
      .background(.regularMaterial, in: Capsule())
  }
}

/// The title and saved picture draw at the panel's actual screen size.
/// A live Card keeps its logical viewport as the canvas zooms.
/// One surface: a thin title line (dragging it moves the panel, a double
/// click shows the view in a window) over the view. It has no close button:
/// the Card's menu folds it away.
struct CanvasCardPanel: View {
  let presentation: CardViewPresentation
  let opening: CardViewOpening
  let size: CGSize
  let zoom: CGFloat
  let onPress: () -> Void
  let onDrag: (CGSize) -> Void
  let onRelease: (CGSize) -> Void
  var snapshot: NSImage? = nil

  var body: some View {
    VStack(spacing: 0) {
      HStack(spacing: 0) {
        Text(verbatim: "\(opening.card.joined(separator: "/")) / \(opening.name)")
          .lineLimit(1)
          .truncationMode(.middle)
          .padding(.leading, 8 * zoom)
          .frame(maxWidth: .infinity, maxHeight: .infinity, alignment: .leading)
          .overlay {
            if snapshot == nil {
              CardViewDragHandle(onPress: onPress, onDrag: onDrag, onRelease: onRelease,
                                 onDoubleClick: detach)
                .accessibilityHidden(true)
            }
          }
          .help("ドラッグで移動、ダブルクリックで別ウインドウに表示")
        Button(action: detach) {
          Image(systemName: "arrow.up.left.and.arrow.down.right")
            .frame(width: 26 * zoom, height: 20 * zoom)
            .contentShape(Rectangle())
        }
        .buttonStyle(.plain)
        .accessibilityLabel("別ウインドウで開く")
        .help("別ウインドウで開く")
      }
      .font(.system(size: NSFont.preferredFont(forTextStyle: .caption1).pointSize * zoom))
      .foregroundStyle(.secondary)
      .frame(height: 20 * zoom)
      if let snapshot {
        Image(nsImage: snapshot).resizable().scaledToFit()
          .frame(maxWidth: .infinity, maxHeight: .infinity)
      } else if presentation.isPicture(opening.id) {
        CardViewPanelContent(presentation: presentation, id: opening.id)
          .overlay { CardViewDragHandle(onDoubleClick: detach).accessibilityHidden(true) }
      } else {
        GeometryReader { geometry in
          CardViewPanelContent(presentation: presentation, id: opening.id)
            .frame(width: geometry.size.width / zoom, height: geometry.size.height / zoom)
            .scaleEffect(zoom, anchor: .topLeading)
        }
      }
    }
    .frame(width: size.width * zoom, height: size.height * zoom)
    .background(.regularMaterial)
    .clipShape(RoundedRectangle(cornerRadius: 9 * zoom))
    .overlay { RoundedRectangle(cornerRadius: 9 * zoom).strokeBorder(.secondary.opacity(0.25), lineWidth: zoom).allowsHitTesting(false) }
    .shadow(color: .black.opacity(0.22), radius: 12 * zoom, y: 4 * zoom)
  }

  private func detach() { presentation.detachPanel(opening.id) }
}

/// The title captures the mouse while moving. Window coordinates stay fixed
/// even though the title itself changes position during the drag.
private struct CardViewDragHandle: NSViewRepresentable {
  var onPress: (() -> Void)? = nil
  var onDrag: ((CGSize) -> Void)? = nil
  var onRelease: ((CGSize) -> Void)? = nil
  let onDoubleClick: () -> Void

  func makeNSView(context: Context) -> Handle { Handle() }

  func updateNSView(_ view: Handle, context: Context) {
    view.onPress = onPress
    view.onDrag = onDrag
    view.onRelease = onRelease
    view.onDoubleClick = onDoubleClick
  }

  final class Handle: NSView {
    var onPress: (() -> Void)?
    var onDrag: ((CGSize) -> Void)?
    var onRelease: ((CGSize) -> Void)?
    var onDoubleClick: (() -> Void)?
    private var origin: CGPoint?
    private var dragInProgress: ((CGSize) -> Void)?
    private var finishDrag: ((CGSize) -> Void)?

    override func acceptsFirstMouse(for event: NSEvent?) -> Bool { true }

    override func mouseDown(with event: NSEvent) {
      if event.clickCount == 2 {
        origin = nil
        onDoubleClick?()
        return
      }
      origin = event.locationInWindow
      dragInProgress = onDrag
      finishDrag = onRelease
      onPress?()
    }

    override func mouseDragged(with event: NSEvent) {
      if let origin { dragInProgress?(translation(from: origin, to: event.locationInWindow)) }
    }

    override func mouseUp(with event: NSEvent) {
      guard let origin else { return }
      self.origin = nil
      finishDrag?(translation(from: origin, to: event.locationInWindow))
      dragInProgress = nil
      finishDrag = nil
    }

    private func translation(from start: CGPoint, to end: CGPoint) -> CGSize {
      CGSize(width: end.x - start.x, height: start.y - end.y)
    }
  }
}

struct ChatToggle: View {
  let open: Bool
  let action: () -> Void
  @Environment(GuideStage.self) private var stage: GuideStage?
  @State private var guideFrame = CGRect.zero

  var body: some View {
    Button(action: action) { Image(systemName: "bubble.left.and.text.bubble.right") }
      .help(open ? "チャットを閉じる（\(AppPreferences.shared.shortcut(.toggleChat).label)）"
                 : "チャットを開く（\(AppPreferences.shared.shortcut(.toggleChat).label)）")
      .accessibilityLabel(open ? "チャットを閉じる" : "チャットを開く")
      .guideTarget("chat", radius: open ? 8 : TopStrip.capsuleHeight / 2)
      .onGeometryChange(for: CGRect.self) { $0.frame(in: .global) } action: { frame in
        guideFrame = frame
        stage?.corner = frame
      }
      .onDisappear { if stage?.corner == guideFrame { stage?.corner = .zero } }
  }
}

/// The run's state and its elapsed time. A run starts and stops from the start
/// Card's button and the Workflow menu (⌘R, ⌘.). Per-Card counts and details
/// are on the Cards, in the history and on the timeline (a share of finished
/// Cards says nothing about a run with loops, so there is no progress bar).
struct CanvasRunControl: View {
  let session: ProjectSession
  /// Shown as running: from the start, and for a moment after a quick run,
  /// so a short run reads as one step instead of a flicker.
  @State private var shownActive = false
  @State private var activeSince = Date.distantPast
  @State private var showsExperimentPlan = false

  var body: some View {
    let state = session.runStatus?.state ?? .idle
    let label = session.stopRequested ? String(localized: "停止を要求中")
      : (shownActive && !session.runActive ? Tsugumi_Data_RunState.running.label : state.label)
    HStack(spacing: 8) {
      HStack(spacing: 6) {
        if state == .preparing, let activity {
          Text(activity).lineLimit(1).truncationMode(.middle).frame(maxWidth: 220)
        }
        RunStateIndicator(active: shownActive, waiting: session.runActive && session.runOnlyWaits, state: state)
        SwiftUI.TimelineView(.periodic(from: .now, by: session.runActive ? 0.03 : 1)) { _ in
          Text(elapsed).monospacedDigit().foregroundStyle(.secondary).fixedSize()
        }
      }
      .help(label + (shownActive && !session.stopRequested ? activity.map { " · " + $0 } ?? "" : ""))
      .accessibilityElement(children: .combine)
      .accessibilityLabel(label)
      .accessibilityValue(elapsed)
      Button { session.reuseWorkflowOutputs.toggle() } label: {
        Group {
          if session.reuseWorkflowOutputs {
            Image(systemName: "flask.fill")
          } else {
            Path { path in
              for box in [CGRect(x: 1, y: 6, width: 4, height: 4),
                          CGRect(x: 11, y: 2, width: 4, height: 4),
                          CGRect(x: 11, y: 10, width: 4, height: 4)] {
                path.addRoundedRect(in: box, cornerSize: CGSize(width: 1, height: 1))
              }
              path.move(to: CGPoint(x: 5, y: 8))
              path.addLine(to: CGPoint(x: 8, y: 8))
              path.move(to: CGPoint(x: 11, y: 4))
              path.addLines([CGPoint(x: 8, y: 4), CGPoint(x: 8, y: 12), CGPoint(x: 11, y: 12)])
            }
            .stroke(lineWidth: 1.3)
          }
        }
        .frame(width: 16, height: 16)
        .foregroundStyle(session.reuseWorkflowOutputs ? .primary : .secondary)
        .frame(width: 24, height: 24)
        .contentShape(Rectangle())
      }
      .buttonStyle(.plain)
      .disabled(session.runActive)
      .accessibilityLabel("実験モード")
      .accessibilityAddTraits(session.reuseWorkflowOutputs ? .isSelected : [])
      .help(session.reuseWorkflowOutputs
        ? Text("実験モード：定義と入力が一致する Card の保存済み出力を使います。")
        : Text("通常モード：ワークフロー全体を実行します。"))
      if session.reuseWorkflowOutputs && !session.runActive {
        Button { showsExperimentPlan.toggle() } label: {
          Image(systemName: "list.bullet").frame(width: 24, height: 24)
        }
        .buttonStyle(.plain)
        .accessibilityLabel("実験の実行予定")
        .help("実験の実行予定")
        .popover(isPresented: $showsExperimentPlan) { ExperimentPlanView(session: session) }
      }
      // Saved while it runs: the run keeps the revision it started with.
      if session.runActive, let s = session.runStatus, let rev = s.rev, let executed = s.executionRev, executed != session.executionRev {
        Text("実行中の版: rev \(rev)（編集は次の実行に反映）").font(.caption).foregroundStyle(.secondary).fixedSize()
      }
    }
    .font(.callout)
    .workbenchToolbarCapsule()
    .task(id: state == .preparing ? session.currentRunId : nil) { [weak session] in
      // Before Nix determines the batch size there may be no invocation
      // to publish. Use live status without inventing a history record.
      guard let run = session?.currentRunId, let rpc = session?.rpc else { return }
      while session?.runStatus?.state == .preparing && session?.currentRunId == run {
        do { try await Task.sleep(for: .milliseconds(250)) } catch { return }
        guard let status = try? await rpc.runStatus(runId: run), !Task.isCancelled,
              let session, session.currentRunId == run, session.runStatus?.state == .preparing else { return }
        var live: [CardKey: Stage] = [:]
        for case let item? in status.active {
          let k = key(item.card.path)
          if let stage = Stage(phase: item.stage), [.prepare, .evaluate, .build].contains(stage),
             item.invocation > (session.cardStates[k]?.invocation ?? 0) {
            live[k] = stage
          }
        }
        if live != session.preparingCards { session.preparingCards = live }
      }
    }
    .onChange(of: session.runActive, initial: true) { _, active in
      if active {
        shownActive = true
        activeSince = Date()
      } else {
        let wait = max(0, 0.8 - Date().timeIntervalSince(activeSince))
        Task {
          try? await Task.sleep(for: .seconds(wait))
          if !session.runActive { shownActive = false }
        }
      }
    }
  }

  /// What the run is doing now: the stage of a running Card, or how many run.
  private var activity: String? {
    if let (k, stage) = session.preparingCards.first {
      return session.displayName(k) + " " + stage.progressLabel(code: true)
    }
    let running = session.cardStates.filter { [.running, .preparing].contains($0.value.state) }
    if running.count == 1, let (k, s) = running.first {
      return session.displayName(k) + " " + (s.stage?.progressLabel(code: session.kind(k) == .code, shown: session.stageProgress(k)?.current?.stage) ?? s.state.label)
    }
    if running.count > 1 { return String(localized: "\(running.count) 枚が実行中") }
    if session.runStatus?.state == .preparing { return String(localized: "実行環境を準備中") }
    return nil
  }

  /// Run time on the core's clock from acceptance: the same measure while
  /// it runs and once it ended (the timeline uses the same origin).
  private var elapsed: String {
    guard let s = session.runStatus, let start = s.acceptedAt ?? s.startedAt else { return formatDuration(0) }
    let end = s.endedAt ?? (session.runActive ? session.coreNow() : start)
    return formatDuration(Double(max(0, end - start)) / 1000)
  }
}

/// The run's indicator: the gear while it runs (still while it only waits),
/// the last run's state symbol otherwise.
struct RunStateIndicator: View {
  let active: Bool
  var waiting = false
  let state: Tsugumi_Data_RunState

  var body: some View {
    Group {
      if active {
        RunGear(size: 15, waiting: waiting)
      } else {
        Image(systemName: state.symbol).foregroundStyle(state.color)
      }
    }
    .frame(width: 15, height: 15)
    .accessibilityHidden(true)
  }
}

/// Shown when the current scope has Draft Cards: generate them with the chat.
/// Shown when Cards of the current scope have open comments: the selected ones
/// (or all of them) go to the chat.
struct CanvasCommentControls: View {
  @Environment(AppModel.self) private var model
  @Bindable var workspace: Workspace
  let session: ProjectSession
  let tab: WorkflowTab

  var body: some View {
    let cards = session.cardsWithOpenComments(in: tab.scope)
    if !cards.isEmpty {
      let chosen = cards.filter { tab.selection.contains($0) }
      let asked = chosen.isEmpty ? cards : chosen
      let count = asked.reduce(0) { $0 + session.changeRequests($1).count }
      Button {
        workspace.showChat = true
        model.chat(for: session).generateFromComments(scope: tab.scope, cards: asked)
      } label: { Label("コメントから生成（\(count)）", systemImage: "bubble.left") }
        .guideTarget("from_comments")
        .disabled(session.dirty || !session.connected || model.chat(for: session).busy)
        .help(session.dirty ? "先に変更を保存してください" :
                chosen.isEmpty ? "この階層の Card の未解決のコメントに従って、チャットで Card を書き換えます（コメントが求めれば Card を足します）。進捗はチャットに表示されます。"
                : "選択した Card の未解決のコメントに従って、チャットで Card を書き換えます（コメントが求めれば Card を足します）。進捗はチャットに表示されます。")
        .font(.callout)
        .padding(.horizontal, 10).padding(.vertical, 6)
        .background(.regularMaterial, in: Capsule())
    }
  }
}

struct CanvasDraftControls: View {
  @Environment(AppModel.self) private var model
  @Bindable var workspace: Workspace
  let session: ProjectSession
  let tab: WorkflowTab

  var body: some View {
    let drafts = session.cards(in: tab.scope).compactMap { $0["id"]?.string }.map { key(tab.scope + [$0]) }
      .filter { session.kind($0) == .draft }
    if !drafts.isEmpty {
      Button {
        workspace.showChat = true
        model.chat(for: session).generateDrafts(scope: tab.scope, cards: drafts)
      } label: { Label("Card を生成", systemImage: "wand.and.stars") }
        .guideTarget("generate")
        .disabled(session.dirty || !session.connected || session.runActive || model.chat(for: session).busy)
        .help(session.dirty ? "先に変更を保存してください（配線と Draft の内容を確定してから生成します）" :
                "この階層の Draft をチャットで実装します。進捗はチャットに表示されます。")
        .font(.callout)
        .padding(.horizontal, 10).padding(.vertical, 6)
        .background(.regularMaterial, in: Capsule())
    }
  }
}

/// A tooltip that names the shortcut of its action.
@MainActor func tip(_ text: String, _ action: ShortcutAction) -> String {
  "\(text)（\(AppPreferences.shared.shortcut(action).label)）"
}

/// Give the status the whole row when it no longer fits beside the view controls.
struct CanvasBottomControls<Controls: View, Status: View>: View {
  @ViewBuilder var controls: () -> Controls
  @ViewBuilder var status: () -> Status

  var body: some View {
    ViewThatFits(in: .horizontal) {
      HStack(alignment: .bottom, spacing: 8) {
        controls().fixedSize()
        Spacer(minLength: 0)
        status()
      }
      VStack(alignment: .leading, spacing: 8) {
        status().frame(maxWidth: .infinity, alignment: .trailing)
        controls().fixedSize()
      }
    }
  }
}

private struct ExperimentPlanView: View {
  let session: ProjectSession
  @State private var rows: [Tsugumi_RPC_CardReusePreviewT] = []
  @State private var message: String?
  @State private var loading = true

  var body: some View {
    VStack(alignment: .leading, spacing: 8) {
      Text("実験の実行予定").font(.headline)
      Text("各 Card の初回実行の見通しです。定義と入力が一致すれば保存済みの出力を使います。")
        .font(.caption).foregroundStyle(.secondary)
      if let message {
        Text(message)
      } else if loading {
        ProgressView().controlSize(.small)
      } else {
        ScrollView {
          VStack(alignment: .leading, spacing: 6) {
            ForEach(rows, id: \.card.path) { row in
              HStack {
                Text(session.displayPath(row.card.path))
                Spacer()
                Text(label(row.reason)).foregroundStyle(.secondary)
              }
            }
          }
        }
        .frame(height: min(320, CGFloat(rows.count) * 26))
      }
    }
    .padding().frame(width: 400)
    .task(id: "\(session.rev)/\(session.dirty)/\(session.inlineDraft != nil)/\(session.recordingRevision)") {
      loading = true
      message = nil
      do {
        guard !session.dirty, session.inlineDraft == nil else {
          message = String(localized: "変更を保存すると実行予定を確認できます。")
          return
        }
        guard let trigger = RunActions.rootTrigger(session) else {
          message = String(localized: "全体を実行するには最上位の Workflow に開始 Card（trigger）を置いてください。")
          return
        }
        guard let client = session.client else { throw RPCError.disconnected }
        let plan = try await client.experimentPlan(rev: session.rev, trigger: trigger)
        guard !Task.isCancelled else { return }
        rows = plan.experiment.compactMap { $0 }
        loading = false
      } catch {
        if !Task.isCancelled { message = error.localizedDescription }
      }
    }
  }

  private func label(_ reason: Tsugumi_RPC_ExperimentReuse) -> String {
    switch reason {
    case .candidate: return String(localized: "再利用候補")
    case .pendingUpstream: return String(localized: "上流の結果待ち")
    case .rerunRecordingOff: return String(localized: "再実行 · 保存オフ")
    case .rerunNoRecording: return String(localized: "再実行 · 記録なし")
    case .rerunSharedWorker: return String(localized: "再実行 · ワーカー共有")
    case .rerunPacked: return String(localized: "再実行 · 配布アプリ")
    @unknown default: return String(localized: "不明")
    }
  }
}
