import SwiftUI

/// Outline of a Card on the canvas.
enum CardShape {
  case card, merge, collect, start, checkpoint

  /// The round pills: the start Card and checkpoints.
  var isPill: Bool { self == .start || self == .checkpoint }

  init(_ kind: CardKind) {
    switch kind {
    case .trigger: self = .start
    case .checkpoint: self = .checkpoint
    case .merge: self = .merge
    case .collect: self = .collect
    default: self = .card
    }
  }
}

/// The nearest grid line. Not `.rounded()`: that goes away from zero on a tie
/// and the web's `Math.round` goes up, and a Card on a negative half would
/// land one grid apart on the two.
func snapToGrid(_ v: CGFloat, _ grid: CGFloat) -> CGFloat { ((v / grid + 0.5).rounded(.down)) * grid }

// Presentation from the document and the layout: each UI computes the shape
// itself rather than asking hostd (port-grid-contract.json keeps them alike).
/// Size, outline and port positions of a Card (world units, relative to its
/// top-left corner). Shared by drawing, wires, the selection and hit-tests.
///
/// With the grid on, a port's place along its edge is on grid/n of the canvas:
/// a Card's corner is on a grid line, so every offset here is a multiple of
/// grid/n from the corner, and the Card's length across the flow is an even
/// number of grids so the middle of the edge is on a line too.
struct CardGeometry {
  static let width: CGFloat = 220
  static let header: CGFloat = 32
  /// An ordinary Card's face: its name (up to two lines) and status line
  /// beside the stage circles. Fixed: nothing about a run changes it.
  static let face: CGFloat = 46
  static let summaryRow: CGFloat = 15
  static let portRow: CGFloat = 15
  /// A Draft's content on the Card (three lines), and while it is being written.
  static let draftRow: CGFloat = 50
  static let draftEditRow: CGFloat = 120
  /// What is left of the header over the content of a Draft without a name.
  static let untitledTop: CGFloat = 8
  /// What a wire names to end at a Draft Card itself.
  static let newPort = ""
  /// Labels narrower than this are hidden (shown on hover instead).
  static let minLabel: CGFloat = 26
  /// Everything on a Card is drawn at the zoom, text included, so the Card
  /// looks the same at any zoom, only smaller. Its secondary text (port names,
  /// the status line) drawn smaller than this many screen points could not be
  /// read and is left out (it stays on hover); the name always shows.
  static let minText: CGFloat = 4
  /// Share of a triangle's wide edge taken by its narrow end (its apex).
  static let narrow: CGFloat = 0
  /// Ports this far apart have room for a whole name between them, while there are few.
  static let labelPitch: CGFloat = 60
  /// Port marks are 8 wide: closer than this they would touch.
  static let minPortPitch: CGFloat = 10
  /// Kept free at the ends of a Card's edge (its rounded corners).
  static let portMargin: CGFloat = 12

  let inputs: [String]
  let outputs: [String]
  /// The name, status line and stage circles (code and Card in Card Cards).
  let face: Bool
  let summary: Bool
  let stages: Bool
  let shape: CardShape
  let draft: Bool
  let draftEditing: Bool
  let untitled: Bool
  let grid: CGFloat?

  init(_ d: CardNodeData) {
    // A Draft and a Card whose definition cannot be read have no ports.
    let portless = d.isDraft || d.kind == .invalid
    inputs = portless ? [] : d.inputs.map(\.name)
    outputs = portless ? [] : d.outputs.map(\.name)
    draft = d.isDraft
    draftEditing = d.isDraft && d.draftEditing
    untitled = d.isDraft && d.untitled && !d.draftEditing
    face = d.kind == .code || d.kind == .subgraph
    // A description is on hover; a Card whose definition cannot be read says
    // why on a row of its own.
    summary = d.summary != nil && d.kind == .invalid
    // The face is the same for every state, so a run never makes a Card grow or shrink.
    stages = d.kind == .code
    shape = CardShape(d.kind)
    grid = d.portGrid
  }

  // MARK: Outline

  /// Width across the flow and length along it of a routing Card's outline.
  private var routingSize: CGSize {
    switch shape {
    // Small marks: what they do is plain from the shape (details on hover).
    case .merge: return CGSize(width: fanWidth(inputs.count), height: fanLength(inputs.count))
    case .collect: return CGSize(width: grid.map { Self.gridLength(atLeast: 64, $0) } ?? 64, height: 44)
    // The start Card: its name and a run button, nothing more.
    case .start:
      guard let grid else { return CGSize(width: 116, height: 34) }
      return CGSize(width: Self.gridLength(near: 116, grid), height: 34)
    // A checkpoint: its flag, its name and when the last run reached it.
    case .checkpoint:
      guard let grid else { return CGSize(width: 168, height: 34) }
      return CGSize(width: Self.gridLength(near: 168, grid), height: 34)
    case .card: return .zero
    }
  }

  /// The wide edge of a Merge: it grows with its ports, so they are never squeezed.
  private func fanWidth(_ count: Int) -> CGFloat {
    guard let grid else { return max(56, CGFloat(count) * 30 + 12) }
    return Self.gridLength(atLeast: max(56, CGFloat(count - 1) * fanPitch(count, grid) + 16), grid)
  }

  /// A Merge along the flow: a quarter of its wide edge once that is
  /// past 40, so many ports make a bigger triangle and not a flatter one (its
  /// corners stay at 27 degrees or more). On whole grids, as far as it grows.
  private func fanLength(_ count: Int) -> CGFloat {
    let length = fanWidth(count) / 4
    guard length > 40 else { return 40 }
    return grid.map { (length / $0).rounded(.up) * $0 } ?? length
  }

  /// An even number of grids, so half of it is on a grid line.
  private static func gridLength(near length: CGFloat, _ grid: CGFloat) -> CGFloat {
    2 * grid * (length / (2 * grid) + 0.5).rounded(.down)
  }
  private static func gridLength(atLeast length: CGFloat, _ grid: CGFloat) -> CGFloat {
    2 * grid * (length / (2 * grid)).rounded(.up)
  }

  /// The closest ports can be with a row each (grid/n, or whole grids on a fine grid).
  static func rowPitch(_ grid: CGFloat) -> CGFloat {
    grid < portRow ? (portRow / grid).rounded(.up) * grid : grid / (grid / portRow).rounded(.down)
  }

  /// Ports of a Merge. Two or four around the middle take twice the
  /// pitch to stay on the same lines as a Card's ports across a wire; more
  /// of them would make the mark too wide, and close up onto grid/2 instead.
  private func fanPitch(_ count: Int, _ grid: CGFloat) -> CGFloat {
    Self.rowPitch(grid) * (count == 2 || count == 4 ? 2 : 1)
  }

  /// Ports of a Card's edge across the flow, gathered around its middle in
  /// a bit over half its length: far enough apart for their names while few, then
  /// by the grid, grid/2, grid/3 and so on. Past `minPortPitch` they stop
  /// closing up and spread further along the edge instead.
  private func edgePitch(_ count: Int, _ grid: CGFloat) -> CGFloat {
    let room = Self.gridLength(near: Self.width, grid) * 0.6
    // An even number of grids: two ports around the middle land on grid lines.
    var pitch = Self.gridLength(atLeast: Self.labelPitch, grid)
    var n: CGFloat = 1
    while CGFloat(count - 1) * pitch > room {
      var next = pitch - grid
      if pitch <= grid {
        n += 1
        next = grid / n
      }
      if next < Self.minPortPitch { break }
      pitch = next
    }
    return pitch
  }

  /// The Card's length across the flow; it grows if its ports would not fit.
  var cardWidth: CGFloat {
    guard let grid else { return Self.width }
    var w = Self.gridLength(near: Self.width, grid)
    for count in [inputs.count, outputs.count] where count > 1 {
      w = max(w, Self.gridLength(atLeast: CGFloat(count - 1) * edgePitch(count, grid) + 2 * Self.portMargin, grid))
    }
    return w
  }

  /// With the grid on, the place of a port along an edge across the flow.
  private func alongGrid(_ index: Int, of count: Int, output: Bool) -> CGFloat? {
    guard let grid else { return nil }
    let middle = CGFloat(index) - CGFloat(count - 1) / 2
    if shape == .card { return cardWidth / 2 + middle * edgePitch(count, grid) }
    // A triangle's apex is one point: everything on that side is on it.
    let w = routingSize.width
    return output ? w / 2 : w / 2 + middle * fanPitch(count, grid)
  }

  /// Labels of a routing Card sit outside its outline, in these bands.
  private var bandIn: CGFloat { shape != .card && showLabels(input: true) ? Self.portRow : 0 }
  private var bandOut: CGFloat { shape != .card && showLabels(input: false) ? Self.portRow : 0 }

  /// The header, or what is left of it over the content of a Draft without a name.
  var headerRow: CGFloat { untitled ? Self.untitledTop : Self.header }
  /// The room for a Draft's content under its header.
  var draftRow: CGFloat { !draft ? 0 : draftEditing ? Self.draftEditRow : Self.draftRow }
  var topLabels: CGFloat { shape == .card && showLabels(input: true) ? Self.portRow : 0 }
  var bottomLabels: CGFloat { shape == .card && showLabels(input: false) ? Self.portRow : 0 }

  var size: CGSize {
    if shape.isPill { return routingSize }
    if shape != .card {
      let r = routingSize
      return CGSize(width: r.width, height: bandIn + r.height + bandOut)
    }
    return CGSize(width: cardWidth, height: contentHeight)
  }
  /// A Card's height without its port rows.
  private var contentHeight: CGFloat {
    if face { return topLabels + Self.face + bottomLabels }
    return topLabels + headerRow + (summary ? Self.summaryRow : 0) + draftRow + bottomLabels + 4
  }
  var height: CGFloat { size.height }

  /// The outline's frame inside the Card's box.
  var outlineRect: CGRect {
    let s = size
    guard shape != .card, !shape.isPill else { return CGRect(origin: .zero, size: s) }
    return CGRect(x: 0, y: bandIn, width: s.width, height: s.height - bandIn - bandOut)
  }

  /// The outline itself (Card box, fan or funnel) inside `r`.
  /// `cornerScale` scales the corner radius with the outline.
  func outline(in r: CGRect, cornerScale: CGFloat = 1) -> Path {
    switch shape {
    case .card:
      return Path(roundedRect: r, cornerRadius: 9 * cornerScale)
    case .start, .checkpoint:
      // Round ends. A rounded rectangle's default (continuous) corners flatten
      // at half the height, and each end drew a short straight upright.
      return Capsule(style: .circular).path(in: r)
    case .collect:
      func point(_ across: CGFloat, _ along: CGFloat) -> CGPoint {
        CGPoint(x: r.minX + r.width * across, y: r.minY + r.height * along)
      }
      return roundedPolygon([point(0, 0), point(1, 0), point(0.65, 0.57), point(0.65, 1),
                             point(0.35, 1), point(0.35, 0.57)], radius: 3 * cornerScale)
    case .merge:
      // Triangle: downstream apex. The apex is listed
      // twice so it stays sharp: the ports of that side are on its very tip.
      // Its corners shrink with the zoom, as `r` does.
      let radius = 7 * r.height / routingSize.height
      let apex = CGPoint(x: r.midX, y: r.maxY)
      return roundedPolygon([CGPoint(x: r.minX, y: r.minY), CGPoint(x: r.maxX, y: r.minY), apex, apex], radius: radius)
    }
  }

  /// Where the icon of a routing Card sits in the outline `r`: on the axis of the
  /// flow, and in a triangle toward the wide edge, where it has room.
  func iconCenter(in r: CGRect) -> CGPoint {
    let along: CGFloat = shape == .merge || shape == .collect ? 0.38 : 0.5
    return CGPoint(x: r.midX, y: r.minY + r.height * along)
  }

  // MARK: Ports

  /// The segment ports of one side are spread along: an x range at a fixed y.
  private func edgeSpan(input: Bool) -> (start: CGFloat, width: CGFloat, at: CGFloat) {
    switch shape {
    case .card, .start, .checkpoint:
      return (0, shape == .card ? cardWidth : routingSize.width, 0)
    case .merge, .collect:
      let w = routingSize.width
      let span = input ? w : w * Self.narrow
      return ((w - span) / 2, span, 0)
    }
  }

  /// Room for one port's label on its edge.
  func spacing(input: Bool) -> CGFloat {
    let list = input ? inputs : outputs
    guard !list.isEmpty else { return 0 }
    let span = edgeSpan(input: input)
    // A single label may be as wide as the Card; several share the edge
    // without overlapping their neighbours.
    if list.count == 1 { return max(span.width, 90) }
    if let grid, shape == .card { return edgePitch(list.count, grid) - 4 }
    return span.width / CGFloat(list.count + 1) - 4
  }

  /// Labels are shown when there is room for them; otherwise the whole name
  /// and type show on hover.
  func showLabels(input: Bool) -> Bool {
    let list = input ? inputs : outputs
    guard !list.isEmpty else { return false }
    // Draft attachment points have no labels.
    if draft { return false }
    if shape.isPill { return false }
    // Routing marks name their ports on hover.
    if shape == .merge || shape == .collect { return false }
    return spacing(input: input) >= Self.minLabel
  }

  /// Where wires attach directly to a Draft: the middle of either side.
  func newPortPoint(output: Bool) -> CGPoint? {
    guard draft, (output ? outputs : inputs).isEmpty else { return nil }
    let r = outlineRect
    return CGPoint(x: cardWidth / 2, y: output ? r.maxY : r.minY)
  }

  /// Routing bodies must keep room for a move even at the minimum zoom.
  /// A fixed screen-space floor would cover the start's title at 20%.
  func portHitSize(zoom: CGFloat) -> CGFloat {
    shape == .card ? max(16, 18 * zoom) : 12 * zoom
  }

  func port(_ name: String, output: Bool) -> CGPoint {
    if draft, let p = newPortPoint(output: output) { return p }
    let list = output ? outputs : inputs
    let index = list.firstIndex(of: name) ?? 0
    let i = CGFloat(index)
    let n = CGFloat(max(list.count, 1))
    let r = outlineRect
    if shape.isPill {
      // Its one output (and a checkpoint's one input), in the middle of its edge.
      return CGPoint(x: r.midX, y: output ? r.maxY : r.minY)
    }
    let y = output ? r.maxY : r.minY
    if let along = alongGrid(index, of: list.count, output: output) { return CGPoint(x: along, y: y) }
    let span = edgeSpan(input: !output)
    return CGPoint(x: span.start + span.width * (i + 1) / (n + 1), y: y)
  }
}

/// A closed polygon with rounded corners: each corner is cut `radius` along its
/// sides (at most half of them; a side of no length leaves it sharp). An arc of
/// a fixed radius would not do: it cuts a sharp corner far deeper as the corner
/// narrows, and took the ends off a flat triangle along with the ports on them.
func roundedPolygon(_ pts: [CGPoint], radius: CGFloat) -> Path {
  func toward(_ a: CGPoint, _ b: CGPoint, _ length: CGFloat) -> CGPoint {
    let l = hypot(b.x - a.x, b.y - a.y)
    return l > 0 ? CGPoint(x: a.x + (b.x - a.x) * length / l, y: a.y + (b.y - a.y) * length / l) : a
  }
  return Path { p in
    let n = pts.count
    guard n > 2 else { return }
    p.move(to: CGPoint(x: (pts[n - 1].x + pts[0].x) / 2, y: (pts[n - 1].y + pts[0].y) / 2))
    for i in 0..<n {
      let previous = pts[(i + n - 1) % n], corner = pts[i], next = pts[(i + 1) % n]
      let cut = min(radius, hypot(corner.x - previous.x, corner.y - previous.y) / 2, hypot(next.x - corner.x, next.y - corner.y) / 2)
      p.addLine(to: toward(corner, previous, cut))
      p.addQuadCurve(to: toward(corner, next, cut), control: corner)
    }
    p.closeSubpath()
  }
}
