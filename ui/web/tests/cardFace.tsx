// An ordinary Card shows its name and a state symbol. Selecting or hovering
// reveals the status line and stages without changing the Card's size. The Mac app checks the same (UILogicTests:
// aCardsFaceKeepsItsSizeWhateverItsState, aCardsStatusLineSaysItsStateInOneLine,
// theHoverHasWhatTheFaceLeavesOut).
import assert from 'node:assert/strict'
import { readFileSync } from 'node:fs'
import { join } from 'node:path'
import { renderToStaticMarkup } from 'react-dom/server.browser'
import { cardFixture, projectFixture } from './documentFixture'
import { addCodeCard, cardIds } from './cardIds'

const page = globalThis as Record<string, unknown>
page.document ??= { documentElement: { dataset: {}, style: {} }, addEventListener() {} }
page.window ??= globalThis
page.matchMedia ??= () => ({ matches: false, addEventListener() {} })
page.EventSource ??= class { addEventListener() {} close() {} }
const { CardGeometry, Stage, STAGE_INFO } = await import('../src/model/canvasKit')
const { ProjectSession } = await import('../src/model/session')
const { Scene } = await import('../src/model/canvas')
const { cardState } = await import('../src/model/cardRunState')
const { stageProgressOf } = await import('../src/model/stagePipeline')
const { formatShortDuration, relativeAge } = await import('../src/model/format')
const { stagePipeline } = await import('../src/model/stagePipeline')
const { CardNodeView, statusLine } = await import('../src/ui/cardNode')
const { cardAppearance, faceDisplay } = await import('../src/ui/dom/cardVisuals')
const { cardHoverContent, hoverContent } = await import('../src/ui/dom/details')
const { D } = await import('../src/wire/rpc')
const { diagnosticText, failureText, notStartedText } = await import('../src/model/workerSelection')
const { parse } = await import('../shared/json')
type Data = import('../src/model/canvasKit').CardNodeData

const card = (title = 'x'): Data => ({
  title, kind: 'code', summary: 'what it does', inputs: [{ name: 'a' }], outputs: [{ name: 'b' }],
  invocation: 0n, runContinues: false, errors: [], warnings: [],
})
const stages = (build: string, run: string, validate: string) => ({
  items: [{ stage: Stage.build, status: build }, { stage: Stage.execute, status: run }, { stage: Stage.validate, status: validate }],
}) as Data['stage']

const running: Data = { ...card(), state: D.CardState.running, invocation: 1n, stage: stages('done', 'running', 'pending') }
const queued: Data = { ...card(), state: D.CardState.preparing, invocation: 1n, activity: 'waiting for a worker' }
const now = Date.now()
const succeeded: Data = { ...card(), state: D.CardState.succeeded, invocation: 3n, endedAt: now - 180_000, seconds: 4, stage: stages('cached', 'done', 'done') }
const failed: Data = {
  ...card(), state: D.CardState.failed, invocation: 1n, failure: '\nerror: no such file\n  at main.py:3', stage: stages('done', 'failed', 'notRun'),
}
const long = card('a long name of a Card '.repeat(6))

{
  for (const data of [card(), succeeded]) {
    assert.equal(cardAppearance(data, false).border, 'none')
    assert.equal(cardAppearance(data, true).border, 'var(--accent)')
  }
  assert.equal(cardAppearance({ ...card(), state: D.CardState.blocked }, false).border, 'none')
  const invalid = { ...card(), errors: ['bad definition'], state: D.CardState.not_started }
  assert.equal(faceDisplay(invalid).compact, false)
  assert.equal(cardAppearance(invalid, false).border, cardAppearance(failed, false).border)
  assert.equal(faceDisplay(card()).mark, '○')
  assert.equal(faceDisplay(succeeded).mark, '✓')
  assert.equal(faceDisplay(succeeded).compact, true)
  assert.equal(faceDisplay(failed).stages, true)
  const reused = { ...succeeded, reusedOutput: true, runMark: '実験モード' }
  assert.equal(faceDisplay(reused).compact, false)
  assert.equal(statusLine(reused).text, '出力を再利用 ×3')
  assert.equal(statusLine({ ...succeeded, seconds: 0.034, runMark: '実験モード' }).text, '成功 ×3 · 34 ms')
  for (const data of [queued, running, failed]) {
    assert.notEqual(cardAppearance(data, false).border, 'none')
  }
  assert.notEqual(cardAppearance({ ...card(), kind: 'draft' }, false).border, 'none')
  assert.equal(cardAppearance({ ...card(), kind: 'invalid' }, false).border, cardAppearance(failed, false).border)
}

{
  // The same size whatever the state and the name.
  const size = new CardGeometry(card()).size
  for (const d of [running, queued, succeeded, failed, long]) assert.deepEqual(new CardGeometry(d).size, size, d.title)
  const g = new CardGeometry(card())
  assert.ok(g.face && !g.summary, 'the description is on hover')
}

{
  // A scene shares one dependency pass, even when the waiting set is empty.
  const s = new ProjectSession('/p', 'k', 'p')
  const ids = ['source', 'middle', 'sink']
  const connections = ['middle', 'sink'].map((id, i) => ({
    from: { card: ids[i], port: 'out' }, to: { card: id, port: 'in' },
  }))
  s.project = parse(projectFixture({ canvas: { cards: ids.map(id => ({ id })), connections } }))
  for (const id of ids) s.confirmedDefinitions.set(id, parse(cardFixture('code')))
  let passes = 0
  const waiting = s.draftWaiting.bind(s)
  s.draftWaiting = scope => { passes++; return waiting(scope) }
  const ready = new Scene(s, [])
  for (const id of ids) assert.equal(ready.data(id).result, undefined)
  assert.equal(passes, 1)
  s.confirmedDefinitions.set('source', parse(cardFixture('draft')))
  const blocked = new Scene(s, [])
  assert.equal(blocked.data('source').result, undefined)
  assert.equal(blocked.data('middle').result, 'Draft のため実行しない')
  assert.equal(blocked.data('sink').result, 'Draft のため実行しない')
  assert.equal(passes, 2)
  assert.equal(s.nodeData('sink').result, blocked.data('sink').result)
}

{
  const s = new ProjectSession('/p', 'k', 'p')
  const canvas = { cards: [{ id: 'source' }, { id: 'sink' }], connections: [
    { from: { card: 'source', port: 'out' }, to: { card: 'sink', port: 'wired' } },
  ] }
  s.project = parse(projectFixture({ recordIO: true, canvas }))
  s.confirmedDefinitions.set('source', parse(cardFixture('code', { recordIO: 'off' })))
  s.confirmedDefinitions.set('sink', parse(cardFixture('code')))
  s.resolution.set('sink', { path: ['sink'], diagnostics: [],
    inputs: [{ name: 'wired' }, { name: 'loose' }], outputs: [{ name: 'unused' }] })
  const bubble = (id: string) => cardHoverContent(s.nodeData(id), { description: 'description first', lines: ['comment last'] })
  assert.equal(bubble('source').recording, 'normal')
  assert.equal(bubble('sink').recording, 'unrecordedUpstream')
  assert.equal(s.nodeData('source').recordingSurface, 'normal')
  assert.equal(s.nodeData('sink').recordingSurface, 'unrecordedUpstream')
  s.confirmedDefinitions.set('source', parse(cardFixture('code', { recordIO: 'on' })))
  assert.equal(s.nodeData('sink').recordingSurface, 'recordedUpstream')
  assert.notEqual(bubble('sink').recording, 'unrecordedUpstream')
  s.confirmedDefinitions.set('sink', parse(cardFixture('code', { reuseWorker: true })))
  assert.equal(s.nodeData('sink').recordingSurface, 'residentWorker')
  assert.notEqual(bubble('sink').recording, 'unrecordedUpstream')

  // Actual saved values are independent of both wiring and today's recording policy.
  s.cardStates.set('sink', { state: D.CardState.succeeded, invocation: 1n, phase: D.Phase.execute, stages: [], cached: false,
    sent: new Set(['unused']), sentInRun: new Set(['unused']), recordedInputs: new Set(['loose']), recordedOutputs: new Set() })
  s.confirmedDefinitions.set('sink', parse(cardFixture('code', { recordIO: 'off' })))
  const node = s.nodeData('sink')
  assert.equal(node.recordingSurface, 'normal')
  assert.deepEqual(node.inputs.map(p => [p.name, p.connected, p.recorded]), [['wired', true, false], ['loose', false, true]])
  assert.equal(node.outputs[0].recorded, false)
  const html = renderToStaticMarkup(<CardNodeView data={node} />)
  assert.equal(html.match(/class="cv-port-dot"/g)?.length, 1)
  assert.equal(html.match(/data-connected="true"/g)?.length, 1)
}

{
  // One status line per state.
  assert.equal(statusLine(card()).text, '未実行')
  assert.equal(statusLine(running).text, '2/3 ' + STAGE_INFO[Stage.execute].active)
  assert.equal(statusLine(running).color, cardState(D.CardState.running).color)
  assert.equal(statusLine(queued).text, 'waiting for a worker')
  assert.equal(statusLine(succeeded, now).text, `${cardState(D.CardState.succeeded).label} ×3 · 4.0 s`)
  assert.equal(statusLine(succeeded, now).hover, relativeAge(now - 180_000, now))
  assert.equal(statusLine(succeeded, now).color, 'secondary')
  assert.equal(statusLine(failed).text, 'run: no such file')
  assert.equal(statusLine(failed).color, cardState(D.CardState.failed).color)
  assert.deepEqual([formatShortDuration(4), formatShortDuration(192), formatShortDuration(3723)], ['4.0 s', '3:12', '1:02:03'])
}

{
  // The face: name, status line and three circles; no description.
  const html = renderToStaticMarkup(<CardNodeView data={failed} />)
  assert.ok(html.includes('cv-face') && html.includes('no such file'))
  assert.match(html, /class="cv-ellipsis cv-status-line"[^>]*color:var\(--stage-failed\)/)
  assert.ok(html.includes('color-mix(in srgb, var(--stage-failed) 70%, transparent)'))
  assert.equal(html.match(/class="cv-stage"/g)?.length, 3)
  // Read out to assistive technology, not drawn.
  assert.ok(!html.includes('>what it does<') && html.includes('aria-label="Card x'))
  // A Card in Card keeps its kind's symbol instead of circles.
  const nested = renderToStaticMarkup(<CardNodeView data={{ ...card('nested'), kind: 'subgraph', symbol: 'link' }} />)
  assert.ok(nested.includes('cv-face') && !nested.includes('cv-stage'))
}

{
  // The hover has the description, the stages and the whole failure with a way to the log.
  const s = cardIds(new ProjectSession('/p', 'k', 'p'))
  s.project = parse(projectFixture({ name: 't', canvas: { cards: [], connections: [] } }))
  s.layout = parse('{}')
  s.connected = true
  const k = await addCodeCard(s, { x: 0, y: 0 })
  s.updateMeta(k, (m) => m.set('description', 'what it does'))
  await s.save()
  const idle = hoverContent(s, [], { kind: 'card', k })
  assert.equal(idle.description, 'what it does')
  assert.equal(idle.openLog, undefined)
  assert.equal(idle.failure, undefined)
  const hover = cardHoverContent(failed, { description: 'what it does', lines: [] }, '0123456789', () => {})
  assert.equal(hover.description, 'what it does')
  assert.deepEqual(hover.stages?.map((i) => i.stage), [Stage.build, Stage.execute, Stage.validate])
  assert.equal(hover.failure, failed.failure)
  assert.ok(hover.openLog)
  assert.deepEqual(hover.problems, [])
  for (const state of [D.CardState.failed, D.CardState.blocked]) {
    const details = cardHoverContent({ ...failed, state }, { description: undefined, lines: [] })
    assert.equal(details.failure, failed.failure)
    assert.equal(details.statusColor, 'var(--stage-failed)')
  }

  // A remote execution waiting for its worker: a dashed ring, the short form
  // on the face, the full one in the hover with where it runs and whether it works.
  const waits: Data = {
    ...card(), state: D.CardState.running, invocation: 1n,
    stage: { ...stages('done', 'running', 'pending'), items: stages('done', 'running', 'pending').items.map((i) => i.stage === Stage.execute ? { ...i, waiting: true } : i) },
    activity: 'waiting (worker slot)', activityDetail: 'waiting for a free slot on the worker', worker: 'ttl', liveness: 'CPU 00:00:01.00',
  }
  assert.equal(statusLine(waits).text, '2/3 waiting (worker slot)')
  assert.deepEqual(new CardGeometry(waits).size, new CardGeometry(card()).size)
  assert.ok(renderToStaticMarkup(<CardNodeView data={waits} />).includes('cv-dot-waiting'))
  const live = cardHoverContent(waits, { description: undefined, lines: [] })
  assert.ok(live.stages?.some((i) => i.stage === Stage.execute && i.waiting))
  assert.ok(live.facts?.includes('waiting for a free slot on the worker') && live.facts.includes('CPU 00:00:01.00'))
  assert.ok(live.facts?.some((f) => f.endsWith(': ttl')))
}
{
  // No worker could be chosen: the Card never started. The face says so in
  // red on its one line, the hover each worker's reason; the size stays.
  const selection = Object.assign(new D.FailureT(), { kind: D.FailureKind.unsupported, diagnostic: 'No worker could be chosen' })
  selection.args = [['stage', 'worker_selection'], ['worker:ttl', 'timeout'], ['worker:gpu', 'failed']]
    .map(([key, value]) => Object.assign(new D.KeyValueT(), { key, value }))
  const reasons = notStartedText(selection)
  assert.equal(reasons, 'ttl の probe が時間切れ、gpu の probe が失敗')
  assert.equal(notStartedText(Object.assign(new D.FailureT(), { diagnostic: 'no such file' })), undefined)
  const notStarted: Data = {
    ...card(), state: D.CardState.failed, invocation: 1n, failure: failureText(selection), notStarted: reasons,
    stage: stages('notRun', 'notRun', 'notRun'),
  }
  assert.deepEqual(statusLine(notStarted), { text: 'worker を選べず未開始', color: cardState(D.CardState.failed).color, hover: reasons })
  assert.deepEqual(new CardGeometry(notStarted).size, new CardGeometry(card()).size)
  const html = renderToStaticMarkup(<CardNodeView data={notStarted} />)
  assert.ok(html.includes('>worker を選べず未開始<') && html.includes(`title="${reasons}"`))
  assert.equal(statusLine(failed).hover, undefined)
}
{
  // A worker built from another revision is named as out of date, with both
  // contracts, and settings say how to bring it up to date.
  const selection = Object.assign(new D.FailureT(), { kind: D.FailureKind.unsupported, diagnostic: 'No worker could be chosen' })
  selection.args = [['stage', 'worker_selection'], ['worker:ttl', 'outdated'], ['contract:ttl', '1'], ['contract', '0'],
    ['worker:local', 'timeout']].map(([key, value]) => Object.assign(new D.KeyValueT(), { key, value }))
  assert.equal(notStartedText(selection),
    'ttl は古い版です（契約 1、この Tsugumi は 0）。ワーカーを同じ版で作り直してください、プロジェクトの実行環境 の probe が時間切れ')
  const { outdatedText } = await import('../src/ui/executionServices')
  const H = await import('../shared/gen/tsugumi/host')
  const capabilities = Object.assign(new H.ExecutionCapabilitiesT('server', 'x86_64-linux'), { workerContract: 1, revision: '0ld0rev' })
  const entry = Object.assign(new H.ExecutionServiceT('ttl', 'ttl', 'tls://ttl:8765', 'ed25519:x', capabilities), { outdated: true })
  assert.equal(outdatedText(entry, 0),
    'このワーカーは古い版です（契約 1、この Tsugumi は 0）。ワーカーを同じ版で作り直して再起動し、「接続を確認して更新」を押してください。')
  assert.equal(outdatedText(Object.assign(entry, { outdated: false }), 0), undefined)
}
{
  // On a worker no two stage circles run at once: while the worker builds
  // the Card its build circle runs and its run circle has not started; once
  // the Card runs, the build is done. The log's pipeline line agrees.
  const records = [
    { stage: Stage.prepare, outcome: D.StageOutcome.done, start: 0, end: 10 },
    { stage: Stage.evaluate, outcome: D.StageOutcome.done, start: 10, end: 20 },
    { stage: Stage.execute, outcome: D.StageOutcome.running, start: 20 },
  ]
  const live = {
    state: D.CardState.running, invocation: 1n, phase: D.Phase.execute, executionService: 'ttl', stages: records,
    cached: false, sent: new Set<string>(), sentInRun: new Set<string>(),
  }
  const circles = (activity: number, queued = false) => {
    const state = { ...live, executionActivity: activity, executionState: queued ? D.RemoteExecutionState.queued : D.RemoteExecutionState.running }
    const progress = stageProgressOf(state, true)
    assert.ok(progress.items.filter((i) => i.status === 'running').length <= 1, `two circles running for activity ${activity}`)
    const line = stagePipeline([Stage.prepare, Stage.evaluate, Stage.build, Stage.execute, Stage.validate, Stage.save], records, 'ttl', state, 100)
    assert.ok(line.steps.filter((s) => s.status === 'running').length <= 1)
    return Object.fromEntries(progress.items.map((i) => [i.stage, i]))
  }
  for (const activity of [D.ExecutionActivity.preparing, D.ExecutionActivity.building, D.ExecutionActivity.substituting]) {
    const c = circles(activity)
    assert.ok(c[Stage.build].status === 'running' && !c[Stage.build].waiting && c[Stage.execute].status === 'pending')
  }
  const store = circles(D.ExecutionActivity.waiting_store)
  assert.ok(store[Stage.build].status === 'running' && store[Stage.build].waiting && store[Stage.execute].status === 'pending')
  const queued = circles(D.ExecutionActivity.unspecified, true)
  assert.ok(queued[Stage.build].status === 'pending' && queued[Stage.execute].status === 'running' && queued[Stage.execute].waiting)
  const running = circles(D.ExecutionActivity.running)
  assert.ok(running[Stage.build].status === 'done' && running[Stage.execute].status === 'running' && !running[Stage.execute].waiting)
  // The project's own environment builds first, as the core records it.
  const local = stageProgressOf({ ...live, executionService: 'local', stages: [records[0], { stage: Stage.evaluate, outcome: D.StageOutcome.running, start: 10 }] }, true)
  assert.deepEqual(local.items.filter((i) => i.status === 'running').map((i) => i.stage), [Stage.build])
  // Stopped while the worker prepared: the face agrees with the log's
  // pipeline line (build stopped with the time, run not run).
  const stopped = { ...live, state: D.CardState.cancelled, executionLastActivity: D.ExecutionActivity.preparing,
    stages: [records[0], records[1], { stage: Stage.execute, outcome: D.StageOutcome.cancelled, start: 20, end: 290_020 }] }
  const face = Object.fromEntries(stageProgressOf(stopped, true).items.map((i) => [i.stage, i]))
  assert.ok(face[Stage.build].status === 'cancelled' && face[Stage.build].seconds === 290.02)
  assert.ok(face[Stage.execute].status === 'notRun' && face[Stage.execute].seconds === undefined)
  assert.equal(stageProgressOf(stopped, true).failedPart, Stage.build)
  const line = stagePipeline([Stage.prepare, Stage.evaluate, Stage.build, Stage.execute], stopped.stages, 'ttl', stopped, 300_000)
  assert.deepEqual(line.steps.map((s) => s.status), ['done', 'done', 'cancelled', 'notRun'])
  // The worker runs the Card but reported no build (everything was in its
  // store or substituted): the build circle is not left empty behind the
  // running one; it takes the cached look, on the face and in the pipeline line.
  const nothingBuilt = circles(D.ExecutionActivity.unspecified)
  assert.ok(nothingBuilt[Stage.build].status === 'cached' && nothingBuilt[Stage.execute].status === 'running')
  const fetched = { ...live, executionState: D.RemoteExecutionState.running, executionActivity: D.ExecutionActivity.unspecified,
    executionLastActivity: D.ExecutionActivity.substituting }
  assert.equal(Object.fromEntries(stageProgressOf(fetched, true).items.map((i) => [i.stage, i]))[Stage.build].status, 'cached')
  const nothingLine = stagePipeline([Stage.prepare, Stage.evaluate, Stage.build, Stage.execute], records, 'ttl',
    { ...live, executionState: D.RemoteExecutionState.running, executionActivity: D.ExecutionActivity.unspecified }, 100)
  assert.deepEqual(nothingLine.steps.map((s) => s.status), ['done', 'done', 'cached', 'running'])
  // Ended: the core's record of whether the build came from a store decides.
  const succeeded = { ...live, state: D.CardState.succeeded, executionLastActivity: D.ExecutionActivity.running,
    stages: [records[0], records[1], { stage: Stage.execute, outcome: D.StageOutcome.done, start: 20, end: 3_020 }] }
  const ended = (cached: boolean) => Object.fromEntries(stageProgressOf({ ...succeeded, cached }, true).items.map((i) => [i.stage, i]))
  assert.equal(ended(true)[Stage.build].status, 'cached')
  assert.equal(ended(false)[Stage.build].status, 'done')
}
{
  // Every per-stage and per-section mark is the Card's stage circle: the log's
  // section headers, the pipeline line, the hover's stage table and the Card
  // state marks (sidebar, Card header) draw StageDot, never a spinner or a symbol.
  const { CardStateMark, cardStateStage, StageDot, StatusSymbol } = await import('../src/ui/statusSymbol')
  const dot = (status: string, waiting = false) => renderToStaticMarkup(<StageDot status={status as never} size={11} waiting={waiting} />)
  const cases: [string, string, boolean][] = [
    ['pending', 'pending', false], ['waiting', 'running', true], ['running', 'running', false], ['done', 'done', false],
    ['cached', 'cached', false], ['reused', 'reused', false], ['failed', 'failed', false], ['cancelled', 'cancelled', false],
  ]
  for (const [section, status, waiting] of cases) {
    const html = renderToStaticMarkup(<StatusSymbol status={section as never} />)
    assert.ok(html.includes(dot(status, waiting)), `section ${section} draws the stage circle`)
    assert.ok(!html.includes('status-spinner') && !html.includes('class="icon'), `no other glyph for ${section}`)
  }
  assert.ok(dot('running').includes('cv-dot-running') && dot('running', true).includes('cv-dot-waiting'))
  assert.ok(dot('cached').includes('cv-dot-cached') && dot('cancelled').includes('cv-dot-cancelled'))
  const look = (st: number) => cardStateStage(st)
  assert.deepEqual(look(D.CardState.succeeded), { status: 'done', waiting: false })
  assert.deepEqual(look(D.CardState.running), { status: 'running', waiting: false })
  assert.deepEqual(look(D.CardState.preparing), { status: 'running', waiting: false })
  assert.deepEqual(look(D.CardState.waiting), { status: 'running', waiting: true })
  assert.deepEqual(look(D.CardState.failed), { status: 'failed', waiting: false })
  assert.deepEqual(look(D.CardState.cancelled), { status: 'cancelled', waiting: false })
  assert.deepEqual(look(D.CardState.skipped), { status: 'skipped', waiting: false })
  assert.deepEqual(look(D.CardState.blocked), { status: 'blocked', waiting: false })
  // Skipped: the grey ring with a slash; blocked: a red ring (not filled) with a thin cross.
  assert.ok(dot('skipped').includes('cv-dot-skipped') && dot('skipped').includes('var(--secondary)'))
  const blocked = dot('blocked')
  assert.ok(blocked.includes('cv-dot-blocked') && blocked.includes('stroke="var(--stage-failed)"') && blocked.includes('fill="var(--control-bg)"'))
  const failedDot = dot('failed')
  assert.ok(failedDot.includes('fill="var(--stage-failed)"') && failedDot.includes('stroke="var(--control-bg)"'),
    'the failure disc uses the failure color and its cross uses the background')
  for (const file of [join(process.argv[2], 'ui/web/src/styles.css'), join(process.env.TSUGUMI_SITE_PLAYER_DIR!, 'player.css')]) {
    assert.deepEqual([...readFileSync(file, 'utf8').matchAll(/--stage-failed:\s*(#[\da-f]{6})\b/gi)].map(([, color]) => color.toUpperCase()),
      ['#FF4A4A'], file)
  }
  for (const section of ['skipped', 'blocked']) assert.ok(renderToStaticMarkup(<StatusSymbol status={section as never} />).includes(`cv-dot-${section}`))
  assert.ok(renderToStaticMarkup(<CardStateMark state={D.CardState.blocked} size={10} />).includes('cv-dot-blocked'))
  // A skipped or blocked Card's stages that never ran say so on the face and in the log's pipeline line.
  const blockedCard = renderToStaticMarkup(<CardNodeView data={{ ...card('x'), state: D.CardState.blocked }} flow="topToBottom" />)
  assert.equal(blockedCard.split('cv-dot-blocked').length - 1, 3)
  const blockedLine = stagePipeline([Stage.prepare, Stage.evaluate, Stage.build, Stage.execute], [], undefined, undefined, 0,
    undefined, undefined, undefined, D.CardState.blocked)
  assert.ok(blockedLine.steps.every((s) => s.status === 'blocked'))
  const skippedLine = stagePipeline([Stage.execute], [], undefined, undefined, 0, undefined, undefined, undefined, D.CardState.skipped)
  assert.equal(skippedLine.steps[0].status, 'skipped')
  assert.ok(renderToStaticMarkup(<CardStateMark state={D.CardState.succeeded} size={10} />).includes('cv-dot-done'))
}

{
  // The start Card's button runs, and stops while a run is on (the run
  // capsule has no button); the root one is the guide's "run". Its state is
  // one stage circle, the run gear while it is under way.
  const start = (state?: number): Data => ({ ...card('start'), kind: 'trigger', inputs: [], state })
  const draw = (d: Data, stop: boolean, enabled = true) => renderToStaticMarkup(
    <CardNodeView data={d} start={{ stop, enabled, help: 'h' }} rootStart onRun={() => {}} onStop={() => {}} />)
  const idle = draw(start(D.CardState.succeeded), false)
  assert.match(idle, /class="cv-start-run"[^>]*data-guide="run"/)
  assert.match(idle, /aria-label="実行"/)
  assert.match(idle, /cv-dot-done/)
  const running = draw(start(D.CardState.running), true)
  assert.match(running, /class="cv-start-run cv-start-stop"/)
  assert.match(running, /aria-label="停止"/)
  assert.match(running, /class="run-gear"/)
  assert.match(draw(start(D.CardState.running), true, false), /<button[^>]*cv-start-stop[^>]*disabled=""/)
  assert.match(draw(start(D.CardState.failed), false), /cv-dot-failed/)
  assert.match(draw(start(D.CardState.cancelled), false), /cv-dot-cancelled/)
  assert.match(draw(start(), false), /class="cv-dot"/)
  // Not the root one: no guide target.
  assert.doesNotMatch(renderToStaticMarkup(<CardNodeView data={start()} start={{ stop: false, enabled: true, help: 'h' }} />), /data-guide="run"/)
}
{
  // What a child wrote for a terminal never reaches the face as raw codes,
  // even from a record the core stored before it removed them. The Mac app
  // checks the same (UILogicTests: terminalControlsNeverReachTheFace).
  const { plainText } = await import('../src/model/terminalText')
  const esc = '\u001b'
  const raw = `${esc}[31;1merror:${esc}[0m unable to download '${esc}[35;1mhttps://c.example/x.narinfo${esc}[0m': HTTP error ${esc}[35;1m502${esc}[0m`
  const old = Object.assign(new D.FailureT(), { kind: D.FailureKind.nix_failed, diagnostic: raw })
  assert.notEqual(failureText(old), diagnosticText(old))
  assert.equal(diagnosticText(old), "error: unable to download 'https://c.example/x.narinfo': HTTP error 502")
  const line = statusLine({ ...card(), state: D.CardState.failed, invocation: 1n, failure: raw, stage: stages('done', 'done', 'failed') })
  assert.equal(line.text, "validate: unable to download 'https://c.example/x.narinfo': HTTP error 502")
  assert.equal(plainText(`see ${esc}]8;;https://e.example${esc}\\the docs${esc}]8;;\u0007`), 'see the docs')
  assert.equal(plainText(`50%${esc}[2K${esc}[1G\r100%${esc}[?25h`), '50%100%')
  assert.equal(plainText(`cut${esc}`), 'cut')
  assert.equal(plainText(`\u009b1m検証 🐦\u009b0m\ttab\n`), '検証 🐦\ttab\n')
  const plain = '検証に失敗しました: キャッシュ 🐦'
  assert.equal(plainText(plain), plain)
}
{
  // Zoomed out, everything on the Card shrinks with it: no text is drawn
  // larger than the zoom (it would run over the Card and its neighbours), and
  // the port names and status line, too small to read, are left out.
  const named = { ...card('collatz_py'), inputs: [{ name: 'n' }], outputs: [{ name: 'sequence' }] }
  const near = renderToStaticMarkup(<CardNodeView data={named} zoom={0.6} />)
  assert.ok(near.includes('>sequence<') && !/visibility:hidden/.test(near), 'readable at 60 %')
  const far = renderToStaticMarkup(<CardNodeView data={named} zoom={0.2} />)
  const sizes = [...far.matchAll(/font-size:([\d.]+)px/g)].map((m) => Number(m[1]))
  assert.ok(sizes.length && Math.max(...sizes) <= 12 * 0.2 + 1e-9, `fonts at 20 %: ${sizes}`)
  assert.ok(!far.includes('>sequence<'), 'no port names at 20 %')
  assert.match(far, /cv-status-line"[^>]*visibility:hidden/)
  assert.match(far, /cv-card-stroke"[^>]*><path [^>]*stroke="none"/)
  const selected = renderToStaticMarkup(<CardNodeView data={named} zoom={0.2} selected />)
  assert.ok(selected.includes('stroke-width="0.48"'), 'the selection outline at 20 %')
}
console.log('card face: passed')
