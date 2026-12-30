// Project-scoped MCP activity, requests and approvals. Approvals stay visible
// even with the panel closed.
import { useEffect, useState } from 'react'
import { L } from '../i18n'
import { guide } from '../model/guide'
import { permissionCatalog, defaultPermissionSelection, operationSummary, parseOperationApproval, parsePermission, permissionInfo } from '../model/permissions'
import type { ProjectSession } from '../model/session'
import type { Handoff, McpActivity, ToolCall } from '../model/toolCall'
import type { Workspace } from '../model/workspace'
import { Button, copyText, Sheet } from './controls'
import { Icon } from './icons'
import { useObserve } from './useObserve'

const states: Record<ToolCall['state'], string> = {
  running: L('実行中'), completed: L('完了'), failed: L('失敗'), unknown: L('不明'),
}

function HandoffPreview({ request, session, dismiss }: { request: Handoff; session: ProjectSession; dismiss: () => void }) {
  useObserve(request, session)
  const [copied, setCopied] = useState(false)
  const [copyError, setCopyError] = useState('')
  useEffect(() => { setCopied(false); setCopyError('') }, [request])
  const copy = async () => {
    const ok = await copyText(request.prompt).catch(() => false)
    setCopied(ok)
    setCopyError(ok ? '' : L('依頼文を選択して手動でコピーしてください。'))
  }
  return <section className="mcp-request col gap8">
    <div className="row center gap6">
      <b className="flex1">{request.kind === 'draft' ? L('Draft の実装依頼') : L('コメントへの対応依頼')}</b>
      <Button kind="borderless" small iconOnly icon="xmark" help={L('閉じる')} onClick={dismiss} />
    </div>
    <p className="callout">{L('依頼文をコピーして MCP クライアントに貼り付けてください。依頼を受け取るクライアントが待機中なら、MCP に登録することもできます。')}</p>
    <textarea className="field mono" readOnly rows={8} aria-label={L('依頼文')} value={request.prompt} onFocus={e => e.target.select()} />
    <div className="row gap6 wrap">
      <Button kind="prominent" onClick={() => void copy()}>{copied ? L('コピーしました') : L('依頼文をコピー')}</Button>
      <Button disabled={!request.canSubmit} onClick={() => void request.submit()}>{request.submitted ? L('登録済み') : L('MCP に登録')}</Button>
    </div>
    {request.submitted && <span className="caption secondary" role="status">{L('MCP に登録しました。クライアントが依頼を受け取ると、ここで作業を確認できます。')}</span>}
    {(request.error || copyError) && <span className="error selectable" role="alert">{request.error || copyError}</span>}
  </section>
}

export function McpPanel({ workspace, session, activity }: { workspace: Workspace; session: ProjectSession; activity: McpActivity }) {
  useObserve(workspace, activity)
  return <section className="mcp-panel">
    <div className="mcp-header row center gap6">
      <b className="flex1">{L('MCP のアクティビティ')}</b>
      <Button small kind="borderless" iconOnly icon="xmark" help={L('閉じる')} onClick={() => workspace.set('showMcpActivity', false)} />
    </div>
    <div className="mcp-body">
      {workspace.handoff && <HandoffPreview request={workspace.handoff} session={session} dismiss={() => workspace.set('handoff', undefined)} />}
      {(activity.activityError || activity.decisionError) && <div className="error selectable" role="alert">
        {activity.decisionError || activity.activityError} <Button small onClick={() => activity.retry()}>{L('再試行')}</Button>
      </div>}
      {!activity.calls.length && <p className="secondary callout">{L('このプロジェクトでの MCP の操作はまだありません。')}</p>}
      {activity.calls.map(call => <details key={call.id} className="mcp-call">
        <summary>
          <span className={call.state === 'failed' ? 'error' : 'secondary'}>{states[call.state]}</span>{' '}
          <b>{call.name}</b>{call.card && <code> {call.card}</code>}
        </summary>
        <div className="caption mono secondary selectable">{call.id}</div>
        {call.input && <pre className="value-box mono selectable">{call.input}</pre>}
      </details>)}
    </div>
  </section>
}

export function PermissionHost({ activity, session }: { activity: McpActivity; session: ProjectSession }) {
  useObserve(activity, session)
  const running = activity.running
  useEffect(() => {
    guide.work = running?.card ? { card: running.card, line: running.name } : undefined
    guide.changed()
    return () => { guide.work = undefined; guide.changed() }
  }, [running])
  const p = activity.decision
  if (!p || session.reloadApproval || session.projectTrust === 0) return null
  return <PermissionPrompt key={p.id} asked={p.asked} callId={p.call_id} busy={!!activity.answering} error={activity.answerError}
    onAnswer={allow => void activity.answer(p.id, allow)} />
}

/** Presents a decision the core waits for, or a reload's widenings.
 *  Only reload supports partial permission grants. */
export function PermissionPrompt({ asked, callId, reload = false, busy, error, onAnswer }: { asked: string[]; callId?: string; reload?: boolean; busy?: boolean; error?: string; onAnswer: (allow: boolean, selected?: string[]) => void }) {
  const [selected, setSelected] = useState(() => defaultPermissionSelection(asked))
  useEffect(() => {
    if (!reload) return
    const key = (e: KeyboardEvent) => {
      // A button with the focus answers for itself.
      if (e.key !== 'Enter' || e.isComposing || (e.target as HTMLElement | null)?.tagName === 'BUTTON') return
      e.preventDefault()
      onAnswer(true, selected)
    }
    window.addEventListener('keydown', key, true)
    return () => window.removeEventListener('keydown', key, true)
  }, [reload, onAnswer, selected])
  const operation = parseOperationApproval(asked)
  return (
    <Sheet width={460} onClose={() => { if (!busy) onAnswer(false) }} backdropCloses={false}>
      <div className="sheet-body permission-prompt">
        <div className="title2"><Icon name="hand.raised" /> {reload ? L('外部の変更が Card の権限を広げます') : operation ? L('{0} がこの操作の承認を求めています', 'MCP') : L('{0} が Card の権限を広げようとしています', 'MCP')}</div>
        <p className="secondary">{reload ? L('表示された権限を許可して、外部の変更を読み込みますか？') : operation ? L('表示された対象への、この操作だけを承認します。次の操作には再び承認が必要です。拒否すると何も変更しません。') : L('許可すると、この保存が行われます。許可しなければ何も保存されません。')}</p>
        {callId && !operation && <p className="caption secondary mono">{callId}</p>}
        <PermissionRequests asked={asked} callId={callId} selected={selected} onSelect={(request, on) => setSelected(on ? [...selected, request] : selected.filter(r => r !== request))} />
        {error && <span className="error selectable" role="alert">{error}</span>}
        <div className="row end gap8">
          <Button disabled={busy} onClick={() => onAnswer(false)}>{L('許可しない')}</Button>
          <Button kind="prominent" disabled={busy || !reload && (!asked.length || selected.length !== asked.length)} onClick={() => onAnswer(true, selected)}>{L('許可する')}</Button>
        </div>
      </div>
    </Sheet>
  )
}

/** The exact widenings listed before approval, shared by reload and Agent saves. */
export function PermissionRequests({ asked, callId, selected, onSelect }: { asked: string[]; callId?: string; selected?: string[]; onSelect?: (request: string, on: boolean) => void }) {
  useObserve(permissionCatalog)
  useEffect(() => { void permissionCatalog.load() }, [])
  const requests = asked.map(parsePermission).filter(r => r !== undefined)
  const operation = parseOperationApproval(asked)
  return (
        <ul className="permission-list">
          {operation && <li className="operation-approval" style={{ display: 'block' }}>
            {operationSummary(operation).map((line, i) => <div key={i} className="selectable">{line}</div>)}
            <details>
              <summary className="caption secondary">{L('詳細')}</summary>
              <pre className="caption mono selectable" style={{ whiteSpace: 'pre-wrap', overflowWrap: 'anywhere', maxHeight: 300, overflow: 'auto' }}>{(callId ? callId + '\n' : '') + operation.detail}</pre>
            </details>
          </li>}
          {requests.map((r) => (
            <li key={r.raw}>
              {onSelect && <input type="checkbox" aria-label={`${r.card}: ${permissionInfo(r.kind).label}`} checked={selected?.includes(r.raw) ?? false}
                onChange={e => onSelect(r.raw, e.target.checked)} />}
              <Icon name={permissionInfo(r.kind).icon} />
              <div>
                <div>{r.card}: {permissionInfo(r.kind).label}</div>
                {r.folder && <code className="secondary">{r.folder}</code>}
              </div>
            </li>
          ))}
        </ul>
  )
}
