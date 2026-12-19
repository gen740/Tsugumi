import AppKit
import SwiftUI
import TsugumiAgentClient
import TsugumiRPC
import TsugumiViewPresentation

/// The canvas of one scope: grid, groups, connections, Cards, sticky notes
/// with pan/zoom, selection, wiring and drag & drop.
/// Inside a Card in Card, the outer Card's inputs and outputs are drawn as
/// bars above and below the inner graph.
struct GraphCanvas: View {
  @Environment(\.invocationHighlights) private var invocationHighlights
  @Environment(\.openWindow) private var openWindow
  @Environment(AppPreferences.self) private var prefs
  @Environment(\.colorScheme) private var colorScheme
  private var panelImages: [UUID: NSImage]?
  @Bindable var workspace: Workspace
  let session: ProjectSession
  @Bindable var tab: WorkflowTab
  let showsCardViews: Bool
  private struct PendingPosition {
    let operation: UUID
    let point: CGPoint
  }

  @State private var pendingCards: [CardKey: PendingPosition] = [:]
  @State private var pendingNotes: [String: PendingPosition] = [:]
  @State private var frontCardView: UUID?
  @State private var drag: (key: CardKey, offset: CGSize)?
  @State private var boundaryDrag: (input: Bool, offset: CGSize)?
  /// A junction being dragged (screen translation); saved once, on release.
  @State private var junctionDrag: (card: CardKey, port: String, offset: CGSize)?
  /// A wire being drawn from a port: from an output (to an input), or from
  /// an input back to an output (`toInput` false).
  @State private var pending: (from: (CardKey, String), point: CGPoint, fromOutput: Bool)?
  @State private var panStart: (x: Double, y: Double)?
  @State private var marquee: (start: CGPoint, end: CGPoint)?
  @State private var zoomStart: Double?
  @State private var size: CGSize = .zero
  @State private var templatePlacement: TemplatePlacement?
  @State private var editingNote: String?
  @State private var editingGroup: String?
  @State private var hover: HoverTarget?
  @State private var hoverAt: CGPoint = .zero
  /// Where the pointer last was over the canvas (a menu adds there).
  @State private var pointer: CGPoint = .zero
  @State private var bubbleSize = CGSize(width: 300, height: 120)
  @State private var bubbleScrolls = false
  @State private var hoverTask: Task<Void, Never>?
  @State private var pendingHover: HoverTarget?
  @State private var findText: String?
  @FocusState private var findFocused: Bool
  /// The canvas has the keyboard focus: its single-key shortcuts work.
  @FocusState private var canvasFocused: Bool

  private var scopeKey: CardKey { key(tab.scope) }
  /// A sticky note being dragged (screen translation); saved once, on release.
  @State private var noteDrag: (id: String, by: CGSize)?
  /// The selection being moved from one of its notes (screen translation); saved once, on release.
  @State private var selectionDrag: CGSize?
  /// Laid out again when this changes (the zoom has stopped, or a pan went far: CanvasPanHost).
  @State private var redrawn = 0
  @State private var arrangingPanelsIn: CardKey?

  /// The wires' paths as last routed. Routing is by far the costliest part of
  /// a pass (seconds, with a couple of hundred wires), and most passes change
  /// nothing it depends on (the Cards' and ports' places). When it is
  /// quick it is done in the pass, so the wires of a Card being dragged follow
  /// it; when it is not, it is done off the main thread: until it is, the
  /// wires whose ends have not moved keep their paths and the others are
  /// plain curves, and `onRouted` then has the canvas drawn with the new ones.
  private final class Routes {
    private struct Inputs: Equatable {
      struct Ends: Equatable {
        let a: CGPoint
        let b: CGPoint
      }
      let obstacles: [CGRect]
      let ends: [Ends]

      func route() -> [Path] {
        var router = WireRouter(obstacles: obstacles)
        return router.routeAll(ends.map { ($0.a, $0.b) })
      }
    }
    /// What `routed` was made from, and how long that took.
    private var made: Inputs?
    private var routed: [Path] = []
    private var seconds = 0.0
    private var wanted: Inputs?
    private var working = false
    private var onRouted: (() -> Void)?
    /// Within this, routing is done in the pass.
    private static let quick = 0.006

    func paths(obstacles: [CGRect], ends: [(a: CGPoint, b: CGPoint)], onRouted: @escaping () -> Void) -> [Path] {
      let inputs = Inputs(obstacles: obstacles, ends: ends.map { Inputs.Ends(a: $0.a, b: $0.b) })
      if inputs == made {
        wanted = nil
        self.onRouted = nil
        return routed
      }
      // A fast previous scene is no bound on the cost of a newly opened graph.
      if ends.isEmpty || (ends.count <= 8 && obstacles.count <= 12 && (made == nil || seconds < Self.quick)) {
        let start = ContinuousClock.now
        routed = inputs.route()
        seconds = Self.seconds(ContinuousClock.now - start)
        made = inputs
        wanted = nil
        self.onRouted = nil
        return routed
      }
      wanted = inputs
      self.onRouted = onRouted
      work()
      let plain = WireRouter(obstacles: [])
      return inputs.ends.indices.map { i in
        if let made, i < made.ends.count, i < routed.count, made.ends[i] == inputs.ends[i] { return routed[i] }
        return plain.curve(inputs.ends[i].a, inputs.ends[i].b)
      }
    }

    /// One routing at a time; what is wanted by the time it ends, if it changed meanwhile, is routed next.
    private func work() {
      guard !working, let inputs = wanted, inputs != made else { return }
      working = true
      Task.detached(priority: .userInitiated) {
        let start = ContinuousClock.now
        let paths = inputs.route()
        let took = Self.seconds(ContinuousClock.now - start)
        await MainActor.run {
          self.working = false
          if self.wanted == inputs {
            self.routed = paths
            self.made = inputs
            self.seconds = took
            self.wanted = nil
            let notify = self.onRouted
            self.onRouted = nil
            notify?()
          }
          self.work()
        }
      }
    }

    /// For the debug panel's canvas state: what the last routing took, and whether one is under way.
    var lastSeconds: Double { seconds }
    var busy: Bool { working }
    var pending: Bool { wanted != nil }

    private nonisolated static func seconds(_ d: Duration) -> Double {
      Double(d.components.seconds) + Double(d.components.attoseconds) / 1e18
    }
  }
  @State private var routes = Routes()
  // Place panels against the graph alone so a previous panel position
  // cannot influence its next placement when Arrange is repeated.
  @State private var placementRoutes = Routes()
  /// How far beyond the canvas, on every side, the content is laid out (CanvasPanHost).
  private static let overscan: CGFloat = 300
  /// Child view builders may be evaluated later by the hosting view. Capture
  /// the camera for their layout so the host applies the live transform once.
  private var layoutCamera: (x: Double, y: Double, zoom: Double)?
  /// The camera as it is now, read without observing it: the content is laid
  /// out for the camera of when the body last ran, and CanvasPanHost shows it
  /// through the camera of the moment.
  var camera: (x: Double, y: Double, zoom: Double) { layoutCamera ?? currentCamera }
  private var currentCamera: (x: Double, y: Double, zoom: Double) { session.cameraUnobserved(scopeKey) ?? (40, 40, 1) }

  private final class LayoutPass {
    private(set) var count = 0

    func next() -> Int {
      count += 1
      return count
    }
  }
  @State private var layoutPass = LayoutPass()

  /// How far the window's bars and capsules reach over the canvas's top.
  private let topControlsHeight: CGFloat
  private let bottomControlsHeight: CGFloat

  init(workspace: Workspace, session: ProjectSession, tab: WorkflowTab, showsCardViews: Bool = false,
       topControlsHeight: CGFloat = 0, bottomControlsHeight: CGFloat = 0) {
    self.workspace = workspace
    self.session = session
    self.tab = tab
    self.showsCardViews = showsCardViews
    self.topControlsHeight = topControlsHeight
    self.bottomControlsHeight = bottomControlsHeight
  }
  private var cam: CanvasCamera { CanvasCamera(x: camera.x, y: camera.y, zoom: camera.zoom) }

  private struct MeasuredCard {
    let data: CardNodeData
    let geometry: CardGeometry
    let position: CGPoint
  }
  private var measuredCards: [CardKey: MeasuredCard] = [:]

  private var settledLayout: GraphCanvas {
    var layout = self
    layout.layoutCamera = currentCamera
    // The nodes, both ends of every wire and hit testing share this pass's
    // measurements. Rebuild them together when the observed session changes.
    let wiring = session.canvasWiring(in: tab.scope)
    let waiting = session.draftWaiting(in: tab.scope)
    for k in cardKeys {
      let data = session.nodeData(k, wiring: wiring[k] ?? CardWiring(), waiting: waiting)
      layout.measuredCards[k] = MeasuredCard(data: data, geometry: CardGeometry(data), position: session.placedPosition(k))
    }
    return layout
  }

  /// What new view panels are placed again for: new views, another canvas, its Cards loaded.
  private struct CardViewPlacing: Equatable {
    let openings: [UUID]
    let folded: Set<UUID>
    let scope: CardKey
    let cards: [CardKey]
    let ready: Bool
  }

  private struct ScopeOpening: Equatable {
    let scope: CardKey
    let cards: [CardKey]
    let ready: Bool
  }

  var body: some View {
    GeometryReader { geo in
      let _ = redrawn
      let hoverViewport = CGSize(width: geo.size.width, height: max(1, geo.size.height - bottomControlsHeight))
      let opening = ScopeOpening(scope: scopeKey, cards: cardKeys,
                                 ready: session.connected && geo.size.width > 0 && geo.size.height > 0)
      let settled = settledLayout
      let routed = settled.routedWires()
      let layer = settled.canvasLayer(routed)
      let pass = layoutPass.next()
      ZStack(alignment: .topLeading) {
        background
        CanvasPanHost(session: session, scope: scopeKey, base: settled.cam, pass: pass, margin: Self.overscan,
                      solid: settled.solid(routed), onSettled: { redrawn += 1 }) {
          layer
        }
        // In the view's own space (where the pointer is), not the canvas's.
        if let p = pending {
          Path { path in
            path.move(to: screen(portWorld(p.from.0, p.from.1, output: p.fromOutput)))
            path.addLine(to: p.point)
          }
          .stroke(Color.accentColor, style: StrokeStyle(lineWidth: 2, dash: [6, 4]))
          .allowsHitTesting(false)
        }
        if let m = marquee {
          let r = CGRect(x: min(m.start.x, m.end.x), y: min(m.start.y, m.end.y), width: abs(m.end.x - m.start.x), height: abs(m.end.y - m.start.y))
          Rectangle().fill(Color.accentColor.opacity(0.08)).overlay(Rectangle().strokeBorder(Color.accentColor.opacity(0.6)))
            .frame(width: r.width, height: r.height).offset(x: r.minX, y: r.minY)
            .allowsHitTesting(false)
        }
        if let hover, !interacting {
          HoverBubble(content: hoverContent(hover), viewport: hoverViewport) { bubbleScrolls = $0 }
            .id(hover)
            .fixedSize()
            .onGeometryChange(for: CGSize.self) { $0.size } action: { bubbleSize = $0 }
            .position(bubbleFrame(in: hoverViewport).center)
            .allowsHitTesting(bubbleScrolls)
            .transition(.opacity)
        }
        if findText != nil { findBox.padding(.top, topControlsHeight + 8).frame(maxWidth: .infinity, alignment: .top) }
        if debug.showCanvasStats {
          canvasStats(routed)
            .padding(.leading, 10).padding(.top, topControlsHeight + 8)
            .frame(maxWidth: .infinity, maxHeight: .infinity, alignment: .topLeading)
            .allowsHitTesting(false)
        }
        // ⌘I: details of the selected Card without the pointer.
        Button("") { showDetailsForSelection() }
          .shortcut(.showDetails)
          .opacity(0).frame(width: 0, height: 0).accessibilityHidden(true)
      }
      .coordinateSpace(name: "canvas")
      .clipped()
      .onContinuousHover(coordinateSpace: .named("canvas")) { phase in
        switch phase {
        case .active(let p):
          pointer = p
          if hover != nil, bubbleScrolls,
             bubbleFrame(in: hoverViewport).insetBy(dx: -Self.bubbleGap, dy: -Self.bubbleGap).contains(p) { return }
          settled.trackHover(p, routed: routed)
        case .ended: clearHover()
        }
      }
      .overlay(ScrollCatcher(scrollIn: hover != nil && bubbleScrolls ? bubbleFrame(in: hoverViewport) : nil) { dx, dy, zoomDelta, at in
        clearHover()
        if zoomDelta != 0 { zoom(by: 1 + zoomDelta, around: at) } else {
          var c = camera
          c.x += dx
          c.y += dy
          session.cameras[scopeKey] = c
        }
        saveView()
      })
      .gesture(MagnifyGesture().onChanged { v in
        if zoomStart == nil { zoomStart = camera.zoom }
        // Pinch zooms around where the fingers are.
        setZoom((zoomStart ?? 1) * v.magnification, around: v.startLocation)
      }.onEnded { _ in
        zoomStart = nil
        saveView()
      })
      .onDeleteCommand { deleteSelection() }
      // Keyboard focus for the single-key shortcuts (S, A, L, …): taken by a
      // click on the canvas, given up to any text field.
      .focusable()
      .focusEffectDisabled()
      .focused($canvasFocused)
      .focusedSceneValue(\.canvasFocused, canvasFocused)
      .simultaneousGesture(TapGesture().onEnded { canvasFocused = true })
      .onChange(of: canvasFocused, initial: true) { _, f in UIScript.shared.canvasFocused = f }
      .onKeyPress(keys: [.delete, .deleteForward]) { _ in
        deleteSelection()
        return .handled
      }
      .dropDestination(for: String.self) { items, loc in
        guard session.isEditable else { return false }
        var placed: [CardKey] = []
        var accepted = false
        for (i, item) in items.enumerated() {
          let w = world(loc)
          let at = CGPoint(x: w.x + Double(i) * 24, y: w.y + Double(i) * 24)
          if let id = DefinitionDrag.id(item) {
            placed.append(session.placeDefinition(id, at: at))
          } else if item.hasPrefix(DefinitionDrag.externalDefinitionPrefix) {
            let parts = item.dropFirst(DefinitionDrag.externalDefinitionPrefix.count).split(separator: "\n").map(String.init)
            guard parts.count == 2 else { continue }
            Task { if let k = await session.placeDefinitionCopy(prefix: parts[0], id: parts[1], in: tab.scope, at: at) { tab.selection = [k] } }
            accepted = true
          } else if item.hasPrefix(DefinitionDrag.externalPrefix) {
            let from = String(item.dropFirst(DefinitionDrag.externalPrefix.count))
            Task { if let k = await session.placeExternalCopy(from: from, in: tab.scope, at: at) { tab.selection = [k] } }
            accepted = true
          }
        }
        if !placed.isEmpty { tab.selection = Set(placed) }
        return !placed.isEmpty || accepted
      }
      .task(id: opening) { await frameOpening(opening, in: geo.size) }
      .task(id: snapshotTarget) { await serveSnapshots() }
      .onChange(of: geo.size, initial: true) { old, new in
        size = new
        frameAfterResize(from: old, to: new)
      }
      .task(id: CardViewPlacing(openings: cardViewOpenings.map(\.id), folded: workspace.foldedCardViews,
                                scope: scopeKey, cards: cardKeys,
                                ready: geo.size.width > 0 && geo.size.height > 0)) {
        // A canvas just entered can still be computing its Cards' default positions.
        let shown = Set(cardKeys)
        for opening in shownCardViewOpenings where CardViewPanelPlacer.scope(of: opening.card) == scopeKey
          && workspace.cardViewPlacements[opening.id] == nil && shown.contains(key(opening.card)) {
          _ = await session.waitForPlacement(key(opening.card))
          if Task.isCancelled { return }
        }
        placeNewCardViews(in: geo.size)
      }
      .onReceive(NotificationCenter.default.publisher(for: .canvasFitAll)) { n in
        if (n.object as? UUID) == tab.id || n.object == nil { fitAll() }
      }
      // After Arrange the view shows the arranged graph, not where it was.
      .onReceive(NotificationCenter.default.publisher(for: .canvasArranged)) { n in
        if (n.object as? ProjectSession) === session, (n.userInfo?["scope"] as? [String]) == tab.scope {
          let arranged = settledLayout
          arranged.placeNewCardViews(in: geo.size, afterArrange: true)
          arranged.fitAll()
          arrangingPanelsIn = placementRoutes.pending && !shownCardViewOpenings.isEmpty ? scopeKey : nil
        }
      }
      // Large graphs initially draw provisional wires. Check the panels once
      // against the finished routes before framing the final arrangement.
      .onChange(of: redrawn) { _, _ in
        guard let scope = arrangingPanelsIn, !placementRoutes.pending else { return }
        arrangingPanelsIn = nil
        guard scope == scopeKey else { return }
        let arranged = settledLayout
        arranged.placeNewCardViews(in: geo.size, afterArrange: true)
        arranged.fitAll()
      }
      .onReceive(NotificationCenter.default.publisher(for: .canvasAddNote)) { n in
        if (n.object as? UUID) == tab.id { addNote() }
      }
      .onReceive(NotificationCenter.default.publisher(for: .canvasAddBuiltin), perform: addBuiltinFromToolbar)
      .sheet(item: $templatePlacement) { placement in
        TemplatePicker(session: session, placement: placement)
      }
      .modifier(CommandHandlers(canvas: self))
      .overlay(alignment: .topLeading) {
        if let draft = session.inlineDraft {
          RevisionEditNotice(edit: draft.revision, text: { draft.content },
            overwrite: { Task { _ = await session.finishDraftEdit(overwrite: true) } },
            reload: { Task { await session.startDraftEdit(draft.card, revision: draft.revision) } })
            .padding(12).frame(maxWidth: 520)
        }
      }
      .sheet(item: Binding(get: { editingNote.map(IdBox.init) }, set: { editingNote = $0?.id })) { box in
        NoteEditor(session: session, noteId: box.id)
      }
      .sheet(item: Binding(get: { editingGroup.map(IdBox.init) }, set: { editingGroup = $0?.id })) { box in
        GroupEditor(session: session, scope: tab.scope, groupId: box.id)
      }
    }
  }

  private func addBuiltinFromToolbar(_ n: Notification) {
    guard (n.object as? UUID) == tab.id else { return }
    let at = world(CGPoint(x: size.width / 2 - 120, y: size.height / 2 - 60))
    if let raw = n.userInfo?["template"] as? String, let kind = DefinitionTemplate(rawValue: raw) {
      addBuiltin(kind, at: at)
    } else {
      templatePlacement = TemplatePlacement(scope: tab.scope, point: at)
    }
  }

  private func canvasLayer(_ routed: [RoutedWire]) -> some View {
    // The wires are drawn over the whole of it; the rest is placed in the canvas's own part.
    let m = panelImages == nil ? Self.overscan : 0
    let toLayer = cam.transform.concatenating(CGAffineTransform(translationX: m, y: m))
    return ZStack(alignment: .topLeading) {
      ZStack(alignment: .topLeading) {
        ForEach(session.groups(in: tab.scope).compactMap { $0["id"]?.string }, id: \.self) { id in
          groupFrame(id)
        }
      }
      .frame(maxWidth: .infinity, maxHeight: .infinity, alignment: .topLeading)
      .padding(m)
      // Which Card each view panel belongs to: under the wires, quieter than them.
      CardViewLinkLayer(links: cardViewLinks, transform: toLayer, zoom: camera.zoom)
      WireLayer(wires: routed.map {
        let path = $0.path.applying(toLayer)
        let count = $0.count.map { "×\($0)" } ?? ($0.executionList && $0.fork == nil && session.runActive ? "×?" : nil)
        return WireDraw(path: path, style: $0.style, dotted: $0.dotted, executionList: $0.executionList,
                        countLabel: count, countAt: count == nil ? nil : path.midPoint, thread: $0.thread, fork: $0.fork?.applying(toLayer))
      },
                animate: panelImages == nil && prefs.animateLines && session.runActive,
                zoom: camera.zoom, presences: panelImages == nil ? session.presences : [])
      ZStack(alignment: .topLeading) { panned(routed) }
        .frame(maxWidth: .infinity, maxHeight: .infinity, alignment: .topLeading)
        .coordinateSpace(name: "canvas")
        .padding(m)
      if debug.showHitAreas { hitAreaLayer(routed, transform: toLayer) }
    }
  }

  /// What moves with the canvas, above the wires: laid out for the camera of this pass (CanvasPanHost).
  @ViewBuilder private func panned(_ routed: [RoutedWire]) -> some View {
    if let b = boundary { boundaryBars(b) }
    ForEach(junctionPoints()) { j in junctionView(j, style: junctionStyle(j, routed)) }
    ForEach(cardKeys, id: \.self) { k in
      if let card = measuredCards[k] { cardView(k, card: card) }
    }
    ForEach(session.notes(in: tab.scope).compactMap { n in n["id"]?.string.map { (id: $0, note: n) } }, id: \.id) { item in
      noteView(item.id, note: item.note)
    }
    canvasCardViews
    // The Agent at work: threads being drawn and the tsugumi.
    // (one bird per helper while the Agent has work delegated)
    ForEach(Array((panelImages == nil ? session.presences : []).enumerated()), id: \.offset) { _, p in
      // One Tsugumi: while the guide's bird is out here (demo mode), the Agent's bird is not drawn too.
      PresenceLayer(presence: p, geometry: presenceGeometry(routed),
                    avatar: GuideController.shared.birdAway(session.identity.url.path) ? .none : prefs.agentAvatar,
                    lead: p === session.presence && !session.helperPresences.isEmpty)
    }
    if let i = tab.selectedConnection, let mid = routed.first(where: { $0.connection == i })?.path.applying(cam.transform).midPoint {
      Button { if session.isEditable { session.removeConnection(at: i, in: tab.scope); tab.selectedConnection = nil } } label: {
        Label("切断", systemImage: "scissors").font(.caption)
      }
      .buttonStyle(.borderedProminent).controlSize(.small)
      .disabled(!session.isEditable)
      .position(mid)
    }
  }

  /// The views open as panels, folded ones included.
  private var cardViewOpenings: [CardViewOpening] {
    showsCardViews ? session.cardViews.panelOpenings : []
  }

  private var shownCardViewOpenings: [CardViewOpening] {
    CardViewPanelPlacer.shown(cardViewOpenings, folded: workspace.foldedCardViews)
  }

  private var canvasCardViewRects: [(CardViewOpening, CGRect)] {
    shownCardViewOpenings.compactMap { opening in
      guard let placement = workspace.cardViewPlacements[opening.id], placement.scope == scopeKey else { return nil }
      return (opening, placement.rect)
    }
  }

  /// A line from each view panel in this scope to its Card, when the Card is on this canvas.
  private var cardViewLinks: [CardViewLink] {
    let shown = Set(cardKeys)
    return CardViewLink.links(canvasCardViewRects.map { (id: $0.0.id, card: key($0.0.card), rect: $0.1) }) {
      shown.contains($0) ? outlineRect($0) : nil
    }
  }

  /// Place the new view panels whose Cards are on this canvas: each beside
  /// its Card, clear of the Cards, wires, notes and panels here. Arrange
  /// regroups all visible panels by their Card at its new position.
  private func placeNewCardViews(in viewport: CGSize, afterArrange: Bool = false) {
    guard showsCardViews, viewport.width > 0, viewport.height > 0 else { return }
    let kept = CardViewPanelPlacer.kept(workspace.cardViewPlacements, for: cardViewOpenings)
    let folded = workspace.foldedCardViews.intersection(cardViewOpenings.map(\.id))
    if folded != workspace.foldedCardViews { workspace.foldedCardViews = folded }
    let openings = shownCardViewOpenings
    let shown = Set(cardKeys)
    let wanted = openings.contains { kept[$0.id] == nil && CardViewPanelPlacer.scope(of: $0.card) == scopeKey }
    guard (wanted || afterArrange), !openings.isEmpty, !shown.isEmpty else {
      if kept.count != workspace.cardViewPlacements.count { workspace.cardViewPlacements = kept }
      return
    }
    let settled = measuredCards.isEmpty ? settledLayout : self
    let clearance = CardViewPanelPlacer.clearance
    var rects = cardKeys.map { settled.cardRect($0).insetBy(dx: -14 - clearance, dy: -14 - clearance) }
    rects += session.notes(in: tab.scope).map { settled.noteRect($0).insetBy(dx: -clearance, dy: -clearance) }
    rects += session.groups(in: tab.scope).map { settled.groupRect($0).insetBy(dx: -clearance, dy: -clearance) }
    if let b = settled.boundary { rects += [b.top, b.bottom] }
    let obstacles = CardViewPanelPlacer.Obstacles(rects: rects, wires: settled.routedWires(placingPanels: true).map(\.path))
    // Anchor orphaned views to the arranged graph on Arrange so that fitting
    // the camera afterwards cannot shift them on the next Arrange.
    let middle = afterArrange ? cardKeys.reduce(CGRect.null) { $0.union(settled.cardRect($1)) }.center
      : world(CGPoint(x: viewport.width / 2, y: viewport.height / 2))
    workspace.cardViewPlacements = CardViewPanelPlacer.placeNew(
      openings, in: scopeKey, placements: kept,
      cardRect: { shown.contains($0) ? settled.outlineRect($0) : CGRect(origin: middle, size: .zero) },
      obstacles: obstacles, afterArrange: afterArrange)
  }

  @ViewBuilder private var canvasCardViews: some View {
    ForEach(canvasCardViewRects, id: \.0.id) { opening, rect in
      CanvasCardPanel(presentation: session.cardViews, opening: opening, size: rect.size, zoom: camera.zoom, onPress: {
        frontCardView = opening.id
        clearHover()
      }, onDrag: { by in
        moveCardView(opening.id, from: rect.origin, by: by)
      }, onRelease: { by in
        moveCardView(opening.id, from: rect.origin, by: by)
      }, snapshot: panelImages?[opening.id])
      .position(screen(rect.center))
      .zIndex(frontCardView == opening.id ? 2 : 1)
    }
  }

  private func moveCardView(_ id: UUID, from origin: CGPoint, by delta: CGSize) {
    guard var placement = workspace.cardViewPlacements[id] else { return }
    let zoom = currentCamera.zoom
    placement.rect.origin = CGPoint(x: origin.x + delta.width / zoom, y: origin.y + delta.height / zoom)
    workspace.cardViewPlacements[id] = placement
  }

  /// A point the content reports (in the terms of the pass that laid it out) as the canvas shows it now.
  private func live(_ p: CGPoint) -> CGPoint {
    let base = camera, now = currentCamera
    let scale = now.zoom / base.zoom
    return CGPoint(x: p.x * scale + now.x - base.x * scale, y: p.y * scale + now.y - base.y * scale)
  }

  // MARK: - Debug

  /// The debug panel's options (presentation only).
  private var debug: DebugOptions { DebugOptions.shared }

  /// What takes a click, drawn over the canvas (debug panel): the rectangles
  /// where the content takes the mouse at all (gray), each Card's hit shape
  /// (blue) and the band around each wire that selects it (orange).
  private func hitAreaLayer(_ routed: [RoutedWire], transform: CGAffineTransform) -> some View {
    let solidRects = solid(routed).map { Path($0).applying(transform) }
    let band = 2 * wireTolerance * camera.zoom
    let wires = routed.filter { $0.connection != nil }.map {
      $0.path.applying(transform).strokedPath(StrokeStyle(lineWidth: band, lineCap: .round, lineJoin: .round))
    }
    let cards = cardKeys.map { k in
      let o = origin(k).applying(transform)
      return CardNodeView.hitShape(measuredCards[k]?.data ?? session.nodeData(k, wiring: CardWiring()), zoom: camera.zoom, newPorts: session.isEditable)
        .applying(CGAffineTransform(translationX: o.x, y: o.y))
    }
    return Canvas { ctx, _ in
      for r in solidRects { ctx.stroke(r, with: .color(.gray.opacity(0.7)), style: StrokeStyle(lineWidth: 1, dash: [4, 3])) }
      for w in wires { ctx.fill(w, with: .color(.orange.opacity(0.28))) }
      for c in cards {
        ctx.fill(c, with: .color(.blue.opacity(0.18)))
        ctx.stroke(c, with: .color(.blue.opacity(0.8)), lineWidth: 1)
      }
    }
    .allowsHitTesting(false)
  }

  /// The canvas's state in a corner (debug panel).
  private func canvasStats(_ routed: [RoutedWire]) -> some View {
    let c = camera
    let wires = routed.filter { $0.connection != nil }.count, trunks = routed.filter(\.trunk).count
    let lines = [
      String(format: "zoom %.3f · camera %.0f, %.0f · view %.0f×%.0f", c.zoom, c.x, c.y, size.width, size.height),
      "cards \(cardKeys.count) · wires \(wires) (+\(routed.count - wires - trunks) boundary, \(trunks) trunk segments) · notes \(noteIds.count)",
      String(format: "routing %.1f ms%@ · pass %d", routes.lastSeconds * 1000, routes.busy ? " (routing…)" : "", layoutPass.count),
      "scope /\(tab.scope.joined(separator: "/")) · selection \(tab.selection.count) · wire \(tab.selectedConnection.map(String.init) ?? "-")",
    ]
    return VStack(alignment: .leading, spacing: 1) {
      ForEach(lines, id: \.self) { Text(verbatim: $0) }
    }
    .font(.caption2.monospaced())
    .padding(6)
    .background(.regularMaterial, in: RoundedRectangle(cornerRadius: 6))
  }

  /// What of the content takes the mouse (world units, with room for ports and handles): CanvasPanHost.
  private func solid(_ routed: [RoutedWire]) -> [CGRect] {
    var rects = cardKeys.map { cardRect($0).insetBy(dx: -14, dy: -14) }
    rects += session.notes(in: tab.scope).map { noteRect($0).insetBy(dx: -12, dy: -12) }
    rects += canvasCardViewRects.map(\.1)
    rects += session.groups(in: tab.scope).map { groupRect($0) }
    if let b = boundary { rects += [b.top, b.bottom] }
    let dot = (junctionDot / 2 + 6) / camera.zoom
    rects += junctionPoints().map { CGRect(x: $0.at.x, y: $0.at.y, width: 0, height: 0).insetBy(dx: -dot, dy: -dot) }
    // The button that cuts the selected wire, at its middle.
    if let i = tab.selectedConnection, let mid = routed.first(where: { $0.connection == i })?.path.midPoint {
      rects.append(CGRect(x: mid.x, y: mid.y, width: 0, height: 0).insetBy(dx: -60 / camera.zoom, dy: -20 / camera.zoom))
    }
    return rects
  }

  private var interacting: Bool { drag != nil || junctionDrag != nil || pending != nil || marquee != nil || panStart != nil || zoomStart != nil || noteDrag != nil || selectionDrag != nil }

  // MARK: - Data

  private var cardKeys: [CardKey] { session.cards(in: tab.scope).compactMap { $0["id"]?.string }.map { key(tab.scope + [$0]) } }



  private var noteIds: [String] {
    session.notes(in: tab.scope).compactMap { $0["id"]?.string }
  }

  func origin(_ k: CardKey) -> CGPoint {
    var p = pendingCards[k]?.point ?? measuredCards[k]?.position ?? session.placedPosition(k)
    if let d = drag, d.key == k || (tab.selection.contains(k) && tab.selection.contains(d.key)) {
      p.x += d.offset.width / camera.zoom
      p.y += d.offset.height / camera.zoom
    }
    if let by = selectionDrag, tab.selection.contains(k) {
      p.x += by.width / camera.zoom
      p.y += by.height / camera.zoom
    }
    return p
  }

  func screen(_ w: CGPoint) -> CGPoint { cam.screen(w) }
  func world(_ s: CGPoint) -> CGPoint {
    let c = currentCamera
    return CanvasCamera(x: c.x, y: c.y, zoom: c.zoom).world(s)
  }

  private func geometry(_ k: CardKey) -> CardGeometry { measuredCards[k]?.geometry ?? session.geometry(k) }

  private func cardRect(_ k: CardKey) -> CGRect { CGRect(origin: origin(k), size: geometry(k).size) }

  private func portWorld(_ k: CardKey, _ port: String, output: Bool) -> CGPoint {
    let o = origin(k), p = geometry(k).port(port, output: output)
    return CGPoint(x: o.x + p.x, y: o.y + p.y)
  }

  /// A Card's outline in world units (routing Cards are smaller than their box).
  private func outlineRect(_ k: CardKey) -> CGRect {
    let o = origin(k), r = geometry(k).outlineRect
    return r.offsetBy(dx: o.x, dy: o.y)
  }



  private func noteRect(_ n: JSONValue) -> CGRect {
    var rect = session.noteRect(n)
    guard let id = n["id"]?.string else { return rect }
    rect.origin = pendingNotes[id]?.point ?? rect.origin
    let dragOffset = noteDrag?.id == id ? noteDrag?.by : tab.selectedNotes.contains(id) ? selectionMove : nil
    if let dragOffset {
      rect.origin.x += dragOffset.width / camera.zoom
      rect.origin.y += dragOffset.height / camera.zoom
    }
    return rect
  }

  /// The selection's move in progress (screen translation), from whichever of its items is dragged.
  private var selectionMove: CGSize? { selectionDrag ?? drag?.offset }

  // MARK: - Wires

  struct RoutedWire {
    var connection: Int?   // index in the scope's connections (nil: boundary wire)
    var path: Path         // world units
    var style: WireDraw.Style
    var dotted = false     // an end of it is a Draft
    var executionList = false
    var count: UInt32?
    var thread: AgentPresence.Wire? = nil  // a connection, as the Agent's thread knows it
    var trunk = false      // a shared segment, drawn once per output
    var fork: CGPoint? = nil
  }

  /// The junctions on this canvas (world units), following a Card being dragged.
  private func junctionPoints() -> [ProjectSession.JunctionPlace] {
    session.junctions(in: tab.scope).map { j in
      let base = session.placedPosition(j.card), now = origin(j.card)
      var at = CGPoint(x: j.at.x + now.x - base.x, y: j.at.y + now.y - base.y)
      if let d = junctionDrag, d.card == j.card, d.port == j.port {
        at.x += d.offset.width / camera.zoom
        at.y += d.offset.height / camera.zoom
      }
      return ProjectSession.JunctionPlace(card: j.card, port: j.port, at: at)
    }
  }

  /// Where Cards and wires are, for the Agent's presence on this canvas.
  private func presenceGeometry(_ routed: [RoutedWire]) -> PresenceGeometry {
    let shown = Set(cardKeys)
    // This layer is moved by CanvasPanHost. Its own transform must stay at
    // the camera of the layout pass, including while TimelineView ticks.
    let base = cam
    return PresenceGeometry(card: { k in shown.contains(k) ? outlineRect(k) : nil },
                            wire: { w in routed.first { $0.thread == w }?.path },
                            dotted: { w in session.isDraftWire(from: w.from, to: w.to) },
                            camera: base,
                            obstacles: { cardKeys.map(cardRect) })
  }

  /// Every wire of the scope, routed once per update and used for drawing,
  /// hover and clicks alike.
  private func routedWires(placingPanels: Bool = false) -> [RoutedWire] {
    var obstacles = cardKeys.map(cardRect) + session.notes(in: tab.scope).map(noteRect)
    if !placingPanels {
      let gap = CardViewPanelPlacer.clearance
      obstacles += canvasCardViewRects.map { $0.1.insetBy(dx: -gap, dy: -gap) }
    }
    let b = boundary
    if let b { obstacles += [b.top, b.bottom] }
    // Routed together: a wire's path must not depend on the order of the connections.
    var ends: [(a: CGPoint, b: CGPoint)] = []
    var out: [RoutedWire] = []
    // An output with a junction: its wires branch there, and one trunk joins it to the output.
    var junctions: [String: CGPoint] = [:]
    let placed = junctionPoints()
    for j in placed { junctions[j.id] = j.at }
    var branches: [String: [Int]] = [:]
    for (i, c) in session.connections(in: tab.scope).enumerated() {
      guard let fc = c["from"]?["card"]?.string, let tc = c["to"]?["card"]?.string else { continue }
      let fp = c["from"]?["port"]?.string ?? "", tp = c["to"]?["port"]?.string ?? ""
      let fk = key(tab.scope + [fc]), tk = key(tab.scope + [tc])
      let batch = session.executionWire(fk, fp)
      let id = ProjectSession.JunctionPlace(card: fk, port: fp, at: .zero).id
      let junction = junctions[id]
      if junction != nil { branches[id, default: []].append(ends.count) }
      ends.append((junction ?? portWorld(fk, fp, output: true), portWorld(tk, tp, output: false)))
      out.append(RoutedWire(connection: i, path: Path(),
                            style: i == tab.selectedConnection ? .selected : style(from: fk, port: fp, to: tk),
                            dotted: session.isDraftWire(from: fk, to: tk),
                            executionList: batch.executionList, count: batch.count,
                            thread: AgentPresence.Wire(from: fk, fromPort: fp, to: tk, toPort: tp)))
    }
    if let b {
      for p in b.inputs {
        guard let inner = p.inner, session.instance(inner.0) != nil else { continue }
        ends.append((p.point, portWorld(inner.0, inner.1, output: false)))
        let upstream = session.boundaryInputSource(tab.scope, port: p.name)
        let batch = upstream.map { session.executionWire($0.0, $0.1) } ?? session.executionWire(inner.0, inner.1, output: false)
        out.append(RoutedWire(connection: nil, path: Path(), style: .normal, dotted: session.isDraftWire(from: inner.0, to: nil),
                              executionList: batch.executionList, count: batch.count))
      }
      for p in b.outputs {
        guard let inner = p.inner, session.instance(inner.0) != nil else { continue }
        ends.append((portWorld(inner.0, inner.1, output: true), p.point))
        let batch = session.executionWire(inner.0, inner.1)
        out.append(RoutedWire(connection: nil, path: Path(), style: style(from: inner.0, port: inner.1, to: nil),
                              dotted: session.isDraftWire(from: inner.0, to: nil), executionList: batch.executionList, count: batch.count))
      }
    }
    for j in placed {
      guard let members = branches[j.id] else { continue }
      let trunk = branchTrunk(root: j.at, targets: members.map { ends[$0].b }, obstacles: obstacles)
      for (i, at) in zip(members, trunk.starts) { ends[i].a = at }
      let batch = session.executionWire(j.card, j.port)
      let wire = RoutedWire(connection: nil, path: Path(), style: style(from: j.card, port: j.port, to: nil),
                            dotted: session.isDraftWire(from: j.card, to: nil), executionList: batch.executionList, trunk: true)
      ends.append((portWorld(j.card, j.port, output: true), j.at))
      out.append(wire)
      for segment in trunk.segments {
        var shared = wire
        shared.fork = segment.b
        ends.append(segment)
        out.append(shared)
      }
    }
    let cache = placingPanels ? placementRoutes : routes
    for (i, path) in cache.paths(obstacles: obstacles, ends: ends, onRouted: { redrawn += 1 }).enumerated() { out[i].path = path }
    return out
  }

  /// A wire is colored only when a value really went through it in this run
  /// and animated while the value
  /// is on its way to a Card that has not finished with it yet.
  private func style(from: CardKey, port: String, to: CardKey?) -> WireDraw.Style {
    // A Card in Card sends what the inner Card behind that output sent.
    if session.kind(from) == .subgraph, let (inner, p) = session.boundaryEndpoint(from, port: port, output: true) {
      return style(from: inner, port: p, to: to)
    }
    if let batch = session.executionBatch(from), batch.executionList {
      guard batch.complete, !batch.failed, session.executionWire(from, port).count != nil else { return .normal }
      let dest = to.flatMap(session.canvasCardState)
      return session.runActive && to != nil && (dest == nil || [.waiting, .ready, .preparing, .running].contains(dest)) ? .active : .carried
    }
    guard let st = session.cardStates[from] else { return .normal }
    if session.runActive, st.sent.contains(port) {
      if let dest = to.flatMap({ session.cardStates[$0] }) {
        if [.waiting, .ready, .preparing, .running].contains(dest.state) { return .active }
      } else if to != nil {
        return .active
      }
    }
    return st.sentInRun.contains(port) ? .carried : .normal
  }

  // MARK: - Card in Card boundary

  struct BoundaryPort {
    var name: String
    var point: CGPoint          // world units, on the bar
    var inner: (CardKey, String)?
    var type: String?
    var recorded: Bool
  }

  struct Boundary {
    var top: CGRect
    var bottom: CGRect
    var inputs: [BoundaryPort]
    var outputs: [BoundaryPort]
  }

  /// The outer Card's inputs (above the inner graph) and outputs (below it).
  private var boundary: Boundary? {
    guard !tab.scope.isEmpty, let b = session.boundary(scopeKey) else { return nil }
    let ins = b["inputs"]?.object ?? [], outs = b["outputs"]?.object ?? []
    guard !ins.isEmpty || !outs.isEmpty else { return nil }
    var box = cardKeys.reduce(CGRect.null) { box, k in
      box.union(CGRect(origin: measuredCards[k]?.position ?? session.placedPosition(k), size: geometry(k).size))
    }
    if box.isNull { box = CGRect(x: 0, y: 0, width: 240, height: 120) }
    let width = max(box.width, CGFloat(max(ins.count, outs.count)) * 110 + 40)
    let x = box.midX - width / 2
    // Placed above / below the inner Cards unless moved (the layout's "boundaries").
    func placed(_ side: String, _ auto: CGPoint) -> CGPoint {
      var p = auto
      if let v = session.boundaryPosition(tab.scope, side) { p = v }
      if let d = boundaryDrag, d.input == (side == "inputs") {
        p.x += d.offset.width / camera.zoom
        p.y += d.offset.height / camera.zoom
      }
      return p
    }
    let top = CGRect(origin: placed("inputs", CGPoint(x: x, y: box.minY - 96)), size: CGSize(width: width, height: 40))
    let bottom = CGRect(origin: placed("outputs", CGPoint(x: x, y: box.maxY + 56)), size: CGSize(width: width, height: 40))
    let resolved = session.resolution[scopeKey]
    func ports(_ list: [(String, JSONValue)], bar: CGRect, output: Bool) -> [BoundaryPort] {
      list.enumerated().map { i, e in
        let px = bar.minX + bar.width * CGFloat(i + 1) / CGFloat(list.count + 1)
        let inner = e.1["card"]?.string.flatMap { c in e.1["port"]?.string.map { (key(tab.scope + [c]), $0) } }
        let t = (output ? resolved?.outputs : resolved?.inputs)?.first { $0.name == e.0 }?.typeName
        return BoundaryPort(name: e.0, point: CGPoint(x: px, y: output ? bar.minY : bar.maxY), inner: inner, type: t,
                            recorded: inner.map { session.hasRecordedValue($0.0, port: $0.1, output: output) } ?? false)
      }
    }
    return Boundary(top: top, bottom: bottom, inputs: ports(ins, bar: top, output: false), outputs: ports(outs, bar: bottom, output: true))
  }

  private func boundaryBars(_ b: Boundary) -> some View {
    let z = CGFloat(camera.zoom)
    return ZStack(alignment: .topLeading) {
      BoundaryBarView(title: String(localized: "この Card の入力"), ports: b.inputs, input: true, zoom: z, rect: b.top, cardTitle: session.displayName)
        .contentShape(Rectangle())
        .placeScaled(at: screen(b.top.origin), size: b.top.size, zoom: camera.zoom)
        .gesture(boundaryMove(input: true, from: undragged(b.top.origin, input: true)))
        .accessibilityAddTraits(.isButton)
        .accessibilityAction { returnToParent() }
        .help("親 Workflow に戻ります。ドラッグで移動できます。")
      BoundaryBarView(title: String(localized: "この Card の出力"), ports: b.outputs, input: false, zoom: z, rect: b.bottom, cardTitle: session.displayName)
        .placeScaled(at: screen(b.bottom.origin), size: b.bottom.size, zoom: camera.zoom)
        .gesture(boundaryMove(input: false, from: undragged(b.bottom.origin, input: false)))
        .help("ドラッグで移動できます")
    }
  }

  /// The diameter of a junction's mark (screen units): an output port's mark
  /// and a ring that parts it from the wires running through.
  private var junctionDot: CGFloat { max(6, 8 * CGFloat(camera.zoom)) + 4 }

  /// How a junction is drawn: as its most lit wire (a value on its way, or carried).
  private func junctionStyle(_ j: ProjectSession.JunctionPlace, _ routed: [RoutedWire]) -> WireDraw.Style {
    let styles = routed.filter { $0.thread?.from == j.card && $0.thread?.fromPort == j.port }.map(\.style)
    return styles.contains(.active) ? .active : styles.contains(.carried) ? .carried : .normal
  }

  /// Where one output's wires split. Presentation only: it is no Card, has
  /// no ports and is never selected; dragging it moves the branches. A round
  /// mark in its wires' colour, with an output port's hit area.
  private func junctionView(_ j: ProjectSession.JunctionPlace, style: WireDraw.Style) -> some View {
    let d = junctionDot, hit = max(16, 18 * CGFloat(camera.zoom))
    return Circle()
      .fill(style == .normal ? Color.secondary : Color.orange)
      .overlay(Circle().strokeBorder(Color(nsColor: .textBackgroundColor), lineWidth: 2))
      .frame(width: d, height: d)
      .frame(width: max(d, hit), height: max(d, hit))
      .contentShape(Circle())
      .position(screen(j.at))
      .gesture(DragGesture(minimumDistance: 2, coordinateSpace: .named("canvas"))
        .onChanged { v in
          guard session.isEditable else { return }
          clearHover()
          junctionDrag = (j.card, j.port, v.translation)
        }
        .onEnded { v in
          guard junctionDrag != nil else { return }
          junctionDrag = nil
          let from = session.junction(j.card, j.port) ?? j.at
          var p = CGPoint(x: from.x + v.translation.width / camera.zoom, y: from.y + v.translation.height / camera.zoom)
          // On the grid along the flow, as Arrange puts it: across it the trunk can stay straight.
          if prefs.showGrid { p.y = snapToGrid(p.y, prefs.gridSize) }
          session.setJunction(j.card, j.port, at: p)
        })
      .help("分岐点（見た目だけ。ドラッグで動かせます）")
      .accessibilityLabel(Text("分岐点"))
      .contextMenu {
        Button("分岐点を外す") { session.setJunction(j.card, j.port, at: nil) }
          .disabled(!session.isEditable)
      }
  }

  private func returnToParent() {
    let child = key(tab.scope)
    tab.enter(Array(tab.scope.dropLast()))
    tab.selection = [child]
  }

  /// A bar's position without the drag in progress.
  private func undragged(_ p: CGPoint, input: Bool) -> CGPoint {
    guard let d = boundaryDrag, d.input == input else { return p }
    return CGPoint(x: p.x - d.offset.width / camera.zoom, y: p.y - d.offset.height / camera.zoom)
  }

  /// The input bar returns to the parent on a click. Past the drag threshold,
  /// move the bar and its wires instead.
  private func boundaryMove(input: Bool, from origin: CGPoint) -> some Gesture {
    let threshold: CGFloat = 3
    return DragGesture(minimumDistance: input ? 0 : threshold, coordinateSpace: .named("canvas"))
      .onChanged { v in
        guard boundaryDrag != nil || hypot(v.translation.width, v.translation.height) >= threshold else { return }
        clearHover()
        boundaryDrag = (input, v.translation)
      }
      .onEnded { v in
        let moved = boundaryDrag?.input == input
        boundaryDrag = nil
        guard moved else {
          if input { returnToParent() }
          return
        }
        var x = origin.x + v.translation.width / camera.zoom, y = origin.y + v.translation.height / camera.zoom
        if prefs.showGrid {
          x = snapToGrid(x, prefs.gridSize)
          y = snapToGrid(y, prefs.gridSize)
        }
        // Layout only (the external's layout).
        session.setBoundaryPosition(tab.scope, input ? "inputs" : "outputs", CGPoint(x: x.rounded(), y: y.rounded()))
      }
  }

  // MARK: - Layers

  private var background: some View {
    CanvasDots(session: session, scope: scopeKey, shown: prefs.showGrid, spacing: prefs.gridSize)
    .background(Color(nsColor: .textBackgroundColor))
    .contentShape(Rectangle())
    .gesture(backgroundDrag)
    .onTapGesture(count: 2, coordinateSpace: .named("canvas")) { loc in backgroundDoubleTap(loc) }
    .onTapGesture(coordinateSpace: .named("canvas")) { loc in backgroundTap(loc) }
    .contextMenu {
      Menu("Card を追加") {
        NewCardItems(add: { addBuiltin($0, at: world(pointer)) }, pickTemplate: {
          templatePlacement = TemplatePlacement(scope: tab.scope, point: world(pointer))
        })
      }
      .disabled(!session.isEditable)
      Button("付箋を追加") { addNote(at: world(pointer)) }
      Divider()
      Button("全体表示") { fitAll() }
      Button("整列") { Task { await session.arrange(tab.scope) } }
      if !tab.selection.isEmpty { Button("選択をグループ化") { groupSelection() }.disabled(!session.connected) }
    }
  }

  /// What a Card on the canvas is drawn from (Settled): moving the canvas changes none of it.
  private struct CardSlot: Equatable {
    let session: ObjectIdentifier
    let tab: ObjectIdentifier
    let card: CardKey
    let data: CardNodeData
    let camera: CanvasCamera
    let selected: Bool
    let editable: Bool
    let start: CardNodeView.StartButton?
    let presence: ObjectIdentifier
  }

  private func cardView(_ k: CardKey, card: MeasuredCard) -> some View {
    let data = card.data, g = card.geometry
    let zoom = camera.zoom, selected = tab.selection.contains(k)
    let presence = session.presence(forCard: k)
    let rootStart = data.kind == .trigger && !k.contains("/")
    let start: CardNodeView.StartButton? = !rootStart ? nil
      : session.runActive ? .stop(enabled: session.canStopRun)
      : .run(enabled: session.connected)
    // A Draft being written is drawn every time: what is typed is read from the session as it changes.
    let key = data.draftEditing ? nil : CardSlot(
      session: ObjectIdentifier(session), tab: ObjectIdentifier(tab), card: k, data: data, camera: cam,
      selected: selected, editable: session.isEditable, start: start, presence: ObjectIdentifier(presence))
    return Settled(key: key) {
      CardNodeView(data: data, zoom: zoom, selected: selected,
                   portsEditable: session.isEditable,
                   onPortDrag: { port, pt in if session.isEditable { clearHover(); pending = ((k, port), live(pt), true) } },
                   onPortDrop: { port, pt in finishConnect(from: (k, port), at: live(pt)) },
                   onInputDrag: { port, pt in if session.isEditable { clearHover(); pending = ((k, port), live(pt), false) } },
                   onInputDrop: { port, pt in finishConnect(toInput: (k, port), at: live(pt)) },
                   onStageTap: { st in workspace.showLog(for: k, stage: st, invocation: session.cardStates[k]?.invocation, runId: session.currentRunId) },
                   onComments: { openWindow(id: "card", value: CardRef(path: session.identity.url.path, card: k, category: .notes)) },
                   start: start, rootStart: rootStart,
                   onRun: { RunActions.runAll(session) },
                   onStop: { Task { await session.cancelRun() } },
                   draftEdit: panelImages == nil ? draftEdit(k) : nil)
        .modifier(CardWriting(presence: presence, card: k, title: data.title, zoom: zoom))
        .guideTarget("card:\(k)", radius: 12, zoom: zoom)
    }
      .equatable()
      .overlay(alignment: .topTrailing) {
        if let batch = session.executionBatch(k), batch.executionList {
          BatchInvocationsBadge(session: session, card: k, batch: batch,
                                onLog: { workspace.showLog(for: k, invocation: $0, runId: session.currentRunId) },
                                onHistory: { openWindow(id: "card", value: CardRef(path: session.identity.url.path, card: k, category: .executions)) })
            .id(session.currentRunId)
            .offset(x: -4, y: -8)
        }
      }
      .overlay {
        if let role = invocationHighlights[k] {
          RoundedRectangle(cornerRadius: 10 * zoom)
            .stroke(role.color, lineWidth: role == .focus ? 4 : 2)
            .padding(-3)
            .allowsHitTesting(false)
        }
      }
      .contentShape(CardNodeView.hitShape(data, zoom: zoom, newPorts: session.isEditable))
      .placeScaled(at: screen(origin(k)), size: g.size, zoom: zoom)
      .zIndex(data.draftEditing ? 1 : 0)
      .gesture(cardDrag(k))
      .onTapGesture(count: 2) { open(k) }
      .onTapGesture { select(k) }
      .accessibilityAction(named: Text("Card の設定を開く")) {
        openWindow(id: "card", value: CardRef(path: session.identity.url.path, card: k))
      }
      .contextMenu {
        CardMenu(workspace: workspace, session: session, tab: tab, cardKey: k, onGroup: groupSelection)
        Button("付箋を追加") {
          let p = origin(k)
          addNote(at: CGPoint(x: p.x + g.size.width + 20, y: p.y), card: k)
        }
      }
  }

  /// Writing this Card's Draft, when it is the one being written.
  private func draftEdit(_ k: CardKey) -> DraftEdit? {
    guard let e = session.inlineDraft, e.card == k else { return nil }
    return DraftEdit(content: Binding(get: { session.inlineDraft?.card == k ? session.inlineDraft?.content ?? "" : "" },
                                      set: { if session.inlineDraft?.card == k { session.inlineDraft?.content = $0 } }),
                     onDone: { byKey in
                       finishDraftEdit(e.revision)
                       if byKey { canvasFocused = true }
                     })
  }

  /// Starts writing a Draft on its Card, at a zoom where the text can be read.
  @discardableResult
  func writeDraft(_ k: CardKey, in viewport: CGSize) -> Task<Void, Never> {
    Task {
      guard await session.waitForPlacement(k), Array(path(k).dropLast()) == tab.scope else { return }
      if camera.zoom < 0.8 { setZoom(1, around: screen(cardRect(k).center)) }
      reveal(k, in: viewport)
      await session.startDraftEdit(k)
    }
  }

  /// Keeps the Draft's name and content under its permanent key.
  private func finishDraftEdit(_ revision: RevisionEdit) {
    Task {
      guard session.inlineDraft?.revision === revision else { return }
      _ = await session.finishDraftEdit()
    }
  }

  private func groupMembers(_ group: JSONValue) -> [CardKey] {
    (group["cards"]?.array ?? []).compactMap { $0.string }.map { key(tab.scope + [$0]) }.filter { session.instance($0) != nil }
  }

  private func groupRect(_ group: JSONValue) -> CGRect {
    let members = Set(groupMembers(group))
    var rect = members.reduce(CGRect.null) { $0.union(cardRect($1)) }
    for note in session.notes(in: tab.scope) {
      if let id = note["card"]?.string, members.contains(key(tab.scope + [id])) {
        rect = rect.union(noteRect(note))
      }
    }
    if rect.isNull { rect = CGRect(x: 0, y: 0, width: 200, height: 100) }
    return rect.insetBy(dx: -18, dy: -29).offsetBy(dx: 0, dy: -11)
  }

  private func groupFrame(_ id: String) -> some View {
    let g = session.groups(in: tab.scope).first { $0["id"]?.string == id } ?? .object([])
    let members = groupMembers(g)
    let rect = groupRect(g)
    return GroupFrameView(session: session, group: g, scope: tab.scope)
      .place(at: screen(rect.origin), size: rect.size, zoom: camera.zoom)
      .onTapGesture(count: 2) { editingGroup = id }
      .onTapGesture { tab.selection = Set(members) }
      .contextMenu {
        Button("グループを編集…") { editingGroup = id }
        Button("メンバーを選択") { tab.selection = Set(members) }
        Divider()
        Button("グループを解除（Card は残ります）") { session.ungroup(id) }
      }
  }

  private func noteView(_ id: String, note n: JSONValue) -> some View {
    let r = noteRect(n)
    return StickyNoteView(note: n, selected: tab.selectedNotes.contains(id), onResize: { d in
      session.updateNote(id) { v in
        v["width"] = .real(max(120, r.width + d.width / camera.zoom).rounded())
        if abs(d.height / camera.zoom) >= 0.5 {
          v["height"] = .real(max(60, r.height + d.height / camera.zoom).rounded())
        }
      }
    })
    .place(at: screen(r.origin), size: r.size, zoom: camera.zoom)
    // In the canvas space: the note moves under the pointer, so its own space would shrink the translation.
    .gesture(DragGesture(minimumDistance: 3, coordinateSpace: .named("canvas")).onChanged { v in
      clearHover()
      if tab.selectedNotes.contains(id) {
        selectionDrag = v.translation
        return
      }
      if noteDrag == nil { tab.selection = [] }
      noteDrag = (id, v.translation)
    }.onEnded { v in
      if selectionDrag != nil {
        moveSelection(by: v.translation)
      } else {
        commitMove(cards: [], notes: [id], translation: v.translation)
      }
    })
    .onTapGesture(count: 2) { editingNote = id }
    .contextMenu {
      Button("付箋を編集…") { editingNote = id }
      Menu("関連する Card") {
        Button("指定なし") { session.updateNote(id) { $0["card"] = nil } }
        ForEach(cardKeys, id: \.self) { k in
          Button(session.displayName(k)) {
            session.updateNote(id) { $0["card"] = .string(session.layoutKey(k)) }
          }
        }
      }
      Menu("色") {
        ForEach(NoteColor.all, id: \.id) { c in Button(c.label) { session.updateNote(id) { $0["color"] = .string(c.id) } } }
      }
      Menu("文字の大きさ") {
        let current = StickyNoteView.fontSize(n)
        Button("大きく") { setNoteFont(id, current + 2) }
        Button("小さく") { setNoteFont(id, current - 2) }
        Divider()
        ForEach([11.0, 13, 16, 20, 28], id: \.self) { v in
          Button("\(Int(v))\(v == 13 ? "（デフォルト）" : "")") { setNoteFont(id, v) }
        }
      }
      Divider()
      Button("付箋を削除", role: .destructive) { session.removeNote(id) }
    }
  }

  /// Where a note dragged by `translation` screen points lands (world units, whole numbers; no grid snap).
  static func droppedNoteOrigin(from origin: CGPoint, by translation: CGSize, zoom: Double) -> CGPoint {
    CGPoint(x: (origin.x + translation.width / zoom).rounded(), y: (origin.y + translation.height / zoom).rounded())
  }

  private func setNoteFont(_ id: String, _ size: CGFloat) {
    let v = max(8, min(48, size))
    session.updateNote(id) { $0["fontSize"] = v == 13 ? nil : .real(Double(v)) }
  }

  // MARK: - Commands

  func handleZoom(_ n: Notification) {
    guard (n.object as? UUID) == tab.id, let f = n.userInfo?["zoom"] as? Double else { return }
    let center = CGPoint(x: size.width / 2, y: size.height / 2)
    if f == 0 { setZoom(1, around: center) } else { zoom(by: f, around: center) }
    saveView()
  }

  func handleFind(_ n: Notification) {
    if (n.object as? UUID) == tab.id { findText = findText ?? ""; findFocused = true }
  }

  /// Esc: cancel what is going on, then clear the selection.
  func escape() {
    if pending != nil { pending = nil }
    else if findText != nil { findText = nil }
    else if hover != nil { clearHover() }
    else { tab.selection = []; tab.selectedConnection = nil }
  }

  func handleDetails(_ n: Notification) {
    if (n.object as? UUID) == tab.id, let k = n.userInfo?["card"] as? CardKey, session.instance(k) != nil {
      tab.selection = [k]
      showDetailsForSelection()
    }
  }

  func handleDelete(_ n: Notification) {
    if (n.object as? UUID) == tab.id { deleteSelection() }
  }

  /// G: the selected Cards become a group; a selection that is one group's
  /// Cards is ungrouped.
  func handleGroup(_ n: Notification) {
    guard (n.object as? UUID) == tab.id, !tab.selection.isEmpty else { return }
    let ids = Set(tab.selection.compactMap { path($0).last })
    if let g = session.groups(in: tab.scope).first(where: { Set(($0["cards"]?.array ?? []).compactMap(\.string)) == ids }),
       let gid = g["id"]?.string {
      session.ungroup(gid)
    } else {
      session.performCardEdit { _ = try await session.addGroup(tab.selection, in: tab.scope) }
    }
  }

  /// E: a new Draft Card in the middle of the canvas, written on the Card.
  func handleAddDraft(_ n: Notification) {
    guard (n.object as? UUID) == tab.id, session.isEditable else { return }
    session.performCardEdit {
      let k = try await session.addCard(template: .draft, in: tab.scope, at: world(CGPoint(x: size.width / 2, y: size.height / 2)), automaticPlacement: true)
      tab.selection = [k]
      writeDraft(k, in: size)
    }
  }

  /// The Card menu's "Write name and content".
  func handleWriteDraft(_ n: Notification) {
    if (n.object as? UUID) == tab.id, let k = n.userInfo?["card"] as? CardKey, session.isEditable { writeDraft(k, in: size) }
  }

  func handleReveal(_ n: Notification) {
    if (n.object as? UUID) == tab.id, let k = n.userInfo?["card"] as? CardKey { reveal(k, in: size) }
  }

  // MARK: - Card search (⌘F)

  private var findMatches: [CardKey] {
    let q = (findText ?? "").trimmingCharacters(in: .whitespaces)
    guard !q.isEmpty else { return [] }
    return cardKeys.filter { k in
      session.displayName(k).localizedCaseInsensitiveContains(q) || k.localizedCaseInsensitiveContains(q) ||
        (session.cardDescription(k) ?? "").localizedCaseInsensitiveContains(q)
    }
  }

  private var findBox: some View {
    VStack(alignment: .leading, spacing: 4) {
      HStack(spacing: 6) {
        Image(systemName: "magnifyingglass").foregroundStyle(.secondary)
        TextField("Card を検索（名前・説明）", text: Binding(get: { findText ?? "" }, set: { findText = $0 }))
          .textFieldStyle(.plain)
          .focused($findFocused)
          .onSubmit { if let k = findMatches.first { pick(k) } }
          .onExitCommand { findText = nil }
        Button { findText = nil } label: { Image(systemName: "xmark.circle.fill") }.buttonStyle(.borderless).foregroundStyle(.secondary)
      }
      ForEach(findMatches.prefix(8), id: \.self) { k in
        Button { pick(k) } label: {
          HStack {
            cardSymbolImage(definitionIcon(session.cardDefinition(k))).frame(width: 16)
            Text(session.displayName(k))
            Spacer()
            Text(session.kind(k).label).font(.caption).foregroundStyle(.secondary)
          }
          .contentShape(Rectangle())
        }
        .buttonStyle(.plain)
      }
      if !(findText ?? "").isEmpty && findMatches.isEmpty { Text("見つかりません").font(.caption).foregroundStyle(.secondary) }
    }
    .padding(8)
    .frame(width: 320)
    .background(.regularMaterial, in: RoundedRectangle(cornerRadius: 9))
    .shadow(color: .black.opacity(0.12), radius: 6, y: 2)
  }

  private func pick(_ k: CardKey) {
    tab.selection = [k]
    findText = nil
    reveal(k, in: size)
  }

  // MARK: - Hover details

  enum HoverTarget: Hashable {
    case card(CardKey)
    case wire(Int)
  }

  private func trackHover(_ p: CGPoint, routed: [RoutedWire]) {
    guard !interacting else { clearHover(); return }
    let w = world(p)
    let over = cardAt(w)
    var target: HoverTarget?
    if let k = over {
      // A Draft being written has its details in front of it.
      target = k == session.inlineDraft?.card ? nil : .card(k)
    } else {
      target = wireAt(w, routed: routed).map(HoverTarget.wire)
    }
    if target == (pendingHover ?? hover) { return }
    hoverTask?.cancel()
    pendingHover = target
    if hover != nil {
      hover = nil
      bubbleScrolls = false
    }
    guard let target else { return }
    // A short wait, so moving across the canvas does not flash details.
    hoverTask = Task { @MainActor in
      try? await Task.sleep(for: .milliseconds(450))
      guard !Task.isCancelled, !interacting else { return }
      pendingHover = nil
      hoverAt = pointer
      withAnimation(.easeOut(duration: 0.12)) { hover = target }
    }
  }

  private func clearHover() {
    hoverTask?.cancel()
    hoverTask = nil
    pendingHover = nil
    hover = nil
    bubbleScrolls = false
  }

  private func showDetailsForSelection() {
    guard tab.selection.count == 1, let k = tab.selection.first else { return }
    hoverTask?.cancel()
    pendingHover = nil
    let r = cardRect(k)
    hoverAt = screen(CGPoint(x: r.maxX, y: r.minY))
    if hover != .card(k) { bubbleScrolls = false }
    hover = .card(k)
  }

  private static let bubbleGap: CGFloat = 14

  /// Beside the pointer, flipped to the other side where the canvas ends.
  private func bubbleFrame(in size: CGSize) -> CGRect {
    let (w, h) = (bubbleSize.width, bubbleSize.height)
    let gap = Self.bubbleGap
    var left = hoverAt.x + gap
    if left + w > size.width - 6 { left = hoverAt.x - gap - w }
    var top = hoverAt.y + gap
    if top + h > size.height - 6 { top = hoverAt.y - gap - h }
    left = min(max(6, left), max(6, size.width - w - 6))
    top = min(max(topControlsHeight + 6, top), max(6, size.height - h - 6))
    return CGRect(x: left, y: top, width: w, height: h)
  }

  private func hoverContent(_ t: HoverTarget) -> HoverBubble.Content {
    switch t {
    case .card(let k):
      let d = measuredCards[k]?.data ?? session.nodeData(k)
      var details = session.cardDetails(k)
      if debug.showKeys { details.lines.append("key: \(k)") }
      let stage = d.stage?.failed?.stage ?? session.cardStates[k]?.stage ?? .execute
      return .card(d, details: details, runId: session.currentRunId) { [workspace, session] in
        workspace.showLog(for: k, stage: stage, invocation: session.cardStates[k]?.invocation, runId: session.currentRunId)
      }
    case .wire(let i):
      let conns = session.connections(in: tab.scope)
      let symbol = "point.topleft.down.to.point.bottomright.curvepath"
      guard i < conns.count, let fc = conns[i]["from"]?["card"]?.string, let tc = conns[i]["to"]?["card"]?.string else {
        return .init(title: String(localized: "接続"), subtitle: "", symbol: symbol)
      }
      let fk = key(tab.scope + [fc]), tk = key(tab.scope + [tc])
      let fp = conns[i]["from"]?["port"]?.string, tp = conns[i]["to"]?["port"]?.string
      let out = session.resolution[fk]?.outputs.first { $0.name == fp }
      let inp = session.resolution[tk]?.inputs.first { $0.name == tp }
      func label(_ card: String, _ port: String?) -> String { card + (port.map { ".\($0)" } ?? "") }
      var lines = ["\(label(session.displayName(fk), fp))  →  \(label(session.displayName(tk), tp))"]
      if debug.showKeys { lines.append("connection #\(i): \(label(fk, fp)) → \(label(tk, tp))") }
      lines.append(String(localized: "型: ") + (out?.typeName ?? inp?.typeName ?? String(localized: "未解決")))
      var status = String(localized: "この Run ではまだ値が通っていません")
      if let batch = fp.map({ session.executionWire(fk, $0) }), batch.executionList {
        status = batch.count.map { String(localized: "実行リスト") + " ×\($0)" } ?? String(localized: "実行リスト（件数未確定）")
      } else if let fp, let st = session.cardStates[fk], st.sentInRun.contains(fp), let id = session.currentRunId {
        status = String(localized: "Run \(String(id.prefix(8))) で値が通りました（送信元の最新は実行 #\(st.invocation)）")
      }
      return .init(title: String(localized: "接続"), subtitle: "", symbol: symbol, lines: lines, status: status)
    }
  }

  // MARK: - Gestures

  private var backgroundDrag: some Gesture {
    DragGesture(minimumDistance: 2, coordinateSpace: .named("canvas"))
      .onChanged { v in
        clearHover()
        if marquee != nil || (panStart == nil && NSEvent.modifierFlags.contains(.shift)) {
          marquee = (v.startLocation, v.location)
          return
        }
        if panStart == nil { panStart = (camera.x, camera.y) }
        var c = camera
        c.x = panStart!.x + v.translation.width
        c.y = panStart!.y + v.translation.height
        session.cameras[scopeKey] = c
      }
      .onEnded { v in
        if let m = marquee {
          let a = world(m.start), b = world(v.location)
          let r = CGRect(x: min(a.x, b.x), y: min(a.y, b.y), width: abs(b.x - a.x), height: abs(b.y - a.y))
          let items = session.marqueeItems(r, in: tab.scope)
          tab.selection = items.cards
          tab.selectedNotes = items.notes
          tab.selectedConnection = nil
          marquee = nil
        }
        panStart = nil
        saveView()
      }
  }

  private func cardDrag(_ k: CardKey) -> some Gesture {
    DragGesture(minimumDistance: 3, coordinateSpace: .named("canvas"))
      .onChanged { v in
        clearHover()
        if !tab.selection.contains(k) { tab.selection = [k] }
        drag = (k, v.translation)
      }
      .onEnded { v in
        if !tab.selection.contains(k) { tab.selection = [k] }
        moveSelection(by: v.translation)
      }
  }

  /// The end of a drag of the selection (screen translation), from any of its items.
  private func moveSelection(by translation: CGSize) {
    commitMove(cards: tab.selection, notes: tab.selectedNotes, translation: translation)
  }

  private func commitMove(cards: Set<CardKey>, notes: Set<String>, translation: CGSize) {
    let zoom = currentCamera.zoom
    let moved = CGSize(width: translation.width / zoom, height: translation.height / zoom)
    let snap = prefs.showGrid ? prefs.gridSize : nil
    let displacement = cards.isEmpty ? moved : CGSize(width: snapped(moved.width, to: snap),
                                                       height: snapped(moved.height, to: snap))
    let operation = UUID()
    // Keep the drop visible while the host saves and its ordered delta is
    // applied. The drag offset and the pending positions change in this pass.
    for card in cards {
      let start = pendingCards[card]?.point ?? session.placedPosition(card)
      let point = CGPoint(x: snapped(start.x, to: snap) + displacement.width,
                          y: snapped(start.y, to: snap) + displacement.height)
      pendingCards[card] = PendingPosition(operation: operation, point: point)
    }
    for note in notes {
      guard let value = session.note(note) else { continue }
      let start = pendingNotes[note]?.point ?? session.noteRect(value).origin
      let point = Self.droppedNoteOrigin(from: start, by: displacement, zoom: 1)
      pendingNotes[note] = PendingPosition(operation: operation, point: point)
    }
    drag = nil
    selectionDrag = nil
    noteDrag = nil
    let save = session.moveSelection(cards: cards, notes: notes, by: moved, snap: snap)
    Task {
      await save.value
      for card in cards where pendingCards[card]?.operation == operation { pendingCards[card] = nil }
      for note in notes where pendingNotes[note]?.operation == operation { pendingNotes[note] = nil }
    }
  }

  private func snapped(_ value: Double, to grid: Double?) -> Double {
    guard let grid, grid > 0 else { return value }
    // Use the host's rounding rule, including half steps at negative positions.
    return snapToGrid(value, grid)
  }

  /// A double click on the canvas: on a Card (its view having let the click
  /// through) it opens the Card; elsewhere it shows the whole flow.
  private func backgroundDoubleTap(_ loc: CGPoint) {
    if let k = cardAt(world(loc)) { return open(k) }
    fitAll()
  }

  private func backgroundTap(_ loc: CGPoint) {
    // A click near a wire selects it (the path as drawn); elsewhere clears the selection.
    let w = world(loc)
    // On a Card the click is the Card's, whatever runs under it.
    if let k = cardAt(w) { return select(k) }
    if let i = wireAt(w, routed: routedWires()) {
      tab.selectedConnection = i
      tab.selection = []
      return
    }
    tab.selection.removeAll()
    tab.selectedConnection = nil
  }

  // MARK: - Hit testing

  /// How far from a wire a click still selects it (world units): about 7
  /// points on screen, and never less than 5 units when zoomed in.
  private var wireTolerance: Double { max(5, 7 / camera.zoom) }

  /// The top-most Card whose hit shape (the outline and the ports, as its
  /// view takes the mouse) is at a world point.
  private func cardAt(_ w: CGPoint) -> CardKey? {
    let z = camera.zoom
    return cardKeys.reversed().first { k in
      guard cardRect(k).insetBy(dx: -14, dy: -14).contains(w) else { return false }
      let o = origin(k)
      return CardNodeView.hitShape(measuredCards[k]?.data ?? session.nodeData(k, wiring: CardWiring()), zoom: z, newPorts: session.isEditable)
        .contains(CGPoint(x: (w.x - o.x) * z, y: (w.y - o.y) * z))
    }
  }

  /// The connection whose wire is at a world point, the nearest when several
  /// run within reach. Only where nothing drawn over the wires (a Card, an
  /// note) is: a wire running under one never takes its click.
  private func wireAt(_ w: CGPoint, routed: [RoutedWire]) -> Int? {
    guard !session.notes(in: tab.scope).contains(where: { noteRect($0).contains(w) }) else { return nil }
    let wires = routed.filter { $0.connection != nil && $0.path.boundingRect.insetBy(dx: -wireTolerance, dy: -wireTolerance).contains(w) }
    for t in [wireTolerance / 3, wireTolerance] {
      if let r = wires.first(where: { $0.path.strokedPath(StrokeStyle(lineWidth: t * 2)).contains(w) }) { return r.connection }
    }
    return nil
  }

  private func select(_ k: CardKey) {
    if NSEvent.modifierFlags.contains(.shift) || NSEvent.modifierFlags.contains(.command) {
      // Adding to the selection keeps what a marquee caught.
      let notes = tab.selectedNotes
      if tab.selection.contains(k) { tab.selection.remove(k) } else { tab.selection.insert(k) }
      tab.selectedNotes = notes
    } else {
      tab.selection = [k]
    }
    tab.selectedConnection = nil
  }

  private func open(_ k: CardKey) {
    switch session.kind(k) {
    case .subgraph: tab.enter(path(k))
    case .draft where session.isEditable:
      if session.inlineDraft?.card != k { writeDraft(k, in: size) }
    default: openWindow(id: "card", value: CardRef(path: session.identity.url.path, card: k))
    }
  }

  private func finishConnect(from: (CardKey, String), at pt: CGPoint) {
    pending = nil
    guard session.isEditable, let to = wireTarget(at: pt, output: false, except: from.0) else { return }
    session.performCardEdit { try await session.connect(from: from, to: to, in: tab.scope) }
  }

  private func finishConnect(toInput to: (CardKey, String), at pt: CGPoint) {
    pending = nil
    guard session.isEditable, let from = wireTarget(at: pt, output: true, except: to.0) else { return }
    session.performCardEdit { try await session.connect(from: from, to: to, in: tab.scope) }
  }

  /// A dropped wire attaches anywhere on a Draft Card.
  private func wireTarget(at pt: CGPoint, output: Bool, except: CardKey) -> (CardKey, String)? {
    if let near = nearestPort(at: pt, output: output, except: except) {
      return near
    }
    let w = world(pt)
    let margin = 18 / camera.zoom + 6
    return cardKeys.reversed().first {
      $0 != except && session.kind($0) == .draft && cardRect($0).insetBy(dx: -margin, dy: -margin).contains(w)
    }.map { ($0, CardGeometry.newPort) }
  }

  /// The port under a point (screen), within a finger's width.
  private func nearestPort(at pt: CGPoint, output: Bool, except: CardKey) -> (CardKey, String)? {
    let w = world(pt)
    var best: ((CardKey, String), Double)?
    for k in cardKeys where k != except {
      let g = geometry(k)
      for port in output ? g.outputs : g.inputs {
        let p = portWorld(k, port, output: output)
        let d = Double(hypot(p.x - w.x, p.y - w.y))
        if d < 18 / camera.zoom + 6, d < (best?.1 ?? .infinity) { best = ((k, port), d) }
      }
    }
    return best?.0
  }

  private func deleteSelection() {
    // Notes are layout: they can go during a run, as from their own menus.
    guard session.isEditable || (tab.selection.isEmpty && tab.selectedConnection == nil) else {
      session.notice = .info(String(localized: "実行中は Card を削除できません。"))
      return
    }
    if let i = tab.selectedConnection {
      session.removeConnection(at: i, in: tab.scope)
      tab.selectedConnection = nil
      return
    }
    session.deleteSelection(cards: tab.selection, notes: tab.selectedNotes, in: tab.scope)
    tab.selection.removeAll()
  }

  private func groupSelection() {
    guard !tab.selection.isEmpty else { return }
    session.performCardEdit { editingGroup = try await session.addGroup(tab.selection, in: tab.scope) }
  }

  /// A built-in Card (from the + button or the canvas menu); a Draft is
  /// written on its Card.
  func addBuiltin(_ t: DefinitionTemplate, at w: CGPoint) {
    guard session.isEditable else { return }
    session.performCardEdit {
      let k = try await session.addCard(template: t, in: tab.scope, at: w, automaticPlacement: true)
      tab.selection = [k]
      if t == .draft { writeDraft(k, in: size) }
    }
  }

  private func addNote(at w: CGPoint? = nil, card: CardKey? = nil) {
    let center = w ?? world(CGPoint(x: size.width / 2 - 120, y: size.height / 2 - 60))
    session.performCardEdit { editingNote = try await session.addNote(in: tab.scope, at: center, card: card) }
  }

  // MARK: - Camera

  private func saveView() { session.saveViewSoon(scope: tab.scope, selection: tab.selection) }

  private func setZoom(_ z: Double, around p: CGPoint) {
    var c = camera
    let nz = max(0.2, min(3, z))
    // Keep the point under the cursor fixed.
    c.x = p.x - (p.x - c.x) * nz / c.zoom
    c.y = p.y - (p.y - c.y) * nz / c.zoom
    c.zoom = nz
    session.cameras[scopeKey] = c
  }

  private func zoom(by f: Double, around p: CGPoint?) {
    setZoom(camera.zoom * f, around: p ?? CGPoint(x: size.width / 2, y: size.height / 2))
  }

  /// Centres a Card in the view when it is not fully visible (zoom kept).
  private func reveal(_ k: CardKey, in viewport: CGSize) {
    guard session.instance(k) != nil, viewport.width > 0 else { return }
    let r = cardRect(k)
    let s = CGRect(origin: screen(r.origin), size: CGSize(width: r.width * camera.zoom, height: r.height * camera.zoom))
    if CGRect(origin: .zero, size: viewport).insetBy(dx: 20, dy: 50).contains(s) { return }
    var c = camera
    c.x = viewport.width / 2 - r.midX * c.zoom
    c.y = viewport.height / 2 - r.midY * c.zoom
    withAnimation(.easeInOut(duration: 0.2)) { session.cameras[scopeKey] = c }
    saveView()
  }

  private func frameOpening(_ opening: ScopeOpening, in viewport: CGSize) async {
    guard opening.ready, !opening.cards.isEmpty, !tab.framedScopes.contains(opening.scope) else { return }
    // A newly opened snapshot can still be computing default Card positions.
    for card in opening.cards {
      _ = await session.waitForPlacement(card)
      if Task.isCancelled { return }
    }
    guard opening.scope == scopeKey, tab.framedScopes.insert(opening.scope).inserted else { return }
    let measured = size == .zero ? viewport : size
    let saved = session.cameraUnobserved(opening.scope)
    let camera = saved.map { CanvasCamera(x: $0.x, y: $0.y, zoom: $0.zoom) }
    if camera?.showsCard(opening.cards.map(cardRect), in: measured) != true {
      fitAll(in: measured)
    }
  }

  /// A resize can hide Cards that were visible before the chat or sidebar moved.
  private func frameAfterResize(from old: CGSize, to new: CGSize) {
    guard old != new, new.width > 0, new.height > 0, tab.framedScopes.contains(scopeKey) else { return }
    let cards = cardKeys.map(cardRect)
    let c = currentCamera
    let camera = CanvasCamera(x: c.x, y: c.y, zoom: c.zoom)
    if camera.showsCard(cards, in: old), !camera.showsCard(cards, in: new) { fitAll(in: new) }
  }

  private struct SnapshotTarget: Equatable {
    let project: String
    let scope: CardKey
    let scheme: ColorScheme
  }

  private var snapshotTarget: SnapshotTarget? {
    guard showsCardViews, session.connected, session.endpointOverride == nil,
          let project = session.projectId else { return nil }
    return SnapshotTarget(project: project, scope: scopeKey, scheme: colorScheme)
  }

  /// A registration lives only as long as this tab shows this scope.
  private func serveSnapshots() async {
    guard let target = snapshotTarget else { return }
    let host = CoreHostClient.shared
    let id = UUID()
    let events = await host.viewEvents()
    defer {
      Task { try? await host.reportCanvas(project: target.project, session: id, scope: target.scope, closed: true) }
    }
    try? await host.reportCanvas(project: target.project, session: id, scope: target.scope)
    for await event in events {
      guard !Task.isCancelled, snapshotTarget == target else { return }
      switch event {
      case .connected:
        try? await host.reportCanvas(project: target.project, session: id, scope: target.scope)
      case .command(let command):
        guard command.session == id, command.project == target.project, case .canvasSnapshot = command.action else { continue }
        do {
          let png = try await snapshotPNG()
          try Task.checkCancellation()
          guard snapshotTarget == target else { return }
          try? await host.completeViewCommand(command, png: png)
        } catch {
          try? await host.completeViewCommand(command, error: "Could not capture the Canvas and all its visible panels")
        }
      }
    }
  }

  /// Draw the same layers with a private camera. ImageRenderer cannot draw
  /// WKWebView or Dawn surfaces, so supply each panel's own frame instead.
  private func snapshotPNG() async throws -> Data {
    var images: [UUID: NSImage] = [:]
    for (opening, _) in canvasCardViewRects {
      try Task.checkCancellation()
      images[opening.id] = try await session.cardViews.panelImage(opening.id)
    }
    try Task.checkCancellation()
    guard canvasCardViewRects.allSatisfy({ images[$0.0.id] != nil }) else { throw CancellationError() }
    var layout = settledLayout
    layout.panelImages = images
    layout.layoutCamera = (0, 0, 1)
    let wires = layout.routedWires()
    let bounds = layout.contentBounds(wires)
    return try Self.renderSnapshot(bounds: bounds) { camera in
      var frame = layout
      frame.layoutCamera = (camera.x, camera.y, camera.zoom)
      return frame.canvasLayer(wires)
        .background(CanvasGrid(camera: camera, show: prefs.showGrid, size: prefs.gridSize))
        .background(Color(nsColor: .textBackgroundColor))
        .environment(prefs)
        .environment(\.colorScheme, colorScheme)
    }
  }

  private enum SnapshotError: Error { case invalidBounds, encodingFailed }

  static func renderSnapshot<Content: View>(bounds: CGRect, draw: (CanvasCamera) -> Content) throws -> Data {
    let rect = bounds.isNull ? CGRect(x: 0, y: 0, width: 320, height: 180) : bounds.insetBy(dx: -32, dy: -32)
    guard rect.minX.isFinite, rect.minY.isFinite, rect.width.isFinite, rect.height.isFinite
    else { throw SnapshotError.invalidBounds }
    // Limit the logical drawing area too, so sparse workflows cannot make
    // the grid iterate over an arbitrarily large empty space.
    let zoom = min(1, 2560 / max(rect.width, rect.height))
    let camera = CanvasCamera(x: -rect.minX * zoom, y: -rect.minY * zoom, zoom: zoom)
    let width = max(1, rect.width * zoom), height = max(1, rect.height * zoom)
    let renderer = ImageRenderer(content: draw(camera).frame(width: width, height: height))
    renderer.scale = min(2, 2560 / max(width, height))
    // Keep the encoded image within the Agent's 10 MB base64 budget.
    for _ in 0..<3 {
      guard let image = renderer.cgImage,
            let png = NSBitmapImageRep(cgImage: image).representation(using: .png, properties: [:])
      else { break }
      if png.count <= 7_500_000 { return png }
      renderer.scale *= 0.65
    }
    throw SnapshotError.encodingFailed
  }

  private func contentBounds(_ wires: [RoutedWire]) -> CGRect {
    var rect = cardKeys.reduce(CGRect.null) { $0.union(cardRect($1)) }
    for n in session.notes(in: tab.scope) { rect = rect.union(noteRect(n)) }
    for (_, view) in canvasCardViewRects { rect = rect.union(view) }
    for g in session.groups(in: tab.scope) { rect = rect.union(groupRect(g)) }
    if let b = boundary { rect = rect.union(b.top).union(b.bottom) }
    for w in wires { rect = rect.union(w.path.boundingRect) }
    return rect
  }

  /// Frames everything shown in the scope: Cards, notes,
  /// groups, the Card in Card bars and the wires (feedback lanes run outside
  /// the Cards), in the part of the canvas its floating controls leave free.
  func fitAll(in viewport: CGSize? = nil) {
    let rect = contentBounds(routedWires())
    let viewport = viewport ?? size
    guard !rect.isNull, viewport.width > 0, viewport.height > 0 else { return }
    var c = CanvasCamera()
    c.fit(rect, in: viewport, insets: Self.fitInsets(top: topControlsHeight), maxZoom: 1.2, margin: 24)
    session.cameras[scopeKey] = (c.x, c.y, c.zoom)
    saveView()
  }

  /// The part of the canvas "fit all" frames: clear of the window's bars and
  /// capsules floating over its top (`top`) and of the bottom controls.
  static func fitInsets(top: CGFloat) -> EdgeInsets {
    EdgeInsets(top: top + 8, leading: 8, bottom: 48, trailing: 8)
  }
}

/// Menu and keyboard commands of a canvas (zoom, search, Esc, details).
private struct CommandHandlers: ViewModifier {
  let canvas: GraphCanvas

  func body(content: Content) -> some View {
    content
      .onReceive(NotificationCenter.default.publisher(for: .canvasZoom)) { n in canvas.handleZoom(n) }
      .onReceive(NotificationCenter.default.publisher(for: .canvasFind)) { n in canvas.handleFind(n) }
      .onExitCommand { canvas.escape() }
      .onReceive(NotificationCenter.default.publisher(for: .canvasShowDetails)) { n in canvas.handleDetails(n) }
      .onReceive(NotificationCenter.default.publisher(for: .canvasReveal)) { n in canvas.handleReveal(n) }
      .onReceive(NotificationCenter.default.publisher(for: .canvasDelete)) { n in canvas.handleDelete(n) }
      .onReceive(NotificationCenter.default.publisher(for: .canvasGroup)) { n in canvas.handleGroup(n) }
      .onReceive(NotificationCenter.default.publisher(for: .canvasAddDraft)) { n in canvas.handleAddDraft(n) }
      .onReceive(NotificationCenter.default.publisher(for: .canvasWriteDraft)) { n in canvas.handleWriteDraft(n) }
  }
}

struct IdBox: Identifiable { let id: String }

extension CGRect {
  var center: CGPoint { CGPoint(x: midX, y: midY) }
}

extension Path {
  /// The point halfway along the path.
  var midPoint: CGPoint? {
    let r = trimmedPath(from: 0.495, to: 0.505).boundingRect
    return r.isNull ? nil : r.center
  }
}

/// A bar standing for the outer Card's inputs (above) or outputs (below)
/// inside a Card in Card: public name, type and the inner port it maps to.
struct BoundaryBarView: View {
  let title: String
  let ports: [GraphCanvas.BoundaryPort]
  let input: Bool
  let zoom: CGFloat
  let rect: CGRect
  let cardTitle: (CardKey) -> String

  var body: some View {
    ZStack(alignment: .topLeading) {
      RoundedRectangle(cornerRadius: 8 * zoom).fill(Color.accentColor.opacity(0.08))
      RoundedRectangle(cornerRadius: 8 * zoom).strokeBorder(Color.accentColor.opacity(0.5), style: StrokeStyle(lineWidth: zoom, dash: [4 * zoom, 3 * zoom]))
      Label(title, systemImage: input ? "arrow.down.to.line" : "arrow.down.to.line.compact")
        .font(.system(size: 9.5 * zoom, weight: .semibold)).foregroundStyle(Color.accentColor)
        .padding(.leading, 8 * zoom).padding(.top, 3 * zoom)
      ForEach(Array(ports.enumerated()), id: \.offset) { _, p in
        let x = (p.point.x - rect.minX) * zoom
        VStack(spacing: 0) {
          Text(p.name).font(.system(size: 10 * zoom, weight: .medium)).lineLimit(1)
          if let t = p.type { Text(t).font(.system(size: 8 * zoom, design: .monospaced)).foregroundStyle(.secondary).lineLimit(1) }
        }
        // Too small to read, the names are left out (they stay on hover).
        .opacity(10 * zoom >= CardGeometry.minText ? 1 : 0)
        .frame(width: 104 * zoom)
        .position(x: x, y: rect.height * zoom / 2 + 5 * zoom)
        .help(p.inner.map { String(localized: "内部の接続先: \(cardTitle($0.0)).\($0.1)") }
              ?? String(localized: "内部の接続先が未設定です"))
        CanvasPortMark(port: PortData(name: p.name, connected: p.inner != nil, recorded: p.recorded),
                       output: input, zoom: zoom)
        .position(x: x, y: input ? rect.height * zoom : 0)
      }
    }
    .accessibilityElement(children: .combine)
    .accessibilityLabel(title + ": " + ports.map(\.name).joined(separator: ", "))
  }
}

/// Details shown near the pointer over a Card or a wire.
struct HoverBubble: View {
  struct Content {
    var title: String
    var subtitle: String
    var symbol: String
    var description: String?
    var recording: CardRecording?
    var lines: [String] = []
    /// A Card's stages with their state and time.
    var stages: [StageProgress.Item] = []
    var facts: [String] = []
    var status: String?
    var statusColor: Color = .secondary
    var problems: [String] = []
    var warnings: [String] = []
    /// What the failed invocation said, whole.
    var failure: String?
    /// Opens the log where the invocation failed.
    var openLog: (() -> Void)?

    /// What a Card's face leaves out: its description, its stages with their
    /// times, its run and the whole failure with a way to the log.
    @MainActor static func card(_ d: CardNodeData, details: (description: String?, lines: [String]), runId: String?, openLog: @escaping () -> Void) -> Content {
      var status = d.runText ?? d.idleText
      if let runId, d.invocation > 0 {
        status += String(localized: "（Run \(String(runId.prefix(8))) の中でこの Card の \(d.invocation) 回目の実行）")
      }
      // Where it runs, what it waits for, and whether it is working.
      var facts: [String] = []
      if let w = d.worker { facts.append(String(localized: "実行サービス") + ": " + w) }
      if let a = d.activityDetail { facts.append(a) }
      if let l = d.liveness { facts.append(l) }
      let failed = d.state == .failed || d.state == .blocked
      return .init(title: d.title, subtitle: d.kind.label, symbol: d.symbol ?? "xmark.octagon",
                   description: details.description,
                   recording: [.draft, .invalid, .subgraph].contains(d.kind) ? nil : d.recording, lines: details.lines,
                   stages: d.invocation > 0 ? d.stage?.marked(d.state).items ?? [] : [], facts: facts,
                   status: status, statusColor: failed ? StagePalette.failed : .secondary,
                   problems: d.errors, warnings: d.warnings, failure: failed ? d.failure : nil,
                   openLog: failed ? openLog : nil)
    }
  }

  let content: Content
  let viewport: CGSize
  let onScrollabilityChange: (Bool) -> Void
  @State private var detailHeight: CGFloat = 0

  private var wraps: Bool {
    !content.stages.isEmpty || content.failure != nil || (content.description?.count ?? 0) > 28 ||
      (content.lines + content.facts + content.problems + content.warnings + [content.status ?? ""]).contains { $0.count > 28 }
  }

  var body: some View {
    let width = max(1, min(340, viewport.width - 32))
    let height = max(1, viewport.height - 32)
    // Long content (diagnostics, a long description) scrolls where the canvas ends.
    let hasDiagnostics = !content.problems.isEmpty || !content.warnings.isEmpty || content.failure != nil || wraps
    let scrolls = hasDiagnostics && detailHeight > height
    Group {
      if hasDiagnostics {
        ScrollView {
          details.frame(width: width, alignment: .leading)
            .fixedSize(horizontal: false, vertical: true)
            .onGeometryChange(for: CGFloat.self) { $0.size.height } action: { detailHeight = $0 }
        }
        .scrollBounceBehavior(.basedOnSize)
        .scrollIndicators(scrolls ? .automatic : .hidden)
        .frame(width: width, height: min(height, max(1, detailHeight)))
      } else {
        details.frame(width: wraps ? width : nil, alignment: .leading)
      }
    }
    // It takes the pointer when there is something to scroll or click in it.
    .onChange(of: scrolls || content.openLog != nil, initial: true) { _, takes in onScrollabilityChange(takes) }
    .padding(10)
    .background(.regularMaterial, in: RoundedRectangle(cornerRadius: 9))
    .overlay(RoundedRectangle(cornerRadius: 9).strokeBorder(.secondary.opacity(0.25)))
    .shadow(color: .black.opacity(0.12), radius: 6, y: 2)
  }

  private var details: some View {
    VStack(alignment: .leading, spacing: 5) {
      HStack(spacing: 6) {
        cardSymbolImage(content.symbol).foregroundStyle(.secondary)
        Text(content.title).font(.callout.weight(.semibold)).lineLimit(1)
        if !content.subtitle.isEmpty { Text(content.subtitle).font(.caption).foregroundStyle(.secondary) }
      }
      if let description = content.description {
        Text(description).font(.caption).fixedSize(horizontal: false, vertical: true)
      }
      if let recording = content.recording {
        HStack(spacing: 6) {
          Text("入出力保存")
          Text(recording == .off ? String(localized: "オフ") : String(localized: "オン")).fontWeight(.semibold)
          if recording == .liveSources {
            Rectangle().fill(.primary.opacity(0.25)).frame(width: 1, height: 10).accessibilityHidden(true)
            Text("上流オフ")
          }
        }
        .font(.caption)
        .padding(.horizontal, 7).padding(.vertical, 3)
        .background(.primary.opacity(0.055), in: RoundedRectangle(cornerRadius: 4))
        .accessibilityElement(children: .combine)
      }
      ForEach(Array(content.lines.enumerated()), id: \.offset) { _, l in
        Text(l).font(.caption).fixedSize(horizontal: false, vertical: true)
      }
      if !content.stages.isEmpty {
        VStack(alignment: .leading, spacing: 3) {
          ForEach(content.stages) { item in
            let status = SectionStatus(item.status, waiting: item.waiting)
            HStack(spacing: 6) {
              StageDot(status: item.status, size: 9, waiting: item.waiting)
              Text(item.stage.label).font(.caption)
              Text(status == .waiting ? status.label : item.status.label).font(.caption)
                .foregroundStyle(StagePalette.statusText(status)).lineLimit(1)
              Spacer(minLength: 8)
              Text(item.seconds.map(formatDuration) ?? "—").font(.caption.monospacedDigit()).foregroundStyle(.secondary)
            }
          }
        }
      }
      ForEach(Array(content.facts.enumerated()), id: \.offset) { _, l in
        Text(l).font(.caption).foregroundStyle(.secondary).fixedSize(horizontal: false, vertical: true)
      }
      if let s = content.status { Text(s).font(.caption).foregroundStyle(content.statusColor).fixedSize(horizontal: false, vertical: true) }
      ForEach(Array(content.problems.enumerated()), id: \.offset) { _, p in
        Label(p, systemImage: "xmark.octagon").font(.caption).foregroundStyle(StagePalette.failed)
          .fixedSize(horizontal: false, vertical: true)
      }
      ForEach(Array(content.warnings.enumerated()), id: \.offset) { _, p in
        Label(p, systemImage: "exclamationmark.triangle").font(.caption).foregroundStyle(.orange)
          .fixedSize(horizontal: false, vertical: true)
      }
      if let f = content.failure {
        Text(verbatim: f).font(.caption.monospaced()).foregroundStyle(StagePalette.failed).textSelection(.enabled)
          .fixedSize(horizontal: false, vertical: true)
      }
      if let open = content.openLog {
        Button("ログの該当箇所を開く", action: open).buttonStyle(.link).font(.caption)
      }
    }
  }
}

/// Pointer input of a canvas that SwiftUI gestures do not give:
/// - mouse wheel: zoom around the pointer; ⌘-scroll as well
/// - trackpad two-finger scroll: pan (pinch is a SwiftUI gesture)
/// - middle-button drag, or Space + drag: pan with a mouse
/// Clicks, and everything while a text field or editor has focus, go on
/// to SwiftUI and AppKit as usual.
struct ScrollCatcher: NSViewRepresentable {
  let scrollIn: CGRect?
  let onScroll: (Double, Double, Double, CGPoint?) -> Void

  func makeNSView(context: Context) -> CatcherView { CatcherView(onScroll: onScroll) }
  func updateNSView(_ nsView: CatcherView, context: Context) {
    nsView.scrollIn = scrollIn
    nsView.onScroll = onScroll
  }

  final class CatcherView: NSView {
    var onScroll: (Double, Double, Double, CGPoint?) -> Void
    var scrollIn: CGRect?
    private var monitor: Any?
    private var spaceHeld = false
    private var panning = false

    init(onScroll: @escaping (Double, Double, Double, CGPoint?) -> Void) {
      self.onScroll = onScroll
      super.init(frame: .zero)
      monitor = NSEvent.addLocalMonitorForEvents(matching: [.keyDown, .keyUp]) { [weak self] e in
        guard let self, e.keyCode == 49, self.window?.isKeyWindow == true else { return e }  // space
        // Space is text wherever text is typed (an editor, a field, the
        // terminal): leave it alone there.
        if self.window?.firstResponder is NSTextInputClient { return e }
        if e.type == .keyDown {
          if !self.spaceHeld { self.spaceHeld = true; NSCursor.openHand.push() }
        } else if self.spaceHeld {
          self.spaceHeld = false
          NSCursor.pop()
        }
        return nil
      }
    }
    required init?(coder: NSCoder) { fatalError() }
    deinit { if let monitor { NSEvent.removeMonitor(monitor) } }

    override var isFlipped: Bool { true }
    override func hitTest(_ point: NSPoint) -> NSView? {
      switch NSApp.currentEvent?.type {
      case .scrollWheel?:
        return scrollIn?.contains(convert(point, from: superview)) == true ? nil : self
      case .otherMouseDown?, .otherMouseDragged?, .otherMouseUp?: return self
      case .leftMouseDown?, .leftMouseDragged?, .leftMouseUp?: return spaceHeld || panning ? self : nil
      default: return nil
      }
    }

    override func scrollWheel(with e: NSEvent) {
      let p = convert(e.locationInWindow, from: nil)
      if e.modifierFlags.contains(.command) {
        onScroll(0, 0, Double(e.scrollingDeltaY) * (e.hasPreciseScrollingDeltas ? 0.01 : 0.08), p)
      } else if !e.hasPreciseScrollingDeltas {
        // A mouse wheel (line steps): zoom around the pointer.
        onScroll(0, 0, Double(e.scrollingDeltaY) * 0.08, p)
      } else {
        onScroll(Double(e.scrollingDeltaX), Double(e.scrollingDeltaY), 0, nil)
      }
    }

    override func otherMouseDown(with e: NSEvent) { panning = true; NSCursor.closedHand.push() }
    override func otherMouseDragged(with e: NSEvent) { onScroll(Double(e.deltaX), Double(e.deltaY), 0, nil) }
    override func otherMouseUp(with e: NSEvent) { panning = false; NSCursor.pop() }
    override func mouseDown(with e: NSEvent) { panning = true }
    override func mouseDragged(with e: NSEvent) { onScroll(Double(e.deltaX), Double(e.deltaY), 0, nil) }
    override func mouseUp(with e: NSEvent) { panning = false }
  }
}
