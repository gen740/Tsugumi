import Foundation
import TsugumiRPC

public struct McpConnection: Identifiable, Sendable {
  public enum Action: Sendable { case approve, refuse, revoke }
  public let id: String
  public let clientId: String
  public let redirectUri: String
  public let matchCode: String?
  public var actions: [Action] { matchCode == nil ? [.revoke] : [.approve, .refuse] }

  public static func list() async throws -> [McpConnection] {
    let reply: Tsugumi_Host_McpConnectionsT = try await CoreHostClient.shared.hostCall(
      .mcpconnectionsrequest, Tsugumi_Host_McpConnectionsRequestT())
    return rows(reply)
  }

  func request(for action: Action) -> Tsugumi_Host_McpConnectionActionRequestT {
    let request = Tsugumi_Host_McpConnectionActionRequestT()
    request.id = id
    switch action {
    case .approve: request.action = .approve
    case .refuse: request.action = .refuse
    case .revoke: request.action = .revoke
    }
    return request
  }

  public func perform(_ action: Action) async throws -> [McpConnection] {
    let reply: Tsugumi_Host_McpConnectionsT = try await CoreHostClient.shared.hostCall(
      .mcpconnectionactionrequest, request(for: action))
    return Self.rows(reply)
  }

  private static func rows(_ reply: Tsugumi_Host_McpConnectionsT) -> [McpConnection] {
    reply.connections.compactMap { row in
      guard let row else { return nil }
      return McpConnection(id: row.id, clientId: row.clientId, redirectUri: row.redirectUri, matchCode: row.pending ? row.matchCode : nil)
    }
  }
}
