// Stopping an answer and sending at once: the stopped answer's end comes after
// the next one began, and that one is not shown as stopped.
import { FailureCode } from '../shared/gen/tsugumi/service/failure-code'
import assert from 'node:assert/strict'
import { ChatRowKind, ChatRowState, EventKind, Role } from '../shared/gen/tsugumi/agent'

// The session's module reads the page when it loads, and listens to the server.
const page = globalThis as Record<string, unknown>
page.document = { documentElement: { dataset: {}, style: {} }, addEventListener() {} }
page.window = globalThis
page.matchMedia = () => ({ matches: false, addEventListener() {} })
page.EventSource = class { addEventListener() {} close() {} }
const { ChatController } = await import('../src/model/chat')

const chat = () => {
  const c = Object.create(ChatController.prototype) as any
  Object.assign(c, { items: [], notes: [], choices: [], offered: [], busy: false, canContinue: false, stopping: false, turn: 0, transition: Promise.resolve(), session: { dir: '/p' }, currentId: 's', displayedId: 's', reload: 0, contentRevision: 0, writers: new Map(), team: { endAll() {} } })
  c.changed = () => {}
  c.refreshAfterTurn = () => {}
  return c
}

// The context limit: while compacting the chat says so, and a conversation that
// cannot fit says what to do; the next answer has none of it left.
{
  const c = chat()
  c.begin()
  c.handle({ kind: EventKind.compacting })
  assert.ok(c.status)
  c.reloadCurrent = () => {}
  c.handle({ kind: EventKind.compacted })
  assert.equal(c.status, undefined)
  c.handle({ kind: EventKind.error, code: FailureCode.context_full, message: 'Context is full' })
  assert.equal(c.busy, false)
  assert.equal(c.contextFull, true)
  assert.ok(c.status)
  c.begin()
  assert.equal(c.contextFull, false)
  assert.equal(c.status, undefined)
  c.handle({ kind: EventKind.compacting })
  c.handle({ kind: EventKind.finished })
  assert.equal(c.status, undefined)
}
const cancelled = { kind: EventKind.cancelled }

// The next answer began first.
let c = chat()
c.begin()
c.cancel()
c.begin()
c.handle(cancelled)
assert.equal(c.busy, true)
assert.equal(c.status, undefined)
c.handle({ kind: EventKind.finished })
assert.equal(c.busy, false)
assert.equal(c.status, undefined)

// Stopped with nothing after it: it says so.
c = chat()
c.begin()
c.cancel()
c.handle(cancelled)
assert.equal(c.busy, false)
assert.ok(c.status)

// Its end came before the next answer: that one can be stopped too.
const stopped = c.status
c.begin()
assert.equal(c.status, undefined)
c.cancel()
c.handle(cancelled)
assert.equal(c.busy, false)
assert.equal(c.status, stopped)

// An answer stopped elsewhere (another window) still ends here.
c = chat()
c.begin()
c.handle(cancelled)
assert.equal(c.busy, false)
assert.equal(c.status, stopped)

const clock = Date.now
const now = 100
Date.now = () => now * 1000
try {
  // Only source-saving tool arguments belong on the canvas. A successful save
  // changes the label; a rejected or failed save removes the unsaved preview.
  {
    const c = chat()
    const delta = JSON.stringify({ changes: [{ value: { path: 'definitions/a/main.py', patches: [{ text: 'print(42)' }] } }] })
    c.noteWriting('', { kind: EventKind.toolInput, name: 'project_file_read', index: 0, delta })
    assert.equal(c.writers.size, 0)
    c.noteWriting('', { kind: EventKind.toolInput, name: 'project_save', index: 1, delta })
    const writer = c.writers.get('')
    assert.equal(writer.at(now)?.saved, false)
    assert.equal(writer.at(now)?.patch, true)
    c.noteWriting('', { kind: EventKind.toolFinished, name: 'project_save', ok: true })
    assert.equal(writer.at(now)?.saved, true)
    c.noteWriting('', { kind: EventKind.toolInput, name: 'project_save', index: 2, delta })
    c.noteWriting('', { kind: EventKind.toolFinished, name: 'project_save', ok: false })
    assert.equal(writer.at(now), undefined)
  }

  // An answer stopped while a file still arrives leaves no unsaved text on the canvas.
  {
    const c = chat()
    c.begin()
    c.handle({ kind: EventKind.toolInput, name: 'project_save', index: 0, delta: '{"changes":[{"value":{"path":"definitions/a/main.py","bytes":"half' })
    const writer = c.writers.get('')
    assert.equal(writer.at(now)?.text, 'half')
    c.cancel()
    c.handle(cancelled)
    assert.ok(c.status)
    assert.equal(writer.at(now), undefined)
  }

  // A save that waits for an approval is never shown as saved; a refusal takes it away.
  {
    const c = chat()
    const delta = JSON.stringify({ changes: [{ value: { path: 'definitions/a/main.py', bytes: 'print(42)' } }] })
    c.begin()
    c.handle({ kind: EventKind.toolInput, name: 'project_save', index: 0, delta })
    c.handle({ kind: EventKind.decision, id: 'p1', asked: 'save', from: '' })
    const writer = c.writers.get('')
    assert.equal(writer.at(now)?.saved, false)
    assert.equal(writer.at(now + 60), undefined, 'preview expires while the approval is pending')
    c.handle({ kind: EventKind.decisionAnswered, id: 'p1' })
    c.noteWriting('', { kind: EventKind.toolFinished, name: 'project_save', ok: false })
    assert.equal(writer.at(now), undefined)
  }

  // A helper writing the same file as the Agent has a panel of its own, and its
  // failure takes only that one away.
  {
    const c = chat()
    const delta = (text: string) => `{"changes":[{"value":{"path":"definitions/a/main.py","bytes":"${text}`
    c.begin()
    c.handle({ kind: EventKind.toolInput, name: 'project_save', index: 0, delta: delta('lead') })
    c.handle({ kind: EventKind.helper, name: 'helper-1', event: { kind: EventKind.toolInput, name: 'project_save', index: 0, delta: delta('helper') } })
    assert.equal(c.writers.size, 2)
    assert.equal(c.writers.get('').at(now)?.text, 'lead')
    assert.equal(c.writers.get('helper-1').at(now)?.text, 'helper')
    c.noteWriting('helper-1', { kind: EventKind.toolFinished, name: 'project_save', ok: false })
    assert.equal(c.writers.get('helper-1').at(now), undefined)
    assert.equal(c.writers.get('').at(now)?.text, 'lead')
  }
} finally { Date.now = clock }

console.log('chat stopped behavior: passed')

// The UI consumes the host's already matched results without reinterpreting IDs.
const row = (id: string, role: Role, text: string) => ({ id, kind: ChatRowKind.text, role, text })
const tool = (id: string, args: string, result: string, state: ChatRowState) => ({ id, kind: ChatRowKind.tool, name: 'project_save', arguments: args, result, state })
{
  const c = chat()
  c.handle({ kind: 'presentation', count: 2, reset: true, seq: 1n, rows: [tool('a', 'A', 'A rejected', ChatRowState.failed), tool('b', 'B', 'B saved', ChatRowState.completed)].map((row, index) => ({ row, index })) })
  assert.deepEqual(c.items.map((i: any) => i.tool.ok), [false, true])
  assert.ok(c.items[0].text.includes('A rejected'))
  assert.ok(c.items[1].text.includes('B saved'))
}

{
  const beforeFetch = globalThis.fetch
  const answers: any[] = []
  globalThis.fetch = async (_url, init) => { answers.push(JSON.parse(String(init?.body))); return { ok: true, json: async () => ({}) } as Response }
  const c = chat()
  c.handle({ kind: EventKind.decision, id: 'first', asked: ['first'] })
  c.handle({ kind: EventKind.decision, id: 'second', asked: ['second'] })
  c.handle({ kind: EventKind.decision, id: 'second', asked: ['second'] })
  assert.equal(c.permission.id, 'first')
  c.answerPermission(true)
  assert.equal(c.permission.id, 'second')
  c.answerPermission(true, 'first')
  assert.equal(c.permission.id, 'second', 'a stale view cannot answer the next request')
  c.handle({ kind: EventKind.decisionAnswered, id: 'first' })
  assert.equal(c.permission.id, 'second')
  c.answerPermission(false)
  assert.equal(c.permission, undefined)
  assert.deepEqual(answers, [{ id: 'first', allow: true }, { id: 'second', allow: false }])
  globalThis.fetch = beforeFetch
}
console.log('tool result identity and queued approvals: passed')

// A final snapshot can replace optimistic rows before or after the send's
// acknowledgement. Preparation belongs to model input, never the user's row.
for (const acknowledgeFirst of [false, true]) {
  const beforeFetch = globalThis.fetch
  let sent: any
  const sentRequest = Promise.withResolvers<void>()
  let acknowledge!: () => void
  const accepted = new Promise<void>(resolve => { acknowledge = resolve })
  globalThis.fetch = (async (url, init) => {
    if (url === '/api/chat/send') {
      sent = JSON.parse(String(init?.body))
      sentRequest.resolve()
      await accepted
      return { ok: true, json: async () => ({}) } as Response
    }
    if (url === '/api/chat/sessions') return { ok: true, json: async () => [] } as Response
    return { ok: true, json: async () => ({ conversation: {
      id: 's', rows: [row('user-0', Role.user, 'hello interrupted'), tool('pending', '{}', 'The tool was not replayed', ChatRowState.failed), row('user-1', Role.user, sent.display), row('answer', Role.assistant, 'Finished')],
      archive: [], usage: {}, messages: [
        { role: Role.user, content: [{ type: 'text', text: 'hello interrupted' }] },
        { role: Role.assistant, content: [{ type: 'tool_use', id: 'pending', name: 'project_inspect', input: '{}' }] },
        { role: Role.user, content: [{ type: 'tool_result', tool_use_id: 'pending', content: 'The tool was not replayed', is_error: true }] },
        { role: Role.user, display: sent.display, content: [{ type: 'text', text: 'hello instead\n[Selected Card IDs; read their content only through authorized tools]\n[Selected display IDs]' }] },
        { role: Role.assistant, content: [{ type: 'text', text: 'Finished' }] },
      ],
    }, busy: false, provider: {} }) } as Response
  }) as typeof fetch
  try {
    const c = chat()
    delete c.refreshAfterTurn
    Object.assign(c, { available: true, references: [], skills: [], folderResources: new Map() })
    let refresh: Promise<unknown>
    const reread = c.reread.bind(c)
    c.reread = (id: string) => (refresh = reread(id))
    c.send('hello instead')
    await sentRequest.promise
    assert.equal(c.items.at(-1).text, 'hello instead')
    if (acknowledgeFirst) { acknowledge(); await c.transition }
    c.handle({ kind: EventKind.text, text: 'Finished' })
    c.handle({ kind: EventKind.finished })
    await refresh!
    assert.equal(c.busy, false)
    assert.deepEqual(c.items.filter((i: any) => i.role === 'user').map((i: any) => i.text), ['hello interrupted', 'hello instead'])
    assert.equal(c.items[1].tool.ok, false)
    if (!acknowledgeFirst) acknowledge()
    await c.transition
    assert.equal(c.items.at(-2).text, 'hello instead')
  } finally { globalThis.fetch = beforeFetch }
}
console.log('optimistic user display survives the completed snapshot in either acknowledgement order: passed')
