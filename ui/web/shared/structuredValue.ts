import { Builder, ByteBuffer } from 'flatbuffers'
import * as H from './gen/tsugumi/host'
import { J, JNum, obj, parse, serialize } from './json'

export function structuredValue(value: J, key: string | null = null): H.StructuredValueT {
  const node = new H.StructuredValueT()
  node.key = key
  if (value === null) node.kind = H.ValueKind.Null
  else if (typeof value === 'boolean') node.kind = value ? H.ValueKind.BooleanTrue : H.ValueKind.BooleanFalse
  else if (typeof value === 'string') { node.kind = H.ValueKind.String; node.text = value }
  else if (value instanceof JNum) { node.kind = H.ValueKind.Number; node.text = value.text }
  else if (Array.isArray(value)) {
    node.kind = H.ValueKind.Array
    node.children = value.map(child => structuredValue(child))
  } else {
    node.kind = H.ValueKind.Object_
    node.children = value.entries().map(([name, child]) => structuredValue(child, name))
  }
  return node
}

function documentValue(node: H.StructuredValueT): J {
  switch (node.kind) {
    case H.ValueKind.Null: return null
    case H.ValueKind.BooleanTrue: return true
    case H.ValueKind.BooleanFalse: return false
    case H.ValueKind.Number: return new JNum(String(node.text))
    case H.ValueKind.String: return String(node.text ?? '')
    case H.ValueKind.Array: return node.children.map(documentValue)
    case H.ValueKind.Object_: return obj(node.children.map(child => [String(child.key ?? ''), documentValue(child)]))
  }
}

export function settingBytes(text: string): number[] {
  const builder = new Builder()
  builder.finish(structuredValue(parse(text)).pack(builder))
  return Array.from(builder.asUint8Array())
}
export function settingText(bytes: number[]): string {
  return serialize(documentValue(H.StructuredValue.getRootAsStructuredValue(new ByteBuffer(Uint8Array.from(bytes))).unpack()))
}
