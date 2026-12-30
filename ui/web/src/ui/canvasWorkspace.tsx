// The canvas with its floating controls: the project's title (with where the
// canvas is), the run control, Drafts and the project's actions at the top;
// temporary zoom and sync notices at the bottom.
import { ReactNode, useEffect, useRef, useState } from 'react'
import { canvasFor } from '../model/canvas'
import { useObserve } from './useObserve'
import { prefs, tip } from '../model/prefs'
import { cardState, runState, runStateStage } from '../model/cardRunState'
import { key } from '../model/documentValues'
import { ProjectSession } from '../model/session'
import { formatDuration } from '../model/format'
import { STAGE_INFO } from '../model/canvasKit'
import { Workspace, WorkflowTab } from '../model/workspace'
import { get, str } from '../../shared/json'
import { D } from '../wire/rpc'
import { GraphCanvas } from './canvas'
import { RunGear } from './cardNode'
import { newCardItems, TemplatePicker, type TemplatePlacement } from './cardTemplates'
import { GuideCorner, GuideNest } from './guide'
import { Button, Divider, MenuButton, Popover } from './controls'
import { Icon } from './icons'
import { IssueList } from './workbench'
import { L } from '../i18n'

export function CanvasWorkspace({ workspace, session, tab, onSwitchProject, bottomTrailing }: {
  workspace: Workspace; session: ProjectSession; tab: WorkflowTab
  /** Back to Home (the house button). */
  onSwitchProject?: () => void
  /** Shown at the right of the bottom row (the status bar). */
  bottomTrailing?: ReactNode
}) {
  useObserve(workspace, session, tab)
  return (
    <div className="cv-workspace">
      <GraphCanvas workspace={workspace} session={session} tab={tab} />
      {/* One row so the controls never overlap; the run control stays centered when there is room. */}
      <div className="cv-top">
        <Breadcrumbs workspace={workspace} session={session} tab={tab} />
        <span className="cv-spacer" />
        <CanvasRunControl workspace={workspace} session={session} tab={tab} />
        <CanvasDraftControls workspace={workspace} session={session} tab={tab} />
        <CanvasCommentControls workspace={workspace} session={session} tab={tab} />
        <ProjectActions workspace={workspace} session={session} onSwitchProject={onSwitchProject} />
      </div>
      {onSwitchProject && <GuideCorner session={session} tab={tab} />}
      <div className="cv-bottom">
        <ViewControls session={session} tab={tab} />
        <span className="cv-spacer" />
        {bottomTrailing}
      </div>
    </div>
  )
}

/** Project navigation, the demo guide and external activity. */
export function ProjectActions({ workspace, onSwitchProject }: { workspace: Workspace; session: ProjectSession; onSwitchProject?: () => void }) {
  return (
    <div className="capsule material cv-actions">
      {onSwitchProject && <Button kind="borderless" iconOnly icon="house" guide="home" onClick={onSwitchProject} help={tip(L('Home へ戻る'), 'home')} />}
      {/* Another project beside this one: each browser tab has its own. */}
      {onSwitchProject && <Button kind="borderless" iconOnly icon="plus.square" onClick={() => window.open(location.pathname, '_blank')} help={L('新しいタブで Home を開く')} />}
      {onSwitchProject && <GuideNest />}
      <Button kind="borderless" small pressed={workspace.showMcpActivity} guide="mcp"
        help={tip(L('MCP のアクティビティ'), 'toggleMcpActivity')}
        onClick={() => workspace.set('showMcpActivity', !workspace.showMcpActivity)}>MCP</Button>
    </div>
  )
}

/** The project's title and where the canvas is (Card in Card), in one place. */
function Breadcrumbs({ workspace, session, tab }: { workspace: Workspace; session: ProjectSession; tab: WorkflowTab }) {
  const goUp = () => {
    if (tab.back.length) tab.goBack()
    else if (tab.scope.length) tab.enter(tab.scope.slice(0, -1))
  }
  return (
    <div className="capsule material cv-breadcrumbs">
      {!(tab.scope.length === 0 && tab.back.length === 0) && <Button kind="borderless" small iconOnly icon="chevron.backward" help={L('戻る')} onClick={goUp} />}
      <button type="button" className="cv-crumb-root" title={session.dir} aria-expanded={tab.scope.length ? undefined : workspace.showSidebar} onClick={() => tab.scope.length ? tab.enter([]) : workspace.set('showSidebar', !workspace.showSidebar)}>{session.scopeName([])}</button>
      {!tab.scope.length && <Icon name="chevron.down" className="secondary" size={9} />}
      {tab.scope.map((_, i) => (
        <span key={i} className="cv-crumb">
          <Icon name="chevron.right" size={9} className="secondary" />
          <button type="button" className="link cv-ellipsis" onClick={() => tab.enter(tab.scope.slice(0, i + 1))}>{session.scopeName(tab.scope.slice(0, i + 1))}</button>
        </span>
      ))}
    </div>
  )
}

/** The run's indicator: the gear while it runs (still while it only waits),
 *  the last run's state symbol otherwise. */
function RunStateIndicator({ active, waiting, state }: { active: boolean; waiting: boolean; state: D.RunState }) {
  if (active) return <RunGear size={15} waiting={waiting} />
  const info = runState(state)
  return <Icon name={info.icon} style={{ color: `var(--${info.color})` }} />
}

/** The run's state and what it is doing now, elapsed time and the issue list.
 *  A run starts and stops from the start Card's button and with the run and
 *  stop shortcuts (⌘R, ⌘.). Per-Card counts and details are on the Cards, in the history
 *  and on the timeline (a share of finished Cards says nothing about a run
 *  with loops, so there is no progress bar). */
export function CanvasRunControl({ workspace, session, tab }: { workspace: Workspace; session: ProjectSession; tab: WorkflowTab }) {
  useObserve(session, prefs)
  const [templatePlacement, setTemplatePlacement] = useState<TemplatePlacement>()
  const [showIssues, setShowIssues] = useState(false)
  const issues = useRef<HTMLSpanElement>(null)
  // Shown as running from the start, and for a moment after a quick run, so
  // a short run reads as one step instead of a flicker.
  const [shownActive, setShownActive] = useState(session.runActive)
  const since = useRef(0)
  const [, tick] = useState(0)
  useEffect(() => {
    if (session.runActive) {
      setShownActive(true)
      since.current = Date.now()
      return
    }
    const t = setTimeout(() => !session.runActive && setShownActive(false), Math.max(0, 800 - (Date.now() - since.current)))
    return () => clearTimeout(t)
  }, [session.runActive])
  useEffect(() => {
    if (!shownActive) return
    // The clock ticks in hundredths while the run is shown active.
    const t = setInterval(() => tick((x) => x + 1), 30)
    return () => clearInterval(t)
  }, [shownActive])

  const st = session.runStatus?.state ?? D.RunState.idle
  const label = session.stopRequested ? L('停止を要求中')
    : shownActive && !session.runActive ? runState(D.RunState.running).label : runState(st).label
  const failed = [...session.cardStates].filter(([, s]) => s.state === D.CardState.failed)
  const problems = session.diagnostics.length + (failed.length || (session.runStatus?.failure ? 1 : 0))

  const results = () => {
    if (workspace.showBottom) return workspace.set('showBottom', false)
    const cause = failed[0]?.[0]
    const selected = tab.selection.size === 1 ? [...tab.selection][0] : undefined
    workspace.logRunId = session.currentRunId
    workspace.logStage = workspace.logInvocation = undefined
    if (cause || st === D.RunState.failed) return workspace.showLog(cause)
    workspace.logCard = selected
    workspace.togglePanel('timeline')
  }

  // What the run is doing now: the stage of a running Card, or how many run.
  let activity: string | undefined
  const running = [...session.cardStates].filter(([, s]) => s.state === D.CardState.running || s.state === D.CardState.preparing)
  if (running.length === 1) {
    const [k, s] = running[0]
    const stage = runStateStage(s)
    activity = session.displayName(k) + ' ' + (stage !== undefined ? STAGE_INFO[stage].active : cardState(s.state).label)
  } else if (running.length > 1) activity = L('{0} 枚が実行中', running.length)
  else if (session.runStatus?.state === D.RunState.preparing) activity = L('実行環境を準備中')

  // Run time on the core's clock from acceptance: the same measure while it runs and once it ended.
  let elapsed = ''
  const rs = session.runStatus
  const start = rs?.acceptedAt ?? rs?.startedAt
  if (rs && start !== null && start !== undefined) {
    const end = rs.endedAt !== null ? Number(rs.endedAt) : session.runActive ? session.coreNow() : Number(start)
    elapsed = formatDuration(Math.max(0, end - Number(start)) / 1000)
  }

  return (
    <div className="capsule material cv-run">
      {session.stopError ? (
        <span className="cv-run-state cv-stop-error" role="alert" title={session.stopError}>
          {session.stopError}
        </span>
      ) : (
        <button type="button" className="btn btn-borderless cv-run-state" aria-label={L('実行結果') + ' · ' + label}
          aria-expanded={workspace.showBottom} onClick={results}
          title={shownActive ? (session.stopRequested ? label : (activity ?? runState(st).label)) + L('（経過時間は Run の受付から、実行環境の時計で計ります）') : L('Run の状態と経過時間')}>
          <RunStateIndicator active={shownActive} waiting={session.runActive && session.runOnlyWaits} state={st} />
          {(shownActive || st !== D.RunState.succeeded) && <span className="nowrap">{label}</span>}
          {rs?.partialRun && <span className="caption">{L('実験モード')}</span>}
          {rs?.usesPartialResult && <span className="caption">{L('再利用あり')}</span>}
          <span className="secondary mono-digits nowrap">{elapsed}</span>
          <Icon name={workspace.showBottom ? 'chevron.up' : 'chevron.down'} size={9} />
          {/* Saved while it runs: the run keeps the revision it started with. */}
          {session.runActive && rs?.rev != null && rs.executionRev != null && rs.executionRev !== session.executionRev &&
            <span className="caption secondary nowrap">{L('実行中の版: rev {0}（編集は次の実行に反映）', String(rs.rev))}</span>}
        </button>
      )}
      <button type="button" className="btn btn-borderless btn-icon cv-run-mode" disabled={session.runActive}
        aria-label={L('実験モード')} aria-pressed={session.reuseWorkflowOutputs}
        title={session.reuseWorkflowOutputs ? L('実験モード：定義と入力が一致する Card の保存済み出力を使います。') : L('通常モード：ワークフロー全体を実行します。')}
        onClick={() => { session.reuseWorkflowOutputs = !session.reuseWorkflowOutputs; session.changed() }}>
        <Icon name={session.reuseWorkflowOutputs ? 'flask.fill' : 'workflow'} size={16} />
      </button>
      {(problems > 0 || showIssues) && <span ref={issues}>
        <Button kind="borderless" small icon="exclamationmark.triangle.fill"
          style={{ color: problems > 0 ? 'var(--orange)' : 'var(--secondary)' }}
          help={L('問題 {0} 件（一覧から対象の Card やログへ移動できます）', problems)} onClick={() => setShowIssues((v) => !v)}>
          <span className="mono-digits">{problems}</span>
        </Button>
      </span>}
      <Popover open={showIssues} onClose={() => setShowIssues(false)} anchor={issues} width={460} height={320}>
        <IssueList workspace={workspace} session={session} tab={tab} onDone={() => setShowIssues(false)} />
      </Popover>
      <Divider vertical />
      <MenuButton icon="plus" disabled={!session.isEditable} help={L('Card を追加')}
        items={() => newCardItems((t) => {
          void canvasFor(session, tab).addBuiltin(t).then((k) => { if (k && t === 'draft') canvasFor(session, tab).writeDraft(k) })
            .catch((e) => { session.notice = String(e); session.changed() })
        }, () => setTemplatePlacement({ scope: [...tab.scope], at: canvasFor(session, tab).middle() }))} />
      {templatePlacement && <TemplatePicker session={session} placement={templatePlacement} onClose={() => setTemplatePlacement(undefined)} />}
    </div>
  )
}

/** Offer the selected Drafts, or all Drafts in the current scope. */
function CanvasDraftControls({ workspace, session, tab }: { workspace: Workspace; session: ProjectSession; tab: WorkflowTab }) {
  useObserve(session, tab)
  const drafts = session.cards(tab.scope).map((c) => str(get(c, 'id'))).filter((x): x is string => !!x)
    .map((id) => key([...tab.scope, id])).filter((k) => session.kind(k) === 'draft')
  if (!drafts.length) return null
  const chosen = drafts.filter(k => tab.selection.has(k))
  return (
    <div className="capsule material cv-drafts">
      <Button icon="wand.and.stars" small guide="generate" disabled={session.dirty || !session.connected || session.runActive}
        help={session.dirty ? L('先に変更を保存してください') : tip(L('Draft の実装依頼'), 'generateDrafts')}
        onClick={() => workspace.previewRequest('draft', tab.scope, chosen.length ? chosen : drafts)}>
        {L('Draft を依頼')}
      </Button>
    </div>
  )
}

/** The selected Cards with open change requests, or all in this scope. */
function CanvasCommentControls({ workspace, session, tab }: { workspace: Workspace; session: ProjectSession; tab: WorkflowTab }) {
  useObserve(session, tab)
  const cards = session.cardsWithOpenComments(tab.scope)
  if (!cards.length) return null
  const chosen = cards.filter((k) => tab.selection.has(k))
  const asked = chosen.length ? chosen : cards
  const count = asked.reduce((n, k) => n + session.changeRequests(k).length, 0)
  return (
    <div className="capsule material cv-drafts">
      <Button icon="bubble.left" small guide="from_comments" disabled={session.dirty || !session.connected}
        help={session.dirty ? L('先に変更を保存してください')
          : L('{0}の未解決のコメントをもとに依頼文を用意します。', chosen.length ? L('選択した Card') : L('この階層の Card'))}
        onClick={() => workspace.previewRequest('comments', tab.scope, asked)}>
        {L('コメントへの対応を依頼（{0}）', count)}
      </Button>
    </div>
  )
}

/** Automatic framing and restoring a saved camera do not announce a zoom. */
function ViewControls({ session, tab }: { session: ProjectSession; tab: WorkflowTab }) {
  const cv = canvasFor(session, tab)
  useObserve(cv)
  const { zoomGesture } = cv
  const previous = useRef(zoomGesture)
  const [visible, setVisible] = useState(false)
  useEffect(() => {
    if (previous.current === zoomGesture) return
    previous.current = zoomGesture
    setVisible(true)
    const timer = setTimeout(() => setVisible(false), 1000)
    return () => clearTimeout(timer)
  }, [zoomGesture])
  if (!visible) return null
  return (
    <div className="capsule material cv-view-controls" data-guide="view">
      <span className="mono-digits">{Math.round(cv.camera.zoom * 100)}%</span>
    </div>
  )
}
