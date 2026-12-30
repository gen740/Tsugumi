import AppKit
import Foundation
import SwiftUI
import Testing
import TsugumiTestSupport
@testable import TsugumiApp
import TsugumiAgentClient
import TsugumiLauncher
import TsugumiRPC

@Test func guideShowIsReadIntoButtons() {
  typealias Kind = Tsugumi_GuideScript_ActionKind
  let shown = GuideAction.show(host: [
    "highlight": " run ", "say": " CSV を作ります。 ", "choices": ["次へ", " ", "もっと詳しく", "a", "b", "c"],
    "open": " card:archive/copy ", "endTour": true,
    "actions": [["kind": Kind.run, "label": "実行する"],
                ["kind": Kind.openDemo, "demo": "live-stream", "label": ""],
                ["label": "unknown"],
                ["kind": Kind.openCard, "card": "summarize", "label": "設定"],
                ["kind": Kind.home, "label": "Home"]] as [[String: Any]],
  ])
  #expect(shown.highlight == "run")
  // Unknown kinds are dropped; at most three buttons; an empty label falls back to the kind.
  #expect(shown.actions.map(\.kind) == [.run, .openDemo, .openCard])
  #expect(shown.actions[1].demo == "live-stream" && shown.actions[1].label == "open_demo")
  #expect(shown.actions[2].card == "summarize")
  #expect(shown.say == "CSV を作ります。" && shown.choices == ["次へ", "もっと詳しく", "a", "b"])
  #expect(shown.endTour && shown.open == "card:archive/copy")
  #expect(GuideAction.show(host: [:]) == GuideShow())
}

@Test func theGuideOpensThePanelsByName() {
  #expect(GuideController.panel("logs") == .log && GuideController.panel("timeline") == .timeline)
  #expect(GuideController.panel("terminal") == .terminal)
  #expect(GuideController.panel("versions") == nil && GuideController.panel("card:summarize") == nil)
}

/// The tour's copy is recognised whichever spelling of its folder a window has.
@Test func theTourFolderIsTheSameThroughLinks() async throws {
  let directory = testTemporaryDirectory.appendingPathComponent("tsugumi-guide-\(UUID().uuidString)")
  defer { try? FileManager.default.removeItem(at: directory) }
  try FileManager.default.createDirectory(at: directory, withIntermediateDirectories: true)
  let target = directory.appendingPathComponent("target")
  let link = directory.appendingPathComponent("link")
  try FileManager.default.createDirectory(at: target, withIntermediateDirectories: true)
  try FileManager.default.createSymbolicLink(at: link, withDestinationURL: target)
  #expect(GuideController.same(link.path + "/", target))
  #expect(!GuideController.same(link.path + "-copy", target))
}

/// By a Card the bird goes with the Canvas, within limits; what is not on a
/// Canvas has no zoom and leaves it as it is. The web has the same limits
/// (ui/web/tests/perchScale.tsx).
@MainActor @Test func theBirdByACardGoesWithTheCanvas() {
  let full = GuideFlyer.birdScale
  #expect(GuideFlyer.perchScale(zoom: nil) == full)
  #expect(GuideFlyer.perchScale(zoom: 1) == full)
  #expect(GuideFlyer.perchScale(zoom: 2) == full)
  #expect(GuideFlyer.perchScale(zoom: 0.7) == full * 0.7)
  #expect(GuideFlyer.perchScale(zoom: 0.45) == full * 0.45)
  #expect(GuideFlyer.perchScale(zoom: 0.39) == full * 0.45)
  // The frame the bird flies in, at 39%: 90 x 64 is 40.5 x 28.8.
  #expect(abs(900 * GuideFlyer.perchScale(zoom: 0.39) - 40.5) < 0.001)
}

/// A Card on the real canvas tells the stage the canvas's zoom: without it the
/// bird would stand at its full size whatever the zoom.
@MainActor @Test(.hostService) func aCardOnTheCanvasTellsTheBirdItsZoom() async throws {
  let dir = testTemporaryDirectory.appendingPathComponent("guide-zoom-\(UUID().uuidString.prefix(8))")
  defer { try? FileManager.default.removeItem(at: dir) }
  try FileManager.default.createDirectory(at: dir, withIntermediateDirectories: true)
  let card = "start"
  let s = try offlineSession(dir, cards: [(card, fixtureCardJSON(.trigger))], layout: #"{"cards":{"start":{"x":100,"y":100}}}"#)
  s.cameras[key([])] = (x: 0, y: 0, zoom: 0.39)

  let guide = GuideController.shared
  guide.point(at: "card:\(card)")
  defer { guide.clearHighlight() }
  let stage = GuideStage()
  let view = NSHostingView(rootView: GraphCanvas(workspace: Workspace(), session: s, tab: WorkflowTab(scope: [])).environment(stage).environment(AppPreferences.shared))
  let window = NSWindow(contentRect: NSRect(x: 0, y: 0, width: 800, height: 600), styleMask: [.borderless], backing: .buffered, defer: true)
  window.contentView = view
  view.layoutSubtreeIfNeeded()
  try await waitForModel { stage.perch != nil }
  #expect(stage.perch?.id == "card:\(card)")
  #expect(stage.perch?.spot.zoom == 0.39)
  window.contentView = nil
}
