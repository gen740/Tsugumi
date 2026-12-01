import AppKit
import Foundation
import Testing
import WebKit
@testable import TsugumiApp
@testable import TsugumiViewPresentation

private func windowOpening(type: CardViewType = .html, flags: UInt32 = 0, x: Float = 0, y: Float = 0,
                           width: UInt32 = 320, height: UInt32 = 200, mode: CardViewMode = .window) -> CardViewOpening {
  CardViewOpening(id: UUID(), card: ["plot"], name: UUID().uuidString, type: type, mode: mode,
                  width: width, height: height, flags: flags, x: x, y: y)
}

private func mouseDown(at point: CGPoint, in window: NSWindow?) -> NSEvent {
  NSEvent.mouseEvent(with: .leftMouseDown, location: point, modifierFlags: [], timestamp: 0,
                     windowNumber: window?.windowNumber ?? 0, context: nil, eventNumber: 0,
                     clickCount: 1, pressure: 1)!
}

/// PLACE: the window's own point at the same fractions goes to that point of
/// the visible area, and the window never leaves it.
@Test func placementPutsTheWindowsOwnPointThereAndKeepsItInside() {
  let visible = CGRect(x: 100, y: 50, width: 1000, height: 800)
  let size = CGSize(width: 400, height: 300)
  #expect(ViewPlacement.frame(size: size, x: 0, y: 0, in: visible) == CGRect(x: 100, y: 550, width: 400, height: 300))
  #expect(ViewPlacement.frame(size: size, x: 0.5, y: 0.5, in: visible) == CGRect(x: 400, y: 300, width: 400, height: 300))
  #expect(ViewPlacement.frame(size: size, x: 1, y: 1, in: visible) == CGRect(x: 700, y: 50, width: 400, height: 300))
  // Larger than the area: clamped to it, flush whatever the fractions.
  #expect(ViewPlacement.frame(size: CGSize(width: 5000, height: 5000), x: 1, y: 0.5, in: visible) == visible)
  // A resize keeps the top left and stays inside.
  let resized = ViewPlacement.resized(CGRect(x: 900, y: 600, width: 200, height: 100),
                                      content: CGSize(width: 600, height: 400), chrome: CGSize(width: 0, height: 28),
                                      in: visible)
  #expect(resized == CGRect(x: 500, y: 272, width: 600, height: 428))
}

/// UNDECORATED: no title bar or frame, still resizable at its edges, and ⌘W
/// still goes to the rule that a view's window minimizes instead of closing.
@MainActor @Test func anUndecoratedPlacedWindow() throws {
  NSApplication.shared.setActivationPolicy(.prohibited)
  let presentation = CardViewPresentation()
  // An area on a real screen, as in the app: AppKit moves a window ordered in
  // off every screen back onto one, and a CI runner's display may be small.
  let screen = try #require(NSScreen.main?.visibleFrame)
  let visible = screen.insetBy(dx: 20, dy: 20)
  presentation.visibleArea = { visible }
  let view = windowOpening(flags: CardViewOpening.undecorated | CardViewOpening.place, x: 1, y: 1)
  presentation.open(view, files: .unavailable, send: { _, _ in })
  defer { presentation.closeAll() }
  let window = try #require(presentation.window(of: view.id) as? CardViewWindow)
  #expect(window.undecorated)
  #expect(window.styleMask.contains(.fullSizeContentView) && window.styleMask.contains(.resizable))
  #expect(window.titlebarAppearsTransparent && window.titleVisibility == .hidden)
  #expect(window.standardWindowButton(.closeButton)?.isHidden == true)
  // 1,1 is flush bottom right of the area, within a pixel.
  #expect(abs(window.frame.maxX - visible.maxX) <= 1 && abs(window.frame.minY - visible.minY) <= 1)
  window.performClose(nil)
  #expect(presentation.openings.map(\.id) == [view.id])
  #expect(presentation.window(of: view.id) === window)

  // Decorated and PANEL views keep their title bar; a panel ignores the flags.
  let plain = windowOpening()
  presentation.open(plain, files: .unavailable, send: { _, _ in })
  let decorated = try #require(presentation.window(of: plain.id) as? CardViewWindow)
  #expect(!decorated.undecorated && !decorated.styleMask.contains(.fullSizeContentView))
  let panel = windowOpening(flags: CardViewOpening.undecorated, mode: .panel)
  #expect(!panel.undecorated && !panel.placed)
}

/// requestSize resizes only a WINDOW, clamped to the visible area.
@MainActor @Test func aViewAsksForItsWindowsSize() throws {
  NSApplication.shared.setActivationPolicy(.prohibited)
  let presentation = CardViewPresentation()
  let view = windowOpening()
  presentation.open(view, files: .unavailable, send: { _, _ in })
  defer { presentation.closeAll() }
  let window = try #require(presentation.window(of: view.id))
  #expect(presentation.handle(.size(width: 400, height: 260), from: view.id))
  #expect(window.contentRect(forFrameRect: window.frame).size == CGSize(width: 400, height: 260))
  let visible = try #require(window.screen?.visibleFrame ?? NSScreen.main?.visibleFrame)
  #expect(presentation.requestSize(view.id, width: 100_000, height: 100_000))
  #expect(window.frame.width <= visible.width && window.frame.height <= visible.height)
  let panel = windowOpening(mode: .panel)
  presentation.open(panel, files: .unavailable, send: { _, _ in })
  #expect(!presentation.handle(.size(width: 400, height: 260), from: panel.id))
  // A dawn view answers on its own thread: only a WINDOW may ask.
  #expect(DawnViewHost.answer(.size(width: 1, height: 1), windowed: false) < 0)
  #expect(DawnViewHost.answer(.size(width: 1, height: 1), windowed: true) == 0)
}

/// A view's notifications go to the app's notifier, at most 3 in 30 seconds
/// per view instance; copy writes plain text to the pasteboard.
@MainActor @Test func aViewNotifiesWithinItsBudgetAndCopies() throws {
  let presentation = CardViewPresentation()
  var posted: [(String, String, String, String)] = []
  presentation.notify = { opening, title, body, sound in
    posted.append((opening.name, title, body, sound))
    return true
  }
  let pasteboard = NSPasteboard(name: NSPasteboard.Name("tsugumi-test-\(UUID())"))
  defer { pasteboard.releaseGlobally() }
  presentation.pasteboard = pasteboard
  let view = windowOpening(mode: .panel)
  presentation.open(view, files: .unavailable, send: { _, _ in })
  defer { presentation.closeAll() }
  let results = (0..<4).map { presentation.handle(.notify(title: "t\($0)", body: "b", sound: "dekita"), from: view.id) }
  #expect(results == [true, true, true, false])
  #expect(posted.map(\.1) == ["t0", "t1", "t2"])
  #expect(posted.first?.0 == view.name && posted.first?.3 == "dekita")
  #expect(presentation.handle(.copy("コピー"), from: view.id))
  #expect(pasteboard.string(forType: .string) == "コピー")

  var budget = NotificationBudget()
  let start = Date()
  var allowed: [Bool] = []
  for second in 0..<4 { allowed.append(budget.allow(at: start.addingTimeInterval(Double(second)))) }
  #expect(allowed == [true, true, true, false])
  let later = budget.allow(at: start.addingTimeInterval(30))
  #expect(later)
}

/// A pointer down in a drag region moves the window, hit-tested by the host
/// view itself (the view's code is not asked); elsewhere it goes to the view.
@MainActor @Test func dragRegionsAreHitTestedByTheHost() throws {
  let regions = DragRegions(rects: [CGRect(x: 0, y: 0, width: 300, height: 28)])
  #expect(regions.contains(CGPoint(x: 10, y: 10)))
  #expect(!regions.contains(CGPoint(x: 10, y: 40)))

  let window = NSWindow(contentRect: CGRect(x: 0, y: 0, width: 300, height: 200), styleMask: [.titled],
                        backing: .buffered, defer: false)
  window.isReleasedWhenClosed = false
  defer { window.close() }
  let web = CardWebView(frame: CGRect(x: 0, y: 0, width: 300, height: 200), configuration: WKWebViewConfiguration())
  window.contentView = web
  var dragged = 0
  web.startDrag = { _ in dragged += 1 }
  web.dragRegions = regions
  // Window coordinates have their origin at the bottom left: y 190 is 10 from the top.
  web.mouseDown(with: mouseDown(at: CGPoint(x: 10, y: 190), in: window))
  #expect(dragged == 1)

  let host = DawnViewHost(wasm: Data(), flags: 0, recipients: [], testClock: nil, sendToCard: { _, _ in })
  let layer = host.view
  layer.frame = CGRect(x: 0, y: 0, width: 300, height: 200)
  window.contentView = layer
  layer.startDrag = { _ in dragged += 1 }
  layer.dragRegions = regions


  layer.mouseDown(with: mouseDown(at: CGPoint(x: 10, y: 190), in: window))
  #expect(dragged == 2)
  layer.mouseDown(with: mouseDown(at: CGPoint(x: 10, y: 20), in: window))
  #expect(dragged == 2)
}

/// ⌘V in a dawn view with text input active arrives as committed text; with
/// no text input it is not delivered.
@MainActor @Test func pasteReachesADawnViewAsText() {
  let host = DawnViewHost(wasm: Data(), flags: 0, recipients: [], testClock: nil, sendToCard: { _, _ in })
  let pasteboard = NSPasteboard(name: NSPasteboard.Name("tsugumi-test-\(UUID())"))
  defer { pasteboard.releaseGlobally() }
  pasteboard.clearContents()
  pasteboard.setString("貼り付け", forType: .string)
  host.view.pasteSource = pasteboard
  var texts: [String] = []
  host.dispatched = { if case .text(let text) = $0 { texts.append(text) } }
  host.view.paste(nil)
  #expect(texts.isEmpty)
  host.textArea = CGRect(x: 0, y: 0, width: 100, height: 20)
  host.view.paste(nil)
  #expect(texts == ["貼り付け"])
}

/// The isolated frame of an HTML view may write the clipboard and read
/// gamepads, and its tsugumi object has notify and requestSize.
@MainActor @Test func htmlViewFramesAllowClipboardWritesAndGamepads() async throws {
  NSApplication.shared.setActivationPolicy(.prohibited)
  var asked: [CardViewRequest] = []
  let host = HTMLViewHost(request: { asked.append($0); return true })
  defer { host.close() }
  try await host.mount("""
    <!doctype html><body><div data-tsugumi-drag style="position:fixed;left:0;top:0;width:120px;height:30px"></div>
    <script>
    tsugumi.notify({ title: 'Done', body: 'loss 0.25', sound: 'dekita' })
      .then(() => tsugumi.requestSize(640, 480))
    </script></body>
    """)
  let allow = try await host.web.callAsyncJavaScript("return document.querySelector('iframe').allow",
                                                     arguments: [:], contentWorld: .page)
  #expect(allow as? String == "clipboard-write *; gamepad *")
  for _ in 0..<200 where asked.count < 3 { try await Task.sleep(for: .milliseconds(20)) }
  #expect(asked.contains(.notify(title: "Done", body: "loss 0.25", sound: "dekita")))
  #expect(asked.contains(.size(width: 640, height: 480)))
  #expect(asked.contains(.dragRegions([CGRect(x: 0, y: 0, width: 120, height: 30)])))
}
