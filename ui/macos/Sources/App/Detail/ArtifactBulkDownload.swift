import Foundation
import TsugumiRPC

/// Saves a Card's available artifacts without modifying the host's sealed trees.
enum ArtifactBulkDownload {
  struct Result {
    var included = 0
    var skipped = 0
  }

  enum Failure: LocalizedError {
    case invalidPath
    case collision(String)
    case zipFailed(Int32)

    var errorDescription: String? {
      switch self {
      case .invalidPath: return String(localized: "成果物のパスが無効です。")
      case .collision(let path): return String(localized: "成果物のパスが重複しています: \(path)")
      case .zipFailed(let status): return String(localized: "ZIP を作成できませんでした（終了コード \(status)）。")
      }
    }
  }

  static func save(rpc: RPCClient, card: [String], to destination: URL) async throws -> Result {
    let files = FileManager.default
    // Place the archive on the destination volume so publishing it is one rename.
    let staging = try files.url(for: .itemReplacementDirectory, in: .userDomainMask,
                                appropriateFor: destination.deletingLastPathComponent(), create: true)
    defer { try? files.removeItem(at: staging) }
    let contents = staging.appendingPathComponent("contents", isDirectory: true)
    try files.createDirectory(at: contents, withIntermediateDirectories: false)

    var result = Result()
    var cursor: String?
    repeat {
      try Task.checkCancellation()
      let page = try await rpc.history(card: card, artifactsOnly: true, cursor: cursor, limit: 100)
      for run in page.runs.compactMap({ $0?.status.runId }) {
        let artifacts = try await rpc.artifacts(runId: run, card: card)
        for artifact in artifacts {
          try Task.checkCancellation()
          if artifact.broken == true {
            result.skipped += 1
          } else {
            try await stage(artifact, run: run, rpc: rpc, in: contents)
            result.included += 1
          }
        }
      }
      cursor = page.nextCursor
    } while cursor != nil

    guard result.included > 0 else { return result }
    let archive = staging.appendingPathComponent("artifacts.zip")
    try await zip(contents, to: archive)
    try Task.checkCancellation()
    if rename(archive.path, destination.path) != 0 {
      throw POSIXError(POSIXErrorCode(rawValue: errno) ?? .EIO)
    }
    return result
  }

  private static func stage(_ artifact: Tsugumi_RPC_ArtifactInfoT, run: String, rpc: RPCClient,
                            in contents: URL) async throws {
    guard Int64(run).map({ $0 > 0 && String($0) == run }) == true,
          artifact.runId == run, UUID(uuidString: artifact.artifactId) != nil else { throw Failure.invalidPath }
    let folder = contents.appendingPathComponent(run, isDirectory: true)
      .appendingPathComponent(artifact.artifactId, isDirectory: true)
    let members = artifact.members.compactMap { $0 }
    let paths = try memberPaths(members.map(\.path))
    let files = FileManager.default
    try files.createDirectory(at: folder, withIntermediateDirectories: true)
    for (member, components) in Swift.zip(members, paths) {
      try Task.checkCancellation()
      let file = components.reduce(folder) { $0.appendingPathComponent($1) }
      try files.createDirectory(at: file.deletingLastPathComponent(), withIntermediateDirectories: true)
      try Data().write(to: file, options: .withoutOverwriting)
      let output = try FileHandle(forWritingTo: file)
      defer { try? output.close() }
      try await copy(rpc: rpc, artifactID: artifact.artifactId, member: member, to: output)
    }
  }

  /// Detect aliases on the staging volume before any file in the artifact is copied.
  static func memberPaths(_ paths: [String]) throws -> [[String]] {
    var entries: [String: (name: String, directory: Bool)] = [:]
    return try paths.map { path in
      let parts = path.components(separatedBy: "/")
      guard !path.contains("\\"), !path.unicodeScalars.contains(where: { $0.value < 32 }),
            parts.allSatisfy({ !$0.isEmpty && $0 != "." && $0 != ".." }) else {
        throw Failure.invalidPath
      }
      var prefix = ""
      for (index, component) in parts.enumerated() {
        prefix += "/" + component
        let key = prefix.precomposedStringWithCanonicalMapping.folding(options: .caseInsensitive, locale: nil)
        let directory = index < parts.count - 1
        if let previous = entries[key],
           !previous.directory || !directory || !previous.name.utf8.elementsEqual(prefix.utf8) {
          throw Failure.collision(path)
        }
        entries[key] = (prefix, directory)
      }
      return parts
    }
  }

  private static func copy(rpc: RPCClient, artifactID: String, member: Tsugumi_RPC_ArtifactMemberT,
                           to output: FileHandle) async throws {
    var offset: UInt64 = 0
    while true {
      try Task.checkCancellation()
      let request = Tsugumi_RPC_ArtifactReadRequestT()
      request.artifactId = artifactID
      request.member = member.path
      request.offset = offset
      let page: Tsugumi_RPC_FileContentT = try await rpc.call(.artifactreadrequest, request)
      guard page.hash == member.hash else {
        throw RPCFailure(kind: .integrityError, diagnostic: String(localized: "読み込み中に成果物が変更されました。"))
      }
      try output.write(contentsOf: Data(page.bytes))
      if page.eof == true { return }
      guard let next = page.nextOffset, next > offset else { throw RPCError.protocolViolation("Artifact read did not advance") }
      offset = next
    }
  }

  private static func zip(_ contents: URL, to archive: URL) async throws {
    let process = Process()
    // The system tar ZIP writer records UTF-8 filenames and handles large entries.
    let runs = try FileManager.default.contentsOfDirectory(atPath: contents.path).sorted()
    process.executableURL = URL(fileURLWithPath: "/usr/bin/tar")
    process.currentDirectoryURL = contents
    process.arguments = ["--no-mac-metadata", "--format", "zip", "-cf", archive.path, "--"] + runs
    process.environment = ["LC_ALL": "en_US.UTF-8"]
    process.standardOutput = FileHandle.nullDevice
    process.standardError = FileHandle.nullDevice
    try await withCheckedThrowingContinuation { (continuation: CheckedContinuation<Void, Error>) in
      process.terminationHandler = { process in
        if process.terminationStatus == 0 {
          continuation.resume()
        } else {
          continuation.resume(throwing: Failure.zipFailed(process.terminationStatus))
        }
      }
      do { try process.run() }
      catch { continuation.resume(throwing: error) }
    }
  }
}
