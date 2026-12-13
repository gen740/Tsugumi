import AppKit
import Carbon.HIToolbox
import Foundation
import Metal
import Observation
import SwiftUI
import Testing
import WebKit
@testable import TsugumiApp
@testable import TsugumiViewPresentation

private func opening(_ id: UUID = UUID(), type: CardViewType = .html) -> CardViewOpening {
  CardViewOpening(id: id, card: ["plot"], name: "chart", type: type, mode: .panel, width: 0, height: 0)
}

@Test func pendingDataKeepsItsOrder() {
  var box = CardViewOutbox()
  box.put(.data(Data([1])))
  box.put(.data(Data([2])))
  box.put(.data(Data([3])))
  #expect(box.take()?.0 == .data(Data([1])))
  #expect(box.pending == [.data(Data([2])), .data(Data([3]))])
}

@MainActor @Test func sameNameSessionsKeepIndependentQueuesUntilTheirCardClosesThem() {
  let presentation = CardViewPresentation()
  let first = opening(), second = opening()
  var credits: [Int] = []
  for view in [first, second] {
    presentation.open(view, files: CardViewFiles { _, _ in
      try await Task.sleep(for: .seconds(300))
      throw CardViewFileError.unavailable
    }, send: { _, _ in })
  }

  presentation.receive(first.id, bytes: Data([1])) { credits.append(1) }
  presentation.receive(second.id, bytes: Data([2])) { credits.append(2) }
  presentation.receive(first.id, bytes: Data([3])) { credits.append(3) }
  #expect(credits.isEmpty)

  #expect(presentation.sessionClosed(first.id)?.id == first.id)
  #expect(presentation.sessionClosed(first.id) == nil)
  #expect(credits == [1, 3])
  #expect(presentation.openings.map(\.id) == [second.id])
  presentation.receive(first.id, bytes: Data([4])) { credits.append(4) }
  #expect(presentation.closeAll().map(\.id) == [second.id])
  #expect(presentation.isEmpty)
  #expect(credits == [1, 3, 4, 2])
}

// Only a Card ends a session: the close button of a view the Card opened as a
// window minimizes it, and the session stays open in this UI.
@MainActor @Test func aCardViewWindowsCloseButtonKeepsTheSession() throws {
  NSApplication.shared.setActivationPolicy(.prohibited)
  let presentation = CardViewPresentation()
  let view = CardViewOpening(id: UUID(), card: ["plot"], name: UUID().uuidString, type: .html,
                             mode: .window, width: 320, height: 200)
  presentation.open(view, files: .unavailable, send: { _, _ in })
  defer { presentation.closeAll() }
  let window = try #require(presentation.window(of: view.id))
  window.performClose(nil)
  #expect(presentation.openings.map(\.id) == [view.id])
  #expect(presentation.window(of: view.id) === window)
  #expect(window.contentView != nil)
}

@MainActor @Test func viewFilesAreReadPageByPageWithinTheLimit() async throws {
  let id = UUID()
  var asked: [UInt64] = []
  let files = CardViewFiles { session, offset in
    #expect(session == id)
    asked.append(offset)
    return offset == 0 ? CardViewFilePage(bytes: Data("<p>".utf8), eof: false, nextOffset: 3)
      : CardViewFilePage(bytes: Data("x</p>".utf8), eof: true, nextOffset: nil)
  }
  #expect(try await files.read(session: id) == Data("<p>x</p>".utf8))
  #expect(asked == [0, 3])
  let stuck = CardViewFiles { _, _ in CardViewFilePage(bytes: Data(), eof: false, nextOffset: 0) }
  await #expect(throws: CardViewFileError.self) { try await stuck.read(session: id) }
  let huge = CardViewFiles { _, _ in CardViewFilePage(bytes: Data(count: CardViewFiles.limit + 1), eof: true, nextOffset: nil) }
  await #expect(throws: CardViewFileError.self) { try await huge.read(session: id) }
  await #expect(throws: CardViewFileError.self) { try await CardViewFiles.unavailable.read(session: id) }
}

/// Watches the view's own document from an isolated world, so the test sees
/// what the view received without giving the view any channel back.
@MainActor @Observable private final class Probe: NSObject, WKScriptMessageHandler {
  var log: [String] = []
  var sent: [(String, Data)] = []
  static let world = WKContentWorld.world(name: "tsugumi-test-probe")

  func install(_ configuration: WKWebViewConfiguration) {
    let script = """
      if (location.href === 'about:srcdoc') {
        const report = () => window.webkit.messageHandlers.probe.postMessage(document.body.dataset.log || '[]')
        new MutationObserver(report).observe(document.body, { attributes: true, attributeFilter: ['data-log'] })
        report()
      }
      """
    configuration.userContentController.addUserScript(WKUserScript(
      source: script, injectionTime: .atDocumentEnd, forMainFrameOnly: false, in: Self.world))
    configuration.userContentController.add(self, contentWorld: Self.world, name: "probe")
  }

  func userContentController(_ controller: WKUserContentController, didReceive message: WKScriptMessage) {
    guard let text = message.body as? String, let data = text.data(using: .utf8),
          let entries = try? JSONSerialization.jsonObject(with: data) as? [String] else { return }
    log = entries
  }
}

private func viewDocument(_ out: Outside) -> String {
  """
  <!doctype html><html><head><link rel="stylesheet" href="\(out.address("sheet.css"))"></head><body>
  <img src="\(out.address("tag.png"))">
  <script>
  const log = []
  const note = entry => { log.push(entry); document.body.dataset.log = JSON.stringify(log) }
  note('ready')
  tsugumi.onmessage = bytes => note('data:' + Array.from(bytes).join(','))
  tsugumi.send(new Uint8Array([0, 255]), '*').then(() => note('send-ok'))
  tsugumi.send(new Uint8Array([8]), 'screens/a')
  tsugumi.send(new Uint8Array([9]), 'unregistered').catch(() => note('send-rejected'))
  fetch('\(out.address("fetch"))').catch(() => {})
  new Image().src = '\(out.address("image"))'
  try { new WebSocket('ws://127.0.0.1:\(out.port)/socket') } catch {}
  try { navigator.sendBeacon('\(out.address("beacon"))') } catch {}
  try { window.open('\(out.address("popup"))') } catch {}
  setTimeout(() => { try { location.href = '\(out.address("leave"))' } catch {} }, 20)
  </script></body></html>
  """
}

@MainActor @Test func htmlMessagesUseOrderedBytesAndCardPathsWithoutNetworkAccess() async throws {
  NSApplication.shared.setActivationPolicy(.prohibited)
  let out = try Outside()
  defer { out.stop() }
  let probe = Probe()
  let host = HTMLViewHost(configure: { probe.install($0) }, sendToCard: { to, bytes in
    if to == "unregistered" { throw CardViewFileError.unavailable }
    probe.sent.append((to, bytes))
  })
  defer { host.close() }
  host.web.frame = CGRect(x: 0, y: 0, width: 400, height: 300)
  #expect(host.web.configuration.websiteDataStore.isPersistent == false)

  host.send(.data(Data([0, 255, 0, 10])))
  try await host.mount(viewDocument(out))
  host.send(.data(Data([9])))
  try await waitForModel("the view exchanged messages") { probe.log.contains("data:9") && probe.log.contains("send-rejected") && probe.sent.count == 2 }
  #expect(probe.log.filter { $0 == "ready" || $0.hasPrefix("data:") } == ["ready", "data:0,255,0,10", "data:9"])
  #expect(probe.log.contains("send-ok"))
  #expect(probe.sent[0].0 == "*")
  #expect(probe.sent[0].1 == Data([0, 255]))
  #expect(probe.sent[1].0 == "screens/a")
  #expect(probe.sent[1].1 == Data([8]))

  let closedLog = probe.log
  host.close()
  host.send(.data(Data([2])))
  try await Task.sleep(for: .milliseconds(300))
  #expect(probe.log == closedLog)
  #expect(out.requests.isEmpty)
}

@MainActor @Test func runPicturePreservesChartLinesInAnHTMLPanel() async throws {
  NSApplication.shared.setActivationPolicy(.prohibited)
  let probe = Probe()
  let host = HTMLViewHost(sendToCard: { to, bytes in probe.sent.append((to, bytes)) })
  let window = NSWindow(contentRect: CGRect(x: 0, y: 0, width: 400, height: 260),
                        styleMask: [.borderless], backing: .buffered, defer: false)
  window.contentView = host.web
  defer { host.close(); window.orderOut(nil) }
  // Like the SDK image view, show SVG in an img sized to the panel.
  // Chart lines should stay distinct when the saved panel is opened at full resolution.
  try await host.mount("""
    <style>*{margin:0}img{display:block;width:100vw;height:100vh;object-fit:contain}</style><img><script>
    const bars = Array.from({length: 5}, (_, i) => `M${80+40*i} 80h6v840h-6z`).join(' ')
    const svg = `<svg width="1600" height="1040" xmlns="http://www.w3.org/2000/svg">
    <rect width="1600" height="1040" fill="white"/><path d="${bars}"/>
    <text x="80" y="980" font-size="40">Energy (keV)</text></svg>`
    const img = document.querySelector('img')
    img.onload = () => tsugumi.send(new Uint8Array([1]), '*')
    img.src = URL.createObjectURL(new Blob([svg], {type:'image/svg+xml'}))
    </script>
    """)
  try await waitForModel("the panel image loaded", timeout: .seconds(10)) { !probe.sent.isEmpty }
  let png = try await host.snapshot(forRunPicture: true)
  let bitmap = try #require(NSBitmapImageRep(data: png))
  #expect(bitmap.pixelsWide == 1600)
  #expect(bitmap.pixelsHigh == 1040)
  for x in stride(from: 83, through: 243, by: 40) {
    let line = try #require(bitmap.colorAt(x: x, y: 520)?.usingColorSpace(.deviceRGB))
    let gap = try #require(bitmap.colorAt(x: x + 20, y: 520)?.usingColorSpace(.deviceRGB))
    #expect(gap.redComponent - line.redComponent > 0.4)
  }
}

@MainActor @Test func workflowSnapshotIncludesAnHTMLCanvasInABackgroundWindow() async throws {
  NSApplication.shared.setActivationPolicy(.prohibited)
  let probe = Probe()
  let host = HTMLViewHost(sendToCard: { to, bytes in probe.sent.append((to, bytes)) })
  let window = NSWindow(contentRect: CGRect(x: 0, y: 0, width: 400, height: 260),
                        styleMask: [.borderless], backing: .buffered, defer: false)
  window.contentView = host.web
  defer { host.close(); window.orderOut(nil) }
  // The SDK charts coalesce messages and draw on the next animation frame.
  try await host.mount("""
    <style>*{margin:0}</style><canvas width="400" height="260"></canvas><script>
    tsugumi.onmessage = () => {
      requestAnimationFrame(() => {
        const ctx = document.querySelector('canvas').getContext('2d')
        ctx.fillStyle = 'blue'
        ctx.fillRect(0, 0, 400, 260)
      })
      tsugumi.send(new Uint8Array([1]), '*')
    }
    </script>
    """)
  host.send(.data(Data([1])))
  try await waitForModel("the chart received data", timeout: .seconds(10)) { !probe.sent.isEmpty }
  let png = try await host.snapshot()
  let bitmap = try #require(NSBitmapImageRep(data: png))
  let pixel = try #require(bitmap.colorAt(x: bitmap.pixelsWide / 2, y: bitmap.pixelsHigh / 2)?.usingColorSpace(.deviceRGB))
  #expect(pixel.blueComponent - pixel.redComponent > 0.5)
}

@MainActor @Test func panelReadsDawnWasmBySession() async throws {
  let presentation = CardViewPresentation()
  let view = opening(type: .dawn)
  var requested = false
  let files = CardViewFiles { id, offset in
    #expect(id == view.id && offset == 0)
    requested = true
    throw CardViewFileError.unavailable
  }
  presentation.open(view, files: files, send: { _, _ in })
  defer { presentation.closeAll() }
  let deadline = ContinuousClock.now + .seconds(2)
  while !requested && ContinuousClock.now < deadline {
    try await Task.sleep(for: .milliseconds(10))
  }
  #expect(requested)
  #expect(presentation.hasPanels)
}

@MainActor @Test func detachingOnePanelKeepsItsSessionAndTheOtherPanel() throws {
  NSApplication.shared.setActivationPolicy(.prohibited)
  let presentation = CardViewPresentation()
  let markdown = CardViewOpening(id: UUID(), card: ["report"], name: UUID().uuidString,
                                 type: .html, mode: .panel, width: 400, height: 300)
  let dawn = opening(type: .dawn)
  for panel in [markdown, dawn] {
    presentation.open(panel, files: .unavailable, send: { _, _ in })
  }
  defer { presentation.closeAll() }
  #expect(presentation.panelOpenings.map(\.id) == [markdown.id, dawn.id])

  presentation.detachPanel(markdown.id)
  #expect(presentation.panelOpenings.map(\.id) == [dawn.id])
  #expect(Set(presentation.openings.map(\.id)) == [markdown.id, dawn.id])
  let window = try #require(NSApp.windows.first { $0.title == markdown.name })
  #expect(window.contentView != nil)

  presentation.detachPanel(markdown.id)
  #expect(NSApp.windows.filter { $0.title == markdown.name }.count == 1)
  #expect(presentation.sessionClosed(markdown.id)?.id == markdown.id)
  #expect(window.contentView == nil)
  #expect(presentation.panelOpenings.map(\.id) == [dawn.id])
}

private func onePixelPNG() throws -> Data {
  let bitmap = try #require(NSBitmapImageRep(bitmapDataPlanes: nil, pixelsWide: 1, pixelsHigh: 1, bitsPerSample: 8,
                                             samplesPerPixel: 4, hasAlpha: true, isPlanar: false,
                                             colorSpaceName: .deviceRGB, bytesPerRow: 0, bitsPerPixel: 0))
  return try #require(bitmap.representation(using: .png, properties: [:]))
}

@MainActor @Test func workflowSnapshotCompositesPanelPixelsAwayFromTheOrigin() async throws {
  let presentation = CardViewPresentation()
  defer { presentation.closeAll() }
  let panel = opening(type: .picture)
  let source = try #require(NSBitmapImageRep(bitmapDataPlanes: nil, pixelsWide: 16, pixelsHigh: 16, bitsPerSample: 8,
    samplesPerPixel: 3, hasAlpha: false, isPlanar: false, colorSpaceName: .deviceRGB, bytesPerRow: 0, bitsPerPixel: 0))
  let rgb = try #require(source.bitmapData)
  for y in 0..<source.pixelsHigh {
    for x in 0..<source.pixelsWide {
      let i = y * source.bytesPerRow + x * 3
      rgb[i] = 255
      rgb[i + 1] = 0
      rgb[i + 2] = 0
    }
  }
  presentation.showPicture(panel, png: try #require(source.representation(using: .png, properties: [:])), run: "r")
  let image = try await presentation.panelImage(panel.id)
  let rect = CGRect(x: -500, y: 3000, width: 160, height: 180)
  let png = try GraphCanvas.renderSnapshot(bounds: rect) { camera in
    CanvasCardPanel(presentation: presentation, opening: panel, size: rect.size, zoom: camera.zoom,
                    onPress: {}, onDrag: { _ in }, onRelease: { _ in }, snapshot: image)
      .position(camera.screen(CGPoint(x: rect.midX, y: rect.midY)))
  }
  let result = try #require(NSBitmapImageRep(data: png))
  let center = try #require(result.colorAt(x: result.pixelsWide / 2, y: result.pixelsHigh / 2)?.usingColorSpace(.deviceRGB))
  #expect(center.redComponent > 0.8 && center.greenComponent < 0.2)
}

@MainActor @Test func workflowSnapshotFitsSparseCanvas() throws {
  let rect = CGRect(x: -20000, y: -200, width: 50000, height: 400)
  let png = try GraphCanvas.renderSnapshot(bounds: rect) { camera in
    #expect(camera.screen(rect.origin).x > 0)
    #expect(camera.screen(CGPoint(x: rect.maxX, y: rect.maxY)).x < 2560)
    return Color.white
  }
  let result = try #require(NSBitmapImageRep(data: png))
  #expect(result.pixelsWide == 2560)
}

@MainActor @Test func zoomedCanvasPicturePreservesSourceDetail() throws {
  NSApplication.shared.setActivationPolicy(.prohibited)
  let presentation = CardViewPresentation()
  defer { presentation.closeAll() }
  let panel = opening(type: .picture)
  // Two-point stripes at the displayed size would blend in a 1x panel backing.
  let source = try #require(NSBitmapImageRep(bitmapDataPlanes: nil, pixelsWide: 600, pixelsHigh: 180,
    bitsPerSample: 8, samplesPerPixel: 3, hasAlpha: false, isPlanar: false,
    colorSpaceName: .deviceRGB, bytesPerRow: 0, bitsPerPixel: 0))
  let pixels = try #require(source.bitmapData)
  for y in 0..<source.pixelsHigh {
    for x in 0..<source.pixelsWide {
      let channel: UInt8 = (x / 2).isMultiple(of: 2) ? 0 : 255
      let start = y * source.bytesPerRow + x * 3
      for i in start..<(start + 3) { pixels[i] = channel }
    }
  }
  presentation.showPicture(panel, png: try #require(source.representation(using: .png, properties: [:])), run: "r")
  let canvas = NSHostingView(rootView: CanvasCardPanel(presentation: presentation, opening: panel,
    size: CGSize(width: 200, height: 80), zoom: 3, onPress: {}, onDrag: { _ in }, onRelease: { _ in }))
  let window = NSWindow(contentRect: CGRect(x: 0, y: 0, width: 600, height: 240),
                        styleMask: [.borderless], backing: .buffered, defer: false)
  window.contentView = canvas
  canvas.layoutSubtreeIfNeeded()
  window.displayIfNeeded()
  let image = try #require(canvas.bitmapImageRepForCachingDisplay(in: canvas.bounds))
  canvas.cacheDisplay(in: canvas.bounds, to: image)
  let scale = Double(image.pixelsWide) / 600
  func brightness(_ x: Int) throws -> CGFloat {
    try #require(image.colorAt(x: Int((Double(x) + 0.5) * scale), y: image.pixelsHigh / 2)?
      .usingColorSpace(.deviceRGB)).redComponent
  }
  let light = try brightness(302), dark = try brightness(300)
  #expect(light - dark > 0.65)
}

@MainActor @Test(arguments: [false, true])
func doubleClickOpensCanvasPictureInAWindow(clickTitle: Bool) throws {
  NSApplication.shared.setActivationPolicy(.prohibited)
  let presentation = CardViewPresentation()
  let panel = opening(type: .picture)
  presentation.showPicture(panel, png: try onePixelPNG(), run: "run-1")
  defer { presentation.closeAll() }

  let canvas = NSHostingView(rootView:
    CanvasCardPanel(presentation: presentation, opening: panel, size: CGSize(width: 400, height: 280), zoom: 0.65, onPress: {}, onDrag: { _ in }, onRelease: { _ in })
      .frame(width: 400, height: 280))
  let window = NSWindow(contentRect: CGRect(x: 0, y: 0, width: 400, height: 280),
                        styleMask: [.borderless], backing: .buffered, defer: false)
  window.contentView = canvas
  window.displayIfNeeded()
  canvas.layoutSubtreeIfNeeded()
  // Window coordinates start at the bottom. The scaled title is 13 points tall.
  let point = CGPoint(x: 200, y: clickTitle ? 224.5 : 140)
  let parent = try #require(canvas.superview)
  for count in 1...2 {
    let target = try #require(canvas.hitTest(parent.convert(point, from: nil)))
    for type in [NSEvent.EventType.leftMouseDown, .leftMouseUp] {
      let event = try #require(NSEvent.mouseEvent(with: type, location: point, modifierFlags: [],
        timestamp: 0, windowNumber: window.windowNumber, context: nil, eventNumber: count, clickCount: count, pressure: 1))
      if type == .leftMouseDown { target.mouseDown(with: event) } else { target.mouseUp(with: event) }
    }
    if count == 1 { #expect(presentation.window(of: panel.id) == nil) }
  }
  let detached = try #require(presentation.window(of: panel.id))
  #expect(presentation.panelOpenings.isEmpty)
  #expect(presentation.isPicture(panel.id))
  detached.performClose(nil)
  #expect(presentation.panelOpenings.map(\.id) == [panel.id])
}

@MainActor @Test func aRunsPicturesStandInTheirViewsPlacesUntilALiveViewReplacesThem() async throws {
  NSApplication.shared.setActivationPolicy(.prohibited)
  let presentation = CardViewPresentation()
  defer { presentation.closeAll() }
  let png = try onePixelPNG()
  let panel = opening(type: .picture)
  let window = CardViewOpening(id: UUID(), card: ["plot"], name: UUID().uuidString, type: .picture,
                               mode: .window, width: 320, height: 200)
  presentation.showPicture(panel, png: png, run: "run-1")
  presentation.showPicture(window, png: png, run: "run-1")
  // A picture is in the view's place but is no live view.
  #expect(presentation.panelOpenings.map(\.id) == [panel.id])
  #expect(presentation.isPicture(panel.id) && presentation.isPicture(window.id))
  #expect(presentation.openings.isEmpty)
  #expect(presentation.window(of: window.id) != nil)
  await #expect(throws: (any Error).self) { _ = try await presentation.snapshot(session: panel.id) }

  // A new run that opens the same view replaces its picture with the live view.
  let live = opening(type: .html)
  presentation.open(live, files: .unavailable, send: { _, _ in })
  #expect(!presentation.isPicture(panel.id))
  #expect(presentation.panelOpenings.map(\.id) == [live.id])
  #expect(presentation.openings.map(\.id) == [live.id])

  // Deleting the run's pictures takes the rest away; closing all reports only live views.
  presentation.removePictures { $0 == "run-1" }
  #expect(presentation.window(of: window.id) == nil)
  #expect(presentation.closeAll().map(\.id) == [live.id])
}

@MainActor @Test func aViewThatCannotBeCapturedAtRunEndGoesAway() async {
  let presentation = CardViewPresentation()
  let view = opening(type: .html)
  presentation.open(view, files: .unavailable, send: { _, _ in })
  // The html page never loaded, so there is nothing to capture.
  #expect(await presentation.freeze(view.id, run: "run-1") == nil)
  #expect(presentation.openings.isEmpty && !presentation.isPicture(view.id))
  #expect(presentation.panelOpenings.isEmpty)
}

// A small Wasm module with one page of memory and the required view exports.
private func testDawnModule(_ imports: [(String, String, UInt8)]) -> [UInt8] {
  func section(_ id: UInt8, _ data: [UInt8]) -> [UInt8] {
    // The size as unsigned LEB128.
    var size: [UInt8] = [], rest = data.count
    repeat {
      size.append(UInt8(rest & 0x7f) | (rest > 0x7f ? 0x80 : 0))
      rest >>= 7
    } while rest > 0
    return [id] + size + data
  }
  func name(_ text: String) -> [UInt8] { [UInt8(text.utf8.count)] + Array(text.utf8) }
  let parameters: [[UInt8]] = [
    [],
    [0x7f, 0x7f, 0x7f, 0x7f, 0x7f, 0x7d],
    [0x7f, 0x7f, 0x7d, 0x7e],
    [0x7f, 0x7e],
    // The window requests: (i32 i32 i32), (i32) and (i32 i32), each -> i32.
    [0x7f, 0x7f, 0x7f],
    [0x7f],
    [0x7f, 0x7f],
  ]
  let types: [UInt8] = [UInt8(parameters.count)] + parameters.flatMap { [0x60, UInt8($0.count)] + $0 + [1, 0x7f] }

  var bytes: [UInt8] = [0, 0x61, 0x73, 0x6d, 1, 0, 0, 0]
  bytes += section(1, types)
  if !imports.isEmpty {
    bytes += section(2, [UInt8(imports.count)] + imports.flatMap { name($0.0) + name($0.1) + [0, $0.2] })
  }
  bytes += section(3, [4, 0, 1, 2, 3])
  bytes += section(5, [1, 0, 1])
  var exports: [UInt8] = [5] + name("memory") + [2, 0]
  for (index, member) in ["abi", "start", "resize", "draw"].enumerated() {
    exports += name("tsugumi_view_" + member) + [0, UInt8(index + imports.count)]
  }
  bytes += section(7, exports)
  bytes += section(10, [4] + Array(repeating: [4, 0, 0x41, 0, 0x0b], count: 4).flatMap { $0 })
  return bytes
}

@MainActor @Test func dawnModuleChecksAllowedImportsWithoutAGPU() throws {
  #expect(dawnModuleError(testDawnModule([])) == nil)
  let diagnostic = try #require(dawnModuleError(testDawnModule([("env", "x", 0)])))
  #expect(diagnostic.contains("env"))
  // notify, drag_regions, request_size and copy are in the view ABI.
  #expect(dawnModuleError(testDawnModule([("tsugumi", "tsugumi_view_notify", 4),
                                  ("tsugumi", "tsugumi_view_drag_regions", 6),
                                  ("tsugumi", "tsugumi_view_request_size", 6),
                                  ("tsugumi", "tsugumi_view_copy", 5)])) == nil)
  #expect(dawnModuleError(testDawnModule([("tsugumi", "tsugumi_view_notify", 3)]))?.contains("tsugumi_view_notify") == true)
  #expect(dawnModuleError(testDawnModule([("tsugumi", "tsugumi_view_paste", 5)])) != nil)
}

@MainActor @Test(.enabled(if: MTLCreateSystemDefaultDevice() != nil))
func runPictureRendersTheWasmViewAtHigherDensity() async throws {
  let host = DawnViewHost(wasm: Data(testDawnModule([])), flags: 0, recipients: [], testClock: DawnTestClock(), sendToCard: { _, _ in })
  let window = NSWindow(contentRect: CGRect(x: 0, y: 0, width: 400, height: 260),
                        styleMask: [.borderless], backing: .buffered, defer: false)
  window.contentView = host.view
  defer { host.close(); window.orderOut(nil) }
  let png = try await host.snapshot(forRunPicture: true)
  let bitmap = try #require(NSBitmapImageRep(data: png))
  #expect(bitmap.pixelsWide == 1600 && bitmap.pixelsHigh == 1040)
  let original = try await host.snapshot()
  let native = try #require(NSBitmapImageRep(data: original))
  #expect(CGFloat(native.pixelsWide) == 400 * window.backingScaleFactor)
  #expect(CGFloat(native.pixelsHigh) == 260 * window.backingScaleFactor)
}

@Test func dawnMapsPhysicalKeysToUSBHID() {
  #expect(DawnKeys.usage(UInt16(kVK_ANSI_A)) == 0x04)
  #expect(DawnKeys.usage(UInt16(kVK_Return)) == 0x28)
  #expect(DawnKeys.usage(UInt16(kVK_LeftArrow)) == 0x50)
  #expect(DawnKeys.usage(UInt16(kVK_RightShift)) == 0xe5)
  #expect(DawnKeys.usage(UInt16(kVK_ANSI_KeypadEnter)) == 0x58)
  #expect(DawnKeys.usage(.max) == nil)
}

@Test func dawnTakesPointerButtonsFromTheEvent() {
  let b = DawnPointer.buttons
  #expect(b(.leftMouseDown, 0, 0) == 1)
  #expect(b(.rightMouseDown, 1, 1) == 3)
  #expect(b(.otherMouseDown, 2, 0) == 4)
  #expect(b(.otherMouseDown, 3, 0) == 0, "buttons past middle have no bit")
  #expect(b(.leftMouseUp, 0, 3) == 2)
  #expect(b(.rightMouseUp, 1, 2) == 0)
  #expect(b(.otherMouseUp, 2, 5) == 1)
  // A drag holds its button even when the press was not seen (a first click elsewhere).
  #expect(b(.leftMouseDragged, 0, 0) == 1)
  #expect(b(.rightMouseDragged, 1, 1) == 3)
  #expect(b(.mouseMoved, 0, 7) == 0, "a plain move holds no button")
  #expect(b(.scrollWheel, 0, 2) == 2)
  #expect(b(.mouseExited, 0, 1) == 1)
}

@MainActor @Test func uiScriptKeysReachDawnUsages() {
  let usage = { (name: String) in UIScript.keyCodes[name].flatMap { DawnKeys.usage($0) } }
  #expect(usage("p") == 0x13)
  #expect(usage("a") == 0x04 && usage("z") == 0x1d)
  #expect(usage("1") == 0x1e && usage("0") == 0x27)
  #expect(usage("space") == 0x2c && usage("return") == 0x28 && usage("escape") == 0x29)
  #expect(usage("left") == 0x50 && usage("right") == 0x4f && usage("up") == 0x52 && usage("down") == 0x51)
  #expect(UIScript.keyCodes["f13"] == nil)
}

@Test func cardViewLinkEndsFollowTheCardAndThePanel() {
  let id = UUID()
  let card = CGRect(x: 0, y: 0, width: 200, height: 100)
  let panel = CGRect(x: 400, y: 20, width: 300, height: 200)
  let link = CardViewLink(panel: id, card: "plot", cardRect: card, panelRect: panel)
  // Across, on the facing edges, in the middle of the stretch they share.
  #expect(link.horizontal)
  #expect(link.a == CGPoint(x: 200, y: 60))
  #expect(link.b == CGPoint(x: 400, y: 60))

  // The Card moves down: both ends follow to the middle of what they now share.
  let moved = CardViewLink(panel: id, card: "plot", cardRect: card.offsetBy(dx: 0, dy: 80), panelRect: panel)
  #expect(moved.a == CGPoint(x: 200, y: 130))
  #expect(moved.b == CGPoint(x: 400, y: 130))

  // The panel moves below the Card: the link runs down between them.
  let below = CardViewLink(panel: id, card: "plot", cardRect: card,
                           panelRect: CGRect(x: 50, y: 300, width: 300, height: 200))
  #expect(!below.horizontal)
  #expect(below.a == CGPoint(x: 125, y: 100))
  #expect(below.b == CGPoint(x: 125, y: 300))
}

@MainActor @Test func cardViewLinksGoAwayWithTheirPanels() {
  NSApplication.shared.setActivationPolicy(.prohibited)
  let presentation = CardViewPresentation()
  // One panel per view, however often the Card is called: one link each.
  let chart = opening(), table = opening()
  let elsewhere = CardViewOpening(id: UUID(), card: ["outer", "inner"], name: "log", type: .html,
                                  mode: .panel, width: 0, height: 0)
  for view in [chart, table, elsewhere] {
    presentation.open(view, files: .unavailable, send: { _, _ in })
  }
  defer { presentation.closeAll() }
  let rects = [chart.id: CGRect(x: 300, y: 0, width: 200, height: 100),
               table.id: CGRect(x: 300, y: 200, width: 200, height: 100),
               elsewhere.id: CGRect(x: -300, y: 0, width: 200, height: 100)]
  var folded: Set<UUID> = []
  func links() -> [CardViewLink] {
    let shown = CardViewPanelPlacer.shown(presentation.panelOpenings, folded: folded)
    return CardViewLink.links(shown.map { (id: $0.id, card: key($0.card), rect: rects[$0.id]!) }) {
      $0 == "plot" ? CGRect(x: 0, y: 0, width: 200, height: 100) : nil
    }
  }
  // Only a Card on this canvas gets a line.
  #expect(links().map(\.panel) == [chart.id, table.id])
  #expect(links().allSatisfy { $0.card == "plot" })

  folded.insert(chart.id)
  #expect(links().map(\.panel) == [table.id])
  presentation.detachPanel(table.id)
  #expect(links().isEmpty)
  folded.remove(chart.id)
  #expect(links().map(\.panel) == [chart.id])
}

// Folding hides a panel and its line; it stays open, keeps its place and
// still takes the Card's data. Unfolding brings it back where it was, or
// beside its Card when it never had a place.
@MainActor @Test func foldingAPanelHidesItAndUnfoldingRestoresIt() async throws {
  NSApplication.shared.setActivationPolicy(.prohibited)
  let presentation = CardViewPresentation()
  let placed = CardViewOpening(id: UUID(), card: ["collect"], name: "markdown", type: .html,
                               mode: .panel, width: 0, height: 0)
  let never = CardViewOpening(id: UUID(), card: ["collect"], name: "plot", type: .html,
                              mode: .panel, width: 0, height: 0)
  // The view's file arrives only when the test lets it: until then its data waits for it.
  var release: CheckedContinuation<Void, Never>?
  let files = CardViewFiles { _, _ in
    await withCheckedContinuation { release = $0 }
    return CardViewFilePage(bytes: Data("<p>ok</p>".utf8), eof: true, nextOffset: nil)
  }
  presentation.open(placed, files: files, send: { _, _ in })
  presentation.open(never, files: .unavailable, send: { _, _ in })
  defer { release?.resume(); presentation.closeAll() }
  let card = CGRect(x: 0, y: 0, width: 200, height: 100)
  let none = CardViewPanelPlacer.Obstacles(rects: [card], wires: [])
  var folded: Set<UUID> = []
  func place(_ placements: [UUID: CanvasCardViewPlacement]) -> [UUID: CanvasCardViewPlacement] {
    CardViewPanelPlacer.placeNew(CardViewPanelPlacer.shown(presentation.panelOpenings, folded: folded),
                                 in: "", placements: CardViewPanelPlacer.kept(placements, for: presentation.panelOpenings),
                                 cardRect: { $0 == "collect" ? card : nil }, obstacles: none)
  }
  func links(_ placements: [UUID: CanvasCardViewPlacement]) -> [UUID] {
    let shown = CardViewPanelPlacer.shown(presentation.panelOpenings, folded: folded)
    return CardViewLink.links(shown.compactMap { o in placements[o.id].map { (id: o.id, card: key(o.card), rect: $0.rect) } }) {
      $0 == "collect" ? card : nil
    }.map(\.panel)
  }

  folded = [never.id]
  var placements = place([:])
  placements[placed.id]?.rect.origin = CGPoint(x: 900, y: -400)
  let moved = try #require(placements[placed.id]?.rect)
  #expect(placements[never.id] == nil, "a folded panel is not placed")

  folded.insert(placed.id)
  placements = place(placements)
  #expect(links(placements).isEmpty, "folded: no panel and no line")
  #expect(placements[placed.id]?.rect == moved, "its place is kept")
  #expect(Set(presentation.openings.map(\.id)) == [placed.id, never.id], "folding closes nothing")

  // A folded view still takes the Card's data: it is queued for the view, not dropped.
  var delivered = false
  presentation.receive(placed.id, bytes: Data("next".utf8)) { delivered = true }
  #expect(!delivered)
  var dropped = false
  presentation.receive(UUID(), bytes: Data("x".utf8)) { dropped = true }
  #expect(dropped, "data for a view that is not open is completed at once")

  folded = []
  placements = place(placements)
  #expect(placements[placed.id]?.rect == moved, "back where it was")
  let fresh = try #require(placements[never.id]?.rect)
  #expect(!fresh.intersects(card) && !fresh.intersects(moved), "beside its Card")
  #expect(Set(links(placements)) == [placed.id, never.id])
}

// A panel belongs to the canvas that shows its Card: a Card inside a Card in
// Card has its panel on the inner canvas, and on no other.
@MainActor @Test func cardViewPanelsGoOnTheCanvasOfTheirCard() {
  let inner = CardViewOpening(id: UUID(), card: ["outer", "inner", "collect"], name: "markdown", type: .html,
                              mode: .panel, width: 0, height: 0)
  let top = CardViewOpening(id: UUID(), card: ["report"], name: "markdown", type: .html,
                            mode: .panel, width: 0, height: 0)
  #expect(CardViewPanelPlacer.scope(of: inner.card) == "outer/inner")
  #expect(CardViewPanelPlacer.scope(of: top.card) == "")
  let card = CGRect(x: 0, y: 0, width: 200, height: 100)
  let cards: [CardKey: CGRect] = ["outer": card, "report": card.offsetBy(dx: 0, dy: 300),
                                  "outer/inner": card, "outer/inner/collect": card]
  let none = CardViewPanelPlacer.Obstacles(rects: [], wires: [])
  func place(_ scope: CardKey, _ placements: [UUID: CanvasCardViewPlacement] = [:]) -> [UUID: CanvasCardViewPlacement] {
    CardViewPanelPlacer.placeNew([inner, top], in: scope, placements: placements,
                                 cardRect: { cards[$0] }, obstacles: none)
  }
  let atTop = place("")
  #expect(Set(atTop.keys) == [top.id])
  let atOuter = place("outer", atTop)
  #expect(Set(atOuter.keys) == [top.id], "the outer canvas does not take the inner Card's panel")
  let atInner = place("outer/inner", atOuter)
  #expect(atInner[inner.id]?.scope == "outer/inner")
  #expect(atInner[top.id]?.scope == "")
}

@MainActor @Test func aNewCardViewPanelCoversNeitherItsCardNorAnotherPanel() throws {
  let card = CGRect(x: 0, y: 0, width: 200, height: 100)
  let a = CardViewOpening(id: UUID(), card: ["s", "collect"], name: "markdown", type: .html,
                          mode: .panel, width: 0, height: 0)
  let b = CardViewOpening(id: UUID(), card: ["s", "collect"], name: "plot", type: .html,
                          mode: .panel, width: 900, height: 700)
  // Another Card to its right, and a wire leaving it downward.
  let other = CGRect(x: 300, y: -40, width: 200, height: 160)
  var wire = Path()
  wire.move(to: CGPoint(x: 100, y: 100))
  wire.addLine(to: CGPoint(x: 100, y: 700))
  let obstacles = CardViewPanelPlacer.Obstacles(rects: [card, other], wires: [wire])
  let placed = CardViewPanelPlacer.placeNew([a, b], in: "s", placements: [:],
                                            cardRect: { $0 == "s/collect" ? card : nil }, obstacles: obstacles)
  let ra = try #require(placed[a.id]?.rect), rb = try #require(placed[b.id]?.rect)
  // A modest size, also when the Card asks for more.
  #expect(ra.size == CGSize(width: 400, height: 280))
  #expect(rb.size == CGSize(width: 480, height: 360))
  for r in [ra, rb] {
    #expect(!r.intersects(card) && !r.intersects(other) && !obstacles.blocks(r))
    // Next to its Card, with room for the line.
    let gap = max(r.minX - card.maxX, card.minX - r.maxX, r.minY - card.maxY, card.minY - r.maxY)
    #expect(gap >= CardViewPanelPlacer.cardGap && gap < 200)
  }
  #expect(!ra.intersects(rb))
}

// Closing the window of a detached panel docks it back: the same session is a
// panel on its Card's canvas again, beside its Card, with its line; nothing is closed.
@MainActor @Test func closingADetachedPanelsWindowDocksItBesideItsCard() throws {
  NSApplication.shared.setActivationPolicy(.prohibited)
  let presentation = CardViewPresentation()
  let view = CardViewOpening(id: UUID(), card: ["outer", "collect"], name: UUID().uuidString, type: .html,
                             mode: .panel, width: 0, height: 0)
  presentation.open(view, files: .unavailable, send: { _, _ in })
  defer { presentation.closeAll() }
  let card = CGRect(x: 0, y: 0, width: 200, height: 100)
  let none = CardViewPanelPlacer.Obstacles(rects: [card], wires: [])
  func place(_ placements: [UUID: CanvasCardViewPlacement]) -> [UUID: CanvasCardViewPlacement] {
    CardViewPanelPlacer.placeNew(presentation.panelOpenings, in: "outer",
                                 placements: CardViewPanelPlacer.kept(placements, for: presentation.panelOpenings),
                                 cardRect: { $0 == "outer/collect" ? card : nil }, obstacles: none)
  }
  var placements = place([:])
  placements[view.id]?.rect.origin = CGPoint(x: 2000, y: 2000)

  presentation.detachPanel(view.id)
  placements = place(placements)
  #expect(placements.isEmpty, "a panel shown in a window is not on the canvas")
  let window = try #require(NSApp.windows.first { $0.title == view.name })
  window.close()

  #expect(presentation.panelOpenings.map(\.id) == [view.id])
  #expect(presentation.openings.map(\.id) == [view.id], "the session stays open")
  #expect(window.contentView == nil)
  placements = place(placements)
  let rect = try #require(placements[view.id]?.rect)
  #expect(placements[view.id]?.scope == "outer")
  #expect(!rect.intersects(card) && abs(rect.minX - card.maxX) < 200, "beside its Card again")
  let links = CardViewLink.links([(id: view.id, card: key(view.card), rect: rect)]) { $0 == "outer/collect" ? card : nil }
  #expect(links.map(\.panel) == [view.id])

  #expect(NSApp.windows.filter { $0.title == view.name && $0.isVisible }.isEmpty)
}

@MainActor @Test func aMovedCardViewPanelKeepsItsPlace() {
  let view = CardViewOpening(id: UUID(), card: ["collect"], name: "markdown", type: .html,
                             mode: .panel, width: 0, height: 0)
  let moved = CGRect(x: -900, y: 800, width: 520, height: 300)
  let placed = CardViewPanelPlacer.placeNew(
    [view], in: "", placements: [view.id: CanvasCardViewPlacement(scope: "", rect: moved)],
    cardRect: { _ in CGRect(x: 0, y: 0, width: 200, height: 100) },
    obstacles: CardViewPanelPlacer.Obstacles(rects: [], wires: []))
  #expect(placed[view.id]?.rect == moved)
}

@MainActor @Test func arrangeGroupsScatteredViewsBesideTheirCards() throws {
  func panel(_ card: String, _ name: String) -> CardViewOpening {
    CardViewOpening(id: UUID(), card: [card], name: name, type: .html, mode: .panel, width: 0, height: 0)
  }
  let views = ["image", "markdown", "plotly", "points", "table"].map { panel("a", $0) }
  let other = panel("b", "image"), folded = panel("a", "hidden")
  let a = CGRect(x: 0, y: 0, width: 240, height: 80)
  let b = a.offsetBy(dx: 0, dy: 1500)
  let note = a.offsetBy(dx: 320, dy: 0)
  let openings = views + [other]
  var previous: [UUID: CanvasCardViewPlacement] = [:]
  for (i, view) in (openings + [folded]).enumerated() {
    previous[view.id] = .init(scope: "", rect: CGRect(x: -4000, y: i * 500, width: 300 + i * 20, height: 200 + i * 5))
  }
  func arrange(_ panels: [CardViewOpening], _ placements: [UUID: CanvasCardViewPlacement]) -> [UUID: CanvasCardViewPlacement] {
    CardViewPanelPlacer.placeNew(panels, in: "", placements: placements, cardRect: { $0 == "a" ? a : b },
                                 obstacles: .init(rects: [a, b, note], wires: []), afterArrange: true)
  }
  let placed = arrange(openings, previous)
  let rects = try openings.map { try #require(placed[$0.id]?.rect) }
  #expect(rects[0].minY == rects[2].minY && rects[3].minY == rects[4].minY)
  #expect(rects[0].minX == rects[3].minX && rects[1].minX == rects[4].minX)
  #expect(rects[5].minX == b.maxX + CardViewPanelPlacer.cardGap && rects[5].minY == b.minY)
  #expect(placed[folded.id]?.rect == previous[folded.id]?.rect)
  let repeated = arrange(openings.reversed(), placed)
  for (i, view) in openings.enumerated() {
    #expect(rects[i].size == previous[view.id]?.rect.size && rects[i] != previous[view.id]?.rect)
    #expect(!([a, b, note] + rects.prefix(i)).contains { $0.intersects(rects[i]) })
    #expect(repeated[view.id]?.rect == rects[i])
  }
}
