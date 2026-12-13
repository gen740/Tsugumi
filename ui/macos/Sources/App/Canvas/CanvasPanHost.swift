import AppKit
import SwiftUI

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
    view.settle = nil
    view.hosting.rootView = AnyView(EmptyView())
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
