import AppKit
import Foundation
import TsugumiLauncher
import TsugumiRPC
import UserNotifications

/// A checkpoint a run reached, as the core recorded it. The core has already
/// expanded the text; the app only shows it.
struct Checkpoint: Equatable, Hashable {
  let run: String
  let card: CardKey
  let invocation: UInt64
  /// Core clock, ms since 1970.
  let reachedAt: Int64
  let title: String
  let body: String
  /// "", a preset sound name or a project-relative path under sounds/.
  let sound: String

  init(run: String, card: CardKey, invocation: UInt64, reachedAt: Int64, title: String, body: String, sound: String) {
    self.run = run
    self.card = card
    self.invocation = invocation
    self.reachedAt = reachedAt
    self.title = title
    self.body = body
    self.sound = sound
  }

  init(run: String, _ c: Tsugumi_RPC_CheckpointReachedT) {
    self.init(run: run, card: key(c.card.path), invocation: c.invocation, reachedAt: c.reachedAt,
              title: c.title, body: c.body, sound: c.sound)
  }
}

/// What a checkpoint pill says of the latest run: when it was reached, that an
/// upstream failure kept the run from reaching it, or nothing.
func checkpointMark(_ data: CardNodeData) -> (text: String, reached: Bool)? {
  if data.state == .succeeded, let ended = data.endedAt {
    let f = DateFormatter()
    f.locale = Locale.current
    f.setLocalizedDateFormatFromTemplate("HH:mm")
    return (f.string(from: ended), true)
  }
  if data.state == .blocked { return (String(localized: "届かず"), false) }
  return nil
}

// MARK: - Sounds

/// The sounds every UI ships (ui/shared/sounds), in the order offered.
enum CheckpointSounds {
  static let presets: [(id: String, label: String)] = [
    ("dekita", String(localized: "できた")),
    ("kirari", String(localized: "きらり")),
    ("pokon", String(localized: "ぽこん")),
    ("fuwari", String(localized: "ふわり")),
    ("tonton", String(localized: "とんとん")),
  ]
  /// Sound files of the project the app can play (the core accepts the same).
  static let extensions: Set<String> = ["wav", "aif", "aiff", "caf", "mp3", "m4a"]

  static func isPreset(_ sound: String) -> Bool { presets.contains { $0.id == sound } }
  static func isSoundFile(_ path: String) -> Bool {
    extensions.contains((path as NSString).pathExtension.lowercased())
  }
  /// A project's own sounds live in its sounds/ folder and are named by their
  /// project-relative path ("sounds/bell.wav"); files elsewhere are not sounds.
  static let folder = "sounds/"
  static func isProjectSound(_ path: String) -> Bool { path.hasPrefix(folder) && isSoundFile(path) }

  static func label(_ sound: String) -> String {
    if sound.isEmpty { return String(localized: "なし") }
    return presets.first { $0.id == sound }?.label ?? sound
  }

  enum Kind: Equatable { case none, preset, project }
  struct Choice: Equatable, Identifiable {
    var id: String { "\(kind)/\(value)" }
    let value: String
    let label: String
    let kind: Kind
  }

  /// The sounds whose name contains every word typed: "none", the presets and
  /// the sound files under the project's sounds/ (`files`: project-relative
  /// paths the core lists).
  static func search(_ query: String, files: [String]) -> [Choice] {
    let words = query.lowercased().split(whereSeparator: \.isWhitespace).map(String.init)
    func matches(_ names: String...) -> Bool {
      words.allSatisfy { w in names.contains { $0.lowercased().contains(w) } }
    }
    var out: [Choice] = []
    let none = String(localized: "なし")
    if matches(none, "none") { out.append(Choice(value: "", label: none, kind: .none)) }
    for p in presets where matches(p.label, p.id) { out.append(Choice(value: p.id, label: p.label, kind: .preset)) }
    for f in files.filter(isProjectSound).sorted() where matches(f) { out.append(Choice(value: f, label: f, kind: .project)) }
    return out
  }

  /// A preset's file in the app bundle (copied there by build-app.sh).
  static func presetURL(_ id: String) -> URL? {
    Bundle.main.url(forResource: id, withExtension: "wav")
  }

  /// Plays a sound in the app: a preset from the bundle, a project file read
  /// through the core. Nothing when it cannot.
  @MainActor static func play(_ sound: String, read: ((String) async throws -> Data)?) async {
    guard !sound.isEmpty else { return }
    if isPreset(sound) {
      if let url = presetURL(sound) { start(NSSound(contentsOf: url, byReference: true)) }
      return
    }
    guard let read, isProjectSound(sound), let data = try? await read(sound) else { return }
    start(NSSound(data: data))
  }

  /// Sounds still playing. NSSound stops when it is released, so each one is
  /// held here until it finishes.
  @MainActor private static var playing: [ObjectIdentifier: (NSSound, Finished)] = [:]

  @MainActor private static func start(_ sound: NSSound?) {
    guard let sound else { return }
    let finished = Finished()
    sound.delegate = finished
    playing[ObjectIdentifier(sound)] = (sound, finished)
    if !sound.play() { playing[ObjectIdentifier(sound)] = nil }
  }

  private final class Finished: NSObject, NSSoundDelegate {
    func sound(_ sound: NSSound, didFinishPlaying flag: Bool) {
      let id = ObjectIdentifier(sound)
      MainActor.assumeIsolated { CheckpointSounds.playing[id] = nil }
    }
  }
}

// MARK: - Notifications

/// What the app posts for one checkpoint, and where a click on it leads.
struct CheckpointNotice {
  let checkpoint: Checkpoint
  /// The project folder.
  let project: URL
  let projectName: String
  let cardName: String
  var read: ((String) async throws -> Data)?
  /// A view's own notification: the view session a click shows.
  var view: UUID?

  var subtitle: String { "\(projectName) · \(cardName)" }
  var identifier: String {
    if let view { return "view/\(view.uuidString)/\(checkpoint.reachedAt)" }
    return "checkpoint/\(project.path)/\(checkpoint.run)/\(checkpoint.card)/\(checkpoint.invocation)"
  }
}

/// Where a click on a checkpoint notification leads: the Card in its project's
/// window, with the run's log of that invocation.
struct CheckpointTarget: Equatable {
  let project: URL
  let card: CardKey
  let run: String
  let invocation: UInt64
  /// A view's notification: the view it shows.
  var view: UUID?

  var userInfo: [String: Any] {
    var info: [String: Any] = ["tsugumiCheckpoint": true, "project": project.path, "card": card, "run": run,
                               "invocation": String(invocation)]
    if let view { info["view"] = view.uuidString }
    return info
  }

  init(project: URL, card: CardKey, run: String, invocation: UInt64, view: UUID? = nil) {
    self.project = project
    self.card = card
    self.run = run
    self.invocation = invocation
    self.view = view
  }

  init?(userInfo: [AnyHashable: Any]) {
    guard userInfo["tsugumiCheckpoint"] as? Bool == true, let project = userInfo["project"] as? String,
          let card = userInfo["card"] as? String, let run = userInfo["run"] as? String,
          let invocation = (userInfo["invocation"] as? String).flatMap(UInt64.init) else { return nil }
    self.init(project: URL(fileURLWithPath: project), card: card, run: run, invocation: invocation,
              view: (userInfo["view"] as? String).flatMap(UUID.init(uuidString:)))
  }
}

/// What the system lets the app's notifications do.
struct CheckpointNotificationAccess: Equatable {
  var status: UNAuthorizationStatus
  /// Banners or alerts are on (notifications may be allowed with their style
  /// set to "none").
  var alerts: Bool = true
}

/// The part of UNUserNotificationCenter the notifier uses, so tests can stand in for it.
@MainActor protocol CheckpointNotificationCenter: AnyObject {
  func access() async -> CheckpointNotificationAccess
  /// Throws when the system refuses to ask (UNError.notificationsNotAllowed).
  func requestAuthorization() async throws -> Bool
  func add(_ request: UNNotificationRequest) async throws
}

/// The system's notification center. Asks for permission the ordinary way,
/// the first time a checkpoint needs it; the person decides in the system's
/// own dialog and settings.
@MainActor final class SystemCheckpointCenter: NSObject, CheckpointNotificationCenter, UNUserNotificationCenterDelegate {
  private let center: UNUserNotificationCenter
  var onOpen: ((CheckpointTarget) -> Void)?

  init(center: UNUserNotificationCenter = .current()) {
    self.center = center
    super.init()
    center.delegate = self
  }

  func access() async -> CheckpointNotificationAccess {
    let settings = await center.notificationSettings()
    return CheckpointNotificationAccess(
      status: settings.authorizationStatus,
      alerts: settings.alertSetting == .enabled && settings.alertStyle != .none)
  }

  func requestAuthorization() async throws -> Bool {
    try await center.requestAuthorization(options: [.alert, .sound])
  }

  func add(_ request: UNNotificationRequest) async throws { try await center.add(request) }

  // Shown also while the app is in front: the person may be in another window.
  nonisolated func userNotificationCenter(_ center: UNUserNotificationCenter, willPresent notification: UNNotification)
    async -> UNNotificationPresentationOptions {
    [.banner, .list, .sound]
  }

  nonisolated func userNotificationCenter(_ center: UNUserNotificationCenter, didReceive response: UNNotificationResponse) async {
    guard let target = CheckpointTarget(userInfo: response.notification.request.content.userInfo) else { return }
    await MainActor.run { self.onOpen?(target) }
  }
}

/// Posts checkpoints. Presets play through the notification itself (their WAV
/// files are in the bundle); a project's sound file is played by the app, since
/// the system only plays sounds from the bundle or the Library's Sounds folder.
/// Without a banner the app still plays the sound, and `permission` says why
/// where checkpoints are set.
@MainActor @Observable final class CheckpointNotifier {
  static let shared = CheckpointNotifier()

  /// Whether a checkpoint can show a banner, as the app last learned it.
  enum Permission: Equatable {
    /// No system center (`swift run`, tests), or not read yet.
    case unknown
    /// The system has not asked the person yet: the first checkpoint asks.
    case notAsked
    case allowed
    /// Allowed with the style set to "none": no banner, only the sound.
    case noBanner
    /// The person turned notifications off or declined the system's question.
    case off
    /// The system refused to ask or to post; the message says why.
    case failed(String)

    init(_ access: CheckpointNotificationAccess) {
      switch access.status {
      case .notDetermined: self = .notAsked
      case .authorized, .provisional, .ephemeral: self = access.alerts ? .allowed : .noBanner
      default: self = .off
      }
    }
  }

  private(set) var permission: Permission = .unknown

  /// nil without an app bundle (`swift run`, tests): the system center needs one.
  @ObservationIgnored var center: CheckpointNotificationCenter?
  @ObservationIgnored var play: (String, ((String) async throws -> Data)?) async -> Void = {
    await CheckpointSounds.play($0, read: $1)
  }
  @ObservationIgnored var soundForPreset: (String) -> UNNotificationSound? = { id in
    UNNotificationSound(named: UNNotificationSoundName(rawValue: "\(id).wav"))
  }

  init(center: CheckpointNotificationCenter? = nil) {
    self.center = center
  }

  /// Installs the system center and what a click on a notification does.
  func start(onOpen: @escaping (CheckpointTarget) -> Void) {
    guard center == nil, Bundle.main.bundleIdentifier != nil else { return }
    let system = SystemCheckpointCenter()
    system.onOpen = onOpen
    center = system
    Task { await refreshPermission() }
  }

  /// Reads again what the system allows: the person may have changed it in
  /// System Settings.
  func refreshPermission() async {
    guard let center else { return }
    let access = await center.access()
    // A refusal stays said while the system still has no answer.
    if case .failed = permission, access.status == .notDetermined { return }
    permission = Permission(access)
  }

  /// Asks the system for permission in its own dialog; returns whether
  /// notifications are now allowed.
  @discardableResult
  func askPermission() async -> Bool {
    guard let center else { return false }
    do {
      _ = try await center.requestAuthorization()
    } catch {
      refused(error, while: "asking for permission")
      return false
    }
    permission = Permission(await center.access())
    return permission == .allowed || permission == .noBanner
  }

  private func refused(_ error: Error, while doing: String) {
    NSLog("Tsugumi checkpoint notification: the system refused \(doing): \(error)")
    permission = .failed(error.localizedDescription)
  }

  /// System Settings › Notifications, at this app.
  static var settingsURL: URL? {
    URL(string: "x-apple.systempreferences:com.apple.Notifications-Settings.extension?id=\(Bundle.main.bundleIdentifier ?? "")")
  }

  func request(for notice: CheckpointNotice) -> UNNotificationRequest {
    let c = notice.checkpoint
    let content = UNMutableNotificationContent()
    content.title = c.title
    content.subtitle = notice.subtitle
    content.body = c.body
    content.threadIdentifier = notice.project.path
    if CheckpointSounds.isPreset(c.sound) { content.sound = soundForPreset(c.sound) }
    content.userInfo = CheckpointTarget(project: notice.project, card: c.card, run: c.run, invocation: c.invocation,
                                        view: notice.view).userInfo
    return UNNotificationRequest(identifier: notice.identifier, content: content, trigger: nil)
  }

  /// Posts the notification; returns whether the system took it.
  @discardableResult
  func post(_ notice: CheckpointNotice) async -> Bool {
    let sound = notice.checkpoint.sound
    let projectSound = !sound.isEmpty && !CheckpointSounds.isPreset(sound)
    guard let center else {
      await play(sound, notice.read)
      return false
    }
    // nil: the system had already been asked. A refused question leaves its reason in `permission`.
    var asked: Bool?
    if await center.access().status == .notDetermined { asked = await askPermission() }
    if asked != false { permission = Permission(await center.access()) }
    guard asked != false, permission == .allowed || permission == .noBanner else {
      NSLog("Tsugumi checkpoint notification not posted: notifications are not allowed for this app")
      // No notification: the sound still says a checkpoint was reached, and
      // the checkpoint's settings say why there was no banner.
      await play(sound, notice.read)
      return false
    }
    do {
      try await center.add(request(for: notice))
    } catch {
      refused(error, while: "posting")
      await play(sound, notice.read)
      return false
    }
    if projectSound { await play(sound, notice.read) }
    return true
  }
}

extension AppModel {
  /// A click on a checkpoint notification: the project's window comes forward
  /// with the Card selected and that run's log open. A project no window
  /// shows opens in a Home window, or in a new one.
  func openCheckpoint(_ target: CheckpointTarget) {
    let id = try? ProjectIdentity(url: target.project).id
    if let w = mainWindows.first(where: { $0.session?.identity.id == id && id != nil }) {
      w.reveal(target)
      return
    }
    pendingCheckpoints[id ?? target.project.path] = target
    if let home = mainWindows.first(where: { $0.session == nil }) {
      show(target.project, in: home)
      home.bringForward()
    } else {
      NSApp.activate()
      let configuration = NSWorkspace.OpenConfiguration()
      NSWorkspace.shared.open([target.project], withApplicationAt: Bundle.main.bundleURL, configuration: configuration)
    }
  }

  /// The checkpoint a project's window shows once it opens.
  func takePendingCheckpoint(for s: ProjectSession) -> CheckpointTarget? {
    pendingCheckpoints.removeValue(forKey: s.identity.id)
  }
}

extension Workspace {
  func reveal(_ target: CheckpointTarget) {
    revealCard = target.card
    revealPendingCard()
    if let view = target.view {
      // A view's notification: the view itself, in its window or beside its Card.
      bringForward()
      session?.cardViews.show(view)
      return
    }
    showLog(for: target.card, invocation: target.invocation, runId: target.run)
    bringForward()
  }
}
