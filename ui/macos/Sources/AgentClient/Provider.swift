import Foundation
import TsugumiRPC

public struct Usage: Codable, Equatable, Sendable {
  /// Context of the last request (uncached, cache read and cache written).
  public var inputTokens = 0
  public var outputTokens = 0
  /// Input served from the provider's prompt cache, and written to it.
  public var cacheReadTokens = 0
  public var cacheWriteTokens = 0
  public init() {}


}

public typealias ProviderId = Tsugumi_Service_ProviderId

extension Tsugumi_Service_ProviderId {
  /// The provider's name in settings (agent.provider) and in the catalogs.
  public var name: String {
    switch self {
    case .anthropic: return "anthropic"
    case .openai: return "openai"
    case .chatgpt: return "chatgpt"
    case .fixture: return "fixture"
    case .none_: return ""
    }
  }

  /// The provider a setting names; nil for any other text.
  public init?(name: String) {
    guard let id = Self.allProviders.first(where: { $0.name == name }) else { return nil }
    self = id
  }

  /// The provider a setting names; throws for any other text.
  public static func named(_ name: String) throws -> Tsugumi_Service_ProviderId {
    guard let id = Self(name: name) else { throw UnknownProvider(name: name) }
    return id
  }

  public static let allProviders: [Tsugumi_Service_ProviderId] = [.anthropic, .openai, .chatgpt, .fixture]
}

public struct UnknownProvider: Error, CustomStringConvertible {
  public let name: String
  public var description: String { "Unknown provider \(name)" }
}

public struct ProviderConfig: Codable, Equatable, Sendable {
  public var name: String
  public var model: String
  /// The provider: an API key held by hostd (anthropic, openai), the user's
  /// ChatGPT plan (Sign in with ChatGPT) or the local fixture.
  public var provider: ProviderId
  /// The chat's choices in the model menu, already checked against the model
  /// (`choosing`). None for the requests that are not the Agent's work.
  public var effort: String?
  public var fast = false
  public var usesChoices = false
  public var purpose: ModelPurpose = .none_

  public init(name: String, model: String, provider: ProviderId) {
    self.name = name
    self.model = model
    self.provider = provider
  }

  /// A real provider (not the local fixture).
  public var isRemote: Bool { provider != .fixture }

  public static let anthropic = ProviderConfig(name: "Anthropic",
                                               model: "claude-sonnet-5-5", provider: .anthropic)
  /// OpenAI with an API key (Responses API).
  public static let openAI = ProviderConfig(name: "OpenAI",
                                            model: "gpt-6.1-sol", provider: .openai)
  /// OpenAI with the user's ChatGPT plan (Sign in with ChatGPT, open-source flow).
  public static let chatGPT = ProviderConfig(name: "ChatGPT",
                                             model: "gpt-6.1-sol", provider: .chatgpt)
  public static let fixture = ProviderConfig(name: "Local fixture", model: "fixture", provider: .fixture)

  /// The configuration of a provider, before its model is chosen.
  public static func of(_ provider: ProviderId) -> ProviderConfig {
    switch provider {
    case .openai: return .openAI
    case .chatgpt: return .chatGPT
    case .fixture: return .fixture
    case .anthropic, .none_: return .anthropic
    }
  }

}

/// API keys are stored by hostd (on every platform); the app saves and
/// removes them there and never keeps a copy.
public enum ProviderCredentials {
  public static func exists(_ provider: ProviderId) -> Bool { ModelCatalogSnapshot.shared.usable(provider.name) }
  public static func save(_ secret: String, provider: ProviderId) async throws {
    try await CoreHostClient.shared.saveKey(secret, id: provider)
  }
  public static func delete(_ provider: ProviderId) async throws {
    try await CoreHostClient.shared.saveKey(nil, id: provider)
  }
}

/// Model discovery belongs to hostd.
public struct MessagesProvider: Sendable {
  public let config: ProviderConfig
  public init(config: ProviderConfig) { self.config = config }
  public func models() async throws -> [String] { try await modelChoices().map(\.id) }
  public func modelChoices() async throws -> [(id: String, name: String)] {
    try await CoreHostClient.shared.models(config)
  }
}
