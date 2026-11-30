import Foundation
import TsugumiRPC

struct RecordedEnvironmentIdentity: Equatable {
  let run: String
  let id: String
}

/// Public history RPC only. Injectable readers keep paging and navigation testable without Nix.
@MainActor struct EnvironmentHistorySource {
  var environments: (Tsugumi_RPC_RunEnvironmentsRequestT) async throws -> Tsugumi_RPC_BuildEnvironmentPageT
  var paths: (Tsugumi_RPC_RunEnvironmentPathsRequestT) async throws -> Tsugumi_RPC_EnvironmentPathPageT
  var uses: (Tsugumi_RPC_RunEnvironmentUsesRequestT) async throws -> Tsugumi_RPC_EnvironmentUsePageT

  init(rpc: RPCClient) {
    var pages: [String: Task<Tsugumi_RPC_BuildEnvironmentPageT, Error>] = [:]
    var pathPages: [String: Task<Tsugumi_RPC_EnvironmentPathPageT, Error>] = [:]
    environments = { request in
      let key = "\(request.runId):\(request.offset ?? 0)"
      let task = pages[key] ?? Task { try await rpc.call(.runenvironmentsrequest, request) as Tsugumi_RPC_BuildEnvironmentPageT }
      pages[key] = task
      do { return try await task.value } catch { pages[key] = nil; throw error }
    }
    paths = { request in
      let key = "\(request.runId):\(request.environmentId):\(request.offset ?? 0):\(request.query ?? "")"
      let task = pathPages[key] ?? Task { try await rpc.call(.runenvironmentpathsrequest, request) as Tsugumi_RPC_EnvironmentPathPageT }
      pathPages[key] = task
      defer { pathPages[key] = nil }
      return try await task.value
    }
    uses = { try await rpc.call(.runenvironmentusesrequest, $0) }
  }

  init(environments: @escaping (Tsugumi_RPC_RunEnvironmentsRequestT) async throws -> Tsugumi_RPC_BuildEnvironmentPageT,
       paths: @escaping (Tsugumi_RPC_RunEnvironmentPathsRequestT) async throws -> Tsugumi_RPC_EnvironmentPathPageT,
       uses: @escaping (Tsugumi_RPC_RunEnvironmentUsesRequestT) async throws -> Tsugumi_RPC_EnvironmentUsePageT) {
    self.environments = environments; self.paths = paths; self.uses = uses
  }

  func page(run: String, offset: UInt64) async throws -> Tsugumi_RPC_BuildEnvironmentPageT {
    try Task.checkCancellation()
    let request = Tsugumi_RPC_RunEnvironmentsRequestT()
    request.runId = run; request.offset = offset; request.limit = 100
    let page = try await environments(request)
    try Task.checkCancellation()
    if let next = page.nextOffset, next <= offset { throw EnvironmentPageError.nonAdvancing }
    return page
  }

  func find(_ identity: RecordedEnvironmentIdentity) async throws -> Tsugumi_RPC_BuildEnvironmentT? {
    guard !identity.id.isEmpty else { return nil }
    var offset: UInt64? = 0
    while let current = offset {
      let result = try await page(run: identity.run, offset: current)
      if let found = result.environments.compactMap({ $0 }).first(where: { $0.id == identity.id }) { return found }
      offset = result.nextOffset
    }
    return nil
  }

  func paths(_ identity: RecordedEnvironmentIdentity, offset: UInt64, query: String) async throws -> Tsugumi_RPC_EnvironmentPathPageT {
    try Task.checkCancellation()
    let request = Tsugumi_RPC_RunEnvironmentPathsRequestT()
    request.runId = identity.run; request.environmentId = identity.id
    request.offset = offset; request.limit = 100; request.query = query
    let page = try await paths(request)
    try Task.checkCancellation()
    if let next = page.nextOffset, next <= offset { throw EnvironmentPageError.nonAdvancing }
    return page
  }

  func uses(_ identity: RecordedEnvironmentIdentity, offset: UInt64) async throws -> Tsugumi_RPC_EnvironmentUsePageT {
    try Task.checkCancellation()
    let request = Tsugumi_RPC_RunEnvironmentUsesRequestT()
    request.runId = identity.run; request.environmentId = identity.id; request.offset = offset; request.limit = 100
    let page = try await uses(request)
    try Task.checkCancellation()
    if let next = page.nextOffset, next <= offset { throw EnvironmentPageError.nonAdvancing }
    return page
  }

}

enum EnvironmentPageError: Error { case nonAdvancing }
