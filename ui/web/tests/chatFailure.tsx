import assert from 'node:assert/strict'
import { ChatRowKind, ChatRowState, Role } from '../shared/gen/tsugumi/agent'
import { act, create } from 'react-test-renderer'
import { renderToStaticMarkup } from 'react-dom/server.browser'
import type { ChatRow } from '../shared/chatPresentation'
import type { ProjectSession } from '../src/model/session'
import { L, language } from '../src/i18n'

const page = globalThis as Record<string, unknown>
page.document ??= { documentElement: { dataset: {}, style: {} }, addEventListener() {} }
page.window ??= globalThis
page.matchMedia ??= () => ({ matches: false, addEventListener() {} })
page.EventSource ??= class { addEventListener() {} close() {} }
const { StructuredRow } = await import('../src/ui/chat')

// The host supplies the wording; the clients choose a language and keep the
// original receipt behind the details control, including in a folded step.
const raw = JSON.stringify({ reply: 'Failure', value: { kind: 'not_found', args: [{ key: 'path', value: 'definitions/share/_outputs.fbs' }], diagnostic: 'RAW_DIAGNOSTIC' } })
const failure: ChatRow = {
  id: 'call', kind: ChatRowKind.tool, role: Role.none, text: '', name: 'project_file_read',
  arguments: '{"path":"definitions/share/_outputs.fbs"}', result: raw, state: ChatRowState.failed, archived: false,
  summaryJa: 'HOST_SUMMARY_JA', summaryEn: 'HOST_SUMMARY_EN',
  instruction: '', failed: 0, recovered: 0, links: [], children: [],
}
const step: ChatRow = { ...failure, id: 'step', kind: ChatRowKind.step, name: '', arguments: '', result: '', failed: 1, children: [failure] }
const session = { displayPath: (p: string[]) => p.join('/') } as ProjectSession
const summary = language() === 'en' ? failure.summaryEn : failure.summaryJa
const html = renderToStaticMarkup(<StructuredRow row={step} session={session} />)
assert.ok(html.includes(summary))
// The folded row names the error itself; the JSON stays folded.
assert.ok(html.includes('RAW_DIAGNOSTIC'))
assert.ok(!html.includes('&quot;reply&quot;'))

let tree!: ReturnType<typeof create>
act(() => { tree = create(<StructuredRow row={step} session={session} />) })
assert.equal(tree.root.findAllByType('pre').length, 0)
assert.equal(tree.root.findByType('details').props.open, undefined)
act(() => { tree.root.findByType('button').props.onClick({ stopPropagation() {} }) })
const text = (n: any): string => typeof n === 'string' ? n : (n.children ?? []).map(text).join('')
// The arguments and the error are laid out to read, the error in full.
assert.equal(text(tree.root.findByProps({ className: 'tool-call-code tool-call-error' })), 'RAW_DIAGNOSTIC')
assert.ok(text(tree.root).includes('definitions/share/_outputs.fbs'))
assert.ok(!text(tree.root).includes('"reply"'))
// The JSON as sent is one click away.
act(() => { tree.root.findAll(n => n.type === 'button' && text(n) === L('JSON を表示'))[0].props.onClick() })
const asSent = tree.root.findAllByProps({ className: 'tool-call-code' }).map(text).join('\n')
assert.ok(asSent.includes('"diagnostic": "RAW_DIAGNOSTIC"'))
assert.ok(asSent.includes('"path": "definitions/share/_outputs.fbs"'))
act(() => { tree.unmount() })

// An approval says what will happen; the request as sent stays in a closed fold.
const { PermissionRequests } = await import('../src/ui/chat')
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
// A shell call reads as a terminal: the command, stdout, stderr, how it
// ended and where the full output is; the result's bookkeeping stays hidden.
const shellRow: ChatRow = {
  ...failure, id: 'shell', name: 'project_shell', state: ChatRowState.completed, summaryJa: '', summaryEn: '',
  arguments: JSON.stringify({ command: 'cd scratch; nix eval .#x\necho done', timeout_ms: 30000 }),
  result: JSON.stringify({ reply: 'ProjectShellResult', value: {
    stdout_bytes: 'OUT_TEXT\n', stderr_bytes: 'evaluating\nerror:\n  error: attribute x missing\n', exit_code: 1, signal: 0,
    cancelled: false, timed_out: false, stdout_truncated: true, stderr_truncated: false,
    output_prefix: 'p', full_output_path: '/project/out/0a', changed_files: [] } }),
}
const shellHTML = renderToStaticMarkup(<StructuredRow row={shellRow} session={session} />)
assert.ok(shellHTML.includes('cd scratch; nix eval .#x …'), shellHTML)
assert.ok(shellHTML.includes(L('終了コード {0}', 1)))
assert.ok(shellHTML.includes('error: attribute x missing'))
let shell!: ReturnType<typeof create>
act(() => { shell = create(<StructuredRow row={shellRow} session={session} />) })
act(() => { shell.root.findByType('button').props.onClick({ stopPropagation() {} }) })
const shown = text(shell.root)
for (const part of ['cd scratch; nix eval .#x\necho done', 'OUT_TEXT', 'stderr', '/project/out/0a.stdout'])
  assert.ok(shown.includes(part), part)
for (const hidden of ['timeout_ms', 'stdout_truncated', 'output_prefix', 'signal', 'changed_files', '0a.stderr'])
  assert.ok(!shown.includes(hidden), hidden)
act(() => { shell.unmount() })
console.log('chat failure presentation: passed')
