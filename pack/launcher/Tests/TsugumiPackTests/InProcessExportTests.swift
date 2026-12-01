import Foundation
import Testing
@testable import TsugumiPack

/// A Card run package in a temporary directory with the libraries its SDK
/// would build.
private func package(_ name: String, libraries: [String]) throws -> URL {
  let root = FileManager.default.temporaryDirectory
    .appendingPathComponent("tsugumi-pack-tests-\(UUID().uuidString)-\(name)", isDirectory: true)
  let lib = root.appendingPathComponent("lib", isDirectory: true)
  try FileManager.default.createDirectory(at: lib, withIntermediateDirectories: true)
  for library in libraries {
    try Data("image".utf8).write(to: lib.appendingPathComponent(library))
  }
  return root
}

/// What the C++ and Rust SDKs build for a Card without tools.
private func inprocessCard(_ name: String) throws -> URL {
  try package(name, libraries: ["card.so", "card.inprocess.so"])
}

/// What the Go SDK builds: no in-process library.
private func goCard(_ name: String) throws -> URL {
  try package(name, libraries: ["card.so", "go-card.so"])
}

private func refusal(_ cards: [(card: String, packages: [URL])]) -> String? {
  do {
    try checkInProcessExport(cards)
    return nil
  } catch {
    return error.localizedDescription
  }
}

@Test func inProcessExportAcceptsCardsThatAllProvideInprocessLibraries() throws {
  let cards = [
    (card: "filter", packages: [try inprocessCard("filter")]),
    (card: "convert", packages: [try inprocessCard("a"), try inprocessCard("b")]),
  ]
  #expect(refusal(cards) == nil)
}

@Test func inProcessExportRefusesAGoCardByName() throws {
  #expect(refusal([(card: "normalize", packages: [try goCard("normalize")])]) == """
    In-process mode loads every Card into one process, but these Cards do not provide lib/card.inprocess.so: \
    normalize. Use the normal export (without --in-process).
    """)
}

@Test func inProcessExportRefusesAMixedProjectNamingEveryCardWithout() throws {
  let cards = [
    (card: "cpp", packages: [try inprocessCard("cpp")]),
    (card: "go", packages: [try goCard("go")]),
    (card: "python", packages: [try package("python", libraries: ["card.so"])]),
    // One implementation without the library is enough to keep a Card out.
    (card: "variants", packages: [try inprocessCard("v1"), try goCard("v2")]),
  ]
  let message = refusal(cards)
  #expect(message?.contains(": go, python, variants. Use the normal export (without --in-process).") == true)
  #expect(message?.contains("cpp") == false)
}
