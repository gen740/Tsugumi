import SwiftUI
import TsugumiAgentClient

/// What a main window lets the guide's buttons do (MainWindow sets it).
struct GuideWindowActions {
  /// Opens a project: in this window on Home, in a window of its own from a project.
  var openProject: (URL) -> Void
  /// Back to Home.
  var home: () -> Void
  /// The new project sheet (on this Home, or on a new window's).
  var newProject: () -> Void
  /// Opens a panel under the canvas (the log, the timeline, the terminal).
  var showPanel: (BottomPanel) -> Void = { _ in }
}

private struct GuideWindowKey: EnvironmentKey { static let defaultValue: GuideWindowActions? = nil }

extension EnvironmentValues {
  var guideWindow: GuideWindowActions? {
    get { self[GuideWindowKey.self] }
    set { self[GuideWindowKey.self] = newValue }
  }
}

// MARK: - The stage

/// Where things are in one main window, for the bird that flies in it: the
/// frame of what the guide points at, and of its corner (window coordinates).
@MainActor
@Observable
final class GuideStage {
  /// The project this window shows (its folder; nil: Home). The bird comes out
  /// here only for what is said about that project.
  var project: String? {
    didSet {
      guard away, project != oldValue else { return }
      GuideController.shared.birdLeft(oldValue, by: -1)
      GuideController.shared.birdLeft(project, by: 1)
    }
  }
  /// The pointed-at view, while it is on the screen.
  var perch: (id: String, spot: GuideSpot)?
  /// The bird's home in this window now (zero: none shown, e.g. between Home and a project).
  var corner: CGRect = .zero {
    didSet { if corner != .zero { lastCorner = corner } }
  }
  /// Where its home last was: a flight starts there when no home is shown.
  private(set) var lastCorner: CGRect = .zero
  /// The bird has left its home (no home of this project shows a bird meanwhile).
  var away = false {
    didSet { if away != oldValue { GuideController.shared.birdLeft(project, by: away ? 1 : -1) } }
  }
}

/// Tsugumi's flights in a window: the stage its targets and homes report to,
/// and the bird that flies over it.
struct GuideWindowLayer: ViewModifier {
  /// The project the window shows (its folder; nil: Home).
  var project: String?
  @State private var stage = GuideStage()

  func body(content: Content) -> some View {
    content.overlay { GuideFlyer() }.environment(stage)
      .onChange(of: project, initial: true) { old, new in
        stage.project = new
        // A project opens in this window: what was said by a demo's card on Home is done.
        if old == nil, new != nil, GuideController.shared.bubble?.target?.hasPrefix("demo:") == true { GuideController.shared.dismissBubble() }
      }
      // The window closes with the bird in it (a Card's settings): it is back at
      // its home in the project's window, and what it said there is done.
      .onDisappear {
        if let p = stage.perch, GuideController.shared.points(at: p.id) { GuideController.shared.dismissBubble() }
        stage.perch = nil
        stage.away = false
      }
  }
}

// MARK: - Pointing

/// Where a pointed-at view is: its frame, and the zoom of the Canvas it is drawn on (nil: not on a Canvas).
struct GuideSpot: Equatable {
  var frame: CGRect
  var zoom: Double?
}

/// A ring the guide draws around a part of the screen it talks about; the
/// bird flies to it (its frame goes to the window's stage).
private struct GuideTarget: ViewModifier {
  let id: String
  let radius: CGFloat
  let zoom: Double?
  @Environment(GuideStage.self) private var stage: GuideStage?

  func body(content: Content) -> some View {
    content.overlay {
      if GuideController.shared.points(at: id), stage.map({ GuideController.shared.speaks(in: $0.project) }) ?? true {
        GuideRing(radius: radius).allowsHitTesting(false).accessibilityHidden(true)
          .onGeometryChange(for: GuideSpot.self) { GuideSpot(frame: $0.frame(in: .global), zoom: zoom) } action: { stage?.perch = (id, $0) }
          .onDisappear { if stage?.perch?.id == id { stage?.perch = nil } }
      }
    }
  }
}

private struct GuideRing: View {
  let radius: CGFloat
  @Environment(\.accessibilityReduceMotion) private var reduceMotion
  @State private var pulse = false

  var body: some View {
    let still = AppPreferences.shared.tsugumiStill(reduceMotion: reduceMotion)
    RoundedRectangle(cornerRadius: radius + 4)
      .strokeBorder(TsugumiPalette.rufous, lineWidth: 2.5)
      .padding(-5)
      .shadow(color: TsugumiPalette.rufous.opacity(0.5), radius: pulse ? 6 : 2)
      .scaleEffect(pulse ? 1.04 : 1)
      .onAppear {
        guard !still else { return }
        withAnimation(.easeInOut(duration: 0.8).repeatForever(autoreverses: true)) { pulse = true }
      }
  }
}

extension View {
  /// Lets the guide point at this view (guide_show "highlight") and fly to it.
  /// `zoom`: the Canvas's, for a view drawn on one (the bird goes with it).
  func guideTarget(_ id: String, radius: CGFloat = 8, zoom: Double? = nil) -> some View {
    modifier(GuideTarget(id: id, radius: radius, zoom: zoom))
  }
}

// MARK: - The corner

/// The scripted tour is available on Home and in its demo project.
struct GuideCorner: View {
  var session: ProjectSession? = nil
  var tab: WorkflowTab? = nil
  @Environment(AppModel.self) private var model
  @Environment(\.guideWindow) private var window
  @Environment(\.openWindow) private var openWindow
  @Environment(\.openSettings) private var openSettings
  @Environment(\.accessibilityReduceMotion) private var reduceMotion
  @Environment(GuideStage.self) private var stage: GuideStage?

  private var guide: GuideController { .shared }
  private var birdAway: Bool { guide.birdAway(stage?.project) }

  private var panel: Bool { guide.showsPanel(in: session) }
  private var speaking: Bool { guide.bubble != nil && guide.speaks(in: session?.identity.url.path) }

  var body: some View {
    VStack(alignment: .trailing, spacing: 8) {
      if window != nil, session == nil || panel || speaking || session.map(guide.touring) == true {
        if panel {
          GuideOfferBubble(perform: perform)
        } else if !birdAway, speaking, let b = guide.bubble {
          GuideBubbleView(bubble: b, perform: perform)
        } else if let error = guide.error {
          Text(error).font(.caption).frame(maxWidth: 280, alignment: .trailing)
            .padding(9).background(.regularMaterial, in: RoundedRectangle(cornerRadius: 9))
        }
        Button {
          withAnimation(.easeOut(duration: 0.2)) { guide.toggleFromMenu(session: session) }
        } label: {
          GuideAvatar(mood: mood, still: AppPreferences.shared.tsugumiStill(reduceMotion: reduceMotion))
        }
        .buttonStyle(.plain)
        .opacity(birdAway ? 0 : 1)
        .onGeometryChange(for: CGRect.self) { $0.frame(in: .global) } action: { stage?.corner = $0 }
        .onDisappear { stage?.corner = .zero }
        .help("デモガイドを表示")
        .accessibilityLabel("ガイドのツグミ")
      }
    }
    .animation(.easeOut(duration: 0.2), value: panel)
    .animation(.easeOut(duration: 0.2), value: guide.bubble)
    .onChange(of: runKey, initial: true) { if let session { guide.observe(session, tab: tab) } }
    .onChange(of: tab?.id) { if let session { guide.observe(session, tab: tab) } }
  }

  private var perform: GuidePerformer {
    GuidePerformer(model: model, window: window, session: session, tab: tab, openWindow: openWindow, openSettings: openSettings)
  }

  /// What changes in the project that the guide follows during a tour.
  private var runKey: String {
    guard let s = session else { return "" }
    return "\(guide.tour?.path ?? "")|\(guide.tour?.started ?? false)|\(s.connected)|\(s.currentRunId ?? "")|\(s.runStatus.map { String(describing: $0.state) } ?? "")"
  }

  private var mood: GuideAvatar.Mood {
    if guide.error != nil { return .worried }
    if let s = session, s.runActive, let t = guide.tour, GuideController.same(t.path, s.identity.url) { return .watching }
    return .idle
  }
}

// MARK: - The bubble

/// What the bird says, with the replies to tap and the buttons that act.
struct GuideBubbleView: View {
  let bubble: GuideBubble
  let perform: GuidePerformer
  private var guide: GuideController { .shared }

  var body: some View {
    VStack(alignment: .leading, spacing: 8) {
      HStack(alignment: .top, spacing: 6) {
        Text(bubble.say ?? String(localized: "ここです")).fixedSize(horizontal: false, vertical: true)
        Spacer(minLength: 0)
        Button { guide.dismissBubble() } label: { Image(systemName: "xmark").font(.caption2.bold()).foregroundStyle(.secondary) }
          .buttonStyle(.plain).help("閉じる（ツグミは元の場所に戻ります）").accessibilityLabel("閉じる")
      }
      .font(.callout)
      if let detail = bubble.detail {
        DisclosureGroup("詳細") {
          ScrollView { Text(detail).frame(maxWidth: .infinity, alignment: .leading).textSelection(.enabled) }
            .frame(maxHeight: 140)
        }
        .font(.caption)
      }
      if !bubble.choices.isEmpty || !bubble.actions.isEmpty {
        GuideChoices(choices: bubble.choices, actions: bubble.actions, perform: perform)
      }
    }
    .padding(10)
    .frame(width: 300, alignment: .leading)
    .background(.regularMaterial, in: RoundedRectangle(cornerRadius: 12))
    .overlay(RoundedRectangle(cornerRadius: 12).strokeBorder(TsugumiPalette.rufous.opacity(0.45)))
    .shadow(color: .black.opacity(0.18), radius: 8, y: 3)
    .accessibilityElement(children: .contain)
    .accessibilityLabel(String(localized: "ツグミの吹き出し"))
  }
}

/// Fixed choices for the current step.
struct GuideChoices: View {
  let choices: [String]
  let actions: [GuideAction]
  let perform: GuidePerformer
  private var guide: GuideController { .shared }

  var body: some View {
    VStack(alignment: .leading, spacing: 6) {
      if !actions.isEmpty {
        HStack(spacing: 6) {
          ForEach(Array(actions.enumerated()), id: \.element.id) { i, a in
            if i == 0 {
              Button(a.label) { perform(a) }.buttonStyle(.borderedProminent).disabled(!perform.enabled(a))
            } else {
              Button(a.label) { perform(a) }.disabled(!perform.enabled(a))
            }
          }
        }
        .controlSize(.small)
      }
      if !choices.isEmpty {
        GuideFlow(spacing: 6) {
          ForEach(choices, id: \.self) { c in
            Button { guide.choose(c) } label: { GuideChip(text: c) }.buttonStyle(.plain)
          }
        }
      }
    }
  }
}

/// Choices wrap onto as many lines as they need.
struct GuideFlow: Layout {
  var spacing: CGFloat = 6

  func sizeThatFits(proposal: ProposedViewSize, subviews: Subviews, cache: inout ()) -> CGSize {
    let width = proposal.width ?? 260
    var x: CGFloat = 0, y: CGFloat = 0, line: CGFloat = 0, widest: CGFloat = 0
    for v in subviews {
      let s = v.sizeThatFits(.unspecified)
      if x > 0 && x + s.width > width { y += line + spacing; x = 0; line = 0 }
      x += s.width + spacing
      line = max(line, s.height)
      widest = max(widest, x - spacing)
    }
    return CGSize(width: min(width, widest), height: y + line)
  }

  func placeSubviews(in bounds: CGRect, proposal: ProposedViewSize, subviews: Subviews, cache: inout ()) {
    var x = bounds.minX, y = bounds.minY, line: CGFloat = 0
    for v in subviews {
      let s = v.sizeThatFits(.unspecified)
      if x > bounds.minX && x + s.width > bounds.maxX { y += line + spacing; x = bounds.minX; line = 0 }
      v.place(at: CGPoint(x: x, y: y), proposal: ProposedViewSize(s))
      x += s.width + spacing
      line = max(line, s.height)
    }
  }
}

/// Select a field or a Draft and open a demo.
private struct GuideOfferBubble: View {
  let perform: GuidePerformer
  @Environment(AppModel.self) private var model
  @State private var text = ""
  private var guide: GuideController { .shared }

  var body: some View {
    VStack(alignment: .leading, spacing: 8) {
      if let t = guide.tour {
        HStack {
          Text("デモ「\(t.title)」の案内は中断中").font(.caption)
          Spacer()
          Button("続ける") {
            if let url = guide.resumeTour() {
              if let session = perform.session, GuideController.same(url.path, session.identity.url) {
                guide.observe(session, tab: perform.tab)
              } else {
                perform.window?.openProject(url)
              }
            }
          }
          Button("終える") { guide.endTour() }
        }
        .controlSize(.small)
      }
      if let session = perform.session {
        HStack {
          if !guide.touring(session) {
            Button("このデモを案内") { guide.startHere(session, tab: perform.tab) }.disabled(!session.connected)
          }
          Button("ほかのデモ") { perform(GuideAction(kind: .showDemos, label: "")) }.disabled(session.runActive)
        }
        .controlSize(.small)
      } else {
        choices
      }
    }
    .font(.callout)
    .padding(10)
    .frame(width: 300, alignment: .leading)
    .background(.regularMaterial, in: RoundedRectangle(cornerRadius: 12))
    .overlay(RoundedRectangle(cornerRadius: 12).strokeBorder(TsugumiPalette.rufous.opacity(0.45)))
    .shadow(color: .black.opacity(0.18), radius: 8, y: 3)
  }

  @ViewBuilder private var choices: some View {
    switch guide.offerStep {
    case .start:
      Text("こんにちは、ツグミです。何をしてみますか？").fixedSize(horizontal: false, vertical: true)
      GuideFlow(spacing: 6) {
        chip(String(localized: "既にある Workflow を見る")) { guide.offerStep = .fields }
        chip(String(localized: "Draft を開く")) { guide.offerStep = .drafts }
      }
      Button("あとで") { guide.answerDemoOffer() }.controlSize(.small)
    case .fields:
      Text("どんな分野に興味がありますか？").fixedSize(horizontal: false, vertical: true)
      GuideFlow(spacing: 6) {
        ForEach(fields, id: \.self) { f in chip(f) { guide.offerStep = .field(f) } }
      }
      GuideReplyField(text: $text, placeholder: String(localized: "興味のあること（例: 画像処理）")) { guide.answerInterest($0) }
      HStack {
        Button("定番のデモを見る") { perform(GuideAction(kind: .openDemo, label: "", demo: "report")) }
        Button("戻る") { guide.offerStep = .start }
      }
      .controlSize(.small)
    case .field(let f):
      Text("「\(f)」のデモです。どれを見ますか？").fixedSize(horizontal: false, vertical: true)
      GuideFlow(spacing: 6) {
        ForEach(model.demos.filter { $0.field == f }) { d in chip(d.title) { guide.pickDemo(d) } }
      }
      Button("分野を選び直す") { guide.offerStep = .fields }.controlSize(.small)
    case .drafts:
      Text("どの Draft を開きますか？ 外部の AI に実装を依頼できます。").fixedSize(horizontal: false, vertical: true)
      GuideFlow(spacing: 6) {
        ForEach(model.demos.filter { $0.field == nil }) { d in chip(Self.short(d.title)) { guide.pickDemo(d) } }
      }
      Button("戻る") { guide.offerStep = .start }.controlSize(.small)
    }
  }

  /// The fields of the implemented demos, in the order of the list.
  private var fields: [String] {
    var out: [String] = []
    for f in model.demos.compactMap(\.field) where !out.contains(f) { out.append(f) }
    return out
  }

  /// A Draft's title without its " (Draft)": the question says it.
  nonisolated static func short(_ title: String) -> String {
    title.replacingOccurrences(of: "（Draft）", with: "").trimmingCharacters(in: .whitespaces)
  }

  private func chip(_ label: String, _ action: @escaping () -> Void) -> some View {
    Button(action: action) { GuideChip(text: label) }.buttonStyle(.plain)
  }
}

/// A reply to tap, as a small capsule.
struct GuideChip: View {
  let text: String
  var body: some View {
    Text(text).font(.callout).padding(.horizontal, 10).padding(.vertical, 4)
      .background(Capsule().fill(TsugumiPalette.rufous.opacity(0.14)))
      .overlay(Capsule().strokeBorder(TsugumiPalette.rufous.opacity(0.5)))
  }
}

/// A one-line answer to Tsugumi in its bubble (Return sends it).
struct GuideReplyField: View {
  @Binding var text: String
  let placeholder: String
  let send: (String) -> Void

  var body: some View {
    HStack(spacing: 4) {
      TextField(placeholder, text: $text)
        .textFieldStyle(.roundedBorder).controlSize(.small)
        .onSubmit(go)
        .accessibilityLabel(placeholder)
      Button(action: go) { Image(systemName: "arrow.up.circle.fill").foregroundStyle(TsugumiPalette.rufous) }
        .buttonStyle(.plain).disabled(text.trimmingCharacters(in: .whitespaces).isEmpty)
        .help("送信").accessibilityLabel("送信")
    }
  }

  private func go() {
    let t = text.trimmingCharacters(in: .whitespacesAndNewlines)
    guard !t.isEmpty else { return }
    text = ""
    send(t)
  }
}

// MARK: - The flight

/// The bird away from its home, over the whole window: it flies to what the
/// guide points at, perches beside it with its bubble, and flies home when
/// the bubble is closed. In a window without a home (a Card's settings) it
/// appears beside the target. Without motion it appears there instead of
/// flying.
struct GuideFlyer: View {
  @Environment(GuideStage.self) private var stage
  @Environment(\.guideWindow) private var window
  @Environment(\.openWindow) private var openWindow
  @Environment(\.openSettings) private var openSettings
  @Environment(\.accessibilityReduceMotion) private var reduceMotion
  @State private var feet: CGPoint?
  @State private var scale: CGFloat = 0.1
  @State private var flyingUntil = Date.distantPast
  @State private var arrived = false
  /// Facing left (mirrored).
  @State private var facingLeft = true
  /// Where the user dragged the perched bird (and its bubble) out of the way,
  /// for the target it stands by; a new target starts without it.
  @State private var nudge: (target: String, by: CGSize)?
  @GestureState private var drag: CGSize = .zero
  @State private var bubbleSize = CGSize(width: 300, height: 90)

  private var guide: GuideController { .shared }
  private var model: AppModel { .shared }
  private var still: Bool { AppPreferences.shared.tsugumiStill(reduceMotion: reduceMotion) }
  static let birdScale: CGFloat = 0.1

  /// How large the bird stands by what it points at. By a Card it goes with
  /// the Canvas, or it would stand over the Cards when zoomed out, but stays
  /// large enough to see and never grows past its own size. What is not on a
  /// Canvas has no zoom and leaves the bird as it is.
  static func perchScale(zoom: Double?) -> CGFloat {
    guard let zoom else { return birdScale }
    return birdScale * max(0.45, min(1, zoom))
  }

  /// What is pointed at while the bubble stands there (window coordinates).
  private var perch: GuideSpot? {
    guard guide.speaks(in: stage.project), let b = guide.bubble, let t = b.target, let p = stage.perch,
          guide.points(at: p.id) || p.id == t else { return nil }
    return p.spot
  }

  /// Where the bird goes: beside its target, or home. Home is where its
  /// home is shown now (nil: none yet; the bird waits where it is).
  private enum Goal: Equatable { case perch(CGPoint, scale: CGFloat, left: Bool), home(CGPoint?) }

  private func goal(_ o: CGPoint, _ size: CGSize) -> Goal {
    if let spot = perch {
      let r = spot.frame
      var p = feetPoint(r, origin: o, size: size)
      if let n = nudge, n.target == guide.bubble?.target { p.x += n.by.width; p.y += n.by.height }
      return .perch(p, scale: Self.perchScale(zoom: spot.zoom), left: r.midX > o.x + size.width / 2)
    }
    return .home(stage.corner == .zero ? nil : CGPoint(x: stage.corner.midX, y: stage.corner.maxY - 4))
  }

  var body: some View {
    GeometryReader { geo in
      let o = geo.frame(in: .global).origin
      let size = geo.size
      ZStack(alignment: .topLeading) {
        if stage.away, let f = feet {
          let left = facingLeft
          TimelineView(.animation(minimumInterval: 1 / 30, paused: still)) { ctx in
            let t = ctx.date.timeIntervalSinceReferenceDate
            let flying = ctx.date < flyingUntil
            Canvas { g, s in
              var pose = BirdPose()
              if flying { pose.flap = (sin(t * 22) + 1) / 2; pose.tilt = -0.1 }
              else if !still { pose.hop = CGFloat(max(0, sin(t * 2.4)) * 2); pose.blink = t.truncatingRemainder(dividingBy: 4.2) < 0.12 ? 1 : 0 }
              // As large as its frame is in a flight (a Canvas is not animated with it, and clips to it).
              TsugumiBird.draw(g, at: CGPoint(x: s.width / 2, y: s.height - 8), scale: s.width / 900, pose: pose)
            }
            .scaleEffect(x: left ? -1 : 1, y: 1)
          }
          .frame(width: 900 * scale, height: 640 * scale)
          .shadow(color: .black.opacity(0.25), radius: 3, y: 2)
          .contentShape(Rectangle())
          // Perched, it can be dragged out of the way (its bubble comes along).
          .gesture(DragGesture(minimumDistance: 3, coordinateSpace: .global)
            .updating($drag) { v, s, t in
              // Under the cursor exactly: no easing of the flights.
              t.animation = nil
              s = v.translation
            }
            .onEnded { v in
              guard let t = guide.bubble?.target else { return }
              let before = nudge?.target == t ? nudge!.by : .zero
              nudge = (t, CGSize(width: before.width + v.translation.width, height: before.height + v.translation.height))
              // Where it was let go, at once (not flown there).
              if let f = feet {
                var t = Transaction()
                t.disablesAnimations = true
                withTransaction(t) { feet = CGPoint(x: f.x + v.translation.width, y: f.y + v.translation.height) }
              }
            })
          .position(x: f.x - o.x, y: f.y - o.y - 320 * scale + 8)
          .offset(drag)
          .transaction { if drag != .zero { $0.animation = nil } }
          .allowsHitTesting(arrived)
          .help(arrived ? String(localized: "ドラッグで動かせます") : "")
          .accessibilityHidden(true)
          if arrived, perch != nil, let b = guide.bubble {
            GuideBubbleView(bubble: b, perform: GuidePerformer(model: model, window: window, session: guide.flyerSession,
                                                               tab: guide.flyerTab, openWindow: openWindow, openSettings: openSettings))
              .onGeometryChange(for: CGSize.self) { $0.size } action: { bubbleSize = $0 }
              .position(bubbleCenter(feet: CGPoint(x: f.x - o.x, y: f.y - o.y), left: left, in: size))
              .offset(drag)
              .transaction { if drag != .zero { $0.animation = nil } }
              .transition(.opacity.combined(with: .scale(scale: 0.9)))
          }
        }
      }
      .frame(width: size.width, height: size.height, alignment: .topLeading)
      .onChange(of: goal(o, size), initial: true) { _, g in fly(to: g) }
    }
    // Tsugumi opens what it shows (in the window of that project): a panel
    // under the canvas, the versions, or a Card's settings.
    .onChange(of: guide.openRequest, initial: true) { _, r in
      guard let r, window != nil, guide.speaks(in: stage.project), let s = guide.flyerSession else { return }
      guide.openRequest = nil
      if let p = GuideController.panel(r) { window?.showPanel(p); guide.actionFinished("open:" + r, project: s.identity.url.path); return }
      if r == "versions" { openWindow(id: "versions", value: ProjectRef(path: s.identity.url.path)); guide.actionFinished("open:" + r, project: s.identity.url.path); return }
      guard r.hasPrefix("card:") else { return }
      let path = String(r.dropFirst(5)).split(separator: "/").map(String.init)
      let k = s.instance(key(path)) != nil ? key(path) : key((guide.flyerTab?.scope ?? []) + path)
      guard s.instance(k) != nil else { return }
      openWindow(id: "card", value: CardRef(path: s.identity.url.path, card: k))
      guide.actionFinished("open:" + r, project: s.identity.url.path)
    }
  }

  private func fly(to goal: Goal) {
    let last = stage.lastCorner == .zero ? nil : CGPoint(x: stage.lastCorner.midX, y: stage.lastCorner.maxY - 4)
    let duration = still ? 0 : 0.9
    func go(_ p: CGPoint, scale s: CGFloat, then: @escaping @MainActor () -> Void) {
      flyingUntil = Date().addingTimeInterval(duration)
      withAnimation(still ? nil : .easeInOut(duration: duration)) { feet = p; scale = s }
      Task { @MainActor in
        try? await Task.sleep(for: .seconds(duration))
        if feet == p { then() }
      }
    }
    switch goal {
    case .perch(let p, let s, let left):
      // Already there (let go after a drag): it stays, no flight.
      if stage.away, feet == p, scale == s { return }
      if !stage.away {
        // From home, or (no home) right there.
        feet = last ?? p
        scale = Self.birdScale
        stage.away = true
      }
      arrived = false
      facingLeft = left
      go(p, scale: s) { withAnimation(.easeOut(duration: 0.2)) { arrived = true } }
    case .home(let home):
      guard stage.away else { return }
      arrived = false
      // The corner is being laid out. Stay in place until it is ready.
      guard let home else { return }
      facingLeft = home.x < (feet?.x ?? home.x)
      go(home, scale: Self.birdScale) { stage.away = false; facingLeft = true }
    }
  }

  /// Where the bird stands: on the top edge of the target, at its right end
  /// (its left end near the window's right edge), inside the window.
  private func feetPoint(_ r: CGRect, origin o: CGPoint, size: CGSize) -> CGPoint {
    let right = r.maxX + 40 < o.x + size.width - 40
    let x = right ? r.maxX + 18 : r.minX - 18
    return CGPoint(x: min(max(x, o.x + 40), o.x + size.width - 40), y: min(max(r.minY + 10, o.y + 70), o.y + size.height - 10))
  }

  private func bubbleCenter(feet f: CGPoint, left: Bool, in size: CGSize) -> CGPoint {
    let w = bubbleSize.width, h = bubbleSize.height
    var x = f.x + (left ? w / 2 - 30 : -w / 2 + 30)
    var y = f.y + 14 + h / 2
    if y + h / 2 > size.height - 8 { y = f.y - 70 - h / 2 }
    x = min(max(x, w / 2 + 8), size.width - w / 2 - 8)
    y = min(max(y, h / 2 + 8), size.height - h / 2 - 8)
    return CGPoint(x: x, y: y)
  }

}

/// What a button of the guide does, with the app's own controls in this window.
@MainActor
struct GuidePerformer {
  let model: AppModel
  let window: GuideWindowActions?
  let session: ProjectSession?
  let tab: WorkflowTab?
  let openWindow: OpenWindowAction
  let openSettings: OpenSettingsAction
  private var guide: GuideController { .shared }

  func callAsFunction(_ a: GuideAction) {
    switch a.kind {
    case .openDemo:
      openDemo(a.demo ?? "report")
    case .showDemos:
      guide.demosRequested = true
      if session != nil { window?.home() }
      guide.actionFinished("show_demos", project: session?.identity.url.path)
    case .run:
      guard let s = session, tab != nil, s.connected, !s.runActive else { return }
      RunActions.runAll(s)
      guide.actionFinished("run_requested", project: s.identity.url.path)
    case .stop:
      guard let s = session, s.runActive else { return }
      Task { await s.cancelRun(); guide.actionFinished("stop_requested", project: s.identity.url.path) }
    case .openCard:
      guard let s = session, let id = a.card else { return }
      let scope = tab?.scope ?? []
      let k = s.instance(key(scope + [id])) != nil ? key(scope + [id]) : key([id])
      guard s.instance(k) != nil else { return }
      openWindow(id: "card", value: CardRef(path: s.identity.url.path, card: k))
      guide.actionFinished("open_card", project: s.identity.url.path)
    case .openSettings:
      UserDefaults.standard.set(ApplicationSettings.Category.connections.rawValue, forKey: "settings.category")
      openSettings()
      guide.actionFinished("open_settings")
    case .newProject:
      window?.newProject()
      guide.actionFinished("new_project_requested")
    case .home:
      window?.home()
      guide.actionFinished("home")
    }
  }

  /// A button that cannot do anything now is shown but disabled (a run while one runs, ...).
  func enabled(_ a: GuideAction) -> Bool {
    switch a.kind {
    case .run: return session.map { $0.connected && !$0.runActive } ?? false
    case .stop: return session?.runActive ?? false
    case .openCard: return session != nil
    case .home, .showDemos: return !(session?.runActive ?? false)
    default: return true
    }
  }

  private func openDemo(_ id: String) {
    guard let demo = model.demos.first(where: { $0.id == id }) ?? model.demos.first(where: { $0.id == "report" }) else { return }
    Task {
      do {
        let url = try await model.copyDemo(demo)
        guide.startTour(demo, copy: url)
        window?.openProject(url)
        guide.actionFinished("open_demo", project: url.path)
      } catch {
        guide.actionFinished("open_demo_failed")
        model.error = "\(error)"
      }
    }
  }
}

// MARK: - The bird

/// The guide's bird hops while a demo runs.
struct GuideAvatar: View {
  enum Mood { case idle, watching, worried }
  let mood: Mood
  let still: Bool

  var body: some View {
    TimelineView(.animation(minimumInterval: 1 / 30, paused: still)) { ctx in
      let t = still ? 0 : ctx.date.timeIntervalSinceReferenceDate
      Canvas { g, size in
        TsugumiBird.draw(g, at: CGPoint(x: size.width * 0.47, y: size.height * 0.82), scale: 0.066, pose: pose(t))
      }
      .scaleEffect(x: -1, y: 1)  // facing the window's content
    }
    .frame(width: 52, height: 52)
    .background(Circle().fill(TsugumiPalette.cream))
    .overlay(Circle().strokeBorder(mood == .worried ? Color.orange : TsugumiPalette.rufous.opacity(0.7), lineWidth: 1.5))
    .shadow(color: .black.opacity(0.2), radius: 4, y: 2)
    .contentShape(Circle())
  }

  private func pose(_ t: Double) -> BirdPose {
    var p = BirdPose()
    let blinkPhase = t.truncatingRemainder(dividingBy: 4.2)
    p.blink = blinkPhase < 0.12 ? 1 : 0
    switch mood {
    case .idle:
      p.squash = CGFloat(sin(t * 1.6) * 0.02)
    case .watching:
      p.hop = CGFloat(max(0, sin(t * 5.5)) * 4)
      p.flap = max(0, sin(t * 11)) * 0.5
    case .worried:
      p.tilt = -0.12
      p.squash = 0.06
    }
    return p
  }
}
