// The browser projects the scripted guide's state and forwards the person's choices.
import { GuideInputKind } from '../shared/gen/tsugumi/host'
import { ActionKind } from '../shared/gen/tsugumi/guide-script'
import assert from 'node:assert/strict'
const page = globalThis as Record<string, unknown>
page.document ??= { documentElement: { dataset: {}, style: {} }, addEventListener() {} }
page.window ??= globalThis
page.matchMedia ??= () => ({ matches: false, addEventListener() {} })
page.EventSource ??= class { addEventListener() {} close() {} }
const { GuideController } = await import('../src/model/guide')
const calls: { url: string; body: any }[] = []
const realFetch = globalThis.fetch
const tour = { demo: 'report', title: 'Report', path: '/copy', started: true }
let unavailable = false
globalThis.fetch = async (url, init) => {
  const body = JSON.parse(String(init?.body ?? '{}'))
  calls.push({ url: String(url), body })
  if (unavailable) throw new Error('Host restarting')
  const project = body.event?.project
  return Response.json({ revision: calls.length, answerRevision: calls.length, setupDone: true, demoAnswered: true,
    step: 'server-step', text: 'Server reply', say: 'Server bubble', present: true, tour, project,
    ...(project ? { highlight: 'card:group/task', open: 'logs', actions: [{ kind: ActionKind.open_card, label: 'Inspect', card: 'group/task' }] } : {}) })
}
try {
  const guide = new GuideController()
  await guide.refresh()
  assert.equal(guide.tour?.path, '/copy')
  assert.equal(guide.bubble?.text, 'Server reply')
  assert.deepEqual(guide.bubble?.choices, [])
  assert.deepEqual(guide.bubble?.actions, [])
  await guide.answerInterest('  Astronomy  ')
  assert.deepEqual(calls.at(-1)?.body.event, { kind: GuideInputKind.interest, text: 'Astronomy' })
  const session = { dir: '/copy', scopeName: () => 'Report', connected: true, runActive: false }
  guide.setContext(session as any)
  assert.equal(guide.bubble, undefined)
  await guide.choose('$demo')
  assert.deepEqual(calls.at(-1)?.body.event, {
    kind: GuideInputKind.message, text: '$demo', expected_step: 'server-step', project: '/copy', title: 'Report', connected: true, active: false,
  })
  assert.deepEqual(guide.scopeRequest, ['group'])
  assert.equal(guide.openRequest, 'logs')
  assert.equal(guide.bubble?.actions[0].kind, 'open_card')
  guide.observe(session as any)
  guide.observe(session as any)
  await guide.refresh()
  assert.equal(calls.filter(c => c.body.event?.kind === GuideInputKind.observe).length, 1)
  assert.equal(guide.resumeTour(), '/copy')
  guide.observe(session as any)
  await guide.refresh()
  assert.equal(calls.at(-2)?.body.event.kind, GuideInputKind.resume)
  assert.ok(calls.every(c => ['/api/guide/get', '/api/guide/advance'].includes(c.url)))
  unavailable = true
  await guide.refresh()
  assert.ok(guide.status)
  unavailable = false
  await guide.refresh()
  assert.equal(guide.status, undefined)
} finally { globalThis.fetch = realFetch }
