import Foundation
import TsugumiRPC

struct CardParameter: Identifiable, Equatable {
  var id: String { name }
  let name: String
  let type: String
  let effectiveValue: JSONValue

  init?(_ parameter: Tsugumi_RPC_CardParameterT) {
    name = parameter.name
    switch parameter.value?.value {
    case let v as Tsugumi_RPC_BoolParameterT: (type, effectiveValue) = ("bool", .bool(v.value))
    case let v as Tsugumi_RPC_IntParameterT: (type, effectiveValue) = ("int", .int(v.value))
    case let v as Tsugumi_RPC_FloatParameterT:
      guard let number = v.value else { return nil }
      (type, effectiveValue) = ("float", parameterFloat(number))
    case let v as Tsugumi_RPC_StringParameterT: (type, effectiveValue) = ("string", .string(v.value))
    case let v as Tsugumi_RPC_BoolListParameterT: (type, effectiveValue) = ("[bool]", .array(v.value.map(JSONValue.bool)))
    case let v as Tsugumi_RPC_IntListParameterT: (type, effectiveValue) = ("[int]", .array(v.value.map(JSONValue.int)))
    case let v as Tsugumi_RPC_FloatListParameterT: (type, effectiveValue) = ("[float]", .array(v.value.map(parameterFloat)))
    case let v as Tsugumi_RPC_StringListParameterT: (type, effectiveValue) = ("[string]", .array(v.value.compactMap { $0.map(JSONValue.string) }))
    default: return nil
    }
  }
}

/// Preserve JSON number spelling so editing an int64 never rounds it.
func parseParam(_ text: String, _ type: String) -> JSONValue {
  if type == "string" { return .string(text) }
  return (try? JSONValue.parse(text)) ?? .string(text)
}

func parameterText(_ value: JSONValue, type: String = "") -> String {
  if type.hasPrefix("[") { return parameterLiteral(value, type) }
  return value.string ?? value.serialized(pretty: false)
}

func parameterInputLiteral(_ text: String, _ type: String) -> String {
  if type.hasPrefix("[") { return text }
  return parameterLiteral(parseParam(text, type), type)
}

private func parameterLiteral(_ value: JSONValue, _ type: String) -> String {
  if let values = value.array, type.hasPrefix("[") {
    let itemType = String(type.dropFirst().dropLast())
    return "[ " + values.map {
      let item = parameterLiteral($0, itemType)
      return item.hasPrefix("-") ? "(" + item + ")" : item
    }.joined(separator: " ") + " ]"
  }
  if let string = value.string {
    return "\"" + string.replacingOccurrences(of: "\\", with: "\\\\")
      .replacingOccurrences(of: "\"", with: "\\\"")
      .replacingOccurrences(of: "$" + "{", with: "\\$" + "{") + "\""
  }
  if let number = value.numberText, type == "float" {
    let exponent = number.firstIndex { $0 == "e" || $0 == "E" } ?? number.endIndex
    let mantissa = number[..<exponent]
    if !mantissa.contains(".") { return mantissa + ".0" + number[exponent...] }
  }
  return value.serialized(pretty: false)
}
