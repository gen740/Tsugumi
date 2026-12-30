import Foundation
import Testing
import SwiftUI
@testable import TsugumiApp
@testable import TsugumiRPC

@Suite struct PresenceTests {
@Test func toolCallsTellWhichCardTheAgentLooksAt() {
  #expect(PresenceEvents.look(tool: "project_file_read", arguments: #"{"path": "definitions/bands/src/main.py"}"#) == .visit(["bands"]))
  #expect(PresenceEvents.look(tool: "run", arguments: #"{"card": ["start"], "propagate": true}"#) == .run(["start"]))
  #expect(PresenceEvents.look(tool: "run_record", arguments: #"{"run_id": "r", "card": ["rgb"]}"#) == .visit(["rgb"]))
  // Not a Card's file, nor a tool that looks at one.
  #expect(PresenceEvents.look(tool: "project_file_read", arguments: #"{"path": "tsugumi.json"}"#) == nil)
  #expect(PresenceEvents.look(tool: "run", arguments: "not json") == nil)
  // A nested CardPath as sent by an MCP tool.
  #expect(PresenceEvents.look(tool: "run", arguments: #"{"base_rev": "3", "card": {"segments": ["start"]}}"#) == .run(["start"]))
  #expect(PresenceEvents.look(tool: "run_record", arguments: #"{"run_id": "r", "card": {"segments": ["collatz_cpp", "check"]}}"#) == .visit(["collatz_cpp", "check"]))
  #expect(PresenceEvents.look(tool: "log_range", arguments: #"{"run_id": "r", "card": {"segments": []}}"#) == nil)
}


@MainActor @Test func theLastWordsSayHowTheTurnEnded() {
  let t0 = Date(timeIntervalSinceReferenceDate: 1000)
  for (outcome, words) in [(AgentPresence.Outcome.done, "できました"), (.failed, "うまくいきませんでした"),
                           (.stopped, "止めました")] {
    let p = AgentPresence(animateWork: { true })
    p.turnStarted(now: t0)
    p.enqueue(.visit("load"), now: t0)
    p.turnEnded(outcome, now: t0.addingTimeInterval(0.5))
    let end = p.beats.last!.end
    #expect(p.line(at: end.addingTimeInterval(0.5))?.text == words)
  }
  // A tool with no canvas scene still shows its outcome.
  let q = AgentPresence(animateWork: { true })
  q.turnStarted(now: t0)
  q.turnEnded(now: t0.addingTimeInterval(2))
  #expect(q.line(at: t0.addingTimeInterval(2.5))?.text.isEmpty == false)
}

@Test func aSaveWritesOutDraftsUpstreamFirstAndThreadsTheirWires() {
  typealias C = PresenceEvents.Connection
  let wiring = [C(from: "start", fromPort: "out", to: "load", toPort: "start"),
                C(from: "load", fromPort: "events", to: "bands", toPort: "input")]
  let x = ["start": 0.0, "load": 200, "bands": 500]
  let w = PresenceEvents.written(
    upserted: ["bands", "load"], touchedSources: ["load"], existedBefore: ["start", "load", "bands"],
    typeBefore: ["start": "trigger", "load": "draft", "bands": "draft"],
    typeAfter: ["start": "trigger", "bands": "draft"],
    cards: ["start", "load", "bands"], connectionsBefore: wiring, connectionsAfter: wiring, order: { x[$0] ?? 0 })
  // load: a Draft that became code (written out); bands: still a Draft (only touched).
  #expect(w.cards.map(\.0) == ["load", "bands"])
  #expect(w.cards.map(\.reveal) == [true, false])
  // Existing wires are not newly connected by a source edit.
  #expect(w.wires.isEmpty)

  // A wire the save adds is threaded too; Cards in Card and unknown ids are left out.
  let added = C(from: "bands", fromPort: "images", to: "rgb", toPort: "input")
  let w2 = PresenceEvents.written(
    upserted: ["rgb", "inner"], touchedSources: [], existedBefore: ["rgb"], typeBefore: [:], typeAfter: [:],
    cards: ["bands", "rgb"], connectionsBefore: wiring, connectionsAfter: wiring + [added], order: { _ in 0 })
  #expect(w2.cards.map(\.0) == ["rgb"] && w2.cards.map(\.reveal) == [false])
  #expect(w2.wires == [added])
}




@MainActor @Test func theBirdFadesInAndAwayInsteadOfPopping() {
  let p = AgentPresence(animateWork: { true })
  let t0 = Date(timeIntervalSinceReferenceDate: 1000)
  let T = AgentPresence.Timing.self
  p.turnStarted(now: t0)
  p.enqueue(.visit("load"), now: t0)
  #expect(p.fade(at: t0).opacity == 0)
  #expect(p.fade(at: t0.addingTimeInterval(T.fadeIn)).opacity == 1)
  let end = t0.addingTimeInterval(T.fadeIn)
  p.turnEnded(now: end)
  // Still fully there, the done line said and then gone before the bird.
  #expect(p.fade(at: end).opacity == 1)
  #expect(p.line(at: end)?.text.isEmpty == false)
  #expect(p.line(at: end.addingTimeInterval((T.doneLine + T.linger) / 2)) == nil)
  // Fading and rising over the last moment of its stay.
  let mid = p.fade(at: end.addingTimeInterval(T.linger - T.fadeOut / 2))
  #expect(mid.opacity > 0 && mid.opacity < 1 && mid.lift > 0)
  #expect(p.fade(at: end.addingTimeInterval(T.linger)).opacity == 0)
  // The next turn brings it back the same way, not at once, and it thinks from then.
  let next = end.addingTimeInterval(T.linger + 5)
  p.turnStarted(now: next)
  #expect(p.fade(at: next).opacity == 0)
  #expect(p.line(at: next)?.since == next)
}

@MainActor @Test func oneSaveAnimatesTogetherAndRunSupersedesIt() {
  let p = AgentPresence(animateWork: { true })
  let t = Date(timeIntervalSinceReferenceDate: 1000)
  let wires = (0..<12).map { AgentPresence.Wire(from: "a", fromPort: "out", to: "b\($0)", toPort: "in") }
  p.turnStarted(now: t)
  p.saved(written: [("a", reveal: true), ("b", reveal: false)], wires: wires, now: t)
  #expect(p.beats.count == 1)
  let save = p.beats[0]
  let mid = save.start.addingTimeInterval(save.length / 2)
  for w in wires {
    guard case .drawing(let progress, let sag) = p.thread(w, at: mid) else { Issue.record("wire must draw"); return }
    #expect(abs(progress - 0.5) < 0.0001 && sag == 0)
  }
  #expect(abs((p.writing("a", at: mid)?.reveal ?? -1) - 0.5) < 0.0001)
  #expect((p.writing("b", at: mid)?.settle ?? 0) > 0.99)
  for w in wires { #expect(p.thread(w, at: save.start.addingTimeInterval(save.length)) == .plain) }
  p.enqueue(.run("start"), now: mid)
  #expect(p.current(at: mid)?.beat.beat == .run("start"))
  #expect(p.line(at: mid)?.text.isEmpty == false)
  #expect(p.writing("a", at: mid) == nil)
  for w in wires { #expect(p.thread(w, at: mid) == .plain) }
  // Every later event replaces playback, including another save and visits.
  for i in 0..<3 {
    p.saved(written: [("c\(i)", reveal: false)], wires: wires, now: mid)
    p.enqueue(.visit("v\(i)"), now: mid)
    #expect(p.beats.count <= 2)
    #expect(p.current(at: mid)?.beat.beat == .visit("v\(i)"))
    #expect(p.beats.allSatisfy { $0.start <= mid })
  }
}

@MainActor @Test func pausedWritingFrameCannotRestoreTheDraftAfterSaveEnds() throws {
  let p = AgentPresence(animateWork: { true })
  let start = Date(timeIntervalSinceReferenceDate: 1000)
  p.saved(written: [("observed_graphs", reveal: true)], wires: [], now: start)
  let save = try #require(p.beats.last)
  let frame = start.addingTimeInterval(save.length / 2)
  let reveal = try #require(p.writing("observed_graphs", at: start, frameDate: frame)?.reveal)
  #expect(abs(reveal - 0.5) < 0.0001)
  #expect(p.writing("observed_graphs", at: save.end, frameDate: frame) == nil)
}

@MainActor @Test func newerActivityFinishesSavedEffects() {
  let t = Date(timeIntervalSinceReferenceDate: 1000)
  let p = AgentPresence(animateWork: { true })
  p.turnStarted(now: t)
  p.saved(written: [("a", reveal: true)], wires: [], now: t)
  p.doing("checking", now: t.addingTimeInterval(0.05))
  #expect(p.writing("a", at: t.addingTimeInterval(0.05)) == nil)
  #expect(p.line(at: t.addingTimeInterval(0.05))?.text == "checking")
}

@MainActor @Test func presenceUsesTheLayoutCameraExactlyOnceEvenDuringFlight() {
  let t = Date(timeIntervalSinceReferenceDate: 1000)
  let p = AgentPresence(animateWork: { true })
  let cards = ["a": CGRect(x: 100, y: 150, width: 200, height: 100),
               "b": CGRect(x: 600, y: 350, width: 200, height: 100)]
  p.enqueue(.visit("a"), now: t)
  p.enqueue(.visit("b"), now: t.addingTimeInterval(1))
  for zoom in [0.25, 0.7, 1.0, 2.5] {
    let base = CanvasCamera(x: 40, y: 60, zoom: zoom)
    let geometry = PresenceGeometry(card: { cards[$0] }, wire: { _ in nil }, camera: base)
    let ch = Choreography(presence: p, g: geometry)
    for seconds in [1.0, 1.12, 1.3] {
      let pose = ch.pose(at: t.addingTimeInterval(seconds))!
      let before = geometry.screen(pose.center)
      var camera = base
      camera.x += 73; camera.y -= 39
      let host = CanvasPanHost<EmptyView>.Container()
      host.base = base; host.now = camera
      let d = host.shift
      let shown = CGPoint(x: before.x * d.scale + d.dx, y: before.y * d.scale + d.dy)
      #expect(abs(shown.x - before.x - 73) < 0.0001)
      #expect(abs(shown.y - before.y + 39) < 0.0001)
      #expect(abs(shown.x - camera.screen(pose.center).x) < 0.0001 && abs(shown.y - camera.screen(pose.center).y) < 0.0001)
      // Zoom/scroll, then a new layout pass (also used after a resize),
      // preserve the same world pose and agree with the Card transform.
      camera.zoom(to: zoom * 1.1, around: CGPoint(x: 320, y: 240))
      host.now = camera
      let shift = host.shift
      let zoomed = CGPoint(x: before.x * shift.scale + shift.dx, y: before.y * shift.scale + shift.dy)
      let expected = camera.screen(pose.center)
      #expect(abs(zoomed.x - expected.x) < 0.0001 && abs(zoomed.y - expected.y) < 0.0001)
      let relaid = PresenceGeometry(card: { cards[$0] }, wire: { _ in nil }, camera: camera)
      #expect(Choreography(presence: p, g: relaid).pose(at: t.addingTimeInterval(seconds))?.center == pose.center)
    }
  }
}

@MainActor @Test func anAcceptedRunStopsFlightsAndSavedEffectsAtOnce() {
  let t = Date(timeIntervalSinceReferenceDate: 1000)
  let p = AgentPresence(animateWork: { true })
  p.turnStarted(now: t)
  p.enqueue(.visit("a"), now: t)
  p.enqueue(.visit("b"), now: t.addingTimeInterval(1))
  let geometry = PresenceGeometry(card: { k in CGRect(x: k == "a" ? 0 : 500, y: 100, width: 200, height: 100) },
                                  wire: { _ in nil }, camera: CanvasCamera())
  let ch = Choreography(presence: p, g: geometry)
  let now = t.addingTimeInterval(1.1)
  #expect(ch.pose(at: now)?.mood == .flying)
  p.running(now: now)
  #expect(ch.pose(at: now)?.mood == .perched)
  #expect(ch.pose(at: now)?.center == ch.perch("b"))
  #expect(p.line(at: now)?.text.isEmpty == false)
}

@MainActor @Test func disablingSavedEffectsKeepsLatestWork() {
  let p = AgentPresence(animateWork: { false })
  let t = Date(timeIntervalSinceReferenceDate: 1000)
  let w = AgentPresence.Wire(from: "a", fromPort: "out", to: "b", toPort: "in")
  p.saved(written: [("a", reveal: true)], wires: [w], now: t)
  #expect(p.thread(w, at: t) == .plain)
  #expect(p.writing("a", at: t) == nil)
  #expect(p.current(at: t)?.beat.beat.card == "a")
}

}
