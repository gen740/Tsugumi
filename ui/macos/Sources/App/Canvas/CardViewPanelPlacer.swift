import SwiftUI
import TsugumiViewPresentation

/// Where a Card's view panels first appear (world units). A panel belongs to
/// the canvas that shows its Card and starts next to it, in room that no
/// Card, wire, note or other panel there takes. A placed panel keeps its
/// place until Arrange moves the graph into it.
enum CardViewPanelPlacer {
  /// The canvas a view's Card is on: the scope that holds the Card.
  static func scope(of card: [String]) -> CardKey { key(Array(card.dropLast())) }

  /// A modest size: what the Card asked for, within bounds, or a default.
  static func size(width: UInt32, height: UInt32) -> CGSize {
    CGSize(width: width == 0 ? 400 : min(480, max(240, CGFloat(width))),
           height: height == 0 ? 280 : min(360, max(160, CGFloat(height))))
  }

  /// Room left between the panel and its Card (for the line) and around everything else.
  static let cardGap: CGFloat = 56
  static let clearance: CGFloat = 16
  private static let step: CGFloat = 20
  private static let reach: CGFloat = 1400

  /// What a panel on this canvas must keep clear of.
  struct Obstacles {
    var rects: [CGRect]
    /// Wire paths, stroked to the clearance they need.
    let wires: [(path: CGPath, bounds: CGRect)]

    init(rects: [CGRect], wires: [Path]) {
      self.rects = rects
      self.wires = wires.map {
        let path = $0.cgPath.copy(strokingWithWidth: 2 * CardViewPanelPlacer.clearance, lineCap: .round, lineJoin: .round, miterLimit: 1)
        return (path, path.boundingBoxOfPath)
      }
    }

    func blocks(_ r: CGRect) -> Bool {
      if rects.contains(where: { $0.intersects(r) }) { return true }
      let box = CGPath(rect: r, transform: nil)
      return wires.contains { $0.bounds.intersects(r) && $0.path.intersects(box) }
    }
  }

  /// The free place for a panel of `size` closest to its Card: beside it to
  /// the right first, then below, to the left and above.
  static func place(_ size: CGSize, beside card: CGRect, avoiding obstacles: Obstacles) -> CGRect {
    let preferred = CGRect(origin: CGPoint(x: card.maxX + cardGap, y: card.minY), size: size)
    if !obstacles.blocks(preferred) { return preferred }
    var best: CGRect?
    var bestScore = CGFloat.infinity
    func consider(_ x: CGFloat, _ y: CGFloat) {
      let rect = CGRect(origin: CGPoint(x: x, y: y), size: size)
      let cost = score(rect, card)
      if cost < bestScore && !obstacles.blocks(rect) {
        best = rect
        bestScore = cost
      }
    }
    // Search the four sides at increasing clearance. The distance alone
    // lower-bounds every score on the next ring, including its corners.
    var gap = cardGap
    while gap <= reach && gap < bestScore {
      let left = card.minX - gap - size.width, right = card.maxX + gap
      let top = card.minY - gap - size.height, bottom = card.maxY + gap
      consider(right, card.minY)
      consider(card.minX, bottom)
      consider(left, card.minY)
      consider(card.minX, top)
      for y in stride(from: top, through: bottom, by: step) {
        consider(right, y)
        consider(left, y)
      }
      for x in stride(from: left, through: right, by: step) {
        consider(x, bottom)
        consider(x, top)
      }
      gap += step
    }
    if let best { return best }
    let right = max(obstacles.rects.map(\.maxX).max() ?? card.maxX,
                    obstacles.wires.map { $0.bounds.maxX }.max() ?? card.maxX)
    return CGRect(x: max(preferred.minX, right + clearance), y: preferred.minY, width: size.width, height: size.height)
  }

  /// Nearer is better; at a like distance, the right, then below, left and above.
  private static func score(_ r: CGRect, _ card: CGRect) -> CGFloat {
    let gx = max(0, r.minX - card.maxX, card.minX - r.maxX)
    let gy = max(0, r.minY - card.maxY, card.minY - r.maxY)
    let side: CGFloat = r.minX >= card.maxX ? 0 : r.minY >= card.maxY ? 40 : r.maxX <= card.minX ? 80 : 120
    // Beside the Card, level with it rather than off to one end.
    let along = gx >= gy ? abs(r.minY - card.minY) : abs(r.minX - card.minX)
    return (gx * gx + gy * gy).squareRoot() + side + along * 0.25
  }

  /// The placements of the panels still open as panels, folded ones
  /// included. A panel that left (its session ended, or it is shown in a
  /// window) is placed anew when it comes back.
  static func kept(_ placements: [UUID: CanvasCardViewPlacement],
                   for panels: [CardViewOpening]) -> [UUID: CanvasCardViewPlacement] {
    let ids = Set(panels.map(\.id))
    return placements.filter { ids.contains($0.key) }
  }

  /// The panels drawn on the canvas: those not folded away.
  static func shown(_ panels: [CardViewOpening], folded: Set<UUID>) -> [CardViewOpening] {
    panels.filter { !folded.contains($0.id) }
  }

  /// Place new panels and, after Arrange, visible panels that the graph now
  /// covers. Folded panels and other scopes retain their placements.
  static func placeNew(_ openings: [CardViewOpening], in scope: CardKey,
                       placements previous: [UUID: CanvasCardViewPlacement],
                       cardRect: (CardKey) -> CGRect?,
                       obstacles: Obstacles, afterArrange: Bool = false) -> [UUID: CanvasCardViewPlacement] {
    var placements = previous
    var obstacles = obstacles
    // Reserve the visible panels that can stay first. When two old panels
    // overlap, retain the first one and place the other near its Card again.
    for opening in openings {
      guard let panel = placements[opening.id], panel.scope == scope else { continue }
      if afterArrange && obstacles.blocks(panel.rect) {
        placements.removeValue(forKey: opening.id)
      } else {
        obstacles.rects.append(panel.rect.insetBy(dx: -clearance, dy: -clearance))
      }
    }
    for opening in openings where placements[opening.id] == nil && self.scope(of: opening.card) == scope {
      guard let card = cardRect(key(opening.card)) else { continue }
      let panelSize = previous[opening.id]?.rect.size ?? size(width: opening.width, height: opening.height)
      let rect = place(panelSize, beside: card, avoiding: obstacles)
      placements[opening.id] = CanvasCardViewPlacement(scope: scope, rect: rect)
      obstacles.rects.append(rect.insetBy(dx: -clearance, dy: -clearance))
    }
    return placements
  }
}
