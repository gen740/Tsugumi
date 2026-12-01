// The Ports category of the Card settings window: input and output ports,
// recording settings, and a Card in Card's boundary.
import { recordSettings } from '../model/cardFields'
import { nextInputName } from '../model/names'
import { useEffect, useState } from 'react'
import { portTypeName, PortInfo } from '../model/documentValues'
import type { CardEditorModel } from '../model/cardEditor'
import { BFBS } from '../../shared/bfbs'
import { arr, clone, get, isObj, J, JObj, obj, str } from '../../shared/json'
import { s, sOpt, rpcErrorText } from '../wire/rpc'
import { Button, Form, Row, Section, Select, TextField, Value } from './controls'
import { Icon } from './icons'
import { L } from '../i18n'

/** A Card setting that follows the project's unless turned on or off here. */
const recordOptions = () => recordSettings.map((value, i) => ({ value, label: [L('プロジェクト設定に従う'), L('オン'), L('オフ')][i] }))

/** Ports and recording. */
export function PortsCategory({ model }: { model: CardEditorModel }) {
  const r = model.session.resolution.get(model.cardKey)
  const def = model.definition
  const editable = def !== undefined && ['code', 'merge'].includes(model.kind)
  const inputs = arr(get(def, 'inputs')) ?? []
  const editInputs = (fn: (a: J[]) => void) => {
    const a = inputs.map((x) => clone(x))
    fn(a)
    model.setSetting('inputs', a)
  }
  return (
    <Form>
      {model.draftEnds.length > 0 && <Section title={L('wire の再接続')} footer={L('入力 wire には実入力ポート、出力 wire には実出力ポートを指定します。候補が一つでも指定が必要です。')}>
        {model.draftEnds.map(e => <Row key={e.id} label={`${e.side === 'from' || e.side === 'outputs' ? L('出力ポート') : L('入力ポート')}: ${e.label}`}>
          <TextField value={model.rebindings.get(e.id) ?? ''} placeholder={L('実ポート名')} onChange={v => { model.rebindings.set(e.id, v); model.changed() }} />
        </Row>)}
      </Section>}
      <Section title={L('入力ポート')} footer={L('入力の型は接続元の出力から決まります（_inputs.fbs は生成され、手で書きません）。')}>
        {editable ? (
          <>
            {inputs.map((inp, i) => {
              const name = str(get(inp, 'name')) ?? ''
              return (
                <Row key={i}>
                  <div className="row gap8 center fill">
                    <TextField value={name} placeholder={L('名前')} mono help={L('入力ポートの名前')} style={{ width: 140 }}
                      onChange={(v) => editInputs((a) => isObj(a[i]) && (a[i] as JObj).set('name', v))} />
                    <span className="caption secondary nowrap">{portTypeName(r?.inputs.find((p) => p.name === name)) ?? L('未解決')}</span>
                    <Button kind="borderless" iconOnly icon="minus.circle" help={L('入力を削除')} disabled={model.kind === 'merge' && inputs.length <= 1} onClick={() => editInputs((a) => a.splice(i, 1))} />
                  </div>
                </Row>
              )
            })}
            <Row><Button onClick={() => editInputs((a) => a.push(obj([['name', nextInputName(a.map(input => str(get(input, 'name')) ?? ''))]])))}>{L('入力を追加')}</Button></Row>
          </>
        ) : (
          <>
            {(r?.inputs ?? []).map((p) => <Value key={p.name} label={p.name} value={portTypeName(p) ?? L('未解決')} />)}
            {!(r?.inputs ?? []).length && <Row><span className="secondary">{L('入力はありません')}</span></Row>}
          </>
        )}
      </Section>
      <OutputPortsSection model={model} />
      {model.kind === 'code' && <Section title={L('バイナリキャッシュ')}>
        <Row label={L('ビルド出力をキャッシュに送信')}>
          <Select value={str(get(def, 'pushOutputs')) ?? 'project'} onChange={value => model.setSetting('pushOutputs', value)}
            options={recordOptions()} />
        </Row>
      </Section>}
      {['code', 'merge', 'collect', 'checkpoint'].includes(model.kind) && (
        <Section title={L('記録と成果物')}>
          {([
            ...(model.kind === 'code' ? [['recordLogs', L('標準出力と標準エラーを記録')]] : []),
            ['recordIO', L('入出力の値を記録')],
            ...(model.kind === 'code' ? [['recordViews', L('実行終了時のビューの画像を記録')]] : []),
          ]).map(([key, label]) => (
            <Row key={key} label={label}>
              <Select value={str(get(def, key)) ?? (key === 'recordViews' ? 'project' : '')} onChange={value => model.setSetting(key, value)}
                options={recordOptions()} />
            </Row>
          ))}
          <Row><span className="secondary caption">{L('実行の要約は常に記録します。成果物は常に保存され、残すかどうかは Card が成果物を作るときに選びます。残さない成果物は実行の終了時に削除されます。')}</span></Row>
        </Section>
      )}
    </Form>
  )
}

const shortType = (full: string) => full.split('.').pop() ?? full

/** Output ports as `_outputs.fbs` defines them (its source is the truth).
 *  Each port's type is chosen from the tables of that schema, as the core
 *  compiles it (bfbs; the app never parses fbs), and written back to it. */
function OutputPortsSection({ model }: { model: CardEditorModel }) {
  const session = model.session
  const r = session.resolution.get(model.cardKey)
  const [types, setTypes] = useState<string[]>([])
  const [error, setError] = useState<string>()
  const p = model.outputsPath
  const loaded = p ? model.loadedText(p) : undefined
  useEffect(() => {
    let alive = true
    const rpc = session.rpc
    if (!p || !rpc || (!session.sources.has(p) && loaded === undefined)) {
      setTypes([])
      return
    }
    void (async () => {
      try {
        const text = await model.text(p)
        const res = await rpc.outputTypes(text)
        const schema = new BFBS(Uint8Array.from(res.bfbs))
        const root = s(res.rootType)
        if (!alive) return
        setTypes(schema.objects.filter((o) => !o.isStruct && o.name !== root).map((o) => o.name).sort())
        setError(sOpt(res.error))
      } catch {
        if (alive) setTypes([])
      }
    })()
    return () => {
      alive = false
    }
    // eslint-disable-next-line react-hooks/exhaustive-deps
  }, [p, model.generation, loaded, session.rpc])

  /** Rewrites the port in the working copy of _outputs.fbs (applied with the rest). */
  const set = async (port: string, type: string) => {
    const rpc = session.rpc
    if (!type || !p || !rpc) return
    try {
      const text = await model.text(p)
      const res = await rpc.outputTypes(text, port, type)
      const changed = sOpt(res.text)
      if (changed !== undefined) {
        model.setText(p, changed)
        setError(undefined)
      } else {
        setError(sOpt(res.error) ?? L('変更できませんでした'))
      }
    } catch (e) {
      setError(rpcErrorText(e))
    }
  }
  const ports: PortInfo[] = r?.outputs ?? []
  return (
    <Section title={L('出力ポート')} footer={L('出力ポートと型の正本は _outputs.fbs です（型はここで選べます。型そのものはソースで定義します）。')}>
      {ports.map((port) => (
        <Row key={port.name}>
          <div className="row gap8 center fill">
            <span className="mono ellipsis" style={{ width: 120, flex: 'none' }}>{port.name}</span>
            {!p ? (
              <span className="caption secondary nowrap">{portTypeName(port) ?? L('未解決')}</span>
            ) : (
              <Select value={port.rootType ?? ''} style={{ maxWidth: 150 }}
                help={L('_outputs.fbs で定義した型から選びます（_outputs.fbs に書き戻します）')}
                onChange={(type) => void set(port.name, type)}
                options={[...(port.rootType === undefined ? [{ value: '', label: L('未解決'), disabled: true }] : []),
                  ...(port.rootType !== undefined && !types.includes(port.rootType) ? [{ value: port.rootType, label: shortType(port.rootType) }] : []),
                  ...types.map((type) => ({ value: type, label: shortType(type) }))]} />
            )}
          </div>
        </Row>
      ))}
      {ports.length === 0 && <Row><span className="secondary">{L('出力はありません')}</span></Row>}
      {error && <Row><span className="caption selectable" style={{ color: 'var(--red)' }}>{error}</span></Row>}
    </Section>
  )
}

/** Inputs and outputs of a Card in Card: its external project's boundary
 *  (each outer port maps to a port of a Card inside). */
export function BoundaryCategory({ model }: { model: CardEditorModel }) {
  const b = model.session.boundary(model.cardKey)
  const side = (v: J | undefined, title: string, output: boolean) => {
    const entries = isObj(v) ? v.entries() : []
    return (
      <Section title={title}>
        {!entries.length && <Row><span className="secondary">{L('ありません')}</span></Row>}
        {entries.map(([name, ep]) => (
          <Row key={name}>
            <div className="row gap8 center">
              <span className="mono ellipsis" style={{ width: 140 }}>{name}</span>
              <Icon name={output ? 'arrow.left' : 'arrow.right'} className="secondary" />
              <span className="callout mono secondary">{`${str(get(ep, 'card')) ?? '?'}.${str(get(ep, 'port')) ?? '?'}`}</span>
            </div>
          </Row>
        ))}
      </Section>
    )
  }
  return (
    <Form>
      {side(get(b, 'inputs'), L('入力ポート'), false)}
      {side(get(b, 'outputs'), L('出力ポート'), true)}
      <Section footer={L('Card in Card は externals にあるこのプロジェクト用のコピーです。ポートの対応はその tsugumi.json の boundary にあります。中に入ると Card と接続を編集できます。')}>
        <Value label={L('場所')} value={model.session.cardExternal(model.cardKey) ?? ''} />
      </Section>
    </Form>
  )
}
