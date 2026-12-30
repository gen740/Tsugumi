import { agentAppearance } from '../model/agentAppearance'
// App-wide settings; the category on the left switches the content. While a
// project is open its own settings follow the app's (kept in the project).
import { useEffect, useState } from 'react'
import * as H from '../../shared/gen/tsugumi/host'
import { SavedStateRequestT } from '../../shared/gen/tsugumi/service/saved-state-request'
import type { SavedStateT } from '../../shared/gen/tsugumi/service/saved-state'
import { hostCall } from '../wire/host'
import { s, rpcErrorText } from '../wire/rpc'
import { environmentHost } from '../wire/environment'
import { api, onServerEvent } from '../api'
import { app } from '../model/app'
import { guide } from '../model/guide'
import type { Skill } from '../host/routes'
import { useObserve } from './useObserve'
import {
  bindingLabel, CANVAS_ONLY, EDITOR_THEME_LABELS, EditorTheme, eventBinding, Motion, MOTION_LABELS, prefs,
  SHORTCUT_ACTIONS, SHORTCUT_TITLES, ShortcutAction, Theme, THEME_LABELS,
} from '../model/prefs'
import { ProjectSession } from '../model/session'
import { Button, copyText, Empty, Form, InfoButton, Row, Section, Segmented, Select, Stepper, TextField, Toggle } from './controls'
import { CodeEditor } from './editor'
import { Icon } from './icons'
import { PROJECT_SETTINGS_PANES, type ProjectSettingsPane, ProjectSettingsContent } from './projectViews'
import { FolderPicker } from './sidebar'
import { adoptLanguage, L, language, type Language } from '../i18n'
import { TrustedFoldersSettings } from './trustedFolders'
import { ExecutionServicesSettings } from './executionServices'
import { McpConnections } from './mcpConnections'
import { BinaryCacheSettings } from './binaryCaches'

type Category = 'general' | 'appearance' | 'editor' | 'shortcuts' | 'skills' | 'connections' | 'binaryCaches' | 'executionServices'
const CATS: { id: Category; title: string; icon: string; storage: string }[] = [
  { id: 'general', title: L('一般'), icon: 'gearshape', storage: L('このブラウザ（localStorage）') },
  { id: 'appearance', title: L('外観'), icon: 'paintpalette', storage: L('このブラウザの外観設定と、このホストの MCP の作業表示設定') },
  { id: 'editor', title: L('エディター'), icon: 'text.cursor', storage: L('このブラウザ（localStorage）') },
  { id: 'shortcuts', title: L('ショートカット'), icon: 'keyboard', storage: L('このブラウザ（localStorage）') },
  { id: 'skills', title: 'Skills', icon: 'wand.and.stars', storage: L('このホスト（Tsugumi web サーバーの設定）') },
  { id: 'connections', title: L('外部接続'), icon: 'network', storage: L('このホスト（Tsugumi web サーバーの設定）') },
  { id: 'binaryCaches', title: L('バイナリキャッシュ'), icon: 'shippingbox', storage: L('このホスト（Tsugumi web サーバーの設定）') },
  { id: 'executionServices', title: L('実行サービス'), icon: 'server.rack', storage: L('このホスト（Tsugumi web サーバーの設定）') },
]

/** The settings of one project: kept in the project (or its environment). */
function paneStorage(p: ProjectSettingsPane, s: ProjectSession): string {
  const name = s.dir.split('/').pop() ?? ''
  switch (p) {
    case 'general': return L('このプロジェクト（{0}/tsugumi.json）', name)
    case 'history': return L('このプロジェクトの実行環境（{0}/.tsugumi/runs.sqlite）', name)
    case 'cache': return L('このプロジェクトの実行環境（このホスト）')
    case 'hostPaths':
    case 'hostDevices': return L('プロジェクトの tsugumi.json とこのホストの hostd')
    case 'secrets': return L('このホストの hostd（このプロジェクト用、値は表示されません）')
  }
}

const STORE = { category: 'tsugumi.settings.category', project: 'tsugumi.settings.project' }
const load = (k: string, d: string) => {
  try {
    return localStorage.getItem(k) ?? d
  } catch {
    return d
  }
}
const store = (k: string, v: string) => {
  try {
    localStorage.setItem(k, v)
  } catch {}
}

export function ApplicationSettings() {
  useObserve(prefs, app)
  /** "<category>" for the app's panes, "project.<pane>" for the project's. */
  const [stored, setStored] = useState(() => load(STORE.category, 'general'))
  const [projectPath, setProjectPath] = useState(() => load(STORE.project, ''))
  const [savedState, setSavedState] = useState<SavedStateT>()
  const [recoveryError, setRecoveryError] = useState('')
  const [resetting, setResetting] = useState(false)
  const checkState = async (discard?: SavedStateT) => {
    setResetting(true)
    try {
      const request = discard ? new SavedStateRequestT(discard.database, discard.tables) : new SavedStateRequestT()
      const result = await hostCall<SavedStateT>(H.RequestPayload.SavedStateRequest, request, H.ReplyPayload.SavedState)
      setSavedState(result)
      setRecoveryError('')
      if (discard && !result.tables.length) await app.refresh()
    } catch (error) { setRecoveryError(rpcErrorText(error)) }
    finally { setResetting(false) }
  }
  useEffect(() => { void checkState() }, [])
  const select = (v: string) => {
    setStored(v)
    store(STORE.category, v)
  }
  const projects = [...app.sessions.values()].sort((a, b) => a.scopeName([]).localeCompare(b.scopeName([])))
  const project = projects.find((s) => s.dir === projectPath) ?? projects[0]
  const pane = stored.startsWith('project.') && project ? PROJECT_SETTINGS_PANES.find((p) => 'project.' + p.id === stored) : undefined
  const category = CATS.find((c) => c.id === stored) ?? CATS[0]
  const current = pane ? 'project.' + pane.id : category.id

  return (
    <div className="settings-window">
      <div className="settings-nav">
        <div className="settings-nav-header">{L('アプリ')}</div>
        {CATS.map((c) => (
          <button key={c.id} type="button" className={`nav-row${current === c.id ? ' selected' : ''}`} onClick={() => select(c.id)}>
            <Icon name={c.icon} />{c.title}
          </button>
        ))}
        {project && (
          <>
            <div className="settings-nav-header">
              {projects.length > 1 ? (
                <Select value={project.dir} help={L('設定を表示するプロジェクト（開いているプロジェクトから選びます）')}
                  onChange={(v) => { setProjectPath(v); store(STORE.project, v) }} options={projects.map((s) => ({ value: s.dir, label: s.scopeName([]) }))} />
              ) : (
                <>
                  <span>{L('このプロジェクト')}</span>
                  <span className="caption">{project.scopeName([])}</span>
                </>
              )}
            </div>
            {PROJECT_SETTINGS_PANES.map((p) => (
              <button key={p.id} type="button" className={`nav-row${current === 'project.' + p.id ? ' selected' : ''}`} onClick={() => select('project.' + p.id)}>
                <Icon name={p.icon} />{p.title}
              </button>
            ))}
          </>
        )}
      </div>
      <div className="settings-content">
        <div className="settings-title">{pane && project ? `${pane.title} — ${project.scopeName([])}` : category.title}</div>
        <div className="storage-note"><Icon name="externaldrive" size={11} />{L('保存先: ')}{pane && project ? paneStorage(pane.id, project) : category.storage}</div>
        <div className="settings-body" key={pane && project ? `${project.key}.${pane.id}` : category.id}>
          {recoveryError && <div role="alert">{recoveryError} <Button onClick={() => void checkState()}>{L('再読み込み')}</Button></div>}
          {savedState && savedState.tables.length > 0 ? <Section>
            <p>{L('保存データが古い形式のため、読み込めません。')}</p>
            <p>{s(savedState.database)} — {savedState.tables.map(s).join(', ')}</p>
            <Button disabled={resetting} onClick={() => {
              if (window.confirm(L('表示されたデータを破棄して空にしますか？'))) void checkState(savedState)
            }}>{L('表示されたデータを破棄…')}</Button>
          </Section> : pane && project ? <ProjectSettingsContent pane={pane.id} session={project} /> : (
            <>
              {category.id === 'general' && <GeneralSettings />}
              {category.id === 'appearance' && <AppearanceSettings />}
              {category.id === 'editor' && <EditorSettings />}
              {category.id === 'shortcuts' && <ShortcutSettings />}
              {category.id === 'skills' && <SkillSettings />}
              {category.id === 'connections' && <ConnectionSettings />}
              {category.id === 'binaryCaches' && <BinaryCacheSettings />}
              {category.id === 'executionServices' && <ExecutionServicesSettings changed={() => {
                void Promise.allSettled(projects.map((p) => p.refreshExecutionServices()))
              }} />}
            </>
          )}
        </div>
      </div>
    </div>
  )
}

const options = <T extends string>(labels: Record<T, string>) => (Object.keys(labels) as T[]).map((k) => ({ value: k, label: labels[k] }))

function GeneralSettings() {
  return (
    <Form>
      <Section>
        {/* Explanations on hover, not as text under each control. */}
        <Row label={L('言語')} help={L('変えるとページを読み込み直します。プロジェクトの git に書く実行の記録もこの言語になります。')}>
          <Select<Language> value={language()} onChange={(v) => void api('/api/settings', { language: v }).then(() => adoptLanguage(v))} options={[{ value: 'ja', label: '日本語' }, { value: 'en', label: 'English' }]} />
        </Row>
        <Row label={L('Tsugumi のアニメーション')} help={L('デモガイドと MCP の操作中にツグミを動かします。デフォルトではブラウザの「動きを減らす」に合わせます。')}>
          <Select<Motion> value={prefs.tsugumiMotion} onChange={(v) => prefs.set('tsugumiMotion', v)} options={options(MOTION_LABELS)} />
        </Row>
      </Section>
      <GuideSettings />
      <TrustedFoldersSettings />
      <VMResourceSettings />
      <RuntimeResetSettings />
    </Form>
  )
}

interface VMSize { cpus?: number; memoryGib?: number; storeGib?: number }
interface VMRuntime { vmState: H.VMState; vmDefaultResources?: VMSize; vmLimits?: VMSize; storeDiskGib?: number }
type VMKey = 'vmCpus' | 'vmMemoryGiB' | 'vmStoreGiB'

/** The shared VM's size, kept by hostd and used from the VM's next start. */
function VMResourceSettings() {
  const [runtime, setRuntime] = useState<VMRuntime>()
  const [settings, setSettings] = useState<Record<VMKey, number> & { revision: string }>()
  const [error, setError] = useState<string>()
  const [saving, setSaving] = useState(false)
  const load = async () => {
    setRuntime(await api<VMRuntime>('/api/runtime'))
    setSettings(await api('/api/settings'))
  }
  useEffect(() => {
    const refresh = () => void load().catch(e => setError(rpcErrorText(e)))
    refresh()
    return onServerEvent(e => { if (e.type === 'settingsChanged') refresh() })
  }, [])
  if (!runtime || runtime.vmState === H.VMState.unavailable || !settings) return null
  const defaults = runtime.vmDefaultResources ?? {}, limits = runtime.vmLimits ?? {}
  const save = async (change: Partial<Record<VMKey, number>>) => {
    setSaving(true)
    try {
      await api('/api/settings', { revision: settings.revision, ...change })
      setError(undefined)
    } catch (e) { setError(rpcErrorText(e)) }
    finally {
      try { await load() } catch (e) { setError(rpcErrorText(e)) }
      setSaving(false)
    }
  }
  // 0 follows this machine's default; choosing the default value stores 0 again.
  const row = (key: VMKey, fallback: number, min: number, max: number, step: number, label: (n: number) => string) => {
    const value = settings[key] || fallback
    return <Row><Stepper label={label(value) + (settings[key] ? '' : L('（既定）'))} value={value} min={min} max={max} step={step}
      onChange={(v) => { if (!saving) void save({ [key]: v === fallback ? 0 : v }) }} /></Row>
  }
  const store = settings.vmStoreGiB || (defaults.storeGib ?? 64)
  const disk = runtime.storeDiskGib ?? 0
  return <Section title={L('VM のサイズ')} info={L('全プロジェクト共通の VM のサイズです。変更は次に VM を起動したときから使われます（実行中の VM は今のサイズのままです）。')}>
    {row('vmCpus', defaults.cpus ?? 2, 1, limits.cpus ?? 8, 1, (n) => L('CPU: {0} 個', n))}
    {row('vmMemoryGiB', defaults.memoryGib ?? 4, 2, limits.memoryGib ?? 16, 1, (n) => L('メモリ: {0} GiB', n))}
    {row('vmStoreGiB', defaults.storeGib ?? 64, 16, limits.storeGib ?? 2048, 16, (n) => L('Nix store: 最大 {0} GiB', n))}
    {disk > store && <Row><span className="caption secondary">{L('store のディスクは今 {0} GiB です。小さくするには「すべての実行環境を初期化…」で store を作り直します（それまでは今の大きさのままです）。', disk)}</span></Row>}
    <Row><Button disabled={saving || (!settings.vmCpus && !settings.vmMemoryGiB && !settings.vmStoreGiB)} onClick={() => void save({ vmCpus: 0, vmMemoryGiB: 0, vmStoreGiB: 0 })}>{L('既定に戻す')}</Button></Row>
    {error && <Row><span className="error">{error}</span></Row>}
  </Section>
}

/** The confirmation of a reset, from the policy hostd sends to the VM helper. */
function resetConfirmation(deletesVMFolder: boolean): string {
  return [L('開いているプロジェクトの実行と VM を停止します。'),
    deletesVMFolder && L('VM フォルダのすべて（共有 Nix store、展開した VM イメージ、ログなど）を削除します。'),
    L('各プロジェクトの実行環境フォルダ（control フォルダなど）も削除します。プロジェクトの文書・成果物・保存した実行履歴（.tsugumi/runs.sqlite）とホストの /nix/store は保持します。削除した実行環境は次に開くときに作り直します。'),
  ].filter(Boolean).join(language() === 'en' ? ' ' : '')
}

function RuntimeResetSettings() {
  const [working, setWorking] = useState(false)
  const [message, setMessage] = useState('')
  const reset = async () => {
    setWorking(true)
    setMessage('')
    try {
      const state = await api<{ vmState: H.VMState; resetDeletesVmFolder: boolean }>('/api/runtime')
      if (state.vmState === H.VMState.unavailable) return
      if (!window.confirm(resetConfirmation(state.resetDeletesVmFolder))) return
      await api('/api/runtime/reset', {})
      setMessage(L('初期化しました。次に開くときに実行環境を作り直します。'))
    } catch (error) { setMessage(rpcErrorText(error)) }
    finally { setWorking(false) }
  }
  const verify = async () => {
    if (!window.confirm(L('すべてのプロジェクトの実行環境を停止し、store の内容を検査してキャッシュから修復します。結果と対象パスは VM のログに残ります。'))) return
    setWorking(true); setMessage('')
    try {
      const result = await api<{ message: string }>('/api/runtime/verify-store', {})
      setMessage(L('Nix store の検査・修復が完了しました。') + ' ' + result.message)
    } catch (error) { setMessage(rpcErrorText(error)) }
    finally { setWorking(false) }
  }
  const [available, setAvailable] = useState(false)
  useEffect(() => { void api<{ vmState: H.VMState }>('/api/runtime').then((s) => setAvailable(s.vmState !== H.VMState.unavailable)).catch(() => {}) }, [])
  if (!available) return null
  return <Section title={L('実行環境のデータ')}>
    <Row><Button disabled={working} onClick={() => void verify()}>{L('共有 store を検査・修復…')}</Button></Row>
    <Row><Button disabled={working} onClick={() => void reset()}>{L('すべての実行環境を初期化…')}</Button></Row>
    {message && <Row><span className="caption selectable">{message}</span></Row>}
  </Section>
}

function AppearanceSettings() {
  useObserve(agentAppearance)
  useEffect(() => { void agentAppearance.reload() }, [])
  return (
    <div className="settings-split">
      <Form style={{ width: 340, flex: 'none' }}>
        <Section>
          <Row label={L('テーマ')}><Select<Theme> value={prefs.theme} onChange={(v) => prefs.set('theme', v)} options={options(THEME_LABELS)} /></Row>
          <Row label={L('移動時にグリッドを表示して吸着')}><Toggle checked={prefs.showGrid} onChange={(v) => prefs.set('showGrid', v)} /></Row>
          <Row label={L('グリッド間隔 {0}', prefs.gridSize)}>
            <input type="range" min={10} max={60} step={5} value={prefs.gridSize} onChange={(e) => prefs.set('gridSize', Number(e.target.value))} aria-label={L('グリッド間隔')} />
          </Row>
          <Row label={L('実行中の接続線を動かす')}><Toggle checked={prefs.animateLines} onChange={(v) => prefs.set('animateLines', v)} /></Row>
          <Row label={L('MCP の作業をアニメーションで表示')} help={L('オフにすると、保存された Card と接続線をすぐに表示します。設定はこのホストの hostd に保存します。')}>
            <Toggle checked={agentAppearance.animateWork} onChange={(v) => void agentAppearance.setAnimateWork(v)} />
          </Row>
          {agentAppearance.error && <div className="error">{agentAppearance.error}</div>}
        </Section>
      </Form>
      <div className="settings-preview">
        <div className="caption secondary">{L('プレビュー（プロジェクトは変わりません）')}</div>
        <CanvasPreview />
      </div>
    </div>
  )
}

/** Two Cards and a running wire, drawn as the canvas draws them. */
function CanvasPreview() {
  const [, tick] = useState(0)
  useEffect(() => {
    if (!prefs.animateLines) return
    const t = setInterval(() => tick((x) => x + 1), 1000 / 30)
    return () => clearInterval(t)
  }, [prefs.animateLines])
  const W = 300, H = 220, g = prefs.gridSize
  const phase = prefs.animateLines ? -((Date.now() / 1000) * 30) % 14 : 0
  const a = { x: 40, y: 24 }
  const b = { x: 160, y: 140 }
  const cw = 100, ch = 48
  const from = { x: a.x + cw / 2, y: a.y + ch }
  const to = { x: b.x + cw / 2, y: b.y }
  const d = `M${from.x},${from.y} C${from.x},${(from.y + to.y) / 2} ${to.x},${(from.y + to.y) / 2} ${to.x},${to.y}`
  return (
    <svg width={W} height={H} className="canvas-preview" role="img" aria-label={L('Canvas のプレビュー')}>
      <rect width={W} height={H} fill="var(--text-bg)" />
      {prefs.showGrid && Array.from({ length: Math.ceil(W / g) }, (_, i) => Array.from({ length: Math.ceil(H / g) }, (_, j) => (
        <circle key={`${i}-${j}`} cx={i * g + 0.8} cy={j * g + 0.8} r={0.8} fill="var(--grid-dot)" />
      )))}
      {[a, b].map((p, i) => (
        <g key={i}>
          <rect x={p.x} y={p.y} width={cw} height={ch} rx={8} fill="var(--control-bg)" stroke="var(--separator-strong)" />
          <text x={p.x + 10} y={p.y + 20} fontSize={11} fontWeight={600} fill="var(--label)">{i === 0 ? 'load' : 'analyze'}</text>
          <text x={p.x + 10} y={p.y + 36} fontSize={9} fill="var(--secondary)">{i === 0 ? 'Python' : 'C++'}</text>
        </g>
      ))}
      <path d={d} fill="none" stroke="var(--accent)" strokeWidth={1.8} strokeDasharray={prefs.animateLines ? '8 6' : undefined} strokeDashoffset={phase} />
    </svg>
  )
}

const SAMPLES: Record<string, string> = {
  python: `# Collatz steps for one starting value
def steps(n: int, limit: int = 1000) -> list[int]:
    """Returns the sequence down to 1."""
    seen = [n]
    while n != 1 and len(seen) < limit:
        if n % 2 == 0:
            n = n // 2
        else:
            n = 3 * n + 1
        seen.append(n)
    return seen

print("27 ->", len(steps(27)) - 1, "steps")
`,
  cpp: `// Collatz steps for one starting value
#include <cstdint>
#include <vector>

std::vector<uint64_t> steps(uint64_t n, size_t limit = 1000) {
  std::vector<uint64_t> seen{n};
  while (n != 1 && seen.size() < limit) {
    if (n % 2 == 0) {
      n /= 2;
    } else {
      n = 3 * n + 1;  // may overflow for large n
    }
    seen.push_back(n);
  }
  return seen;
}
`,
  nix: `# A Nix definition with a helper export
{ params, inputs }:
{
  exports = { scale = x: x * 2; };
}
`,
}

function EditorSettings() {
  const [language, setLanguage] = useState('python')
  const [sample, setSample] = useState(SAMPLES.python)
  return (
    <div className="settings-split">
      <Form style={{ width: 300, flex: 'none' }}>
        <Section>
          <Row label={L('インデント幅')}><Segmented<number> value={prefs.indentWidth} onChange={(v) => prefs.set('indentWidth', v)} options={[2, 4, 8].map((n) => ({ value: n, label: String(n) }))} /></Row>
          <Row label={L('インデントガイドを表示')}><Toggle checked={prefs.showIndentGuides} onChange={(v) => prefs.set('showIndentGuides', v)} /></Row>
          <Row><Stepper label={L('文字サイズ: {0}', prefs.editorFontSize)} value={prefs.editorFontSize} min={9} max={24} onChange={(v) => prefs.set('editorFontSize', v)} /></Row>
          <Row label={L('配色')}><Select<EditorTheme> value={prefs.editorTheme} onChange={(v) => prefs.set('editorTheme', v)} options={options(EDITOR_THEME_LABELS)} /></Row>
        </Section>
      </Form>
      <div className="settings-preview">
        <Segmented<string> value={language} width={240} onChange={(l) => { setLanguage(l); setSample(SAMPLES[l] ?? '') }}
          options={[{ value: 'python', label: 'Python' }, { value: 'cpp', label: 'C++' }, { value: 'nix', label: 'Nix' }]} />
        {/* The same editor as Card settings: what you see here is what you get there. */}
        <CodeEditor key={`${prefs.editorFontSize}-${prefs.indentWidth}-${prefs.showIndentGuides}-${prefs.editorTheme}`} text={sample} onChange={setSample} language={language} style={{ height: 300 }} />
        <div className="row"><InfoButton>{L('サンプルは編集して試せます（保存されません）。Tab はインデント幅の空白を入れます。')}</InfoButton></div>
      </div>
    </div>
  )
}

function ShortcutSettings() {
  const [recording, setRecording] = useState<ShortcutAction>()
  // Captures the next key press while recording a shortcut (the app's own
  // shortcuts pause while body[data-recording] is set).
  useEffect(() => {
    if (!recording) return
    document.body.dataset.recording = '1'
    const key = (e: KeyboardEvent) => {
      if (['Meta', 'Control', 'Alt', 'Shift', 'CapsLock'].includes(e.key) || e.isComposing) return
      e.preventDefault()
      e.stopPropagation()
      const b = eventBinding(e)
      // Canvas keys may be single keys (they never reach a text field); the others need a modifier.
      if (!b.command && !b.control && !b.option) {
        if (e.key === 'Escape') return setRecording(undefined)
        if (!CANVAS_ONLY.has(recording)) return
      }
      prefs.setShortcut(recording, b)
      setRecording(undefined)
    }
    window.addEventListener('keydown', key, true)
    return () => {
      delete document.body.dataset.recording
      window.removeEventListener('keydown', key, true)
    }
  }, [recording])
  return (
    <div className="col gap8 pad16 fill">
      <div className="table shortcut-table flex1" style={{ margin: 0 }}>
        <div className="table-head three"><span>{L('操作')}</span><span>{L('キー')}</span><span /></div>
        {SHORTCUT_ACTIONS.map((a) => {
          const c = prefs.conflict(prefs.shortcut(a), a)
          return (
            <div key={a} className="table-row three">
              <span>{SHORTCUT_TITLES[a]}{CANVAS_ONLY.has(a) && <span className="shortcut-scope" title={L('Canvas にフォーカスがあるときだけ働きます（文字の入力中は働きません）')}>Canvas</span>}</span>
              <span className="row gap6 center">
                <span className="mono" style={{ color: recording === a ? 'var(--accent)' : undefined }}>{recording === a ? L('キーを押してください…') : bindingLabel(prefs.shortcut(a))}</span>
                {c && <Icon name="exclamationmark.triangle.fill" style={{ color: 'var(--yellow)' }} title={L('「{0}」と重複しています', SHORTCUT_TITLES[c])} />}
              </span>
              <span className="row gap6">
                <Button small onClick={() => setRecording(recording === a ? undefined : a)}>{recording === a ? L('キャンセル') : L('変更')}</Button>
                <Button small disabled={!prefs.isCustom(a)} onClick={() => prefs.setShortcut(a, undefined)}>{L('デフォルト')}</Button>
              </span>
            </div>
          )
        })}
      </div>
      <div className="row"><InfoButton>{L('変更はメニューにすぐ反映されます。ほかに ⌘Z / ⇧⌘Z（取り消す・やり直す）、Delete（選択の削除）、⌘,（アプリ設定）が使えます。ブラウザが予約しているキー（⌘W・⌘T・⌘N・⌘Q など）は割り当てても届きません。')}</InfoButton></div>
    </div>
  )
}

type SkillFolder = { path: string; enabled: boolean }

function SkillSettings() {
  type Snapshot = { skillFolders: SkillFolder[]; revision: string }
  const [snapshot, setSnapshot] = useState<Snapshot>()
  const folders = snapshot?.skillFolders
  const [saveError, setSaveError] = useState<string>()
  const [saving, setSaving] = useState(false)
  const [exists, setExists] = useState<Record<string, boolean>>({})
  const [query, setQuery] = useState('')
  const [state, setState] = useState<'idle' | 'loading' | 'loaded' | { failed: string }>('idle')
  const [found, setFound] = useState<Skill[]>([])
  const [picking, setPicking] = useState(false)

  /** Reads the folders on the host; a slow or missing folder never blocks the window. */
  const reload = async (updated?: Snapshot) => {
    setState('loading')
    try {
      const current = updated ?? await api<Snapshot>('/api/settings')
      setSnapshot(current)
      const f = current.skillFolders
      const ex = await api<Record<string, boolean>>('/api/settings/skillFolderStatus', { paths: f.map((x) => x.path) })
      setExists(ex)
      setFound(await api<Skill[]>('/api/skills', { folders: f }))
      const missing = f.filter((x) => x.enabled && !ex[x.path]).map((x) => x.path)
      setState(missing.length ? { failed: L('見つからないフォルダ: ') + missing.join(', ') } : 'loaded')
    } catch (e) {
      setState({ failed: rpcErrorText(e) })
    }
  }
  useEffect(() => {
    void reload()
    return onServerEvent(e => { if (e.type === 'reconnected') void reload() })
  }, [])
  const save = async (next: SkillFolder[]) => {
    if (!snapshot || saving) return
    setSaving(true)
    setSaveError(undefined)
    try {
      await reload(await api<Snapshot>('/api/settings', { skillFolders: next, revision: snapshot.revision }))
    } catch (e) {
      setSaveError(rpcErrorText(e))
      await reload()
    } finally {
      setSaving(false)
    }
  }
  const q = query.toLowerCase()
  const shown = found.filter((s) => !q || s.name.toLowerCase().includes(q) || s.description.toLowerCase().includes(q))
  return (
    <div className="col gap8 pad16 fill">
      <div className="groupbox col gap4">
        <div className="row gap4 center"><span className="headline">{L('フォルダ')}</span><InfoButton>{L('ここで一覧に表示する Skill のフォルダです。各フォルダの `<名前>/SKILL.md` または `<名前>.md` を読み込みます。外部クライアントにフォルダへのアクセス権は付与されません。')}</InfoButton></div>
        {folders && !folders.length && <div className="secondary">{L('フォルダはありません')}</div>}
        {folders?.map((f) => (
          <div key={f.path} className="skill-folder-row">
            <input type="checkbox" disabled={saving} checked={f.enabled} aria-label={L('{0} を使う', f.path)} onChange={(e) => void save(folders.map((x) => (x.path === f.path ? { ...x, enabled: e.target.checked } : x)))} />
            <Icon name={exists[f.path] === false ? 'folder.badge.questionmark' : 'folder'} style={{ color: exists[f.path] === false ? 'var(--orange)' : 'var(--secondary)' }} />
            <span className="ellipsis flex1" title={f.path}>{f.path}</span>
            <Button kind="borderless" iconOnly icon="minus.circle" disabled={saving} help={L('一覧から外す')} onClick={() => void save(folders.filter((x) => x.path !== f.path))} />
          </div>
        ))}
        <div className="row gap8">
          <Button disabled={!snapshot || saving} onClick={() => setPicking(true)}>{L('フォルダを追加…')}</Button>
          <Button disabled={saving || state === 'loading'} onClick={() => { setSaveError(undefined); void reload() }}>{L('再読込')}</Button>
        </div>
      </div>
      <div className="row gap8 center">
        <TextField value={query} onChange={setQuery} placeholder={L('Skill を検索')} style={{ flex: 1 }} />
        {state === 'loading' && <span className="spinner" style={{ width: 14, height: 14 }} />}
      </div>
      <div className="list bordered flex1">
        {saveError && <div className="list-row error">{saveError}</div>}
        {typeof state === 'object' && <div className="list-row" style={{ color: 'var(--red)' }}><Icon name="exclamationmark.triangle.fill" />{state.failed}</div>}
        {state === 'loading' && !found.length ? <div className="list-row secondary">{L('読み込み中…')}</div>
          : !shown.length ? <div className="list-row secondary">{found.length ? L('一致する Skill はありません') : L('Skill はまだありません')}</div>
          : shown.map((sk) => (
            <div key={sk.path} className="list-row col-start">
              <div className="mono callout">${sk.name}</div>
              <div className="caption secondary ellipsis">{sk.description} · {sk.source_folder}</div>
            </div>
          ))}
      </div>
      {picking && <FolderPicker message={L('Skill のフォルダを選んでください')} onClose={() => setPicking(false)} onPick={(p) => {
        setPicking(false)
        if (folders && !folders.some((f) => f.path === p)) void save([...folders, { path: p, enabled: true }])
      }} />}
    </div>
  )
}

function GuideSettings() {
  useObserve(guide)
  return (
    <Section title={L('デモガイド')}>
      <Row><Button disabled={guide.offersDemo} onClick={() => void guide.resetIntroduction()}>{L('初回の案内（デモの勧誘）をもう一度表示')}</Button></Row>
      {guide.offersDemo && <Row><span className="label callout" style={{ color: 'var(--green)', whiteSpace: 'normal' }}><Icon name="checkmark.circle.fill" />{L('設定しました。Home に戻ると、ツグミが「何をしてみますか？」と尋ねます。')}</span></Row>}
    </Section>
  )
}

/** RPC endpoints of the environments this server has started (loopback only). */
function ConnectionSettings() {
  const [list, setList] = useState<Awaited<ReturnType<typeof environmentHost.list>>>()
  const [problem, setProblem] = useState<string>()
  useEffect(() => {
    void environmentHost.list().then(setList, (error) => setProblem(rpcErrorText(error)))
  }, [])
  return (
    <div className="col gap8 pad16 fill">
      <McpConnections />
      <div className="row gap4 center"><span className="headline">{L('開いているプロジェクトの接続先')}</span><InfoButton>{L('開いているプロジェクトの tsugumid への接続先です。127.0.0.1 にだけ公開しています。外部クライアント（別の UI・Agent）は同じ RPC 契約で接続でき、認証 token は control フォルダの server.ready（0600）にだけ置かれます。')}</InfoButton></div>
      <div className="list bordered flex1">
        {list?.map((e) => (
          <div key={e.key} className="list-row col-start gap4">
            <div className="row gap6 center">
              <span style={{ color: e.state.state === 'ready' ? 'var(--green)' : 'var(--secondary)' }}>●</span>
              <b>{e.name}</b>
              <span className="secondary">{e.state.state === 'ready' ? L('接続中') : e.state.state}</span>
            </div>
            {e.state.state === 'ready' && (
              <>
                <div className="row gap6 center"><span className="caption mono selectable">{e.state.endpoint}</span><Button small onClick={() => void copyText(e.state.endpoint!)}>{L('コピー')}</Button></div>
                <div className="row gap6 center"><span className="caption mono ellipsis selectable">{e.state.readyFile}</span><Button small onClick={() => void copyText(e.state.readyFile!)}>{L('パスをコピー')}</Button></div>
                <div className="caption2 secondary">project_id {e.state.projectId}</div>
              </>
            )}
          </div>
        ))}
        {problem && <span className="caption selectable" role="alert">{problem}</span>}
        {list?.length === 0 && <Empty small title={L('開いているプロジェクトはありません')} icon="network.slash" />}
      </div>
    </div>
  )
}

