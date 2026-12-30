// Bottom panel: the whole run log, the run's Cards on a time axis, or a
// terminal in the project's folder. A Card's log is shown by stage.
import { Fragment, useEffect, useLayoutEffect, useRef, useState } from 'react'
import { LOG_READ_BYTES, readLogFile } from '../model/logWindow'
import { Stage, unreachedStage } from '../model/canvasKit'
import { pipelineSection, PipelineStep, StagePipeline, stagePipeline } from '../model/stagePipeline'
import { useObserve } from './useObserve'
import { key, path } from '../model/documentValues'
import { ProjectSession } from '../model/session'
import { cardState, executionActivityText, runState, StageRecord, stageRecords } from '../model/cardRunState'
import { formatDuration, formatMillis, formatShortDuration } from '../model/format'
import { mountTimeline, type TimelineOptions } from './dom/timeline'
import { ArtifactFilesView } from './history'
import { BOTTOM_PANELS, BOTTOM_ICONS, BOTTOM_TITLES, Workspace, WorkflowTab } from '../model/workspace'
import { D, R, RPCFailure, s, rpcErrorText } from '../wire/rpc'
import { buildDiagnosticText, failureText } from '../model/workerSelection'
import { Button, download, Empty, Select } from './controls'
import { LogSource, LogText, useLogStream } from './logWindowView'
import { Icon } from './icons'
import { StageDot } from './cardNode'
import { SECTION_STATUS_LABEL, SectionStatus, sectionStatus, stageStatusTextColor, StatusSymbol } from './statusSymbol'
import { ProjectTerminalPanel } from './terminal'
import { L } from '../i18n'

const HEIGHT_KEY = 'tsugumi.bottomHeight'

export function LogTimelinePanel({ workspace, session, tab }: { workspace: Workspace; session: ProjectSession; tab: WorkflowTab }) {
  useObserve(workspace, session)
  const [height, setHeight] = useState(() => {
    try {
      return Math.max(140, Number(localStorage.getItem(HEIGHT_KEY) ?? 260) || 260)
    } catch {
      return 260
    }
  })
  const resize = (e: React.MouseEvent) => {
    e.preventDefault()
    const y0 = e.clientY, h0 = height
    const move = (m: MouseEvent) => {
      // The canvas keeps at least 240 points; the panel at least 140.
      const h = Math.max(140, Math.min(window.innerHeight - 240, h0 - (m.clientY - y0)))
      setHeight(h)
      try {
        localStorage.setItem(HEIGHT_KEY, String(h))
      } catch {}
    }
    const up = () => {
      window.removeEventListener('mousemove', move)
      window.removeEventListener('mouseup', up)
      document.body.classList.remove('resizing-v')
    }
    document.body.classList.add('resizing-v')
    window.addEventListener('mousemove', move)
    window.addEventListener('mouseup', up)
  }
  return (
    <div className="bottom-panel" style={{ height }}>
      <div className="vsplit-handle" onMouseDown={resize} />
      <RunPanel workspace={workspace} session={session} tab={tab} />
    </div>
  )
}

function RunPanel({ workspace, session, tab }: { workspace: Workspace; session: ProjectSession; tab: WorkflowTab }) {
  const [runs, setRuns] = useState<R.RunSummaryT[]>([])
  const runId = workspace.logRunId
  const selectRun = (id: string | undefined) => {
    if (workspace.logRunId === id) return
    workspace.set('logStage', undefined)
    workspace.set('logInvocation', undefined)
    workspace.set('logRunId', id)
  }
  const previousRun = useRef(session.currentRunId)
  useEffect(() => {
    const rpc = session.rpc
    if (!rpc) return
    const id = session.currentRunId
    if (id && previousRun.current !== id) selectRun(id)
    previousRun.current = id
    let active = true
    void rpc.history(null, false, 50).then(page => {
      if (!active) return
      const list = page.runs
      setRuns(list)
      if (!workspace.logRunId) selectRun(id ?? (list[0] ? s(list[0].status!.runId) : undefined))
    }).catch(() => { if (active) setRuns([]) })
    return () => { active = false }
  }, [session.lastFinished, session.rpc, session.currentRunId])
  const p = workspace.bottomPanel
  const showCard = p === 'log' || p === 'artifacts'
  const cards = showCard ? [...session.resolution.keys()].sort() : []
  const options = runs.map(r => ({ value: s(r.status!.runId), label: `${formatMillis(r.status!.acceptedAt)} · ${runState(r.status!.state).label}` }))
  if (runId && !options.some(o => o.value === runId)) options.unshift({ value: runId, label: runId })
  return (
    <>
      <div className="panel-bar">
        {BOTTOM_PANELS.map(panel => <Button key={panel} small kind="borderless" iconOnly icon={BOTTOM_ICONS[panel]}
          help={BOTTOM_TITLES[panel]} guide={panel === 'log' ? 'logs' : panel} pressed={panel === p}
          onClick={() => {
            if (panel === 'artifacts' && !workspace.logCard && tab.selection.size === 1) workspace.logCard = [...tab.selection][0]
            workspace.set('bottomPanel', panel)
          }} />)}
        <span className="headline callout">{BOTTOM_TITLES[p]}</span>
        {p !== 'terminal' && <Select label={L('実行')} value={runId ?? ''} onChange={(v) => selectRun(v || undefined)} style={{ maxWidth: 320 }}
          options={options.length ? options : [{ value: '', label: L('実行履歴なし') }]} />}
        {showCard && (
          <Select label="Card" value={workspace.logCard ?? ''} onChange={(v) => {
            workspace.logStage = workspace.logInvocation = undefined
            workspace.set('logCard', v || undefined)
          }} style={{ maxWidth: 240 }}
            options={[{ value: '', label: p === 'log' ? L('全体') : L('Card を選択してください') }, ...cards.map(k => ({ value: k, label: k }))]} />
        )}
        <span className="spacer" />
        <Button kind="borderless" small iconOnly icon="xmark" help={L('閉じる')} onClick={() => workspace.set('showBottom', false)} />
      </div>
      {p === 'terminal' ? <ProjectTerminalPanel session={session} />
        : p === 'artifacts' ? (workspace.logCard && runId
          ? <ArtifactFilesView key={runId + '/' + workspace.logCard} session={session} runId={runId} cardKey={workspace.logCard} />
          : <Empty title={runId ? L('Card を選択してください') : L('実行履歴はありません')} icon="shippingbox" />)
        : p === 'log' ? (
        runId && workspace.logCard ? (
          <StageLogView session={session} runId={runId} card={path(workspace.logCard)} invocation={workspace.logInvocation} focus={workspace.logStage} />
        ) : runId ? (
          // The whole run: its own journal (Card logs are shown by stage).
          <RunLogView session={session} runId={runId} />
        ) : (
          <Empty title={L('実行履歴はありません')} icon="text.alignleft" description={L('実行するとここにログが表示されます。')} />
        )
      ) : (
        <RunTimelineView session={session} runId={runId} run={runs.find((r) => s(r.status!.runId) === runId)?.status ?? undefined}
          onSelect={(k, invocation) => {
            tab.enter(path(k).slice(0, -1))
            tab.setSelection([k])
            workspace.showLog(k, undefined, invocation, runId)
          }} />
      )}
    </>
  )
}

function truncationNotice(limit: bigint) {
  return L('ログはここで切り詰めました（上限 {0} バイト）', limit)
}

/** Writes whole streams to one file, in pieces: each under its title when
 *  there are several. Each stream is read up to its size when the export
 *  starts. */
async function exportLog(session: ProjectSession, parts: { title: string; source: LogSource }[], name: string) {
  const rpc = session.rpc
  if (!rpc) throw new Error(L('実行環境に接続していません'))
  const files: BlobPart[] = []
  for (const { title, source } of parts) {
    const read = (offset: bigint) =>
      rpc.logRange(source.runId, source.card, source.invocation, source.stream, offset, false, LOG_READ_BYTES, null, false, null, source.live)
    let first
    try {
      first = await read(0n)
    } catch (e) {
      if (e instanceof RPCFailure && e.kind === D.FailureKind.not_found) continue
      throw e
    }
    if (parts.length > 1) files.push(`==== ${title} ====\n`)
    files.push(await readLogFile(first, read))
  }
  download(name, new Blob(files, { type: 'text/plain' }))
}

/** The run's own journal (what happened at each step of the run), read
 *  incrementally with LogRange from where it stopped when LogAvailable
 *  arrives. A Card's log is shown by stage (StageLogView). */
function RunLogView({ session, runId }: { session: ProjectSession; runId: string }) {
  useObserve(session)
  const [exportError, setExportError] = useState<string>()
  const source: LogSource = { runId, card: null, invocation: null, stream: D.LogStream.journal, live: false, revision: session.recordingRevision }
  const log = useLogStream(session, source, 'journal')
  const emptyReason = log.error ? L('ログを読み込めませんでした: ') + log.error
    : !log.loaded ? L('読み込んでいます…') : L('記録された段階の出来事はありません。')
  return (
    <div className="log-view">
      <div className="panel-bar">
        <span className="caption secondary">{L('実行全体')}</span>
        <span className="spacer" />
        <Button small disabled={!log.size} onClick={() => void exportLog(session, [{ title: L('実行全体'), source }], `${runId}-journal.log`).catch((e) => setExportError(rpcErrorText(e)))}>{L('書き出す…')}</Button>
      </div>
      <LogText log={log} placeholder={emptyReason} />
      {log.truncatedAt !== undefined && <div className="caption headline" style={{ padding: '0 6px' }}>{truncationNotice(log.truncatedAt)}</div>}
      {(log.error ?? exportError) && <div className="caption" style={{ color: 'var(--red)', padding: '0 6px' }}>{log.error ?? exportError}</div>}
    </div>
  )
}

// ---- Log by stage ---------------------------------------------------------------------

type GroupId = 'build' | 'execute' | 'save'

interface StageGroup {
  id: GroupId
  title: string
  stages: Stage[]
  stream: D.LogStream
}

const STAGE_LABEL: Partial<Record<Stage, string>> = {
  [Stage.prepare]: L('準備'), [Stage.evaluate]: L('環境の確認'), [Stage.build]: 'build',
  [Stage.execute]: 'run', [Stage.validate]: 'validate', [Stage.save]: L('保存'),
}

/** The pipeline line as drawn: the Card's stage circles side by side, each
 *  with its name and short time; a click opens its section. Under them, what
 *  the running stage does now. */
function StagePipelineView({ line, onTap }: { line: StagePipeline; onTap?: (s: Stage) => void }) {
  const step = (st: PipelineStep) => {
    const reached = !unreachedStage(st.status)
    const label = SECTION_STATUS_LABEL[sectionStatus(st.status, st.waiting)]
    return (
      <button key={st.stage} type="button" className={`stage-step${st.status === 'running' ? ' current' : reached ? '' : ' todo'}`}
        title={`${STAGE_LABEL[st.stage]}${L('：')}${label}${st.onWorker ? L('（ワーカーが実行の一部としてビルドします）') : ''}`}
        aria-label={`${STAGE_LABEL[st.stage]}${L('：')}${label}`} onClick={() => onTap?.(st.stage)}>
        <StageDot status={st.status} size={10} waiting={st.waiting} />
        <span className="stage-name">{STAGE_LABEL[st.stage]}</span>
        {st.onWorker && <span className="secondary">{L('ワーカー')}</span>}
        {st.seconds !== undefined && <span className="secondary mono-digits">{formatShortDuration(st.seconds)}</span>}
      </button>
    )
  }
  return (
    <div className="stage-pipeline">
      <div className="stage-steps">{line.steps.map(step)}</div>
      {line.detail && <div className="stage-detail secondary mono-digits selectable">{line.detail}</div>}
    </div>
  )
}

/** What an open log section says while it has no text. Only a stream that
 *  finished loading empty says it is empty; while it loads the section shows
 *  nothing, and after a moment (`slow`) a quiet word that it loads.
 *  `known`: the invocation's record or live state is in; `invocation`: the
 *  one shown (undefined: the Card has not run in this run); `waiting`: what a
 *  waiting execution waits for. The same rule as the Mac's StageLogView. */
export function sectionPlaceholder(section: 'build' | 'execute' | 'save', p: {
  known: boolean; invocation?: bigint; loaded: boolean; waiting?: string; slow: boolean
}): string {
  if (p.known && p.invocation === undefined) return L('この実行では、この Card はまだ動いていません')
  if (!p.known || !p.loaded) return p.slow ? L('読み込んでいます…') : ''
  switch (section) {
    case 'build': return L('準備・評価・build の出力はありません（キャッシュや再利用のときは空です）')
    case 'save': return L('記録された出来事はありません')
    default: return p.waiting ?? L('出力はありません')
  }
}

/** Re-renders every second while `on`, for the running stage's time. */
function useTick(on: boolean) {
  const [, setTick] = useState(0)
  useEffect(() => {
    if (!on) return
    const timer = setInterval(() => setTick((t) => t + 1), 1000)
    return () => clearInterval(timer)
  }, [on])
}

/** The log of one invocation of a Card, like a CI step log: a pipeline line
 *  with each stage's state and time, then one foldable log with a section per
 *  group of stages (preparation, Nix evaluation and build / execution /
 *  validation and save). Execution shows the Card's output: what it wrote to
 *  stdout and stderr, as one stream in the order it wrote. Only open sections
 *  are read, each from its end and then as it grows; a closed section is its
 *  header only. */
export function StageLogView({ session, runId, card, invocation, focus }: {
  session: ProjectSession; runId: string; card: string[]; invocation?: bigint; focus?: Stage
}) {
  useObserve(session)
  const k = key(card)
  const [info, setInfo] = useState<R.RecordResultT>()
  const [infoError, setInfoError] = useState<string>()
  /** The reader's own fold choices (true: closed), kept while the view is open. */
  const [folded, setFolded] = useState<Partial<Record<GroupId, boolean>>>({})
  const [exporting, setExporting] = useState(false)
  const [exportError, setExportError] = useState<string>()
  const [attempt, setAttempt] = useState(0)

  const code = session.kind(k) === 'code'
  const groups: StageGroup[] = [
    ...(code ? [{ id: 'build' as const, title: L('準備・環境の確認・ビルド'), stages: [Stage.prepare, Stage.evaluate, Stage.build], stream: D.LogStream.build }] : []),
    { id: 'execute', title: L('実行'), stages: [Stage.execute], stream: D.LogStream.output },
    { id: 'save', title: L('出力検証・保存'), stages: [Stage.validate, Stage.save], stream: D.LogStream.journal },
  ]
  const liveState = runId === session.currentRunId ? session.cardStates.get(k) : undefined
  const live = liveState && (invocation === undefined || liveState.invocation === invocation) ? liveState : undefined
  const shownInvocation = invocation ?? live?.invocation ?? info?.selectedInvocation ?? undefined
  const stages: StageRecord[] = live ? live.stages : info?.record?.summary ? stageRecords(info.record.summary.stages) : []
  const state = live?.state ?? info?.record?.summary?.state
  const recordedFailure = info?.record?.summary?.failure
  const failure = live ? live.failure : failureText(recordedFailure)
  const buildDiagnostic = live ? live.buildDiagnostic
    : buildDiagnosticText(recordedFailure)
  const service = live?.executionService ?? (info?.record?.summary?.executionService ? s(info.record.summary.executionService) : undefined)
  const activity = executionActivityText(live)
  const ongoing = state === D.CardState.waiting || state === D.CardState.ready || state === D.CardState.preparing || state === D.CardState.running
  useTick(ongoing)

  // The pipeline line now; the sections take their state and time from it.
  const summaryCpu = info?.record?.summary?.cpuMs
  const cpuMs = live ? live.cpuMs : summaryCpu != null ? Number(summaryCpu) : undefined
  const buildCached = live ? (live.cached ? true : undefined) : info?.record?.summary?.buildCached ?? undefined
  const line = stagePipeline(groups.flatMap((g) => g.stages), stages, service, live, session.coreNow(),
    live ? live.executionLastActivity : info?.record?.summary?.executionLastActivity, cpuMs, buildCached, state)
  const part = (g: StageGroup) => pipelineSection(line, g.stages, !ongoing)
  const status = (g: StageGroup): SectionStatus => { const p = part(g); return sectionStatus(p.status, p.waiting) }
  const isOpen = (g: StageGroup) => {
    const closed = folded[g.id]
    if (closed !== undefined) return !closed
    if (g.id === 'build' && status(g) === 'failed' && buildDiagnostic !== undefined) return false
    const busy = (x: StageGroup) => ['running', 'waiting', 'failed'].includes(status(x))
    // Running, waiting and failed sections open; with none of them, the
    // execution's output is what the reader came for.
    return busy(g) || (g.id === 'execute' && !groups.some(busy))
  }
  const open = (stage: Stage | undefined) => {
    if (stage === undefined) return
    const parts = stage === Stage.build ? [Stage.prepare, Stage.evaluate, Stage.build] : stage === Stage.validate ? [Stage.validate, Stage.save] : [stage]
    const g = groups.find((g) => parts.some((p) => g.stages.includes(p)))
    if (g) setFolded((f) => ({ ...f, [g.id]: false }))
  }
  const sourceOf = (g: StageGroup | undefined): LogSource | undefined => g && shownInvocation !== undefined
    ? { runId, card, invocation: shownInvocation, stream: g.stream, live: session.runActive && runId === session.currentRunId && g.stream === D.LogStream.output, revision: session.recordingRevision }
    : undefined
  const group = (id: GroupId) => groups.find((g) => g.id === id)
  const shown = (id: GroupId) => { const g = group(id); return g && isOpen(g) ? sourceOf(g) : undefined }
  // One reader per section; a closed section reads nothing.
  const logs: Record<GroupId, ReturnType<typeof useLogStream>> = {
    build: useLogStream(session, shown('build'), 'terminal'),
    execute: useLogStream(session, shown('execute'), 'terminal'),
    save: useLogStream(session, shown('save'), 'saveStages'),
  }

  useEffect(() => {
    setInfo(undefined)
    setInfoError(undefined)
    setFolded({})
    setExportError(undefined)
    open(focus)
    // eslint-disable-next-line react-hooks/exhaustive-deps
  }, [runId, k, invocation])
  // State changes (a stage starts or ends) read the record again; new output
  // is read as LogAvailable announces it.
  const execution = `${session.currentRunId}|${session.runStatus?.state}|${liveState?.state}|${liveState?.phase}|${liveState?.invocation}|${session.remoteHistoryRevision}`
  useEffect(() => {
    const rpc = session.rpc
    if (!rpc) return setInfoError(L('実行環境に接続していません'))
    let alive = true
    void rpc.record(runId, card, invocation ?? null, invocation === undefined).then((r) => {
      if (!alive) return
      setInfo(r)
      setInfoError(undefined)
    }).catch((e) => {
      if (!alive) return
      if (e instanceof RPCFailure && e.kind === D.FailureKind.not_found) { setInfo(undefined); setInfoError(undefined) } else setInfoError(rpcErrorText(e))
    })
    return () => { alive = false }
    // eslint-disable-next-line react-hooks/exhaustive-deps
  }, [runId, k, invocation, execution, attempt, session.rpc, session.recordingRevision])
  useEffect(() => {
    open(focus)
    // eslint-disable-next-line react-hooks/exhaustive-deps
  }, [focus])

  // A section header's words: its time (the sum of its stages' times) and state.
  const summary = (st: SectionStatus, seconds: number | undefined) => {
    switch (st) {
      case 'waiting': return activity?.text ?? SECTION_STATUS_LABEL[st]
      case 'running': return [seconds !== undefined ? formatDuration(seconds) : undefined, SECTION_STATUS_LABEL[st]].filter(Boolean).join(' · ')
      case 'pending': return ongoing ? L('まだ') : L('実行されていません')
      default: return seconds !== undefined ? formatDuration(seconds) : SECTION_STATUS_LABEL[st]
    }
  }
  // A section still loading shows nothing; after a moment, a quiet word that it loads.
  const loading = groups.some((g) => isOpen(g) && !logs[g.id].loaded && !logs[g.id].error)
  const [slow, setSlow] = useState(false)
  useEffect(() => {
    if (!loading) { setSlow(false); return }
    const timer = setTimeout(() => setSlow(true), 300)
    return () => clearTimeout(timer)
  }, [loading])
  const placeholder = (g: StageGroup, log: ReturnType<typeof useLogStream>) => sectionPlaceholder(g.id, {
    known: !!info || !!live || invocation !== undefined, invocation: shownInvocation,
    loaded: log.loaded || !!log.error, waiting: activity?.waiting ? activity.text : undefined, slow,
  })

  const pipeline = <StagePipelineView line={line} onTap={open} />

  const section = (g: StageGroup) => {
    const opened = isOpen(g)
    const p = part(g)
    const st = sectionStatus(p.status, p.waiting)
    const log = logs[g.id]
    return (
      <Fragment key={g.id}>
        <button type="button" className={`stage-section-head${opened ? ' open' : ''}`} aria-expanded={opened}
          aria-label={`${g.title} · ${SECTION_STATUS_LABEL[st]}`} onClick={() => setFolded((f) => ({ ...f, [g.id]: opened }))}>
          <Icon name="chevron.right" size={10} className="chevron" />
          <StatusSymbol status={st} size={11} />
          <span>{g.title}</span>
          {g.id === 'execute' && service && <span className="secondary">({service})</span>}
          {p.cached && <span className="caption" style={{ color: 'var(--stage-reuse)' }}>cache</span>}
          {p.reused && <span className="caption" style={{ color: 'var(--stage-reuse)' }}>{L('再利用')}</span>}
          <span className="spacer" />
          <span className="caption secondary mono-digits" style={{ color: stageStatusTextColor(st) }}>{summary(st, p.seconds)}</span>
        </button>
        {opened && (
          <div className="stage-section-body">
            {st === 'failed' && g.id === 'build' && buildDiagnostic && <div className="caption selectable stage-notice wrap-pre">{buildDiagnostic}</div>}
            {log.error && <div className="caption stage-notice" style={{ color: 'var(--stage-failed)' }}>{log.error}</div>}
            <LogText log={log} placeholder={placeholder(g, log)} />
            {log.truncatedAt != null && <div className="caption headline stage-notice">{truncationNotice(log.truncatedAt)}</div>}
          </div>
        )}
        {st === 'failed' && failure && <div className="caption selectable stage-notice stage-failure" style={{ color: 'var(--stage-failed)' }}>{failure}</div>}
      </Fragment>
    )
  }

  let body: JSX.Element
  if (infoError && !info && !live) {
    body = (
      <Empty title={L('ログを読み込めませんでした')} icon="exclamationmark.triangle" description={infoError}>
        <Button onClick={() => setAttempt(attempt + 1)}>{L('再試行')}</Button>
      </Empty>
    )
  } else if (info?.exists === false && !live) {
    body = <Empty title={L('この実行では、この Card は呼び出されていません')} icon="circle.dotted" />
  } else {
    body = (
      <div className="stage-sections">
        {exportError && <div className="caption stage-notice" style={{ color: 'var(--red)' }}>{exportError}</div>}
        {groups.map(section)}
      </div>
    )
  }
  const allOpen = groups.every(isOpen)
  return (
    <div className="stage-log">
      <div className="panel-bar">
        <span className="headline callout ellipsis">
          {session.displayName(k)} · {L('{0} 回目', String(shownInvocation ?? 0n))}{state !== undefined ? ` · ${cardState(state).label}` : ''}
        </span>
        <span className="spacer" />
        <Button small onClick={() => setFolded(Object.fromEntries(groups.map((g) => [g.id, allOpen])))}>{allOpen ? L('すべて閉じる') : L('すべて開く')}</Button>
        {shownInvocation !== undefined && <Button small disabled={exporting} onClick={() => {
          const parts = groups.flatMap((g) => { const source = sourceOf(g); return source ? [{ title: g.title, source }] : [] })
          setExporting(true)
          setExportError(undefined)
          void exportLog(session, parts, `${runId}-${session.displayName(k)}-${shownInvocation}.log`)
            .catch((e) => setExportError(rpcErrorText(e))).finally(() => setExporting(false))
        }}>{L('ログを書き出す…')}</Button>}
      </div>
      {pipeline}
      {body}
    </div>
  )
}

function RunTimelineView(props: TimelineOptions) {
  const root = useRef<HTMLDivElement>(null)
  const latest = useRef(props)
  const { session, runId } = props
  const current = runId !== undefined && runId === session.currentRunId
  useLayoutEffect(() => { latest.current = props })
  useLayoutEffect(() => mountTimeline(root.current!, {
    session, runId, get run() { return latest.current.run },
    onSelect: (card, invocation) => latest.current.onSelect(card, invocation),
  }), [session, runId, session.rpc, current, current && session.runActive, props.run?.acceptedAt, props.run?.endedAt])
  return <div className="timeline" ref={root} />
}
