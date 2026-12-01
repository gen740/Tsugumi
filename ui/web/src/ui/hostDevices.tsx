import { useEffect, useState } from 'react'
import * as H from '../../shared/gen/tsugumi/host'
import { DeviceKind } from '../../shared/gen/tsugumi/document/device-kind'
import { arr, get, obj, str } from '../../shared/json'
import { L } from '../i18n'
import { validName } from '../model/names'
import { ProjectSession } from '../model/session'
import { hostCall } from '../wire/host'
import { s, rpcErrorText } from '../wire/rpc'
import { Button, Form, Row, Section, Select, TextField } from './controls'

type Kind = 'serial' | 'usb'

const kindLabel = (kind: Kind) => kind === 'usb' ? 'USB' : L('シリアル')
const kindOf = (value: DeviceKind): Kind => value === DeviceKind.usb ? 'usb' : 'serial'

async function setBinding(session: ProjectSession, scope: string, name: string, kind: Kind, device?: string) {
  const project = session.projectId
  if (!project) throw new Error(L('接続していません'))
  return hostCall<H.HostDevicesT>(H.RequestPayload.HostDeviceSetRequest,
    new H.HostDeviceSetRequestT(project, scope || null, name, kind === 'usb' ? DeviceKind.usb : DeviceKind.serial,
      device ?? null, device === undefined),
    H.ReplyPayload.HostDevices)
}

function declarations(session: ProjectSession, scope: string) {
  const project = scope ? session.external(scope)?.project : session.project
  return arr(get(project, 'devices')) ?? []
}

/** The devices a project declares and the device of this host bound to each
 *  name. The project keeps the names; hostd keeps the bindings. */
export function HostDevicesSettings({ session }: { session: ProjectSession }) {
  const [scope, setScope] = useState('')
  const [name, setName] = useState('')
  const [description, setDescription] = useState('')
  const [kind, setKind] = useState<Kind>('serial')
  const [devices, setDevices] = useState<H.HostDevicesT>()
  const [problem, setProblem] = useState<string>()
  const [busy, setBusy] = useState(false)
  const project = session.projectId
  useEffect(() => {
    if (!project || !session.connected) return
    let current = true
    void hostCall<H.HostDevicesT>(H.RequestPayload.HostDeviceListRequest,
      new H.HostDeviceListRequestT(project), H.ReplyPayload.HostDevices).then(
      result => { if (current) setDevices(result) },
      error => { if (current) setProblem(rpcErrorText(error)) })
    return () => { current = false }
  }, [project, session.connected])

  const rows = declarations(session, scope)
  const binding = (n: string) => devices?.bindings.find(b => s(b.scope) === scope && s(b.name) === n)
  const update = async (remove?: string) => {
    setBusy(true)
    setProblem(undefined)
    try {
      await session.applyMutation(model => {
        const current = declarations(model, scope)
        const target = remove ?? name
        const row = obj([['name', target], ['description', description], ['kind', kind]])
        const existing = current.some(entry => str(get(entry, 'name')) === target)
        const next = remove ? current.filter(entry => str(get(entry, 'name')) !== target) :
          existing ? current.map(entry => str(get(entry, 'name')) === target ? row : entry) : [...current, row]
        model.setProjectField('devices', next.length ? next : undefined, scope)
      })
      setName('')
      setDescription('')
    } catch (error) { setProblem(rpcErrorText(error)) }
    finally { setBusy(false) }
  }
  const adopt = (promise: Promise<H.HostDevicesT>) => {
    setBusy(true)
    setProblem(undefined)
    void promise.then(setDevices, error => setProblem(rpcErrorText(error))).finally(() => setBusy(false))
  }

  return <Form>
    <Section title={L('ホストデバイス')} info={L('名前・用途・種類をプロジェクトに保存します。デバイスの割り当てはこのホストに保存します。')}>
      {session.externals.size > 0 && <Row label={L('プロジェクト')}>
        <Select value={scope} options={[{ value: '', label: L('最上位のプロジェクト') },
          ...[...session.externals.keys()].sort().map(value => ({ value, label: value }))]}
          onChange={value => { setScope(value); setName(''); setDescription('') }} />
      </Row>}
      {rows.map(row => {
        const n = str(get(row, 'name')) ?? ''
        const text = str(get(row, 'description')) ?? ''
        const declared: Kind = str(get(row, 'kind')) === 'usb' ? 'usb' : 'serial'
        const bound = binding(n)
        const candidates = (devices?.available ?? []).filter(d => kindOf(d.kind) === declared)
        const choices = [{ value: '', label: L('デバイスを選ぶ'), disabled: true },
          ...candidates.map(d => ({ value: s(d.device), label: s(d.label) ? `${s(d.device)}  ${s(d.label)}` : s(d.device) }))]
        return <Row key={n} label={`${n} (${kindLabel(declared)})`} help={text}>
          <span className="caption secondary selectable">{bound ? s(bound.device) : L('未割り当て')}</span>
          <Button small disabled={!session.isEditable || busy} onClick={() => { setName(n); setDescription(text); setKind(declared) }}>{L('編集')}</Button>
          {candidates.length ?
            <Select value="" options={choices} disabled={!project || !session.isEditable || busy}
              onChange={device => { if (device) adopt(setBinding(session, scope, n, declared, device)) }} /> :
            <span className="caption secondary">{L('このホストに見つかりません')}</span>}
          {bound && <Button small disabled={!session.isEditable || busy} onClick={() => adopt(setBinding(session, scope, n, declared))}>{L('割り当てを解除')}</Button>}
          <Button small kind="destructive" disabled={!session.isEditable || busy} onClick={() => void update(n)}>{L('削除')}</Button>
        </Row>
      })}
    </Section>
    <Section>
      <Row label={L('名前')}><TextField value={name} onChange={setName} mono placeholder="jtag" /></Row>
      <Row label={L('用途')}><TextField value={description} onChange={setDescription} /></Row>
      <Row label={L('種類')}><Select value={kind} options={[{ value: 'serial', label: kindLabel('serial') }, { value: 'usb', label: kindLabel('usb') }]}
        onChange={value => setKind(value)} /></Row>
      <Row><Button kind="prominent" disabled={!session.isEditable || !validName(name) || !description.trim() || busy} onClick={() => void update()}>{L('保存')}</Button></Row>
    </Section>
    {problem && <Row><span role="alert">{problem}</span></Row>}
  </Form>
}
