import { Builder, ByteBuffer } from 'flatbuffers'
import * as H from './gen/tsugumi/host'
import { J, JNum, JObj } from './json'

export type SettingValue = null | boolean | number | string | SettingValue[] | { [key: string]: SettingValue }

export function structuredValue(value: J | SettingValue, key: string | null = null): H.StructuredValueT {
  const node = new H.StructuredValueT()
  node.key = key
  if (value === null) node.kind = H.ValueKind.Null
  else if (typeof value === 'boolean') node.kind = value ? H.ValueKind.BooleanTrue : H.ValueKind.BooleanFalse
  else if (typeof value === 'string') { node.kind = H.ValueKind.String; node.text = value }
  else if (typeof value === 'number') { node.kind = H.ValueKind.Number; node.text = String(value) }
  else if (value instanceof JNum) { node.kind = H.ValueKind.Number; node.text = value.text }
  else if (Array.isArray(value)) {
    node.kind = H.ValueKind.Array
    node.children = value.map(child => structuredValue(child))
  } else {
    node.kind = H.ValueKind.Object_
    const entries = value instanceof JObj ? value.entries() : Object.entries(value)
    node.children = entries.map(([name, child]) => structuredValue(child, name))
  }
  return node
}

function nativeValue(node: H.StructuredValueT): SettingValue {
  switch (node.kind) {
    case H.ValueKind.Null: return null
    case H.ValueKind.BooleanTrue: return true
    case H.ValueKind.BooleanFalse: return false
    case H.ValueKind.Number: return Number(node.text)
    case H.ValueKind.String: return String(node.text ?? '')
    case H.ValueKind.Array: return node.children.map(nativeValue)
    case H.ValueKind.Object_: return Object.fromEntries(node.children.map(child => [String(child.key ?? ''), nativeValue(child)]))
  }
}

export function settingBytes(value: SettingValue): number[] {
  const builder = new Builder()
  builder.finish(structuredValue(value).pack(builder))
  return Array.from(builder.asUint8Array())
}
export function settingValue(bytes: number[]): SettingValue {
  return nativeValue(H.StructuredValue.getRootAsStructuredValue(new ByteBuffer(Uint8Array.from(bytes))).unpack())
}
