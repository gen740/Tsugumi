import SwiftUI

// The bird and its colours, in the app icon's style
// (docs/assets/tsugumi-icon.svg): low-poly facets on a teal ground.
// Nothing here knows about projects or sessions.

enum TsugumiPalette {
  static func hex(_ v: UInt32, _ a: Double = 1) -> Color {
    Color(.sRGB, red: Double(v >> 16 & 0xff) / 255, green: Double(v >> 8 & 0xff) / 255, blue: Double(v & 0xff) / 255, opacity: a)
  }
  static let tealTop = hex(0x2d5a5c), tealBottom = hex(0x132b33)
  static let cream = hex(0xf6ead2)
  static let rufous = hex(0xc97d3d), olive = hex(0xa9b77a)
}

// MARK: - Bird

struct BirdPose {
  var hop: CGFloat = 0      // points lifted off the perch
  var tilt: Double = 0      // radians around the feet; + leans forward
  var squash: CGFloat = 0   // + squashes on landing
  var blink: CGFloat = 0    // 0 open … 1 closed
  var flap: Double = 0      // 0 … 1 wing raised
}

/// The key-visual bird (BirdArt, the app icon's bird) in its SVG coordinates
/// (facing right). The wing and the eye are separate so they can move.
enum TsugumiBird {
  enum Part { case body, wing, eye, highlight }
  struct Facet { let part: Part; let points: [CGPoint]; let color: Color }

  static let feet = BirdArt.feet
  static let beakTip: CGFloat = 734
  static let tailTip: CGFloat = 171
  /// The top of the head.
  static let crown: CGFloat = 289
  static let shoulder = BirdArt.shoulder
  static let eyeCenter = BirdArt.eyeCenter

  // In draw order: legs, tail, chest, spots, head and back, eye, bill, wing.
  static let facets: [Facet] = {
    func facets(_ part: Part, _ list: [BirdPolygon]) -> [Facet] {
      list.map { p in Facet(part: part, points: p.points,
                            color: Color(.sRGB, red: p.color.0, green: p.color.1, blue: p.color.2, opacity: p.opacity)) }
    }
    return facets(.body, BirdArt.legs + BirdArt.tail + BirdArt.body + BirdArt.spots + BirdArt.head)
      + facets(.eye, BirdArt.eye) + facets(.body, BirdArt.beak) + facets(.wing, BirdArt.wing)
  }()

  /// Draws with the feet at `at`; `scale` maps SVG units (~563 × 415) to points.
  static func draw(_ g: GraphicsContext, at: CGPoint, scale: CGFloat, pose: BirdPose) {
    var g = g
    g.translateBy(x: at.x, y: at.y - pose.hop)
    g.rotate(by: .radians(pose.tilt))
    g.scaleBy(x: scale * (1 + pose.squash * 0.5), y: scale * (1 - pose.squash))
    g.translateBy(x: -feet.x, y: -feet.y)

    var wing = g
    wing.translateBy(x: shoulder.x, y: shoulder.y)
    wing.rotate(by: .radians(-0.45 * pose.flap))
    wing.translateBy(x: -shoulder.x, y: -shoulder.y)

    let open = max(0.1, 1 - pose.blink)
    var eye = g
    eye.translateBy(x: eyeCenter.x, y: eyeCenter.y)
    eye.scaleBy(x: 1, y: open)
    eye.translateBy(x: -eyeCenter.x, y: -eyeCenter.y)

    for f in facets {
      let ctx: GraphicsContext
      switch f.part {
      case .body: ctx = g
      case .wing: ctx = wing
      case .eye: ctx = eye
      case .highlight: if open < 0.5 { continue }; ctx = eye
      }
      var p = Path(); p.addLines(f.points); p.closeSubpath()
      ctx.fill(p, with: .color(f.color))
      // a same-colour hairline hides the seams between facets
      if f.part != .highlight { ctx.stroke(p, with: .color(f.color), lineWidth: 1.2) }
    }
  }
}

/// The bird standing still on a low-poly branch, facing right, as large as
/// fits (Home and the loading screen).
struct StillBird: View {
  /// Room below the feet for the branch, in the bird's SVG units.
  private static let perch: CGFloat = 46
  private static let size = CGSize(width: TsugumiBird.beakTip - TsugumiBird.tailTip,
                                   height: TsugumiBird.feet.y - TsugumiBird.crown + perch)

  var body: some View {
    Canvas { g, size in
      let k = min(size.width / Self.size.width, size.height / Self.size.height)
      let left = (size.width - Self.size.width * k) / 2
      let feetY = (size.height + Self.size.height * k) / 2 - Self.perch * k
      Self.drawBranch(g, left: left, width: Self.size.width * k, y: feetY, k: k)
      TsugumiBird.draw(g, at: CGPoint(x: left + (TsugumiBird.feet.x - TsugumiBird.tailTip) * k, y: feetY), scale: k, pose: BirdPose())
    }
    .aspectRatio(Self.size.width / Self.size.height, contentMode: .fit)
    .accessibilityHidden(true)
  }

  /// A tapering branch under the feet, two facets and two leaves, like the
  /// key visual's perch.
  private static func drawBranch(_ g: GraphicsContext, left: CGFloat, width: CGFloat, y: CGFloat, k: CGFloat) {
    let x0 = left - 6 * k, x1 = left + width + 6 * k
    let top: [CGPoint] = [CGPoint(x: x0, y: y + 2 * k), CGPoint(x: x1, y: y - 4 * k),
                          CGPoint(x: x1, y: y + 6 * k), CGPoint(x: x0, y: y + 22 * k)]
    let under: [CGPoint] = [CGPoint(x: x0, y: y + 12 * k), CGPoint(x: x1, y: y + 1 * k),
                            CGPoint(x: x1, y: y + 6 * k), CGPoint(x: x0, y: y + 22 * k)]
    for (points, color) in [(top, TsugumiPalette.hex(0x7a5236)), (under, TsugumiPalette.hex(0x553824))] {
      var p = Path(); p.addLines(points); p.closeSubpath()
      g.fill(p, with: .color(color))
    }
    for (x, dir) in [(left + width * 0.18, -1.0), (left + width * 0.82, 1.0)] as [(CGFloat, CGFloat)] {
      var leaf = Path()
      leaf.addLines([CGPoint(x: x, y: y + 6 * k), CGPoint(x: x + dir * 30 * k, y: y + 26 * k),
                     CGPoint(x: x + dir * 8 * k, y: y + 34 * k)])
      leaf.closeSubpath()
      g.fill(leaf, with: .color(TsugumiPalette.olive))
    }
  }
}

// MARK: - Ground

/// Seeded low-poly teal ground, like the key visual's background.
struct LowPolyBackground: View {
  var body: some View {
    Canvas { g, size in
      g.fill(Path(CGRect(origin: .zero, size: size)),
             with: .linearGradient(Gradient(colors: [TsugumiPalette.tealTop, TsugumiPalette.tealBottom]),
                                   startPoint: .zero, endPoint: CGPoint(x: size.width, y: size.height)))
      var rng = SeededRandom(seed: 7)
      let cols = 7, rows = 5
      var pts: [[CGPoint]] = []
      for r in 0...rows {
        pts.append((0...cols).map { col in
          let jx = (col == 0 || col == cols) ? 0 : rng.next(-0.35, 0.35)
          let jy = (r == 0 || r == rows) ? 0 : rng.next(-0.35, 0.35)
          return CGPoint(x: (Double(col) + jx) * size.width / Double(cols), y: (Double(r) + jy) * size.height / Double(rows))
        })
      }
      for r in 0..<rows {
        for col in 0..<cols {
          let a = pts[r][col], b = pts[r][col + 1], c = pts[r + 1][col], d = pts[r + 1][col + 1]
          for tri in [[a, b, d], [a, d, c]] {
            var p = Path(); p.addLines(tri); p.closeSubpath()
            let shade = rng.next(-0.05, 0.07)
            g.fill(p, with: .color(.white.opacity(max(0, shade))))
            g.fill(p, with: .color(.black.opacity(max(0, -shade) + Double(r) * 0.02)))
          }
        }
      }
    }
  }
}

struct SeededRandom {
  var state: UInt64
  init(seed: UInt64) { state = seed &* 0x9E3779B97F4A7C15 }
  mutating func next(_ lo: Double, _ hi: Double) -> Double {
    state = state &* 6364136223846793005 &+ 1442695040888963407
    return lo + (hi - lo) * Double(state >> 11) / Double(1 << 53)
  }
}
