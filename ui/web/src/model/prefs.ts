// Application-wide settings kept in this browser (localStorage). Project
// settings live in the project documents instead; skill folders and the
// model connection live in the host server because it reads them.
import { Builder, ByteBuffer } from 'flatbuffers'
import * as F from '../../shared/gen/tsugumi/preferences'
import { toBase64 } from '../wire/base64'
import { Observable } from './observable'
import { L } from '../i18n'

export const isMac = typeof navigator !== 'undefined' && /Mac|iPhone|iPad/.test(navigator.userAgent)

/** Commands whose keys can be reassigned in Settings > Shortcuts. */
export const SHORTCUT_ACTIONS = [
  // The app and the project
  'newProject', 'openProject', 'home', 'duplicateProject', 'find', 'run', 'stop',
  // The canvas, while it has the focus (single keys; never while typing)
  'openSettings', 'openArtifacts', 'openLog', 'duplicate', 'fitAll', 'actualSize', 'zoomIn', 'zoomOut', 'arrange', 'group',
  'addDraft', 'generateDrafts',
  // Panels and the rest
  'toggleChat', 'toggleLog', 'toggleTimeline', 'toggleTerminal', 'showDetails', 'addNote', 'formatSource', 'toggleGuide',
] as const
export type ShortcutAction = (typeof SHORTCUT_ACTIONS)[number]

export const SHORTCUT_TITLES: Record<ShortcutAction, string> = {
  newProject: L('新しいプロジェクト'), openProject: L('プロジェクトを開く'), home: L('Home へ戻る'), duplicateProject: L('プロジェクトを複製'),
  find: L('テキスト検索'), run: L('ワークフローを実行'), stop: L('実行を停止'), openSettings: L('Card 設定を開く'), openArtifacts: L('成果物を開く'),
  openLog: L('実行ログを開く'), duplicate: L('Card を複製'), fitAll: L('全体表示'), actualSize: L('100% で表示'),
  zoomIn: L('拡大'), zoomOut: L('縮小'), arrange: L('整列'), group: L('グループ操作'), addDraft: L('Draft Card を追加'), generateDrafts: L('Draft から Card を生成'),
  toggleChat: L('チャットの表示切替'), toggleLog: L('ログの表示切替'), toggleTimeline: L('タイムラインの表示切替'), toggleTerminal: L('ターミナルの表示切替'),
  showDetails: L('選択した Card の詳細'), addNote: L('付箋を追加'), formatSource: L('ソースコードを整形'), toggleGuide: L('ガイドのツグミに聞く'),
}

/** Works only while the canvas has the focus (a key without ⌘ would
 *  otherwise be taken from a text field). */
export const CANVAS_ONLY: ReadonlySet<ShortcutAction> = new Set<ShortcutAction>([
  'openSettings', 'openArtifacts', 'openLog', 'duplicate', 'fitAll', 'actualSize', 'zoomIn', 'zoomOut', 'arrange', 'group',
  'addDraft', 'generateDrafts',
])

export interface KeyBinding {
  key: string
  command?: boolean
  option?: boolean
  shift?: boolean
  control?: boolean
}

export const DEFAULT_SHORTCUTS: Record<ShortcutAction, KeyBinding> = {
  newProject: { key: 'n', command: true },
  openProject: { key: 'o', command: true },
  home: { key: 'h', command: true, shift: true },
  duplicateProject: { key: 's', command: true, shift: true },
  find: { key: 'f', command: true },
  run: { key: 'r', command: true },
  stop: { key: '.', command: true },
  openSettings: { key: 's' },
  openArtifacts: { key: 'a' },
  openLog: { key: 'l' },
  duplicate: { key: 'c' },
  fitAll: { key: '0' },
  actualSize: { key: '1' },
  zoomIn: { key: '=', shift: true },
  zoomOut: { key: '-' },
  arrange: { key: 'a', shift: true },
  group: { key: 'g' },
  addDraft: { key: 'e' },
  generateDrafts: { key: 'd', shift: true },
  toggleChat: { key: 'j', command: true, option: true },
  toggleLog: { key: 'l', command: true, option: true },
  toggleTimeline: { key: 't', command: true, option: true },
  toggleTerminal: { key: '`', control: true },
  showDetails: { key: 'i', command: true, option: true },
  addNote: { key: 'n', command: true, option: true },
  formatSource: { key: 'f', option: true, shift: true },
  toggleGuide: { key: 'g', command: true, option: true },
}

export const sameBinding = (a: KeyBinding, b: KeyBinding) =>
  a.key === b.key && !!a.command === !!b.command && !!a.option === !!b.option && !!a.shift === !!b.shift && !!a.control === !!b.control

export function bindingLabel(b: KeyBinding): string {
  const k = b.key === 'return' ? '↩' : b.key === 'escape' ? '⎋' : b.key.length === 1 ? b.key.toUpperCase() : b.key
  if (isMac) return (b.control ? '⌃' : '') + (b.option ? '⌥' : '') + (b.shift ? '⇧' : '') + (b.command ? '⌘' : '') + k
  return [b.control && 'Ctrl', b.command && 'Ctrl', b.option && 'Alt', b.shift && 'Shift', k].filter(Boolean).join('+')
}

const CODE_KEYS: Record<string, string> = {
  Period: '.', Comma: ',', Slash: '/', Semicolon: ';', Quote: "'", BracketLeft: '[', BracketRight: ']',
  Backslash: '\\', Minus: '-', Equal: '=', Backquote: '`', Space: ' ', Enter: 'return', Escape: 'escape',
  Backspace: 'delete', Delete: 'forwarddelete', Tab: 'tab',
}

/** The key of an event independent of the keyboard layout's option glyphs. */
export function eventKey(e: KeyboardEvent): string {
  if (e.code.startsWith('Key')) return e.code.slice(3).toLowerCase()
  if (e.code.startsWith('Digit')) return e.code.slice(5)
  return CODE_KEYS[e.code] ?? e.key.toLowerCase()
}

/** ⌘ on macOS; Ctrl stands in for it elsewhere. */
export function eventBinding(e: KeyboardEvent): KeyBinding {
  return {
    key: eventKey(e),
    command: isMac ? e.metaKey : e.ctrlKey,
    option: e.altKey,
    shift: e.shiftKey,
    control: isMac ? e.ctrlKey : false,
  }
}

export type Theme = keyof typeof F.Theme
/** Whether the Tsugumi bird (Home, loading) moves. */
export type Motion = keyof typeof F.Motion
export const MOTION_LABELS: Record<Motion, string> = { system: L('システムに従う（視差効果を減らす）'), on: L('動かす'), off: L('動かさない') }
/** Colors of the code editor (syntax highlighting). */
export type EditorTheme = keyof typeof F.EditorTheme
export const EDITOR_THEME_LABELS: Record<EditorTheme, string> = { standard: L('標準'), contrast: L('高コントラスト'), muted: L('控えめ') }
export type SendKey = keyof typeof F.SendKey

export const THEME_LABELS: Record<Theme, string> = { system: L('システムに従う'), light: L('ライト'), dark: L('ダーク') }
export const SEND_KEY_LABELS: Record<SendKey, string> = {
  returnKey: L('Return で送信（⇧Return で改行）'),
  commandReturn: L('{0}Return で送信（Return で改行）', isMac ? '⌘' : 'Ctrl+'),
}

interface Stored {
  maxConcurrency: number
  sendKey: SendKey
  theme: Theme
  showGrid: boolean
  gridSize: number
  animateLines: boolean
  indentWidth: number
  showIndentGuides: boolean
  editorFontSize: number
  editorTheme: EditorTheme
  tsugumiMotion: Motion
  shortcuts: Partial<Record<ShortcutAction, KeyBinding>>
}

const STORAGE_KEY = 'tsugumi.prefs'

function enumName<K extends string>(options: Record<K, number>, value: number, fallback: K): K {
  return (Object.keys(options) as K[]).find(key => options[key] === value) ?? fallback
}

function readPreferences(): Stored {
  let value = new F.WebPreferencesT()
  try {
    const encoded = localStorage.getItem(STORAGE_KEY)
    if (encoded) {
      const bytes = Uint8Array.from(atob(encoded), c => c.charCodeAt(0))
      const buffer = new ByteBuffer(bytes)
      if (F.WebPreferences.bufferHasIdentifier(buffer)) {
        const root = F.WebPreferences.getRootAsWebPreferences(buffer)
        if (root.shortcutsLength() <= SHORTCUT_ACTIONS.length) value = root.unpack()
      }
    }
  } catch {}
  const shortcuts: Stored['shortcuts'] = {}
  for (const binding of value.shortcuts) {
    const action = SHORTCUT_ACTIONS.find(a => a === binding.action)
    if (action && typeof binding.key === 'string') {
      const { key, command, option, shift, control } = binding
      shortcuts[action] = { key, command, option, shift, control }
    }
  }
  return { ...value, sendKey: enumName(F.SendKey, value.sendKey, 'returnKey'), theme: enumName(F.Theme, value.theme, 'system'),
    editorTheme: enumName(F.EditorTheme, value.editorTheme, 'standard'), tsugumiMotion: enumName(F.Motion, value.tsugumiMotion, 'system'), shortcuts }
}

function storePreferences(v: Stored) {
  const value = Object.assign(new F.WebPreferencesT(), {
    ...v, sendKey: F.SendKey[v.sendKey], theme: F.Theme[v.theme], editorTheme: F.EditorTheme[v.editorTheme],
    tsugumiMotion: F.Motion[v.tsugumiMotion], shortcuts: Object.entries(v.shortcuts).map(([action, b]) =>
      new F.ShortcutT(action, b.key, b.command, b.option, b.shift, b.control)),
  } satisfies Omit<F.WebPreferencesT, 'pack'>)
  const builder = new Builder()
  F.WebPreferences.finishWebPreferencesBuffer(builder, value.pack(builder))
  localStorage.setItem(STORAGE_KEY, toBase64(builder.asUint8Array()))
}

export class AppPreferences extends Observable {
  private v: Stored

  constructor() {
    super()
    this.v = readPreferences()
    this.applyTheme()
    window.matchMedia?.('(prefers-color-scheme: dark)').addEventListener('change', () => this.applyTheme())
  }

  get<K extends keyof Stored>(k: K): Stored[K] {
    return this.v[k]
  }

  set<K extends keyof Stored>(k: K, value: Stored[K]) {
    this.v = { ...this.v, [k]: value }
    try {
      storePreferences(this.v)
    } catch {}
    if (k === 'theme') this.applyTheme()
    this.changed()
  }

  get maxConcurrency() { return this.v.maxConcurrency }
  get sendKey() { return this.v.sendKey }
  get theme() { return this.v.theme }
  get showGrid() { return this.v.showGrid }
  get gridSize() { return this.v.gridSize }
  get animateLines() { return this.v.animateLines }
  get indentWidth() { return this.v.indentWidth }
  get showIndentGuides() { return this.v.showIndentGuides }
  get editorFontSize() { return this.v.editorFontSize }
  get editorTheme() { return this.v.editorTheme }
  get tsugumiMotion() { return this.v.tsugumiMotion }

  /** The bird stays still: as set here, or by default as the system's "reduce motion". */
  get tsugumiStill(): boolean {
    if (this.v.tsugumiMotion === 'system') return !!window.matchMedia?.('(prefers-reduced-motion: reduce)').matches
    return this.v.tsugumiMotion === 'off'
  }

  shortcut(a: ShortcutAction): KeyBinding {
    return this.v.shortcuts[a] ?? DEFAULT_SHORTCUTS[a]
  }

  isCustom(a: ShortcutAction) {
    return !!this.v.shortcuts[a]
  }

  setShortcut(a: ShortcutAction, b: KeyBinding | undefined) {
    const s = { ...this.v.shortcuts }
    if (b) s[a] = b
    else delete s[a]
    this.set('shortcuts', s)
  }

  /** The action already using this key, if any (to warn about duplicates). */
  conflict(b: KeyBinding, except: ShortcutAction): ShortcutAction | undefined {
    return SHORTCUT_ACTIONS.find((a) => a !== except && sameBinding(this.shortcut(a), b))
  }

  /** The action bound to a key event, if any. Canvas-only actions (single
   *  keys) count only while the canvas has the focus. */
  action(e: KeyboardEvent, canvasFocused: boolean): ShortcutAction | undefined {
    const b = eventBinding(e)
    return SHORTCUT_ACTIONS.find((a) => (canvasFocused || !CANVAS_ONLY.has(a)) && sameBinding(this.shortcut(a), b))
  }

  label(a: ShortcutAction) {
    return bindingLabel(this.shortcut(a))
  }

  get dark(): boolean {
    if (this.v.theme === 'system') return !!window.matchMedia?.('(prefers-color-scheme: dark)').matches
    return this.v.theme === 'dark'
  }

  applyTheme() {
    document.documentElement.dataset.theme = this.dark ? 'dark' : 'light'
    this.changed()
  }
}

export const prefs = new AppPreferences()

/** A tooltip that names the shortcut of its action. */
export const tip = (text: string, action: ShortcutAction) => L('{0}（{1}）', text, prefs.label(action))
