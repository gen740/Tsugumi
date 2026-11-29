import Foundation
import CoreFoundation
import FlatBuffers
import TsugumiRPC

extension Tsugumi_Host_StructuredValueT {
  public static func fromDocument(_ value: JSONValue, key: String? = nil) -> Tsugumi_Host_StructuredValueT {
    let node = Tsugumi_Host_StructuredValueT()
    node.key = key
    switch value {
    case .null: node.kind = .null
    case .bool(let flag): node.kind = flag ? .booleantrue : .booleanfalse
    case .number(let number): node.kind = .number; node.text = number
    case .string(let string): node.kind = .string; node.text = string
    case .array(let items): node.kind = .array; node.children = items.map { fromDocument($0) }
    case .object(let members):
      node.kind = .object
      node.children = members.map { fromDocument($0.1, key: $0.0) }
    }
    return node
  }

  public var documentValue: JSONValue {
    switch kind {
    case .null: return .null
    case .booleanfalse: return .bool(false)
    case .booleantrue: return .bool(true)
    case .number: return .number(text ?? "")
    case .string: return .string(text ?? "")
    case .array: return .array(children.compactMap { $0?.documentValue })
    case .object: return .object(children.compactMap { child in child.map { ($0.key ?? "", $0.documentValue) } })
    }
  }
}

extension Tsugumi_Host_SettingT {
  public func setDocument(_ document: JSONValue) {
    var builder = FlatBufferBuilder()
    var node = Tsugumi_Host_StructuredValueT.fromDocument(document)
    let offset = Tsugumi_Host_StructuredValue.pack(&builder, obj: &node)
    builder.finish(offset: offset)
    value = builder.sizedByteArray
  }

  public func document() throws -> JSONValue {
    var buffer = ByteBuffer(bytes: value)
    let root: Tsugumi_Host_StructuredValue = try getCheckedRoot(byteBuffer: &buffer)
    return root.unpack().documentValue
  }
}

extension JSONValue {
  public static func settingValue(_ value: Any) throws -> Self {
    switch value {
    case is NSNull: return .null
    case let string as String: return .string(string)
    case let number as NSNumber:
      if CFGetTypeID(number) == CFBooleanGetTypeID() { return .bool(number.boolValue) }
      guard number.doubleValue.isFinite else { throw CocoaError(.propertyListWriteInvalid) }
      return .number(number.stringValue)
    case let array as [Any]: return .array(try array.map(settingValue))
    case let object as [String: Any]:
      return .object(try object.keys.sorted().map { ($0, try settingValue(object[$0]!)) })
    default: throw CocoaError(.propertyListWriteInvalid)
    }
  }

  public var settingObject: Any {
    switch self {
    case .null: return NSNull()
    case .bool(let value): return value
    case .string(let value): return value
    case .number(let text):
      if let integer = Int64(text) { return NSNumber(value: integer) }
      if let integer = UInt64(text) { return NSNumber(value: integer) }
      return NSDecimalNumber(string: text, locale: Locale(identifier: "en_US_POSIX"))
    case .array(let values): return values.map(\.settingObject)
    case .object(let fields): return Dictionary(uniqueKeysWithValues: fields.map { ($0.0, $0.1.settingObject) })
    }
  }
}
