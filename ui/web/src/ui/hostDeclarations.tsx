import { useEffect, useState } from 'react'
import { obj } from '../../shared/json'
import { L } from '../i18n'
import { validName } from '../model/names'
import { Button, Row, Section, Select, TextField } from './controls'
import type { ProjectSession } from '../model/session'
import { rpcErrorText } from '../wire/rpc'

export type Kind = 'serial' | 'usb'
export const kindLabel = (kind: Kind) => kind === 'usb' ? 'USB' : L('シリアル')

// Project declarations are editable together with the document. Bindings
// come from this host and refresh independently when a session reconnects.
export function useHostDeclarations<T>(
  session: ProjectSession, field: 'hostPaths' | 'devices',
  load: (project: string) => Promise<T>,
) {
  const [scope, setScope] = useState('')
  const [name, setName] = useState('')
  const [description, setDescription] = useState('')
  const [kind, setKind] = useState<Kind>('serial')
  const [bindings, setBindings] = useState<T>()
  const [problem, setProblem] = useState<string>()
  const [busy, setBusy] = useState(false)
  const project = session.projectId
  useEffect(() => {
    setProblem(undefined)
    setBindings(undefined)
    if (!project || !session.connected) return
    let current = true
    void load(project).then(
      result => { if (current) setBindings(result) },
      error => { if (current) setProblem(rpcErrorText(error)) })
    return () => { current = false }
  }, [project, session.connected])

  const perform = async (action: Promise<unknown>) => {
    setBusy(true)
    setProblem(undefined)
    try { await action }
    catch (error) { setProblem(rpcErrorText(error)) }
    finally { setBusy(false) }
  }
  const edit = (name = '', description = '', kind: Kind = 'serial') => {
    setName(name)
    setDescription(description)
    setKind(kind)
  }
  const save = () => {
    const row = obj([['name', name], ['description', description]])
    if (field === 'devices') row.set('kind', kind)
    void perform(session.updateHostDeclaration(field, scope, name, row).then(() => edit()))
  }
  return {
    scope, bindings, busy, edit,
    scopePicker: session.externals.size > 0 && <Row label={L('プロジェクト')}>
      <Select value={scope} options={[{ value: '', label: L('最上位のプロジェクト') },
        ...[...session.externals.keys()].sort().map(value => ({ value, label: value }))]}
        disabled={busy} onChange={value => { setScope(value); edit() }} />
    </Row>,
    editor: <>
      <Section>
        <Row label={L('名前')}><TextField value={name} onChange={setName} mono placeholder={field === 'devices' ? 'jtag' : 'saves'} /></Row>
        <Row label={L('用途')}><TextField value={description} onChange={setDescription} /></Row>
        {field === 'devices' && <Row label={L('種類')}><Select value={kind}
          options={[{ value: 'serial', label: kindLabel('serial') }, { value: 'usb', label: kindLabel('usb') }]}
          onChange={value => setKind(value)} /></Row>}
        <Row><Button kind="prominent" disabled={!session.isEditable || !validName(name) || !description.trim() || busy} onClick={save}>{L('保存')}</Button></Row>
      </Section>
      {problem && <Row><span role="alert">{problem}</span></Row>}
    </>,
    remove: (id: string) => { void perform(session.updateHostDeclaration(field, scope, id).then(() => { if (id === name) edit() })) },
    rows: session.hostDeclarations(field, scope),
    adopt: (promise: Promise<T>) => { void perform(promise.then(setBindings)) },
  }
}
