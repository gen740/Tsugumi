import Testing
@testable import TsugumiApp

@Test func artifactArchiveKeepsRelativePathsAcrossSharedDirectories() throws {
  let paths = try ArtifactBulkDownload.memberPaths(["report.csv", "plots/a.png", "plots/b.png"])
  #expect(paths == [["report.csv"], ["plots", "a.png"], ["plots", "b.png"]])
}

@Test(arguments: [
  ["/report.csv"],
  ["../report.csv"],
  ["a//report.csv"],
  ["a\\report.csv"],
  ["tables", "tables/report.csv"],
  ["report.csv", "report.csv"],
  ["plots/a.png", "Plots/b.png"],
  ["caf\u{00E9}.csv", "cafe\u{0301}.csv"],
])
func artifactArchiveRejectsUnsafeOrAliasedPaths(paths: [String]) {
  #expect(throws: ArtifactBulkDownload.Failure.self) {
    try ArtifactBulkDownload.memberPaths(paths)
  }
}
