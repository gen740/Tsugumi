// Checkpoints: the pill on the canvas, the sound search, and how the page
// presents what the core sends (a system notification, or a note in the page
// without permission). The Mac app checks the same in CheckpointTests.
import assert from 'node:assert/strict'
import { renderToStaticMarkup } from 'react-dom/server.browser'

const page = globalThis as Record<string, unknown>
page.document ??= { documentElement: { dataset: {}, style: {} }, addEventListener() {} }
page.window ??= globalThis
page.matchMedia ??= () => ({ matches: false, addEventListener() {} })
page.EventSource ??= class { addEventListener() {} close() {} }
const { CardGeometry } = await import('../src/model/canvasKit')
const { CardNodeView, checkpointMark } = await import('../src/ui/cardNode')
const { ProjectSession } = await import('../src/model/session')
const checkpoints = await import('../src/model/checkpoints')
const { checkpointWarnings } = await import('../src/ui/checkpointSettings')
const { D, R } = await import('../src/wire/rpc')
type Data = import('../src/model/canvasKit').CardNodeData

const pill = (state?: number, endedAt?: number): Data => ({
  title: '学習の終わり', kind: 'checkpoint', inputs: [{ name: 'in' }], outputs: [{ name: 'out' }],
  invocation: state === undefined ? 0n : 1n, runContinues: false, errors: [], warnings: [], state, endedAt, symbol: 'flag',
})

{
  // A round pill with one input on top and one output below, like the start
  // Card's but wired on both sides so it can sit inside a chain.
  const g = new CardGeometry(pill())
  assert.equal(g.shape, 'checkpoint')
  const r = g.outlineRect
  assert.deepEqual(g.port('in', false), { x: r.width / 2, y: 0 })
  assert.deepEqual(g.port('out', true), { x: r.width / 2, y: r.height })
  assert.equal(g.showLabels(false), false)
}
{
  // After the run reached it: its time in the accent colour. Not reached
  // because an upstream Card failed: 届かず, muted. Not run: just its name.
  const at = new Date(2026, 10, 30, 19, 42).getTime()
  const reached = renderToStaticMarkup(<CardNodeView data={pill(D.CardState.succeeded, at)} />)
  assert.match(reached, /cv-checkpoint-reached/)
  assert.match(reached, /学習の終わり<span class="cv-checkpoint-time"> · 19:42<\/span>/)
  const blocked = renderToStaticMarkup(<CardNodeView data={pill(D.CardState.blocked)} />)
  assert.match(blocked, /<span class="secondary"> · 届かず<\/span>/)
  assert.doesNotMatch(blocked, /cv-checkpoint-reached/)
  assert.equal(checkpointMark(pill()), undefined)
  assert.doesNotMatch(renderToStaticMarkup(<CardNodeView data={pill()} />), / · /)
}
{
  // The sound picker finds sounds by name among "none", the presets and the
  // sound files under the project's sounds/, at any depth. Sound files
  // elsewhere in the project are not offered.
  const files = ['sounds/bell.wav', 'sounds/alarms/deep/Gong.AIFF', 'sounds/README.md',
    'definitions/done/chime.wav', 'data/bell.csv', 'data/sounds/other.wav']
  const all = checkpoints.searchSounds('', files)
  assert.deepEqual(all.map((c) => c.value),
    ['', 'dekita', 'kirari', 'pokon', 'fuwari', 'tonton', 'sounds/alarms/deep/Gong.AIFF', 'sounds/bell.wav'])
  assert.deepEqual(checkpoints.searchSounds('bell', files).map((c) => [c.value, c.kind]), [['sounds/bell.wav', 'project']])
  assert.deepEqual(checkpoints.searchSounds('chime', files), [])
  assert.deepEqual(checkpoints.searchSounds('きら', files).map((c) => c.value), ['kirari'])
  assert.deepEqual(checkpoints.searchSounds('TON', files).map((c) => c.value), ['tonton'])
  assert.deepEqual(checkpoints.searchSounds('gong', files).map((c) => c.value), ['sounds/alarms/deep/Gong.AIFF'])
  assert.deepEqual(checkpoints.searchSounds('なし', files).map((c) => c.kind), ['none'])
  assert.equal(checkpoints.soundLabel('dekita'), 'できた')
  assert.equal(checkpoints.soundLabel(''), 'なし')
}
{
  // Presets play from the page; a file under sounds/ is read through the
  // core. A path outside sounds/ is not read.
  const played: string[] = []
  const make = (src: string) => ({ play: async () => { played.push(src) } })
  assert.equal(await checkpoints.playSound('pokon', undefined, make), true)
  const read: string[] = []
  const readFile = async (p: string) => { read.push(p); return new Uint8Array([1]) }
  assert.equal(await checkpoints.playSound('sounds/alarms/bell.wav', readFile, make), true)
  assert.equal(await checkpoints.playSound('definitions/done/bell.wav', readFile, make), false)
  assert.equal(await checkpoints.playSound('', undefined, make), false)
  assert.deepEqual(read, ['sounds/alarms/bell.wav'])
  assert.equal(played[0], 'sounds/pokon.wav')
  assert.match(played[1], /^blob:/)
}
{
  // The core's warnings in the page's words.
  assert.deepEqual(checkpointWarnings([
    { id: '1', error: false, code: D.DiagnosticCode.checkpoint_field, message: '${input.loss}: the input has no such field' },
    { id: '2', error: false, code: D.DiagnosticCode.checkpoint_sound, message: 'sounds/a.wav: no such sound in sounds/' },
    { id: '3', error: true, code: D.DiagnosticCode.invalid_graph, message: 'x' },
  ]), ['${input.loss}: 入力にこのフィールドがありません（空になります）', 'sounds/a.wav: プロジェクトの sounds/ にこの音のファイルがありません'])
}
{
  // A RunCheckpointReached event: the run keeps it for its timeline, and the
  // page is told with the project and Card names for the subtitle.
  const session = new ProjectSession('/p', 'k', 'proj')
  session.runStatus = Object.assign(new R.RunStatusT(), { runId: 'run', state: D.RunState.running })
  const heard: import('../src/model/checkpoints').CheckpointNotice[] = []
  const stop = checkpoints.onCheckpoint((n) => heard.push(n))
  const point = Object.assign(new R.CheckpointReachedT(), {
    card: Object.assign(new D.CardPathT(), { segments: ['done'] }), invocation: 2n, reachedAt: 1000n,
    title: 'loss', body: 'loss 0.25', sound: 'kirari',
  })
  const event = Object.assign(new R.RunEventT(), { runId: 'run', valueType: R.RunEventValue.RunCheckpointReached,
    value: Object.assign(new R.RunCheckpointReachedT(), { checkpoint: point }) })
  ;(session as unknown as { applyRunEvent(e: unknown): void }).applyRunEvent(event)
  stop()
  assert.equal(session.checkpoints.length, 1)
  assert.deepEqual({ ...session.checkpoints[0] }, { run: 'run', card: 'done', invocation: 2n, reachedAt: 1000, title: 'loss', body: 'loss 0.25', sound: 'kirari' })
  assert.equal(heard.length, 1)
  assert.equal(heard[0].dir, '/p')
  assert.equal(checkpoints.noticeSubtitle(heard[0]), 'proj · done')

  // With permission: a system notification, silent (the page plays the
  // sound), and its click reveals the Card. Without: a note in the page.
  const shown: { title: string; options?: NotificationOptions; onclick: (() => void) | null; closed: boolean }[] = []
  const stub = (permission: NotificationPermission) => class {
    static permission = permission
    onclick: (() => void) | null = null
    closed = false
    constructor(readonly title: string, readonly options?: NotificationOptions) { shown.push(this) }
    close() { this.closed = true }
  }
  const sounds: string[] = []
  const play = async (sound: string) => { sounds.push(sound); return true }
  let revealed = 0, inPage = 0
  page.focus ??= () => {}
  const result = checkpoints.presentCheckpoint(heard[0], () => revealed++, () => inPage++,
    stub('granted') as unknown as import('../src/model/checkpoints').NotificationApi, play)
  assert.equal(result, 'system')
  assert.equal(shown[0].title, 'loss')
  assert.equal(shown[0].options?.body, 'proj · done\nloss 0.25')
  assert.equal(shown[0].options?.silent, true)
  assert.equal(shown[0].options?.tag, 'run/done/2')
  shown[0].onclick?.()
  assert.equal(revealed, 1)
  assert.ok(shown[0].closed)
  for (const permission of ['default', 'denied'] as const)
    assert.equal(checkpoints.presentCheckpoint(heard[0], () => revealed++, () => inPage++,
      stub(permission) as unknown as import('../src/model/checkpoints').NotificationApi, play), 'page')
  assert.equal(checkpoints.presentCheckpoint(heard[0], () => revealed++, () => inPage++, undefined, play), 'page')
  assert.equal(inPage, 3)
  assert.equal(shown.length, 1)
  assert.deepEqual(sounds, ['kirari', 'kirari', 'kirari', 'kirari'])
}
