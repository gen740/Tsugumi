import Foundation
import TsugumiFiles
import TsugumiVMTypes
import XCTest

final class VMImageTests: XCTestCase {
  func testManifestIsRequiredAndIdentifiesTheImage() throws {
    let directory = FileManager.default.temporaryDirectory.appendingPathComponent(UUID().uuidString)
    try FileManager.default.createDirectory(at: directory, withIntermediateDirectories: true)
    defer { try? FileManager.default.removeItem(at: directory) }
    let payload = directory.appendingPathComponent("tsugumi-vm.tar.gz")
    try Data("archive".utf8).write(to: payload)
    let file = directory.appendingPathComponent(VMImage.manifestName)
    var manifest = Tsugumi_VMImage_ManifestT()
    manifest.identity = "guest-definition"
    manifest.system = "aarch64-linux"
    manifest.revision = "commit"
    let bytes = flatBytes(fileId: "TSVI") { Tsugumi_VMImage_Manifest.pack(&$0, obj: &manifest) }
    try bytes.prefix(8).write(to: file)
    XCTAssertNil(VMImage(directory: directory))
    try bytes.write(to: file)
    let image = try XCTUnwrap(VMImage(directory: directory))
    XCTAssertEqual(image.version, "guest-definition")
    try FileManager.default.removeItem(at: file)
    XCTAssertNil(VMImage(directory: directory))
  }
}
