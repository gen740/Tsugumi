import Foundation
import TsugumiRPC

typealias CardKey = String  // "a/b"

func key(_ path: [String]) -> CardKey { path.joined(separator: "/") }
func path(_ key: CardKey) -> [String] { key.isEmpty ? [] : key.split(separator: "/").map(String.init) }

struct Diagnostic: Identifiable, Hashable {
  let id = UUID()
  let error: Bool
  let code: Tsugumi_Data_DiagnosticCode
  let message: String
  let card: [String]?
  let path: String?
  let offset: UInt64?

  init(_ d: Tsugumi_Data_DiagnosticT) {
    error = d.severity != .warning
    code = d.code
    message = d.message
    card = d.card?.path
    path = d.path
    offset = d.offset
  }

  /// The code as the core names it (invalid_graph), shown next to the message.
  var codeName: String {
    String(describing: code).reduce(into: "") { name, c in
      name += c.isUppercase ? "_" + c.lowercased() : String(c)
    }
  }
}

struct PortInfo: Hashable {
  let name: String
  let rootType: String?
  var mergeMemberTypes: [String] = []
  var typeName: String? {
    if !mergeMemberTypes.isEmpty { return mergeMemberTypes.joined(separator: " | ") }
    return rootType
  }
}

struct ResolvedCard {
  let inputs: [PortInfo]
  let outputs: [PortInfo]
  let diagnostics: [Diagnostic]
  var parameters: [CardParameter] = []
}
