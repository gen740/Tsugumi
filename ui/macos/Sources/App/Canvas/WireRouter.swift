import SwiftUI

/// Where a searched wire runs (world units) and what the search pays for.
private enum WireCost {
  /// Distance kept from Cards, and the length of the run straight out of a port.
  static let clearance: CGFloat = 20
  /// Distance between wires that would otherwise share a line.
  static let lane: CGFloat = 12
  /// One bend is worth this much length, so a path does not become a staircase.
  static let turn: CGFloat = 30
  /// One crossing of another wire is worth this much length.
  static let crossing: CGFloat = 80
  /// Extra cost per unit along another wire, and per unit closer to a Card than `clearance`.
  static let overlap: CGFloat = 3
  static let near: CGFloat = 0.25
  /// How deep a routing Card's box holds its own port. A port deeper than this in
  /// a box is under a Card laid over it, which the wire cannot get out of along the flow.
  static let portDepth: CGFloat = 44
}

/// A junction's shared wire and the point where each connection leaves it.
func branchTrunk(root: CGPoint, targets: [CGPoint], obstacles: [CGRect])
  -> (starts: [CGPoint], segments: [(a: CGPoint, b: CGPoint)]) {
  var starts = Array(repeating: root, count: targets.count)
  var segments: [(a: CGPoint, b: CGPoint)] = []
  guard targets.count >= 4 else { return (starts, segments) }
  let gap = WireCost.clearance
  let ys = targets.map(\.y)
  if let top = ys.min(), let bottom = ys.max(), top > root.y, bottom - top <= gap {
    // A single row takes branches from either side of a horizontal rail.
    for sign: CGFloat in [-1, 1] {
      let side = targets.indices.filter { (targets[$0].x - root.x) * sign > 0 }
        .sorted { targets[$0].x * sign < targets[$1].x * sign }
      let stop = obstacles.filter { $0.minY - gap / 2 < root.y && root.y < $0.maxY + gap / 2 }
        .filter { sign > 0 ? $0.maxX >= root.x : $0.minX <= root.x }
        .map { sign > 0 ? $0.minX - root.x - gap : root.x - $0.maxX - gap }.min() ?? .infinity
      var previous = root
      for i in side {
        let distance = (targets[i].x - root.x) * sign
        if i != side.last && distance <= stop && abs(targets[i].x - previous.x) >= gap {
          let next = CGPoint(x: targets[i].x, y: root.y)
          segments.append((previous, next))
          previous = next
        }
        starts[i] = previous
      }
    }
  } else {
    // Keep the trunk clear and peel off at successive rows. Reserve space
    // backwards so adjacent inputs in a deep row can have distinct forks.
    let order = targets.indices.sorted {
      (targets[$0].y, -abs(targets[$0].x - root.x), targets[$0].x) <
        (targets[$1].y, -abs(targets[$1].x - root.x), targets[$1].x)
    }
    var limit = obstacles.filter { $0.minX - gap / 2 < root.x && root.x < $0.maxX + gap / 2 && $0.maxY >= root.y }
      .map { $0.minY - gap }.min() ?? .infinity
    for i in order.dropLast().dropFirst().reversed() {
      let y = min(targets[i].y - 2 * gap, limit)
      starts[i].y = max(root.y, y)
      limit = y - 2 * gap
    }
    var previous = root
    for i in order.dropLast() {
      if starts[i].y >= previous.y + gap {
        segments.append((previous, starts[i]))
        previous = starts[i]
      }
      starts[i] = previous
    }
    starts[order[order.count - 1]] = previous
  }
  return (starts, segments)
}

// The UI draws the wires. The host uses routes when choosing port order.
/// Routes wires in world units around the Cards. A wire going along the flow
/// whose curve touches no Card stays that curve. Any other wire takes the
/// cheapest path on a grid of lines beside the Cards: by length, bends and
/// crossings of other wires, leaving and entering its ports along the flow.
/// The same path draws and hit-tests a wire. The same algorithm as `WireRouter`
/// in ui/web/src/model/canvasKit.ts: tests/fixtures/wire-routes.json holds both to it.
struct WireRouter {
  private struct Routed {
    var pts: [CGPoint]
    var box: CGRect
    var curved: Bool
  }
  private struct Near {
    var cards: [CGRect]
    var wires: [Routed]
  }

  let obstacles: [CGRect]
  private var cardLines: (xs: [CGFloat], ys: [CGFloat])?
  /// The wires routed so far, for the search to keep off them.
  private var routed: [Routed] = []

  init(obstacles: [CGRect]) {
    self.obstacles = obstacles
  }

  /// A wire that goes along the flow, however little, and crosses no Card on the short way.
  func isForward(_ a: CGPoint, _ b: CGPoint) -> Bool {
    b.y - a.y >= 0 && !crossesCard(a, b)
  }

  /// The cheap first check: most wires end here, and only Cards near the curve are looked at.
  private func crossesCard(_ a: CGPoint, _ b: CGPoint) -> Bool {
    let (c1, c2) = controls(a, b)
    let x0 = min(a.x, b.x, c1.x, c2.x), x1 = max(a.x, b.x, c1.x, c2.x)
    let y0 = min(a.y, b.y, c1.y, c2.y), y1 = max(a.y, b.y, c1.y, c2.y)
    // A port sits on its Card's edge: only the inside counts. A routing port is
    // inside its box, and the wire has to get out of there anyway.
    func inside(_ o: CGRect, _ p: CGPoint) -> Bool { p.x > o.minX + 2 && p.x < o.maxX - 2 && p.y > o.minY + 2 && p.y < o.maxY - 2 }
    let near = obstacles.compactMap { box -> CGRect? in
      let r = box.minY > a.y && box.maxY < b.y ? box.insetBy(dx: -WireCost.lane / 2, dy: 0) : box
      return x0 < r.maxX && x1 > r.minX && y0 < r.maxY && y1 > r.minY && !inside(r, a) && !inside(r, b) ? r : nil
    }
    if near.isEmpty { return false }
    var p = a
    for i in 1...32 {
      let q = Self.bezier(a, c1, c2, b, CGFloat(i) / 32)
      if near.contains(where: { Self.segmentEnters(p, q, $0) }) { return true }
      p = q
    }
    return false
  }

  /// Cards laid over each other, each covering the other's port: the wire is under them.
  private func underCards(_ a: CGPoint, _ b: CGPoint) -> Bool {
    func inside(_ o: CGRect, _ p: CGPoint) -> Bool { p.x > o.minX && p.x < o.maxX && p.y > o.minY && p.y < o.maxY }
    func touches(_ o: CGRect, _ p: CGPoint) -> Bool { p.x >= o.minX && p.x <= o.maxX && p.y >= o.minY && p.y <= o.maxY }
    return obstacles.contains { inside($0, a) && touches($0, b) } && obstacles.contains { inside($0, b) && touches($0, a) }
  }

  /// Leaves and enters along the flow: by half the distance, and by more only
  /// as far as the ports are apart across it, so close ports are joined straight.
  private func controls(_ a: CGPoint, _ b: CGPoint) -> (CGPoint, CGPoint) {
    let half = abs(b.y - a.y) / 2
    let dy = b.y > a.y ? half : max(half, min(30, abs(b.x - a.x) / 2))
    return (CGPoint(x: a.x, y: a.y + dy), CGPoint(x: b.x, y: b.y - dy))
  }

  /// One wire, keeping off those already routed.
  mutating func route(_ a: CGPoint, _ b: CGPoint) -> Path {
    routeAll([(a: a, b: b)])[0]
  }

  /// The wires of a frame, in the order given.
  mutating func routeAll(_ wires: [(a: CGPoint, b: CGPoint)]) -> [Path] {
    let corners = plan(wires)
    return wires.indices.map { i in corners[i].map { smoothed($0) } ?? curve(wires[i].a, wires[i].b) }
  }

  /// The corners of each wire's path (nil: it is a curve). Curves depend on the
  /// Cards alone; the rest go shortest first, in an order of their own, so that
  /// the order of the connections changes nothing and long wires settle around short ones.
  mutating func plan(_ wires: [(a: CGPoint, b: CGPoint)]) -> [[CGPoint]?] {
    var out = [[CGPoint]?](repeating: nil, count: wires.count)
    var searched: [Int] = []
    for (i, w) in wires.enumerated() {
      if isForward(w.a, w.b) || underCards(w.a, w.b) {
        // Enough of a curve to tell whether something crosses it.
        let (c1, c2) = controls(w.a, w.b)
        remember(stride(from: 0, through: 32, by: 4).map { Self.bezier(w.a, c1, c2, w.b, CGFloat($0) / 32) }, curved: true)
      } else {
        searched.append(i)
      }
    }
    func span(_ w: (a: CGPoint, b: CGPoint)) -> CGFloat { abs(w.b.x - w.a.x) + abs(w.b.y - w.a.y) }
    searched.sort { i, j in
      let u = wires[i], v = wires[j]
      return (span(u), u.a.x, u.a.y, u.b.x, u.b.y, i) < (span(v), v.a.x, v.a.y, v.b.x, v.b.y, j)
    }
    for i in searched {
      // Shut in by Cards touching all around, nothing is free to take: it stays a curve.
      guard let pts = search(wires[i].a, wires[i].b) else { continue }
      remember(pts, curved: false)
      out[i] = pts
    }
    return out
  }

  private mutating func remember(_ pts: [CGPoint], curved: Bool) {
    let xs = pts.map(\.x), ys = pts.map(\.y)
    let x = xs.min() ?? 0, y = ys.min() ?? 0
    routed.append(Routed(pts: pts, box: CGRect(x: x, y: y, width: (xs.max() ?? 0) - x, height: (ys.max() ?? 0) - y), curved: curved))
  }

  /// How far along the flow a port's wire has to run to get out of a Card's box (0: not in it).
  private func depth(_ o: CGRect, _ p: CGPoint, _ dir: CGFloat) -> CGFloat {
    // On an edge is not in it: a Card that begins where another Card's box ends is
    // beside the wire, and the wire would otherwise go on through all of it.
    if p.x <= o.minX || p.x >= o.maxX || p.y <= o.minY || p.y >= o.maxY { return 0 }
    return dir > 0 ? o.maxY - p.y : p.y - o.minY
  }

  /// Where a port's wire is out of the boxes it starts in (a Card's port is on the edge already).
  private func clear(_ p: CGPoint, _ dir: CGFloat, _ cards: [CGRect]) -> CGPoint {
    var y = p.y
    var moved = true
    while moved {
      moved = false
      for o in cards {
        let d = depth(o, CGPoint(x: p.x, y: y), dir)
        if d > 0 {
          y += dir * d
          moved = true
        }
      }
    }
    return CGPoint(x: p.x, y: y)
  }

  /// The run straight out of a port: shorter where the next Card or the other port is close.
  private func stub(_ p: CGPoint, _ dir: CGFloat, along: CGFloat, _ cards: [CGRect]) -> CGFloat {
    var s = along > 0 ? min(WireCost.clearance, along / 2) : WireCost.clearance
    for o in cards {
      if p.x <= o.minX || p.x >= o.maxX { continue }
      let d = dir > 0 ? o.minY - p.y : p.y - o.minY - o.height
      if d >= 0 { s = min(s, d / 2) }
    }
    return s
  }

  /// The lines beside the Cards, and through gaps too narrow to keep clear of both sides.
  private func linesOfCards() -> (xs: [CGFloat], ys: [CGFloat]) {
    func gaps(_ edges: [CGFloat]) -> [CGFloat] {
      let sorted = edges.sorted()
      return sorted.indices.dropFirst().compactMap { i in
        sorted[i] > sorted[i - 1] && sorted[i] - sorted[i - 1] < 2 * WireCost.clearance ? (sorted[i] + sorted[i - 1]) / 2 : nil
      }
    }
    let c = WireCost.clearance
    return (obstacles.flatMap { [$0.minX - c, $0.minX + $0.width + c] } + gaps(obstacles.flatMap { [$0.minX, $0.minX + $0.width] }),
            obstacles.flatMap { [$0.minY - c, $0.minY + $0.height + c] } + gaps(obstacles.flatMap { [$0.minY, $0.minY + $0.height] }))
  }

  /// The cheapest path from port to port (A* over grid node and direction of travel),
  /// in the search's frame. Ties go to the lowest state, so nothing depends on chance.
  private mutating func search(_ a: CGPoint, _ b: CGPoint) -> [CGPoint]? {
    if cardLines == nil { cardLines = linesOfCards() }
    return search(a, b, lines: cardLines!)
  }

  private func search(_ a: CGPoint, _ b: CGPoint, lines: (xs: [CGFloat], ys: [CGFloat])) -> [CGPoint]? {
    // A Card laid over a port is no wall for its wire: the wire runs under it.
    let cards = obstacles.filter { depth($0, a, 1) <= WireCost.portDepth && depth($0, b, -1) <= WireCost.portDepth }
    let out = clear(a, 1, cards), into = clear(b, -1, cards)
    let along = into.y - out.y
    let first = CGPoint(x: out.x, y: out.y + stub(out, 1, along: along, cards))
    let last = CGPoint(x: into.x, y: into.y - stub(into, -1, along: along, cards))

    var xLines = lines.xs + [first.x, last.x, (first.x + last.x) / 2]
    var yLines = lines.ys + [first.y, last.y, (first.y + last.y) / 2]
    // Other branches of this output can still cross after the split.
    let others = routed
    var lanePath: [CGPoint]?
    var laneCost = CGFloat.infinity
    // Before building the search grid, try a single vertical lane through or
    // beside the intervening rows. Every stretch must clear both Cards and
    // other wires. Try the shortest candidates first, with the left as tie-break.
    if first.y < last.y && cards.contains(where: { $0.minY > a.y && $0.maxY < b.y }) {
      let top = Self.nearLine(first.y, horizontal: true, cards, others)
      let bottom = Self.nearLine(last.y, horizontal: true, cards, others)
      func distance(_ x: CGFloat) -> CGFloat { abs(x - first.x) + abs(x - last.x) }
      let limit = abs(first.x - last.x) + along
      func clearRun(_ lo: CGFloat, _ hi: CGFloat, _ v: CGFloat, _ horizontal: Bool, _ near: Near) -> Bool {
        lo == hi || Self.runCost(min(lo, hi), max(lo, hi), v, horizontal: horizontal, near) <= abs(hi - lo)
      }
      let lanes = Self.sortedUnique(xLines).filter { distance($0) <= limit }
      for x in lanes.sorted(by: { (distance($0), $0) < (distance($1), $1) }) {
        guard clearRun(first.x, x, first.y, true, top),
              clearRun(x, last.x, last.y, true, bottom),
              clearRun(first.y, last.y, x, false, Self.nearLine(x, horizontal: false, cards, others)) else { continue }
        lanePath = Self.straightened([a, first, CGPoint(x: x, y: first.y), CGPoint(x: x, y: last.y), last, b])
        let bends = (x == first.x ? 0 : 2) + (x == last.x ? 0 : 2)
        laneCost = last.y - first.y + distance(x) + CGFloat(bends) * WireCost.turn
        if distance(x) <= abs(first.x - last.x) + WireCost.clearance { return lanePath }
        break
      }
    }
    let crossing = lanePath == nil ? WireCost.crossing : laneCost
    for w in others where !w.curved {
      // A lane beside every run of another wire, for this one to take instead of sharing it.
      for i in w.pts.indices.dropFirst() {
        if w.pts[i].x == w.pts[i - 1].x { xLines += [w.pts[i].x - WireCost.lane, w.pts[i].x + WireCost.lane] }
        else { yLines += [w.pts[i].y - WireCost.lane, w.pts[i].y + WireCost.lane] }
      }
    }
    let xs = Self.sortedUnique(xLines), ys = Self.sortedUnique(yLines)
    let nx = xs.count, ny = ys.count
    guard let startX = xs.firstIndex(of: first.x), let startY = ys.firstIndex(of: first.y),
          let goalX = xs.firstIndex(of: last.x), let goalY = ys.firstIndex(of: last.y) else { return nil }
    let start = startX + startY * nx, goal = goalX + goalY * nx

    // Directions: 0 along the flow, 1 +x, 2 against the flow, 3 -x.
    var best = [CGFloat](repeating: .infinity, count: nx * ny * 4)
    var from = [Int](repeating: -1, count: nx * ny * 4)
    // What a stretch between neighbouring nodes costs, worked out once (-1: not yet).
    var stretch = [CGFloat](repeating: -1, count: nx * ny * 2)
    // What lies near each line, also once: most lines pass few Cards and wires.
    var nearY = [Near?](repeating: nil, count: ny), nearX = [Near?](repeating: nil, count: nx)
    func cost(_ n: Int, horizontal: Bool) -> CGFloat {
      let k = n * 2 + (horizontal ? 1 : 0)
      if stretch[k] < 0 {
        let ix = n % nx, iy = n / nx
        if horizontal {
          if nearY[iy] == nil { nearY[iy] = Self.nearLine(ys[iy], horizontal: true, cards, others) }
          stretch[k] = Self.runCost(xs[ix], xs[ix + 1], ys[iy], horizontal: true, nearY[iy]!, crossing: crossing)
        } else {
          if nearX[ix] == nil { nearX[ix] = Self.nearLine(xs[ix], horizontal: false, cards, others) }
          stretch[k] = Self.runCost(ys[iy], ys[iy + 1], xs[ix], horizontal: false, nearX[ix]!, crossing: crossing)
        }
      }
      return stretch[k]
    }
    // The length still to go, and the bend that still takes if the wire is not heading there.
    func h(_ n: Int, _ dir: Int) -> CGFloat {
      let dx = abs(xs[n % nx] - last.x), dy = abs(ys[n / nx] - last.y)
      return dx + dy + ((dir & 1 == 1 ? dy : dx) > 0 ? WireCost.turn : 0)
    }

    var open = WireHeap()
    best[start * 4] = 0
    open.push(h(start, 0), start * 4)
    var end = -1
    while let (f, id) = open.pop() {
      let n = id >> 2, dir = id & 3
      let g = best[id]
      if f >= laneCost { break }
      if f > g + h(n, dir) { continue }
      if n == goal {
        end = id
        break
      }
      let ix = n % nx, iy = n / nx
      for d in 0..<4 {
        if d == (dir + 2) & 3 { continue }
        if d == 0 ? iy + 1 >= ny : d == 1 ? ix + 1 >= nx : d == 2 ? iy == 0 : ix == 0 { continue }
        let m = d == 0 ? n + nx : d == 1 ? n + 1 : d == 2 ? n - nx : n - 1
        var g2 = g + cost(d == 0 || d == 1 ? n : m, horizontal: d == 1 || d == 3)
        if g2 == .infinity { continue }
        if d != dir { g2 += WireCost.turn }
        if m == goal {
          // It goes on into the port along the flow: never back along the way in.
          if d == 2 { continue }
          if d != 0 { g2 += WireCost.turn }
        }
        let next = m * 4 + d
        if g2 < best[next] {
          best[next] = g2
          from[next] = id
          open.push(g2 + h(m, d), next)
        }
      }
    }
    if end < 0 { return lanePath }

    var corners = [b, into, last]
    var id = from[end]
    while id >= 0 {
      let n = id >> 2
      corners.append(CGPoint(x: xs[n % nx], y: ys[n / nx]))
      id = from[id]
    }
    corners += [first, out, a]
    return Self.straightened(corners.reversed())
  }

  /// The Cards closer to a grid line than `clearance` and the wires that reach it.
  private static func nearLine(_ v: CGFloat, horizontal: Bool, _ cards: [CGRect], _ wires: [Routed]) -> Near {
    let c = WireCost.clearance, l = WireCost.lane
    return horizontal
      ? Near(cards: cards.filter { v > $0.minY - c && v < $0.minY + $0.height + c }, wires: wires.filter { v >= $0.box.minY - l && v <= $0.box.minY + $0.box.height + l })
      : Near(cards: cards.filter { v > $0.minX - c && v < $0.minX + $0.width + c }, wires: wires.filter { v >= $0.box.minX - l && v <= $0.box.minX + $0.box.width + l })
  }

  /// The cost of a stretch along a grid line, from `u0` to `u1` at `v`; infinity through a Card.
  private static func runCost(_ u0: CGFloat, _ u1: CGFloat, _ v: CGFloat, horizontal: Bool, _ near: Near, crossing: CGFloat = WireCost.crossing) -> CGFloat {
    var cost = u1 - u0
    for o in near.cards {
      let lo = horizontal ? o.minX : o.minY, hi = lo + (horizontal ? o.width : o.height)
      let vlo = horizontal ? o.minY : o.minX, vhi = vlo + (horizontal ? o.height : o.width)
      if u0 < hi && u1 > lo && v > vlo && v < vhi { return .infinity }
      let c = WireCost.clearance
      // Closer costs more: along a Card's edge a wire pays the most.
      let gap = max(0, vlo - v, v - vhi)
      cost += WireCost.near * (c - gap) * max(0, min(u1, hi + c) - max(u0, lo - c))
    }
    for w in near.wires {
      let lo = horizontal ? w.box.minX : w.box.minY, hi = lo + (horizontal ? w.box.width : w.box.height)
      if u1 < lo || u0 > hi { continue }
      for i in w.pts.indices.dropFirst() {
        let su = horizontal ? w.pts[i - 1].x : w.pts[i - 1].y, sv = horizontal ? w.pts[i - 1].y : w.pts[i - 1].x
        let tu = horizontal ? w.pts[i].x : w.pts[i].y, tv = horizontal ? w.pts[i].y : w.pts[i].x
        // Half open on both sides: a crossing at a node or a corner counts once.
        if (sv <= v) != (tv <= v) {
          let at = su + ((v - sv) * (tu - su)) / (tv - sv)
          if at >= u0 && at < u1 { cost += crossing }
        } else if abs(sv - v) < WireCost.lane / 2 && abs(tv - v) < WireCost.lane / 2 {
          cost += WireCost.overlap * max(0, min(u1, max(su, tu)) - max(u0, min(su, tu)))
        }
      }
    }
    return cost
  }

  private static func bezier(_ a: CGPoint, _ c1: CGPoint, _ c2: CGPoint, _ b: CGPoint, _ t: CGFloat) -> CGPoint {
    let u = 1 - t
    return CGPoint(x: u * u * u * a.x + 3 * u * u * t * c1.x + 3 * u * t * t * c2.x + t * t * t * b.x,
                   y: u * u * u * a.y + 3 * u * u * t * c1.y + 3 * u * t * t * c2.y + t * t * t * b.y)
  }

  /// Whether a segment goes through the inside of a Card (its edge is where ports sit).
  private static func segmentEnters(_ p: CGPoint, _ q: CGPoint, _ o: CGRect) -> Bool {
    var t0: CGFloat = 0, t1: CGFloat = 1
    func axis(_ from: CGFloat, _ to: CGFloat, _ lo: CGFloat, _ hi: CGFloat) -> Bool {
      let d = to - from
      if d == 0 { return from > lo && from < hi }
      let ta = (lo - from) / d, tb = (hi - from) / d
      t0 = max(t0, min(ta, tb))
      t1 = min(t1, max(ta, tb))
      return t0 <= t1
    }
    return axis(p.x, q.x, o.minX + 2, o.maxX - 2) && axis(p.y, q.y, o.minY + 2, o.maxY - 2)
  }

  private static func sortedUnique(_ values: [CGFloat]) -> [CGFloat] {
    let sorted = values.sorted()
    return sorted.indices.filter { $0 == 0 || sorted[$0] != sorted[$0 - 1] }.map { sorted[$0] }
  }

  /// A path without repeated points or corners that are not corners.
  private static func straightened(_ pts: [CGPoint]) -> [CGPoint] {
    var out: [CGPoint] = []
    for p in pts {
      if let e = out.last, e == p { continue }
      let n = out.count
      if n >= 2 && ((out[n - 2].x == out[n - 1].x && out[n - 1].x == p.x) || (out[n - 2].y == out[n - 1].y && out[n - 1].y == p.y)) { out[n - 1] = p }
      else { out.append(p) }
    }
    return out
  }

  func curve(_ a: CGPoint, _ b: CGPoint) -> Path {
    let (c1, c2) = controls(a, b)
    var path = Path()
    path.move(to: a)
    path.addCurve(to: b, control1: c1, control2: c2)
    return path
  }

  /// A bend uses the free parts of both legs. Its quadratic stays inside the
  /// rectangle swept by the two tangents, so the straight passage stays clear.
  private func smoothed(_ pts: [CGPoint]) -> Path {
    Path { path in
      guard let first = pts.first, let last = pts.last else { return }
      path.move(to: first)
      for i in pts.indices.dropFirst().dropLast() {
        let a = pts[i - 1], c = pts[i], b = pts[i + 1]
        let dx = (a.x - c.x) + (b.x - c.x), dy = (a.y - c.y) + (b.y - c.y)
        var scale: CGFloat = 1 / 3
        for r in obstacles {
          let x = c.x + scale * dx, y = c.y + scale * dy
          guard min(x, c.x) < r.maxX, max(x, c.x) > r.minX,
                min(y, c.y) < r.maxY, max(y, c.y) > r.minY else { continue }
          let tx = ((dx > 0 ? r.minX : r.maxX) - c.x) / dx
          let ty = ((dy > 0 ? r.minY : r.maxY) - c.y) / dy
          scale = max(0, tx, ty)
        }
        path.addLine(to: CGPoint(x: c.x + (a.x - c.x) * scale, y: c.y + (a.y - c.y) * scale))
        if scale > 0 {
          path.addQuadCurve(to: CGPoint(x: c.x + (b.x - c.x) * scale, y: c.y + (b.y - c.y) * scale), control: c)
        }
      }
      path.addLine(to: last)
    }
  }
}

/// Binary heap on (f, id): a total order, so ties come out the same on Mac and web.
private struct WireHeap {
  private var items: [(f: CGFloat, id: Int)] = []

  private func less(_ i: Int, _ j: Int) -> Bool {
    items[i].f < items[j].f || (items[i].f == items[j].f && items[i].id < items[j].id)
  }

  mutating func push(_ f: CGFloat, _ id: Int) {
    items.append((f, id))
    var i = items.count - 1
    while i > 0 {
      let up = (i - 1) >> 1
      if !less(i, up) { break }
      items.swapAt(i, up)
      i = up
    }
  }

  mutating func pop() -> (CGFloat, Int)? {
    guard let top = items.first, let tail = items.popLast() else { return nil }
    if !items.isEmpty {
      items[0] = tail
      var i = 0
      while true {
        let l = 2 * i + 1, r = l + 1
        var m = i
        if l < items.count && less(l, m) { m = l }
        if r < items.count && less(r, m) { m = r }
        if m == i { break }
        items.swapAt(i, m)
        i = m
      }
    }
    return (top.f, top.id)
  }
}
