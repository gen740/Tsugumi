// Run history and artifacts.
import { useEffect, useMemo, useRef, useState } from 'react'
import { cardArtifactArchive } from '../model/artifactArchive'
import { artifactHTML, canPreviewArtifactHTML } from '../model/artifactHTML'
import { useObserve } from './useObserve'
import { CardKey, key, path } from '../model/documentValues'
import { ProjectSession } from '../model/session'
import { cardState, remoteExecutionLabel, runState } from '../model/cardRunState'
import { formatBytes, formatDuration, formatMillis } from '../model/format'
import { artifactName, describeNamedValue } from '../wire/flatjson'
import { D, R, RPCFailure, s, segs, sOpt, rpcErrorText } from '../wire/rpc'
import { Button, Confirm, download, Empty, Form, HSplit, MenuButton, Row, Section, Segmented, Select, Spinner, TextField, Value } from './controls'
import { useBatchHistoryRevision } from './batchInvocations'
import { BrokenArtifactPrompt } from './brokenArtifact'
import { ArtifactHTMLPreview } from './artifactHTMLPreview'
import { Icon } from './icons'
import type { CardEditorModel } from './cardSettings'
import { L } from '../i18n'
import { runMark } from '../model/runMark'
import { soundLabel } from '../model/checkpoints'
import { diagnosticText, failureText } from '../model/workerSelection'

export function FailureSourceLink({ failure, onOpenSource }: { failure: D.FailureT; onOpenSource: (source: string, line: number) => void }) {
  const args = new Map(failure.args.map((a) => [s(a.key), s(a.value)]))
  const source = args.get('source'), line = Number(args.get('line'))
  if (!source || !Number.isSafeInteger(line) || line < 1) return null
  return <Row><Button onClick={() => onOpenSource(source, line)}>{args.get('cell') ?? source} · {source}:{line}</Button></Row>
}

function FailureDetails({ failure, model }: { failure: D.FailureT; model: CardEditorModel }) {
  const summary = failureText(failure)
  const diagnostic = diagnosticText(failure)
  const environment = failure.kind === D.FailureKind.nix_failed
  return <>
    {!environment && <Value label={L('失敗の種類')} value={D.FailureKind[failure.kind] ?? String(failure.kind)} />}
    {summary && <Row><span className="selectable wrap-pre" style={{ color: 'var(--red)' }}>{summary}</span></Row>}
    {diagnostic && diagnostic !== summary && (environment
      ? <details><summary>{L('詳細')}</summary><div className="selectable wrap-pre">{diagnostic}</div></details>
      : <Row><span className="caption secondary selectable wrap-pre">{diagnostic}</span></Row>)}
    <FailureSourceLink failure={failure} onOpenSource={(source, line) => model.openSource(source, line)} />
  </>
}

function DeleteRunCategory({ session, runId }: { session: ProjectSession; runId: string }) {
  const [pending, setPending] = useState<{ target: string; category: R.RunRecordCategory; label: string }>()
  const [busy, setBusy] = useState(false)
  const [error, setError] = useState<string>()
  const prepare = (category: R.RunRecordCategory, label: string) => {
    setError(undefined)
    setPending({ target: runId, category, label })
  }
  return <>
    <MenuButton label={L('記録を削除…')} disabled={busy || session.runActive || !session.connected} items={() =>
      ([[R.RunRecordCategory.Logs, L('標準出力と標準エラー')],
        [R.RunRecordCategory.Values, L('値')],
        [R.RunRecordCategory.Artifacts, L('成果物')],
        [R.RunRecordCategory.Views, L('ビューの画像')]] as const)
        .map(([category, label]) => ({ label, destructive: true, action: () => void prepare(category, label) }))} />
    {pending && <Confirm title={L('実行 {0} の「{1}」を削除しますか？', pending.target, pending.label)}
      message={pending.category === R.RunRecordCategory.Artifacts
        ? L('この実行が作った成果物の中身を削除します。値に含まれる成果物の ID は利用できなくなります。元に戻せません。')
        : undefined}
      confirm={L('削除')} onCancel={() => setPending(undefined)} onConfirm={() => {
        setBusy(true)
        void session.deleteRunCategory(pending.target, pending.category).catch(e => setError(rpcErrorText(e)))
          .finally(() => setBusy(false))
      }} />}
    {error && <span role="alert" className="callout">{L('削除できませんでした: {0}', error)}</span>}
  </>
}

/** One cursor per Card and history kind. A refresh supersedes any page in flight. */
function useCardRuns(session: ProjectSession, card: CardKey, artifactsOnly: boolean, model?: CardEditorModel) {
  const [runs, setRuns] = useState<R.RunSummaryT[]>([])
  const [runId, choose] = useState<string>(model?.logSelection?.runId ?? '')
  const setRunId = (id?: string) => {
    choose(id ?? '')
    model?.update(m => { m.logSelection = id ? { runId: id } : undefined })
  }
  const [cursor, setCursor] = useState<string>()
  const [error, setError] = useState<string>()
  const [loaded, setLoaded] = useState(false)
  const [busy, setBusy] = useState(false)
  const [attempt, setAttempt] = useState(0)
  const generation = useRef(0)
  const rpc = session.rpc

  async function load(after?: string) {
    const request = ++generation.current
    setBusy(true)
    try {
      if (!rpc) throw new Error(L('実行環境に接続していません'))
      const limit = after ? 50 : Math.min(500, Math.max(50, runs.length))
      const page = await rpc.history(path(card), artifactsOnly, limit, after ?? null)
      if (request !== generation.current) return
      const byId = new Map<string, R.RunSummaryT>()
      if (after) for (const row of runs) byId.set(s(row.status!.runId), row)
      for (const row of page.runs) {
        const id = sOpt(row.status?.runId)
        if (id) byId.set(id, row)
      }
      setRuns([...byId.values()])
      setCursor(sOpt(page.nextCursor))
      choose(current => current && (byId.has(current) || model?.logSelection?.runId === current)
        ? current : byId.keys().next().value ?? '')
      setError(undefined)
    } catch (e) {
      if (request === generation.current) setError(rpcErrorText(e))
    } finally {
      if (request === generation.current) { setLoaded(true); setBusy(false) }
    }
  }

  useEffect(() => {
    void load()
    return () => { generation.current++ }
  }, [rpc, card, artifactsOnly, session.lastFinished, session.currentRunId, session.runActive,
    session.remoteHistoryRevision, session.recordingRevision, attempt])

  const more = cursor && <Button disabled={busy} onClick={() => void load(cursor)}>{L('さらに表示')}</Button>
  return { runs, runId, setRunId, loaded, error, more, attempt, retry: () => setAttempt(n => n + 1) }
}

type Filter = 'all' | 'succeeded' | 'failed'

const INVOCATION_HELP = () => L('Card は入力がそろうたびに 1 回呼び出されます（実行リストなら要素ごと）。ほかの実行の呼び出しは左の一覧で実行を選びます。')

/** Runs of one Card (filter by success/failure) → invocations → what one
 *  invocation was (information first) and what it took and gave. Its log is
 *  in the Log category; its environment comes from the Card's definition.
 *  Loading, failed and empty are said plainly, never as an empty split view. */
export function CardExecutionView({ session, model }: { session: ProjectSession; model: CardEditorModel }) {
  useObserve(session)
  const cardKey = model.cardKey
  const [filter, setFilter] = useState<Filter>('all')
  const { runs, runId, setRunId, loaded, error, retry, more } = useCardRuns(session, cardKey, false, model)
  if (!loaded) return <div className="center-fill col gap8"><Spinner /><span className="secondary">{L('履歴を読み込んでいます…')}</span></div>
  if (!runs.length && error) {
    return (
      <Empty title={L('履歴を読み込めませんでした')} icon="exclamationmark.triangle" description={error}>
        <Button onClick={retry}>{L('再試行')}</Button>
      </Empty>
    )
  }
  if (!runs.length) return <Empty title={L('まだ実行していません')} icon="clock" description={L('この Card が実行されると、ここに実行ごとの情報と入出力が残ります。')} />

  const filtered = runs.filter((r) => {
    const st = r.status!.state
    return filter === 'all' || (filter === 'succeeded' ? st === D.RunState.succeeded : st === D.RunState.failed || st === D.RunState.cancelled)
  })
  return (
    <div className="execution-history fill">
    <HSplit sizes={[240, null]} min={[220, 380]}>
      {[
        <div key="runs" className="col fill">
          <div className="pad6"><Segmented<Filter> small value={filter} onChange={setFilter} options={[{ value: 'all', label: L('すべて') }, { value: 'succeeded', label: L('成功') }, { value: 'failed', label: L('失敗') }]} /></div>
          <div className="list flex1" role="listbox" aria-label={L('実行')}>
            {!filtered.length && <Empty small title={runs.length ? L('条件に合う実行はありません') : L('実行履歴はありません')} icon="clock" />}
            {filtered.map((r) => {
              const id = s(r.status!.runId), rs = runState(r.status!.state)
              return (
                <div key={id} role="option" aria-selected={id === runId} className={`list-row clickable${id === runId ? ' selected' : ''}`} onClick={() => {
                  setRunId(id)
                  // The views show the pictures this run kept of them.
                  if (!(session.runActive && id === session.currentRunId)) void session.showRunPictures(id)
                }}>
                  <Icon name={rs.icon} style={{ color: id === runId ? undefined : `var(--${rs.color})` }} />
                  <div className="flex1 min0">
                    <div className="callout">{formatMillis(r.status!.acceptedAt)}</div>
                    {runMark(r) && <div className="caption">{runMark(r)}</div>}
                    <div className="caption secondary ellipsis">{rs.label} · {L('対象 {0}', session.displayPath(segs(r.target)))}</div>
                  </div>
                </div>
              )
            })}
          </div>
          {more}
        </div>,
        <div key="detail" className="col fill">
          {!runId ? <Empty title={L('実行を選んでください')} icon="list.bullet.rectangle" /> : (
            <RunInvocationDetail key={JSON.stringify([cardKey, runId])} session={session} model={model} runId={runId} />
          )}
          {error && <div className="caption pad6" style={{ color: 'var(--red)' }}>{error}</div>}
        </div>,
      ]}
    </HSplit>
    </div>
  )
}

function RunInvocationDetail({ session, model, runId }: { session: ProjectSession; model: CardEditorModel; runId: string }) {
  const cardKey = model.cardKey
  const [latest, setLatest] = useState<{ number: bigint; batches: R.RunBatchT[] }>()
  const [pinned, setPinned] = useState<bigint>()
  const [draft, setDraft] = useState<string>()
  const [rejected, setRejected] = useState(false)
  const [reply, setReply] = useState<R.RecordResultT>()
  const [listError, setListError] = useState<string>()
  const [recordError, setRecordError] = useState<string>()
  const revision = useBatchHistoryRevision(session)
  const rpc = session.rpc
  // The aggregate counts finished records. While the run is active the latest
  // call number also includes calls that have started but have not finished.
  const count = reply?.run?.status?.endedAt != null ? reply.aggregate?.calls ?? 0n : latest?.number ?? 0n
  const invocation = pinned ?? count

  useEffect(() => {
    if (!rpc) return
    let alive = true
    void rpc.latestInvocations(runId).then(page => {
      if (!alive) return
      setLatest({
        number: page.records.find(item => key(segs(item.card)) === cardKey)?.invocation ?? 0n,
        batches: page.batches.filter(item => key(segs(item.card)) === cardKey),
      })
      setListError(undefined)
    }).catch(error => { if (alive) setListError(rpcErrorText(error)) })
    return () => { alive = false }
  }, [rpc, runId, cardKey, session.lastFinished, session.remoteHistoryRevision, session.recordingRevision, revision])

  useEffect(() => {
    if (!rpc || invocation === 0n) return
    let alive = true
    setRecordError(undefined)
    void rpc.record(runId, path(cardKey), invocation, false).then(result => {
      if (alive) setReply(result)
    }).catch(error => { if (alive) setRecordError(rpcErrorText(error)) })
    return () => { alive = false }
  }, [rpc, runId, cardKey, invocation, session.lastFinished, session.remoteHistoryRevision, session.recordingRevision, revision])

  function select(value: bigint) {
    setPinned(value === count ? undefined : value)
    setDraft(undefined)
    setRejected(false)
  }
  function commit() {
    if (draft === undefined) return
    const value = /^[0-9]+$/.test(draft) ? BigInt(draft) : 0n
    if (value >= 1n && value <= count) select(value)
    else { setDraft(undefined); setRejected(true) }
  }

  if (listError) return <Empty title={L('履歴を読み込めませんでした')} description={listError} />
  if (!latest) return <div className="center-fill"><Spinner /></div>
  const record = reply?.selectedInvocation === invocation ? reply : undefined
  const { batches } = latest
  const rec = record?.record
  const summary = rec?.summary
  const batch = summary?.batchActivation != null ? batches.find((item) => item.activation === summary.batchActivation) : batches.at(-1)
  const executionState = remoteExecutionLabel(summary?.executionState)
  const interruptedRunId = s(record?.run?.status?.runId)
  const interruptedRun = !!runId && interruptedRunId === runId && !!summary?.executionService && s(summary.executionService) !== 'local' &&
    record?.run?.status?.failure?.kind === D.FailureKind.interrupted
  const waiting = session.runActive && runId === session.currentRunId && count === 0n
  return <>
    <div className="history-detail-header row gap8 center pad6 border-bottom">
      <div className="history-invocation row gap8 center min0" title={INVOCATION_HELP()}>
        {waiting ? <span className="ellipsis secondary" title={L('呼び出しの記録を待っています')}>{L('呼び出しの記録を待っています')}</span>
          : count <= 1n ? <span className="ellipsis"><span className="secondary">{L('呼び出し')} </span>
              {count === 1n ? L('この実行で 1 回だけ') : L('呼び出しなし')}</span>
          : <>
            <label className="row gap4 center">{L('呼び出し')}
              <input className="field field-small" inputMode="numeric" aria-label={L('呼び出し')}
                value={draft ?? String(invocation)} onChange={e => { setDraft(e.target.value); setRejected(false) }}
                onBlur={commit} onKeyDown={e => { if (e.key === 'Enter' && !e.nativeEvent.isComposing) commit() }} />
            </label>
            <span className="caption secondary nowrap">{L('/ {0} 回', count)}</span>
            <Button small iconOnly icon="chevron.backward" help={L('前の呼び出し')} disabled={invocation <= 1n}
              onClick={() => select(invocation - 1n)} />
            <Button small iconOnly icon="chevron.right" help={L('次の呼び出し')} disabled={invocation >= count}
              onClick={() => select(invocation + 1n)} />
          </>}
        {batch?.executionList && <span className="caption mono" title={L('実行リストの要素数')}>×{batch.invocationCount}</span>}
      </div>
      <span className="spacer" />
      <DeleteRunCategory session={session} runId={runId} />
      <Button small disabled={!record?.exists} help={L('この呼び出しのログを「ログ」で開きます')} onClick={() => model.openLog(runId, invocation)}>{L('ログ')}</Button>
    </div>
    {rejected && <div role="alert" className="caption pad6">{L('1 から {0} までの整数を入力してください。', count)}</div>}
    <div className="flex1 col min0">
      {waiting ? <div className="pad10 secondary ellipsis" title={L('呼び出しが記録されると表示します。')}>{L('呼び出しが記録されると表示します。')}</div>
        : count === 0n || record?.exists === false ? <Empty title={L('この実行では呼び出されていません')} icon="circle.dotted" description={L('実行の対象に含まれなかったか、入力がそろう前に実行が終わりました。')} />
        : recordError ? <Empty title={L('履歴を読み込めませんでした')} description={recordError} />
        : !record ? <div className="center-fill"><Spinner /></div> : (
        <div className="scroll">
          <Form>
            {rec?.checkpoint && (
              <Section title={L('チェックポイント')}>
                <Value label={L('届いた時刻')} value={formatMillis(rec.checkpoint.reachedAt)} />
                <Value label={L('タイトル')} value={s(rec.checkpoint.title)} />
                {s(rec.checkpoint.body) && <Value label={L('本文')} value={s(rec.checkpoint.body)} />}
                <Value label={L('音')} value={soundLabel(s(rec.checkpoint.sound))} />
              </Section>
            )}
            <Section title={L('情報')}>
              <Value label={L('状態')} value={cardState(record.status!.state).label} />
              {runMark(record.run) && <Value label={L('実行の種類')} value={runMark(record.run)} />}
              {summary && (
                <>
                  <Value label={L('呼び出し')} value={count > 1n
                    ? L('{0} 回目（この実行で {1} 回）', String(summary.invocation ?? 0n), String(count))
                    : L('{0} 回目（この実行で 1 回だけ）', String(summary.invocation ?? 0n))} />
                  {summary.batchIndex != null && summary.batchSize != null && summary.batchSize > 1 &&
                    <Value label={L('実行リスト')} value={`${summary.batchIndex}/${summary.batchSize}`} />}
                  {sOpt(summary.reusedRun) && <Value label={L('出力の再利用元')} value={`Run ${s(summary.reusedRun)} · #${summary.reusedInvocation}`} />}
                  {sOpt(summary.implementationLabel) && <Value label={L('実装名')} value={s(summary.implementationLabel)} />}
                  <Value label={L('開始')} value={formatMillis(summary.startedAt)} />
                  <Value label={L('終了')} value={formatMillis(summary.endedAt)} />
                  {summary.durationMs !== null && <Value label={L('所要時間')} value={formatDuration(Number(summary.durationMs) / 1000)} />}
                  {summary.cpuMs !== null && <Value label={L('CPU 時間')} value={formatDuration(Number(summary.cpuMs) / 1000)} />}
                  {summary.executionService && <Value label={L('実行サービス')} value={s(summary.executionService) === 'local' ? L('プロジェクトの実行環境') : s(summary.executionService)} />}
                  {executionState && <Value label={L('実行サービスの状態')} value={executionState} />}
                  {interruptedRun && (
                    <Row><span className="caption secondary">{L('Tsugumi の再起動により、この実行は中断されました。結果は回収されません。必要な Card を改めて実行してください。')}</span></Row>
                  )}
                  {summary.secrets.length > 0 && <Value label={L('渡したシークレット')} value={summary.secrets.map((n) => s(n)).join(', ')} />}
                  {summary.waitingInputs.length > 0 && <Value label={L('待っていた入力')} value={summary.waitingInputs.map((w) => s(w.port)).join(', ')} />}
                </>
              )}
              {record.status!.failure && <FailureDetails failure={record.status!.failure} model={model} />}
              <Value label={L('この実行での集計')} value={L('呼び出し {0} · 成功 {1} · 失敗 {2}', record.aggregate?.calls ?? 0n, record.aggregate?.succeeded ?? 0n, record.aggregate?.failed ?? 0n)} />
              {rec?.inputSources.map((x, i) => <Value key={i} label={L('入力元 {0}', s(x.port))} value={`${session.displayPath(segs(x.card))} · ${L('{0} 回目', String(x.invocation ?? 0n))}`} />)}
              {record.orphaned && <Row><span className="secondary">{L('この Card は文書から削除されています。')}</span></Row>}
            </Section>
            {/* Not recorded is a setting of this Card, said as such: the section stays, greyed. */}
            {(rec?.recordIo === false || record.recordingDisabled) && !rec?.inputs.length && !rec?.outputs.length ? (
              <Section title={<span className="history-section-off">{L('入出力（記録していません）')}</span>}>
                <div className="history-io-off col gap8 pad10">
                  <span className="label secondary"><Icon name="nosign" />{L('この Card は入出力を記録しない設定です。値は残っていません。')}</span>
                  <Row><Button onClick={() => model.update((m) => { m.category = 'ports' })}>{L('入出力の設定を開く')}</Button></Row>
                </div>
              </Section>
            ) : rec ? (
              <>
                <Section title={L('入力')}>
                  {!rec.inputs.length && <Row><span className="secondary">{L('なし')}</span></Row>}
                  {rec.inputs.map((v, i) => <ValueBox key={i} v={v} />)}
                </Section>
                <Section title={L('出力')}>
                  {!rec.outputs.length && <Row><span className="secondary">{L('なし')}</span></Row>}
                  {rec.outputs.map((v, i) => <ValueBox key={i} v={v} />)}
                </Section>
              </>
            ) : <Section title={L('入出力')}><Row><span className="secondary">{L('この呼び出しの記録はまだありません。')}</span></Row></Section>}
          </Form>
        </div>
      )}
    </div>
  </>
}

/** A recorded input/output value as pretty JSON (decoded with its own BFBS). */
function ValueBox({ v }: { v: D.NamedValueT }) {
  const text = useMemo(() => describeNamedValue(v), [v])
  return <pre className="value-box selectable">{text}</pre>
}

type Preview = { kind: 'html'; html: string } | { kind: 'text'; text: string } | { kind: 'image'; url: string } | { kind: 'binary'; size: number }
const IMAGE_TYPES: Record<string, string> = {
  png: 'image/png', jpg: 'image/jpeg', jpeg: 'image/jpeg', gif: 'image/gif', tiff: 'image/tiff', svg: 'image/svg+xml', webp: 'image/webp', pdf: 'application/pdf',
}

/** Which call made it, then whether it expires, then its size and files. */
function artifactCaption(a: R.ArtifactInfoT): string {
  const parts = [`#${String(a.invocation ?? 0n)}`]
  if (a.broken) parts.push(L('壊れています'))
  if (!a.keep) parts.push(L('残さない（実行の終了時に削除）'))
  return [...parts, `${String(a.sizeBytes ?? 0n)} bytes`, L('{0} 件', a.members.length)].join(' · ')
}

/** Retained outputs of one Card: run/invocation → outputs → files → preview. */
export function CardArtifactsView({ session, cardKey, model }: { session: ProjectSession; cardKey: CardKey; model?: CardEditorModel }) {
  useObserve(session)
  const history = useCardRuns(session, cardKey, true, model)
  const { runs, loaded, error: historyError, retry } = history
  if (!loaded) return <div className="center-fill col gap8"><Spinner /><span className="secondary">{L('Artifacts を読み込んでいます…')}</span></div>
  if (!runs.length && historyError) {
    return (
      <Empty title={L('Artifacts を読み込めませんでした')} icon="exclamationmark.triangle" description={historyError}>
        <Button onClick={retry}>{L('再試行')}</Button>
      </Empty>
    )
  }
  if (!runs.length && !history.runId) return <Empty title={L('この Card の Artifacts はありません')} icon="shippingbox" />

  return <ArtifactFilesView session={session} cardKey={cardKey} runId={history.runId} history={history} />
}

export function ArtifactFilesView({ session, cardKey, runId, history }: {
  session: ProjectSession; cardKey: CardKey; runId?: string; history?: ReturnType<typeof useCardRuns>
}) {
  useObserve(session)
  const { attempt, error: historyError } = history ?? {}
  const [artifacts, setArtifacts] = useState<R.ArtifactInfoT[]>([])
  const [artifactId, setArtifactId] = useState<string>()
  const [member, setMember] = useState<string>()
  const [search, setSearch] = useState('')
  const [preview, setPreview] = useState<Preview>()
  const [error, setError] = useState<string>()
  const [listing, setListing] = useState(true)
  const [listAttempt, setListAttempt] = useState(0)
  const [approved, setApproved] = useState<{ artifact: R.ArtifactInfoT; member?: string }>()
  const archive = useRef<AbortController>()
  const [archiving, setArchiving] = useState(false)
  const [archiveMessage, setArchiveMessage] = useState('')
  useEffect(() => {
    setArchiving(false)
    setArchiveMessage('')
    return () => { archive.current?.abort(); archive.current = undefined }
  }, [cardKey, session.rpc])

  async function downloadAll() {
    if (!session.rpc || archive.current) return
    const controller = new AbortController()
    archive.current = controller
    setArchiving(true)
    setArchiveMessage('')
    try {
      const { blob, skipped } = await cardArtifactArchive(session.rpc, path(cardKey), controller.signal)
      if (blob) {
        download(session.displayName(cardKey) + '-artifacts.zip', blob)
        if (skipped) setArchiveMessage(L('ZIP を保存しました。破損した成果物 {0} 件を除外しました。', skipped))
      } else {
        setArchiveMessage(L('ダウンロードできる成果物はありません。'))
      }
    } catch (cause) {
      if (!controller.signal.aborted) setArchiveMessage(rpcErrorText(cause))
    } finally {
      if (archive.current === controller) {
        archive.current = undefined
        setArchiving(false)
      }
    }
  }
  const selected = artifacts.find((a) => s(a.artifactId) === artifactId)

  const openAnyway = selected !== undefined && selected === approved?.artifact && member === approved.member
  const needsChoice = selected?.broken === true && !openAnyway
  function select(a?: R.ArtifactInfoT) {
    setApproved(undefined)
    setArtifactId(a && s(a.artifactId))
    setMember(a?.members[0] ? s(a.members[0].path) : undefined)
    setError(undefined)
  }
  function readFailed(e: unknown, artifact: R.ArtifactInfoT) {
    if (e instanceof RPCFailure && e.kind === D.FailureKind.integrity_error && !artifact.broken) {
      setArtifacts(rows => rows.map(a => a === artifact ? Object.assign(new R.ArtifactInfoT(), a, { broken: true }) : a))
    } else setError(rpcErrorText(e))
  }
  useEffect(() => {
    const rpc = session.rpc
    setArtifacts([])
    select()
    setListing(true)
    if (!rpc || !runId) { setListing(false); return }
    const controller = new AbortController()
    void rpc.artifacts(runId, path(cardKey), controller.signal).then(rows => {
      if (controller.signal.aborted) return
      setArtifacts(rows)
      select(rows[0]?.broken ? undefined : rows[0])
    }).catch(e => {
      if (!controller.signal.aborted) setError(rpcErrorText(e))
    }).finally(() => { if (!controller.signal.aborted) setListing(false) })
    return () => { controller.abort() }
  }, [runId, cardKey, session.rpc, session.recordingRevision, session.lastFinished, attempt, listAttempt])
  useEffect(() => {
    setPreview(undefined)
    if (!session.rpc || !selected || !member || needsChoice) return
    let url: string | undefined
    const controller = new AbortController()
    const entry = selected.members.find(m => s(m.path) === member)
    if (!entry) return
    const size = Number(entry.sizeBytes)
    const ext = member.split('.').pop()?.toLowerCase() ?? ''
    const htmlPreview = canPreviewArtifactHTML(member, size)
    const prefix = 256 * 1024
    void session.rpc.readArtifact(s(selected.artifactId), member, htmlPreview || IMAGE_TYPES[ext] ? undefined : prefix, openAnyway, controller.signal).then((data) => {
      if (controller.signal.aborted) return
      const html = htmlPreview ? artifactHTML(member, data) : undefined
      if (html !== undefined) {
        setPreview({ kind: 'html', html })
      } else if (IMAGE_TYPES[ext]) {
        url = URL.createObjectURL(new Blob([data as BlobPart], { type: IMAGE_TYPES[ext] }))
        setPreview({ kind: 'image', url })
      } else {
        try {
          const t = new TextDecoder('utf-8', { fatal: true }).decode(data.subarray(0, prefix), { stream: size > prefix })
          setPreview({ kind: 'text', text: t + (size > prefix ? L('\n…（先頭 256 KiB を表示）') : '') })
        } catch {
          setPreview({ kind: 'binary', size })
        }
      }
      setError(undefined)
    }).catch((e) => !controller.signal.aborted && readFailed(e, selected))
    return () => {
      controller.abort()
      if (url) URL.revokeObjectURL(url)
    }
    // eslint-disable-next-line react-hooks/exhaustive-deps
  }, [selected, member, openAnyway, needsChoice, session.rpc])

  const q = search.toLowerCase()
  const options = history?.runs.map(r => ({
    value: s(r.status!.runId),
    label: [formatMillis(r.status!.acceptedAt), runState(r.status!.state).label, runMark(r)].filter(Boolean).join(' · '),
  })) ?? []
  if (runId && !options.some(o => o.value === runId)) options.unshift({ value: runId, label: runId })
  const matches = (m: R.ArtifactMemberT) => s(m.path).toLowerCase().includes(q)
  const matching = q ? artifacts.filter(a => a.members.some(matches)) : artifacts
  const members = (q ? selected?.members.filter(matches) : selected?.members) ?? []
  return (
    <div className="col fill">
      <div className="row gap8 center pad6 border-bottom">
        {history && <Select label={L('実行')} style={{ maxWidth: 360 }} value={runId ?? ''} onChange={(v) => history.setRunId(v || undefined)}
          options={options} />}
        {history?.more}
        <span className="spacer" />
        <Button icon="arrow.down.to.line" help={L('この Card のすべての実行')} disabled={archiving || !session.rpc}
          onClick={() => void downloadAll()}>{archiving ? L('成果物をまとめています…') : L('すべてダウンロード…')}</Button>
        {selected && member && !needsChoice && (
          <Button onClick={() => void session.rpc!.readArtifact(s(selected.artifactId), member, undefined, openAnyway).then((d) => download(member.split('/').pop() ?? 'artifact', d)).catch((e) => readFailed(e, selected))}>{L('書き出す…')}</Button>
        )}
      </div>
      {archiveMessage && <div role="status" className="caption pad6 selectable">{archiveMessage}</div>}
      {historyError && <div role="alert" className="caption pad6 selectable">{historyError} <Button onClick={history?.retry}>{L('再試行')}</Button></div>}
      <div className="flex1 min0">
        {listing ? <div className="center-fill"><Spinner /></div>
          : !artifacts.length ? error
            ? <Empty title={L('Artifacts を読み込めませんでした')} description={error}><Button onClick={() => setListAttempt(n => n + 1)}>{L('再試行')}</Button></Empty>
            : <Empty title={L('この実行の Artifacts にファイルはありません')} icon="shippingbox" />
          : <HSplit sizes={[220, 280, null]} min={[180, 220, 260]}>
          {[
            <div key="a" className="list fill" role="listbox" aria-label={L('成果物')}>
              {!matching.length && <Empty small title={L('見つかりません')} icon="magnifyingglass" />}
              {matching.map((a) => (
                <div key={s(a.artifactId)} role="option" aria-selected={s(a.artifactId) === artifactId}
                  className={`list-row clickable col-start${s(a.artifactId) === artifactId ? ' selected' : ''}`}
                  onClick={() => select(a)}>
                  <b className="callout selectable">{artifactName(s(a.artifactId), sOpt(a.label))}</b>
                  <span className="caption secondary">{artifactCaption(a)}</span>
                </div>
              ))}
            </div>,
            <div key="m" className="col fill">
              <div className="pad6"><TextField small value={search} onChange={setSearch} placeholder={L('ファイルを検索')} style={{ width: '100%' }} /></div>
              <div className="list flex1" role="listbox" aria-label={L('ファイル')}>
                {members.map((m) => (
                  <div key={s(m.path)} role="option" aria-selected={s(m.path) === member} className={`list-row clickable${s(m.path) === member ? ' selected' : ''}`} onClick={() => { setApproved(undefined); setError(undefined); setMember(s(m.path)) }}>
                    <Icon name="doc" /><span className="ellipsis flex1">{s(m.path)}</span>
                    <span className="caption secondary nowrap">{formatBytes(m.sizeBytes)}</span>
                  </div>
                ))}
              </div>
            </div>,
            needsChoice && selected ? <BrokenArtifactPrompt key={s(selected.artifactId)} session={session} artifact={selected}
              onOpen={() => setApproved({ artifact: selected, member })} onCancel={() => select()} onDeleted={() => { select(); if (history) history.retry(); else setListAttempt(n => n + 1) }} /> :
            <div key="p" className="fill scroll">
              {preview?.kind === 'html' && <ArtifactHTMLPreview html={preview.html} />}
              {preview?.kind === 'text' && <pre className="pad8 mono selectable small-text wrap-pre">{preview.text}</pre>}
              {preview?.kind === 'image' && (/\.pdf$/i.test(member ?? '') ? <iframe title="preview" src={preview.url} className="fill" /> : <img src={preview.url} alt={member} className="preview-image" />)}
              {preview?.kind === 'binary' && <Empty title={L('プレビューできません')} icon="doc.questionmark" description={L('バイナリ {0} bytes。書き出して確認してください。', preview.size)} />}
              {!preview && <Empty title={selected && !selected.members.length ? L('ファイルはありません') : member && !error ? L('読み込み中…') : L('ファイルを選んでください')} icon="eye" />}
            </div>,
          ]}
        </HSplit>}
      </div>
      {!!artifacts.length && error && <div className="caption pad6 selectable" style={{ color: 'var(--red)' }}>{error}</div>}
    </div>
  )
}
