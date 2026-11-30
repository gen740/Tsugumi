import AppKit
import SwiftUI
import TsugumiRPC
import TsugumiViewPresentation

// The Card canvas building blocks shared by the main canvas, the appearance
// preview in Settings and the preview in Card settings: Card data, geometry,
// the Card view, wires and a small self-contained canvas (CanvasSurface).
//
// Cards are drawn at the screen scale (sizes and fonts multiplied by the
// zoom) instead of being scaled as a bitmap, and placed on whole device
// pixels, so text stays sharp at any zoom. Ports, wires, the selection and
// hit-testing all use the same geometry and the same world → screen mapping.

// MARK: - Camera

/// The canvas's content, laid out for the camera `base` and shown through the
/// camera as it is now. The content is in a hosting view of its own, and a move
/// of the canvas changes the bounds of that view's parent and nothing of the
/// content: to SwiftUI a transform over the content costs time for every view
/// under it at every move, to AppKit moving a view costs the same whatever is
/// in it.
///
/// Zoomed, the content is scaled as it was drawn (soft for a moment). Once the
/// zoom has stopped, or a pan has gone further than the content reaches beyond
/// the canvas (`margin`, on every side), `onSettled` has it laid out again for
/// the camera of the moment.
struct CanvasPanHost<Content: View>: NSViewRepresentable {
  let session: ProjectSession
  let scope: CardKey
  let base: CanvasCamera
  /// Counts the passes that laid the content out: the hosting view takes the content of a new pass only.
  let pass: Int
  let margin: CGFloat
  /// What of the content takes the mouse (the canvas's own units): anywhere
  /// else a click is the canvas's (its background's gestures and menu).
  let solid: [CGRect]
  let onSettled: () -> Void
  let content: Content

  init(session: ProjectSession, scope: CardKey, base: CanvasCamera, pass: Int, margin: CGFloat, solid: [CGRect],
       onSettled: @escaping () -> Void, @ViewBuilder content: () -> Content) {
    self.session = session
    self.scope = scope
    self.base = base
    self.pass = pass
    self.margin = margin
    self.solid = solid
    self.onSettled = onSettled
    self.content = content()
  }

  final class Mover: NSView {
    override var isFlipped: Bool { true }
  }

  final class Container: NSView {
    let mover = Mover()
    let hosting = NSHostingView(rootView: AnyView(EmptyView()))
    var pass = -1
    var base = CanvasCamera()
    var now = CanvasCamera()
    var margin: CGFloat = 0
    var solid: [CGRect] = []
    var settle: Task<Void, Never>?
    override var isFlipped: Bool { true }

    override init(frame: NSRect) {
      super.init(frame: frame)
      wantsLayer = true
      layer?.masksToBounds = true
      mover.wantsLayer = true
      // The canvas supplies window-relative coordinates. Keep the nested
      // hosting view from adding the window's top inset a second time.
      hosting.safeAreaRegions = []
      addSubview(mover)
      mover.addSubview(hosting)
    }

    required init?(coder: NSCoder) { fatalError() }

    override func layout() {
      super.layout()
      place()
    }

    /// Where the content is, from the camera of the moment: a point q of it
    /// (laid out for `base`) is shown at q × scale + d.
    var shift: (scale: CGFloat, dx: CGFloat, dy: CGFloat) {
      let scale = now.zoom / base.zoom
      return (scale, now.x - base.x * scale, now.y - base.y * scale)
    }

    func place() {
      let (scale, dx, dy) = shift
      mover.frame = bounds
      mover.bounds = CGRect(x: -dx / scale, y: -dy / scale, width: bounds.width / scale, height: bounds.height / scale)
      let whole = CGRect(origin: .zero, size: bounds.size).insetBy(dx: -margin, dy: -margin)
      if hosting.frame != whole { hosting.frame = whole }
    }

    override func hitTest(_ point: NSPoint) -> NSView? {
      let p = superview.map { convert(point, from: $0) } ?? point
      let world = CGPoint(x: (p.x - now.x) / now.zoom, y: (p.y - now.y) / now.zoom)
      guard solid.contains(where: { $0.contains(world) }) else { return nil }
      return super.hitTest(point)
    }
  }

  func makeNSView(context: Context) -> Container { Container() }

  static func dismantleNSView(_ view: Container, coordinator: ()) {
    view.settle?.cancel()
  }

  func updateNSView(_ view: Container, context: Context) {
    if view.pass != pass {
      view.pass = pass
      view.base = base
      view.margin = margin
      view.solid = solid
      let environment = context.environment
      view.hosting.rootView = AnyView(content.transformEnvironment(\.self) { $0 = environment })
    }
    let c = session.cameras[scope] ?? (40, 40, 1)
    view.now = CanvasCamera(x: c.x, y: c.y, zoom: c.zoom)
    view.place()
    view.settle?.cancel()
    guard view.now != view.base else { return }
    let (scale, dx, dy) = view.shift
    // A pan within what the content covers needs nothing more: it is where AppKit has it.
    // Past that, it is laid out again at once; zoomed, when the canvas has stopped.
    let beyond = max(abs(dx), abs(dy)) > margin * 0.8
    guard scale != 1 || beyond else { return }
    let done = onSettled
    view.settle = Task { @MainActor in
      if scale != 1 { try? await Task.sleep(for: .milliseconds(140)) }
      if !Task.isCancelled { done() }
    }
  }
}

/// The canvas's grid of dots, which follows the camera by itself.
struct CanvasDots: View {
  let session: ProjectSession
  let scope: CardKey
  let shown: Bool
  let spacing: Double

  var body: some View {
    let camera = session.cameras[scope] ?? (40, 40, 1)
    CanvasGrid(camera: CanvasCamera(x: camera.x, y: camera.y, zoom: camera.zoom),
               show: shown, size: spacing)
  }
}

/// A part of the canvas that is drawn again only when what it shows changes
/// (`key`), not at every move of the canvas: its place is given outside of it.
/// The content's closures are those of when the key last changed, so the key
/// names everything they depend on that is not read when they are called.
/// Without a key it is drawn again every time.
struct Settled<Key: Equatable, Content: View>: View, @MainActor Equatable {
  let key: Key?
  @ViewBuilder let content: () -> Content

  static func == (a: Self, b: Self) -> Bool { a.key != nil && a.key == b.key }

  var body: some View { content() }
}

extension View {
  /// Places a view drawn at screen scale (`size` × `zoom`) with its top-left
  /// corner at `topLeft` (screen units), using the same coordinates as the wires.
  func placeScaled(at topLeft: CGPoint, size: CGSize, zoom: Double) -> some View {
    let w = size.width * zoom, h = size.height * zoom
    return frame(width: w, height: h).position(x: topLeft.x + w / 2, y: topLeft.y + h / 2)
  }

  /// Places a view of `size` world units (frames, notes, groups) laid out at
  /// screen size: the view draws itself at `canvasZoom` (fonts and spacing
  /// times the zoom), so text stays sharp at any zoom (nothing is scaled up
  /// as a bitmap).
  func place(at topLeft: CGPoint, size: CGSize, zoom: Double) -> some View {
    frame(width: size.width * zoom, height: size.height * zoom, alignment: .topLeading)
      .environment(\.canvasZoom, CGFloat(zoom))
      .position(x: topLeft.x + size.width * zoom / 2, y: topLeft.y + size.height * zoom / 2)
  }
}

// MARK: - Card view

/// Writing a Draft on its Card: what is typed so far, where it goes, and how it ends.
struct DraftEdit {
  let content: Binding<String>
  /// Done, the focus having moved elsewhere (false) or by the keyboard (true).
  let onDone: (_ byKey: Bool) -> Void
}

/// A Card as drawn on every canvas, at the screen scale `zoom`.
struct CardNodeView: View {
  let data: CardNodeData
  var zoom: Double = 1
  var selected = false
  var portsEditable = true
  var onPortDrag: ((String, CGPoint) -> Void)?
  var onPortDrop: ((String, CGPoint) -> Void)?
  /// Dragging from an input port (a wire drawn back to an output).
  var onInputDrag: ((String, CGPoint) -> Void)?
  var onInputDrop: ((String, CGPoint) -> Void)?
  var onStageTap: ((Stage) -> Void)?
  /// The badge of open comments: opens them (nil: only shows the number).
  var onComments: (() -> Void)?
  /// What the start Card's button does now (nil: not offered).
  enum StartButton: Equatable {
    case run(enabled: Bool)
    case stop(enabled: Bool)

    /// Whether it shows stop, and whether it can be pressed.
    var shown: (stop: Bool, enabled: Bool) {
      switch self {
      case .run(let e): return (false, e)
      case .stop(let e): return (true, e)
      }
    }
  }
  var start: StartButton?
  /// The root start Card: its button is what ⌘R does, and the guide's "run".
  var rootStart = false
  /// The start Card's button: runs the workflow from it, or stops the run.
  var onRun: (() -> Void)?
  var onStop: (() -> Void)?
  var draftEdit: DraftEdit?
  private enum DraftField { case content }
  @FocusState private var draftField: DraftField?

  private var edit: DraftEdit? { data.draftEditing ? draftEdit : nil }
  private var z: CGFloat { CGFloat(zoom) }
  private func s(_ v: CGFloat) -> CGFloat { v * z }
  private func font(_ size: CGFloat, _ weight: Font.Weight = .regular, mono: Bool = false) -> Font {
    .system(size: max(6, size * z), weight: weight, design: mono ? .monospaced : .default)
  }

  var body: some View {
    let g = CardGeometry(data)
    let size = CGSize(width: g.size.width * z, height: g.size.height * z)
    let o = g.outlineRect
    let outline = CGRect(x: o.minX * z, y: o.minY * z, width: o.width * z, height: o.height * z)
    let path = g.outline(in: outline, cornerScale: z)
    ZStack(alignment: .topLeading) {
      path.fill(fillColor)
        .shadow(color: .black.opacity(selected ? 0.2 : 0.07), radius: selected ? 4 : 1.5, y: 1)
      switch g.shape {
      case .card: cardBody(g)
      case .start: startBody(outline: outline)
      default: routingBody(g, outline: outline)
      }
      path.stroke(borderColor, style: StrokeStyle(lineWidth: selected ? 2.4 : 1, dash: data.isDraft ? [5 * z, 3 * z] : []))
        .allowsHitTesting(false)
      portLabels(g)
      portMarks(g)
      if data.openComments > 0 { commentsBadge(outline: outline) }
    }
    .frame(width: size.width, height: size.height, alignment: .topLeading)
    // The outline and the ports: a port sits on the edge, and the half of it
    // outside the outline must still start a wire.
    .contentShape(Self.hitShape(data, zoom: zoom, newPorts: onPortDrag != nil && portsEditable))
    .accessibilityElement(children: .contain)
    .accessibilityLabel(accessibilityText)
  }

  /// On the outline's top right corner, for every shape of Card.
  private func commentsBadge(outline: CGRect) -> some View {
    Button { onComments?() } label: {
      HStack(spacing: s(2)) {
        Image(systemName: "bubble.left").font(font(9, .semibold))
        Text(verbatim: "\(data.openComments)").font(font(9.5, .semibold)).monospacedDigit()
      }
      .foregroundStyle(.white)
      .padding(.horizontal, s(4))
      .frame(minWidth: s(15), minHeight: s(15))
      .background(Color.accentColor, in: Capsule())
    }
    .buttonStyle(.plain)
    .disabled(onComments == nil)
    .help("未解決のコメント \(data.openComments) 件")
    .accessibilityLabel(String(localized: "未解決のコメント \(data.openComments) 件"))
    .alignmentGuide(.leading) { $0.width * 0.7 - outline.maxX }
    .alignmentGuide(.top) { $0.height / 2 - outline.minY }
  }

  /// What of a Card takes the mouse, in its view's own units at `zoom`: the
  /// outline, the ports (with the new-port handles of a Draft) and the
  /// comments badge. The debug panel draws the same shape.
  static func hitShape(_ data: CardNodeData, zoom: Double, newPorts: Bool) -> Path {
    let g = CardGeometry(data)
    let z = CGFloat(zoom)
    let o = g.outlineRect
    let outline = g.outline(in: CGRect(x: o.minX * z, y: o.minY * z, width: o.width * z, height: o.height * z), cornerScale: z)
    // A rotated outline can wind opposite to a port rectangle. Appending
    // subpaths would then cut holes in their overlap, so take their union.
    var p = outline
    if data.openComments > 0 {
      // The badge sits half outside the outline and must still take the click.
      let badge = max(16, 18 * z)
      p = p.union(Path(CGRect(x: outline.boundingRect.maxX - badge, y: outline.boundingRect.minY - badge / 2, width: badge * 1.4, height: badge)))
    }
    let hit = g.portHitSize(zoom: z)
    for (list, output) in [(data.inputs, false), (data.outputs, true)] {
      for port in list {
        let pt = g.port(port.name, output: output)
        p = p.union(Path(CGRect(x: pt.x * z - hit / 2, y: pt.y * z - hit / 2, width: hit, height: hit)))
      }
      if newPorts, let pt = g.newPortPoint(output: output) {
        p = p.union(Path(CGRect(x: pt.x * z - hit / 2, y: pt.y * z - hit / 2, width: hit, height: hit)))
      }
    }
    return p
  }

  private var accessibilityText: String {
    var parts = ["Card \(data.title)", data.kind.label, data.runText ?? data.idleText]
    if let s = data.summary { parts.append(s) }
    if !data.errors.isEmpty { parts.append(data.errors.joined(separator: " ")) }
    return parts.joined(separator: ", ")
  }

  private var fillColor: Color {
    data.isRouting ? Color(nsColor: .underPageBackgroundColor) : Color(nsColor: .controlBackgroundColor)
  }

  // MARK: Ordinary Card

  private func cardBody(_ g: CardGeometry) -> some View {
    VStack(alignment: .leading, spacing: 0) {
      Color.clear.frame(height: s(g.topLabels))
      if g.face {
        face(g).frame(height: s(CardGeometry.face))
      } else if g.untitled {
        Color.clear.frame(height: s(g.headerRow))
      } else {
        header.frame(height: s(CardGeometry.header))
      }
      if g.draft { draftBody(g) }
      if g.summary, let summary = data.summary {
        Text(summary).font(font(10)).foregroundStyle(Tsugumi_Data_CardState.failed.color)
          .lineLimit(1).truncationMode(.tail).help(summary)
          .padding(.horizontal, s(10)).frame(height: s(CardGeometry.summaryRow), alignment: .top)
      }
    }
    .frame(width: s(g.cardWidth), alignment: .leading)
    // Done when the focus has left both of a Draft's fields (not on the way
    // from one to the other).
    .onChange(of: draftField) { _, field in
      guard field == nil, edit != nil else { return }
      Task { @MainActor in
        await Task.yield()
        if draftField == nil { edit?.onDone(false) }
      }
    }
    // The content is what is written first: a name is not needed.
    .task(id: edit != nil) { if edit != nil { draftField = .content } }
  }

  /// A Draft's content, written on the Card while it is being edited.
  @ViewBuilder private func draftBody(_ g: CardGeometry) -> some View {
    if let edit {
      // No box: the text stays where it is on the Card (the editor insets its text by 5).
      VStack(alignment: .leading, spacing: s(2)) {
        ZStack(alignment: .topLeading) {
          if edit.content.wrappedValue.isEmpty {
            Text("何を受け取り、何を出し、どう処理するかを書きます").font(font(11)).foregroundStyle(.tertiary)
              .padding(.horizontal, 5).allowsHitTesting(false)
          }
          TextEditor(text: edit.content)
            .font(font(11)).foregroundStyle(.secondary).scrollContentBackground(.hidden)
            // A scroll bar only when the text does not fit.
            .scrollIndicators(draftTextFits(edit.content.wrappedValue, g) ? .never : .automatic)
            .focused($draftField, equals: .content)
            .onExitCommand { edit.onDone(true) }
            .onKeyPress(.return, phases: .down) { press in
              guard press.modifiers.contains(.command) else { return .ignored }
              edit.onDone(true)
              return .handled
            }
            .accessibilityLabel("Draft の内容")
        }
      }
      .padding(.horizontal, max(0, s(10) - 5)).padding(.bottom, s(8))
      .frame(height: s(g.draftRow), alignment: .top)
    } else {
      Group { if let text = data.summary { Text(verbatim: text) } else { Text("ダブルクリックで内容を書く") } }
        .font(font(11)).foregroundStyle(.secondary).opacity(data.summary == nil ? 0.6 : 1)
        .lineLimit(3).truncationMode(.tail)
        .frame(maxWidth: .infinity, alignment: .topLeading)
        .padding(.horizontal, s(10))
        .frame(height: s(g.draftRow), alignment: .top)
    }
  }

  /// Whether a Draft's content fits in the room it has while it is being written.
  private func draftTextFits(_ text: String, _ g: CardGeometry) -> Bool {
    let width = s(g.cardWidth - 20)
    let box = (text as NSString).boundingRect(with: CGSize(width: width, height: .greatestFiniteMagnitude),
                                              options: [.usesLineFragmentOrigin, .usesFontLeading],
                                              attributes: [.font: NSFont.systemFont(ofSize: max(6, 11 * z))])
    return box.height <= s(g.draftRow - 8)
  }

  private var header: some View {
    HStack(spacing: s(6)) {
      Image(systemName: data.symbol ?? "xmark.octagon").font(font(12)).foregroundStyle(.secondary).frame(width: s(15))
      Text(verbatim: data.untitled && edit == nil ? data.summary?.split(separator: "\n").first.map(String.init) ?? data.title : data.title)
        .font(font(12, .semibold)).lineLimit(1).truncationMode(.tail)
      if edit == nil { Spacer(minLength: s(2)) }
      ForEach(data.permissions, id: \.rawValue) { p in
        Image(systemName: p.symbol).font(font(10)).foregroundStyle(p == .sandboxOff ? .orange : .secondary).help(p.label)
      }
      stateBadge
    }
    .padding(.horizontal, s(9))
  }

  /// An ordinary Card: its name (two lines at most) and its status line, with
  /// the stage circles on the right. The marks sit beside the name's first line.
  private func face(_ g: CardGeometry) -> some View {
    HStack(alignment: .center, spacing: s(8)) {
      VStack(alignment: .leading, spacing: s(1)) {
        HStack(alignment: .firstTextBaseline, spacing: s(4)) {
          Text(verbatim: data.title).font(font(12, .semibold)).lineLimit(2).truncationMode(.tail)
            .fixedSize(horizontal: false, vertical: true)
          Spacer(minLength: 0)
          marks
        }
        TimelineView(.periodic(from: .now, by: 30)) { t in
          let line = data.statusLine(now: t.date)
          Text(verbatim: line.text).font(font(10)).foregroundStyle(line.color)
            .lineLimit(1).truncationMode(.tail)
            .help(line.hover ?? "")
        }
      }
      .frame(maxWidth: .infinity, alignment: .leading)
      if g.stages {
        StageDots(progress: (data.stage.flatMap { data.invocation > 0 ? $0 : nil } ?? .notRun(code: true)).marked(data.state),
                  zoom: zoom, onTap: onStageTap)
      } else if data.kind == .subgraph {
        Image(systemName: data.symbol ?? "link").font(font(10)).foregroundStyle(.secondary)
      }
    }
    .padding(.leading, s(10)).padding(.trailing, s(9))
  }

  /// Permissions and warnings.
  @ViewBuilder private var marks: some View {
    ForEach(data.permissions, id: \.rawValue) { p in
      Image(systemName: p.symbol).font(font(10)).foregroundStyle(p == .sandboxOff ? .orange : .secondary).help(p.label)
    }
    if !data.warnings.isEmpty {
      Image(systemName: "exclamationmark.triangle.fill").font(font(10)).foregroundStyle(.yellow)
        .help(data.warnings.joined(separator: "\n"))
    }
  }

  /// State icon and invocation number.
  @ViewBuilder private var stateBadge: some View {
    if !data.errors.isEmpty, data.state != .failed {
      CardStateMark(state: .failed, size: s(9))
    } else if let st = data.state, st != .notStarted {
      HStack(spacing: s(2)) {
        CardStateMark(state: st, size: s(9))
        if data.invocation > 0 { Text("#\(data.invocation)").monospacedDigit().foregroundStyle(.secondary) }
      }
      .font(font(10))
      .help(data.runText ?? st.label)
    }
  }

  // MARK: Start Card

  /// Its name and a small run button (stop while a run is on); the run's state beside the name.
  private func startBody(outline: CGRect) -> some View {
    HStack(spacing: s(6)) {
      startButton
      Text(data.title).font(font(12, .semibold)).lineLimit(1).truncationMode(.tail)
      Spacer(minLength: 0)
      startStatus.help(data.state?.label ?? StageProgress.Status.pending.label)
    }
    .padding(.horizontal, s(7))
    .frame(width: outline.width, height: outline.height)
  }

  /// The start Card's last state as one stage circle (not run: an empty
  /// ring); the run gear while it is under way.
  @ViewBuilder private var startStatus: some View {
    let state = data.state ?? .notStarted
    if [.waiting, .ready, .preparing, .running].contains(state) {
      RunGear(size: s(11))
    } else {
      CardStateMark(state: state, size: s(9))
    }
  }

  /// Runs the workflow from this Card; while a run is on, stops it.
  @ViewBuilder private var startButton: some View {
    let (stop, enabled) = start?.shown ?? (false, false)
    let run = String(localized: "ここから Workflow を実行")
    let button = Button { stop ? onStop?() : onRun?() } label: {
      Image(systemName: stop ? "stop.fill" : "play.fill").font(font(9, .bold)).foregroundStyle(.white)
        .frame(width: s(20), height: s(20))
        .background(Circle().fill(!enabled ? Color.secondary : stop ? Color.red : Color.accentColor))
    }
    .buttonStyle(.plain)
    .disabled(!enabled)
    .accessibilityLabel(stop ? "停止" : "実行")
    .help(stop ? tip(String(localized: "Workflow の実行を停止（チャットの回答停止とは別の操作です）"), .stop)
               : rootStart ? tip(run, .run) : run)
    if rootStart { button.guideTarget("run", radius: s(10), zoom: zoom) } else { button }
  }

  // MARK: Routing Card

  /// The Card's icon, coloured by the state; name and details on hover.
  private func routingBody(_ g: CardGeometry, outline: CGRect) -> some View {
    let center = g.iconCenter(in: outline)
    return Image(systemName: data.symbol ?? "xmark.octagon")
      .font(font(10, .semibold))
      .foregroundStyle(data.state.map { $0 == .notStarted ? Color.secondary : $0.color } ?? .secondary)
      .position(center)
      .help(data.title + " · " + data.kind.label + (data.runText.map { " · " + $0 } ?? ""))
  }

  // MARK: Ports

  /// Port names centred on their ports; hidden when there is no room (the
  /// whole name and type then show on hover).
  @ViewBuilder private func portLabels(_ g: CardGeometry) -> some View {
    if g.showLabels(input: true) { ForEach(data.inputs, id: \.name) { p in label(p, g, output: false) } }
    if g.showLabels(input: false) { ForEach(data.outputs, id: \.name) { p in label(p, g, output: true) } }
  }

  private func label(_ p: PortData, _ g: CardGeometry, output: Bool) -> some View {
    let pt = g.port(p.name, output: output)
    let w = g.spacing(input: !output)
    let label = Text(p.name).font(font(9.5)).foregroundStyle(.secondary).lineLimit(1).truncationMode(.middle)
    if g.shape == .card {
      // Inside an ordinary Card: below its input, above its output.
      let half = CardGeometry.portRow / 2 + 0.5
      return AnyView(label.frame(width: s(w)).position(x: s(pt.x), y: s(pt.y + (output ? -half : half))).allowsHitTesting(false))
    }
    // Beside the port of a routing Card, so the wire (vertical at the port)
    // never runs through the name: right of it, or left on the left half.
    let left = pt.x < g.outlineRect.midX - 1 && g.spacing(input: !output) < 70
    let lw: CGFloat = max(CardGeometry.minLabel, min(w, 80))
    let dy: CGFloat = output ? CardGeometry.portRow / 2 : -CardGeometry.portRow / 2
    let x = left ? pt.x - 6 - lw / 2 : pt.x + 6 + lw / 2
    return AnyView(label.frame(width: s(lw), alignment: left ? .trailing : .leading)
      .position(x: s(x), y: s(pt.y + dy)).allowsHitTesting(false))
  }

  /// Inputs are small squares, outputs small circles; dragging from either
  /// draws a wire to connect (it takes priority over moving the Card). The
  /// hit area is larger than the mark.
  private func portMarks(_ g: CardGeometry) -> some View {
    let mark = g.shape == .card ? max(6, s(8)) : s(8)
    let hit = g.portHitSize(zoom: z)
    return ZStack(alignment: .topLeading) {
      ForEach(data.inputs, id: \.name) { p in
        let pt = g.port(p.name, output: false)
        RoundedRectangle(cornerRadius: max(1, s(1.5)))
          .fill(Color(nsColor: .controlBackgroundColor))
          .overlay(RoundedRectangle(cornerRadius: max(1, s(1.5))).strokeBorder(.secondary, lineWidth: 1.4))
          .frame(width: mark, height: mark)
          .frame(width: hit, height: hit)
          .contentShape(Rectangle())
          .position(x: s(pt.x), y: s(pt.y))
          .highPriorityGesture(DragGesture(minimumDistance: 1, coordinateSpace: .named("canvas"))
            .onChanged { onInputDrag?(p.name, $0.location) }
            .onEnded { onInputDrop?(p.name, $0.location) })
          .help(portHelp(p, output: false) + (onInputDrag != nil ? String(localized: "（ドラッグして出力ポートへ接続）") : ""))
      }
      ForEach(data.outputs, id: \.name) { p in
        let pt = g.port(p.name, output: true)
        Circle().fill(Color.accentColor)
          .frame(width: mark, height: mark)
          .frame(width: hit, height: hit)
          .contentShape(Circle())
          .position(x: s(pt.x), y: s(pt.y))
          .highPriorityGesture(DragGesture(minimumDistance: 1, coordinateSpace: .named("canvas"))
            .onChanged { onPortDrag?(p.name, $0.location) }
            .onEnded { onPortDrop?(p.name, $0.location) })
          .help(portHelp(p, output: true) + (onPortDrag != nil ? String(localized: "（ドラッグして入力ポートへ接続）") : ""))
      }
      if onPortDrag != nil, portsEditable {
        newPortMark(g, output: false)
        newPortMark(g, output: true)
      }
    }
  }

  /// Dragging from here draws a wire attached directly to the Draft on this
  /// side (nothing is drawn until the pointer is over it).
  @ViewBuilder private func newPortMark(_ g: CardGeometry, output: Bool) -> some View {
    if let pt = g.newPortPoint(output: output) {
      NewPortMark(mark: max(6, s(8)), hit: max(16, s(18)))
        .position(x: s(pt.x), y: s(pt.y))
        .highPriorityGesture(DragGesture(minimumDistance: 1, coordinateSpace: .named("canvas"))
          .onChanged { (output ? onPortDrag : onInputDrag)?(CardGeometry.newPort, $0.location) }
          .onEnded { (output ? onPortDrop : onInputDrop)?(CardGeometry.newPort, $0.location) })
        .help(output ? "ドラッグして次の Card へ接続（出力は線に合わせて作られます）" : "ドラッグして前の Card から接続（入力は線に合わせて作られます）")
    }
  }

  private func portHelp(_ p: PortData, output: Bool) -> String {
    var s = (output ? String(localized: "出力 ") : String(localized: "入力 ")) + p.name
    if let t = p.typeName { s += " : \(t)" }
    return s
  }

  private var borderColor: Color {
    if selected { return .accentColor }
    // A Card whose definition cannot be read is drawn as a failure.
    if data.kind == .invalid { return Tsugumi_Data_CardState.failed.color.opacity(0.7) }
    if let s = data.state, s != .notStarted { return s.color.opacity(0.7) }
    return .secondary.opacity(data.isDraft ? 0.7 : 0.4)
  }
}

/// A place to start a wire from: shows only under the pointer.
private struct NewPortMark: View {
  let mark: CGFloat
  let hit: CGFloat
  @State private var over = false

  var body: some View {
    Circle().fill(Color.accentColor).opacity(over ? 1 : 0)
      .frame(width: mark, height: mark)
      .frame(width: hit, height: hit)
      .contentShape(Circle())
      .onHover { over = $0 }
  }
}

/// Stages of the latest invocation as small circles stacked top to bottom
/// (build, run, validate). Shape and colour say how each went; a click opens
/// that stage in the log.
struct StageDots: View {
  let progress: StageProgress
  var zoom: Double = 1
  var onTap: ((Stage) -> Void)?
  static let dot: CGFloat = 9
  static let gap: CGFloat = 4

  private func s(_ v: CGFloat) -> CGFloat { v * CGFloat(zoom) }

  var body: some View {
    VStack(spacing: s(Self.gap)) {
      ForEach(progress.items) { item in
        let waits = item.waiting
        Button { onTap?(item.stage) } label: { StageDot(status: item.status, size: s(Self.dot), waiting: waits) }
          .buttonStyle(.plain)
          .disabled(onTap == nil)
          .help(Self.help(item, tappable: onTap != nil, waiting: waits))
          .accessibilityLabel(item.stage.label + "：" + SectionStatus(item.status, waiting: waits).label)
      }
    }
    .accessibilityElement(children: .contain)
  }

  static func help(_ item: StageProgress.Item, tappable: Bool, waiting: Bool = false) -> String {
    var t = item.stage.label + "：" + SectionStatus(item.status, waiting: waiting).label
    if let sec = item.seconds { t += " · " + formatDuration(sec) }
    if item.status == .failed || item.status == .cancelled { t += String(localized: "（クリックでこの段階のログ）") }
    else if tappable, item.status != .pending { t += String(localized: "（クリックでログ）") }
    return t
  }

}

/// The stage states' colours, one set for the Card's circles, the log's
/// pipeline line and sections and the hover's stage table: Okabe–Ito, safe
/// for colour-blind readers, darker on a light ground. Done is blue, cached
/// and reused a lighter sky blue, running and waiting orange, stopped grey;
/// failed and blocked use the red the owner chose by eye against the running
/// orange and the done blue in both themes. Shapes and marks tell
/// them apart as well. The same set as STAGE_COLOR in the Web UI (styles.css).
enum StagePalette {
  static let done = dynamic(0x0072B2, dark: 0x3D9BE0)
  static let reuse = dynamic(0x3D9BE0, dark: 0x9BD3F3)
  static let run = dynamic(0xC07A00, dark: 0xE69F00)
  static let failed = Color(nsColor: rgb(0xFF4A4A))
  static let cancelled = dynamic(0x8E8E93, dark: 0x98989D)

  static func color(_ status: SectionStatus) -> Color {
    switch status {
    case .pending, .skipped: return .secondary
    case .waiting, .running: return run
    case .done: return done
    case .cached, .reused: return reuse
    case .failed, .blocked: return failed
    case .cancelled: return cancelled
    }
  }

  static func statusText(_ status: SectionStatus) -> Color {
    status == .failed || status == .blocked ? failed : .secondary
  }

  private static func rgb(_ v: UInt32) -> NSColor {
    NSColor(srgbRed: CGFloat(v >> 16 & 0xFF) / 255, green: CGFloat(v >> 8 & 0xFF) / 255, blue: CGFloat(v & 0xFF) / 255, alpha: 1)
  }

  private static func dynamic(_ light: UInt32, dark: UInt32) -> Color {
    return Color(nsColor: NSColor(name: nil) { $0.bestMatch(from: [.darkAqua, .aqua]) == .darkAqua ? rgb(dark) : rgb(light) })
  }
}

/// One stage circle: an empty ring before it is reached, a spinning arc while
/// it runs, a dashed ring while it waits (for the worker). Once it ended a
/// shape says how, not the colour alone: done is filled, cached a ring with a
/// dot, reused filled with a hole, failed filled with a cross, stopped filled
/// with a bar. A stage that never ran because the Card was skipped is the
/// grey empty ring with a slash; because it was blocked, a red ring with a
/// thin red cross. The same geometry as StageDot in the Web UI.
struct StageDot: View {
  let status: StageProgress.Status
  let size: CGFloat
  var waiting = false

  var body: some View {
    let c = StagePalette.color(SectionStatus(status, waiting: waiting))
    let line = max(0.8, size * 0.15)
    Group {
      switch status {
      case .running where waiting:
        Circle().fill(Color(nsColor: .controlBackgroundColor))
          .overlay(Circle().inset(by: line * 0.6)
            .stroke(c, style: StrokeStyle(lineWidth: line * 1.1, dash: [size * 0.22, size * 0.16])))
      case .pending, .notRun:
        Circle().fill(Color(nsColor: .controlBackgroundColor))
          .overlay(Circle().strokeBorder(c.opacity(0.6), lineWidth: line))
      case .skipped, .blocked:
        unreachedMark(c, line: line)
      case .running:
        // Turns for as long as the stage runs.
        TimelineView(.animation(minimumInterval: 1.0 / 30)) { t in
          let angle = t.date.timeIntervalSinceReferenceDate.truncatingRemainder(dividingBy: 1) * 360
          ZStack {
            Circle().fill(Color(nsColor: .controlBackgroundColor))
            Circle().strokeBorder(c.opacity(0.25), lineWidth: line * 1.2)
            Circle().inset(by: line * 0.6).trim(from: 0, to: 0.3)
              .stroke(c, style: StrokeStyle(lineWidth: line * 1.2, lineCap: .round))
              .rotationEffect(.degrees(angle))
          }
        }
      default:
        ended(c, line: line)
      }
    }
    .frame(width: size, height: size)
    .contentShape(Circle().inset(by: -size * 0.3))
  }

  /// A stage that never ran: an empty ring (grey for skipped, red for
  /// blocked) with a slash from bottom left to top right (skipped) or a thin
  /// cross (blocked) inside.
  private func unreachedMark(_ c: Color, line: CGFloat) -> some View {
    Canvas { g, box in
      let d = box.width, r = d / 2
      let ink = status == .skipped ? c.opacity(0.6) : c
      g.fill(Path(ellipseIn: CGRect(origin: .zero, size: box)), with: .color(Color(nsColor: .controlBackgroundColor)))
      g.stroke(Path(ellipseIn: CGRect(origin: .zero, size: box).insetBy(dx: line / 2, dy: line / 2)), with: .color(ink), lineWidth: line)
      var mark = Path()
      if status == .skipped {
        let o = (r - line) * 0.7071
        mark.move(to: CGPoint(x: r - o, y: r + o)); mark.addLine(to: CGPoint(x: r + o, y: r - o))
      } else {
        let k = d * 0.19
        mark.move(to: CGPoint(x: r - k, y: r - k)); mark.addLine(to: CGPoint(x: r + k, y: r + k))
        mark.move(to: CGPoint(x: r + k, y: r - k)); mark.addLine(to: CGPoint(x: r - k, y: r + k))
      }
      g.stroke(mark, with: .color(ink), style: StrokeStyle(lineWidth: line * (status == .skipped ? 1 : 0.85), lineCap: .round))
    }
  }

  /// An ended stage: its fill and mark, cut out in the background colour.
  private func ended(_ c: Color, line: CGFloat) -> some View {
    Canvas { g, box in
      let d = box.width, r = d / 2, k = d * 0.2, mark = max(1, d * 0.15)
      let hole = GraphicsContext.Shading.color(Color(nsColor: .controlBackgroundColor))
      let whole = CGRect(origin: .zero, size: box)
      let dot = Path(ellipseIn: CGRect(x: r - k, y: r - k, width: 2 * k, height: 2 * k))
      if status == .cached {
        g.fill(Path(ellipseIn: whole), with: hole)
        g.stroke(Path(ellipseIn: whole.insetBy(dx: line / 2, dy: line / 2)), with: .color(c), lineWidth: line)
        g.fill(dot, with: .color(c))
      } else {
        g.fill(Path(ellipseIn: whole), with: .color(c))
      }
      switch status {
      case .reused:
        g.fill(dot, with: hole)
      case .failed:
        var cross = Path()
        cross.move(to: CGPoint(x: r - k, y: r - k)); cross.addLine(to: CGPoint(x: r + k, y: r + k))
        cross.move(to: CGPoint(x: r + k, y: r - k)); cross.addLine(to: CGPoint(x: r - k, y: r + k))
        g.stroke(cross, with: hole, style: StrokeStyle(lineWidth: mark, lineCap: .round))
      case .cancelled:
        var bar = Path()
        bar.move(to: CGPoint(x: r - d * 0.24, y: r)); bar.addLine(to: CGPoint(x: r + d * 0.24, y: r))
        g.stroke(bar, with: hole, style: StrokeStyle(lineWidth: mark * 1.1, lineCap: .round))
      default: break
      }
    }
  }
}

/// A Card's run state as the stage circles draw it, where one stands for it:
/// waiting for inputs or a slot is a dashed ring, preparing and running the
/// turning arc, succeeded filled, failed and stopped their marks, skipped the
/// slashed grey ring, blocked the red ring with a thin cross, not run an
/// empty ring.
extension Tsugumi_Data_CardState {
  var stageLook: (status: StageProgress.Status, waiting: Bool)? {
    switch self {
    case .notStarted: return (.pending, false)
    case .waiting, .ready: return (.running, true)
    case .preparing, .running: return (.running, false)
    case .succeeded: return (.done, false)
    case .failed: return (.failed, false)
    case .cancelled: return (.cancelled, false)
    case .skipped: return (.skipped, false)
    case .blocked: return (.blocked, false)
    default: return nil
    }
  }
}

/// A Card's state mark (the sidebar's Card list, the Card's header): the
/// stage circle for the state, sized for the place.
struct CardStateMark: View {
  let state: Tsugumi_Data_CardState
  let size: CGFloat

  var body: some View {
    if let look = state.stageLook {
      StageDot(status: look.status, size: size, waiting: look.waiting).accessibilityLabel(Text(state.label))
    } else {
      Image(systemName: state.symbol).font(.system(size: size)).foregroundStyle(state.color)
    }
  }
}

/// What a run is doing as a gear in the running colour: it steps one tooth at
/// a time (an eased 45° turn, then a hold). Still and dimmed while the run only
/// waits (for a worker slot or its Nix store); still with Reduce Motion. The
/// same drawing and timing as RunGear in the Web UI.
struct RunGear: View {
  var size: CGFloat = 15
  var waiting = false
  @Environment(\.accessibilityReduceMotion) private var reduceMotion

  /// One step: 0.22 s turning (ease in and out), then held until 0.45 s.
  static let period = 0.45, turn = 0.22

  /// The gear's turn at `time` (seconds), in degrees within one tooth.
  static func angle(at time: TimeInterval) -> Double {
    let u = min(1, time.truncatingRemainder(dividingBy: period) / turn)
    return 45 * (u < 0.5 ? 2 * u * u : 1 - pow(-2 * u + 2, 2) / 2)
  }

  var body: some View {
    Group {
      if waiting || reduceMotion {
        gear(0)
      } else {
        TimelineView(.animation(minimumInterval: 1.0 / 60)) { t in
          gear(Self.angle(at: t.date.timeIntervalSinceReferenceDate))
        }
      }
    }
    .frame(width: size, height: size)
    .opacity(waiting ? 0.45 : 1)
    .accessibilityHidden(true)
  }

  private func gear(_ angle: Double) -> some View {
    RunGearShape().fill(StagePalette.run, style: FillStyle(eoFill: true)).rotationEffect(.degrees(angle))
  }
}

/// Eight teeth, outer radius 10, teeth 2.6 deep, a hole of 3.2, in a box of 24.
struct RunGearShape: Shape {
  func path(in rect: CGRect) -> Path {
    let k = min(rect.width, rect.height) / 24, c = CGPoint(x: rect.midX, y: rect.midY)
    func at(_ r: CGFloat, _ deg: Double) -> CGPoint {
      let a = (deg - 90) * .pi / 180
      return CGPoint(x: c.x + r * k * cos(a), y: c.y + r * k * sin(a))
    }
    var p = Path()
    for i in 0..<8 {
      let a = Double(i) * 45
      let points = [at(7.4, a - 13), at(10, a - 8), at(10, a + 8), at(7.4, a + 13)]
      if i == 0 { p.move(to: points[0]) } else { p.addLine(to: points[0]) }
      for q in points.dropFirst() { p.addLine(to: q) }
    }
    p.closeSubpath()
    p.addEllipse(in: CGRect(x: c.x - 3.2 * k, y: c.y - 3.2 * k, width: 6.4 * k, height: 6.4 * k))
    return p
  }
}

// MARK: - Wires

/// A wire as drawn (screen units).
struct WireDraw {
  enum Style { case normal, carried, active, selected }
  var path: Path
  var style: Style
  /// A wire to or from a Draft is dotted, whatever its style.
  var dotted = false
  var executionList = false
  var countLabel: String?
  var countAt: CGPoint?
  /// The connection, when the Agent may be threading it (drawn by the
  /// presence layer meanwhile).
  var thread: AgentPresence.Wire? = nil
}

/// Wires (screen paths). Carried ones are colored; active ones are animated.
struct WireLayer: View {
  let wires: [WireDraw]
  var animate = false
  var zoom: Double = 1
  /// The birds (the Agent's and its helpers'): a wire one of them threads is
  /// drawn by its presence layer meanwhile.
  var presences: [AgentPresence] = []

  /// The active wires' dashes, and how fast they flow (points per second).
  static let dash: [CGFloat] = [8, 6]
  static let flow: Double = 30
  /// A Draft's wires: round dots, spaced so that they flow without a jump
  /// at the phase of the active wires' dashes (a whole number per period),
  /// and never smaller than can be seen on a Canvas zoomed out.
  static let dot: [CGFloat] = [0, dash.reduce(0, +) / 3]
  static let dotMin: CGFloat = 2.2
  /// A selected wire is thicker: further apart, its dots still read as dots.
  static let dotSelected: [CGFloat] = [0, dash.reduce(0, +) / 2]

  var body: some View {
    let anyActive = animate && wires.contains { $0.style == .active }
    let _ = presences.map(\.revision)
    let threading = presences.contains { $0.animating(at: Date()) }
    // At the display's frame rate, the phase wrapping at exactly one dash
    // period, so the dashes flow without a jump.
    SwiftUI.TimelineView(.animation(paused: !anyActive && !threading)) { t in
      Canvas { ctx, _ in
        let period = Self.dash.reduce(0, +)
        let phase = anyActive
          ? -CGFloat((t.date.timeIntervalSinceReferenceDate * Self.flow).truncatingRemainder(dividingBy: Double(period))) : 0
        let w = max(1, 1.6 * min(1.4, zoom))
        for wire in wires {
          // A wire the Agent is threading is drawn by the presence layer.
          if let th = wire.thread, presences.contains(where: { $0.thread(th, at: t.date) != .plain }) { continue }
          let dots = wire.dotted ? Self.dot : []
          let width = { (w: CGFloat) in
            let thick = w + (wire.executionList ? 2.8 : 0)
            return wire.dotted ? max(thick, Self.dotMin) : thick
          }
          switch wire.style {
          case .normal:
            ctx.stroke(wire.path, with: .color(.secondary.opacity(0.75)), style: StrokeStyle(lineWidth: width(w), lineCap: .round, lineJoin: .round, dash: dots))
          case .carried:
            ctx.stroke(wire.path, with: .color(.orange.opacity(0.8)), style: StrokeStyle(lineWidth: width(w + 0.4), lineCap: .round, lineJoin: .round, dash: dots))
          case .active:
            ctx.stroke(wire.path, with: .color(.orange), style: StrokeStyle(lineWidth: width(w + 0.6), lineCap: .round, lineJoin: .round,
                                                                             dash: wire.dotted ? dots : anyActive ? Self.dash : [], dashPhase: phase))
          case .selected:
            ctx.stroke(wire.path, with: .color(.accentColor), style: StrokeStyle(lineWidth: width(w + 1.4), lineCap: .round, lineJoin: .round, dash: wire.dotted ? Self.dotSelected : []))
          }
          if let count = wire.countLabel, let at = wire.countAt {
            let label = ctx.resolve(Text(verbatim: count).font(.system(size: 11, weight: .medium, design: .monospaced)))
            let size = label.measure(in: CGSize(width: 100, height: 24))
            let point = CGPoint(x: at.x, y: at.y - 11)
            let rect = CGRect(x: point.x - size.width / 2 - 2, y: point.y - size.height / 2,
                              width: size.width + 4, height: size.height)
            ctx.fill(Path(roundedRect: rect, cornerRadius: 3), with: .color(Color(nsColor: .windowBackgroundColor)))
            ctx.draw(label, at: point)
          }
        }
      }
    }
    .allowsHitTesting(false)
  }
}

// MARK: - Card view links

/// The line from a Card to one of its view panels on the canvas (world
/// units). It says which Card a panel belongs to; it is not a connection.
struct CardViewLink: Equatable {
  let panel: UUID
  let card: CardKey
  /// Where it meets the Card and the panel.
  let a: CGPoint
  let b: CGPoint
  let horizontal: Bool

  /// The ends sit on the edges that face each other (where the two are
  /// closest), each in the middle of the stretch the two share, or toward
  /// the other when they share none.
  init(panel: UUID, card: CardKey, cardRect: CGRect, panelRect: CGRect) {
    self.panel = panel
    self.card = card
    let gx = max(panelRect.minX - cardRect.maxX, cardRect.minX - panelRect.maxX)
    let gy = max(panelRect.minY - cardRect.maxY, cardRect.minY - panelRect.maxY)
    func clamp(_ v: CGFloat, _ lo: CGFloat, _ hi: CGFloat) -> CGFloat { lo > hi ? (lo + hi) / 2 : min(max(v, lo), hi) }
    if gx >= gy {
      let right = panelRect.midX >= cardRect.midX
      let lo = max(cardRect.minY, panelRect.minY), hi = min(cardRect.maxY, panelRect.maxY)
      let ay = lo <= hi ? (lo + hi) / 2 : clamp(panelRect.midY, cardRect.minY + 10, cardRect.maxY - 10)
      let by = lo <= hi ? (lo + hi) / 2 : clamp(cardRect.midY, panelRect.minY + 10, panelRect.maxY - 10)
      a = CGPoint(x: right ? cardRect.maxX : cardRect.minX, y: ay)
      b = CGPoint(x: right ? panelRect.minX : panelRect.maxX, y: by)
      horizontal = true
    } else {
      let down = panelRect.midY >= cardRect.midY
      let lo = max(cardRect.minX, panelRect.minX), hi = min(cardRect.maxX, panelRect.maxX)
      let ax = lo <= hi ? (lo + hi) / 2 : clamp(panelRect.midX, cardRect.minX + 10, cardRect.maxX - 10)
      let bx = lo <= hi ? (lo + hi) / 2 : clamp(cardRect.midX, panelRect.minX + 10, panelRect.maxX - 10)
      a = CGPoint(x: ax, y: down ? cardRect.maxY : cardRect.minY)
      b = CGPoint(x: bx, y: down ? panelRect.minY : panelRect.maxY)
      horizontal = false
    }
  }

  /// One link per panel whose Card is on this canvas (`cardRect` gives its
  /// outline, nil when it is not shown here).
  static func links(_ panels: [(id: UUID, card: CardKey, rect: CGRect)],
                    cardRect: (CardKey) -> CGRect?) -> [CardViewLink] {
    panels.compactMap { panel in
      cardRect(panel.card).map { CardViewLink(panel: panel.id, card: panel.card, cardRect: $0, panelRect: panel.rect) }
    }
  }

  /// A short curve leaving and entering straight.
  var path: Path {
    var p = Path()
    p.move(to: a)
    if horizontal {
      let dx = (b.x - a.x) / 2
      p.addCurve(to: b, control1: CGPoint(x: a.x + dx, y: a.y), control2: CGPoint(x: b.x - dx, y: b.y))
    } else {
      let dy = (b.y - a.y) / 2
      p.addCurve(to: b, control1: CGPoint(x: a.x, y: a.y + dy), control2: CGPoint(x: b.x, y: b.y - dy))
    }
    return p
  }
}

/// The Card view links as drawn: thin, dashed and faint, under the wires, so
/// they do not read as data connections; they never take the mouse.
struct CardViewLinkLayer: View {
  let links: [CardViewLink]
  /// World to layer.
  let transform: CGAffineTransform
  var zoom: Double = 1

  static let color = Color.purple.opacity(0.45)
  static let dash: [CGFloat] = [5, 4]

  var body: some View {
    Canvas { ctx, _ in
      let w = max(0.8, 1.6 * min(1.4, zoom) * 0.6)
      let r: CGFloat = 2.5
      for link in links {
        ctx.stroke(link.path.applying(transform), with: .color(Self.color),
                   style: StrokeStyle(lineWidth: w, lineCap: .round, dash: Self.dash))
        for p in [link.a, link.b].map({ $0.applying(transform) }) {
          ctx.fill(Path(ellipseIn: CGRect(x: p.x - r, y: p.y - r, width: 2 * r, height: 2 * r)), with: .color(Self.color))
        }
      }
    }
    .allowsHitTesting(false)
  }
}

// MARK: - Card view panel placement

// MARK: - Self-contained canvas (previews)

struct CanvasItem: Identifiable, Equatable {
  var id: String
  var data: CardNodeData
  var origin: CGPoint
}

struct CanvasWire: Equatable {
  var from: String
  var fromPort: String
  var to: String
  var toPort: String
  var active = false
}

/// A small canvas with the main canvas' Card view, wires, selection, drag
/// and zoom, over local state only (it never edits a project).
/// It frames its Cards once they are there and again when `fitKey` or its
/// size changes, until the user moves or zooms it.
struct CanvasSurface: View {
  @Binding var items: [CanvasItem]
  var wires: [CanvasWire]
  var grid = true
  var gridSize: Double = 20
  var animateWires = false
  var fitKey: String = ""
  var maxZoom: Double = 1
  @State private var camera = CanvasCamera()
  @State private var selection: Set<String> = []
  @State private var drag: (id: String, offset: CGSize)?
  @State private var zoomStart: Double?
  @State private var userAdjusted = false
  @State private var lastPan: CGSize?

  var body: some View {
    GeometryReader { geo in
      ZStack(alignment: .topLeading) {
        CanvasGrid(camera: camera, show: grid, size: gridSize)
          .background(Color(nsColor: .textBackgroundColor))
          .contentShape(Rectangle())
          .onTapGesture { selection = [] }
          .gesture(DragGesture(minimumDistance: 2).onChanged { v in
            userAdjusted = true
            camera.x += v.translation.width - (lastPan?.width ?? 0)
            camera.y += v.translation.height - (lastPan?.height ?? 0)
            lastPan = v.translation
          }.onEnded { _ in lastPan = nil })
        WireLayer(wires: wireDraws, animate: animateWires, zoom: camera.zoom)
        ForEach(items) { item in
          CardNodeView(data: data(item), zoom: camera.zoom, selected: selection.contains(item.id))
            .placeScaled(at: camera.screen(origin(item)), size: CardGeometry(data(item)).size,
                         zoom: camera.zoom)
            .gesture(DragGesture(minimumDistance: 2, coordinateSpace: .named("canvas"))
              .onChanged { v in
                userAdjusted = true
                if !selection.contains(item.id) { selection = [item.id] }
                drag = (item.id, v.translation)
              }
              .onEnded { v in
                for i in items.indices where selection.contains(items[i].id) {
                  items[i].origin.x += v.translation.width / camera.zoom
                  items[i].origin.y += v.translation.height / camera.zoom
                }
                drag = nil
              })
            .onTapGesture { selection = NSEvent.modifierFlags.contains(.shift) ? selection.symmetricDifference([item.id]) : [item.id] }
        }
        HStack(spacing: 4) {
          Button { userAdjusted = true; camera.zoom(to: camera.zoom / 1.2, around: CGPoint(x: geo.size.width / 2, y: geo.size.height / 2)) } label: {
            Image(systemName: "minus.magnifyingglass")
          }
          .help("縮小")
          Text("\(Int((camera.zoom * 100).rounded()))%").font(.caption.monospacedDigit()).frame(minWidth: 36)
          Button { userAdjusted = true; camera.zoom(to: camera.zoom * 1.2, around: CGPoint(x: geo.size.width / 2, y: geo.size.height / 2)) } label: {
            Image(systemName: "plus.magnifyingglass")
          }
          .help("拡大")
          Button { userAdjusted = false; fit(geo.size) } label: { Image(systemName: "arrow.up.left.and.down.right.magnifyingglass") }
            .help("全体表示")
        }
        .buttonStyle(.borderless)
        .controlSize(.small)
        .padding(3)
        .background(.regularMaterial, in: RoundedRectangle(cornerRadius: 6))
        .padding(6)
        .frame(maxWidth: .infinity, maxHeight: .infinity, alignment: .bottomTrailing)
      }
      .coordinateSpace(name: "canvas")
      .clipped()
      .gesture(MagnifyGesture().onChanged { v in
        userAdjusted = true
        if zoomStart == nil { zoomStart = camera.zoom }
        camera.zoom(to: (zoomStart ?? 1) * v.magnification, around: CGPoint(x: geo.size.width / 2, y: geo.size.height / 2))
      }.onEnded { _ in zoomStart = nil })
      // Framing waits for the Cards; later content updates do not re-centre
      // a view the user moved or zoomed.
      .onAppear { fit(geo.size) }
      .onChange(of: itemsBox) { if !userAdjusted { fit(geo.size) } }
      .onChange(of: geo.size) { if !userAdjusted { fit(geo.size) } }
      .onChange(of: fitKey) { userAdjusted = false; fit(geo.size) }
    }
  }

  /// Bounding box of the Cards (re-framed when a Card appears or changes size).
  private var itemsBox: CGRect {
    items.reduce(CGRect.null) { $0.union(CGRect(origin: placed($1), size: CardGeometry(data($1)).size)) }
  }

  private var wireDraws: [WireDraw] {
    var router = WireRouter(obstacles: items.map { CGRect(origin: origin($0), size: CardGeometry(data($0)).size) })
    let routes = router.routeAll(wires.map { (a: point($0.from, $0.fromPort, output: true), b: point($0.to, $0.toPort, output: false)) })
    return zip(wires, routes).map { w, world in
      WireDraw(path: world.applying(camera.transform), style: w.active ? .active : .normal)
    }
  }

  private func data(_ item: CanvasItem) -> CardNodeData {
    var d = item.data
    d.portGrid = grid ? gridSize : nil
    return d
  }

  private func placed(_ item: CanvasItem) -> CGPoint {
    grid ? CGPoint(x: snapToGrid(item.origin.x, gridSize), y: snapToGrid(item.origin.y, gridSize)) : item.origin
  }

  private func origin(_ item: CanvasItem) -> CGPoint {
    var o = placed(item)
    if let d = drag, selection.contains(item.id) {
      o.x += d.offset.width / camera.zoom
      o.y += d.offset.height / camera.zoom
    }
    return o
  }

  /// A port in world units.
  private func point(_ id: String, _ port: String, output: Bool) -> CGPoint {
    guard let item = items.first(where: { $0.id == id }) else { return .zero }
    let o = origin(item), p = CardGeometry(data(item)).port(port, output: output)
    return CGPoint(x: o.x + p.x, y: o.y + p.y)
  }

  private func fit(_ size: CGSize) {
    guard !items.isEmpty, size.width > 0 else { return }
    camera.fit(itemsBox, in: size, insets: EdgeInsets(top: 4, leading: 4, bottom: 30, trailing: 4), maxZoom: maxZoom, margin: 24)
  }
}

/// Dot grid behind a canvas.
struct CanvasGrid: View {
  let camera: CanvasCamera
  let show: Bool
  let size: Double

  var body: some View {
    Canvas { ctx, sz in
      guard show else { return }
      var step = size * camera.zoom
      guard step.isFinite, step > 0 else { return }
      // Every coarser grid is a subset of the finer one, anchored at the
      // same world origin. Dot size and contrast stay constant.
      let minimumSpacing = min(size, 12)
      while step < minimumSpacing { step *= 2 }
      var x = camera.x.truncatingRemainder(dividingBy: step)
      let dot = Path(ellipseIn: CGRect(x: 0, y: 0, width: 1.6, height: 1.6))
      while x < sz.width {
        var y = camera.y.truncatingRemainder(dividingBy: step)
        while y < sz.height {
          ctx.fill(dot.offsetBy(dx: x, dy: y), with: .color(.secondary.opacity(0.35)))
          y += step
        }
        x += step
      }
    }
  }
}

/// Sample Cards for previews of appearance settings.
enum PreviewSamples {
  static func items() -> [CanvasItem] {
    func port(_ n: String) -> PortData { PortData(name: n, typeName: "t.Number") }
    let input = CardNodeData(title: String(localized: "初期値"), kind: .code, summary: nil,
                             inputs: [], outputs: [port("value")],
                             state: .succeeded, invocation: 1)
    var step = CardNodeData(title: String(localized: "n / 2"), kind: .code,
                            summary: String(localized: "偶数を半分にする"), inputs: [port("number")], outputs: [port("next")],
                            state: .running, invocation: 3, runContinues: true)
    step.stage = StageProgress(items: [
      .init(stage: .build, status: .reused), .init(stage: .execute, status: .running), .init(stage: .validate, status: .pending),
    ], workerReused: true)
    let gate = CardNodeData(title: String(localized: "合流"), kind: .merge, summary: nil,
                            inputs: [port("value"), port("next")], outputs: [port("out")])
    let out = CardNodeData(title: String(localized: "結果"), kind: .code, summary: nil,
                           inputs: [port("in")], outputs: [], state: .succeeded, invocation: 1)
    return [
      CanvasItem(id: "input", data: input, origin: CGPoint(x: 0, y: 0)),
      CanvasItem(id: "step", data: step, origin: CGPoint(x: 0, y: 150)),
      CanvasItem(id: "gate", data: gate, origin: CGPoint(x: 26, y: 300)),
      CanvasItem(id: "out", data: out, origin: CGPoint(x: 0, y: 460)),
    ]
  }

  static let wires = [
    CanvasWire(from: "input", fromPort: "value", to: "step", toPort: "number", active: true),
    CanvasWire(from: "step", fromPort: "next", to: "gate", toPort: "value"),
    CanvasWire(from: "gate", fromPort: "out", to: "out", toPort: "in"),
  ]
}
