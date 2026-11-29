import Foundation
@_exported import TsugumiVMTypes
import TsugumiAgentClient
import TsugumiRPC

/// Trusted binary caches belong to the human's VM settings, never a project.
/// hostd never returns a stored password, only `hasPassword`; `password` is a
/// new one typed here, and an empty one keeps what hostd stores.
public struct BinaryCache: Identifiable, Equatable, Sendable {
  public var id = UUID()
  public var name = ""
  public var url = ""
  public var publicKey = ""
  public var username = ""
  public var password = ""
  public var hasPassword = false
  public init() {}

  init(_ reply: Tsugumi_Host_BinaryCacheT) {
    id = UUID(uuidString: reply.id) ?? UUID()
    name = reply.name
    url = reply.url
    publicKey = reply.publicKey
    username = reply.username ?? ""
    hasPassword = reply.hasPassword
  }
}

public enum BinaryCaches {
  public static func load(support: URL) async throws -> [BinaryCache] {
    let reply: Tsugumi_Host_BinaryCachesT = try await CoreHostClient(support: support).hostCall(.binarycachesgetrequest, Tsugumi_Host_BinaryCachesGetRequestT())
    return reply.caches.compactMap { $0.map(BinaryCache.init) }
  }
  /// Stores the whole list and returns it as hostd stored it.
  public static func save(_ caches: [BinaryCache], support: URL) async throws -> [BinaryCache] {
    let request = Tsugumi_Host_BinaryCachesPutRequestT()
    request.caches = caches.map { cache in
      let edit = Tsugumi_Host_BinaryCacheEditT()
      edit.id = cache.id.uuidString.lowercased()
      edit.name = cache.name
      edit.url = cache.url
      edit.publicKey = cache.publicKey
      edit.username = cache.username
      edit.password = cache.password
      return edit
    }
    let reply: Tsugumi_Host_BinaryCachesT = try await CoreHostClient(support: support).hostCall(.binarycachesputrequest, request)
    return reply.caches.compactMap { $0.map(BinaryCache.init) }
  }
}

public struct CachePushTarget: Equatable, Sendable {
  public enum Kind: UInt8, CaseIterable, Sendable {
    case own, attic, cachix, nixCopy
  }

  public var kind: Kind = .own
  public var endpoint = ""
  public var cacheName = ""
  public private(set) var hasCredentials = false

  public init() {}

  private init(_ reply: Tsugumi_Host_CachePushTargetT) {
    kind = Kind(rawValue: reply.kind.rawValue) ?? .own
    endpoint = reply.endpoint ?? ""
    cacheName = reply.cacheName ?? ""
    hasCredentials = reply.hasCredentials
  }

  public static func load(support: URL) async throws -> Self {
    let reply: Tsugumi_Host_CachePushTargetT = try await CoreHostClient(support: support)
      .hostCall(.cachepushtargetgetrequest, Tsugumi_Host_CachePushTargetGetRequestT())
    return Self(reply)
  }

  public func save(
    support: URL, user: String = "", secret: String = "", clearCredentials: Bool = false
  ) async throws -> Self {
    let request = Tsugumi_Host_CachePushTargetPutRequestT()
    request.kind = Tsugumi_Host_CachePushKind(rawValue: kind.rawValue)!
    request.endpoint = endpoint
    request.cacheName = cacheName
    request.credentialUser = user
    request.credentialSecret = secret
    request.clearCredentials = clearCredentials
    let reply: Tsugumi_Host_CachePushTargetT = try await CoreHostClient(support: support)
      .hostCall(.cachepushtargetputrequest, request)
    return Self(reply)
  }
}
