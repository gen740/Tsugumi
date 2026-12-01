import Foundation

/// A Card run package's library, which every packed mode can load.
let cardLibrary = "lib/card.so"

/// The library a Card's build output provides when it may be loaded into one
/// process together with other Cards' in-process libraries (Card ABI). Its
/// presence is the whole statement; the exporter never loads Card code to
/// decide.
let inprocessLibrary = "lib/card.inprocess.so"

/// In-process mode loads every Card into the app's process. It needs an in-process
/// library from every implementation of every Card, and refuses the export
/// otherwise, naming the Cards.
func checkInProcessExport(_ cards: [(card: String, packages: [URL])]) throws {
  let missing = cards.filter { card in
    card.packages.contains { !FileManager.default.fileExists(atPath: $0.appendingPathComponent(inprocessLibrary).path) }
  }.map(\.card)
  guard missing.isEmpty else {
    throw PackError("""
      In-process mode loads every Card into one process, but these Cards do not provide \(inprocessLibrary): \
      \(missing.joined(separator: ", ")). Use the normal export (without --in-process).
      """)
  }
}
