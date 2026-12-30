import AppKit
import SwiftUI
import TsugumiLauncher
import TsugumiRPC

/// Keep sidebar preferences on the window, but remove the entire split on Home.
/// A collapsed navigation column can retain its last project and button actions.
struct WorkspaceSplit<Home: View>: View {
  @Bindable var workspace: Workspace
  let onSwitchProject: (() -> Void)?
  @ViewBuilder let home: () -> Home
  @State private var safeTop: CGFloat = 0
  @State private var sidebarWidth: CGFloat = 250

  var body: some View {
    if let session = workspace.session {
      HSplitView {
        if workspace.showSidebar, let tab = workspace.active {
          WorkbenchSidebar(workspace: workspace, session: session, tab: tab, onSwitchProject: onSwitchProject)
            .frame(minWidth: 200, idealWidth: sidebarWidth, maxWidth: 380)
            .onGeometryChange(for: CGFloat.self) { $0.size.width } action: { width in
              if (200...380).contains(width) { sidebarWidth = width }
            }
            .windowTopStrip(height: safeTop) { WindowDragArea() }
        }
        WorkflowTabs(workspace: workspace, session: session,
                     safeTop: $safeTop, onSwitchProject: onSwitchProject)
          .id(ObjectIdentifier(session))
      }
      .toolbar {
        ToolbarItem(placement: .navigation) { SidebarToggle(shown: $workspace.showSidebar) }
          .sharedBackgroundVisibility(.hidden)
      }
      .tsugumiLoading(EnvironmentOverlay.loading(session),
        onCancel: EnvironmentOverlay.canCancel(session) ? { session.stopEnvironment() } : nil)
    } else {
      home()
    }
  }
}

/// Tabs of one project (the root workflow and opened child workflows) and the
/// workbench of the active tab.
struct WorkflowTabs: View {
  @Bindable var workspace: Workspace
  let session: ProjectSession
  @State private var trustAnswered = false
  /// The window's top safe-area inset over the detail (title bar and toolbar).
  @Binding var safeTop: CGFloat
  @State private var windowID: ObjectIdentifier?
  @State private var isFullScreen = false
  let onSwitchProject: (() -> Void)?
  @Environment(\.guideWindow) private var guideWindow

  @ViewBuilder private var projectContent: some View {
    if EnvironmentOverlay.hasProblem(session) {
      // Nothing of the canvas stays behind the problem: it replaces the content.
      EnvironmentProblemView(session: session, onSwitchProject: onSwitchProject)
    } else {
      VStack(spacing: 0) {
        if workspace.tabs.count > 1 { tabBar }
        if let tab = workspace.active {
          Workbench(workspace: workspace, session: session, tab: tab, showsCardViews: onSwitchProject != nil)
            .id(tab.id)
            .onChange(of: tab.scope) { session.saveViewSoon(scope: tab.scope, selection: tab.selection) }
            .onChange(of: tab.selection) { session.saveViewSoon(scope: tab.scope, selection: tab.selection) }
        }
      }
      .overlay(alignment: .bottomTrailing) {
        if guideWindow != nil {
          GuideCorner(session: session, tab: workspace.active).padding(16)
        }
      }
    }
  }

  var body: some View {
    projectContent.frame(minWidth: 360)
      .onGeometryChange(for: CGFloat.self) { $0.safeAreaInsets.top } action: { safeTop = $0 }
      .workbenchTopStrip(safeTop: safeTop, isFullScreen: isFullScreen && showsWorkbench && workspace.active != nil) { topStrip }
      .toolbar { workbenchToolbar }
    // Answered once: saving the answer takes a moment, and the alert must not come back meanwhile.
    .alert("このプロジェクトを信頼しますか？", isPresented: Binding(get: { session.projectTrust == 0 && !trustAnswered }, set: { _ in })) {
      Button("信頼する") { trustAnswered = true; Task { await session.setProjectTrust(true) } }
      Button("信頼しない", role: .cancel) { trustAnswered = true; Task { await session.setProjectTrust(false) } }
    } message: {
      Text("信頼すると、MCP でこのプロジェクトの Skill を自動で参照してよいことを伝えます。使うかどうかは外部クライアントが決めます。")
    }
    .sheet(item: $workspace.handoff) { request in McpHandoffView(request: request, session: session) }
    .sheet(item: Binding(get: { workspace.handoff == nil ? session.mcp.permissionPrompt : nil }, set: { _ in })) { prompt in
      PermissionPromptView(prompt: prompt, problem: session.mcp.answerError) { allow, _ in
        Task { await session.mcp.answer(id: prompt.id, allow: allow) }
      }
      .disabled(session.mcp.answering)
    }
    // Tsugumi points into a Card in Card (or back at a root Card): the canvas shows that workflow.
    .onChange(of: GuideController.shared.scopeRequest) { _, s in
      // Only the window of the project being talked about (the next, of another, has nothing to show).
      guard guideWindow != nil, let s, let tab = workspace.active, GuideController.shared.flyerSession === session else { return }
      GuideController.shared.scopeRequest = nil
      if session.kind(key(s)) == .subgraph || s.isEmpty { tab.enter(s) }
    }
    .onChange(of: GuideController.shared.highlight) { _, h in
      guard guideWindow != nil, let h, let tab = workspace.active,
            !tab.scope.isEmpty, GuideController.shared.flyerSession === session else { return }
      // Run and stop are the root start Card's button.
      if h == "run" || h == "stop" { tab.enter([]); return }
      guard h.hasPrefix("card:"), !h.dropFirst(5).contains("/") else { return }
      let id = String(h.dropFirst(5))
      if session.instance(key(tab.scope + [id])) == nil, session.instance(key([id])) != nil { tab.enter([]) }
    }
    .focusedSceneValue(\.workspace, workspace)
    // Keep the window title for Mission Control and the Window menu.
    .navigationTitle(session.scopeName([]))
    .toolbar(removing: .title)
    .background(WindowReader { window in
      // Apply this after the split view installs the window's title-bar sections.
      DispatchQueue.main.async {
        windowID = ObjectIdentifier(window)
        isFullScreen = window.styleMask.contains(.fullScreen)
        window.titlebarAppearsTransparent = true
        window.titlebarSeparatorStyle = .none
      }
    })
    .onReceive(NotificationCenter.default.publisher(for: NSWindow.didEnterFullScreenNotification)
      .merge(with: NotificationCenter.default.publisher(for: NSWindow.didExitFullScreenNotification))) { note in
      guard let window = note.object as? NSWindow, ObjectIdentifier(window) == windowID else { return }
      isFullScreen = window.styleMask.contains(.fullScreen)
    }
    .toolbarBackgroundVisibility(.hidden, for: .windowToolbar)
  }

  private var showsWorkbench: Bool { !EnvironmentOverlay.hasProblem(session) }

  /// The project's name stays in the toolbar, where AppKit places it beside the
  /// traffic lights and the sidebar button; the flexible space after it leaves
  /// the rest of the strip to `topStrip`.
  @ToolbarContentBuilder private var workbenchToolbar: some ToolbarContent {
    if let tab = workspace.active, showsWorkbench {
      ToolbarItem {
        CanvasBreadcrumbs(workspace: workspace, session: session, tab: tab)
      }
      .sharedBackgroundVisibility(.hidden)
      ToolbarSpacer(.flexible)
    }
  }

  /// The top strip over the detail: its empty space moves the window, and the
  /// run and MCP controls float in it at `TopStrip`'s insets.
  private var topStrip: some View {
    ZStack {
      if !isFullScreen { WindowDragArea() }
      if workspace.active != nil, showsWorkbench {
        TopStripLayout() {
          CanvasRunControl(session: session) {
            if workspace.showBottom {
              workspace.showBottom = false
              return
            }
            let failed = session.cardStates.lazy.compactMap { $0.value.state == .failed ? $0.key : nil }.min()
            if failed != nil || session.runStatus?.state == .failed {
              workspace.showLog(for: failed, runId: session.currentRunId)
            } else {
              workspace.logCard = workspace.active.flatMap { $0.selection.count == 1 ? $0.selection.first : nil }
              workspace.logStage = nil
              workspace.logInvocation = nil
              workspace.logRunId = session.currentRunId
              workspace.togglePanel(.timeline)
            }
          }.fixedSize()
          Button { workspace.showMcpActivity.toggle() } label: {
            Image(systemName: session.mcp.problem == nil ? "list.bullet.rectangle" : "exclamationmark.triangle")
          }
          .buttonStyle(TopStripButtonStyle())
          .help(tip(String(localized: "MCP の操作履歴"), .toggleMcpActivity))
          .accessibilityLabel("MCP の操作履歴")
          .popover(isPresented: $workspace.showMcpActivity) { McpActivityView(activity: session.mcp) }
        }
      }
    }
  }

  private var tabBar: some View {
    ScrollView(.horizontal, showsIndicators: false) {
      HStack(spacing: 2) {
        ForEach(workspace.tabs) { t in
          let active = t.id == workspace.active?.id
          HStack(spacing: 6) {
            Image(systemName: t.scope.isEmpty ? "square.stack.3d.up.fill" : "square.stack.3d.up")
              .font(.caption)
            Text(session.scopeName(t.scope)).lineLimit(1)
            if workspace.tabs.count > 1 {
              Button { workspace.closeTab(t.id) } label: { Image(systemName: "xmark").font(.caption2) }
                .buttonStyle(.borderless)
                .help("タブを閉じる")
            }
          }
          .padding(.horizontal, 10).padding(.vertical, 5)
          .background(active ? Color.accentColor.opacity(0.18) : Color.clear, in: RoundedRectangle(cornerRadius: 6))
          .contentShape(Rectangle())
          .onTapGesture { workspace.activeTab = t.id }
          .accessibilityAddTraits(active ? [.isSelected, .isButton] : .isButton)
        }
      }
      .padding(.horizontal, 8).padding(.vertical, 4)
    }
    .background(.bar)
    .overlay(alignment: .bottom) { Divider() }
  }
}

/// Canvas and the status/log area of one tab.
struct Workbench: View {
  @Bindable var workspace: Workspace
  let session: ProjectSession
  @Bindable var tab: WorkflowTab
  let showsCardViews: Bool

  var body: some View {
    VStack(spacing: 0) {
      if workspace.showBottom {
        VSplitView {
          canvas
          LogTimelinePanel(workspace: workspace, session: session, tab: tab)
            .frame(minHeight: 140, idealHeight: 220)
        }
      } else {
        canvas
      }
    }
    .frame(minWidth: 360)
  }

  private var canvas: some View {
    CanvasWorkspace(workspace: workspace, session: session, tab: tab, showsCardViews: showsCardViews)
      .frame(minHeight: 240, maxHeight: .infinity)
  }
}

/// What the window shows instead of the workbench while the environment is
/// not usable: the loading screen while it starts and connects (`loading(_:)`),
/// the problem page when it stopped or failed (`hasProblem(_:)`).
@MainActor
enum EnvironmentOverlay {

  /// What the loading screen says while the environment starts or the project
  /// opens; nil once connected or when there is a problem to show instead.
  static func loading(_ session: ProjectSession) -> LoadingContent? {
    guard !session.connected else { return nil }
    let dirty = session.dirty
    switch session.environment {
    case .failed, .stopped, .invalidDocument, .missingRunSettings, .staleProjectState:
      return nil
    case .reconnecting:
      return LoadingContent(title: String(localized: "再接続中"), dirty: dirty)
    case .preparing(let s):
      return LoadingContent(title: s == .unspecified ? String(localized: "準備中") : stageText(s), fraction: s.fraction,
                            dirty: dirty, showsConsole: true)
    case .starting(let s):
      return LoadingContent(title: stageText(s), fraction: s.fraction,
                            dirty: dirty, showsConsole: true)
    case .ready:
      if session.connectionMessage != nil { return nil }
      return LoadingContent(title: String(localized: "読み込み中"), dirty: dirty)
    }
  }

  /// The problem to show when a start failed while the environment is still
  /// stopped or shows the window's own "starting" state. hostd refuses some
  /// starts before it changes the environment (for example, a project
  /// identity registered in another folder): no state event follows, so the
  /// loading screen would wait forever or the stopped page would hide the
  /// reason. nil while hostd is still starting the environment (its events
  /// carry it on) or once it has reported a failure of its own.
  static func refusedStart(_ environment: EnvironmentState, error: Error) -> EnvironmentState? {
    switch environment {
    case .starting, .preparing, .stopped: break
    default: return nil
    }
    if let launcher = error as? LauncherError, case .notReady = launcher { return nil }
    return .failed(message: String(describing: error), log: "",
                   recovery: String(localized: "原因を取り除いてから、再試行してください。"))
  }

  static func canCancel(_ session: ProjectSession) -> Bool {
    switch session.environment {
    case .preparing, .starting, .reconnecting: return !session.connected
    default: return false
    }
  }

  // Words for hostd's stages are presentation: each UI keeps its own text
  // rather than hostd sending it.
  static func stageText(_ stage: Tsugumi_Host_EnvironmentStage) -> String {
    switch stage {
    case .vmCheckingStore, .vmCheckingStoreUpgrade: return String(localized: "修復中")
    case .vmImage: return String(localized: "展開中")
    case .vmDisk, .vmStore, .vmNix, .vmNetwork: return String(localized: "準備中")
    case .connecting: return String(localized: "応答待ち")
    case .vmBoot, .vmSupervisor, .startingDaemon, .unspecified: return String(localized: "起動中")
    }
  }

  /// Whether the environment or the project cannot be used now (a problem
  /// is shown instead of the canvas).
  static func hasProblem(_ s: ProjectSession) -> Bool {
    guard !s.connected else { return false }
    switch s.environment {
    case .failed, .stopped, .invalidDocument, .missingRunSettings, .staleProjectState: return true
    case .ready: return s.connectionMessage != nil
    case .reconnecting, .preparing, .starting: return false
    }
  }
}

/// The page shown when the environment did not start (or stopped, or the
/// project could not be read): what happened, what to do, the actions, and
/// the log for the details. It replaces the canvas, on the window background.
struct EnvironmentProblemView: View {
  let session: ProjectSession
  var onSwitchProject: (() -> Void)?
  @State private var showLog = false
  @State private var copied = false

  private struct Problem {
    var symbol: String
    var color: Color
    var title: String
    var message: String
    var recovery: String?
    var log: String
    var canStop = true
    /// The last error line in the daemon log.
    var cause: String?
  }

  /// The last error line of tsugumid's log, without its time and level.
  static func cause(in log: String) -> String? {
    guard let line = log.split(separator: "\n").last(where: { $0.contains(" error ") }) else { return nil }
    if let r = line.range(of: " error ") { return String(line[r.upperBound...]).trimmingCharacters(in: .whitespaces) }
    return String(line)
  }

  static func startupFailureText(message: String, documentPath: String?, bundle: Bundle = .main)
    -> (message: String, recovery: String) {
    guard let path = documentPath else {
      return (message, String(localized: "ログを確認してから、再試行してください。", bundle: bundle))
    }
    let file = path.isEmpty
      ? String(localized: "このバージョンの Tsugumi では、このプロジェクトの文書を読み込めません。", bundle: bundle)
      : String(localized: "プロジェクト内の「\(path)」は、このバージョンの Tsugumi では無効です。", bundle: bundle)
    return ([file, message].filter { !$0.isEmpty }.joined(separator: "\n"),
            String(localized: "エラーメッセージで指摘された箇所を修正または削除してから、再試行してください。", bundle: bundle))
  }

  /// A tsugumi.json that leaves out run settings: which ones, and what the
  /// button that adds them does.
  static func missingRunSettingsText(path: String, settings: [String], bundle: Bundle = .main)
    -> (message: String, recovery: String) {
    let names = settings.joined(separator: ", ")
    return (String(localized: "プロジェクト内の「\(path)」に、実行の設定 \(names) が書かれていません。このバージョンの Tsugumi では必ず書く設定です。", bundle: bundle),
            String(localized: "「実行の設定を追加して開く」を押すと、新しいプロジェクトと同じ値をこのファイルに書き込んでから開きます。書き込んだ値はプロジェクトの設定で確かめ、変更できます。", bundle: bundle))
  }

  private var problem: Problem {
    switch session.environment {
    case .missingRunSettings(let path, let settings, _, let log):
      let text = Self.missingRunSettingsText(path: path, settings: settings)
      return Problem(symbol: "xmark.octagon.fill", color: .red, title: String(localized: "設定不足"),
                     message: text.message, recovery: text.recovery, log: log)
    case .staleProjectState(let log):
      return Problem(symbol: "archivebox", color: .orange, title: String(localized: "旧形式"),
                     message: session.environment.label, log: log)
    case .invalidDocument(let path, let message, let log):
      let text = Self.startupFailureText(message: message, documentPath: path)
      return Problem(symbol: "xmark.octagon.fill", color: .red, title: String(localized: "形式エラー"),
                     message: text.message, recovery: text.recovery, log: log)
    case .failed(let message, let log, let recovery):
      return Problem(symbol: "xmark.octagon.fill", color: .red, title: String(localized: "起動失敗"),
                     message: message, recovery: recovery ?? Self.startupFailureText(message: message, documentPath: nil).recovery,
                     log: log, cause: Self.cause(in: log))
    case .stopped:
      return Problem(symbol: "pause.circle.fill", color: .secondary, title: String(localized: "停止済み"),
                     message: "",
                     recovery: nil, log: "", canStop: false)
    default:
      if session.connectionFailed {
        return Problem(symbol: "exclamationmark.triangle.fill", color: .orange, title: String(localized: "接続失敗"),
                       message: session.connectionMessage ?? "",
                       recovery: String(localized: "再試行してください。"), log: "")
      }
      return Problem(symbol: "exclamationmark.triangle.fill", color: .orange, title: String(localized: "読み込み失敗"),
                     message: session.connectionMessage ?? "",
                     recovery: String(localized: "tsugumi.json などの書式が正しいかを確かめて、もう一度試してください。"), log: "")
    }
  }

  var body: some View {
    let p = problem
    ScrollView {
      VStack(alignment: .leading, spacing: 18) {
        HStack(alignment: .center, spacing: 14) {
          Image(systemName: p.symbol).font(.system(size: 34)).foregroundStyle(p.color)
          VStack(alignment: .leading, spacing: 3) {
            Text(p.title).font(.title2.bold())
            Text(session.scopeName([]) + " · " + session.identity.url.path)
              .font(.callout).foregroundStyle(.secondary).lineLimit(1).truncationMode(.middle)
          }
        }
        if !p.message.isEmpty || p.cause != nil || p.recovery != nil {
          DisclosureGroup("詳細") {
            VStack(alignment: .leading, spacing: 8) {
              if !p.message.isEmpty { Text(p.message) }
              if let cause = p.cause { Text(cause).font(.callout.monospaced()) }
              if let recovery = p.recovery { Text(recovery) }
            }
            .frame(maxWidth: .infinity, alignment: .leading)
            .textSelection(.enabled)
          }
        }
        if session.dirty {
          Label("保存できていない変更は保持しています（起動すると保存します）", systemImage: "pencil.circle")
            .font(.callout).foregroundStyle(.orange)
        }
        HStack(spacing: 10) {
          if case .staleProjectState = session.environment {
            Button("退避して開く") { session.start(action: .moveasideandopen) }
              .buttonStyle(.borderedProminent)
          } else if case .missingRunSettings = session.environment {
            Button("実行の設定を追加して開く") { session.start(action: .addrunsettingsandopen) }
              .buttonStyle(.borderedProminent)
            Button("再試行") { session.start() }
          } else {
            Button(p.canStop ? "再試行" : "起動") { session.start() }
              .buttonStyle(.borderedProminent).keyboardShortcut(.defaultAction)
          }
          if p.canStop {
            Button("環境を停止") { session.stopEnvironment() }
          }
          switch session.environment {
          case .invalidDocument, .missingRunSettings:
            Button("Finder で表示") { NSWorkspace.shared.activateFileViewerSelecting([session.identity.url]) }
          default: EmptyView()
          }
          OpenVMStartupLogButton()
          Spacer()
          if let onSwitchProject { Button("別のプロジェクトを開く…", action: onSwitchProject) }
        }
        if !p.log.isEmpty {
          DisclosureGroup(isExpanded: $showLog) {
            VStack(alignment: .trailing, spacing: 6) {
              ScrollView {
                Text(String(p.log.suffix(20000))).font(.caption.monospaced()).textSelection(.enabled)
                  .frame(maxWidth: .infinity, alignment: .leading).padding(8)
              }
              .frame(height: 220)
              .background(Color(nsColor: .textBackgroundColor), in: RoundedRectangle(cornerRadius: 7))
              .overlay(RoundedRectangle(cornerRadius: 7).strokeBorder(Color.secondary.opacity(0.3)))
              Button(copied ? "コピーしました" : "ログをコピー") {
                NSPasteboard.general.clearContents()
                NSPasteboard.general.setString(p.log, forType: .string)
                copied = true
              }
              .font(.caption)
            }
            .padding(.top, 6)
          } label: {
            Text("詳しいログ").font(.callout.weight(.semibold))
          }
        }
      }
      .padding(32)
      .frame(maxWidth: 680, alignment: .leading)
      .frame(maxWidth: .infinity)
    }
    .background(Color(nsColor: .windowBackgroundColor))
    .ignoresSafeArea(.container, edges: .top)
    .safeAreaPadding(.top, 30)
  }
}

/// Run entry points shared by the canvas control, menus and shortcuts.
@MainActor
enum RunActions {
  /// The whole document runs from its root trigger, whichever scope is shown.
  static func rootTrigger(_ s: ProjectSession) -> String? {
    s.cards(in: []).first { c in
      c["id"]?.string.map { s.kind(key([$0])) } == .trigger
    }?["id"]?.string
  }

  @discardableResult
  static func runAll(_ s: ProjectSession, reuseRecorded: Bool? = nil) -> Task<Void, Never>? {
    guard let id = rootTrigger(s) else {
      s.notice = .info(String(localized: "全体を実行するには最上位の Workflow に開始 Card（trigger）を置いてください。"))
      return nil
    }
    return Task.immediate {
      do { try await s.run(card: [id], propagate: true, reuseRecorded: reuseRecorded) } catch { s.notice = .error(error.localizedDescription) }
    }
  }

}

/// Human-readable run and Card states with an icon (never color alone).
extension Tsugumi_Data_RunState {
  var label: String {
    switch self {
    case .idle: return String(localized: "待機中")
    case .queued: return String(localized: "待機列")
    case .preparing: return String(localized: "準備中")
    case .running: return String(localized: "実行中")
    case .cancelling: return String(localized: "停止中")
    case .succeeded: return String(localized: "成功")
    case .failed: return String(localized: "失敗")
    case .cancelled: return String(localized: "停止済み")
    default: return String(localized: "未実行")
    }
  }

  var symbol: String {
    switch self {
    case .queued, .preparing: return "hourglass"
    case .running: return "play.circle.fill"
    case .cancelling: return "stop.circle"
    case .succeeded: return "checkmark.circle.fill"
    case .failed: return "xmark.circle.fill"
    case .cancelled: return "stop.circle.fill"
    default: return "circle"
    }
  }

  var color: Color {
    switch self {
    case .running, .preparing, .queued, .cancelling: return .orange
    case .succeeded: return .green
    case .failed: return .red
    case .cancelled: return .brown
    default: return .secondary
    }
  }
}

extension Tsugumi_Data_CardState {
  var label: String {
    switch self {
    case .notStarted: return String(localized: "未実行")
    case .waiting: return String(localized: "入力待ち")
    case .ready: return String(localized: "実行待ち")
    case .preparing: return String(localized: "準備中")
    case .running: return String(localized: "実行中")
    case .succeeded: return String(localized: "成功")
    case .failed: return String(localized: "失敗")
    case .skipped: return String(localized: "スキップ")
    case .blocked: return String(localized: "ブロック")
    case .cancelled: return String(localized: "停止済み")
    default: return String(localized: "不明")
    }
  }

  var symbol: String {
    switch self {
    case .waiting, .ready: return "hourglass"
    case .preparing: return "gearshape"
    case .running: return "play.circle.fill"
    case .succeeded: return "checkmark.circle.fill"
    case .failed: return "xmark.circle.fill"
    case .skipped: return "arrow.uturn.right.circle"
    case .blocked: return "nosign"
    case .cancelled: return "stop.circle.fill"
    default: return "circle.dotted"
    }
  }

  var color: Color {
    switch self {
    case .running, .preparing, .waiting, .ready: return .orange
    // Succeeded, failed and blocked in the stage colours (StagePalette).
    case .succeeded: return StagePalette.done
    case .failed, .blocked: return StagePalette.failed
    case .skipped: return .secondary
    case .cancelled: return .brown
    default: return .secondary
    }
  }
}

func formatMillis(_ ms: Int64?) -> String {
  guard let ms else { return "" }
  return Date(timeIntervalSince1970: Double(ms) / 1000).formatted(date: .abbreviated, time: .standard)
}

func formatDuration(_ seconds: Double) -> String {
  // One form everywhere (run, stages, timeline, history): hh:mm:ss.xx.
  let cs = Int((max(0, seconds) * 100).rounded(.down))
  return String(format: "%02d:%02d:%02d.%02d", cs / 360_000, cs / 6000 % 60, cs / 100 % 60, cs % 100)
}
