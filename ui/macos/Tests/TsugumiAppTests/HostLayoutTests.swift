import SwiftUI
import Testing
@testable import TsugumiApp
import TsugumiRPC

@MainActor struct HostLayoutTests {
  @Test func longMarkdownKeepsItsLinesAndRendersAtTheDisplayResolution() throws {
    let note = JSONValue.object([("text", .string("## 比較\n\n" + String(repeating: "Markdown の長い付箋 $v^2$ です。", count: 12)))])
    let size = StickyNoteView.size(note)
    #expect(size.width == 240 && size.height > 120)
    // Match output pixel dimensions while changing the canvas zoom. The body
    // should have the same line breaks and sharp glyphs as a native 4x render.
    func pixels(_ zoom: CGFloat) throws -> [UInt8] {
      let view = StickyNoteView(note: note, onResize: { _ in })
        .place(at: .zero, size: size, zoom: zoom)
        .frame(width: size.width * zoom, height: size.height * zoom)
        .environment(\.colorScheme, .light)
      let renderer = ImageRenderer(content: view)
      renderer.scale = 4 / zoom
      let image = try #require(renderer.cgImage)
      let w = image.width, h = image.height
      var data = [UInt8](repeating: 255, count: w * h)
      try data.withUnsafeMutableBytes { bytes in
        let ctx = try #require(CGContext(data: bytes.baseAddress, width: w, height: h,
          bitsPerComponent: 8, bytesPerRow: w, space: CGColorSpaceCreateDeviceGray(), bitmapInfo: CGImageAlphaInfo.none.rawValue))
        ctx.setFillColor(gray: 1, alpha: 1)
        ctx.fill(CGRect(x: 0, y: 0, width: w, height: h))
        ctx.draw(image, in: CGRect(x: 0, y: 0, width: w, height: h))
      }
      // Fractional frame sizes may leave one extra pixel at the right edge.
      let innerWidth = Int(size.width * 4) - 80
      return (40..<(Int(size.height * 4) - 40)).flatMap { row in
        let i = row * w + 40
        return data[i..<(i + innerWidth)]
      }
    }
    let reference = try pixels(1)
    let ink = reference.filter { $0 < 128 }.count
    #expect(ink > 1000)
    for zoom in [0.31, 0.52, 2.0, 4.0] {
      let actual = try pixels(zoom)
      let changed = zip(reference, actual).filter { abs(Int($0) - Int($1)) > 32 }.count
      #expect(changed < ink / 10, "zoom \(zoom), changed \(changed) pixels out of \(ink) ink pixels")
    }
  }

  @Test func camerasAreCheckedBeforeSavingAndAfterLoading() throws {
    let valid = ClientViewState.Camera(scope: [], x: 1.5, y: -2, zoom: 1.25)
    let bad = [0.0, .nan].map { ClientViewState.Camera(scope: [], x: 0, y: 0, zoom: $0) }
    let view = ClientViewState(scope: [], cameras: [valid] + bad, selectedCards: [["a"]])
    let decoded = try #require(ClientViewState(bytes: view.bytes()))
    let saved = try #require(decoded.cameras.first)
    #expect(decoded.cameras.count == 1 && saved.x == valid.x && saved.y == valid.y && saved.zoom == valid.zoom)
    #expect(!ClientViewState.Camera(scope: [], x: .infinity, y: 0, zoom: 1).valid)
  }

  @Test func savedPortOrderIgnoresStaleAndDuplicateNames() {
    let data = [PortData(name: "a"), PortData(name: "b"), PortData(name: "new")]
    #expect(orderedPorts(data, saved: ["gone", "b", "b", "a"]).map(\.name) == ["b", "a", "new"])
  }
}
