import { useState } from 'react'
import { useHostDeclarations } from './hostDeclarations'
import * as H from '../../shared/gen/tsugumi/host'
import { get, str } from '../../shared/json'
import { L } from '../i18n'
import { ProjectSession } from '../model/session'
import { hostCall } from '../wire/host'
import { s, rpcErrorText } from '../wire/rpc'
import { Button, Form, Row, Section } from './controls'
import { FolderPicker } from './sidebar'

async function setBinding(session: ProjectSession, scope: string, name: string, folder?: string) {
  const project = session.projectId
  if (!project) throw new Error(L('接続していません'))
  return session.withEnvironmentChange(() => hostCall<H.HostPathBindingsT>(
    H.RequestPayload.HostPathSetRequest,
    new H.HostPathSetRequestT(project, scope || null, name, folder ?? null, folder === undefined),
    H.ReplyPayload.HostPathBindings))
}

function BindPicker({ session, scope, name, onClose, onResult, initial }: {
  session: ProjectSession; scope: string; name: string; initial?: string
  onClose: () => void; onResult: (promise: Promise<H.HostPathBindingsT>) => void
}) {
  const declaration = session.hostDeclarations('hostPaths', scope).find(entry => str(get(entry, 'name')) === name)
  const description = str(get(declaration, 'description'))
  const message = L('ホストパス「{0}」のフォルダを選んでください。', name)
  return <FolderPicker initial={initial} message={description ? message + ' ' + description : message}
    onClose={onClose} onPick={folder => { onClose(); onResult(setBinding(session, scope, name, folder)) }} />
}

export function HostPathPrompt({ session }: { session: ProjectSession }) {
  const prompt = session.hostPathPrompt
  if (!prompt) return null
  return <BindPicker {...prompt} session={session} onClose={() => {
    session.hostPathPrompt = undefined
    session.changed()
  }} onResult={promise => {
    void promise.then(() => { session.notice = L('フォルダを割り当てました。もう一度実行してください。') },
      error => { session.notice = rpcErrorText(error) }).finally(() => session.changed())
  }} />
}

export function HostPathsSettings({ session }: { session: ProjectSession }) {
  const [picking, setPicking] = useState<string>()
  const project = session.projectId
  const { scope, scopePicker, editor, edit, rows, busy, remove, adopt, bindings } = useHostDeclarations(session, 'hostPaths', project =>
    hostCall<H.HostPathBindingsT>(H.RequestPayload.HostPathListRequest,
      new H.HostPathListRequestT(project), H.ReplyPayload.HostPathBindings))
  const binding = (n: string) => bindings?.bindings.find(b => s(b.scope) === scope && s(b.name) === n)

  return <Form>
    <Section title={L('ホストパス')} info={L('名前と用途をプロジェクトに保存します。フォルダの割り当てはこのホストに保存します。')}>
      {scopePicker}
      {rows.map(row => {
        const n = str(get(row, 'name')) ?? ''
        const text = str(get(row, 'description')) ?? ''
        const folder = binding(n)
        return <Row key={n} label={n} help={text}>
          <span className="caption secondary selectable">{folder ? s(folder.path) : L('未割り当て')}</span>
          <Button small disabled={!session.isEditable || busy} onClick={() => edit(n, text)}>{L('編集')}</Button>
          <Button small disabled={!project || !session.isEditable || busy} onClick={() => setPicking(n)}>{L('フォルダを選ぶ…')}</Button>
          {folder && <Button small disabled={!session.isEditable || busy} onClick={() => adopt(setBinding(session, scope, n))}>{L('割り当てを解除')}</Button>}
          <Button small kind="destructive" disabled={!session.isEditable || busy} onClick={() => remove(n)}>{L('削除')}</Button>
        </Row>
      })}
    </Section>
    {editor}
    {picking && <BindPicker session={session} scope={scope} name={picking} initial={s(binding(picking)?.path) || undefined}
      onClose={() => setPicking(undefined)} onResult={adopt} />}
  </Form>
}
