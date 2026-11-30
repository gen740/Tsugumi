import Foundation
import Testing
@testable import TsugumiPack

/// A Card run package in a temporary directory, with the libraries and the
/// runtime metadata its SDK would write.
private func package(_ name: String, libraries: [String] = ["main.so"], metadata: String? = nil) throws -> URL {
  let root = FileManager.default.temporaryDirectory
    .appendingPathComponent("tsugumi-pack-tests-\(UUID().uuidString)-\(name)", isDirectory: true)
  let lib = root.appendingPathComponent("lib", isDirectory: true)
  try FileManager.default.createDirectory(at: lib, withIntermediateDirectories: true)
  for library in libraries {
    try Data("image".utf8).write(to: lib.appendingPathComponent(library))
  }
  if let metadata {
    let share = root.appendingPathComponent("share/tsugumi", isDirectory: true)
    try FileManager.default.createDirectory(at: share, withIntermediateDirectories: true)
    try Data(metadata.utf8).write(to: share.appendingPathComponent("runtime.json"))
  }
  return root
}

/// What the Go SDK writes beside its payload.
private let goMetadata = #"{"runtimes":[],"singleInstanceRuntimes":[{"name":"go","library":"lib/go-card.so"}]}"#

private func goPackage(_ name: String) throws -> URL {
  try package(name, libraries: ["main.so", "go-card.so"], metadata: goMetadata)
}

private func message(_ body: () throws -> Void) -> String? {
  do {
    try body()
    return nil
  } catch {
    return error.localizedDescription
  }
}

@Test func goCardLoadsAloneInFastMode() throws {
  var runtimes = ProcessRuntimes(mode: .fast)
  try runtimes.add(card: "go", packages: [try goPackage("go")], closure: [])
  #expect(runtimes.sharedRoots.isEmpty)
}

@Test func twoGoCardsAreRejectedInFastMode() throws {
  var runtimes = ProcessRuntimes(mode: .fast)
  try runtimes.add(card: "first", packages: [try goPackage("first")], closure: [])
  let failure = message { try runtimes.add(card: "second", packages: [try goPackage("second")], closure: []) }
  #expect(failure == "Fast mode can load only one library with the single-instance go runtime (Cards first and second)")
}

@Test func twoCardsSharingOneGoLibraryAreRejectedInFastMode() throws {
  let shared = try goPackage("shared")
  var runtimes = ProcessRuntimes(mode: .fast)
  try runtimes.add(card: "first", packages: [shared], closure: [])
  #expect(message { try runtimes.add(card: "second", packages: [shared], closure: []) } != nil)
}

@Test func oneCardWithTwoGoImplementationsIsRejectedInFastMode() throws {
  var runtimes = ProcessRuntimes(mode: .fast)
  let failure = message {
    try runtimes.add(card: "both", packages: [try goPackage("a"), try goPackage("b")], closure: [])
  }
  #expect(failure == "Fast mode can load only one library with the single-instance go runtime (Card both)")
}

@Test func twoGoCardsRunInSeparateProcessesByDefault() throws {
  var runtimes = ProcessRuntimes(mode: .resident)
  try runtimes.add(card: "first", packages: [try goPackage("first")], closure: [])
  try runtimes.add(card: "second", packages: [try goPackage("second")], closure: [])
  #expect(runtimes.sharedRoots.isEmpty)
}

@Test func goPayloadWithoutMetadataIsStillSingleInstance() throws {
  var runtimes = ProcessRuntimes(mode: .fast)
  try runtimes.add(card: "first", packages: [try package("first", libraries: ["main.so", "go-card.so"])], closure: [])
  #expect(message {
    try runtimes.add(card: "second", packages: [try package("second", libraries: ["main.so", "go-card.so"])], closure: [])
  } != nil)
}

@Test func cppCardsDeclareNoRuntime() throws {
  var runtimes = ProcessRuntimes(mode: .fast)
  try runtimes.add(card: "cpp", packages: [try package("cpp")], closure: [])
  try runtimes.add(card: "go", packages: [try goPackage("go")], closure: [])
  try runtimes.add(card: "cpp2", packages: [try package("cpp2")], closure: [])
  #expect(runtimes.sharedRoots.isEmpty)
}

/// A Card whose SDK embeds Python in a Go payload: what matters is what the
/// build output declares, whatever its sources are written in.
@Test func cardMixingRuntimesFollowsItsMetadata() throws {
  let python = "/nix/store/00000000000000000000000000000000-python3"
  let mixed = try package("mixed", libraries: ["main.so", "payload.so"], metadata: """
    {"runtimes":[{"name":"python","roots":["\(python)"]}],
     "singleInstanceRuntimes":[{"name":"go","library":"lib/payload.so"}]}
    """)
  var runtimes = ProcessRuntimes(mode: .fast)
  try runtimes.add(card: "mixed", packages: [mixed], closure: [python])
  try runtimes.add(card: "cpp", packages: [try package("cpp")], closure: [])
  #expect(runtimes.sharedRoots == [python])
  #expect(message { try runtimes.add(card: "go", packages: [try goPackage("go")], closure: []) } != nil)
}

@Test func singleInstanceLibraryMustBeInsideItsPackage() throws {
  let outside = try package("outside", metadata: #"{"singleInstanceRuntimes":[{"name":"go","library":"../escape.so"}]}"#)
  let missing = try package("missing", metadata: #"{"singleInstanceRuntimes":[{"name":"go","library":"lib/go-card.so"}]}"#)
  for bad in [outside, missing] {
    var runtimes = ProcessRuntimes(mode: .fast)
    #expect(message { try runtimes.add(card: "bad", packages: [bad], closure: []) }?
      .hasPrefix("Invalid single-instance runtime metadata for go") == true)
  }
}
