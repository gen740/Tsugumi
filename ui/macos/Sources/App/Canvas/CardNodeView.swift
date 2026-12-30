import SwiftUI
import TsugumiRPC

/// Writing a Draft on its Card: what is typed so far, where it goes, and how it ends.
struct DraftEdit {
  let content: Binding<String>
  /// Done, the focus having moved elsewhere (false) or by the keyboard (true).
  let onDone: (_ byKey: Bool) -> Void
}

/// A Card as drawn on every canvas, at the screen scale `zoom`.
struct CardNodeView: View {
  @Environment(\.colorScheme) private var colorScheme
  @Environment(\.colorSchemeContrast) private var contrast
  let data: CardNodeData
  var zoom: Double = 1
  var selected = false
  @State private var hovering = false
  private var detailed: Bool { selected || hovering }
  private var stagesVisible: Bool { detailed || data.showsStages }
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
  /// A font at the zoom, never clamped: text larger than the rest of the
  /// Card would run over its edges and its neighbours.
  private func font(_ size: CGFloat, _ weight: Font.Weight = .regular, mono: Bool = false) -> Font {
    .system(size: size * z, weight: weight, design: mono ? .monospaced : .default)
  }
  /// Whether secondary text of `size` is large enough on screen to be drawn.
  private func readable(_ size: CGFloat) -> Bool { size * z >= CardGeometry.minText }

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
      case .checkpoint: checkpointBody(outline: outline)
      default: routingBody(g, outline: outline)
      }
      if let borderColor {
        path.stroke(borderColor, style: StrokeStyle(lineWidth: s(selected ? 2.4 : 1), dash: data.isDraft ? [5 * z, 3 * z] : []))
          .allowsHitTesting(false)
      }
      portLabels(g)
      portMarks(g)
      if data.openComments > 0 { commentsBadge(outline: outline) }
    }
    .frame(width: size.width, height: size.height, alignment: .topLeading)
    // The outline and the ports: a port sits on the edge, and the half of it
    // outside the outline must still start a wire.
    .contentShape(Self.hitShape(data, zoom: zoom, newPorts: onPortDrag != nil && portsEditable))
    .onHover { hovering = $0 }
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
    if data.reusedOutput { parts.append(String(localized: "出力を再利用")) }
    if let s = data.summary { parts.append(s) }
    if !data.errors.isEmpty { parts.append(data.errors.joined(separator: " ")) }
    return parts.joined(separator: ", ")
  }

  private var fillColor: Color {
    let dark = colorScheme == .dark
    let rgb: Int = switch data.recording {
    case .off: dark ? 0x2B2B2B : 0xEFEFF1
    case .savedSources: dark ? 0x344049 : 0xE0EAF0
    case .liveSources, .residentWorker: dark ? 0x393531 : 0xEEE6E1
    }
    return srgb(rgb)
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
                                              attributes: [.font: NSFont.systemFont(ofSize: 11 * z)])
    return box.height <= s(g.draftRow - 8)
  }

  private var header: some View {
    HStack(spacing: s(6)) {
      cardSymbolImage(data.symbol ?? "xmark.octagon").font(font(12)).foregroundStyle(.secondary).frame(width: s(15))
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

  /// The face changes inside a fixed outline. Keep the stage hit targets
  /// and the ports in place as the pointer moves onto the Card.
  private func face(_ g: CardGeometry) -> some View {
    let line = data.statusLine()
    let showLine = (detailed || !data.compactStatus) && (zoom >= 0.65 || detailed || data.showsStages)
    return HStack(spacing: s(4)) {
      VStack(spacing: s(1)) {
        Text(verbatim: data.title).font(font(12, .semibold)).lineLimit(2)
          .multilineTextAlignment(.center).truncationMode(.tail)
        if showLine {
          Text(verbatim: line.text).font(font(10)).foregroundStyle(line.color)
            .lineLimit(1).truncationMode(.tail).help(line.hover ?? "")
        }
      }
      .frame(maxWidth: .infinity)
      if !data.permissions.isEmpty || !data.warnings.isEmpty { marks }
      if g.stages && stagesVisible {
        StageDots(progress: (data.stage ?? .notRun(code: true)).marked(data.state),
                  zoom: zoom, onTap: data.invocation > 0 ? onStageTap : nil)
          .frame(width: s(13))
      } else {
        let st: Tsugumi_Data_CardState = data.errors.isEmpty ? data.state ?? .notStarted : .failed
        let symbol = data.kind == .subgraph && detailed ? data.symbol ?? "link"
          : data.reusedOutput && st == .succeeded ? "arrow.counterclockwise"
          : st == .succeeded ? "checkmark" : st == .notStarted ? "circle" : st.symbol
        Image(systemName: symbol).font(font(11, .semibold))
          .foregroundStyle(st == .blocked ? .secondary : st.color)
          .frame(width: s(13))
          .help(line.text)
      }
    }
    .padding(.leading, s(22)).padding(.trailing, s(9))
    .help(line.hover.map { line.text + " · " + $0 } ?? line.text)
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
    .help(stop ? tip(String(localized: "ワークフローの実行を停止"), .stop)
               : rootStart ? tip(run, .run) : run)
    if rootStart { button.guideTarget("run", radius: s(10), zoom: zoom) } else { button }
  }

  // MARK: Checkpoint

  /// A flag, its name and, after a run, when it was reached ("届かず" when an
  /// upstream failure kept the run from it).
  private func checkpointBody(outline: CGRect) -> some View {
    let mark = checkpointMark(data)
    let state = data.state ?? .notStarted
    return HStack(spacing: s(6)) {
      Image(systemName: data.symbol ?? "flag").font(font(11, .semibold))
      Text(data.title).font(font(12, .semibold)).lineLimit(1).truncationMode(.tail)
      if let mark {
        Text("· " + mark.text).font(font(12, mark.reached ? .semibold : .regular))
          .foregroundStyle(mark.reached ? Color.accentColor : Color.secondary)
          .lineLimit(1).fixedSize()
      }
      Spacer(minLength: 0)
      if [.waiting, .ready, .preparing, .running].contains(state) { RunGear(size: s(11)) }
    }
    .foregroundStyle(mark?.reached == true ? Color.accentColor : Color.primary)
    .padding(.horizontal, s(10))
    .frame(width: outline.width, height: outline.height)
  }

  // MARK: Routing Card

  /// The Card's icon, coloured by the state; name and details on hover.
  private func routingBody(_ g: CardGeometry, outline: CGRect) -> some View {
    let center = g.iconCenter(in: outline)
    return cardSymbolImage(data.symbol ?? "xmark.octagon")
      .font(font(10, .semibold))
      .foregroundStyle(data.state.map { $0 == .notStarted ? Color.secondary : $0.color } ?? .secondary)
      .position(center)
      .help(data.title + " · " + data.kind.label + (data.runText.map { " · " + $0 } ?? ""))
  }

  // MARK: Ports

  /// Port names centred on their ports; hidden when there is no room or they
  /// would be too small to read (the whole name and type then show on hover).
  @ViewBuilder private func portLabels(_ g: CardGeometry) -> some View {
    if readable(9.5), detailed || (zoom >= 0.65 && (!g.face || data.inputs.count > 1)), g.showLabels(input: true) { ForEach(data.inputs, id: \.name) { p in label(p, g, output: false) } }
    if readable(9.5), detailed || (zoom >= 0.65 && (!g.face || data.outputs.count > 1)), g.showLabels(input: false) { ForEach(data.outputs, id: \.name) { p in label(p, g, output: true) } }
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
    let hit = g.portHitSize(zoom: z)
    return ZStack(alignment: .topLeading) {
      ForEach(data.inputs, id: \.name) { p in
        let pt = g.port(p.name, output: false)
        CanvasPortMark(port: p, output: false, zoom: z)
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
        CanvasPortMark(port: p, output: true, zoom: z)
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
      NewPortMark(mark: s(8), hit: max(16, s(18)))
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

  private var borderColor: Color? {
    if selected { return .accentColor }
    let state = data.kind == .invalid ? .failed : data.state
    if let state, state == .preparing || state == .running || state == .failed {
      return state.color.opacity(0.7)
    }
    if data.isDraft || contrast == .increased { return .secondary.opacity(0.7) }
    return nil
  }
}

private func srgb(_ rgb: Int) -> Color {
  Color(.sRGB, red: Double(rgb >> 16) / 255,
        green: Double(rgb >> 8 & 0xff) / 255, blue: Double(rgb & 0xff) / 255)
}

/// The wire supplies the fill, the displayed invocation's saved value the center dot.
struct CanvasPortMark: View {
  @Environment(\.colorScheme) private var colorScheme
  let port: PortData
  let output: Bool
  let zoom: CGFloat

  var body: some View {
    let shape = RoundedRectangle(cornerRadius: (output ? 4 : 1.5) * zoom)
    let color: Color = port.connected ? StagePalette.done : .secondary
    shape.fill(port.connected ? color : Color(nsColor: .textBackgroundColor))
      .overlay(shape.strokeBorder(color, lineWidth: 1.25 * zoom))
      .overlay {
        if port.recorded {
          let dark = colorScheme == .dark
          let dot = port.connected ? (dark ? srgb(0x142634) : .white) : (dark ? srgb(0xD2D6D9) : .primary)
          Circle().fill(dot).frame(width: 2.8 * zoom, height: 2.8 * zoom)
        }
      }
      .frame(width: 8 * zoom, height: 8 * zoom)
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
