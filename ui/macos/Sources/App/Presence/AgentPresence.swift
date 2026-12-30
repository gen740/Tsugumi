import Foundation
import Observation

/// The latest Agent activity on the canvas. One save is one short, simultaneous
/// cue; newer work supersedes it immediately. Nothing waits behind playback.
@MainActor
@Observable
final class AgentPresence {
  /// Presentation only; the saved project is never changed by these scenes.
  private let animate: @MainActor () -> Bool
  var animateWork: Bool { animate() }

  init(animateWork: @escaping @MainActor () -> Bool = { @MainActor in CorePreferences.shared.value("agent.animateWork", fallback: true) }) {
    animate = animateWork
  }

  struct Wire: Hashable, Sendable {
    let from: CardKey
    let fromPort: String
    let to: CardKey
    let toPort: String
  }

  struct Written: Equatable {
    let card: CardKey
    let reveal: Bool
  }

  enum Beat: Equatable {
    case visit(CardKey)  // reads it
    case save([Written], [Wire])
    case run(CardKey)  // runs the workflow from this trigger Card

    var card: CardKey {
      switch self {
      case .visit(let k), .run(let k): k
      case .save(let cards, let wires): cards.last?.card ?? wires.last!.to
      }
    }
  }

  struct Scheduled: Equatable {
    let beat: Beat
    let start: Date
    let received: Date
    var length: Double
    let line: String
    var end: Date { start.addingTimeInterval(length) }
  }

  enum Timing {
    static let visit = 0.24
    static let save = 0.24
    static let run = 0.24
    static let flight = 0.24
    static let settle = save
    /// The bird stays this long after the turn ended, the last part of it
    /// fading away (and the "done" bubble before it).
    static let linger = 8.0
    static let fadeOut = 1.6, fadeIn = 0.5, doneLine = 3.0
  }

  private(set) var beats: [Scheduled] = []
  /// When the bird came onto the canvas (it fades in from there).
  private(set) var appearedAt: Date?
  private(set) var working = false
  private(set) var endedAt: Date?
  /// What the Agent does between scenes (looking things up, checking,
  /// waiting for a run), with its time.
  private(set) var activity: (text: String, at: Date)?
  /// How the last turn ended (the bubble's last words).
  private(set) var outcome: Outcome = .done

  enum Outcome: Equatable {
    case done, failed, stopped

    var line: String {
      switch self {
      case .done: String(localized: "できました")
      case .failed: String(localized: "うまくいきませんでした")
      case .stopped: String(localized: "止めました")
      }
    }
  }
  /// Bumped when an effect ends, so views that animate it can stop.
  private(set) var revision = 0
  private var sweeper: Task<Void, Never>?
  /// Display name of a Card (for the plain lines).
  var name: (CardKey) -> String = { path($0).last ?? $0 }

  // MARK: - Intake

  func turnStarted(now: Date = Date()) {
    // A bird that had gone comes back from here, fading in again.
    if !visible(at: now) { appearedAt = now }
    working = true
    endedAt = nil
    activity = nil
    outcome = .done
    beats.removeAll()
  }

  func turnEnded(_ outcome: Outcome = .done, now: Date = Date()) {
    self.outcome = outcome
    working = false
    if outcome != .done { finishStep(now: now) }
    endedAt = now
    sweep()
  }

  /// What the Agent started doing (nil: nothing to say beyond the scenes).
  func doing(_ text: String?, now: Date = Date()) {
    guard working, let text else { return }
    if let a = activity, a.text == text, a.at >= (current(at: now)?.beat.start ?? .distantPast) { return }
    finishStep(now: now)
    activity = (text, now)
  }

  func running(now: Date = Date()) {
    finishStep(now: now)
    activity = (String(localized: "実行しています"), now)
  }

  /// Complete the old cue at once. Retain just one predecessor for flight
  /// geometry, never a playback queue or old saved-state effects.
  func finishStep(now: Date = Date()) {
    if let i = beats.indices.last, beats[i].end > now {
      beats[i].length = max(0, now.timeIntervalSince(beats[i].start))
    }
    revision += 1
  }

  func enqueue(_ beat: Beat, now: Date = Date()) {
    finishStep(now: now)
    if !visible(at: now) || appearedAt == nil { appearedAt = now }
    beats = Array(beats.suffix(1))
    beats.append(Scheduled(beat: beat, start: now, received: now, length: length(of: beat), line: line(for: beat)))
    sweep()
  }

  /// Every change of a landed save shares one clock and one bird position.
  func saved(written: [(CardKey, reveal: Bool)], wires: [Wire], now: Date = Date()) {
    guard !written.isEmpty || !wires.isEmpty else { return }
    enqueue(.save(written.map { Written(card: $0.0, reveal: $0.reveal) }, wires), now: now)
  }

  // MARK: - Reading the state at a time

  /// The bird is on the canvas: during a turn, while scenes still play, and
  /// a little while after.
  func visible(at now: Date) -> Bool {
    if working { return true }
    if let last = beats.last, (animateWork ? last.end : last.received.addingTimeInterval(last.length)) > now { return true }
    if let e = endedAt { return now.timeIntervalSince(e) < Timing.linger }
    return false
  }

  /// How present the bird is (0…1): it fades in when it comes and fades out
  /// at the end of its stay; `lift` is how far it rises as it goes (0…1).
  func fade(at now: Date) -> (opacity: Double, lift: Double) {
    let fadeIn = appearedAt.map { AgentPresence.rise(now.timeIntervalSince($0) / Timing.fadeIn) } ?? 1
    guard !working, let e = endedAt else { return (fadeIn, 0) }
    let left = e.addingTimeInterval(Timing.linger).timeIntervalSince(now)
    let out = AgentPresence.rise(left / Timing.fadeOut)
    return (min(fadeIn, out), 1 - out)
  }

  /// The scene playing at `now` (the last one that started), and the one before.
  func current(at now: Date) -> (beat: Scheduled, previous: Scheduled?)? {
    if !animateWork, let last = beats.last {
      return (Scheduled(beat: .visit(last.beat.card), start: last.received, received: last.received, length: last.length, line: last.line), nil)
    }
    guard let i = beats.lastIndex(where: { $0.start <= now }) else { return nil }
    return (beats[i], i > 0 ? beats[i - 1] : nil)
  }

  func line(at now: Date) -> (text: String, since: Date)? {
    let scene = current(at: now)
    if !working, let e = endedAt {
      return now.timeIntervalSince(e) < Timing.doneLine ? (outcome.line, e) : nil
    }
    if let s = scene, s.beat.end > now { return (s.beat.line, s.beat.start) }
    if working {
      if let a = activity, a.at >= (scene?.beat.start ?? .distantPast) { return (a.text, a.at) }
      if let s = scene { return (s.beat.line, s.beat.start) }
      return (String(localized: "実行中"), appearedAt ?? now)
    }
    return nil
  }

  /// All changed Cards and new wires of the latest save share this short cue.
  func writing(_ k: CardKey, at update: Date, frameDate: Date? = nil) -> (reveal: Double?, settle: Double)? {
    // A paused TimelineView can supply its last frame even after the view
    // observed the end of the save. Never rewind the effect to that frame.
    let now = max(update, frameDate ?? update)
    guard animateWork, let s = beats.last, s.start <= now, now < s.end,
          case .save(let cards, _) = s.beat, let card = cards.first(where: { $0.card == k }) else { return nil }
    let u = Self.ease(now.timeIntervalSince(s.start) / Timing.save)
    return (card.reveal ? u : nil, sin(.pi * u))
  }

  enum ThreadState: Equatable {
    case drawing(progress: Double, sag: Double)
    case plain
  }

  func thread(_ w: Wire, at now: Date) -> ThreadState {
    guard animateWork, let s = beats.last, s.start <= now, now < s.end,
          case .save(_, let wires) = s.beat, wires.contains(w) else { return .plain }
    return .drawing(progress: Self.ease(now.timeIntervalSince(s.start) / Timing.save), sag: 0)
  }

  /// Something is moving: views animate frame by frame only then.
  func animating(at now: Date) -> Bool {
    let _ = animateWork // Observe setting changes even while only wires are staged.
    return visible(at: now) || beats.contains { $0.end.addingTimeInterval(Timing.settle) > now }
  }

  // MARK: - Helpers

  nonisolated static func ease(_ x: Double) -> Double {
    let x = min(1, max(0, x))
    return x < 0.5 ? 2 * x * x : 1 - pow(-2 * x + 2, 2) / 2
  }

  /// Starts and stops without a jolt.
  nonisolated static func rise(_ x: Double) -> Double {
    let x = min(1, max(0, x))
    return x * x * x * (x * (6 * x - 15) + 10)
  }

  private func length(of beat: Beat) -> Double {
    switch beat {
    case .visit: Timing.visit
    case .save: Timing.save
    case .run: Timing.run
    }
  }

  private func line(for beat: Beat) -> String {
    switch beat {
    case .visit(let k): String(localized: "\(name(k)) を読んでいます")
    case .save: String(localized: "\(name(beat.card)) を直しています")
    case .run(let k): String(localized: "\(name(k)) から実行しています")
    }
  }

  /// Bumps `revision` as effects end, so animating views can pause.
  private func sweep() {
    sweeper?.cancel()
    sweeper = Task { [weak self] in
      while !Task.isCancelled {
        try? await Task.sleep(for: .milliseconds(500))
        guard let self else { return }
        let now = Date()
        self.revision += 1
        if !self.animating(at: now) { return }
      }
    }
  }
}
