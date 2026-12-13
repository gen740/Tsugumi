import AppKit
import Observation
import SwiftUI

public enum CardViewMode: UInt32 {
  case panel, window, fullscreen
}

/// Run pictures can be opened in a window after their renderer has closed.
enum RunPicture {
  /// Pixels per logical point. Bound the additional render work and keep
  /// even a noisy RGBA panel below the 12 MiB run-picture transport limit.
  static func scale(for size: CGSize) -> CGFloat {
    guard size.width > 0, size.height > 0 else { return 1 }
    return min(4, 2048 / max(size.width, size.height), sqrt(2_500_000 / (size.width * size.height)))
  }
}

/// What renders a view: html and dawn as Tsugumi.Data.ViewType names them;
/// picture, a run's recorded picture of a view, which nothing renders live.
public enum CardViewType: String, Sendable {
  case html, dawn, picture
}

public struct CardViewOpening: Identifiable {
  public let id: UUID
  public let card: [String]
  public let name: String
  public let type: CardViewType
  public let mode: CardViewMode
  public let width: UInt32
  public let height: UInt32
  public let flags: UInt32
  /// WINDOW with the PLACE flag: fractions 0..1 of the visible area.
  public let x: Float
  public let y: Float

  public static let hideCursor: UInt32 = 1 << 0
  public static let lockPointer: UInt32 = 1 << 1
  public static let undecorated: UInt32 = 1 << 2
  public static let place: UInt32 = 1 << 3

  public init(id: UUID, card: [String], name: String, type: CardViewType, mode: CardViewMode,
              width: UInt32, height: UInt32, flags: UInt32 = 0, x: Float = 0, y: Float = 0) {
    self.id = id
    self.card = card
    self.name = name
    self.type = type
    self.mode = mode
    self.width = width
    self.height = height
    self.flags = flags
    self.x = x
    self.y = y
  }

  /// A WINDOW the Card opened without a title bar or frame.
  var undecorated: Bool { mode == .window && flags & Self.undecorated != 0 }
  /// A WINDOW the Card placed.
  var placed: Bool { mode == .window && flags & Self.place != 0 }
}

public enum CardViewInput: Sendable {
  case pointer(kind: UInt32, x: Float, y: Float, buttons: UInt32, wheelX: Float, wheelY: Float, modifiers: UInt32)
  case key(kind: UInt32, code: UInt32, modifiers: UInt32)
  case text(String)
  case gamepad(pad: UInt32, kind: UInt32, buttons: UInt32, lx: Float, ly: Float, rx: Float, ry: Float, lt: Float, rt: Float)
}

/// What a view host passes on to its view, in the order the core sent it.
enum CardViewMessage: Equatable {
  /// Opaque bytes the Card sent to this view.
  case data(Data)
}

/// Messages waiting for a view that is still busy with an earlier one.
struct CardViewOutbox {
  private var deliveries: [(CardViewMessage, () -> Void)] = []
  var pending: [CardViewMessage] { deliveries.map { $0.0 } }

  mutating func put(_ message: CardViewMessage, complete: @escaping () -> Void = {}) {
    deliveries.append((message, complete))
  }

  mutating func take() -> (CardViewMessage, () -> Void)? {
    deliveries.isEmpty ? nil : deliveries.removeFirst()
  }

  mutating func discard() {
    let pending = deliveries
    deliveries.removeAll()
    for (_, complete) in pending { complete() }
  }

}

public struct CardViewFilePage {
  let bytes: Data
  let eof: Bool
  let nextOffset: UInt64?

  public init(bytes: Data, eof: Bool, nextOffset: UInt64?) {
    self.bytes = bytes
    self.eof = eof
    self.nextOffset = nextOffset
  }
}

public struct CardViewFiles {
  static let limit = 32 * 1024 * 1024
  let page: @MainActor (_ session: UUID, _ offset: UInt64) async throws -> CardViewFilePage

  public init(page: @escaping @MainActor (UUID, UInt64) async throws -> CardViewFilePage) {
    self.page = page
  }

  @MainActor func read(session: UUID) async throws -> Data {
    var data = Data(), offset: UInt64 = 0
    while true {
      try Task.checkCancellation()
      let page = try await page(session, offset)
      guard data.count + page.bytes.count <= Self.limit else { throw CardViewFileError.tooLarge }
      data.append(page.bytes)
      if page.eof { return data }
      guard let next = page.nextOffset, next > offset else { throw CardViewFileError.malformed }
      offset = next
    }
  }

  public static let unavailable = CardViewFiles { _, _ in throw CardViewFileError.unavailable }
}

enum CardViewFileError: LocalizedError {
  case unavailable, tooLarge, malformed, notText

  var errorDescription: String? {
    switch self {
    case .unavailable: String(localized: "この接続では表示のファイルを読めません")
    case .tooLarge: String(localized: "表示のファイルが 32 MiB を超えています")
    case .malformed: String(localized: "表示のファイルを読めません")
    case .notText: String(localized: "HTML 表示のファイルが UTF-8 ではありません")
    }
  }
}

/// Holds the renderer and its queued messages while this UI shows one session.
@MainActor @Observable final class OpenCardView {
  let opening: CardViewOpening
  var html: HTMLViewHost?
  var dawn: DawnViewHost?
  var error: String?
  /// The view's last state once its run ended. It is no longer live.
  var picture: NSImage?
  /// The run whose views this picture shows.
  @ObservationIgnored var pictureRun: String?
  /// The picture came from the run's record rather than from this UI's view.
  @ObservationIgnored var recorded = false
  @ObservationIgnored var recipients: Set<String> = []
  @ObservationIgnored private var outbox = CardViewOutbox()
  @ObservationIgnored private var load: Task<Void, Never>?
  @ObservationIgnored var window: NSWindow?
  @ObservationIgnored var windowDelegate: CardViewWindowDelegate?
  @ObservationIgnored private var hosting: NSView?
  private var closed = false

  var content: NSView {
    if let hosting { return hosting }
    let view = NSHostingView(rootView: CardViewContent(view: self))
    hosting = view
    return view
  }

  /// A picture of a run's view, shown in the view's place.
  init(_ opening: CardViewOpening, picture: NSImage, run: String?) {
    self.opening = opening
    self.picture = picture
    pictureRun = run
    recorded = true
    closed = true
  }

  /// Where the view's own drag regions are; the host view hit-tests them.
  var dragRegions: DragRegions {
    get { dawn?.view.dragRegions ?? html?.dragRegions ?? DragRegions() }
    set {
      dawn?.view.dragRegions = newValue
      html?.dragRegions = newValue
    }
  }
  @ObservationIgnored var budget = NotificationBudget()

  init(_ opening: CardViewOpening, files: CardViewFiles,
       testClock: DawnTestClock?,
       send: @escaping @MainActor (String, Data) async throws -> Void,
       request: @escaping @MainActor (CardViewRequest) -> Bool = { _ in false }) {
    self.opening = opening
    load = Task { [weak self] in
      do {
        let file = try await files.read(session: opening.id)
        try Task.checkCancellation()
        guard let self else { return }
        if opening.type == .dawn {
          dawn = DawnViewHost(wasm: file, flags: opening.flags, recipients: recipients,
                              testClock: testClock, windowed: opening.mode == .window,
                              sendToCard: send, request: request)
        } else {
          guard let source = String(data: file, encoding: .utf8) else { throw CardViewFileError.notText }
          let host = HTMLViewHost(sendToCard: send, request: request)
          while let (message, complete) = outbox.take() { host.send(message, complete: complete) }
          html = host
          try await host.mount(source)
        }
        while let (message, complete) = outbox.take() {
          receive(message, complete: complete)
        }
      } catch {
        guard let self, !Task.isCancelled else { return }
        self.error = error.localizedDescription
        html?.close()
        outbox.discard()
      }
    }
  }

  func receive(_ message: CardViewMessage, complete: @escaping () -> Void) {
    if closed || error != nil { complete() }
    else if let dawn { dawn.send(message, complete: complete) }
    else if let html { html.send(message, complete: complete) }
    else { outbox.put(message, complete: complete) }
  }

  var live: Bool { picture == nil && !closed }

  /// The run ended: the renderer stops and the picture takes its place.
  func freeze(_ image: NSImage, run: String?) {
    stopRendering()
    html = nil
    dawn = nil
    error = nil
    picture = image
    pictureRun = run
  }

  private func stopRendering() {
    closed = true
    load?.cancel()
    load = nil
    html?.close()
    dawn?.close()
    outbox.discard()
  }

  func tearDown() {
    stopRendering()
    window?.delegate = nil
    window?.contentView = nil
    window = nil
    windowDelegate = nil
    hosting?.removeFromSuperview()
    hosting = nil
  }
}

private struct CardViewPicture: View {
  let image: NSImage
  let name: String

  var body: some View {
    Image(nsImage: image)
      .resizable()
      .interpolation(.high)
      .aspectRatio(contentMode: .fit)
      .frame(maxWidth: .infinity, maxHeight: .infinity)
      .accessibilityLabel(Text("\(name) の実行終了時の画像"))
      .help("実行終了時の画像")
  }
}

@MainActor private struct CardViewContent: View {
  weak var view: OpenCardView?

  var body: some View {
    if let view {
      VStack(spacing: 0) {
        if let picture = view.picture {
          CardViewPicture(image: picture, name: view.opening.name)
        } else if let dawn = view.dawn {
          DawnViewRepresentable(host: dawn)
            .frame(maxWidth: .infinity, maxHeight: .infinity)
            .overlay {
              if dawn.waiting {
                ZStack {
                  Color.black.opacity(0.4)
                  VStack(spacing: 12) {
                    Text("ビューの応答を待っています")
                    Button("停止") { dawn.stop() }
                  }
                  .padding(20)
                  .background(.regularMaterial, in: RoundedRectangle(cornerRadius: 10))
                }
              }
            }
        } else if let html = view.html {
          HTMLViewRepresentable(host: html).frame(maxWidth: .infinity, maxHeight: .infinity)
        } else if view.error == nil {
          ProgressView().frame(maxWidth: .infinity, maxHeight: .infinity)
        }
        if let error = view.error ?? view.html?.error ?? view.dawn?.error {
          Text(verbatim: error).foregroundStyle(.red).textSelection(.enabled).padding(8)
        }
      }
    }
  }
}

private struct HTMLViewRepresentable: NSViewRepresentable {
  let host: HTMLViewHost
  func makeNSView(context: Context) -> NSView { host.web }
  func updateNSView(_ view: NSView, context: Context) {}
}

/// A view's window never ends its session. Its close button docks a detached
/// panel, or minimizes a view the Card opened as a window (leaving full screen
/// first).
@MainActor final class CardViewWindowDelegate: NSObject, NSWindowDelegate {
  let minimizes: Bool
  let willClose: () -> Void
  init(minimizes: Bool, willClose: @escaping () -> Void = {}) {
    self.minimizes = minimizes
    self.willClose = willClose
  }
  func windowShouldClose(_ window: NSWindow) -> Bool {
    guard minimizes else { return true }
    if window.styleMask.contains(.fullScreen) { window.toggleFullScreen(nil) } else { window.miniaturize(nil) }
    return false
  }
  func windowWillClose(_ notification: Notification) { willClose() }
}

@MainActor final class DawnTestClock {
  private(set) var milliseconds: UInt64 = 0
  var seconds: Double { Double(milliseconds) / 1000 }

  func advance(by delta: UInt64) -> Bool {
    let next = milliseconds.addingReportingOverflow(delta)
    // Keep millisecond increments representable in Double seconds.
    guard !next.overflow, next.partialValue <= 1 << 52 else { return false }
    milliseconds = next.partialValue
    return true
  }
}

/// Routes each display to the renderer for that session. Route lifetime lives in the project.
/// Only a Card ends a session: this UI shows a view until the core reports it closed or this
/// UI lets go of the project.
@MainActor @Observable public final class CardViewPresentation {
  private var views: [UUID: OpenCardView] = [:]
  private var panelIDs: [UUID] = []
  @ObservationIgnored private var packedMainWindow: NSWindow?
  private let packedTitle: String?
  private let testClock: DawnTestClock?

  public init(packedTitle: String? = nil, debugClock: Bool = false) {
    self.packedTitle = packedTitle
    self.testClock = debugClock ? DawnTestClock() : nil
  }

  /// Posts a view's notification (title, body, sound); false when it cannot.
  @ObservationIgnored public var notify: ((CardViewOpening, String, String, String) -> Bool)?
  /// The visible area views are placed in: the screen of the project window.
  @ObservationIgnored public var visibleArea: () -> CGRect? = { NSScreen.main?.visibleFrame }
  /// Where `tsugumi_view_copy` writes.
  @ObservationIgnored public var pasteboard: NSPasteboard = .general

  /// A view's request of its window. True when done (or queued).
  func handle(_ request: CardViewRequest, from id: UUID) -> Bool {
    guard let view = views[id], view.live else { return false }
    switch request {
    case .notify(let title, let body, let sound):
      guard view.opening.type == .dawn || view.budget.allow() else { return false }
      return notify?(view.opening, title, body, sound) ?? false
    case .dragRegions(let rects):
      view.dragRegions = DragRegions(rects: Array(rects.prefix(DragRegions.maxCount)))
      return true
    case .size(let width, let height):
      return requestSize(id, width: width, height: height)
    case .copy(let text):
      pasteboard.clearContents()
      return pasteboard.setString(text, forType: .string)
    }
  }

  /// Resizes a WINDOW's content, clamped to the visible area, top left kept.
  /// The view hears the size chosen through its ordinary resize.
  @discardableResult
  public func requestSize(_ id: UUID, width: CGFloat, height: CGFloat) -> Bool {
    guard let view = views[id], view.opening.mode == .window, width > 0, height > 0,
          let window = view.window, !window.styleMask.contains(.fullScreen) else { return false }
    let visible = window.screen?.visibleFrame ?? visibleArea() ?? window.frame
    let content = window.contentRect(forFrameRect: window.frame)
    let chrome = CGSize(width: window.frame.width - content.width, height: window.frame.height - content.height)
    let frame = ViewPlacement.resized(window.frame, content: CGSize(width: width, height: height),
                                      chrome: chrome, in: visible)
    window.setFrame(frame, display: true)
    return true
  }

  /// Brings a view forward: its window, or the panel beside its Card.
  public func show(_ id: UUID) {
    guard let window = views[id]?.window else { return }
    if window.isMiniaturized { window.deminiaturize(nil) }
    NSApp.activate()
    window.makeKeyAndOrderFront(nil)
  }

  public var hasPanels: Bool { !panelIDs.isEmpty }
  /// Panels in their places, pictures of ended views included.
  public var panelOpenings: [CardViewOpening] { panels.map(\.opening) }
  public var isEmpty: Bool { views.isEmpty }
  /// The live views this UI presents.
  public var openings: [CardViewOpening] { views.values.filter(\.live).map(\.opening) }
  /// The sessions shown as pictures of a run's views.
  public var pictures: [CardViewOpening] { views.values.filter { $0.picture != nil }.map(\.opening) }
  public func isPicture(_ id: UUID) -> Bool { views[id]?.picture != nil }

  /// A still for composition without mounting the same native view twice.
  public func panelImage(_ id: UUID) async throws -> NSImage {
    if let picture = views[id]?.picture { return picture }
    let png = try await snapshot(session: id)
    guard let image = NSImage(data: png) else { throw DawnViewError.snapshotFailed }
    return image
  }

  public func open(_ opening: CardViewOpening, files: CardViewFiles,
                   send: @escaping @MainActor (String, Data) async throws -> Void) {
    guard views[opening.id] == nil else { return }
    // A new run's live view replaces the picture of the same view.
    for picture in views.values where picture.picture != nil
      && picture.opening.card == opening.card && picture.opening.name == opening.name {
      sessionClosed(picture.opening.id)
    }
    let id = opening.id
    let view = OpenCardView(opening, files: files, testClock: testClock, send: send) { [weak self] request in
      self?.handle(request, from: id) ?? false
    }
    views[opening.id] = view
    switch opening.mode {
    case .panel:
      panelIDs.append(opening.id)
      if let packedTitle, packedMainWindow == nil { openPackedMainWindow(title: packedTitle) }
    case .window, .fullscreen:
      showWindow(view, fullscreen: opening.mode == .fullscreen)
    }
  }

  public func setRecipient(_ card: String, registered: Bool, session: UUID) {
    guard let view = views[session] else { return }
    if registered { view.recipients.insert(card) }
    else { view.recipients.remove(card) }
    view.dawn?.setRecipient(card, registered: registered)
  }

  public func receive(_ session: UUID, bytes: Data, complete: @escaping () -> Void = {}) {
    guard let view = views[session] else { complete(); return }
    view.receive(.data(bytes), complete: complete)
  }

  public func sendInput(_ input: CardViewInput, session: UUID) async throws {
    guard let dawn = views[session]?.dawn else { throw DawnViewError.unavailable }
    try await dawn.sendInput(input)
  }

  public func audioRequested(session: UUID) -> Bool {
    views[session]?.dawn?.audioRequested == true
  }

  /// Advances Dawn presentation time and queues a frame for each open view.
  public func stepClock(milliseconds: UInt64) -> UInt64? {
    guard let testClock, testClock.advance(by: milliseconds) else { return nil }
    let at = testClock.seconds
    for view in views.values { view.dawn?.drawTestFrame(at: at) }
    return testClock.milliseconds
  }

  public func snapshot(session: UUID, forRunPicture: Bool = false) async throws -> Data {
    guard let view = views[session], view.live else { throw DawnViewError.unavailable }
    if let dawn = view.dawn { return try await dawn.snapshot(forRunPicture: forRunPicture) }
    if let html = view.html { return try await html.snapshot(forRunPicture: forRunPicture) }
    throw DawnViewError.unavailable
  }

  /// The session's run ended: take the view's picture and show it in the
  /// view's place, or let the view go when it cannot be captured. Returns the
  /// PNG.
  public func freeze(_ id: UUID, run: String?) async -> Data? {
    guard let view = views[id], view.live else { return nil }
    let png = try? await snapshot(session: id, forRunPicture: true)
    guard views[id] === view, view.live else { return nil }
    guard let png, let image = NSImage(data: png) else {
      sessionClosed(id)
      return nil
    }
    view.freeze(image, run: run)
    return png
  }

  /// Shows a recorded picture of a run's view in its place: a panel beside
  /// its Card, a window minimized. A live view of the same view keeps its place.
  public func showPicture(_ opening: CardViewOpening, png: Data, run: String) {
    guard views[opening.id] == nil,
          !views.values.contains(where: { $0.live && $0.opening.card == opening.card && $0.opening.name == opening.name }),
          let image = NSImage(data: png) else { return }
    let view = OpenCardView(opening, picture: image, run: run)
    views[opening.id] = view
    switch opening.mode {
    case .panel:
      panelIDs.append(opening.id)
    case .window, .fullscreen:
      showWindow(view, minimized: true)
    }
  }

  /// Removes the pictures that `remove` selects by their run.
  public func removePictures(where remove: (String?) -> Bool) {
    for view in Array(views.values) where view.picture != nil && remove(view.pictureRun) {
      sessionClosed(view.opening.id)
    }
  }

  /// A Card closed the session.
  @discardableResult
  public func sessionClosed(_ id: UUID) -> CardViewOpening? {
    guard let view = views.removeValue(forKey: id) else { return nil }
    panelIDs.removeAll { $0 == id }
    let window = view.window
    view.tearDown()
    window?.close()
    closeEmptyPackedWindow()
    return view.opening
  }

  /// This UI lets go of the project (its connection ended or its window closed).
  /// The sessions stay for the Cards and the other UIs.
  @discardableResult
  public func closeAll() -> [CardViewOpening] {
    let live = Set(openings.map(\.id))
    return Array(views.keys).compactMap { sessionClosed($0) }.filter { live.contains($0.id) }
  }

  private func showWindow(_ view: OpenCardView, fullscreen: Bool = false, minimized: Bool = false) {
    let opening = view.opening
    let width = opening.width == 0 ? 900 : CGFloat(opening.width)
    let height = opening.height == 0 ? 600 : CGFloat(opening.height)
    // A detached panel keeps its title bar: it docks back with the close button.
    let undecorated = opening.undecorated && !panelIDs.contains(opening.id)
    let window = CardViewWindow(content: CGRect(x: 0, y: 0, width: width, height: height),
                                undecorated: undecorated)
    window.isReleasedWhenClosed = false
    window.title = opening.name
    window.subtitle = opening.card.joined(separator: "/")
    window.collectionBehavior.insert(.fullScreenPrimary)
    view.content.removeFromSuperview()
    window.contentView = view.content
    window.setContentSize(NSSize(width: width, height: height))
    // A panel shown in a window goes back to being a panel; a view the Card opened as a window minimizes.
    let delegate = CardViewWindowDelegate(minimizes: opening.mode != .panel) { [weak self] in
      if opening.mode == .panel { self?.dock(opening.id) }
    }
    window.delegate = delegate
    view.windowDelegate = delegate
    view.window = window
    if opening.placed, let visible = visibleArea() {
      // The whole window, title bar included, is placed and kept inside.
      window.setFrame(ViewPlacement.frame(size: window.frame.size, x: opening.x, y: opening.y, in: visible),
                      display: false)
    } else {
      window.center()
    }
    if minimized { window.miniaturize(nil); return }
    if NSApp.isActive { window.makeKeyAndOrderFront(nil) }
    else { window.orderBack(nil) }
    if fullscreen { window.toggleFullScreen(nil) }
  }

  @ObservationIgnored private var packedWindowDelegate: CardViewWindowDelegate?
  private func openPackedMainWindow(title: String) {
    let window = NSWindow(contentRect: CGRect(x: 0, y: 0, width: 900, height: 600),
                          styleMask: [.titled, .closable, .miniaturizable, .resizable],
                          backing: .buffered, defer: false)
    window.isReleasedWhenClosed = false
    window.title = title
    window.contentView = NSHostingView(rootView: PackedCardViewPanels(presentation: self))
    // The packed app's panels live in this window; its close button minimizes it.
    let delegate = CardViewWindowDelegate(minimizes: true)
    window.delegate = delegate
    packedWindowDelegate = delegate
    packedMainWindow = window
    window.center()
    window.makeKeyAndOrderFront(nil)
  }

  private func closeEmptyPackedWindow() {
    guard panelIDs.isEmpty, let window = packedMainWindow else { return }
    packedMainWindow = nil
    window.delegate = nil
    packedWindowDelegate = nil
    window.contentView = nil
    window.close()
  }

  fileprivate var panels: [OpenCardView] { panelIDs.compactMap { views[$0] } }

  fileprivate func panel(_ id: UUID) -> OpenCardView? {
    guard panelIDs.contains(id) else { return nil }
    return views[id]
  }

  public func detachPanel(_ id: UUID) {
    guard let view = panel(id) else { return }
    panelIDs.removeAll { $0 == id }
    showWindow(view)
    closeEmptyPackedWindow()
  }

  /// The window a view is shown in, if any (scripted UI checks press its close button as a person would).
  public func window(of id: UUID) -> NSWindow? { views[id]?.window }

  /// A detached panel's window closed: the same session is a panel again.
  private func dock(_ id: UUID) {
    guard let view = views[id], view.window != nil, !panelIDs.contains(id) else { return }
    view.window?.delegate = nil
    view.window?.contentView = nil
    view.window = nil
    view.windowDelegate = nil
    panelIDs.append(id)
    if let packedTitle, packedMainWindow == nil { openPackedMainWindow(title: packedTitle) }
  }
}

/// One live panel's renderer, without controls: the caller supplies its title and frame.
public struct CardViewPanelContent: View {
  let presentation: CardViewPresentation
  let id: UUID

  public init(presentation: CardViewPresentation, id: UUID) {
    self.presentation = presentation
    self.id = id
  }

  public var body: some View {
    if let view = presentation.panel(id) {
      if let picture = view.picture {
        CardViewPicture(image: picture, name: view.opening.name)
      } else {
        PanelContent(view: view).id(id)
          .frame(maxWidth: .infinity, maxHeight: .infinity)
      }
    }
  }
}

private struct PanelButtons: View {
  let presentation: CardViewPresentation
  let id: UUID

  var body: some View {
    Button { presentation.detachPanel(id) } label: { Label("別ウインドウで開く", systemImage: "macwindow") }
      .labelStyle(.iconOnly)
      .help("別ウインドウで開く")
  }
}

private struct PackedCardViewPanels: View {
  let presentation: CardViewPresentation
  @State private var selected: UUID?

  var body: some View {
    let panels = presentation.panels
    let shown = panels.first { $0.opening.id == selected } ?? panels.first
    VStack(spacing: 0) {
      if let shown {
        HStack {
          Picker("表示の切り替え", selection: Binding(get: { shown.opening.id }, set: { selected = $0 })) {
            ForEach(panels, id: \.opening.id) { view in
              Text(verbatim: "\(view.opening.card.joined(separator: "/")) / \(view.opening.name)")
                .tag(view.opening.id)
            }
          }
          .labelsHidden()
          Spacer()
          PanelButtons(presentation: presentation, id: shown.opening.id)
        }
        .padding(8)
        ZStack {
          ForEach(panels, id: \.opening.id) { view in
            PanelContent(view: view)
              .opacity(view === shown ? 1 : 0)
              .allowsHitTesting(view === shown)
              .accessibilityHidden(view !== shown)
          }
        }
      }
    }
    .frame(maxWidth: .infinity, maxHeight: .infinity)
  }
}

private struct PanelContent: NSViewRepresentable {
  let view: OpenCardView

  func makeNSView(context: Context) -> NSView {
    let container = NSView()
    let content = view.content
    content.frame = container.bounds
    content.autoresizingMask = [.width, .height]
    container.addSubview(content)
    return container
  }

  func updateNSView(_ container: NSView, context: Context) {}
}
