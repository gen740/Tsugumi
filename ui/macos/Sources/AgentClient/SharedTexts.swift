import Foundation

enum Shared {
  struct Catalog: Decodable {
    let guide: [String: String]
    let requests: [String: [String: String]]
    let connections: [String: ModelOptions.Connection]
  }

  static let catalog = try! JSONDecoder().decode(Catalog.self, from: Data(catalogJSON.utf8))

  /// `{name}` in a text replaced by its value, in one pass (values are not read again).
  static func fill(_ text: String, _ values: [String: String]) -> String {
    let re = try! Regex(#"\{(\w+)\}"#)
    return text.replacing(re) { m in values[String(m.output[1].substring ?? "")] ?? String(m.output[0].substring ?? "") }
  }
}

/// Button requests use the same model text as the Web UI.
public enum AgentRequests {
  public static func make(_ kind: String, scope: [String], cards: [String]) -> String {
    let request = Shared.catalog.requests[kind]!
    let location = Shared.catalog.requests["draftRequest"]!
    let whereText = scope.isEmpty ? location["root"]!
      : Shared.fill(location["child"]!, ["scope": scope.joined(separator: "/")])
    return Shared.fill(request["text"]!, ["where": whereText, "list": cards.map { "- \($0)" }.joined(separator: "\n")])
  }
}
