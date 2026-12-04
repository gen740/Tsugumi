import SwiftUI
import Testing
@testable import TsugumiApp
import TsugumiRPC

@MainActor struct HostLayoutTests {
  @Test func longMarkdownStaysInsideTheSavedNoteAtCanvasZoom() throws {
    let note = JSONValue.object([("text", .string(String(repeating: "長い付箋の本文です。", count: 160)))])
    for zoom in [0.75, 1.1, 2] {
      let view = Color.clear.overlay(alignment: .topLeading) {
        StickyNoteView(note: note, onResize: { _ in })
          .place(at: CGPoint(x: 20, y: 20), size: CGSize(width: 240, height: 120), zoom: zoom)
      }
      .frame(width: 540, height: 380)
      let bitmap = NSBitmapImageRep(cgImage: try #require(ImageRenderer(content: view).cgImage))
      let inside = try #require(bitmap.colorAt(x: 28, y: 38))
      let beyond = try #require(bitmap.colorAt(x: 28, y: Int(20 + 120 * zoom) + 5))
      #expect(inside.alphaComponent > 0)
      #expect(beyond.alphaComponent == 0)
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
