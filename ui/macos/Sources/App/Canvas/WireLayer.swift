import SwiftUI

/// A wire as drawn (screen units).
struct WireDraw {
  enum Style { case normal, carried, active, selected }
  var path: Path
  var style: Style
  enum Emphasis { case normal, near, far }
  var emphasis: Emphasis = .normal
  /// A wire to or from a Draft is dotted, whatever its style.
  var dotted = false
  var executionList = false
  var countLabel: String?
  var countAt: CGPoint?
  /// The connection, when the Agent may be threading it (drawn by the
  /// presence layer meanwhile).
  var thread: AgentPresence.Wire? = nil
  var fork: CGPoint? = nil
}

/// Wires (screen paths). Carried ones are colored; active ones are animated.
struct WireLayer: View {
  let wires: [WireDraw]
  var animate = false
  var zoom: Double = 1
  var presence: AgentPresence?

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
    let _ = presence?.revision
    let threading = presence?.animating(at: Date()) == true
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
          if let th = wire.thread, let presence, presence.thread(th, at: t.date) != .plain { continue }
          let emphasized = wire.emphasis == .near
          ctx.opacity = wire.emphasis == .far && wire.style != .selected && wire.style != .active ? 0.42 : 1
          let dots = wire.dotted ? Self.dot : []
          let width = { (w: CGFloat) in
            let thick = w + (emphasized ? 1.2 : 0) + (wire.executionList ? 2.8 : 0)
            return wire.dotted ? max(thick, Self.dotMin) : thick
          }
          switch wire.style {
          case .normal:
            ctx.stroke(wire.path, with: .color(.secondary.opacity(0.75)), style: StrokeStyle(lineWidth: width(w), lineCap: .round, lineJoin: .round, dash: dots))
          case .carried:
            ctx.stroke(wire.path, with: .color(.orange.opacity(emphasized ? 1 : 0.65)), style: StrokeStyle(lineWidth: width(w + 0.4), lineCap: .round, lineJoin: .round, dash: dots))
          case .active:
            ctx.stroke(wire.path, with: .color(.orange), style: StrokeStyle(lineWidth: width(w + 0.6), lineCap: .round, lineJoin: .round,
                                                                             dash: wire.dotted ? dots : anyActive ? Self.dash : [], dashPhase: phase))
          case .selected:
            ctx.stroke(wire.path, with: .color(.accentColor), style: StrokeStyle(lineWidth: width(w + 1.4), lineCap: .round, lineJoin: .round, dash: wire.dotted ? Self.dotSelected : []))
          }
          if let fork = wire.fork {
            let radius = max(2, w * 1.6)
            let dot = CGRect(x: fork.x - radius, y: fork.y - radius, width: 2 * radius, height: 2 * radius)
            ctx.fill(Path(ellipseIn: dot), with: .color(wire.style == .normal ? .secondary : .orange))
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
