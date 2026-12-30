import AppKit
import Carbon.HIToolbox
import Foundation
import Observation
import SwiftUI
import TsugumiRPC
import TsugumiAgentClient

/// Scripted UI checks: with TSUGUMI_UI_SCRIPT=<file> the app performs the
/// listed steps on its real windows and writes `capture <name> <window>` lines
/// to TSUGUMI_UI_LOG, pausing so an outside tool can take the picture.
///
///   wait <seconds>                  sidebar hide|show
///   size <width> <height>           mcp show|hide
///   select <card path>              open card <card path> <category>
///   open definitions | workflow-settings
///   settings <category>             close settings
///   edit <card path> <param> <v>    external <card path> <field> <value>
///   capture <name>                  arrange
///   zoom <scale>                    fit
///   run | waitrun                   enter <scope path or ->
///   panel log|timeline              details <card path>
///   click <x> <y> [window title]    move <x> <y> [window title]
///   drag <x1> <y1> <x2> <y2> [window title]
///   save                            key <name> [up|down] (a-z, 0-9, space, return, tab,
///                                   left, right, up, down, delete, forwarddelete, escape;
///                                   a press and release, or only the one half)
///   winsize <w> <h> <window title>  home | demos (Home's demo list)
///   open versions
///   hoverversion <row>              (what the pointer on that row of the version tree opens)
///   add <template> <x> <y>          wire <index>
///   generate | generate-comments    (opens the MCP request preview only)
///   comment <card path> <text>      (adds a Card comment)
///   reopen <project folder> (from Home)
///   explainer (Help > Learn about Tsugumi)   scroll <x> <y> <dy> [window title]
///   marquee <x1> <y1> <x2> <y2>     (world units: what Shift + drag over them selects)
///   menu <item title>               (presses the menu bar's item)
///   newproject                      (the new project sheet, as ⌘N in the window steps act on)
///   openproject <folder>            (as the open panel of the window in front answers)
///   openexternal <path>             (as Finder's "Open With" hands it to the window in front)
///   window <n>                      (later steps act on the n-th main window)
///   lifetime                        (weak counts for projects left with home, plus registered sessions)
///   mainwindows                     (a line per main window: its project, connection, run, unsaved edits)
///   closewindow                     (as the window's close button)
///   viewdetach <card path>          (its view panel opens in a window, as the panel's window button)
///   viewclose <card path>           (as the close button of that Card's view window)
///   viewfold | viewunfold <card path>  (as the Card menu's fold / unfold of its view panels)
///   views                           (a line per open Card view: panel or window, and where its panel is)
///   offlineedit <card> <param> <v>  (every open project loses its environment and gets an edit; then the app quits, with them unsaved)
///   answer <n>                      (presses the n-th button of the next alert: a quit's question)
///   guide                           (the scripted guide for the current demo)
///   guideclose                      (its bubble is closed; it flies home)
///   retryhost                      (the setup screen’s Restart Host Service action)
///   stopenv                         (stops the project's environment: without it, it keeps its place in the shared VM)
///   (points from the window's top-left; sent to the window like a real
///   mouse event, so AppKit and SwiftUI handle them as they would a click)
@MainActor
@Observable
final class UIScript {
  static let shared = UIScript()

  enum Request: Equatable {
    case card(CardRef), definitions(ProjectRef), versions(ProjectRef), workflowSettings(ProjectRef), settings, explainer, debug
    case project(URL), newProject, openExternal(URL)
  }

  /// The keys `key` can press, by name: virtual key codes of the ANSI layout.
  static let keyCodes: [String: CGKeyCode] = {
    var codes: [String: Int] = [
      "space": kVK_Space, "return": kVK_Return, "tab": kVK_Tab,
      "left": kVK_LeftArrow, "right": kVK_RightArrow, "up": kVK_UpArrow, "down": kVK_DownArrow,
      "delete": kVK_Delete, "forwarddelete": kVK_ForwardDelete, "escape": kVK_Escape,
    ]
    let letters = [kVK_ANSI_A, kVK_ANSI_B, kVK_ANSI_C, kVK_ANSI_D, kVK_ANSI_E, kVK_ANSI_F, kVK_ANSI_G,
      kVK_ANSI_H, kVK_ANSI_I, kVK_ANSI_J, kVK_ANSI_K, kVK_ANSI_L, kVK_ANSI_M, kVK_ANSI_N, kVK_ANSI_O,
      kVK_ANSI_P, kVK_ANSI_Q, kVK_ANSI_R, kVK_ANSI_S, kVK_ANSI_T, kVK_ANSI_U, kVK_ANSI_V, kVK_ANSI_W,
      kVK_ANSI_X, kVK_ANSI_Y, kVK_ANSI_Z]
    for (letter, code) in zip("abcdefghijklmnopqrstuvwxyz", letters) { codes[String(letter)] = code }
    let digits = [kVK_ANSI_0, kVK_ANSI_1, kVK_ANSI_2, kVK_ANSI_3, kVK_ANSI_4,
      kVK_ANSI_5, kVK_ANSI_6, kVK_ANSI_7, kVK_ANSI_8, kVK_ANSI_9]
    for (digit, code) in zip("0123456789", digits) { codes[String(digit)] = code }
    return codes.mapValues { CGKeyCode($0) }
  }()

  var request: Request?
  /// Whether a canvas has the keyboard focus (reported by `state`).
  @ObservationIgnored var canvasFocused = false
  /// The main window steps act on (`window <n>`; the first one there is until then).
  @ObservationIgnored private weak var chosen: Workspace?
  var workspace: Workspace? { chosen ?? AppModel.shared.mainWindows.first }
  /// Card settings windows that are open (scripts edit their working copies).
  @ObservationIgnored var editors: [CardKey: CardEditorModel] = [:]
  @ObservationIgnored private var log: FileHandle?

  @ObservationIgnored private var trustRegistration: Task<Void, Error>?
  func registerTrustedFolderIfRequested() async throws {
    let env = ProcessInfo.processInfo.environment
    guard let script = env["TSUGUMI_UI_SCRIPT"], FileManager.default.isReadableFile(atPath: script),
      let folder = ScriptTrust.folder(environment: env) else { return }
    if trustRegistration == nil {
      trustRegistration = Task {
        try await ScriptTrust.register(folder) { method, fields in
          try await CoreHostClient.shared.call(method, fields)
        }
      }
    }
    try await trustRegistration?.value
  }

  static func runIfRequested() {
    let env = ProcessInfo.processInfo.environment
    guard let script = env["TSUGUMI_UI_SCRIPT"], let text = try? String(contentsOfFile: script, encoding: .utf8) else { return }
    let logPath = env["TSUGUMI_UI_LOG"] ?? (script + ".log")
    FileManager.default.createFile(atPath: logPath, contents: nil)
    shared.log = FileHandle(forWritingAtPath: logPath)
    Task { await shared.run(text.split(separator: "\n").map(String.init)) }
  }

  /// Write a line to the UI script's log.
  func say(_ s: String) {
    log?.write(Data((s + "\n").utf8))
    try? log?.synchronize()
  }

  private var mainWindow: NSWindow? {
    NSApp.windows.first { $0.isVisible && $0.frame.height > 300 && ($0.identifier?.rawValue.contains("main") ?? false) }
      ?? NSApp.windows.filter { $0.isVisible && $0.frame.height > 300 }.max { $0.frame.width < $1.frame.width }
  }

  private func run(_ lines: [String]) async {
    do {
      try await registerTrustedFolderIfRequested()
    } catch {
      say("trust-error \(error)")
      say("done")
      return
    }
    // Wait until the project is connected (a first line "nowait" starts at
    // once, e.g. to capture the loading screen).
    let waitForProject = lines.first?.trimmingCharacters(in: .whitespaces) != "nowait"
    for _ in 0..<600 where waitForProject {
      if let s = workspace?.session, s.connected { break }
      try? await Task.sleep(for: .milliseconds(100))
    }
    let seenSessions = NSHashTable<ProjectSession>.weakObjects()
    let seenTabs = NSHashTable<WorkflowTab>.weakObjects()
    for line in lines {
      let w = line.split(separator: " ").map(String.init)
      guard let cmd = w.first, !cmd.hasPrefix("#"), cmd != "nowait" else { continue }
      say("step " + line)
      let session = workspace?.session
      let ref = session.map { ProjectRef(path: $0.identity.url.path) }
      switch cmd {
      case "wait": try? await Task.sleep(for: .milliseconds(Int((Double(w[1]) ?? 1) * 1000)))
      case "waitconnect":
        for _ in 0..<900 where !(workspace?.session?.connected ?? false) { try? await Task.sleep(for: .milliseconds(100)) }
      case "sidebar": workspace?.showSidebar = w[1] != "hide"
      case "mcp": workspace?.showMcpActivity = w[1] == "show"
      case "size":
        if let win = mainWindow, let width = Double(w[1]), let height = Double(w[2]) {
          var f = win.frame
          f.size = CGSize(width: width, height: height)
          win.setFrame(f, display: true, animate: false)
        }
      case "winsize":
        // winsize <width> <height> <window title>: another window's size
        let title = w.dropFirst(3).joined(separator: " ")
        if let win = NSApp.windows.first(where: { $0.isVisible && $0.title.contains(title) }),
           let width = Double(w[1]), let height = Double(w[2]) {
          var f = win.frame
          f.origin.y += f.height - height
          f.size = CGSize(width: width, height: height)
          win.setFrame(f, display: true, animate: false)
        }
      case "select": workspace?.active?.selection = [w[1]]
      case "arrange": if let s = session, let t = workspace?.active { await s.arrange(t.scope) }
      case "open":
        guard let ref else { break }
        switch w[1] {
        case "card":
          let cat = CardEditorCategory(rawValue: w.count > 3 ? w[3] : "general") ?? .general
          request = .card(CardRef(path: ref.path, card: w[2], category: cat))
        case "definitions": request = .definitions(ref)
        case "versions": request = .versions(ref)
        case "workflow-settings": request = .workflowSettings(ref)
        default: break
        }
      case "settings":
        UserDefaults.standard.set(w[1], forKey: "settings.category")
        request = .settings
      case "close":
        NSApp.windows.first { $0.title.contains(w.dropFirst().joined(separator: " ")) }?.performClose(nil)
      case "edit":
        if let s = session, let p = s.resolution[w[1]]?.parameters.first(where: { $0.name == w[2] }) {
          _ = try? await s.setParam(w[1], w[2], parameterInputLiteral(w[3], p.type), expectedRev: s.rev)
        }
      case "external":
        // Another client changes a Card's settings (its _card.json) while this window holds edits.
        if let s = session, let rpc = s.rpc, var card = s.confirmedDefinitions[w[1]] {
          card[w[2]] = .string(w.dropFirst(3).joined(separator: " "))
          let definition = Tsugumi_Document_CardT(fileValue: card)
          guard definition.fileValue[w[2]] == card[w[2]] else { break }
          _ = try? await rpc.save(baseRev: s.rev, opId: UUID(), origin: "script:other",
                                  changes: [Change.putDefinition(id: w[1], card: definition, keepNotes: true)])
        }
      case "marquee":
        // The items a Shift + drag over these world coordinates selects (the script cannot hold Shift).
        if let s = session, let t = workspace?.active, w.count > 4,
           let x1 = Double(w[1]), let y1 = Double(w[2]), let x2 = Double(w[3]), let y2 = Double(w[4]) {
          let items = s.marqueeItems(CGRect(x: min(x1, x2), y: min(y1, y2), width: abs(x2 - x1), height: abs(y2 - y1)), in: t.scope)
          t.selection = items.cards
          t.selectedNotes = items.notes
          say("marquee cards=\(items.cards.count) notes=\(items.notes.count)")
        }
      case "hoverversion":
        // Not `move`: SwiftUI's hover does not see a mouse event sent to a window in the back.
        NotificationCenter.default.post(name: .versionHover, object: Int(w[1]) ?? 0)
      case "explainer": request = .explainer
      case "debugpanel": request = .debug
      case "home":
        if let w = workspace, let session {
          seenSessions.add(session)
          for tab in w.tabs { seenTabs.add(tab) }
          AppModel.shared.leaveProject(in: w)
        }
      case "lifetime":
        say("live sessions=\(seenSessions.allObjects.count) tabs=\(seenTabs.allObjects.count) "
          + "registered=\(AppModel.shared.sessions.count)")
      case "newproject": request = .newProject
      case "openproject": request = .project(URL(fileURLWithPath: w.dropFirst().joined(separator: " ")))
      case "openexternal": request = .openExternal(URL(fileURLWithPath: w.dropFirst().joined(separator: " ")))
      case "window":
        let list = AppModel.shared.mainWindows
        if let n = Int(w[1]), list.indices.contains(n) {
          chosen = list[n]
        } else { say("no main window \(w[1])") }
      case "mainwindows":
        for (i, m) in AppModel.shared.mainWindows.enumerated() {
          let s = m.session
          say("main \(i) title=\(m.window?.title ?? "-") project=\(s?.identity.url.lastPathComponent ?? "home") connected=\(s?.connected ?? false) "
              + "run=\(s?.runActive ?? false)/\(s?.runStatus?.state.label ?? "-") dirty=\(s?.dirty ?? false) key=\(m.window?.isKeyWindow ?? false) "
              + "closable=\(m.window?.standardWindowButton(.closeButton)?.isEnabled ?? false) sheet=\(m.window?.attachedSheet != nil)")
        }
        say("sessions \(AppModel.shared.sessions.values.map { $0.identity.url.lastPathComponent }.sorted())")
      case "answer":
        // answer <n>: the n-th button (1...) of the next alert, a moment after it comes up.
        let code = NSApplication.ModalResponse(rawValue: NSApplication.ModalResponse.alertFirstButtonReturn.rawValue + (Int(w[1]) ?? 1) - 1)
        // A timer: the quit may be asked from a main-actor task, whose alert keeps the main queue busy.
        let timer = Timer(timeInterval: 0.02, repeats: true) { t in
          MainActor.assumeIsolated {
            guard let alert = NSApp.modalWindow else { return }
            t.invalidate()
            let texts = alert.contentView?.subviews.compactMap { ($0 as? NSTextField)?.stringValue } ?? []
            self.say("alert: " + texts.joined(separator: " | "))
            alert.alphaValue = 0
            NSApp.stopModal(withCode: code)
          }
        }
        RunLoop.main.add(timer, forMode: .common)
      case "offlineedit":
        // offlineedit <card> <param> <value>: in every open project the environment
        // goes away and an edit follows, so the edits stay unsaved (a quit's question).
        let open = AppModel.shared.mainWindows.compactMap(\.session)
        for s in open { s.stopEnvironment() }
        try? await Task.sleep(for: .milliseconds(100))
        for s in open {
          if let p = s.resolution[w[1]]?.parameters.first(where: { $0.name == w[2] }) {
            _ = try? await s.setParam(w[1], w[2], parameterInputLiteral(w[3], p.type), expectedRev: s.rev)
          }
          say("offlineedit \(s.identity.url.lastPathComponent) dirty=\(s.dirty)")
        }
        requestQuit()
      case "closewindow": workspace?.window?.performClose(nil)
      case "viewdetach":
        if let views = session?.cardViews, let o = views.panelOpenings.first(where: { key($0.card) == w[1] }) {
          views.detachPanel(o.id)
        }
      case "viewclose":
        let views = session?.cardViews
        let window = views?.openings.lazy.filter { key($0.card) == w[1] }.compactMap { views?.window(of: $0.id) }.first
        say("viewclose \(w[1]) \(window?.windowNumber ?? -1)")
        window?.performClose(nil)
      case "viewfold", "viewunfold":
        for o in session?.cardViews.panelOpenings ?? [] where key(o.card) == w[1] {
          if w[0] == "viewfold" { workspace?.foldedCardViews.insert(o.id) } else { workspace?.foldedCardViews.remove(o.id) }
        }
      case "views":
        let panels = Set(session?.cardViews.panelOpenings.map(\.id) ?? [])
        for o in session?.cardViews.openings ?? [] {
          let placed = workspace?.cardViewPlacements[o.id].map { "/\($0.scope) \(Int($0.rect.minX)),\(Int($0.rect.minY)) \(Int($0.rect.width))x\(Int($0.rect.height))" }
          let state = !panels.contains(o.id) ? "window" : workspace?.foldedCardViews.contains(o.id) == true ? "folded" : "panel"
          say("view \(key(o.card)) \(o.name) \(state) \(placed ?? "-")")
        }
      case "menu":
        let title = w.dropFirst().joined(separator: " ")
        func press(_ menu: NSMenu) -> Bool {
          for (i, item) in menu.items.enumerated() {
            if item.title == title {
              menu.update()
              say("menu \(title) enabled=\(item.isEnabled)")
              if item.isEnabled { menu.performActionForItem(at: i) }
              return true
            }
            if let sub = item.submenu, press(sub) { return true }
          }
          return false
        }
        if let bar = NSApp.mainMenu, !press(bar) { say("no menu item \(title)") }
      case "reopen":
        // reopen <project folder>: from Home, as choosing it there does.
        if let s = try? AppModel.shared.session(for: URL(fileURLWithPath: w.dropFirst().joined(separator: " "))) {
          AppModel.shared.hold(s)
          workspace?.open(s)
        }
      case "demos": NotificationCenter.default.post(name: .appShowDemos, object: nil)
      case "generate":
        if let s = session, let t = workspace?.active {
          workspace?.handoff = McpHandoff(.draft, session: s, tab: t)
        }
      case "comment":
        // comment <card> <text>: a comment written on a Card, as in its settings window
        if let s = session {
          do { try await s.addComment(w[1], w.dropFirst(2).joined(separator: " ")) }
          catch { say("comment failed: \(error)") }
        }
      case "generate-comments":
        if let s = session, let t = workspace?.active {
          workspace?.handoff = McpHandoff(.comments, session: s, tab: t)
        }
      case "presence":
        // One save cue for the Cards and wires of the shown scope.
        if let s = session, let t = workspace?.active {
          let ids = s.cards(in: t.scope).compactMap { $0["id"]?.string }
          let order = ids.sorted { s.position(key(t.scope + [$0])).y < s.position(key(t.scope + [$1])).y }
          let p = s.presence
          p.name = { [weak s] k in s?.nodeData(k).title ?? k }
          p.turnStarted()
          let written = order.filter { s.kind(key(t.scope + [$0])) != .trigger }.map { (key(t.scope + [$0]), reveal: true) }
          let wires = s.connections(in: t.scope).compactMap { c -> AgentPresence.Wire? in
            guard let wire = PresenceEvents.Connection(c) else { return nil }
            return AgentPresence.Wire(from: key(t.scope + [wire.from]), fromPort: wire.fromPort,
                                      to: key(t.scope + [wire.to]), toPort: wire.toPort)
          }
          p.saved(written: written, wires: wires)
          let end = p.beats.last?.end ?? Date()
          Task { @MainActor in
            try? await Task.sleep(for: .seconds(max(0, end.timeIntervalSinceNow)))
            p.turnEnded()
          }
          say("presence \(p.beats.count) scenes, \(String(format: "%.1f", end.timeIntervalSinceNow)) s")
        }
      case "add":
        // add <template> <x> <y>: a built-in Card at a canvas (world) point
        if let s = session, let t = workspace?.active, let tmpl = DefinitionTemplate(rawValue: w[1]) {
          guard let k = try? await s.addCard(template: tmpl, in: t.scope, at: CGPoint(x: Double(w[2]) ?? 0, y: Double(w[3]) ?? 0)) else { continue }
          t.selection = [k]
          say("added \(k)")
        }
      case "wire":
        // wire <index>: selects a connection of the shown scope
        workspace?.active?.selectedConnection = Int(w[1])
      case "guide":
        if let session { GuideController.shared.startHere(session, tab: workspace?.active) }
      case "guideclose": GuideController.shared.dismissBubble()
      case "setting":
        // setting <key> <json>: a host setting (the settings live in the host service, not in
        // UserDefaults, so a launch argument cannot set them), e.g. `setting agent.animateWork true`.
        let raw = w.dropFirst(2).joined(separator: " ")
        if w.count > 2, let data = raw.data(using: .utf8), let value = try? JSONSerialization.jsonObject(with: data, options: .fragmentsAllowed) {
          CorePreferences.shared.set(value, forKey: w[1])
          await CorePreferences.shared.reload()
          let data = CorePreferences.shared.object(forKey: w[1]).flatMap { try? JSONSerialization.data(withJSONObject: $0, options: .fragmentsAllowed) }
          say("setting \(w[1])=\(data.flatMap { String(data: $0, encoding: .utf8) } ?? "-")")
        } else {
          say("setting: expected <key> <json>")
        }
      case "permission":
        // permission allow|deny [minutes]: answers the next decision the Agent waits for
        // (waiting for it to come up) and writes what was asked.
        if let s = session {
          let mcp = s.mcp
          let deadline = Date().addingTimeInterval((Double(w.count > 2 ? w[2] : "5") ?? 5) * 60)
          while mcp.permissionPrompt == nil && Date() < deadline { try? await Task.sleep(for: .milliseconds(500)) }
          if let p = mcp.permissionPrompt {
            say("permission \(w[1]): " + p.raw.joined(separator: " | ").replacingOccurrences(of: "\n", with: " "))
            await mcp.answer(id: p.id, allow: w[1] == "allow")
          } else {
            say("permission: none asked")
          }
        }
      case "focus":
        // Gives the canvas the keyboard focus (as a click on it does).
        if let win = mainWindow { win.makeFirstResponder(win.contentView) }
      case "editor":
        // editor <card> set <field> <value> | category <name> | apply
        guard let m = editors[w[1]] else { say("no editor for \(w[1])"); break }
        switch w[2] {
        case "set": m.definition?[w[3]] = .string(w.dropFirst(4).joined(separator: " "))
        case "category": m.category = CardEditorCategory(rawValue: w[3]) ?? m.category
        case "load":
          do {
            if let t = try await m.text(w[3]) { say("loaded \(w[3]) \(t.count) chars") }
            else { say("binary \(w[3])") }
          } catch { say("load failed \(w[3]): \(error)") }
        case "tail":
          say("text \(w[3]) loaded=\(m.loadedText(w[3]) != nil) last=\(m.loadedText(w[3])?.split(separator: "\n").last ?? "-")")
        case "append":
          // editor <card> append <file path> <text>: edit a loaded file
          let p = w[3]
          if let t = m.loadedText(p) { m.texts[p] = t + w.dropFirst(4).joined(separator: " ") + "\n" } else { say("not loaded \(p)") }
        case "apply":
          let ok = await m.apply()
          say("apply \(ok) conflicts=\(m.conflicts) unapplied=\(m.unapplied) description=\(m.meta?["description"]?.string ?? "")")
        default: break
        }
      case "state":
        let s = workspace?.session
        // (no endpoint details: the token stays out of logs)
        let env: String
        switch s?.environment {
        case .ready?: env = "ready"
        case .failed(let m, _, _)?: env = "failed: " + m
        case let other?: env = other.label
        case nil: env = "-"
        }
        say("state session=\(s != nil) env=\(env) connected=\(s?.connected ?? false) message=\(s?.connectionMessage ?? "-")")
        if let m = editors.values.first {
          say("editor card=\(m.cardKey) category=\(m.category) loads=\(m.loads) unapplied=\(m.unapplied)")
        }
      case "windows":
        for win in NSApp.windows where win.isVisible { say("window \(win.windowNumber) \(win.identifier?.rawValue ?? "-") \(win.title)") }
      case "capture":
        let windows = NSApp.windows.filter { $0.isVisible && $0.frame.height > 120 }
        let wanted = w.dropFirst(2).joined(separator: " ")
        let target = w.count > 2
          ? windows.first { $0.title.contains(wanted) || ($0.identifier?.rawValue.localizedCaseInsensitiveContains(wanted) ?? false) }
          : mainWindow
        // Never brought to the front: someone is working on this Mac, and the outside
        // tool takes the picture of a window behind others just the same.
        say("capture \(w[1]) \(target?.windowNumber ?? -1)")
        try? await Task.sleep(for: .milliseconds(1800))
      case "retryhost": await AppModel.shared.refreshSetup(recoverHost: true)
      case "stopenv":
        // A script's last step: the project's environment is left running otherwise (and the shared VM holds 16).
        session?.stopEnvironment()
        try? await Task.sleep(for: .seconds(3))
      case "zoom":
        if let s = session, let t = workspace?.active, let z = Double(w[1]) {
          let k = key(t.scope)
          var c = s.cameras[k] ?? (40, 40, 1)
          c.x *= z / c.zoom
          c.y *= z / c.zoom
          c.zoom = z
          s.cameras[k] = c
        }
      case "fit": NotificationCenter.default.post(name: .canvasFitAll, object: workspace?.active?.id)
      case "run": if let s = session, workspace?.active != nil { RunActions.runAll(s) }
      case "waitrun":
        try? await Task.sleep(for: .seconds(1))
        for _ in 0..<6000 where session?.runActive == true { try? await Task.sleep(for: .milliseconds(200)) }
        say("run \(session?.runStatus?.state.label ?? "-")")
      case "enter": workspace?.active?.enter(w[1] == "-" ? [] : path(w[1]))
      case "panel": workspace?.togglePanel(w[1] == "timeline" ? .timeline : .log)
      case "details":
        NotificationCenter.default.post(name: .canvasShowDetails, object: workspace?.active?.id, userInfo: ["card": w[1]])
      case "click", "doubleclick", "move":
        let title = w.dropFirst(3).joined(separator: " ")
        let win = title.isEmpty ? mainWindow : NSApp.windows.first { $0.isVisible && $0.title.contains(title) }
        guard let win, let x = Double(w[1]), let y = Double(w[2]) else { say("no window for " + line); break }
        let p = NSPoint(x: x, y: win.frame.height - y)
        func event(_ t: NSEvent.EventType, clicks: Int = 1) -> NSEvent? {
          NSEvent.mouseEvent(with: t, location: p, modifierFlags: [], timestamp: ProcessInfo.processInfo.systemUptime,
                             windowNumber: win.windowNumber, context: nil, eventNumber: 0, clickCount: clicks, pressure: 1)
        }
        // Taken from the queue, so it is NSApp.currentEvent while views are hit-tested (the canvas asks).
        func send(_ e: NSEvent?) {
          guard let e else { return }
          NSApp.postEvent(e, atStart: true)
          if let next = NSApp.nextEvent(matching: .any, until: nil, inMode: .default, dequeue: true) { win.sendEvent(next) }
        }
        if cmd == "move" {
          send(event(.mouseMoved))
        } else {
          // A double click: two presses within the double-click interval, the second counting 2.
          for clicks in 1...(cmd == "doubleclick" ? 2 : 1) {
            send(event(.leftMouseDown, clicks: clicks))
            try? await Task.sleep(for: .milliseconds(60))
            send(event(.leftMouseUp, clicks: clicks))
            if clicks == 1, cmd == "doubleclick" { try? await Task.sleep(for: .milliseconds(80)) }
          }
        }
      case "scroll":
        // scroll <x> <y> <dy>: a wheel event at a point of the window (dy > 0 scrolls down), as a trackpad sends
        let title = w.dropFirst(4).joined(separator: " ")
        let win = title.isEmpty ? mainWindow : NSApp.windows.first { $0.isVisible && $0.title.contains(title) }
        guard let win, w.count >= 4, let x = Double(w[1]), let y = Double(w[2]), let dy = Double(w[3]),
              let cg = CGEvent(scrollWheelEvent2Source: nil, units: .pixel, wheelCount: 1, wheel1: Int32(-dy), wheel2: 0, wheel3: 0)
        else { say("no window for " + line); break }
        // An NSEvent made from a CGEvent has no window: its locationInWindow is
        // its screen location, y up from the primary screen's bottom. So the CG
        // location is the one that reads back as this point of the window.
        let primaryHeight = NSScreen.screens.first?.frame.maxY ?? 0
        cg.location = CGPoint(x: x, y: primaryHeight - (win.frame.height - y))
        guard let e = NSEvent(cgEvent: cg) else { say("no event for " + line); break }
        // Taken from the queue, so it is NSApp.currentEvent while views are hit-tested
        // (the canvas and the timeline ask, to take the wheel only).
        NSApp.postEvent(e, atStart: true)
        if let next = NSApp.nextEvent(matching: .scrollWheel, until: nil, inMode: .default, dequeue: true) { win.sendEvent(next) }
      case "drag":
        let title = w.dropFirst(5).joined(separator: " ")
        let win = title.isEmpty ? mainWindow : NSApp.windows.first { $0.isVisible && $0.title.contains(title) }
        guard let win, w.count >= 5, let x1 = Double(w[1]), let y1 = Double(w[2]), let x2 = Double(w[3]), let y2 = Double(w[4])
        else { say("no window for " + line); break }
        func event(_ t: NSEvent.EventType, _ x: Double, _ y: Double) -> NSEvent? {
          NSEvent.mouseEvent(with: t, location: NSPoint(x: x, y: win.frame.height - y), modifierFlags: [],
                             timestamp: ProcessInfo.processInfo.systemUptime, windowNumber: win.windowNumber, context: nil,
                             eventNumber: 0, clickCount: 1, pressure: 1)
        }
        if let d = event(.leftMouseDown, x1, y1) { win.sendEvent(d) }
        for i in 1...12 {
          try? await Task.sleep(for: .milliseconds(30))
          let f = Double(i) / 12
          if let e = event(.leftMouseDragged, x1 + (x2 - x1) * f, y1 + (y2 - y1) * f) { win.sendEvent(e) }
        }
        if let u = event(.leftMouseUp, x2, y2) { win.sendEvent(u) }
      case "key":
        // key <name> [down|up]: a key press (or one half of it, to hold a key) to this app
        guard w.count > 1, let code = Self.keyCodes[w[1]] else { say("unknown " + line); break }
        let halves: [Bool] = switch w.count > 2 ? w[2] : "" {
        case "down": [true]
        case "up": [false]
        default: [true, false]
        }
        say("key \(w[1]): canvas focused \(canvasFocused), selected wire \(workspace?.active?.selectedConnection.map(String.init) ?? "-")")
        // Through the window server to this process, as a real key press.
        for down in halves {
          CGEvent(keyboardEventSource: nil, virtualKey: code, keyDown: down)?.postToPid(getpid())
          try? await Task.sleep(for: .milliseconds(40))
        }
      case "selection":
        // What a click picked: the selected Cards and wire, and the windows open.
        let t = workspace?.active
        say("selection key \(workspace?.window?.isKeyWindow ?? false) active \(NSApp.isActive) cards \(t?.selection.sorted().joined(separator: ",") ?? "-") wire \(t?.selectedConnection.map(String.init) ?? "-") windows \(NSApp.windows.filter(\.isVisible).map(\.title).joined(separator: "|"))")
      case "projecttrust":
        // projecttrust yes|no: answers the project's trust question (saved for that project)
        if let s = session { await s.setProjectTrust(w.count > 1 && w[1] == "yes") }
      case "debug":
        // debug <option> on|off: a toggle of the debug panel
        let on = w.count > 2 && w[2] == "on", o = DebugOptions.shared
        switch w[1] {
        case "hit": o.showHitAreas = on
        case "keys": o.showKeys = on
        case "stats": o.showCanvasStats = on
        default: say("unknown " + line)
        }
      case "save": if let s = session { await s.save() }
      case "quit": requestQuit()
      default: say("unknown " + line)
      }
      try? await Task.sleep(for: .milliseconds(500))
    }
    say("done")
  }
}
