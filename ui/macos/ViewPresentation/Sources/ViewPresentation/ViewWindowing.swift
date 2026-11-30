import AppKit

/// What a view asks of the UI: `tsugumi_view_notify`, `_drag_regions`,
/// `_request_size` and `_copy` in a dawn view, `tsugumi.notify`,
/// `data-tsugumi-drag` and `tsugumi.requestSize` in an HTML view.
public enum CardViewRequest: Sendable, Equatable {
  case notify(title: String, body: String, sound: String)
  /// Rects in the view's logical pixels, origin top left.
  case dragRegions([CGRect])
  case size(width: CGFloat, height: CGFloat)
  case copy(String)
}

/// At most `burst` notifications in `window` seconds per view instance, so a
/// view cannot flood the person. Dawn views are held to the same numbers by
/// the view host (TSUGUMI_VIEW_HOST_NOTIFY_*).
struct NotificationBudget {
  static let burst = 3
  static let window: TimeInterval = 30
  private var sent: [Date] = []

  mutating func allow(at now: Date = Date()) -> Bool {
    sent.removeAll { now.timeIntervalSince($0) >= Self.window }
    guard sent.count < Self.burst else { return false }
    sent.append(now)
    return true
  }
}

/// Where a view says a pointer down moves its window. The UI hit-tests them
/// itself, so a drag starts even while the view is busy.
struct DragRegions: Equatable {
  static let maxCount = 64
  var rects: [CGRect] = []

  /// `point` in the view's logical pixels, origin top left.
  func contains(_ point: CGPoint) -> Bool { rects.contains { $0.contains(point) } }

  /// A point of an AppKit view, as the view's own top-left coordinates.
  static func viewPoint(_ event: NSEvent, in view: NSView) -> CGPoint {
    let p = view.convert(event.locationInWindow, from: nil)
    return view.isFlipped ? p : CGPoint(x: p.x, y: view.bounds.height - p.y)
  }
}

/// Window placement of the view ABI (`tsugumi_view_options`).
enum ViewPlacement {
  /// A content size, kept inside the visible area.
  static func clamp(_ size: CGSize, to visible: CGRect) -> CGSize {
    CGSize(width: min(max(1, size.width), visible.width), height: min(max(1, size.height), visible.height))
  }

  /// The frame for a window of `size` placed at fractions `x`, `y` of `visible`
  /// (AppKit coordinates, origin bottom left): the window's own point at the
  /// same fractions goes there, so 0,0 is flush top left and 1,1 flush bottom
  /// right, and the window never leaves the area.
  static func frame(size: CGSize, x: Float, y: Float, in visible: CGRect) -> CGRect {
    let s = clamp(size, to: visible)
    let fx = CGFloat(min(max(x, 0), 1)), fy = CGFloat(min(max(y, 0), 1))
    let left = visible.minX + fx * (visible.width - s.width)
    let top = visible.maxY - fy * (visible.height - s.height)
    return CGRect(x: left, y: top - s.height, width: s.width, height: s.height)
  }

  /// A window frame resized to a new content size, its top left kept and the
  /// whole frame inside the visible area.
  static func resized(_ frame: CGRect, content: CGSize, chrome: CGSize, in visible: CGRect) -> CGRect {
    let inner = clamp(content, to: CGRect(origin: .zero,
                                          size: CGSize(width: visible.width - chrome.width,
                                                       height: visible.height - chrome.height)))
    let size = CGSize(width: inner.width + chrome.width, height: inner.height + chrome.height)
    var origin = CGPoint(x: frame.minX, y: frame.maxY - size.height)
    origin.x = min(max(origin.x, visible.minX), visible.maxX - size.width)
    origin.y = min(max(origin.y, visible.minY), visible.maxY - size.height)
    return CGRect(origin: origin, size: size)
  }
}

/// A view's own window. Undecorated, it has no title bar or frame but stays
/// resizable at its edges; either way its close key (⌘W) goes to the delegate,
/// which minimizes a view the Card opened as a window.
final class CardViewWindow: NSWindow {
  let undecorated: Bool

  init(content: CGRect, undecorated: Bool) {
    self.undecorated = undecorated
    var style: NSWindow.StyleMask = [.titled, .closable, .miniaturizable, .resizable]
    if undecorated { style.insert(.fullSizeContentView) }
    super.init(contentRect: content, styleMask: style, backing: .buffered, defer: false)
    if undecorated {
      titlebarAppearsTransparent = true
      titleVisibility = .hidden
      for button in [NSWindow.ButtonType.closeButton, .miniaturizeButton, .zoomButton] {
        standardWindowButton(button)?.isHidden = true
      }
      isMovableByWindowBackground = false
    }
  }

  override var canBecomeKey: Bool { true }
  override var canBecomeMain: Bool { true }

  /// ⌘W, also without a close button to press.
  override func performClose(_ sender: Any?) {
    if delegate?.windowShouldClose?(self) == false { return }
    close()
  }
}
