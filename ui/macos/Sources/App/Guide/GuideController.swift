import Foundation
import Observation
import SwiftUI
import TsugumiAgentClient
import TsugumiRPC

/// Actions the scripted guide can offer for the user to perform.
struct GuideAction: Identifiable, Hashable {
  enum Kind: String {
    case openDemo = "open_demo", showDemos = "show_demos", run, stop, openCard = "open_card", openSettings = "open_settings"
    case newProject = "new_project", home

    /// The host's kind of a scripted guide button.
    init?(_ kind: Tsugumi_GuideScript_ActionKind) {
      switch kind {
      case .openDemo: self = .openDemo
      case .showDemos: self = .showDemos
      case .run: self = .run
      case .stop: self = .stop
      case .openCard: self = .openCard
      case .openSettings: self = .openSettings
      case .newProject: self = .newProject
      case .home: self = .home
      case .unspecified: return nil
      }
    }
  }

  let id = UUID()
  let kind: Kind
  let label: String
  var demo: String?
  var card: String?

  /// What a scripted answer of the host (GuideState) points at, says and offers.
  static func show(host r: [String: Any]) -> GuideShow {
    let actions = (r["actions"] as? [[String: Any]] ?? []).compactMap { a -> GuideAction? in
      guard let kind = (a["kind"] as? Tsugumi_GuideScript_ActionKind).flatMap(Kind.init) else { return nil }
      let label = (a["label"] as? String)?.trimmingCharacters(in: .whitespaces) ?? ""
      return GuideAction(kind: kind, label: label.isEmpty ? kind.rawValue : label, demo: a["demo"] as? String, card: a["card"] as? String)
    }
    let trimmed = { (key: String) -> String? in
      let value = (r[key] as? String)?.trimmingCharacters(in: .whitespacesAndNewlines) ?? ""
      return value.isEmpty ? nil : value
    }
    let choices = (r["choices"] as? [String] ?? []).map { $0.trimmingCharacters(in: .whitespaces) }.filter { !$0.isEmpty }
    return GuideShow(highlight: trimmed("highlight"), say: trimmed("say"), choices: Array(choices.prefix(4)),
                     actions: Array(actions.prefix(3)), endTour: r["endTour"] as? Bool == true, open: trimmed("open"))
  }
}

/// The current step of a scripted tour.
struct GuideShow: Equatable {
  var highlight: String?
  var say: String?
  var choices: [String] = []
  var actions: [GuideAction] = []
  /// The last step of a demo tour: no more notes about runs.
  var endTour = false
  /// A window to open for the user to look at ("card:<path>": that Card's settings).
  var open: String?
}

/// What the bird says in its speech bubble, where it is (target: what it
/// points at; nil: in its corner), and what can be tapped there.
struct GuideBubble: Equatable {
  let id = UUID()
  var say: String?
  var choices: [String] = []
  var actions: [GuideAction] = []
  var target: String?
  var detail: String?
  /// The tour's last words: the bird says them, then flies home by itself.
  var farewell = false
  /// A demo selected on Home.
  var local = false
}

/// The host owns the tour and its transitions. The app supplies screen facts
/// and presents each step only in the window that shows its project.
@MainActor
@Observable
final class GuideController {
  static let shared = GuideController()

  /// The demo being shown: its id and title and the copy's folder. Kept
  /// across launches; `started` once the guide began it.
  struct Tour: Equatable {
    var demo: String
    var title: String
    var path: String
    var started = false
  }

  /// The part of the screen the guide points at and the bird flies to.
  private(set) var highlight: String?
  /// The bird's speech bubble (nil: it sits quietly in its corner).
  private(set) var bubble: GuideBubble?
  /// What to open for the user to look at, taken by the main window that shows
  /// the project: "card:<path>" (that Card's settings), a panel under the canvas
  /// ("logs", "timeline", "terminal") or "versions".
  var openRequest: String?

  /// The panel under the canvas an `open` names.
  nonisolated static func panel(_ open: String) -> BottomPanel? {
    switch open {
    case "logs": return .log
    case "timeline": return .timeline
    case "terminal": return .terminal
    default: return nil
    }
  }
  /// A workflow scope to show (pointing into a Card in Card), taken by the project's window.
  var scopeRequest: [String]?
  /// Windows where the bird is out, by the project they show ("": Home). Its
  /// homes for that project show no bird meanwhile: one Tsugumi per project.
  private var awayWindows: [String: Int] = [:]
  func birdAway(_ project: String?) -> Bool { awayWindows[project ?? "", default: 0] > 0 }
  func birdLeft(_ project: String?, by change: Int) { awayWindows[project ?? "", default: 0] += change }
  private(set) var tour: Tour?
  /// Home's demo list asked for by the guide (show_demos).
  var demosRequested = false

  private(set) var demoAnswered = true
  private(set) var error: String?
  private(set) weak var flyerSession: ProjectSession?
  private(set) weak var flyerTab: WorkflowTab?
  @ObservationIgnored private var observed: String?
  @ObservationIgnored private var pending: Task<Void, Never>?
  @ObservationIgnored private var guideStep = ""

  enum OfferStep: Equatable { case start, fields, field(String), drafts }
  var offerStep: OfferStep = .start
  static var otherDemos: String { String(localized: "ほかのデモ") }
  private var panelProject: String?
  var offersDemo: Bool { !demoAnswered && !Self.quiet }
  /// Scripted checks and smoke runs: no first-start questions over the windows.
  static let quiet = ProcessInfo.processInfo.environment["TSUGUMI_UI_SCRIPT"] != nil
    || ProcessInfo.processInfo.environment["TSUGUMI_SMOKE_DEMO"] != nil

  init() { advance() }

  func showsPanel(in session: ProjectSession?) -> Bool {
    panelProject == (session?.identity.url.path ?? "") || (session == nil && offersDemo)
  }

  func toggleFromMenu(session: ProjectSession?) {
    if showsPanel(in: session) {
      answerDemoOffer()
    } else {
      dismissBubble()
      offerStep = .start
      panelProject = session?.identity.url.path ?? ""
    }
  }

  func resetIntroduction() {
    demoAnswered = false
    offerStep = .start
    advance(["kind": Tsugumi_Host_GuideInputKind.introduction])
  }

  func speaks(in project: String?) -> Bool { flyerSession?.identity.url.path == project }

  func closed(_ session: ProjectSession) {
    if panelProject == session.identity.url.path { panelProject = nil }
    if flyerSession === session {
      dismissBubble()
      flyerSession = nil
      flyerTab = nil
      observed = nil
    }
  }

  func choose(_ choice: String) {
    if bubble?.local == true, choice == Self.otherDemos {
      toggleFromMenu(session: nil)
      return
    }
    message(choice, session: flyerSession, tab: flyerTab)
  }

  func startHere(_ session: ProjectSession, tab: WorkflowTab?) {
    panelProject = nil
    message("$demo", session: session, tab: tab)
  }

  private func message(_ choice: String, session: ProjectSession?, tab: WorkflowTab?) {
    var event: [String: Any] = ["kind": Tsugumi_Host_GuideInputKind.message, "text": choice, "expected_step": guideStep]
    if let s = session {
      event["project"] = s.identity.url.path
      event["title"] = s.scopeName([])
      event["connected"] = s.connected
      event["active"] = s.runActive
      event["run"] = s.currentRunId ?? "-"
      event["state"] = s.runStatus?.state ?? Tsugumi_Data_RunState.unspecified
    }
    advance(event, session: session, tab: tab)
  }

  private func show(_ shown: GuideShow, detail: String = "", session: ProjectSession? = nil, tab: WorkflowTab? = nil) {
    panelProject = nil
    flyerSession = session
    flyerTab = tab
    let text = detail.trimmingCharacters(in: .whitespacesAndNewlines)
    let summary = shown.say ?? text
    bubble = GuideBubble(say: summary, choices: shown.choices, actions: shown.actions, target: shown.highlight,
                         detail: text.isEmpty || summary == text ? nil : text, farewell: shown.endTour)
    point(at: shown.highlight)
    if let o = shown.open, o.hasPrefix("card:") || o == "versions" || Self.panel(o) != nil { openRequest = o }
    leaveAfterFarewell()
  }

  /// After its last words the bird flies home by itself.
  private func leaveAfterFarewell() {
    guard let b = bubble, b.farewell else { return }
    let id = b.id
    Task { @MainActor [weak self] in
      try? await Task.sleep(for: .seconds(7))
      if self?.bubble?.id == id { self?.dismissBubble() }
    }
  }

  func dismissBubble() {
    bubble = nil
    scopeRequest = nil
    openRequest = nil
    clearHighlight()
  }

  /// The offer of a demo: either answer is kept, so it is never asked again.
  func answerDemoOffer() {
    demoAnswered = true
    panelProject = nil
    advance(["kind": Tsugumi_Host_GuideInputKind.offered])
  }

  func pickDemo(_ d: DemoEntry) {
    answerDemoOffer()
    let say = d.field == nil
      ? String(localized: "「\(d.title)」です。開いたら、外部の AI に Draft の実装を依頼できます。")
      : String(localized: "「\(d.title)」です。開くと、Card の動きと結果を案内します。")
    show(GuideShow(highlight: "demo:\(d.id)", say: say, choices: [Self.otherDemos],
                   actions: [GuideAction(kind: .openDemo, label: String(localized: "このデモを開く"), demo: d.id)]))
    bubble?.local = true
  }

  func answerInterest(_ text: String) {
    panelProject = nil
    advance(["kind": Tsugumi_Host_GuideInputKind.interest, "text": text])
  }

  /// Observe and button events can arrive together. Preserve their order.
  private func advance(_ event: [String: Any]? = nil, session: ProjectSession? = nil, tab: WorkflowTab? = nil) {
    let previous = pending
    pending = Task { [weak session, weak tab] in
      await previous?.value
      do {
        var args: [String: Any] = ["session_id": "desktop", "language": AppPreferences.Language.running.host]
        args["event"] = event
        let r = try await CoreHostClient.shared.call(event == nil ? "GuideGetRequest" : "GuideAdvanceRequest", args)
        error = nil
        demoAnswered = r["demoAnswered"] as? Bool ?? false
        guideStep = r["step"] as? String ?? ""
        if let t = r["tour"] as? [String: Any], let demo = t["demo"] as? String,
           let title = t["title"] as? String, let path = t["path"] as? String {
          let next = Tour(demo: demo, title: title, path: path, started: t["started"] as? Bool ?? false)
          if tour != next { tour = next }
        } else if tour != nil { tour = nil }
        if event != nil, r["present"] as? Bool == true,
           (r["project"] as? String ?? "") == (session?.identity.url.path ?? "") {
          show(GuideAction.show(host: r), detail: r["text"] as? String ?? "", session: session, tab: tab)
        }
      } catch {
        self.error = String(describing: error)
      }
    }
  }

  func actionFinished(_ action: String, project: String? = nil) {
    var event: [String: Any] = ["kind": Tsugumi_Host_GuideInputKind.actionFinished, "text": action]
    event["project"] = project
    advance(event)
  }

  // MARK: - Pointing

  /// Where the bird flies and the ring is drawn, until the bubble is closed or it moves on.
  func point(at target: String?) {
    highlight = target
    // A demo's card is in Home's demo list: it opens to show it.
    if target?.hasPrefix("demo:") == true { demosRequested = true }
    // A Card inside a Card in Card: its workflow opens on the canvas.
    if let t = target, t.hasPrefix("card:") {
      let parts = t.dropFirst(5).split(separator: "/").map(String.init)
      if parts.count > 1 { scopeRequest = Array(parts.dropLast()) }
    }
  }

  func clearHighlight() {
    highlight = nil
  }

  /// Whether a project is the copy of the demo being shown.
  func touring(_ s: ProjectSession) -> Bool { tour.map { Self.same($0.path, s.identity.url) } ?? false }

  /// Whether the guide points at `target` (the run button is also "stop";
  /// "card:<id>" is also that Card inside the Card in Card on the screen).
  func points(at target: String) -> Bool {
    guard let h = highlight else { return false }
    if h == target || (target == "run" && h == "stop") { return true }
    return h.hasPrefix("card:") && !h.dropFirst(5).contains("/") && target.hasPrefix("card:") && target.hasSuffix("/" + h.dropFirst(5))
  }

  nonisolated static func same(_ path: String, _ url: URL) -> Bool {
    URL(fileURLWithPath: path).resolvingSymlinksInPath().standardizedFileURL.path == url.resolvingSymlinksInPath().standardizedFileURL.path
  }

  // MARK: - Demo tours

  /// The user chose a demo: its copy is about to open; the tour starts there.
  func startTour(_ demo: DemoEntry, copy: URL) {
    observed = nil
    dismissBubble()
    panelProject = nil
    advance(["kind": Tsugumi_Host_GuideInputKind.start, "demo": demo.id, "title": demo.title, "project": copy.path])
  }

  func endTour() {
    observed = nil
    dismissBubble()
    panelProject = nil
    advance(["kind": Tsugumi_Host_GuideInputKind.end])
  }

  func resumeTour() -> URL? {
    guard let t = tour, FileManager.default.fileExists(atPath: URL(fileURLWithPath: t.path).appendingPathComponent("tsugumi.json").path) else {
      endTour()
      return nil
    }
    panelProject = nil
    resumeAsked = true
    observed = nil
    return URL(fileURLWithPath: t.path)
  }

  @ObservationIgnored private var resumeAsked = false

  /// Report screen facts once per change; hostd decides whether to speak.
  func observe(_ s: ProjectSession, tab: WorkflowTab?) {
    guard let t = tour, Self.same(t.path, s.identity.url) else { return }
    if flyerSession === s { flyerTab = tab }
    let snapshot = "\(s.identity.url.path):\(runKey(s)):\(s.runActive):\(t.started)"
    guard snapshot != observed || resumeAsked else { return }
    observed = snapshot
    let resume = resumeAsked && s.connected
    if resume { resumeAsked = false }
    advance(["kind": resume ? Tsugumi_Host_GuideInputKind.resume : .observe, "project": s.identity.url.path, "title": t.title,
             "connected": s.connected, "active": s.runActive, "run": s.currentRunId ?? "-",
             "state": s.runStatus?.state ?? Tsugumi_Data_RunState.unspecified], session: s, tab: tab)
  }

  /// The run as the guide follows it: "offline", or "<run id>:<state>".
  private func runKey(_ s: ProjectSession) -> String {
    guard s.connected else { return "offline" }
    return "\(s.currentRunId ?? "-"):\(String(describing: s.runStatus?.state ?? .unspecified))"
  }
}
