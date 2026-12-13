import SwiftUI

struct CanvasCamera: Equatable {
  var x: Double = 40
  var y: Double = 40
  var zoom: Double = 1

  func screen(_ w: CGPoint) -> CGPoint { CGPoint(x: w.x * zoom + x, y: w.y * zoom + y) }
  func world(_ s: CGPoint) -> CGPoint { CGPoint(x: (s.x - x) / zoom, y: (s.y - y) / zoom) }
  var transform: CGAffineTransform { CGAffineTransform(a: zoom, b: 0, c: 0, d: zoom, tx: x, ty: y) }

  func showsCard(_ cards: [CGRect], in viewport: CGSize) -> Bool {
    let bounds = CGRect(origin: .zero, size: viewport)
    return cards.contains { !$0.applying(transform).intersection(bounds).isEmpty }
  }

  /// Zooms keeping `anchor` (a screen point) fixed.
  mutating func zoom(to z: Double, around anchor: CGPoint) {
    let nz = max(0.2, min(3, z))
    x = anchor.x - (anchor.x - x) * nz / zoom
    y = anchor.y - (anchor.y - y) * nz / zoom
    zoom = nz
  }

  /// Frames `rect` (world units) in the part of a view of `size` that is not
  /// covered by floating controls (`insets`).
  mutating func fit(_ rect: CGRect, in size: CGSize, insets: EdgeInsets = EdgeInsets(), maxZoom: Double = 1.5,
                    margin: CGFloat = 40) {
    guard !rect.isNull, size.width > 0, size.height > 0 else { return }
    let r = rect.insetBy(dx: -margin, dy: -margin)
    let w = max(80, size.width - insets.leading - insets.trailing)
    let h = max(80, size.height - insets.top - insets.bottom)
    let z = max(0.2, min(maxZoom, min(w / r.width, h / r.height)))
    zoom = z
    x = insets.leading + w / 2 - r.midX * z
    y = insets.top + h / 2 - r.midY * z
  }
}

private struct CanvasZoomKey: EnvironmentKey {
  static let defaultValue: CGFloat = 1
}

extension EnvironmentValues {
  /// The canvas zoom a view inside the canvas draws itself at (1 elsewhere).
  var canvasZoom: CGFloat {
    get { self[CanvasZoomKey.self] }
    set { self[CanvasZoomKey.self] = newValue }
  }
}
