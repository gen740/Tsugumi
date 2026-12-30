import AppKit
import SwiftUI

/// The workbench extends to the top edge of the window. The title bar
/// makes room for the run control and the MCP activity button.
enum TopStrip {
  static let inset: CGFloat = 14
  /// Between two capsules side by side.
  static let gap: CGFloat = 8
  static let capsuleHeight: CGFloat = 34
  /// Above and below a capsule at least (its center is the strip's, which is
  /// the traffic lights' center).
  static let minVerticalMargin: CGFloat = 8
  /// The strip's height for the window's top safe-area inset (the title bar
  /// and toolbar): tall enough for a capsule even without a toolbar.
  static func height(safeTop: CGFloat) -> CGFloat {
    max(safeTop, capsuleHeight + 2 * minVerticalMargin)
  }

  struct Frames: Equatable {
    var run: CGRect
    var activity: CGRect
  }

  static func frames(in bounds: CGRect, run: CGSize, activity: CGSize) -> Frames {
    let button = CGRect(x: bounds.maxX - inset - activity.width, y: bounds.midY - activity.height / 2,
                        width: activity.width, height: activity.height)
    let control = CGRect(x: button.minX - gap - run.width, y: bounds.midY - run.height / 2,
                         width: run.width, height: run.height)
    return Frames(run: control, activity: button)
  }
}

struct TopStripButtonStyle: ButtonStyle {
  func makeBody(configuration: Configuration) -> some View {
    configuration.label
      .font(.system(size: 14, weight: .regular))
      .foregroundStyle(.secondary)
      .frame(width: TopStrip.capsuleHeight, height: TopStrip.capsuleHeight)
      .background(.regularMaterial, in: Circle())
      .contentShape(Circle())
      .opacity(configuration.isPressed ? 0.6 : 1)
  }
}

struct SidebarToggle: View {
  @Binding var shown: Bool

  var body: some View {
    Button {
      withAnimation { shown.toggle() }
    } label: { Image(systemName: "sidebar.left") }
      .buttonStyle(TopStripButtonStyle())
      .help(shown ? "サイドバーを隠す" : "サイドバーを表示")
      .accessibilityLabel(shown ? "サイドバーを隠す" : "サイドバーを表示")
  }
}

struct TopStripLayout: Layout {
  func sizeThatFits(proposal: ProposedViewSize, subviews: Subviews, cache: inout ()) -> CGSize {
    proposal.replacingUnspecifiedDimensions()
  }

  func placeSubviews(in bounds: CGRect, proposal: ProposedViewSize, subviews: Subviews, cache: inout ()) {
    guard subviews.count == 2 else { return }
    let f = TopStrip.frames(in: bounds, run: subviews[0].sizeThatFits(.unspecified),
                            activity: subviews[1].sizeThatFits(.unspecified))
    subviews[0].place(at: f.run.origin, proposal: ProposedViewSize(f.run.size))
    subviews[1].place(at: f.activity.origin, proposal: ProposedViewSize(f.activity.size))
  }
}

/// What a double click on a title bar does, as set in System Settings
/// (Desktop & Dock, "Double-click a window's title bar to").
enum TitleBarDoubleClick: Equatable {
  case zoom, minimize, none

  static func action(_ defaults: UserDefaults = .standard) -> Self {
    action(setting: defaults.string(forKey: "AppleActionOnDoubleClick"),
           miniaturize: defaults.bool(forKey: "AppleMiniaturizeOnDoubleClick"))
  }

  /// `setting` is the current key's value; `miniaturize` the older key's,
  /// read only when the current one is not set.
  static func action(setting: String?, miniaturize: Bool) -> Self {
    switch setting {
    case "Minimize": return .minimize
    case "None": return .none
    // "Fill" has no public counterpart: zooming fills the screen as near as AppKit offers.
    case "Maximize", "Fill": return .zoom
    default: return miniaturize ? .minimize : .zoom
    }
  }

  @MainActor func perform(on window: NSWindow) {
    switch self {
    case .zoom: window.zoom(nil)
    case .minimize: window.miniaturize(nil)
    case .none: break
    }
  }
}

/// Empty title-bar space laid over content that would otherwise take the
/// mouse (the canvas, the sidebar): dragging it moves the window, a double
/// click does the title bar's action. Views above it keep their clicks.
struct WindowDragArea: NSViewRepresentable {
  final class DragView: NSView {
    // The drag is done here, not by AppKit, so the double click reaches mouseDown.
    override var mouseDownCanMoveWindow: Bool { false }
    override func acceptsFirstMouse(for event: NSEvent?) -> Bool { true }

    override func mouseDown(with event: NSEvent) {
      guard let window else { return }
      if event.clickCount == 2 {
        TitleBarDoubleClick.action().perform(on: window)
      } else {
        window.performDrag(with: event)
      }
    }
  }

  func makeNSView(context: Context) -> DragView { DragView() }
  func updateNSView(_ view: DragView, context: Context) {}
}

extension View {
  /// AppKit can cover the title-bar overlay in full screen. Reserve a row
  /// inside the detail's safe area so both capsules stay above its content.
  func workbenchTopStrip(safeTop: CGFloat, isFullScreen: Bool, @ViewBuilder _ strip: () -> some View) -> some View {
    safeAreaInset(edge: .top, spacing: 0) {
      if isFullScreen { strip().frame(height: TopStrip.height(safeTop: 0)) }
    }
    .windowTopStrip(height: TopStrip.height(safeTop: safeTop)) {
      if !isFullScreen { strip() }
    }
  }

  /// Lays `strip` over this view's top `height` points, from the window's top
  /// edge (under the title bar and toolbar). The rest of the view keeps its
  /// clicks.
  func windowTopStrip(height: CGFloat, @ViewBuilder _ strip: () -> some View) -> some View {
    overlay {
      VStack(spacing: 0) {
        strip().frame(height: height)
        Spacer(minLength: 0)
      }
      .ignoresSafeArea(.container, edges: .top)
    }
  }
}
