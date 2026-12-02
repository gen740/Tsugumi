import AppKit
import SwiftUI
import TsugumiLauncher

/// A main window: initial setup when the host needs it, then the project
/// chooser, then the workbench tabs of the project it shows. There can be
/// several, each with its own project (MainWindowRouting.swift).
struct MainWindow: View {
  @Environment(AppModel.self) private var model
  @State private var workspace = Workspace()

  @Environment(\.openWindow) private var openWindow
  @Environment(\.openSettings) private var openSettings

  var body: some View {
    Group {
      if model.setupNeeded {
        EnvironmentSetupView()
      } else if let s = workspace.session {
        WorkflowTabs(workspace: workspace, session: s, onSwitchProject: { model.leaveProject(in: workspace) })
      } else {
        ProjectChooser(workspace: workspace, onOpen: { model.openProject($0, from: workspace, openWindow: openWindow) })
      }
    }
    .onChange(of: UIScript.shared.request) { _, r in
      // Scripted UI checks (TSUGUMI_UI_SCRIPT) open windows the way menus do.
      guard let r, UIScript.shared.workspace === workspace else { return }
      switch r {
      case .card(let ref): openWindow(id: "card", value: ref)
      case .definitions(let ref): openWindow(id: "definitions", value: ref)
      case .versions(let ref): openWindow(id: "versions", value: ref)
      case .workflowSettings(let ref):
        if let s = AppModel.shared.sessions.values.first(where: { $0.identity.url.path == ref.path }) {
          ProjectSettingsPane.open(s, with: openSettings)
        }
      case .settings: openSettings()
      case .explainer: openWindow(id: "explainer")
      case .debug: openWindow(id: "debug")
      case .project(let url): model.openProject(url, from: workspace, openWindow: openWindow)
      case .newProject: model.newProject(from: workspace, openWindow: openWindow)
      case .openExternal(let url): model.openExternal(url, from: workspace, openWindow: openWindow)
      }
      UIScript.shared.request = nil
    }
    // The menu's commands for the window in front (WorkbenchCommands).
    .focusedSceneValue(\.mainWindow, workspace)
    // Closing it while a run goes would stop the run: like leaving the project, not until it ended.
    .windowDismissBehavior(workspace.session?.runActive == true ? .disabled : .automatic)
    .tsugumiLoading(model.preparing)
    // Tsugumi flies over the whole window (from its corner or the chat).
    .modifier(GuideWindowLayer(project: workspace.session?.identity.url.path))
    // The guide's buttons act in this window.
    .environment(\.guideWindow, guideActions)
    .background(WindowReader { workspace.window = $0 })
    .onReceive(NotificationCenter.default.publisher(for: NSWindow.willCloseNotification)) { n in
      guard let closing = n.object as? NSWindow, closing === workspace.window else { return }
      HostPages.shared.closed(workspace)
      model.windowClosed(workspace)
    }
    // The window is a page of the host: what it shows, for ShowRequest (HostPages).
    .onChange(of: workspace.session?.identity.id, initial: true) { _, _ in HostPages.shared.report(workspace) }
    .onChange(of: workspace.session?.rev) { _, _ in workspace.revealPendingCard() }
    .task {
      model.register(workspace)
      guard workspace.session == nil else { return }
      switch model.takeWindowIntent() {
      case .open(let url)?: model.show(url, in: workspace)
      case .newProject(let folder)?:
        workspace.newProjectFolder = folder
        workspace.requestNewProject = true
      case nil:
        // `Tsugumi <project folder>` opens that project in the first window.
        if let url = model.takeLaunchProject() { model.show(url, in: workspace) }
      }
    }
    .task { if model.setup == nil { await model.refreshSetup() } }
    // A folder opened from Finder or `open -a` comes to a main window that is
    // there (SwiftUI makes one only when none is): never a second Home.
    .handlesExternalEvents(preferring: ["*"], allowing: ["*"])
    .onOpenURL { model.openExternal($0, from: workspace, openWindow: openWindow) }
    .onReceive(NotificationCenter.default.publisher(for: NSApplication.didBecomeActiveNotification)) { _ in
      Task { await CorePreferences.shared.reload() }
    }
    // Right after the user's first key (or sign-in): Tsugumi asks once, in one window, whether to show the demo.
    .sheet(isPresented: Binding(get: { GuideController.shared.demoInvite == workspace.id },
                                set: { if !$0, GuideController.shared.demoInvite == workspace.id { GuideController.shared.demoInvite = nil } })) {
      GuideInviteView(see: {
        GuideController.shared.demoInvite = nil
        GuidePerformer(model: model, window: guideActions, session: workspace.session, tab: workspace.active,
                       openWindow: openWindow, openSettings: openSettings)(GuideAction(kind: .openDemo, label: "", demo: "report"))
      }, later: {
        GuideController.shared.demoInvite = nil
        GuideController.shared.answerDemoOffer()
      })
    }
    .alert("Tsugumi のプロジェクトではありません", isPresented: Binding(get: { workspace.notAProject != nil },
                                                             set: { if !$0 { workspace.notAProject = nil } })) {
      Button("ここに新規プロジェクトを作成…") {
        guard let url = workspace.notAProject else { return }
        workspace.notAProject = nil
        model.newProject(from: workspace, in: AppModel.folderForNewProject(url), openWindow: openWindow)
      }
      Button("キャンセル", role: .cancel) { workspace.notAProject = nil }
    } message: {
      Text("「\(workspace.notAProject?.lastPathComponent ?? "")」には tsugumi.json がないため、プロジェクトとして開けません。")
    }
    .alert("この操作はできません", isPresented: Binding(get: { workspace.alert != nil }, set: { if !$0 { workspace.alert = nil } })) {
      Button("OK") { workspace.alert = nil }
    } message: { Text(workspace.alert ?? "") }
    .alert("保存できない変更があります", isPresented: Binding(get: { workspace.unsavedReason != nil }, set: { if !$0 { workspace.unsavedReason = nil } })) {
      Button("変更を破棄して Home へ戻る", role: .destructive) { model.discardAndLeave(in: workspace) }
      Button("キャンセル", role: .cancel) {}
    } message: {
      Text("Home へ戻るには、保存できない変更を破棄します。破棄した変更は取り消せません。\n\n保存できない理由: \(workspace.unsavedReason ?? "")")
    }
  }

  /// What the guide's buttons do in this window.
  private var guideActions: GuideWindowActions {
    GuideWindowActions(
      openProject: { model.openProject($0, from: workspace, openWindow: openWindow) },
      home: { model.leaveProject(in: workspace) },
      newProject: { model.newProject(from: workspace, openWindow: openWindow) },
      showChat: { workspace.showChat = true },
      showPanel: { p in workspace.bottomPanel = p; workspace.showBottom = true })
  }
}

/// A child workflow in a window of its own (same document and run as the main window).
struct WorkflowWindow: View {
  @Environment(AppModel.self) private var model
  let ref: WorkflowRef
  @State private var workspace = Workspace()
  @State private var error: String?
  @State private var didRevealSelection = false

  var body: some View {
    Group {
      if let s = workspace.session {
        WorkflowTabs(workspace: workspace, session: s, onSwitchProject: nil)
          .onChange(of: s.rev) { _, _ in
            if !didRevealSelection, let selected = ref.selected, let tab = workspace.active, s.instance(selected) != nil {
              didRevealSelection = true
              DispatchQueue.main.async { NotificationCenter.default.post(name: .canvasReveal, object: tab.id, userInfo: ["card": selected]) }
            }
          }
      } else if let error {
        ContentUnavailableView("開けません", systemImage: "exclamationmark.triangle", description: Text(error))
      } else {
        ProgressView()
      }
    }
    .task {
      do {
        let s = try model.session(for: URL(fileURLWithPath: ref.path))
        workspace.open(s)
        workspace.tabs.first?.scope = ref.scope
        workspace.tabs.first?.selection = ref.selected.map { [$0] } ?? []
        if let selected = ref.selected, let tab = workspace.tabs.first, s.instance(selected) != nil {
          didRevealSelection = true
          DispatchQueue.main.async { NotificationCenter.default.post(name: .canvasReveal, object: tab.id, userInfo: ["card": selected]) }
        }
        workspace.showChat = false
      } catch { self.error = "\(error)" }
    }
    .modifier(ClosesWithProject(session: workspace.session))
  }
}

/// Why this Mac cannot run virtual machines, from what it reports
/// (Virtualization.framework itself says only yes or no).
enum VirtualizationSupport {
  static func reason(appleSilicon: Bool, hypervisor: Bool) -> String {
    if !appleSilicon { return String(localized: "この Mac は Apple silicon ではありません。") }
    if !hypervisor {
      return String(localized: "この Mac はハードウェア仮想化を提供していません（仮想マシンの中で macOS を動かしている場合など）。")
    }
    return String(localized: "Virtualization.framework が、この Mac では仮想マシンを使えないと答えました。")
  }

  static var current: String {
    reason(appleSilicon: flag("hw.optional.arm64"), hypervisor: flag("kern.hv_support"))
  }

  private static func flag(_ name: String) -> Bool {
    var value: Int32 = 0
    var size = MemoryLayout<Int32>.size
    return sysctlbyname(name, &value, &size, nil, 0) == 0 && value != 0
  }
}

/// Shows a failed host check separately from confirmed missing prerequisites.
/// Everything else is set up on the first project start.
struct EnvironmentSetupView: View {
  @Environment(AppModel.self) private var model

  var body: some View {
    ScrollView {
      setupContent
    }
    .frame(maxWidth: .infinity, maxHeight: .infinity)
  }

  private var setupContent: some View {
    VStack(alignment: .leading, spacing: 18) {
      Label("Tsugumi の実行環境を準備します", systemImage: "shippingbox").font(.largeTitle.bold())
      Text("Card は Linux 仮想マシンで実行します。仮想マシンは 1 台を共有し、実行環境はプロジェクトごとに分けます。")
        .foregroundStyle(.secondary)
      GroupBox {
        VStack(alignment: .leading, spacing: 12) {
          switch model.setup {
          case .hostApprovalRequired(let instructions)?:
            Label("ホストサービスの起動を許可してください", systemImage: "lock")
              .font(.headline)
            Text(instructions).font(.callout).lineSpacing(3).textSelection(.enabled)
            Button("ログイン項目を開く") { HostAgent.openLoginItems() }
          case .hostServiceStopped(let failure)?:
            Label(failure.description, systemImage: "pause.circle").font(.headline)
            Text("再起動すると、開いているプロジェクトに再接続します。").font(.callout)
          case .failed(let error)?:
            Label("実行環境の状態を確認できませんでした", systemImage: "exclamationmark.triangle")
              .font(.headline)
            Text(error).font(.callout).textSelection(.enabled)
          case .checked(let supported, let image, let version)?:
            // Nothing to do here when the Mac says no: a failure with its reason.
            step(String(localized: "この Mac で仮想マシンを使える"), ok: supported, failed: !supported,
                 detail: supported ? String(localized: "Apple silicon の Mac と macOS 26 以降が必要です。")
                                   : VirtualizationSupport.current) { EmptyView() }
            step(String(localized: "実行環境の VM イメージがある"), ok: image,
                 detail: image ? String(localized: "VM イメージ \(version ?? "")")
                               : String(localized: "アプリに VM イメージが含まれていません。開発中は nix run .#guest-image で用意してください。")) {
              EmptyView()
            }
          case nil:
            ProgressView("実行環境の状態を確認しています…")
          }
        }
        .frame(maxWidth: .infinity, alignment: .leading)
        .padding(8)
      }
      Text("初めてプロジェクトを開くと、仮想マシンを準備します。Nix store は設定した上限まで、使った分だけディスク容量を消費します。")
        .font(.callout).foregroundStyle(.secondary)
      HStack {
        Spacer()
        if model.setup?.canRestartHost == true {
          Button("ホストサービスを再起動") { Task { await model.refreshSetup(recoverHost: true) } }
        } else {
          Button("再確認") { Task { await model.refreshSetup() } }
        }
      }
      .disabled(model.checkingSetup)
    }
    .lineLimit(nil)
    .fixedSize(horizontal: false, vertical: true)
    .padding(32)
    .frame(maxWidth: 720)
  }

  /// `failed`: the check finished and there is nothing to do here; otherwise a
  /// missing step is one still to do.
  private func step<A: View>(_ title: String, ok: Bool, failed: Bool = false, detail: String,
                             @ViewBuilder action: () -> A) -> some View {
    HStack(alignment: .top, spacing: 10) {
      Image(systemName: ok ? "checkmark.circle.fill" : failed ? "xmark.circle.fill" : "circle.dashed")
        .foregroundStyle(ok ? .green : failed ? .red : .secondary)
        .font(.title3)
        .accessibilityLabel(ok ? "完了" : failed ? "失敗" : "未完了")
      VStack(alignment: .leading, spacing: 2) {
        Text(title).bold()
        Text(detail).font(.callout).foregroundStyle(.secondary)
      }
      Spacer()
      if !ok { action() }
    }
  }

}
