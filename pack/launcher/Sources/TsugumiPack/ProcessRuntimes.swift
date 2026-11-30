import Foundation

/// What a Card package's SDK declares about the runtimes its libraries load,
/// in share/tsugumi/runtime.json (tsugumi-kit docs/sdk-contract.md).
struct RuntimeMetadata: Decodable {
  /// A runtime loaded from store paths; Cards declaring the same name share
  /// one bundled copy in fast mode.
  struct Runtime: Decodable {
    let name: String
    let roots: Set<String>
  }
  /// A library of the package that embeds a runtime a process can hold only
  /// once.
  struct SingleInstanceRuntime: Decodable {
    let name: String
    let library: String
  }

  var runtimes: [Runtime] = []
  var singleInstanceRuntimes: [SingleInstanceRuntime] = []

  init() {}

  init(from decoder: Decoder) throws {
    let container = try decoder.container(keyedBy: CodingKeys.self)
    runtimes = try container.decodeIfPresent([Runtime].self, forKey: .runtimes) ?? []
    singleInstanceRuntimes =
      try container.decodeIfPresent([SingleInstanceRuntime].self, forKey: .singleInstanceRuntimes) ?? []
  }

  private enum CodingKeys: String, CodingKey { case runtimes, singleInstanceRuntimes }

  static func read(_ package: URL) throws -> RuntimeMetadata {
    let file = package.appendingPathComponent("share/tsugumi/runtime.json")
    guard FileManager.default.fileExists(atPath: file.path) else { return RuntimeMetadata() }
    return try JSONDecoder().decode(Self.self, from: Data(contentsOf: file))
  }
}

/// The runtimes the exported Cards bring into one process. Fast mode loads
/// every Card library into the app's process: Cards that declare the same
/// shared runtime must agree on its roots, and a single-instance runtime may
/// be loaded by one library of one Card only.
struct ProcessRuntimes {
  let mode: PackedExecutionMode
  private var shared: [String: (roots: Set<String>, card: String)] = [:]
  private var singleInstance: [String: (image: String, card: String)] = [:]

  init(mode: PackedExecutionMode) { self.mode = mode }

  /// The store roots of the shared runtimes to bundle once.
  var sharedRoots: Set<String> { Set(shared.values.flatMap(\.roots)) }

  /// Records the run packages of one Card whose build closure is `closure`.
  mutating func add(card: String, packages: [URL], closure: Set<String>) throws {
    var declared = Set<String>()
    for package in packages {
      let metadata = try RuntimeMetadata.read(package)
      for runtime in metadata.runtimes {
        guard !runtime.name.isEmpty, !runtime.roots.isEmpty, runtime.roots.isSubset(of: closure) else {
          throw PackError("Invalid runtime metadata for \(runtime.name) in \(package.path)")
        }
        declared.insert(runtime.name)
        try share(runtime, card: card)
      }
      var images = try metadata.singleInstanceRuntimes.map { runtime in
        (name: runtime.name, image: try Self.library(runtime, in: package))
      }
      // go-card.so is the Go SDK's payload, which embeds the Go runtime.
      let goLibrary = package.appendingPathComponent("lib/go-card.so")
      let goImage = goLibrary.resolvingSymlinksInPath().path
      if FileManager.default.fileExists(atPath: goLibrary.path), !images.contains(where: { $0.image == goImage }) {
        images.append((name: "go", image: goImage))
      }
      for (name, image) in images where mode == .fast {
        // Each Card's closure is installed separately, so even the same store
        // library is a second instance when two Cards load it.
        if let prior = singleInstance[name], prior.card != card || prior.image != image {
          let owners = prior.card == card ? "Card \(card)" : "Cards \(prior.card) and \(card)"
          throw PackError("Fast mode can load only one library with the single-instance \(name) runtime (\(owners))")
        }
        singleInstance[name] = (image, card)
      }
    }
    if mode == .fast {
      for runtime in Self.sdkRuntimes(in: closure) where !declared.contains(runtime.name) {
        try share(runtime, card: card)
      }
    }
  }

  private mutating func share(_ runtime: RuntimeMetadata.Runtime, card: String) throws {
    guard mode == .fast else { return }
    if let prior = shared[runtime.name], prior.roots != runtime.roots {
      throw PackError("Fast mode cannot share conflicting \(runtime.name) runtimes (Cards \(prior.card) and \(card))")
    }
    shared[runtime.name] = (runtime.roots, card)
  }

  private static func library(_ runtime: RuntimeMetadata.SingleInstanceRuntime, in package: URL) throws -> String {
    let base = package.standardizedFileURL.path
    let library = package.appendingPathComponent(runtime.library).standardizedFileURL.path
    guard !runtime.name.isEmpty, !runtime.library.hasPrefix("/"), library.hasPrefix(base + "/"),
          FileManager.default.fileExists(atPath: library) else {
      throw PackError("Invalid single-instance runtime metadata for \(runtime.name) in \(package.path)")
    }
    return URL(fileURLWithPath: library).resolvingSymlinksInPath().path
  }

  // The Kit's native shims own process-wide runtime state. Keep the shims and
  // their dependencies together even when the package emits no descriptor.
  private static func sdkRuntimes(in roots: Set<String>) -> [RuntimeMetadata.Runtime] {
    let shims = [
      "tsugumi-java-vm": "java", "tsugumi-julia-process": "julia",
      "tsugumi-node-process": "node", "tsugumi-r-process": "r",
      "tsugumi-ruby-process": "ruby",
    ]
    return roots.sorted().compactMap { root in
      let outputName = URL(fileURLWithPath: root).lastPathComponent.split(separator: "-", maxSplits: 1).last
      if let outputName, let name = shims[String(outputName)] {
        return RuntimeMetadata.Runtime(name: name, roots: [root])
      }
      if FileManager.default.fileExists(atPath: root + "/share/dotnet/host/fxr") {
        return RuntimeMetadata.Runtime(name: "dotnet", roots: [root])
      }
      return nil
    }
  }
}
