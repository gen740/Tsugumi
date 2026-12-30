import assert from 'node:assert/strict'
import { cardRequest } from '../shared/agentShared'
import { Workspace } from '../src/model/workspace'
import type { ProjectSession } from '../src/model/session'

const dir = '/trials/a "copy"'
const scope = ['outer', 'inner']
const cards = ['outer/inner/prepare', 'outer/inner/render']
for (const kind of ['draft', 'comments'] as const) {
  const text = cardRequest(dir, kind, scope, cards)
  for (const target of ['tsugumi_open', JSON.stringify(dir), 'outer/inner', ...cards]) assert.ok(text.includes(target))
  assert.ok(text.endsWith('- outer/inner/prepare\n- outer/inner/render'))
}
assert.match(cardRequest(dir, 'draft', [], ['prepare']), /root workflow/)
assert.match(cardRequest(dir, 'comments', [], ['prepare']), /Skip findings/)

const session = { dir, projectId: 'project', connected: true, dirty: false, runActive: false }
const workspace = new Workspace()
workspace.session = session as ProjectSession
const realFetch = globalThis.fetch
const calls: unknown[] = []
let accepted = false
globalThis.fetch = async (path, init) => {
  calls.push([String(path), JSON.parse(String(init?.body))])
  return Response.json({ accepted })
}
try {
  workspace.previewRequest('draft', scope, cards)
  assert.equal(workspace.showMcpActivity, true)
  const draft = workspace.handoff!
  assert.equal(draft.prompt, cardRequest(dir, 'draft', scope, cards))
  assert.deepEqual(calls, [], 'Preparing text for the clipboard sends nothing')
  session.dirty = true
  await draft.submit()
  session.dirty = false
  session.runActive = true
  await draft.submit()
  assert.deepEqual(calls, [])
  session.runActive = false
  await draft.submit()
  assert.ok(draft.error)
  assert.ok(draft.canSubmit)
  accepted = true
  await Promise.all([draft.submit(), draft.submit()])
  await draft.submit()
  assert.equal(draft.submitted, true)
  assert.equal(draft.canSubmit, false)
  assert.equal(draft.error, undefined)
  workspace.previewRequest('comments', scope, [cards[1]])
  await workspace.handoff!.submit()
  const expected = (kind: string, cards: string[]) => ['/api/mcp/handoff', { project_id: 'project', kind, cards }]
  assert.deepEqual(calls, [expected('draft', cards), expected('draft', cards), expected('comments', [cards[1]])])
  workspace.close()
  assert.equal(workspace.handoff, undefined)
  assert.equal(workspace.showMcpActivity, false)
} finally { globalThis.fetch = realFetch }
