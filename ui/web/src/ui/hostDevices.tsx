import { type Kind, kindLabel, useHostDeclarations } from './hostDeclarations'
import * as H from '../../shared/gen/tsugumi/host'
import { DeviceKind } from '../../shared/gen/tsugumi/document/device-kind'
import { get, str } from '../../shared/json'
import { L } from '../i18n'
import { ProjectSession } from '../model/session'
import { hostCall } from '../wire/host'
import { s } from '../wire/rpc'
import { Button, Form, Row, Section, Select } from './controls'

const kindOf = (value: DeviceKind): Kind => value === DeviceKind.usb ? 'usb' : 'serial'

async function setBinding(session: ProjectSession, scope: string, name: string, kind: Kind, device?: string) {
  const project = session.projectId
  if (!project) throw new Error(L('接続していません'))
  return hostCall<H.HostDevicesT>(H.RequestPayload.HostDeviceSetRequest,
    new H.HostDeviceSetRequestT(project, scope || null, name, kind === 'usb' ? DeviceKind.usb : DeviceKind.serial,
      device ?? null, device === undefined),
    H.ReplyPayload.HostDevices)
}

/** The devices a project declares and the device of this host bound to each
 *  name. The project keeps the names; hostd keeps the bindings. */
export function HostDevicesSettings({ session }: { session: ProjectSession }) {
  const project = session.projectId
  const { scope, scopePicker, editor, edit, rows, busy, remove, adopt, bindings: devices } = useHostDeclarations(session, 'devices', project =>
    hostCall<H.HostDevicesT>(H.RequestPayload.HostDeviceListRequest,
      new H.HostDeviceListRequestT(project), H.ReplyPayload.HostDevices))
  const binding = (n: string) => devices?.bindings.find(b => s(b.scope) === scope && s(b.name) === n)

  return <Form>
    <Section title={L('ホストデバイス')} info={L('名前・用途・種類をプロジェクトに保存します。デバイスの割り当てはこのホストに保存します。')}>
      {scopePicker}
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
          <Button small disabled={!session.isEditable || busy} onClick={() => edit(n, text, declared)}>{L('編集')}</Button>
          {candidates.length ?
            <Select value="" options={choices} disabled={!project || !session.isEditable || busy}
              onChange={device => { if (device) adopt(setBinding(session, scope, n, declared, device)) }} /> :
            <span className="caption secondary">{L('このホストに見つかりません')}</span>}
          {bound && <Button small disabled={!session.isEditable || busy} onClick={() => adopt(setBinding(session, scope, n, declared))}>{L('割り当てを解除')}</Button>}
          <Button small kind="destructive" disabled={!session.isEditable || busy} onClick={() => remove(n)}>{L('削除')}</Button>
        </Row>
      })}
    </Section>
    {editor}
  </Form>
}
