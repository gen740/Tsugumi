import Foundation
import Testing
import TsugumiRPC
import UserNotifications
@testable import TsugumiApp
import TsugumiTestSupport

/// A notification center that records what it is given.
@MainActor final class StubCheckpointCenter: CheckpointNotificationCenter {
  var status: UNAuthorizationStatus
  var grants: Bool
  var asked = 0
  var added: [UNNotificationRequest] = []
  /// What the system says instead of asking or posting.
  var refusal: Error?
  init(_ status: UNAuthorizationStatus, grants: Bool = true) {
    self.status = status
    self.grants = grants
  }
  func access() async -> CheckpointNotificationAccess { CheckpointNotificationAccess(status: status) }
  func requestAuthorization() async throws -> Bool {
    asked += 1
    if let refusal { throw refusal }
    status = grants ? .authorized : .denied
    return grants
  }
  func add(_ request: UNNotificationRequest) async throws {
    if let refusal { throw refusal }
    added.append(request)
  }
}

@MainActor private func notice(sound: String = "kirari") -> CheckpointNotice {
  CheckpointNotice(
    checkpoint: Checkpoint(run: "run", card: "train/done", invocation: 2, reachedAt: 1000, title: "学習の終わり",
                           body: "loss 0.25", sound: sound),
    project: URL(fileURLWithPath: "/tmp/proj"), projectName: "proj", cardName: "done")
}

/// The first checkpoint asks for permission the ordinary way; the notification
/// says the checkpoint's title, "project · Card" and the expanded body, with
/// the chosen preset sound, and leads back to the Card and run.
@MainActor @Test func aCheckpointPostsThroughTheNotificationCenter() async throws {
  let center = StubCheckpointCenter(.notDetermined)
  let notifier = CheckpointNotifier(center: center)
  var played: [String] = []
  notifier.play = { sound, _ in played.append(sound) }
  notifier.soundForPreset = { _ in .default }
  #expect(await notifier.post(notice()))
  #expect(center.asked == 1)
  let request = try #require(center.added.first)
  #expect(request.content.title == "学習の終わり")
  #expect(request.content.subtitle == "proj · done")
  #expect(request.content.body == "loss 0.25")
  #expect(request.content.sound != nil)
  #expect(played.isEmpty)  // the notification plays a preset itself
  let target = try #require(CheckpointTarget(userInfo: request.content.userInfo))
  #expect(target == CheckpointTarget(project: URL(fileURLWithPath: "/tmp/proj"), card: "train/done", run: "run", invocation: 2))

  // Asked once: the second checkpoint is posted without asking again.
  #expect(await notifier.post(notice()))
  #expect(center.asked == 1 && center.added.count == 2)
}

/// A project's sound file is played by the app (the system plays sounds only
/// from the bundle or the Library); "none" plays nothing.
@MainActor @Test func projectSoundsArePlayedByTheApp() async throws {
  let center = StubCheckpointCenter(.authorized)
  let notifier = CheckpointNotifier(center: center)
  var played: [String] = []
  notifier.play = { sound, _ in played.append(sound) }
  #expect(await notifier.post(notice(sound: "sounds/bell.wav")))
  #expect(center.added.first?.content.sound == nil)
  #expect(await notifier.post(notice(sound: "")))
  #expect(center.added.last?.content.sound == nil)
  #expect(played == ["sounds/bell.wav"])
}

/// Without permission nothing is posted (system settings are the person's),
/// but the sound still says a checkpoint was reached.
@MainActor @Test func withoutPermissionOnlyTheSoundPlays() async {
  for center in [StubCheckpointCenter(.denied), StubCheckpointCenter(.notDetermined, grants: false)] {
    let notifier = CheckpointNotifier(center: center)
    var played: [String] = []
    notifier.play = { sound, _ in played.append(sound) }
    #expect(await notifier.post(notice()) == false)
    #expect(center.added.isEmpty)
    #expect(played == ["kirari"])
    // The checkpoint's settings say notifications are off.
    #expect(notifier.permission == .off)
  }
}

/// When the system refuses to ask (UNError.notificationsNotAllowed), the
/// sound still plays and the reason is kept for the checkpoint's settings;
/// once the person allows notifications, the next checkpoint is posted.
@MainActor @Test func aRefusalIsSaidAndNotSwallowed() async {
  let center = StubCheckpointCenter(.notDetermined)
  center.refusal = UNError(.notificationsNotAllowed)
  let notifier = CheckpointNotifier(center: center)
  var played: [String] = []
  notifier.play = { sound, _ in played.append(sound) }
  #expect(await notifier.post(notice()) == false)
  #expect(played == ["kirari"])
  guard case .failed = notifier.permission else { Issue.record("\(notifier.permission)"); return }
  await notifier.refreshPermission()
  guard case .failed = notifier.permission else { Issue.record("\(notifier.permission)"); return }

  center.refusal = nil
  center.status = .authorized
  await notifier.refreshPermission()
  #expect(notifier.permission == .allowed)
  notifier.soundForPreset = { _ in .default }
  #expect(await notifier.post(notice()))
  #expect(center.added.count == 1)
}

/// Notifications allowed with the style "none" show no banner: that is said too.
@Test func theStyleNoneIsNoBanner() {
  #expect(CheckpointNotifier.Permission(CheckpointNotificationAccess(status: .authorized, alerts: false)) == .noBanner)
  #expect(CheckpointNotifier.Permission(CheckpointNotificationAccess(status: .authorized)) == .allowed)
  #expect(CheckpointNotifier.Permission(CheckpointNotificationAccess(status: .denied)) == .off)
  #expect(CheckpointNotifier.Permission(CheckpointNotificationAccess(status: .notDetermined)) == .notAsked)
}

/// A click on the notification brings the project's window forward with the
/// checkpoint selected and that invocation's log of the run open.
@MainActor @Test(.hostService) func clickingANotificationShowsTheCheckpointAndRun() throws {
  let dir = testTemporaryDirectory.appendingPathComponent("checkpoint-\(UUID())")
  try FileManager.default.createDirectory(at: dir, withIntermediateDirectories: true)
  defer { try? FileManager.default.removeItem(at: dir) }
  let session = try offlineSession(dir, cards: [("done", fixtureCardJSON(.checkpoint))])
  let model = AppModel.shared
  let w = Workspace()
  w.open(session)
  model.register(w)
  defer { model.windowClosed(w) }
  let target = CheckpointTarget(project: dir, card: "done", run: "run-1", invocation: 3)
  model.openCheckpoint(try #require(CheckpointTarget(userInfo: target.userInfo)))
  #expect(w.active?.selection == ["done"])
  #expect(w.logCard == "done" && w.logRunId == "run-1" && w.logInvocation == 3)
  #expect(w.bottomPanel == .log && w.showBottom)
}

/// The pill: a flag, its name and the time the last run reached it, or
/// 届かず when an upstream failure kept the run from it.
@Test func theCheckpointPillSaysWhenTheRunReachedIt() {
  var data = CardNodeData(title: "学習の終わり", kind: .checkpoint, inputs: [PortData(name: "in")], outputs: [PortData(name: "out")])
  #expect(CardShape(.checkpoint) == .checkpoint)
  let g = CardGeometry(data)
  #expect(g.port("in", output: false) == CGPoint(x: g.outlineRect.midX, y: g.outlineRect.minY))
  #expect(g.port("out", output: true) == CGPoint(x: g.outlineRect.midX, y: g.outlineRect.maxY))
  #expect(checkpointMark(data) == nil)
  data.state = .succeeded
  data.endedAt = Calendar.current.date(from: DateComponents(year: 2026, month: 11, day: 30, hour: 19, minute: 42))
  let reached = checkpointMark(data)
  #expect(reached?.reached == true && reached?.text.contains("42") == true)
  data.state = .blocked
  #expect(checkpointMark(data)?.reached == false)
}

/// The picker finds sounds by name among "none", the presets and the sound
/// files under the project's sounds/, at any depth; sound files elsewhere in
/// the project are not offered.
@Test func soundsAreFoundByName() {
  let files = ["sounds/bell.wav", "sounds/alarms/deep/Gong.AIFF", "sounds/README.md",
               "definitions/done/chime.wav", "data/bell.csv", "data/sounds/other.wav"]
  #expect(CheckpointSounds.search("", files: files).map(\.value)
    == ["", "dekita", "kirari", "pokon", "fuwari", "tonton", "sounds/alarms/deep/Gong.AIFF", "sounds/bell.wav"])
  #expect(CheckpointSounds.search("bell", files: files).map(\.value) == ["sounds/bell.wav"])
  #expect(CheckpointSounds.search("bell", files: files).map(\.kind) == [.project])
  #expect(CheckpointSounds.search("chime", files: files).isEmpty)
  #expect(CheckpointSounds.search("TON", files: files).map(\.value) == ["tonton"])
  #expect(CheckpointSounds.search("gong", files: files).map(\.value) == ["sounds/alarms/deep/Gong.AIFF"])
  #expect(CheckpointSounds.label("dekita") != "dekita")
}

/// A RunCheckpointReached event: the run keeps it for its timeline.
@MainActor @Test func aReachedCheckpointJoinsTheRunsTimeline() throws {
  let dir = testTemporaryDirectory.appendingPathComponent("checkpoint-event-\(UUID())")
  try FileManager.default.createDirectory(at: dir, withIntermediateDirectories: true)
  defer { try? FileManager.default.removeItem(at: dir) }
  let session = try offlineSession(dir, cards: [("done", fixtureCardJSON(.checkpoint))])
  let accepted = Tsugumi_RPC_RunEventT()
  accepted.runId = "run"
  let status = Tsugumi_RPC_RunStatusT(); status.runId = "run"; status.state = .running
  let acceptedEvent = Tsugumi_RPC_RunAcceptedEventT(); acceptedEvent.status = status
  accepted.value = Tsugumi_RPC_RunEventValueUnion(acceptedEvent, type: .runacceptedevent)
  session.applyRunEvent(accepted)
  let point = Tsugumi_RPC_CheckpointReachedT()
  let card = Tsugumi_Data_CardPathT(); card.segments = ["done"]
  point.card = card; point.invocation = 1; point.reachedAt = 5; point.title = "t"; point.body = "b"; point.sound = ""
  let reached = Tsugumi_RPC_RunCheckpointReachedT(); reached.checkpoint = point
  let event = Tsugumi_RPC_RunEventT()
  event.runId = "run"
  event.value = Tsugumi_RPC_RunEventValueUnion(reached, type: .runcheckpointreached)
  session.applyRunEvent(event)
  #expect(session.checkpoints == [Checkpoint(run: "run", card: "done", invocation: 1, reachedAt: 5, title: "t", body: "b", sound: "")])
}
