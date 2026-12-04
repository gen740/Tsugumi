import Foundation

/// The chat composer's slash commands: what `/` offers and how a line names one.
struct SlashCommand: Identifiable, Equatable {
  enum Name: String { case compact, run, model }
  let name: Name
  /// The command with its optional argument, as the picker shows it.
  let usage: String
  let description: String
  var id: String { name.rawValue }

  static var all: [SlashCommand] {
    [
      SlashCommand(name: .compact, usage: String(localized: "/compact [焦点]"),
                   description: String(localized: "会話を要約して短くする。焦点を書くと、要約で重く扱う点になる")),
      SlashCommand(name: .run, usage: String(localized: "/run [workflow|experiment]"),
                   description: String(localized: "開始 Card から実行する。experiment は保存済みの入出力を再利用する")),
      SlashCommand(name: .model, usage: String(localized: "/model [名前]"),
                   description: String(localized: "モデルの一覧を出す。名前を書くとこの会話のモデルに切り替える")),
    ]
  }

  /// The command a sent line names, with its argument; nil for other text
  /// (a path such as /Users/... is a message, not a command).
  static func parse(_ text: String) -> (name: Name, argument: String)? {
    let line = text.trimmingCharacters(in: .whitespacesAndNewlines)
    guard line.hasPrefix("/") else { return nil }
    let body = line.dropFirst()
    let word = body.prefix { $0.isLetter && $0.isASCII && $0.isLowercase }
    let rest = body.dropFirst(word.count)
    guard let name = Name(rawValue: String(word)), rest.isEmpty || rest.first!.isWhitespace else { return nil }
    return (name, rest.trimmingCharacters(in: .whitespacesAndNewlines))
  }

  /// The commands offered while the first word of the input is typed after `/`.
  static func candidates(_ text: String) -> [SlashCommand] {
    guard text.hasPrefix("/") else { return [] }
    let typed = text.dropFirst()
    guard typed.allSatisfy({ $0.isLetter && $0.isASCII && $0.isLowercase }) else { return [] }
    return all.filter { $0.name.rawValue.hasPrefix(typed) }
  }
}
