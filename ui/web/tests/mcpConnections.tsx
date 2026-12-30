import assert from 'node:assert/strict'
import { act, create } from 'react-test-renderer'
import * as H from '../shared/gen/tsugumi/host'
import { McpConnectionRow } from '../src/ui/mcpConnections'

const row = new H.McpConnectionT('grant', 'client', '', 'abcd1234', true)
const actions: H.McpAction[] = []
const render = () => create(<McpConnectionRow row={row} act={(id, action) => {
  assert.equal(id, 'grant')
  actions.push(action)
}} />)
const click = { stopPropagation() {} }
const pending = render()
assert.match(JSON.stringify(pending.toJSON()), /abcd1234/)
for (const button of pending.root.findAllByType('button')) button.props.onClick(click)
row.pending = false
const connected = render()
assert.doesNotMatch(JSON.stringify(connected.toJSON()), /abcd1234/)
connected.root.findByType('button').props.onClick(click)
assert.deepEqual(actions, [H.McpAction.Approve, H.McpAction.Refuse, H.McpAction.Revoke])

// An approval says what will happen; the request as sent stays in a closed fold.
const { PermissionRequests } = await import('../src/ui/toolCall')
const { operationSummary, parseOperationApproval } = await import('../src/model/permissions')
const sources = 'operation_approval\nproject_edit\n' + JSON.stringify({
  project: 'p', arguments_digest: 'DIGEST', permissions: ['nix_source heasoft github:gen740/heasoft', 'nix_source nixpkgs github:NixOS/nixpkgs/abc123'] })
const approval = parseOperationApproval([sources])!
assert.equal(approval.name, 'project_edit')
const lines = operationSummary(approval)
assert.equal(lines.length, 1)
assert.ok(lines[0].includes('heasoft (github:gen740/heasoft), nixpkgs (github:NixOS/nixpkgs/abc123)'), lines[0])
assert.ok(!lines[0].includes('DIGEST'))
let sheet!: ReturnType<typeof create>
act(() => { sheet = create(<PermissionRequests asked={[sources]} callId="call-1" />) })
const fold = sheet.root.findByType('details')
assert.equal(fold.props.open, undefined)
assert.ok(fold.findByType('pre').children.join('').includes('"arguments_digest": "DIGEST"'))
assert.ok(fold.findByType('pre').children.join('').startsWith('call-1\n'))
assert.ok(sheet.root.findAll(n => n.type === 'div' && n.children.join('').includes('heasoft (github:gen740/heasoft)')).length > 0)
act(() => { sheet.unmount() })

// Copying the preview and making a request are separate actions.
{
  const { McpPanel } = await import('../src/ui/toolCall')
  const { McpActivity } = await import('../src/model/toolCall')
  const { Workspace } = await import('../src/model/workspace')
  const { Observable } = await import('../src/model/observable')
  const { L } = await import('../src/i18n')
  const workspace = new Workspace()
  const session = Object.assign(new Observable(), { dir: '/project', projectId: 'p', connected: true }) as import('../src/model/session').ProjectSession
  workspace.session = session
  workspace.previewRequest('draft', ['outer'], ['outer/prepare'])
  const activity = new McpActivity()
  const clipboard = Object.getOwnPropertyDescriptor(navigator, 'clipboard')
  const copied: string[] = []
  Object.defineProperty(navigator, 'clipboard', { configurable: true, value: { writeText: async (s: string) => { copied.push(s) } } })
  const realFetch = globalThis.fetch
  const sent: unknown[] = []
  globalThis.fetch = async (path, init) => {
    sent.push([path, JSON.parse(String(init?.body))])
    return Response.json({ accepted: true })
  }
  let view!: ReturnType<typeof create>
  try {
    act(() => { view = create(<McpPanel workspace={workspace} session={session} activity={activity} />) })
    const preview = view.root.findByType('textarea')
    assert.equal(preview.props.readOnly, true)
    assert.match(preview.props.value, /outer\/prepare/)
    const button = (text: string) => view.root.findAllByType('button')
      .find(b => b.findAllByType('span').some(span => span.children.join('') === text))!
    act(() => { button(L('依頼文をコピー')).props.onClick(click) })
    await new Promise(resolve => setImmediate(resolve))
    assert.deepEqual(copied, [preview.props.value])
    assert.deepEqual(sent, [])
    act(() => { button(L('MCP に登録')).props.onClick(click) })
    await new Promise(resolve => setImmediate(resolve))
    assert.deepEqual(sent, [['/api/mcp/handoff', { project_id: 'p', kind: 'draft', cards: ['outer/prepare'] }]])
    assert.ok(button(L('登録済み')).props.disabled)
  } finally {
    act(() => { view.unmount() })
    globalThis.fetch = realFetch
    if (clipboard) Object.defineProperty(navigator, 'clipboard', clipboard)
    else Reflect.deleteProperty(navigator, 'clipboard')
  }
}
