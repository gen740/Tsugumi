import Foundation
import Testing
import TsugumiTestSupport
@testable import TsugumiApp
@testable import TsugumiLauncher

@Test func versionsCompareByTheirNumbers() {
  #expect(UpdateCheck.components("v0.1.0") == [0, 1, 0] && UpdateCheck.components("1.2.3") == [1, 2, 3])
  #expect(UpdateCheck.components("1.2") == nil && UpdateCheck.components("1.2.3-rc1") == nil && UpdateCheck.components("v1..3") == nil)
  #expect(UpdateCheck.isNewer("v0.10.0", than: "0.9.9"))
  #expect(UpdateCheck.isNewer("v1.0.0", than: "0.99.99"))
  #expect(!UpdateCheck.isNewer("v0.1.0", than: "0.1.0"))
  #expect(!UpdateCheck.isNewer("v0.1.0", than: "0.2.0"))
  #expect(!UpdateCheck.isNewer("nightly", than: "0.1.0"))
}

private func release(tag: String, draft: Bool = false, prerelease: Bool = false, assets: [String]) -> Data {
  let list = assets.map { ["name": $0, "browser_download_url": "https://github.com/gen740/Tsugumi/releases/download/\(tag)/\($0)"] }
  return try! JSONSerialization.data(withJSONObject: ["tag_name": tag, "draft": draft, "prerelease": prerelease,
                                                      "html_url": "https://github.com/gen740/Tsugumi/releases/tag/\(tag)",
                                                      "assets": list])
}

@Test func candidatesAreExplicitAndSupersededByTheirStableRelease() throws {
  let assets = ["Tsugumi.zip", "Tsugumi.zip.sha256"]
  let stable = release(tag: "v0.2.0", assets: assets)
  let rc = release(tag: "v0.2.0-rc.10", prerelease: true, assets: assets)
  func list(_ releases: [Data]) -> Data {
    Data(("[" + releases.map { String(decoding: $0, as: UTF8.self) }.joined(separator: ",") + "]").utf8)
  }
  let candidates = [
    rc, release(tag: "v0.2.0-rc.9", prerelease: true, assets: assets),
    release(tag: "v0.2.0-rc.11", draft: true, prerelease: true, assets: assets),
    release(tag: "v0.2.0-rc.12", prerelease: true, assets: ["Tsugumi.zip"]),
    release(tag: "v0.2.0-rc.0", prerelease: true, assets: assets),
    release(tag: "v0.3.0-beta.1", prerelease: true, assets: assets),
    release(tag: "v0.1.0", assets: assets)
  ]
  for current in ["0.1.0", "0.2.0-rc.9"] {
    #expect(try UpdateCheck.candidateOffer(list(candidates), current: current)?.version == "0.2.0-rc.10")
  }
  for current in ["0.2.0-rc.10", "0.2.0", "0.3.0"] {
    #expect(try UpdateCheck.candidateOffer(list(candidates), current: current) == nil)
  }
  #expect(try UpdateCheck.candidateOffer(list(candidates + [stable]), current: "0.1.0") == nil)
  #expect(try UpdateCheck.candidateOffer(list([stable] + candidates), current: "0.1.0") == nil)
  #expect(try UpdateCheck.offer(rc, current: "0.1.0") == nil)
  #expect(try UpdateCheck.offer(stable, current: "0.2.0-rc.10")?.version == "0.2.0")
}

@Test func aNewerReleaseWithTheAppAndItsChecksumIsOffered() throws {
  let both = ["Tsugumi.zip", "Tsugumi.zip.sha256"]
  let offer = try #require(try UpdateCheck.offer(release(tag: "v0.2.0", assets: both), current: "0.1.0"))
  #expect(offer.version == "0.2.0")
  #expect(offer.zip.lastPathComponent == "Tsugumi.zip" && offer.checksum.lastPathComponent == "Tsugumi.zip.sha256")
  // the same or an older version, drafts, pre-releases and releases lacking a file are not
  #expect(try UpdateCheck.offer(release(tag: "v0.1.0", assets: both), current: "0.1.0") == nil)
  #expect(try UpdateCheck.offer(release(tag: "v0.2.0", draft: true, assets: both), current: "0.1.0") == nil)
  #expect(try UpdateCheck.offer(release(tag: "v0.2.0", prerelease: true, assets: both), current: "0.1.0") == nil)
  #expect(try UpdateCheck.offer(release(tag: "v0.2.0", assets: ["Tsugumi.zip"]), current: "0.1.0") == nil)
}

@Test func checksumsAreReadFromShasumLines() throws {
  let h = String(repeating: "ab", count: 32)
  #expect(UpdateCheck.checksum(in: "\(h)  Tsugumi.zip\n", for: "Tsugumi.zip") == h)
  #expect(UpdateCheck.checksum(in: "\(h.uppercased()) *Tsugumi.zip", for: "Tsugumi.zip") == nil)
  #expect(UpdateCheck.checksum(in: h, for: "Tsugumi.zip") == nil)
  #expect(UpdateCheck.checksum(in: "\(h)  Other.zip", for: "Tsugumi.zip") == nil)
  #expect(UpdateCheck.checksum(in: "abc  Tsugumi.zip", for: "Tsugumi.zip") == nil)
  let file = testTemporaryDirectory.appendingPathComponent("tsugumi-sha-\(UUID().uuidString)")
  defer { try? FileManager.default.removeItem(at: file) }
  try Data("abc".utf8).write(to: file)
  #expect(try UpdateCheck.sha256(of: file) == "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad")
}

@Test func onlyTheReleaseOfTheSameAppAndVersionIsInstalled() throws {
  let app = testTemporaryDirectory.appendingPathComponent("tsugumi-update-\(UUID().uuidString)/Tsugumi.app")
  defer { try? FileManager.default.removeItem(at: app.deletingLastPathComponent()) }
  try FileManager.default.createDirectory(at: app.appendingPathComponent("Contents"), withIntermediateDirectories: true)
  func write(_ info: [String: String]) throws {
    try (info as NSDictionary).write(to: app.appendingPathComponent("Contents/Info.plist"))
  }
  let good = ["CFBundleIdentifier": "app.tsugumi.Tsugumi", "TsugumiChannel": "release", "CFBundleShortVersionString": "0.2.0"]
  try write(good)
  try UpdateCheck.checkBundle(app, version: "0.2.0", bundleID: "app.tsugumi.Tsugumi")
  #expect(throws: UpdateCheck.Problem.self) { try UpdateCheck.checkBundle(app, version: "0.3.0", bundleID: "app.tsugumi.Tsugumi") }
  #expect(throws: UpdateCheck.Problem.self) { try UpdateCheck.checkBundle(app, version: "0.2.0", bundleID: "app.tsugumi.Tsugumi.dev") }
  var candidate = good
  candidate["TsugumiReleaseVersion"] = "0.2.0-rc.2"
  try write(candidate)
  try UpdateCheck.checkBundle(app, version: "0.2.0-rc.2", bundleID: "app.tsugumi.Tsugumi")
  for version in ["0.2.0", "0.2.0-rc.3"] {
    #expect(throws: UpdateCheck.Problem.self) { try UpdateCheck.checkBundle(app, version: version, bundleID: "app.tsugumi.Tsugumi") }
  }
  var dev = good
  dev["TsugumiChannel"] = "dev"
  try write(dev)
  #expect(throws: UpdateCheck.Problem.self) { try UpdateCheck.checkBundle(app, version: "0.2.0", bundleID: "app.tsugumi.Tsugumi") }
}

@MainActor @Test func devAndReleaseBuildsKeepTheirVMsApart() throws {
  // (supportDirectory follows TSUGUMI_SUPPORT_DIR, which the test runner sets)
  #expect(AppChannel.release.supportFolderName == "Tsugumi")
  #expect(AppChannel.dev.supportFolderName == "Tsugumi-dev")
  // a bundle without TsugumiChannel (swift run, tests) is dev
  #expect(AppChannel(bundle: Bundle(for: BundleToken.self)) == .dev)
  // a dev build never updates itself
  #expect(Updater(channel: .dev).unavailable != nil)
  // and offers no update check in the app menu
  #expect(Updater(channel: .dev).developmentBuild)
}

private final class BundleToken {}

@Test func updateSignatureRequiresTheInstalledCodeIdentity() throws {
  let installed = URL(fileURLWithPath: "/usr/bin/true")
  try UpdateCheck.checkSignature(installed, replacing: installed)
  #expect(throws: UpdateCheck.Problem.self) {
    try UpdateCheck.checkSignature(URL(fileURLWithPath: "/usr/bin/false"), replacing: installed)
  }
}
