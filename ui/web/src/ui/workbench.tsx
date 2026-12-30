// Tabs of one project (the root workflow and opened child workflows) and the
// workbench of the active tab: the sidebar, the canvas with the log/timeline/
// terminal panel under it, and the MCP activity panel. While the environment
// starts the loading screen covers the window; when it stopped or failed a
// problem page takes the canvas's place.
import { ReactNode, useEffect, useRef, useState } from 'react'
import { app } from '../model/app'
import { useObserve } from './useObserve'
import { CardKey, diagnosticCodeName, key, path } from '../model/documentValues'
import { ProjectSession } from '../model/session'
import { cardState } from '../model/cardRunState'
import { failureText } from '../model/workerSelection'
import { canvasFor } from '../model/canvas'
import { Workspace, WorkflowTab } from '../model/workspace'
import { D } from '../wire/rpc'
import { CanvasWorkspace } from './canvasWorkspace'
import { McpActivity } from '../model/toolCall'
import { McpPanel, PermissionHost, PermissionPrompt } from './toolCall'
import { guide, OPEN_PANELS } from '../model/guide'
import { Button, Confirm, copyText, dragResize, Empty, Popover, Spinner, Value } from './controls'
import { LoadingContent, TsugumiLoadingView } from './home'
import { Icon } from './icons'
import { LogTimelinePanel } from './logs'
import { WorkbenchSidebar } from './sidebar'
import { L } from '../i18n'
import type { EnvPublicState } from '../wire/environment'
import * as H from '../../shared/gen/tsugumi/host'

const readWidth = (k: string, fallback: number) => {
  try {
    const v = Number(localStorage.getItem(k))
    return Number.isFinite(v) && v > 0 ? v : fallback
  } catch {
    return fallback
  }
}

/** A column beside the content with a draggable edge (the sidebar and MCP activity). */
function SidePane({ side, storageKey, initial, min, max, className, children }: {
  side: 'left' | 'right'; storageKey: string; initial: number; min: number; max: number; className?: string; children: ReactNode
}) {
  const [width, setWidth] = useState(() => Math.min(max, Math.max(min, readWidth(storageKey, initial))))
  const down = (e: React.MouseEvent) => {
    e.preventDefault()
    const x0 = e.clientX, w0 = width
    let final = width
    const move = (m: MouseEvent) => {
      const w = Math.min(max, Math.max(min, w0 + (side === 'left' ? 1 : -1) * (m.clientX - x0)))
      setWidth(w)
      final = w
    }
    dragResize(move, () => {
      try { localStorage.setItem(storageKey, String(Math.round(final))) } catch {}
    })
  }
  return (
    <div className={`side-pane side-${side} ${className ?? ''}`} style={{ width }}>
      {children}
      <div className="side-pane-handle" onMouseDown={down} />
    </div>
  )
}

export function WorkflowTabs({ workspace, session, onSwitchProject }: { workspace: Workspace; session: ProjectSession; onSwitchProject?: () => void }) {
  useObserve(workspace, session)
  const tab = workspace.active
  useEffect(() => {
    const reveal = (card: CardKey) => {
      workspace.openTab(path(card).slice(0, -1))
      const tab = workspace.active
      if (tab) { tab.setSelection([card]); requestAnimationFrame(() => canvasFor(session, tab).reveal(card)) }
    }
    app.cardNavigators.set(session, reveal)
    return () => { if (app.cardNavigators.get(session) === reveal) app.cardNavigators.delete(session) }
  }, [workspace, session])
  useEffect(() => {
    document.title = session.scopeName([])
  })
  const problem = hasProblem(session)
  const [activity] = useState(() => new McpActivity())
  useEffect(() => {
    if (session.projectId) return activity.observe(session.projectId)
  }, [activity, session.projectId])
  // A scripted demo follows the project's real runs.
  const runKey = guide.runKey(session)
  useEffect(() => {
    if (!onSwitchProject) return
    guide.setContext(session, tab)
    guide.observe(session)
  }, [runKey, session, tab, session.runActive, guide.tour?.path, guide.tour?.started, onSwitchProject])
  // Tsugumi opens what it shows (a panel under the canvas, the versions, a Card's settings), and points into a Card in Card
  // (or back at a root Card): the canvas shows that workflow.
  useObserve(guide)
  useEffect(() => {
    const r = guide.openRequest
    if (!onSwitchProject || !r) return
    guide.openRequest = undefined
    const panel = OPEN_PANELS[r]
    if (panel) {
      workspace.set('bottomPanel', panel)
      workspace.set('showBottom', true)
      guide.actionFinished('open:' + r, session.dir)
      return
    }
    if (r === 'versions') { app.openWindow(session, { kind: 'versions' }); guide.actionFinished('open:' + r, session.dir); return }
    if (!r.startsWith('card:')) return
    const p = r.slice(5)
    const k = session.instance(p) ? p : key([...(tab?.scope ?? []), ...p.split('/')])
    if (session.instance(k)) { app.openWindow(session, { kind: 'card', card: k }); guide.actionFinished('open:' + r, session.dir) }
  }, [guide.openRequest])
  useEffect(() => {
    const s = guide.scopeRequest
    if (!onSwitchProject || !s || !tab) return
    guide.scopeRequest = undefined
    if (session.kind(key(s)) === 'subgraph') tab.enter(s)
  }, [guide.scopeRequest])
  useEffect(() => {
    const h = guide.highlight
    if (!onSwitchProject || !h || !tab?.scope.length) return
    // Run and stop are the root start Card's button.
    if (h === 'run' || h === 'stop') { tab.enter([]); return }
    if (!h.startsWith('card:') || h.slice(5).includes('/')) return
    const id = h.slice(5)
    if (!session.instance(key([...tab.scope, id])) && session.instance(key([id]))) tab.enter([])
  }, [guide.highlight])
  return (
    <div className="window workflow-window">
      {session.projectTrust === 0 && <Confirm title={L('このプロジェクトを信頼しますか？')}
        message={L('信頼すると、MCP でこのプロジェクトの Skill を自動で参照してよいことを伝えます。使うかどうかは外部クライアントが決めます。')} confirm={L('信頼する')}
        onConfirm={() => void session.setProjectTrust(true)} onCancel={() => void session.setProjectTrust(false)} cancel={L('信頼しない')} dismissOnConfirm={false} />}
      {workspace.showSidebar && tab && (
        <SidePane side="left" storageKey="tsugumi.sidebar.width" initial={250} min={200} max={380} className="sidebar-pane">
          <div className="sidebar-top">
            <Button kind="borderless" small iconOnly icon="sidebar.left" help={L('サイドバーを隠す')} onClick={() => workspace.set('showSidebar', false)} />
          </div>
          <WorkbenchSidebar workspace={workspace} session={session} tab={tab} />
        </SidePane>
      )}
      <div className={`workflow-detail${workspace.showSidebar ? '' : ' sidebar-hidden'}`}>
        {!workspace.showSidebar && (
          <Button kind="borderless" iconOnly icon="sidebar.left" className="sidebar-show material" help={L('サイドバーを表示')} onClick={() => workspace.set('showSidebar', true)} />
        )}
        {problem ? (
          // Nothing of the canvas stays behind the problem: it replaces the content.
          <EnvironmentProblemView session={session} onSwitchProject={onSwitchProject} />
        ) : (
          <>
            {workspace.tabs.length > 1 && (
              <div className="tabbar" role="tablist">
                {workspace.tabs.map((t) => <TabButton key={t.id} t={t} active={t.id === tab?.id} session={session} workspace={workspace} />)}
              </div>
            )}
            {tab && <Workbench key={tab.id} workspace={workspace} session={session} tab={tab} />}
          </>
        )}
      </div>
      {!problem && workspace.showMcpActivity && (
        <SidePane side="right" storageKey="mcp.width" initial={360} min={300} max={900} className="mcp-pane">
          <McpPanel workspace={workspace} session={session} activity={activity} />
        </SidePane>
      )}
      <LoadingOverlay content={loadingContent(session)} onCancel={
        ['starting', 'reconnecting'].includes(session.environment.state) ? () => void session.stopEnvironment() : undefined
      } />
      {onSwitchProject && <PermissionHost activity={activity} session={session} />}
    </div>
  )
}

function TabButton({ t, active, session, workspace }: { t: WorkflowTab; active: boolean; session: ProjectSession; workspace: Workspace }) {
  useObserve(t)
  return (
    <div className={`tab${active ? ' active' : ''}`} role="tab" aria-selected={active} onClick={() => workspace.selectTab(t.id)}>
      <Icon name={t.scope.length === 0 ? 'square.stack.3d.up.fill' : 'square.stack.3d.up'} size={12} />
      <span className="ellipsis">{session.scopeName(t.scope)}</span>
      <Button kind="borderless" small iconOnly icon="xmark" help={L('タブを閉じる')} onClick={() => workspace.closeTab(t.id)} />
    </div>
  )
}

/** Canvas and the log/timeline/terminal panel of one tab (the sidebar and
 *  MCP activity belong to the window). */
function Workbench({ workspace, session, tab }: { workspace: Workspace; session: ProjectSession; tab: WorkflowTab }) {
  useObserve(workspace, tab)
  useEffect(() => {
    session.saveViewSoon(tab.scope, tab.selection)
  }, [session, tab, tab.scope, tab.selection])
  return (
    <div className="workbench">
      <div className="workbench-canvas">
        <CanvasWorkspace workspace={workspace} session={session} tab={tab} onSwitchProject={workspace.switchProject}
          bottomTrailing={<StatusBar workspace={workspace} session={session} />} />
      </div>
      {workspace.showBottom && <LogTimelinePanel workspace={workspace} session={session} tab={tab} />}
    </div>
  )
}

// ---- Environment: loading screen and problem page ----------------------------------------

/** What the loading screen says while the environment starts or the project
 *  opens; undefined once connected or when there is a problem to show instead. */
export function loadingContent(session: ProjectSession): LoadingContent | undefined {
  if (session.connected || session.restartingEnvironment) return undefined
  const dirty = session.dirty
  const env = session.environment
  switch (env.state) {
    case 'failed':
    case 'stopped':
      return undefined
    case 'reconnecting':
      return { title: L('再接続中'), dirty }
    case 'starting':
      return { title: env.message || L('起動中'), fraction: env.fraction, dirty }
    case 'ready':
      if (session.connectionMessage) return undefined
      return { title: L('読み込み中'), dirty }
  }
}

/** Whether the environment or the project cannot be used now (a problem is
 *  shown instead of the canvas). */
export function hasProblem(session: ProjectSession): boolean {
  if (session.connected || session.restartingEnvironment) return false
  const st = session.environment.state
  if (st === 'failed' || st === 'stopped') return true
  if (st === 'ready') return !!session.connectionMessage
  return false
}

/** The loading screen over the window, kept at least 300 ms so it never
 *  flickers, fading in quickly and out a little slower. */
function LoadingOverlay({ content, onCancel }: { content?: LoadingContent; onCancel?: () => void }) {
  const [shown, setShown] = useState(content)
  const [leaving, setLeaving] = useState(false)
  const since = useRef(content ? Date.now() : 0)
  const key = content ? JSON.stringify(content) : ''
  useEffect(() => {
    if (content) {
      if (!shown || leaving) since.current = Date.now()
      setShown(content)
      setLeaving(false)
      return
    }
    if (!shown) return
    const wait = Math.max(0, 300 - (Date.now() - since.current))
    const t1 = setTimeout(() => setLeaving(true), wait)
    const t2 = setTimeout(() => {
      setShown(undefined)
      setLeaving(false)
    }, wait + 200)
    return () => {
      clearTimeout(t1)
      clearTimeout(t2)
    }
  }, [key])
  if (!shown) return null
  return (
    <div className={`loading-overlay${leaving ? ' leaving' : ''}`} style={{ pointerEvents: content ? 'auto' : 'none' }}>
      <TsugumiLoadingView content={shown} onCancel={onCancel} />
    </div>
  )
}

interface Problem {
  icon: string
  color: string
  title: string
  message: string
  recovery?: string
  log: string
  canStop: boolean
  /** The line of the log that says why (tsugumid's last error). */
  cause?: string
}

/** The last error line of tsugumid's log, without its time and level. */
function causeIn(log: string): string | undefined {
  const line = log.split('\n').reverse().find((l) => l.includes(' error '))
  if (!line) return undefined
  const i = line.indexOf(' error ')
  return line.slice(i + ' error '.length).trim()
}

export function environmentFailureText(env: EnvPublicState, localize = L): Pick<Problem, 'message' | 'recovery' | 'cause'> {
  if (env.staleProjectState) return { message: localize('このプロジェクトの保存データは古い形式です。退避すると、新しい形式で開けます。') }
  const missing = env.missingRunSettings
  if (missing) {
    return { message: localize('プロジェクト内の「{0}」に、実行の設定 {1} が書かれていません。このバージョンの Tsugumi では必ず書く設定です。', missing.path, missing.settings.join(', ')),
      recovery: localize('「実行の設定を追加して開く」を押すと、新しいプロジェクトと同じ値をこのファイルに書き込んでから開きます。書き込んだ値はプロジェクトの設定で確かめ、変更できます。') }
  }
  const invalid = env.invalidDocument
  if (!invalid) {
    return { message: env.message ?? '', recovery: localize('ログを確認してから、再試行してください。'), cause: causeIn(env.log ?? '') }
  }
  const file = invalid.path
    ? localize('プロジェクト内の「{0}」は、このバージョンの Tsugumi では無効です。', invalid.path)
    : localize('このバージョンの Tsugumi では、このプロジェクトの文書を読み込めません。')
  return { message: [file, invalid.message].filter(Boolean).join('\n'),
    recovery: localize('エラーメッセージで指摘された箇所を修正または削除してから、再試行してください。') }
}

/** The page shown when the environment did not start (or stopped, or the
 *  project could not be read): what happened, what to do, the actions, and
 *  the log for the details. It replaces the canvas. */
function EnvironmentProblemView({ session, onSwitchProject }: { session: ProjectSession; onSwitchProject?: () => void }) {
  useObserve(session)
  const [showLog, setShowLog] = useState(false)
  const [copied, setCopied] = useState(false)
  const env = session.environment
  const moveAside = env.state === 'failed' && env.staleProjectState === true
  const addRunSettings = env.state === 'failed' && env.missingRunSettings !== undefined
  let p: Problem
  if (env.state === 'failed') {
    p = { icon: 'xmark.octagon.fill', color: 'red', title: addRunSettings ? L('設定不足') : moveAside ? L('旧形式') : env.invalidDocument ? L('形式エラー') : L('起動失敗'),
      ...environmentFailureText(env), log: env.log ?? '', canStop: true }
  } else if (env.state === 'stopped') {
    p = { icon: 'pause.circle.fill', color: 'secondary', title: L('停止済み'), message: '', log: '', canStop: false }
  } else {
    p = session.connectionFailed
      ? { icon: 'exclamationmark.triangle.fill', color: 'orange', title: L('接続失敗'), message: session.connectionMessage ?? '',
          recovery: L('再試行してください。WSL や SSH 越しに使っているときは、このプロジェクトのポートがブラウザから届くかを確かめてください（Web UI の文書の「SSH 越しに使う」）。'), log: '', canStop: true }
      : { icon: 'exclamationmark.triangle.fill', color: 'orange', title: L('読み込み失敗'), message: session.connectionMessage ?? '',
          recovery: L('tsugumi.json などの書式が正しいかを確かめて、もう一度試してください。'), log: '', canStop: true }
  }
  return (
    <div className="problem-page scroll">
      <div className="problem-body">
        <div className="row center gap12">
          <Icon name={p.icon} size={34} style={{ color: `var(--${p.color})` }} />
          <div className="col gap4 min0">
            <div className="title2">{p.title}</div>
            <div className="callout secondary ellipsis-middle" title={session.dir}>{session.scopeName([])} · {session.dir}</div>
          </div>
        </div>
        {(p.message || p.cause || p.recovery) && (
          <details className="problem-section">
            <summary>{L('詳細')}</summary>
            <div className="col gap8 selectable wrap-pre">
              {p.message && <div>{p.message}</div>}
              {p.cause && <div className="callout mono">{p.cause}</div>}
              {p.recovery && <div>{p.recovery}</div>}
            </div>
          </details>
        )}
        {session.dirty && <span className="label callout" style={{ color: 'var(--orange)' }}><Icon name="pencil.circle" />{L('保存できていない変更は保持しています（起動すると保存します）')}</span>}
        <div className="row gap8 center">
          {moveAside
            ? <Button kind="prominent" onClick={() => session.start('moveAside')}>{L('退避して開く')}</Button>
            : addRunSettings
              ? <><Button kind="prominent" onClick={() => session.start('addRunSettings')}>{L('実行の設定を追加して開く')}</Button><Button onClick={() => session.start()}>{L('再試行')}</Button></>
              : <Button kind="prominent" onClick={() => session.start()}>{p.canStop ? L('再試行') : L('起動')}</Button>}
          {p.canStop && <Button onClick={() => void session.stopEnvironment()}>{L('環境を停止')}</Button>}
          <span className="spacer" />
          {onSwitchProject && <Button onClick={onSwitchProject}>{L('別のプロジェクトを開く…')}</Button>}
        </div>
        {p.log && (
          <div className="col gap6">
            <button type="button" className="disclosure-head headline callout" aria-expanded={showLog} onClick={() => setShowLog(!showLog)}>
              <Icon name={showLog ? 'chevron.down' : 'chevron.right'} size={9} />{L('詳しいログ')}
            </button>
            {showLog && (
              <>
                <pre className="problem-log selectable">{p.log.slice(-20000)}</pre>
                <div className="row end">
                  <Button small onClick={() => { void copyText(p.log); setCopied(true) }}>{copied ? L('コピーしました') : L('ログをコピー')}</Button>
                </div>
              </>
            )}
          </div>
        )}
      </div>
    </div>
  )
}

// ---- Status bar --------------------------------------------------------------------

/** A status bar control that looks pressable: a light background, stronger
 *  on hover and when pressed (plain status texts have none). */
const StatusButton = ({ selected, help, onClick, children, label, buttonRef, guide }: {
  selected?: boolean; help?: string; onClick: () => void; children: ReactNode; label?: string; buttonRef?: React.Ref<HTMLButtonElement>; guide?: string
}) => (
  <button ref={buttonRef} type="button" className={`status-button${selected ? ' selected' : ''}`} title={help} aria-label={label} aria-pressed={selected} data-guide={guide}
    onClick={(e) => { e.stopPropagation(); onClick() }}>
    {children}
  </button>
)

/** Saved projects leave the canvas clear. Keep recovery and permission prompts available. */
function StatusBar({ workspace, session }: { workspace: Workspace; session: ProjectSession }) {
  useObserve(workspace, session)
  const [showSync, setShowSync] = useState(false)
  const syncRef = useRef<HTMLButtonElement>(null)
  const sync = session.syncState
  if (sync.kind === 'saved' && !workspace.showSidebar && !showSync && !session.restartingEnvironment && !session.notice && !session.reloadApproval) return null
  return (
    <div className="statusbar-wrap">
      <div className="statusbar material">
        {session.restartingEnvironment && (
          <>
            <span className="label nowrap" title={L('共有するフォルダが変わるため、実行環境を再起動しています')}>
              <Spinner small /><span className="sb-long">{L('実行環境を再起動しています…')}</span>
            </span>
            <span className="vdivider sb-not-min" />
          </>
        )}
        <StatusButton buttonRef={syncRef} help={L('保存・同期の詳細')} guide="save" onClick={() => setShowSync(!showSync)}>
          {sync.kind === 'saved' && <><Icon name="checkmark.icloud" style={{ color: 'var(--green)' }} /><span>{L('保存済み')}</span></>}
          {sync.kind === 'saving' && <><Spinner small /><span>{L('保存中…')}</span></>}
          {sync.kind === 'failed' && <><Icon name="exclamationmark.icloud.fill" style={{ color: 'var(--red)' }} /><span>{L('同期できません')}</span></>}
          {sync.kind === 'offline' && <><Icon name="icloud.slash" className="secondary" /><span>{L('未接続')}</span></>}
        </StatusButton>
        {/* The saved revision; the project's versions (git) open from it. */}
        <span className="sb-full">
          <StatusButton label={L('版の履歴')} help={L('版の履歴を開く（確定 revision {0}）', String(session.rev))} onClick={() => app.openWindow(session, { kind: 'versions' })}>
            <Icon name="point.3.connected.trianglepath.dotted" /><span className="mono-digits">rev {String(session.rev)}</span>
          </StatusButton>
        </span>
        {session.reloadApproval && <PermissionPrompt reload asked={session.reloadApproval.permissions}
          onAnswer={(allow, selected) => void session.answerReloadApproval(allow, selected ?? [])} />}
        <Popover open={showSync} onClose={() => setShowSync(false)} anchor={syncRef} width={440}>
          <div className="popover-body">
            <div className="headline">{L('保存・同期')}</div>
            <Value label={L('確定 revision')} value={String(session.rev)} />
            <Value label={L('実行 revision')} value={String(session.executionRev)} />
            {sync.kind === 'failed' && <div className="selectable wrap-pre" style={{ color: 'var(--red)' }}>{sync.message}</div>}
            <div className="callout secondary">{L('変更は操作するたびに保存されます。MCP や別のウインドウでの変更もすぐに反映されます。')}</div>
            <div className="row gap8 wrap">
              <Button disabled={!session.connected || session.reloadingExternal || !!session.reloadApproval} help={L('Tsugumi の外で編集されたファイルを取り込みます')} onClick={() => void session.reloadExternal()}>{L('外部の変更を再読込')}</Button>
              <Button icon="point.3.connected.trianglepath.dotted" help={L('実行ごとに残った版（git）を枝・タグ・実行結果と一緒に見ます')}
                onClick={() => { setShowSync(false); app.openWindow(session, { kind: 'versions' }) }}>{L('版の履歴…')}</Button>
            </div>
          </div>
        </Popover>
        {session.notice && (
          <span className="row center gap4 min0">
            <span className="label secondary ellipsis notice" title={session.notice}><Icon name="info.circle" /><span className="ellipsis">{session.notice}</span></span>
            <Button kind="borderless" small iconOnly icon="xmark" help={L('閉じる')} onClick={() => { session.notice = undefined; session.changed() }} />
          </span>
        )}
      </div>
    </div>
  )
}

/** Diagnostics and Card failures; a row jumps to its Card or its log. */
export function IssueList({ workspace, session, tab, onDone }: { workspace: Workspace; session: ProjectSession; tab: WorkflowTab; onDone?: () => void }) {
  useObserve(session)
  const issues: { id: string; error: boolean; title: string; detail: string; card?: string[]; run: boolean }[] = []
  for (const [k, c] of [...session.cardStates].sort(([a], [b]) => a.localeCompare(b))) {
    if (c.state === D.CardState.failed || c.state === D.CardState.blocked) {
      issues.push({ id: 'run:' + k, error: c.state === D.CardState.failed, title: `${session.displayName(k)}: ${cardState(c.state).label}`, detail: c.failure ?? '', card: path(k), run: true })
    }
  }
  const failure = session.runStatus?.failure
  if (failure && !issues.some(i => i.error)) {
    issues.unshift({ id: 'run', error: true, title: L('失敗'), detail: failureText(failure) ?? D.FailureKind[failure.kind], run: true })
  }
  issues.sort((a, b) => Number(b.error) - Number(a.error))
  for (const d of session.diagnostics) {
    issues.push({ id: d.id, error: d.error, title: d.code === D.DiagnosticCode.unreachable_card ? L('Trigger からこの Card に到達する経路がありません。') : d.message, detail: [d.card ? session.displayPath(d.card) : undefined, d.path, diagnosticCodeName(d.code)].filter(Boolean).join(' · '), card: d.card, run: false })
  }
  if (!issues.length) return <Empty title={L('問題はありません')} icon="checkmark.seal" />
  const reveal = (card: string[]) => {
    tab.enter(card.slice(0, -1))
    tab.setSelection([key(card)])
    canvasFor(session, tab).reveal(key(card))
    onDone?.()
  }
  return (
    <div className="list">
      {issues.map((i) => (
        <div key={i.id} className="list-row issue">
          <Icon name={i.error ? 'xmark.circle.fill' : 'exclamationmark.triangle.fill'} style={{ color: i.error ? 'var(--red)' : 'var(--yellow)' }} />
          <div className="flex1 min0">
            <div className="selectable">{i.title}</div>
            {i.detail && <div className="caption secondary clamp3">{i.detail}</div>}
          </div>
          {i.card && <Button kind="borderless" small onClick={() => reveal(i.card!)}>{L('表示')}</Button>}
          {i.run && <Button kind="borderless" small onClick={() => {
            workspace.showLog(i.card ? key(i.card) : undefined, undefined, undefined, session.currentRunId)
            onDone?.()
          }}>{L('ログ')}</Button>}
        </div>
      ))}
    </div>
  )
}

export type { CardKey }
