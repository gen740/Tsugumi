import assert from 'node:assert/strict'
import { ByteBuffer } from 'flatbuffers'
import { WebPreferences } from '../shared/gen/tsugumi/preferences'

const page = globalThis as Record<string, unknown>
page.document ??= { documentElement: { dataset: {} } }
page.window ??= globalThis
const storage = Object.getOwnPropertyDescriptor(globalThis, 'localStorage')
const values = new Map<string, string>()
Object.defineProperty(globalThis, 'localStorage', { configurable: true, value: {
  getItem: (key: string) => values.get(key) ?? null,
  setItem: (key: string, value: string) => values.set(key, value),
} })
try {
  const { AppPreferences, sameBinding } = await import('../src/model/prefs')
  const first = new AppPreferences()
  first.set('theme', 'dark')
  first.set('editorTheme', 'contrast')
  first.set('tsugumiMotion', 'off')
  first.set('showGrid', false)
  first.set('editorFontSize', 19)
  const binding = { key: '空', command: true, option: true, shift: true, control: true }
  first.setShortcut('run', binding)
  first.setShortcut('toggleMcpActivity', binding)
  const bytes = Buffer.from(values.get('tsugumi.prefs')!, 'base64')
  assert.ok(WebPreferences.bufferHasIdentifier(new ByteBuffer(bytes)))
  const restored = new AppPreferences()
  assert.equal(restored.theme, 'dark')
  assert.equal(restored.editorTheme, 'contrast')
  assert.equal(restored.tsugumiMotion, 'off')
  assert.equal(restored.showGrid, false)
  assert.equal(restored.editorFontSize, 19)
  assert.ok(sameBinding(restored.shortcut('run'), binding))
  assert.ok(sameBinding(restored.shortcut('toggleMcpActivity'), binding))
  restored.setShortcut('run', undefined)
  assert.ok(!new AppPreferences().isCustom('run'))
  values.set('tsugumi.prefs', 'invalid')
  assert.equal(new AppPreferences().theme, 'system')
} finally {
  if (storage) Object.defineProperty(globalThis, 'localStorage', storage)
  else delete page.localStorage
}
