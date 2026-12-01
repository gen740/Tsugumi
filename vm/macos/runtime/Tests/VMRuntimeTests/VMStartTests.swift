import Foundation
import TsugumiFiles
import XCTest

@testable import TsugumiVMRuntime
import TsugumiVMTypes

final class VMStartTests: XCTestCase {
  /// Binary cache settings that cannot be read fail the start like any other
  /// start error: no image is installed, no disk is made and the state says why.
  func testUnreadableCacheSettingsFailTheStart() async throws {
    let root = FileManager.default.temporaryDirectory.appendingPathComponent(UUID().uuidString)
    defer { try? FileManager.default.removeItem(at: root) }
    let imageDirectory = root.appendingPathComponent("image")
    try FileManager.default.createDirectory(at: imageDirectory, withIntermediateDirectories: true)
    try Data("archive".utf8).write(to: imageDirectory.appendingPathComponent("tsugumi-vm.tar.gz"))
    var manifest = Tsugumi_VMImage_ManifestT()
    manifest.identity = "guest-definition"
    manifest.system = "aarch64-linux"
    manifest.revision = "commit"
    try flatBytes(fileId: "TSVI") { Tsugumi_VMImage_Manifest.pack(&$0, obj: &manifest) }
      .write(to: imageDirectory.appendingPathComponent(VMImage.manifestName))
    let image = try XCTUnwrap(VMImage(directory: imageDirectory))

    let vm = SharedVM(directory: root.appendingPathComponent("vm"))
    let problem = "The binary cache settings cannot be read: binary-caches.bin cannot be read. Save them again in Settings."
    do {
      try await vm.start(image: image, resources: VMResources(cpus: 1, memoryGiB: 1, storeGiB: 1),
                         cacheConfiguration: "", cacheNetrc: "", cacheProblem: problem)
      XCTFail("the VM started with unreadable cache settings")
    } catch LauncherError.startFailed(let reason, _) {
      XCTAssertEqual(reason, problem)
    }
    guard case .failed(let shown) = vm.state else { return XCTFail("state: \(vm.state)") }
    XCTAssertTrue(shown.contains(problem), shown)
    XCTAssertFalse(FileManager.default.fileExists(atPath: vm.storeImage.path))
  }
}
