// The General category of the Card settings window: name and notes,
// parameters, how the Card runs (limits, systems, sandbox) and what it may
// access.
import { CARD_SYSTEMS } from '../model/cardFields'
import { useState } from 'react'
import { useObserve } from './useObserve'
import { path } from '../model/documentValues'
import type { CardEditorModel } from '../model/cardEditor'
import { KIND_ICON, KIND_LABEL } from '../model/cardDefinition'
import { CardParameter, paramText, parameterInputLiteral } from '../model/cardParameters'
import { arr, bool, clone, get, isObj, J, JNum, JObj, num, numText, obj, str } from '../../shared/json'
import { Button, Confirm, Form, Row, Section, Select, showMenu, TextField, Toggle, Value } from './controls'
import { Icon } from './icons'
import { SymbolPicker } from './symbolPicker'
import { CheckpointSettings } from './checkpointSettings'
import { L } from '../i18n'
import { InlineParamEdit } from '../model/revisionEdit'
import { RevisionEditNotice } from './revisionEdit'

/** Id, description, params, when it runs, and the worker's permissions. */
export function GeneralCategory({ model }: { model: CardEditorModel }) {
  const session = model.session
  const def = model.definition
  // This tsugumid runs on this host: without the sandbox a Card is a process
  // of the user's, so turning it off is the user's knowing choice.
  const [confirmSandboxOff, setConfirmSandboxOff] = useState(false)
  const metaString = (name: string) => ({
    value: str(get(model.meta, name)) ?? '',
    onChange: (value: string) => model.update((x) => {
      const meta: JObj = isObj(x.meta) ? x.meta : obj()
      if (name !== 'title' && !str(meta.get('title'))) meta.set('title', session.displayName(model.cardKey))
      meta.set(name, value)
      x.meta = meta
    }),
  })
  const numberField = (name: string, label: string, help: string) => (
    <Row label={label} help={help}>
      <TextField value={numText(get(def, name)) ?? str(get(def, name)) ?? ''} style={{ width: 140 }}
        onChange={value => model.setSetting(name, cardNumber(value))} />
    </Row>
  )
  const kind = model.kind
  const executable = kind === 'code'
  const hasMaxRuns = executable || kind === 'merge' || kind === 'collect' || kind === 'checkpoint'
  const params = kind === session.kind(model.cardKey) ? session.resolution.get(model.cardKey)?.parameters ?? [] : []
  const diags = session.diagnostics.filter(d => d.card?.join('/') === model.cardKey)
  const systems = model.systems
  const sandbox = get(def, 'sandbox')
  const grants = get(def, 'grants')
  const limits = get(sandbox, 'limits')
  const setSandbox = (key: string, value: J) => {
    const next = isObj(sandbox) ? clone(sandbox) as JObj : obj()
    next.set(key, value)
    model.setSetting('sandbox', next)
  }
  const limitWorkers = model.limitWorkers
  const cpu = Number(numText(get(limits, 'cpu')) ?? 0)
  const memory = Number(numText(get(limits, 'memoryMiB')) ?? 0)
  const resource = (name: string, label: string, maximum: number) => {
    const current = get(limits, name)
    if (maximum === 0 && Number(numText(current)) === 0) return null
    return <ResourceLimitField name={name} label={label} current={current} maximum={maximum}
      onChange={value => {
        const next = isObj(limits) ? clone(limits) as JObj : obj()
        next.set(name, value)
        setSandbox('limits', next)
      }} />
  }
  return (
    <Form>
      <Section>
        <Value label="ID" value={path(model.cardKey).at(-1) ?? model.cardKey} />
        <Value label={L('種類')} value={KIND_LABEL[kind]} />
        {def !== undefined && (
          <Row label={L('アイコン')}>
            <SymbolPicker symbol={str(get(def, 'symbol')) ?? 'none'} defaultIcon={KIND_ICON[kind]}
              onChange={(v) => model.setSetting('symbol', v)} />
          </Row>
        )}
        <Row label={L('Card 名')}><TextField {...metaString('title')} /></Row>
        <Row label={L('概要')}>
          <TextField {...metaString('description')} multiline rows={2} style={{ width: '100%', minHeight: 38, maxHeight: 90 }} />
        </Row>
        {kind === 'draft' && (
          <Row label={L('内容')}>
            <TextField {...metaString('content')} multiline rows={10} placeholder={L('何を受け取り、何を出し、どう処理するかを書きます')} style={{ width: '100%', minHeight: 160 }} />
          </Row>
        )}
      </Section>
      {model.session.kind(model.cardKey) === 'draft' && <Section title={L('Draft を手動で実装')} footer={L('定義と wire の実ポート名を同じ適用で保存します。コード Card はソースと出力スキーマも作成してください。')}>
        <Row label={L('種類')}><Select value={model.implementation} onChange={v => model.implementAs(v)} options={
          ['draft', 'code', 'trigger', 'merge', 'collect', 'checkpoint']
            .map(value => ({ value, label: value === 'code' ? L('コード') : value }))
        } /></Row>
      </Section>}
      {kind === 'checkpoint' && def !== undefined && <CheckpointSettings model={model} />}
      {params.length > 0 && <Section title={L('パラメータ')}>
        {params.map(parameter => <ParamRow key={parameter.name} model={model} parameter={parameter} />)}
      </Section>}
      {hasMaxRuns && (
        <Section title={L('実行')}>
          {numberField('maxRuns', L('最大発火回数'), L('実行リスト内の呼び出しはまとめて 1 回の発火として数えます。'))}
          {executable && <>
            {numberField('timeoutSeconds', L('実行の期限（秒）'), L('0 = 上限なし'))}
            {numberField('buildTimeoutSeconds', L('ビルドの期限（秒）'), L('0 = 上限なし'))}
            <Row label={L('対応システム')}>
              <div className="col gap6">
                {CARD_SYSTEMS.map(system => (
                  <Toggle key={system} kind="checkbox" label={system} checked={systems.includes(system)}
                    disabled={systems.length === 1 && systems[0] === system}
                    onChange={enabled => model.setSystemEnabled(system, enabled)} />
                ))}
                <span className="caption secondary">{L('対応するワーカーはネイティブで実行し、それ以外は先頭のシステムをエミュレートします。')}</span>
              </div>
            </Row>
            {systems.length > 0 && <Row label={L('エミュレーション時のシステム')}>
              <Select value={systems[0]} onChange={value => model.setEmulationFallback(value)}
                options={systems.map(value => ({ value, label: value }))} />
            </Row>}
            {session.environment.state === 'ready' && session.environment.executionScopeUnavailable && (
              <Row><span className="caption">{L('このプロジェクトのフォルダで作成時刻を取得できないため、外部の実行サービスを使用できません。')}</span></Row>
            )}
            <Row label={L('worker の状態を残す')}
              help={L('オン: 読み込んだ worker をその実行の次の呼び出しでも使い、状態（static 変数など）を残します。worker は実行の一部で、実行とともに終わります。オフ: 呼び出しごとに新しい worker です。')}>
              <Toggle checked={bool(get(def, 'reuseWorker'))!} onChange={value => model.setSetting('reuseWorker', value)} />
            </Row>
            {resource('cpu', L('CPU 使用量の強制上限（コア）'), Math.min(256, Math.max(0,
              ...limitWorkers.filter(w => Number(w.memoryCapacityBytes) >= memory * 2 ** 20).map(w => w.cpuCapacityMillis / 1000))))}
            {resource('memoryMiB', L('メモリ使用量の強制上限（GiB）'), Math.min(1024, Math.max(0,
              ...limitWorkers.filter(w => w.cpuCapacityMillis >= Math.ceil(cpu * 1000)).map(w => Number(w.memoryCapacityBytes >> 20n) / 1024))))}
            <Row label={L('ファイルアクセスを制限')}>
              <Toggle checked={bool(get(sandbox, 'filesystem'))!}
                onChange={value => value ? setSandbox('filesystem', true) : setConfirmSandboxOff(true)} />
            </Row>
            {([
              ['pid', L('PID 名前空間を分離')],
              ['ipc', L('IPC 名前空間を分離')],
              ['identity', L('実行ユーザーと権限を分離')],
            ] as const).map(([key, label]) => (
              <Row key={key} label={label}>
                <Toggle checked={bool(get(sandbox, key))!} onChange={value => setSandbox(key, value)} />
              </Row>
            ))}
            {confirmSandboxOff && (
              <Confirm title={L('この Card のファイルアクセス制限を解除しますか？')} confirm={L('制限を解除する')}
                message={L('アクセスできる範囲は実行環境の権限と共有フォルダに依存します。ネットワーク制限も実行環境によっては無効になります。')}
                onConfirm={() => { setConfirmSandboxOff(false); setSandbox('filesystem', false) }} onCancel={() => setConfirmSandboxOff(false)} />
            )}
          </>}
        </Section>
      )}
      {executable && (
        <Section title={L('アクセス許可')}>
          {([
            ['network', L('ネットワークへのアクセスを許可する')],
            ['gui', L('GUI へのアクセスを許可する')],
          ] as const).map(([key, label]) => (
            <Row key={key} label={label}>
              <Toggle checked={bool(get(grants, key))!} onChange={value => setGrant(model, key, value)} />
            </Row>
          ))}
          <Row><HostFoldersEditor model={model} /></Row>
          <Row><DevicesEditor model={model} /></Row>
          <Row label={L('Card シークレット')} help={L('シークレット名を 1 行に 1 つ指定します。')}>
            <TextField value={(arr(get(def, 'secrets')) ?? []).map(x => str(x)).join('\n')} multiline rows={3}
              onChange={value => model.setSetting('secrets', value ? value.split('\n') : undefined)} />
          </Row>
        </Section>
      )}
      {diags.length > 0 && (
        <Section title={L('診断')}>
          {diags.map((d) => (
            <Row key={d.id}>
              <span className="label selectable" style={{ color: d.error ? 'var(--red)' : undefined }}>
                <Icon name={d.error ? 'xmark.circle' : 'exclamationmark.triangle'} />{d.message}
              </span>
            </Row>
          ))}
        </Section>
      )}
    </Form>
  )
}

function ResourceLimitField({ name, label, current, maximum, onChange }: {
  name: string; label: string; current: J | undefined; maximum: number; onChange: (value: J) => void
}) {
  const [editing, setEditing] = useState<string>()
  const memory = name === 'memoryMiB'
  const stored = numText(current)
  const display = stored === undefined ? str(current) ?? '' : memory ? String(Number(stored) / 1024) : stored
  return <Row label={label}>
    <TextField name={name} value={editing ?? display} style={{ width: 140 }}
      onCommit={() => setEditing(undefined)} onChange={text => {
        setEditing(text)
        const value = cardNumber(text, true)
        const mib = Number(numText(value)) * 1024
        onChange(memory ? Number.isSafeInteger(mib) ? num(mib) : text : value)
      }} />
    <span className="caption secondary">{L('最大 {0}（0 = 上限なし）', String(maximum))}</span>
  </Row>
}

function cardNumber(value: string, fractional = false): J {
  const text = value.trim()
  const pattern = fractional ? /^[0-9]+(?:\.[0-9]+)?$/ : /^[0-9]+$/
  return pattern.test(text) ? new JNum(text.replace(/^0+(?=\d)/, '')) : value
}

function setGrant(model: CardEditorModel, key: string, value: J | undefined) {
  const grants = get(model.definition, 'grants')
  const next = isObj(grants) ? clone(grants) as JObj : obj()
  next.set(key, value)
  model.setSetting('grants', next)
}

function HostFoldersEditor({ model }: { model: CardEditorModel }) {
  const folders = arr(get(get(model.definition, 'grants'), 'hostPaths')) ?? []
  const scope = model.session.projectPrefix(path(model.cardKey).slice(0, -1))
  const project = scope ? model.session.external(scope)?.project : model.session.project
  const available = (arr(get(project, 'hostPaths')) ?? []).flatMap((entry) => {
    const name = str(get(entry, 'name'))
    return name && !folders.some(f => str(get(f, 'name')) === name) ? [name] : []
  })
  const edit = (fn: (list: J[]) => void) => {
    const list = folders.map((f) => clone(f))
    fn(list)
    setGrant(model, 'hostPaths', list.length ? list : undefined)
  }
  return (
    <div className="col gap6 fill">
      <div className="row center">
        <span>{L('ホストのフォルダへのアクセスを許可する')}</span>
        <span className="spacer" />
        <Button disabled={!available.length} onClick={(e) => showMenu(e, available.map(name => ({
          label: name,
          action: () => edit(list => list.push(obj([['name', name], ['write', false]]))),
        })))}>{L('フォルダを追加…')}</Button>
      </div>
      {folders.map((f, i) => {
        const name = str(get(f, 'name')) ?? ''
        return <div key={name} className="row gap6 center host-folder">
          <div className="col flex1 min0">
            <span className="callout">/host/{name}</span>
            <span className="caption secondary">TSUGUMI_GRANT_{name.toUpperCase()}</span>
          </div>
          <Toggle kind="checkbox" label={L('書き込み')} help={L('オフは読み取り専用')} checked={bool(get(f, 'write')) === true}
            onChange={(v) => edit((l) => (l[i] as JObj).set('write', v))} />
          <Button kind="borderless" iconOnly icon="minus.circle" help={L('削除')} onClick={() => edit((l) => l.splice(i, 1))} />
        </div>
      })}
      {!available.length && <div className="caption secondary">{L('フォルダ名はプロジェクト設定の「ホストパス」で宣言できます。')}</div>}
    </div>
  )
}

function DevicesEditor({ model }: { model: CardEditorModel }) {
  const granted = (arr(get(get(model.definition, 'grants'), 'devices')) ?? []).map(x => str(x) ?? '')
  const scope = model.session.projectPrefix(path(model.cardKey).slice(0, -1))
  const project = scope ? model.session.external(scope)?.project : model.session.project
  const available = (arr(get(project, 'devices')) ?? []).flatMap((entry) => {
    const name = str(get(entry, 'name'))
    return name && !granted.includes(name) ? [name] : []
  })
  const set = (list: string[]) => setGrant(model, 'devices', list.length ? list : undefined)
  return (
    <div className="col gap6 fill">
      <div className="row center">
        <span>{L('ホストのデバイスへのアクセスを許可する')}</span>
        <span className="spacer" />
        <Button disabled={!available.length} onClick={(e) => showMenu(e, available.map(name => ({
          label: name,
          action: () => set([...granted, name]),
        })))}>{L('デバイスを追加…')}</Button>
      </div>
      {granted.map((name, i) => (
        <div key={name} className="row gap6 center host-folder">
          <div className="col flex1 min0">
            <span className="callout">{name}</span>
            <span className="caption secondary">TSUGUMI_DEVICE_{name.toUpperCase()}</span>
          </div>
          <Button kind="borderless" iconOnly icon="minus.circle" help={L('削除')} onClick={() => set(granted.filter((_, j) => j !== i))} />
        </div>
      ))}
      {!available.length && <div className="caption secondary">{L('デバイス名はプロジェクト設定の「ホストデバイス」で宣言できます。')}</div>}
    </div>
  )
}

function ParamRow({ model, parameter }: { model: CardEditorModel; parameter: CardParameter }) {
  const session = model.session
  const { name, type } = parameter
  const value = parameter.value
  const [draft, setDraft] = useState<string>()
  const [edit] = useState(() => new InlineParamEdit())
  useObserve(edit)

  const disabled = !session.isEditable || edit.applying || model.applying
  const begin = () => {
    if (draft === undefined) edit.begin(paramText(value, type), session.rev)
  }
  const clear = () => {
    setDraft(undefined)
    edit.begin(paramText(value, type), session.rev)
  }
  const save = async (text: string | undefined, overwrite = false) => {
    if (text !== undefined && await edit.commitParam(session, model.cardKey, name, parameterInputLiteral(text, type), overwrite)) clear()
  }
  const set = (text: string) => {
    begin()
    setDraft(text)
    void save(text)
  }
  return (
    <Row label={name}>
      <div>
        <div className="row gap6 center" data-guide={'param:' + name}>
          {type === 'bool'
            ? <Toggle checked={draft === undefined ? bool(value) ?? false : draft === 'true'} disabled={disabled} onChange={v => set(String(v))} />
            : <>
              <TextField value={draft ?? paramText(value, type)} disabled={disabled} onChange={text => { begin(); setDraft(text) }}
                onKeyDown={e => {
                  if (e.key !== 'Enter' || e.nativeEvent.isComposing || draft === undefined) return
                  e.stopPropagation()
                  void save(draft)
                }} style={{ width: 220 }} />
              {draft !== undefined && <Button disabled={disabled} onClick={() => void save(draft)}>{L('保存')}</Button>}
            </>}
          <span className="caption2 secondary nowrap">{type}</span>
        </div>
        <RevisionEditNotice edit={edit} text={() => draft ?? ''}
          overwrite={() => void save(draft, true)} reload={clear} />
      </div>
    </Row>
  )
}
