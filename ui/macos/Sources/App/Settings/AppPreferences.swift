import AppKit
import Observation
import SwiftUI
import TsugumiFiles
import TsugumiLauncher
import TsugumiRPC

/// Commands whose keys can be reassigned in Settings > Shortcuts.
enum ShortcutAction: String, CaseIterable, Identifiable {
  // The app and the project
  case newProject, openProject, home, duplicateProject, find, run, stop
  // The canvas, while it has the focus (single keys; never while typing)
  case openSettings, openArtifacts, openLog, duplicate, fitAll, actualSize, zoomIn, zoomOut, arrange, group
  case addDraft, generateDrafts
  // Panels and the rest
  case toggleChat, toggleLog, toggleTimeline, toggleTerminal, showDetails, addNote, formatSource, toggleGuide
  var id: String { rawValue }

  var title: String {
    switch self {
    case .newProject: return String(localized: "新しいプロジェクト")
    case .openProject: return String(localized: "プロジェクトを開く")
    case .home: return String(localized: "Home へ戻る")
    case .duplicateProject: return String(localized: "プロジェクトを複製")
    case .find: return String(localized: "テキスト検索")
    case .run: return String(localized: "ワークフローを実行")
    case .stop: return String(localized: "実行を停止")
    case .openSettings: return String(localized: "Card 設定を開く")
    case .openArtifacts: return String(localized: "成果物を開く")
    case .openLog: return String(localized: "実行ログを開く")
    case .duplicate: return String(localized: "Card を複製")
    case .fitAll: return String(localized: "全体表示")
    case .actualSize: return String(localized: "100% で表示")
    case .zoomIn: return String(localized: "拡大")
    case .zoomOut: return String(localized: "縮小")
    case .arrange: return String(localized: "整列")
    case .group: return String(localized: "グループ操作")
    case .addDraft: return String(localized: "Draft Card を追加")
    case .generateDrafts: return String(localized: "Draft から Card を生成")
    case .toggleChat: return String(localized: "チャットの表示切替")
    case .toggleLog: return String(localized: "ログの表示切替")
    case .toggleTimeline: return String(localized: "タイムラインの表示切替")
    case .toggleTerminal: return String(localized: "ターミナルの表示切替")
    case .showDetails: return String(localized: "選択した Card の詳細")
    case .addNote: return String(localized: "付箋を追加")
    case .formatSource: return String(localized: "ソースコードを整形")
    case .toggleGuide: return String(localized: "ガイドのツグミに聞く")
    }
  }

  var defaultKey: KeyBinding {
    switch self {
    case .newProject: return KeyBinding(key: "n", command: true)
    case .openProject: return KeyBinding(key: "o", command: true)
    case .home: return KeyBinding(key: "h", command: true, shift: true)
    case .duplicateProject: return KeyBinding(key: "s", command: true, shift: true)
    case .find: return KeyBinding(key: "f", command: true)
    case .run: return KeyBinding(key: "r", command: true)
    case .stop: return KeyBinding(key: ".", command: true)
    case .openSettings: return KeyBinding(key: "s")
    case .openArtifacts: return KeyBinding(key: "a")
    case .openLog: return KeyBinding(key: "l")
    case .duplicate: return KeyBinding(key: "c")
    case .fitAll: return KeyBinding(key: "0")
    case .actualSize: return KeyBinding(key: "1")
    case .zoomIn: return KeyBinding(key: "=", shift: true)
    case .zoomOut: return KeyBinding(key: "-")
    case .arrange: return KeyBinding(key: "a", shift: true)
    case .group: return KeyBinding(key: "g")
    case .addDraft: return KeyBinding(key: "e")
    case .generateDrafts: return KeyBinding(key: "d", shift: true)
    case .toggleChat: return KeyBinding(key: "j", command: true, option: true)
    case .toggleLog: return KeyBinding(key: "l", command: true, option: true)
    case .toggleTimeline: return KeyBinding(key: "t", command: true, option: true)
    case .toggleTerminal: return KeyBinding(key: "`", control: true)
    case .showDetails: return KeyBinding(key: "i", command: true, option: true)
    case .addNote: return KeyBinding(key: "n", command: true, option: true)
    case .formatSource: return KeyBinding(key: "f", option: true, shift: true)
    case .toggleGuide: return KeyBinding(key: "g", command: true, option: true)
    }
  }
}

struct KeyBinding: Hashable {
  var key: String
  var command = false
  var option = false
  var shift = false
  var control = false

  var modifiers: EventModifiers {
    var m: EventModifiers = []
    if command { m.insert(.command) }
    if option { m.insert(.option) }
    if shift { m.insert(.shift) }
    if control { m.insert(.control) }
    return m
  }

  var keyEquivalent: KeyEquivalent {
    switch key {
    case "\r": return .return
    case "\u{1b}": return .escape
    default: return KeyEquivalent(key.first ?? " ")
    }
  }

  var label: String {
    let k: String
    switch key {
    case "\r": k = "↩"
    case "\u{1b}": k = "⎋"
    default: k = key.uppercased()
    }
    return (control ? "⌃" : "") + (option ? "⌥" : "") + (shift ? "⇧" : "") + (command ? "⌘" : "") + k
  }
}

extension ShortcutAction {
  /// The action a shortcuts file names; the schema's names are these cases'.
  init?(_ stored: Tsugumi_Preferences_ShortcutAction) {
    self.init(rawValue: String(describing: stored))
  }

  var stored: Tsugumi_Preferences_ShortcutAction {
    let stored = (Tsugumi_Preferences_ShortcutAction.min.rawValue...Tsugumi_Preferences_ShortcutAction.max.rawValue)
      .lazy.compactMap(Tsugumi_Preferences_ShortcutAction.init(rawValue:)).first { String(describing: $0) == rawValue }
    return stored ?? .unspecified
  }
}

enum ShortcutFile {
  static func read(from url: URL) -> [ShortcutAction: KeyBinding] {
    guard let saved: Tsugumi_Preferences_Shortcuts = readFlatFile(url, fileId: Tsugumi_Preferences_Shortcuts.id) else { return [:] }
    var result: [ShortcutAction: KeyBinding] = [:]
    for case let entry? in saved.unpack().bindings {
      guard let action = ShortcutAction(entry.action) else { continue }
      result[action] = KeyBinding(key: entry.key, command: entry.command, option: entry.option, shift: entry.shift, control: entry.control)
    }
    return result
  }

  static func write(_ bindings: [ShortcutAction: KeyBinding], to url: URL) throws {
    var saved = Tsugumi_Preferences_ShortcutsT()
    saved.bindings = ShortcutAction.allCases.compactMap { action in
      guard let binding = bindings[action] else { return nil }
      let entry = Tsugumi_Preferences_ShortcutT()
      entry.action = action.stored
      entry.key = binding.key
      entry.command = binding.command
      entry.option = binding.option
      entry.shift = binding.shift
      entry.control = binding.control
      return entry
    }
    let bytes = flatBytes(fileId: Tsugumi_Preferences_Shortcuts.id) { Tsugumi_Preferences_Shortcuts.pack(&$0, obj: &saved) }
    try FileManager.default.createDirectory(at: url.deletingLastPathComponent(), withIntermediateDirectories: true)
    try bytes.write(to: url, options: .atomic)
  }
}

struct SkillFolder: Hashable, Identifiable {
  var id: String { path }
  var path: String
  var enabled = true
}

/// Presentation preferences remain in UserDefaults. Host settings are revisioned
/// snapshots of hostd; project settings live in the project documents.
@MainActor
@Observable
final class AppPreferences {
  static let shared = AppPreferences()
  @ObservationIgnored private let d = UserDefaults.standard
  private let launchLanguageOverride: Language?

  /// The app's language: Japanese unless English is chosen, whatever the
  /// system's. The host uses it to present neutral Git records and shares it
  /// with the Web UI on this Mac.
  enum Language: String, CaseIterable, Identifiable {
    case ja, en
    var id: String { rawValue }
    var label: String { self == .ja ? "日本語" : "English" }
    /// The same language in Host requests.
    var host: Tsugumi_Host_Language { self == .en ? .en : .ja }
    /// The language this process shows (the one at launch: a change waits
    /// for the next one). The demos are in demos/<it>.
    static var running: Language { Bundle.main.preferredLocalizations.first?.hasPrefix("en") == true ? .en : .ja }
  }

  enum Theme: String, CaseIterable, Identifiable {
    case system, light, dark
    var id: String { rawValue }
    var label: String { self == .system ? String(localized: "システムに従う") : (self == .light ? String(localized: "ライト") : String(localized: "ダーク")) }
  }

  /// Whether the Tsugumi bird (Home, loading) moves.
  enum Motion: String, CaseIterable, Identifiable {
    case system, on, off
    var id: String { rawValue }
    var label: String {
      switch self {
      case .system: return String(localized: "システムに従う（視差効果を減らす）")
      case .on: return String(localized: "動かす")
      case .off: return String(localized: "動かさない")
      }
    }
  }

  enum SendKey: String, CaseIterable, Identifiable {
    case returnKey, commandReturn
    var id: String { rawValue }
    var label: String { self == .returnKey ? String(localized: "Return で送信（⇧Return で改行）") : String(localized: "⌘Return で送信（Return で改行）") }
  }

  private(set) var languageRestart: LanguageRestart
  var language: Language {
    didSet {
      CorePreferences.shared.set(language.rawValue, forKey: "app.language")
      applyLanguage()
      if languageRestart.select(language) { LanguageRestartNotice.update(languageRestart) }
    }
  }
  var quitAfterLastWindowClosed: Bool { didSet { d.set(quitAfterLastWindowClosed, forKey: "app.quitAfterLastWindowClosed") } }
  var sendKey: SendKey { didSet { d.set(sendKey.rawValue, forKey: "chat.sendKey") } }
  var theme: Theme { didSet { d.set(theme.rawValue, forKey: "app.theme"); applyTheme() } }
  var showGrid: Bool { didSet { d.set(showGrid, forKey: "canvas.grid") } }
  var gridSize: Double { didSet { d.set(gridSize, forKey: "canvas.gridSize") } }
  var animateLines: Bool { didSet { d.set(animateLines, forKey: "canvas.animateLines") } }
  /// How the Agent shows itself on the canvas while it works.
  var agentAvatar: AgentAvatar { didSet { d.set(agentAvatar.rawValue, forKey: "canvas.agentAvatar") } }
  var indentWidth: Int { didSet { d.set(indentWidth, forKey: "editor.indent") } }
  var showIndentGuides: Bool { didSet { d.set(showIndentGuides, forKey: "editor.guides") } }
  var editorFontSize: Double { didSet { d.set(editorFontSize, forKey: "editor.fontSize") } }
  var editorTheme: EditorTheme { didSet { d.set(editorTheme.rawValue, forKey: "editor.theme") } }
  var tsugumiMotion: Motion { didSet { d.set(tsugumiMotion.rawValue, forKey: "app.tsugumiMotion") } }

  /// The bird stays still: as set here, or by default as macOS "Reduce motion".
  func tsugumiStill(reduceMotion: Bool) -> Bool {
    switch tsugumiMotion {
    case .system: return reduceMotion
    case .on: return false
    case .off: return true
    }
  }
  var shortcuts: [ShortcutAction: KeyBinding] { didSet { saveShortcuts() } }
  var skillFolders: [SkillFolder] { didSet { saveSkills() } }

  init() {
    let defaults = UserDefaults.standard
    let arguments = defaults.volatileDomain(forName: UserDefaults.argumentDomain)
    let override = (arguments["app.language"] as? String).flatMap(Language.init(rawValue:))
    launchLanguageOverride = override
    // AppleLanguages from the global domain is the system preference. Only
    // an app-specific choice should override the app's Japanese default.
    let appDomain = Bundle.main.bundleIdentifier.flatMap { defaults.persistentDomain(forName: $0) }
    let saved = (appDomain?["AppleLanguages"] as? [String])?.first.flatMap(Language.init(rawValue:))
    let selectedLanguage = override ?? saved ?? .ja
    language = selectedLanguage
    languageRestart = LanguageRestart(running: selectedLanguage)
    quitAfterLastWindowClosed = d.bool(forKey: "app.quitAfterLastWindowClosed")
    sendKey = SendKey(rawValue: d.string(forKey: "chat.sendKey") ?? "") ?? .returnKey
    theme = Theme(rawValue: d.string(forKey: "app.theme") ?? "") ?? .system
    showGrid = d.object(forKey: "canvas.grid") as? Bool ?? true
    gridSize = d.object(forKey: "canvas.gridSize") as? Double ?? 20
    animateLines = d.object(forKey: "canvas.animateLines") as? Bool ?? true
    agentAvatar = AgentAvatar(rawValue: d.string(forKey: "canvas.agentAvatar") ?? "") ?? .bird
    indentWidth = d.object(forKey: "editor.indent") as? Int ?? 4
    showIndentGuides = d.object(forKey: "editor.guides") as? Bool ?? true
    editorFontSize = d.object(forKey: "editor.fontSize") as? Double ?? 12
    editorTheme = EditorTheme(rawValue: d.string(forKey: "editor.theme") ?? "") ?? .standard
    tsugumiMotion = Motion(rawValue: d.string(forKey: "app.tsugumiMotion") ?? "") ?? .system
    shortcuts = ShortcutFile.read(from: Self.shortcutFile)
    skillFolders = CorePreferences.shared.skillFolders ?? []
    applyLanguage()
    // Do not ask Bundle for a localization before setting AppleLanguages:
    // first launch must retain the app's Japanese default on an English Mac.
    languageRestart = LanguageRestart(running: .running)
    languageRestart.select(language)
  }

  func syncHostSettings() {
    let core = CorePreferences.shared
    if launchLanguageOverride == nil, let value = core.string(forKey: "app.language"),
       let next = Language(rawValue: value), language != next { language = next }
    if let folders = core.skillFolders, skillFolders != folders { skillFolders = folders }
  }

  func shortcut(_ a: ShortcutAction) -> KeyBinding { shortcuts[a] ?? a.defaultKey }

  /// The action already using this key, if any (to warn about duplicates).
  func conflict(_ binding: KeyBinding, except a: ShortcutAction) -> ShortcutAction? {
    ShortcutAction.allCases.first { $0 != a && shortcut($0) == binding }
  }

  private static var shortcutFile: URL { AppChannel.current.supportDirectory.appendingPathComponent("shortcuts.bin") }

  private func saveShortcuts() {
    try? ShortcutFile.write(shortcuts, to: Self.shortcutFile)
  }

  private func saveSkills() {
    CorePreferences.shared.set(skillFolders.map { ["path": $0.path, "enabled": $0.enabled] }, forKey: "agent.skillFolders")
  }

  func applyTheme() {
    switch theme {
    case .system: NSApp.appearance = nil
    case .light: NSApp.appearance = NSAppearance(named: .aqua)
    case .dark: NSApp.appearance = NSAppearance(named: .darkAqua)
    }
  }

  /// The language takes effect at the next launch (standard macOS behavior).
  /// Applied when the preferences load too (TsugumiApp's first property, before
  /// any string is localized), so a first launch is in Japanese.
  private func applyLanguage() {
    guard launchLanguageOverride == nil else { return }
    let selected = [language.rawValue]
    let appDomain = Bundle.main.bundleIdentifier.flatMap { d.persistentDomain(forName: $0) }
    if appDomain?["AppleLanguages"] as? [String] != selected { d.set(selected, forKey: "AppleLanguages") }
  }
}

extension View {
  /// Keyboard shortcut taken from the user's Shortcuts settings.
  func shortcut(_ a: ShortcutAction) -> some View {
    let b = AppPreferences.shared.shortcut(a)
    return keyboardShortcut(b.keyEquivalent, modifiers: b.modifiers)
  }

  /// The shortcut only while `active` (a single key must not take typing elsewhere).
  func shortcut(_ a: ShortcutAction, when active: Bool) -> some View {
    let b = AppPreferences.shared.shortcut(a)
    return keyboardShortcut(active ? KeyboardShortcut(b.keyEquivalent, modifiers: b.modifiers) : nil)
  }
}

/// Colors of the code editor (syntax highlighting).
enum EditorTheme: String, CaseIterable, Identifiable {
  case standard, contrast, muted
  var id: String { rawValue }
  var label: String {
    switch self {
    case .standard: return String(localized: "標準")
    case .contrast: return String(localized: "高コントラスト")
    case .muted: return String(localized: "控えめ")
    }
  }

  func color(_ token: SyntaxToken) -> NSColor {
    switch (self, token) {
    case (_, .plain): return .textColor
    case (.standard, .comment): return .systemGreen
    case (.standard, .string): return .systemRed
    case (.standard, .number): return .systemPurple
    case (.standard, .keyword): return .systemPink
    case (.standard, .function): return .systemBlue
    case (.contrast, .comment): return .systemGray
    case (.contrast, .string): return .systemOrange
    case (.contrast, .number): return .systemYellow
    case (.contrast, .keyword): return .systemTeal
    case (.contrast, .function): return .systemIndigo
    case (.muted, .comment): return .tertiaryLabelColor
    case (.muted, .string): return .systemBrown
    case (.muted, .number): return .secondaryLabelColor
    case (.muted, .keyword): return .labelColor
    case (.muted, .function): return .secondaryLabelColor
    case (.standard, .type): return .systemTeal
    case (.standard, .constant): return .systemOrange
    case (.standard, .property): return .systemCyan
    case (.contrast, .type): return .systemGreen
    case (.contrast, .constant): return .systemPink
    case (.contrast, .property): return .systemBlue
    case (.muted, .type): return .labelColor
    case (.muted, .constant): return .systemBrown
    case (.muted, .property): return .secondaryLabelColor
    }
  }
}

/// The Agent on the canvas: the tsugumi of the icon, a small dot, or nothing
/// (the Cards and wires still show what it wrote).
enum AgentAvatar: String, CaseIterable, Identifiable {
  case bird, dot, none
  var id: String { rawValue }
  var label: String {
    switch self {
    case .bird: String(localized: "鶫")
    case .dot: String(localized: "点（控えめ）")
    case .none: String(localized: "表示しない")
    }
  }
}
