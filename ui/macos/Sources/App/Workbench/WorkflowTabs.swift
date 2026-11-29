import AppKit
import SwiftUI
import TsugumiLauncher
import TsugumiRPC

/// Tabs of one project (the root workflow and opened child workflows) and the
/// workbench of the active tab.
struct WorkflowTabs: View {
  @Environment(AppModel.self) private var model
  @Bindable var workspace: Workspace
  @AppStorage("chat.width") private var chatWidth = 480.0
  let session: ProjectSession
  @State private var trustAnswered = false
  @State private var showChatList = false
  /// The window's top safe-area inset over the detail (title bar and toolbar).
  @State private var safeTop: CGFloat = 0
  let onSwitchProject: (() -> Void)?
  @Environment(\.guideWindow) private var guideWindow
  @Environment(\.controlActiveState) private var activeState

  /// What changes in the project that a demo tour follows.
  private var runKey: String {
    "\(session.connected)|\(session.currentRunId ?? "")|\(session.runStatus.map { String(describing: $0.state) } ?? "")"
  }

  @ViewBuilder private var projectContent: some View {
    if let issue = session.staleHostState {
      StateFormatRecoveryView(path: issue.path) {
        try await CoreHostClient.shared.moveStateAside(issue)
        session.start()
      }
      .id(issue.path)
    } else if EnvironmentOverlay.hasProblem(session) {
      // Nothing of the canvas stays behind the problem: it replaces the content.
      EnvironmentProblemView(session: session, onSwitchProject: onSwitchProject)
    } else {
      ChatSplit(width: chatWidth) {
        VStack(spacing: 0) {
          if workspace.tabs.count > 1 { tabBar }
          if let tab = workspace.active {
            Workbench(workspace: workspace, session: session, tab: tab, showsCardViews: onSwitchProject != nil)
              .id(tab.id)
              .focusedSceneValue(\.workflowTab, tab)
              .onChange(of: tab.scope) { session.saveViewSoon(scope: tab.scope, selection: tab.selection) }
              .onChange(of: tab.selection) { session.saveViewSoon(scope: tab.scope, selection: tab.selection) }
          }
        }
        if workspace.showChat {
          ChatColumn(width: $chatWidth) {
            ChatPanel(session: session, chat: model.chat(for: session), detached: false, tab: workspace.active,
                      shown: workspace.showChat, showList: $showChatList)
          }
        }
      }
    }
  }

  var body: some View {
    // Sidebar, title and toolbar come from the split view so they never overlap,
    // whatever the window size, sidebar width or project name.
    NavigationSplitView(columnVisibility: $workspace.columns) {
      if let tab = workspace.active {
        WorkbenchSidebar(workspace: workspace, session: session, tab: tab, onSwitchProject: onSwitchProject)
          .navigationSplitViewColumnWidth(min: 200, ideal: 250, max: 380)
          .windowTopStrip(height: safeTop) { WindowDragArea() }
          // Where the split view's own button was: at the sidebar's end, and
          // beside the window's buttons while the sidebar is hidden.
          .toolbar(removing: .sidebarToggle)
          .toolbar {
            ToolbarSpacer(.flexible)
            ToolbarItem { SidebarToggle(columns: $workspace.columns) }
              .sharedBackgroundVisibility(.hidden)
          }
      }
    } detail: {
      projectContent.frame(minWidth: 360)
        .onGeometryChange(for: CGFloat.self) { $0.safeAreaInsets.top } action: { safeTop = $0 }
        .windowTopStrip(height: TopStrip.height(safeTop: safeTop)) { topStrip }
        .toolbar { workbenchToolbar }
    }
    .tsugumiLoading(EnvironmentOverlay.loading(session), onCancel: EnvironmentOverlay.canCancel(session)
      ? { session.stopEnvironment() } : nil)
    // Answered once: saving the answer takes a moment, and the alert must not come back meanwhile.
    .alert("このプロジェクトを信頼しますか？", isPresented: Binding(get: { session.projectTrust == 0 && !trustAnswered }, set: { _ in })) {
      Button("信頼する") { trustAnswered = true; Task { await session.setProjectTrust(true) } }
      Button("信頼しない", role: .cancel) { trustAnswered = true; Task { await session.setProjectTrust(false) } }
    } message: {
      Text("信頼すると、このプロジェクトの Skill が自動で適用され、組み込み Skill を上書きできます。信頼しなくても、プロジェクトを開いて読むことや、名前を指定して Skill を使うことはできます。")
    }
    .sheet(item: Binding(get: { model.chat(for: session).permissionPrompt }, set: { _ in })) { prompt in
      PermissionPromptView(prompt: prompt) { allow, selected in
        model.chat(for: session).answerPermissions(id: prompt.id, allow: allow, selected: selected)
      }
    }
    // A demo tour: Tsugumi of this chat leads it, following the real runs.
    .onChange(of: runKey, initial: true) { if guideWindow != nil { GuideController.shared.observe(session, tab: workspace.active) } }
    .onChange(of: workspace.active?.id, initial: true) {
      if guideWindow != nil { GuideController.shared.setContext(.project, session: session, tab: workspace.active) }
    }
    // The window the user looks at now is the one a tapped choice is asked from.
    .onChange(of: activeState) {
      if guideWindow != nil, activeState == .key { GuideController.shared.setContext(.project, session: session, tab: workspace.active) }
    }
    .onAppear { if guideWindow != nil, GuideController.shared.touring(session) { workspace.showChat = true } }
    // Tsugumi points into a Card in Card (or back at a root Card): the canvas shows that workflow.
    .onChange(of: GuideController.shared.scopeRequest) { _, s in
      // Only the window of the project being talked about (the next, of another, has nothing to show).
      guard guideWindow != nil, let s, let tab = workspace.active, GuideController.shared.speakingChat?.session === session else { return }
      GuideController.shared.scopeRequest = nil
      if session.kind(key(s)) == .subgraph || s.isEmpty { tab.enter(s) }
    }
    .onChange(of: GuideController.shared.highlight) { _, h in
      guard guideWindow != nil, let h, let tab = workspace.active,
            !tab.scope.isEmpty, GuideController.shared.speakingChat?.session === session else { return }
      // Run and stop are the root start Card's button.
      if h == "run" || h == "stop" { tab.enter([]); return }
      guard h.hasPrefix("card:"), !h.dropFirst(5).contains("/") else { return }
      let id = String(h.dropFirst(5))
      if session.instance(key(tab.scope + [id])) == nil, session.instance(key([id])) != nil { tab.enter([]) }
    }
    .focusedSceneValue(\.projectSession, session)
    .focusedSceneValue(\.workspace, workspace)
    // Keep the window title for Mission Control and the Window menu.
    .navigationTitle(session.scopeName([]))
    .toolbar(removing: .title)
    .background(WindowReader { window in
      // Apply this after the split view installs the window's title-bar sections.
      DispatchQueue.main.async {
        window.titlebarAppearsTransparent = true
        window.titlebarSeparatorStyle = .none
      }
    })
    .toolbarBackgroundVisibility(.hidden, for: .windowToolbar)
  }

  private var showsWorkbench: Bool { session.staleHostState == nil && !EnvironmentOverlay.hasProblem(session) }

  /// The project's name stays in the toolbar, where AppKit places it beside the
  /// traffic lights and the sidebar button; the flexible space after it leaves
  /// the rest of the strip to `topStrip`.
  @ToolbarContentBuilder private var workbenchToolbar: some ToolbarContent {
    if let tab = workspace.active, showsWorkbench {
      ToolbarItem {
        CanvasBreadcrumbs(session: session, tab: tab)
      }
      .sharedBackgroundVisibility(.hidden)
      ToolbarSpacer(.flexible)
    }
  }

  /// The top strip over the detail: its empty space moves the window, and the
  /// run and chat capsules float in it at `TopStrip`'s insets.
  private var topStrip: some View {
    ZStack {
      WindowDragArea()
      if workspace.active != nil, showsWorkbench {
        TopStripLayout(chatWidth: chatWidth, chatOpen: workspace.showChat) {
          CanvasRunControl(session: session).fixedSize()
          if workspace.showChat {
            ChatHeader(chat: model.chat(for: session), showList: $showChatList, detached: false,
                       onClose: { workspace.showChat = false })
              .workbenchToolbarCapsule()
          } else {
            ChatToggle(open: false) { workspace.showChat = true }
              .buttonStyle(TopStripButtonStyle())
          }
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

/// Canvas and the status/log area of one tab (the sidebar and the chat
/// belong to the window's split view).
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

/// The workbench with the chat at its right. Not `.inspector`: on macOS 27.0 a
/// NavigationSplitView with an inspector can end the app with AppKit's "more
/// Update Constraints in Window passes than there are views" (it did on opening
/// a project on 27.0.1; https://developer.apple.com/forums/thread/836901). So
/// the window's split view only ever sees the workbench's size: the chat takes
/// its width from what is there and asks for nothing.
struct ChatSplit: Layout {
  static let minChat = 320.0, maxChat = 900.0, minWorkbench = 360.0
  var width: Double

  /// The chat's width in `available`: the workbench keeps its minimum.
  static func chatWidth(_ wanted: Double, in available: Double) -> Double {
    min(max(wanted, minChat), maxChat, max(0, available - minWorkbench))
  }

  func sizeThatFits(proposal: ProposedViewSize, subviews: Subviews, cache: inout ()) -> CGSize {
    subviews.first?.sizeThatFits(proposal) ?? .zero
  }

  func placeSubviews(in bounds: CGRect, proposal: ProposedViewSize, subviews: Subviews, cache: inout ()) {
    let chat = subviews.count > 1 ? Self.chatWidth(width, in: bounds.width) : 0
    subviews.first?.place(at: bounds.origin, proposal: ProposedViewSize(width: bounds.width - chat, height: bounds.height))
    if subviews.count > 1 {
      subviews[1].place(at: CGPoint(x: bounds.maxX - chat, y: bounds.minY), proposal: ProposedViewSize(width: chat, height: bounds.height))
    }
  }
}

/// The chat's column: its left edge is dragged to set the width.
private struct ChatColumn<Content: View>: View {
  @Binding var width: Double
  @ViewBuilder var content: Content
  @State private var shown = 0.0
  @State private var dragStart: Double?

  var body: some View {
    content
      .clipped()
      // The column reaches the window's top edge as the canvas beside it does:
      // its header floats in the top strip over the chat's own background.
      .background(alignment: .leading) {
        Color(nsColor: .windowBackgroundColor)
          .overlay(alignment: .leading) { Rectangle().fill(Color(nsColor: .separatorColor)).frame(width: 1) }
          .ignoresSafeArea(.container, edges: .top)
      }
      .onGeometryChange(for: Double.self) { $0.size.width } action: { shown = $0 }
      .overlay(alignment: .leading) {
        Color.clear
          .frame(width: 9)
          .overlay { Rectangle().fill(Color(nsColor: .separatorColor)).frame(width: 1) }
          .contentShape(Rectangle())
          .pointerStyle(.columnResize)
          .offset(x: -4)
          .gesture(DragGesture(minimumDistance: 1, coordinateSpace: .global)
            .onChanged { v in
              let start = dragStart ?? shown
              dragStart = start
              width = min(max((start - v.translation.width).rounded(), ChatSplit.minChat), ChatSplit.maxChat)
            }
            .onEnded { _ in dragStart = nil })
      }
  }
}

/// What the window shows instead of the workbench while the environment is
/// not usable: the loading card while it starts and connects (`loading(_:)`),
/// the problem page when it stopped or failed (`hasProblem(_:)`). A restart
/// for attached folders is neither: the window keeps the project and the chat,
/// and the status bar shows the restart.
@MainActor
enum EnvironmentOverlay {

  /// What the loading card says while the environment starts or the project
  /// opens; nil once connected or when there is a problem to show instead.
  static func loading(_ session: ProjectSession) -> LoadingContent? {
    guard !session.connected, !session.restartingEnvironment, session.staleHostState == nil else { return nil }
    let dirty = session.dirty
    switch session.environment {
    case .failed, .stopped, .incompatibleHistory, .invalidDocument:
      return nil
    case .reconnecting:
      return LoadingContent(title: String(localized: "再接続しています…"),
                            message: String(localized: "未保存の変更は保持しています。"), dirty: dirty)
    case .preparing(let s):
      return LoadingContent(title: String(localized: "初回の準備をしています"), message: stageText(s), fraction: stageFraction(s),
                            detail: s, dirty: dirty, showsConsole: true)
    case .starting(let s):
      return LoadingContent(title: String(localized: "起動しています"), message: stageText(s), fraction: stageFraction(s),
                            detail: s, dirty: dirty, showsConsole: true)
    case .ready:
      if session.connectionMessage != nil { return nil }
      return LoadingContent(title: String(localized: "プロジェクトを読み込んでいます…"), detail: "project snapshot", dirty: dirty)
    }
  }

  /// The problem to show when a start failed while the environment is still
  /// stopped or shows the window's own "starting" state. hostd refuses some
  /// starts before it changes the environment (for example, a project
  /// identity registered in another folder): no state event follows, so the
  /// loading card would wait forever or the stopped page would hide the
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

  // Words for hostd's stage names are presentation: each UI keeps its own text
  // rather than hostd sending it.
  /// The step in words; the internal name stays in the details line.
  static func stageText(_ raw: String) -> String {
    switch EnvironmentStage(rawValue: raw) {
    case .vmImage?: return String(localized: "VM イメージを展開しています")
    case .vmDisk?: return String(localized: "Nix store の保存領域を作っています")
    case .vmBoot?: return String(localized: "VM を起動しています")
    case .vmStore?: return String(localized: "Nix store の保存領域を開いています（初回は初期化）")
    case .vmNix?: return String(localized: "Nix を準備しています")
    case .vmCheckingStore?: return String(localized: "前回の VM が正常に停止しなかったため、Nix store を検査・修復しています")
    case .vmCheckingStoreUpgrade?: return String(localized: "Nix store の内容を検査・修復しています（初回と VM イメージの更新後）")
    case .vmNetwork?: return String(localized: "ネットワークを設定しています")
    case .vmSupervisor?: return String(localized: "実行環境の管理プロセスを起動しています")
    case .startingDaemon?: return String(localized: "このプロジェクトの tsugumid を起動しています")
    case .connecting?: return String(localized: "tsugumid の応答を待っています")
    case nil: return raw
    }
  }

  /// How far along the start is: the steps are known, so the branch grows.
  static func stageFraction(_ raw: String) -> Double? {
    guard let s = EnvironmentStage(rawValue: raw), let i = EnvironmentStage.allCases.firstIndex(of: s) else { return nil }
    return Double(i) / Double(EnvironmentStage.allCases.count)
  }

  /// Whether the environment or the project cannot be used now (a problem
  /// is shown instead of the canvas).
  static func hasProblem(_ s: ProjectSession) -> Bool {
    guard !s.connected, !s.restartingEnvironment else { return false }
    switch s.environment {
    case .failed, .stopped, .incompatibleHistory, .invalidDocument: return true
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

  private var problem: Problem {
    switch session.environment {
    case .incompatibleHistory(let issue):
      let error = LauncherError.incompatibleHistory(issue)
      return Problem(symbol: "clock.arrow.circlepath", color: .orange, title: String(localized: "実行履歴の形式が異なります"),
                     message: error.description, recovery: error.recovery, log: "")
    case .invalidDocument(let path, let message, let log):
      let text = Self.startupFailureText(message: message, documentPath: path)
      return Problem(symbol: "xmark.octagon.fill", color: .red, title: String(localized: "実行環境を起動できませんでした"),
                     message: text.message, recovery: text.recovery, log: log)
    case .failed(let message, let log, let recovery):
      return Problem(symbol: "xmark.octagon.fill", color: .red, title: String(localized: "実行環境を起動できませんでした"),
                     message: message, recovery: recovery ?? Self.startupFailureText(message: message, documentPath: nil).recovery,
                     log: log, cause: Self.cause(in: log))
    case .stopped:
      return Problem(symbol: "pause.circle.fill", color: .secondary, title: String(localized: "実行環境は停止しています"),
                     message: String(localized: "このプロジェクトの実行環境（tsugumid）は動いていません。起動すると編集と実行ができます。"),
                     recovery: nil, log: "", canStop: false)
    default:
      if session.connectionFailed {
        return Problem(symbol: "exclamationmark.triangle.fill", color: .orange, title: String(localized: "実行環境に接続できませんでした"),
                       message: session.connectionMessage ?? "",
                       recovery: String(localized: "再試行してください。"), log: "")
      }
      return Problem(symbol: "exclamationmark.triangle.fill", color: .orange, title: String(localized: "プロジェクトを読み込めませんでした"),
                     message: session.connectionMessage ?? "",
                     recovery: session.projectInUse
                       ? String(localized: "もう一方のウィンドウまたはタブでこのプロジェクトを閉じてから、再試行を押してください。")
                       : String(localized: "tsugumi.json などの書式が正しいかを確かめて、もう一度試してください。"), log: "")
    }
  }

  var body: some View {
    if case .incompatibleHistory(let issue) = session.environment, let path = issue.path {
      StateFormatRecoveryView(path: path) {
        try await session.environments.moveStateAside(session.identity, path: path)
        session.start()
      }
      .id(path)
    } else {
      problemView
    }
  }

  @ViewBuilder private var problemView: some View {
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
        if !p.message.isEmpty {
          section("何が起きたか") {
            VStack(alignment: .leading, spacing: 8) {
              Text(p.message).textSelection(.enabled).fixedSize(horizontal: false, vertical: true)
              if let c = p.cause {
                VStack(alignment: .leading, spacing: 3) {
                  Text("原因（ログより）").font(.caption).foregroundStyle(.secondary)
                  Text(c).font(.callout.monospaced()).textSelection(.enabled).fixedSize(horizontal: false, vertical: true)
                }
              }
            }
          }
        }
        if let r = p.recovery {
          section("どうすればよいか") {
            Text(r).textSelection(.enabled).fixedSize(horizontal: false, vertical: true)
          }
        }
        if session.dirty {
          Label("保存できていない変更は保持しています（起動すると保存します）", systemImage: "pencil.circle")
            .font(.callout).foregroundStyle(.orange)
        }
        HStack(spacing: 10) {
          Button(p.canStop ? "再試行" : "起動") { session.start() }
            .buttonStyle(.borderedProminent).keyboardShortcut(.defaultAction)
          if p.canStop {
            Button("環境を停止") { session.stopEnvironment() }
          }
          if case .invalidDocument = session.environment {
            Button("Finder で表示") { NSWorkspace.shared.activateFileViewerSelecting([session.identity.url]) }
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

  private func section(_ title: LocalizedStringKey, @ViewBuilder _ content: () -> some View) -> some View {
    VStack(alignment: .leading, spacing: 6) {
      Text(title).font(.callout.weight(.semibold)).foregroundStyle(.secondary)
      content()
    }
    .padding(14)
    .frame(maxWidth: .infinity, alignment: .leading)
    .background(Color.secondary.opacity(0.07), in: RoundedRectangle(cornerRadius: 10))
  }
}

/// Run entry points shared by the canvas control, menus and shortcuts.
@MainActor
enum RunActions {
  // RunRequest always names a Card; finding the root trigger is a UI convenience,
  // so each UI does it itself rather than hostd.
  /// The whole document runs from its root trigger, whichever scope is shown.
  static func runAll(_ s: ProjectSession, scope: [String]) {
    let trigger = s.cards(in: []).first { c in
      c["id"]?.string.map { s.kind(key([$0])) } == .trigger
    }
    guard let id = trigger?["id"]?.string else {
      s.notice = .info(String(localized: "全体を実行するには最上位の Workflow に開始 Card（trigger）を置いてください。Card を選んで個別に実行もできます。"))
      return
    }
    Task {
      if s.computationDirty { await s.save() }
      do { try await s.run(card: [id], propagate: true) } catch { s.notice = .error(error.localizedDescription) }
    }
  }

  static func run(_ s: ProjectSession, card: CardKey, propagate: Bool) {
    Task {
      if s.computationDirty { await s.save() }
      do { try await s.run(card: path(card), propagate: propagate) } catch { s.notice = .error(error.localizedDescription) }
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

struct StateFormatRecoveryView: View {
  let path: String
  let moveAside: () async throws -> Void
  @State private var confirming = false
  @State private var moving = false
  @State private var errorMessage: String?

  var body: some View {
    VStack(alignment: .leading, spacing: 12) {
      Label("状態データの形式が異なります", systemImage: "exclamationmark.triangle")
        .font(.title2.bold())
      Text("この状態データは別のバージョンの Tsugumi で書き込まれました。")
      Text(path).font(.callout.monospaced()).textSelection(.enabled)
      Text("元のファイルを別名で保存し、新しい状態データを作成します。")
      Button("別名で保存して再作成…") { confirming = true }
        .buttonStyle(.borderedProminent)
        .disabled(moving)
      if let errorMessage {
        Text(errorMessage).foregroundStyle(.red).textSelection(.enabled)
      }
    }
    .padding(24)
    .confirmationDialog("別名で保存して再作成しますか？", isPresented: $confirming, titleVisibility: .visible) {
      Button("別名で保存して再作成") {
        moving = true
        errorMessage = nil
        Task {
          defer { moving = false }
          do { try await moveAside() }
          catch { errorMessage = error.localizedDescription }
        }
      }
    } message: {
      Text(path)
    }
  }
}
