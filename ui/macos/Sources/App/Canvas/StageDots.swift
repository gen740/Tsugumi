import AppKit
import SwiftUI
import TsugumiRPC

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
