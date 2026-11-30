// Card settings: a local working copy of one Card's settings (its
// `_card.json`), metadata and sources. Nothing reaches the project until
// "Apply". Every Card has its own definition folder, so what is edited here is
// this Card only (inside a Card in Card: the Card of the external, this
// project's copy).
import { CARD_SYSTEMS, recordSettings } from '../model/cardFields'
import { nextInputName } from '../model/names'
import { ReactNode, useEffect, useLayoutEffect, useRef, useState } from 'react'
import * as H from '../../shared/gen/tsugumi/host'
import { hostCall } from '../wire/host'
import { useObserve } from '../model/observable'
import { prefs } from '../model/prefs'
import { portTypeName, CardKey, path, PortInfo } from '../model/documentValues'
import { ProjectSession } from '../model/session'
import { CardEditorModel } from '../model/cardEditor'
import { CardComment, commentDone } from '../model/cardComments'
import { KIND_ICON, KIND_LABEL } from '../model/cardDefinition'
import { CardParameter, paramText, parameterInputLiteral } from '../model/cardParameters'
import { CardEditorCategory, CATEGORY } from '../model/workspace'
import { BFBS } from '../../shared/bfbs'
import { arr, bool, clone, get, isObj, J, JNum, JObj, num, numText, obj, str } from '../../shared/json'
import { D, R, RPCFailure, s, sOpt, rpcErrorText } from '../wire/rpc'
import { CardNodeView } from './cardNode'
import { Button, Confirm, Disclosure, Empty, Form, HSplit, Prompt, Row, Section, Select, showMenu, Spinner, TextField, Toggle, Value } from './controls'
import { CodeEditor, EditorMarker } from './editor'
import { CardArtifactsView, CardExecutionView } from './history'
import { CardLogView, DependenciesCategory } from './cardLog'
import { Icon } from './icons'
import { SymbolPicker } from './symbolPicker'
import { L } from '../i18n'
import { InlineParamEdit, RevisionEditNotice } from './revisionEdit'

// history.tsx still imports the type from here.
export type { CardEditorModel }

function categories(m: CardEditorModel): CardEditorCategory[] {
  switch (m.kind) {
    case 'code': return ['general', 'source', 'ports', 'log', 'dependencies', 'executions', 'artifacts', 'notes']
    case 'draft': case 'invalid': return ['general', 'notes']
    case 'subgraph': return ['general', 'ports', 'executions', 'notes']
    default: return ['general', 'ports', 'log', 'executions', 'artifacts', 'notes']
  }
}

export function CardSettingsEditor({ session, card, initial, file, onClose }: { session: ProjectSession; card: CardKey; initial?: CardEditorCategory; file?: 'default.nix'; onClose: () => void }) {
  const [model, setModel] = useState(() => {
    const m = new CardEditorModel(session, card)
    m.category = initial ?? 'general'
    if (file === 'default.nix') m.openDefinition()
    return m
  })
  useObserve(model, session)
  const [confirmReload, setConfirmReload] = useState(false)
  // The window was pointed at another Card: follow it.
  useEffect(() => {
    if (model.cardKey === card) return
    const m = new CardEditorModel(session, card)
    m.category = model.category
    setModel(m)
    // eslint-disable-next-line react-hooks/exhaustive-deps
  }, [card])
  // What changes elsewhere while the window is open is taken in at once.
  const token = model.followToken
  useEffect(() => { void model.follow() }, [token, model])

  if (!model.exists && !model.unapplied) {
    return <Empty title={L('Card が見つかりません')} icon="questionmark.square.dashed" description={L('{0} は削除されたか、まだ保存されていません。', model.cardKey)} />
  }
  const close = async () => {
    if (model.unapplied && !(await model.apply())) return
    onClose()
  }
  const cats = categories(model)
  const category = cats.includes(model.category) ? model.category : 'general'
  return (
    <div className="cse" onKeyDown={(e) => {
      if (e.nativeEvent.isComposing) return
      // ⌘S applies; Esc applies and closes (as the buttons' shortcuts).
      if ((e.metaKey || e.ctrlKey) && !e.shiftKey && !e.altKey && e.key.toLowerCase() === 's') {
        e.preventDefault()
        e.stopPropagation()
        if (model.unapplied && !model.applying && session.isEditable) void model.apply()
      } else if (e.key === 'Escape') {
        e.preventDefault()
        e.stopPropagation()
        void close()
      }
    }}>
      <nav className="cse-sidebar" aria-label={L('カテゴリ')}>
        {cats.map((c) => (
          <button key={c} type="button" className={`nav-row${c === category ? ' selected' : ''}`} aria-current={c === category}
            onClick={() => model.update((m) => { m.category = c })}>
            <Icon name={CATEGORY[c].icon} />{CATEGORY[c].title}
          </button>
        ))}
      </nav>
      <div className="cse-main">
        {/* The preview belongs to General; editors, ports and history use the whole height. */}
        {category === 'general' && <CardPreview session={session} model={model} height={170} />}
        <div className="cse-content">
          {category === 'general' && <GeneralCategory model={model} />}
          {category === 'source' && <SourceCategory model={model} />}
          {category === 'ports' && (model.kind === 'subgraph' ? <BoundaryCategory model={model} /> : <PortsCategory model={model} />)}
          {category === 'log' && <CardLogView session={session} model={model} />}
          {category === 'dependencies' && <DependenciesCategory model={model} />}
          {category === 'executions' && <CardExecutionView session={session} model={model} />}
          {category === 'artifacts' && <CardArtifactsView session={session} cardKey={model.cardKey} />}
          {category === 'notes' && <CommentsCategory session={model.session} card={model.cardKey} />}
        </div>
        <RevisionEditNotice edit={model.revisionEdit} text={() => model.recoveryText}
          overwrite={() => void model.apply(true)} reload={() => model.reload()} />
        <div className="cse-footer">
          {model.unapplied && <span className="label" style={{ color: 'var(--orange)' }}><Icon name="pencil.circle.fill" />{L('未適用の変更')}</span>}
          {model.message ? <span className="callout clamp2 selectable" style={{ color: session.saveError ? 'var(--red)' : 'var(--secondary)' }}>{model.message}</span>
            : !session.isEditable ? <span className="label secondary"><Icon name="lock.fill" />{L('実行中は変更を適用できません')}</span> : null}
          <span className="spacer" />
          {model.applying && <Spinner small />}
          <Button onClick={() => (model.unapplied ? setConfirmReload(true) : model.reload())}>{L('再読込')}</Button>
          <Button kind="prominent" guide="apply" disabled={!model.unapplied || model.applying || !session.isEditable} help="⌘S" onClick={() => void model.apply()}>{L('適用')}</Button>
          <Button help={L('未適用の変更は適用してから閉じます')} onClick={() => void close()}>{L('閉じる')}</Button>
        </div>
      </div>
      {confirmReload && <Confirm title={L('未適用の変更を破棄して読み込み直しますか？')} confirm={L('破棄して再読込')} onConfirm={() => model.reload()} onCancel={() => setConfirmReload(false)} />}
    </div>
  )
}

/** The Card as the canvas draws it, from the working copy (unapplied changes
 *  included). It can be selected; nothing here changes the project. */
function CardPreview({ session, model, height }: { session: ProjectSession; model: CardEditorModel; height: number }) {
  useObserve(model, session, prefs)
  const [selected, setSelected] = useState(false)
  const box = useRef<HTMLDivElement>(null)
  const inner = useRef<HTMLDivElement>(null)
  const [scale, setScale] = useState(1)
  const edited = model.editedOutputs
  const outputs = edited === undefined ? undefined : 'ports' in edited ? edited.ports : []
  const data = session.nodeData(model.cardKey, { definition: model.definition, meta: model.meta, outputs })
  // Fits the Card into the preview (never larger than on the canvas at 100%).
  useLayoutEffect(() => {
    const b = box.current, i = inner.current
    if (!b || !i) return
    const fit = () => {
      const w = i.offsetWidth, h = i.offsetHeight
      if (!w || !h) return
      setScale(Math.min(1, (b.clientWidth - 32) / w, (b.clientHeight - 32) / h))
    }
    fit()
    const ro = new ResizeObserver(fit)
    ro.observe(b)
    ro.observe(i)
    return () => ro.disconnect()
  }, [])
  let notice: ReactNode = null
  if (edited && 'error' in edited) {
    notice = <span className="cse-notice" style={{ color: 'var(--orange)' }}><Icon name="exclamationmark.triangle.fill" />{L('_outputs.fbs を読めません: {0}（出力ポートは表示していません）', edited.error)}</span>
  } else if (edited) {
    notice = <span className="cse-notice secondary"><Icon name="pencil.circle" />{L('編集中の _outputs.fbs（未適用・型は適用後に解決）')}</span>
  } else if (session.dirty) {
    notice = <span className="cse-notice secondary"><Icon name="hourglass" />{L('解決中…')}</span>
  }
  return (
    <div ref={box} className={`cse-preview${prefs.showGrid ? ' grid' : ''}`} style={{ height, ['--grid' as string]: `${prefs.gridSize}px` }}
      onPointerDown={(e) => { if (e.target === e.currentTarget) setSelected(false) }}>
      <div ref={inner} className="cse-preview-card" style={{ transform: `scale(${scale})` }}
        onPointerDown={() => setSelected(true)}>
        <CardNodeView data={data} selected={selected} />
      </div>
      {notice && <div className="cse-preview-notice">{notice}</div>}
      <span className="cse-preview-label caption2 secondary">{L('プレビュー')}</span>
    </div>
  )
}

/** Id, description, params, when it runs, and the worker's permissions. */
function GeneralCategory({ model }: { model: CardEditorModel }) {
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
  const hasMaxRuns = executable || kind === 'merge' || kind === 'collect'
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
          ['draft', 'code', 'trigger', 'merge', 'collect']
            .map(value => ({ value, label: value === 'code' ? L('コード') : value }))
        } /></Row>
      </Section>}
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
              help={L('オン: 読み込んだ worker を次の呼び出しや次の実行でも使い、状態（static 変数など）を残します。オフ: 呼び出しごとに新しい worker です。')}>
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

/** Ports and recording. */
function PortsCategory({ model }: { model: CardEditorModel }) {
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
            options={recordSettings.map((value, i) => ({ value, label: [L('プロジェクト設定に従う'), L('オン'), L('オフ')][i] }))} />
        </Row>
      </Section>}
      {['code', 'merge', 'collect'].includes(model.kind) && (
        <Section title={L('記録と成果物')}>
          {([
            ...(model.kind === 'code' ? [['recordLogs', L('標準出力と標準エラーを記録')]] : []),
            ['recordIO', L('入出力の値を記録')],
            ...(model.kind === 'code' ? [['recordViews', L('実行終了時のビューの画像を記録')]] : []),
          ]).map(([key, label]) => (
            <Row key={key} label={label}>
              <Select value={str(get(def, key)) ?? (key === 'recordViews' ? 'project' : '')} onChange={value => model.setSetting(key, value)}
                options={recordSettings.map((value, i) => ({ value, label: [L('プロジェクト設定に従う'), L('オン'), L('オフ')][i] }))} />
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
function BoundaryCategory({ model }: { model: CardEditorModel }) {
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

/** Whose comment this is, when it is not simply one of the user's. */
function CommentRecord({ comment: c }: { comment: CardComment }) {
  const parts = [
    c.author === 'agent' && L('Agent が書きました'),
    c.editedBy && c.editedBy !== (c.author ?? 'user') && commentDone(c.editedBy, L('編集')),
    !c.resolved && c.stateBy === 'agent' && L('Agent が開き直しました'),
  ].filter((x): x is string => !!x)
  if (!parts.length) return null
  return (
    <div className="row gap6 center caption">
      <span className="cse-comment-who"><Icon name="bubble.left" size={10} />Agent</span>
      <span className="secondary">{parts.join(L('・'))}</span>
    </div>
  )
}

/** What the user and the Agent write about this Card. Saved at once, not with Apply
 *  (during a run, when the run ends, as other edits): it says nothing about how it runs. */
function CommentsCategory({ session, card }: { session: ProjectSession; card: CardKey }) {
  useObserve(session)
  const [text, setText] = useState('')
  const [revisionEdit] = useState(() => new InlineParamEdit())
  useObserve(revisionEdit)
  const [editing, setEditing] = useState<{ id: string; text: string }>()
  const comments = session.comments(card)
  const open = comments.filter((c) => !c.resolved), resolved = comments.filter((c) => c.resolved)
  const add = async () => {
    const submitted = text
    try {
      await session.addComment(card, submitted)
      setText(current => current === submitted ? '' : current)
    } catch (e) { session.cardEditFailed(e) }
  }
  const beginCommentEdit = (id: string, text: string) => {
    const value = arr(get(session.cardMeta(card), 'comments'))?.find(c => str(get(c, 'id')) === id)
    revisionEdit.beginField(text, session, (session.definitionDir(card) ?? '') + '_comments.json', ['comments', obj([['id', id]])], value)
  }
  const saveEdit = async (overwrite = false) => {
    if (!editing) return
    const copy = editing
    if (await revisionEdit.commitField(session, copy.text, overwrite, value => {
      if (isObj(value) && copy.text.trim()) { value.set('text', copy.text.trim()); value.set('edited_by', 'user') }
      return value
    })) setEditing(undefined)
  }
  const submitting = (run: () => void) => (e: React.KeyboardEvent) => {
    if (e.key === 'Enter' && (e.metaKey || e.ctrlKey) && !e.nativeEvent.isComposing) {
      e.preventDefault()
      e.stopPropagation()
      run()
    }
  }
  const row = (c: CardComment) => (
    <div key={c.id} className="cse-comment col gap6" data-comment={c.id}>
      {editing?.id === c.id ? (
        <>
          <TextField multiline rows={3} autoFocus value={editing.text} onChange={(t) => setEditing({ id: c.id, text: t })} onKeyDown={submitting(() => void saveEdit())} />
          <div className="row end gap6">
            <Button small onClick={() => setEditing(undefined)}>{L('キャンセル')}</Button>
            <Button small kind="prominent" disabled={!editing.text.trim() || !session.connected} onClick={() => void saveEdit()}>{L('保存')}</Button>
          </div>
        </>
      ) : (
        <>
          <CommentRecord comment={c} />
          <div className="cse-comment-text selectable">{c.text}</div>
          {(c.resolution || c.cards.length > 0 || (c.resolved && commentDone(c.stateBy, L('解決')))) && (
            <div className="caption secondary selectable">
              <Icon name="checkmark" size={10} /> {commentDone(c.stateBy, L('解決')) ?? L('解決')}
              {c.resolution && `: ${c.resolution}`}
              {c.cards.length > 0 && L('（変更した Card: {0}）', c.cards.join('、'))}
            </div>
          )}
          <div className="row end gap6">
            <Button small disabled={!session.connected} onClick={() => { beginCommentEdit(c.id, c.text); setEditing({ id: c.id, text: c.text }) }}>{L('編集')}</Button>
            {c.resolved
              ? <Button small disabled={!session.connected} onClick={() => session.setCommentResolved(card, c.id, false)}>{L('開き直す')}</Button>
              : <Button small disabled={!session.connected} onClick={() => session.setCommentResolved(card, c.id, true)}>{L('解決')}</Button>}
            <Button small kind="borderless" iconOnly icon="trash" help={L('削除')} disabled={!session.connected} onClick={() => session.removeComment(card, c.id)} />
          </div>
        </>
      )}
    </div>
  )
  return (
    <div className="col gap8 pad12 scroll fill">
      <div className="callout secondary">{L('この Card をどう変えたいかを書きます。Canvas の「コメントから生成」で Agent が従います（_comments.json に保存され、版の履歴に残ります）。')}</div>
      <TextField multiline rows={3} value={text} onChange={setText} placeholder={L('例: y 軸を対数にしてください')} onKeyDown={submitting(add)} />
      <div className="row end">
        <Button kind="prominent" disabled={!text.trim() || !session.connected} help="⌘Return" onClick={add}>{L('コメントを追加')}</Button>
      </div>
      <RevisionEditNotice edit={revisionEdit} text={() => editing?.text ?? ''} overwrite={() => void saveEdit(true)} reload={() => {
        const current = comments.find((c) => c.id === editing?.id)
        setEditing(current ? { id: current.id, text: current.text } : undefined)
        beginCommentEdit(editing?.id ?? '', current?.text ?? '')
      }} />
      {editing && !comments.some((c) => c.id === editing.id) && row({ ...editing, resolved: false, cards: [] })}
      {open.map(row)}
      {resolved.length > 0 && <Disclosure label={L('解決済み（{0}）', resolved.length)}><div className="col gap6">{resolved.map(row)}</div></Disclosure>}
    </div>
  )
}

interface FileNode {
  name: string
  path: string
  children?: FileNode[]
}

function fileIcon(name: string): string {
  switch (name.split('.').pop()) {
    case 'py': return 'chevron.left.forwardslash.chevron.right'
    case 'cc': case 'hh': case 'cpp': case 'hpp': case 'h': return 'curlybraces'
    case 'nix': return 'snowflake'
    case 'fbs': return 'tablecells'
    case 'json': return 'doc.badge.gearshape'
    case 'sh': return 'terminal'
    default: return 'doc.text'
  }
}

function fileTree(rel: string[], base: string): FileNode[] {
  const dirs = new Map<string, string[]>()
  const leaves: string[] = []
  for (const r of rel) {
    const i = r.indexOf('/')
    if (i >= 0) dirs.set(r.slice(0, i), [...(dirs.get(r.slice(0, i)) ?? []), r.slice(i + 1)])
    else leaves.push(r)
  }
  return [
    ...[...dirs.keys()].sort().map((d) => ({ name: d, path: base + d + '/', children: fileTree(dirs.get(d)!, base + d + '/') })),
    ...leaves.sort().map((l) => ({ name: l, path: base + l })),
  ]
}

const READ_ONLY_WHY = L('Card のビルドが生成したファイルです（手で編集しません）')

/** A short "RO" mark for files that are not edited here; hover tells why. */
function ReadOnlyMark({ why }: { why: string }) {
  return <span className="ro-mark" title={why} aria-label={L('読み取り専用')}>RO</span>
}

function FileRow({ name, icon, depth, folder, selected, edited, readOnly, onClick, onContextMenu, help }: {
  name: string; icon: string; depth: number; folder?: boolean; selected: boolean; edited?: boolean; readOnly?: boolean
  onClick: () => void; onContextMenu?: (e: React.MouseEvent) => void; help?: string
}) {
  return (
    <div role="button" tabIndex={-1} aria-pressed={selected} className={`ft-row${selected ? ' selected' : ''}`} style={{ paddingLeft: 8 + depth * 14 }}
      onClick={onClick} onContextMenu={onContextMenu} title={help}>
      <span className="ft-chevron">{folder !== undefined && <Icon name={folder ? 'chevron.down' : 'chevron.right'} size={9} />}</span>
      <Icon name={icon} style={{ color: folder !== undefined ? 'var(--accent)' : 'var(--secondary)' }} />
      <span className="ellipsis flex1">{name}</span>
      {readOnly && <ReadOnlyMark why={READ_ONLY_WHY} />}
      {edited && <span className="edited-dot" />}
    </div>
  )
}

const SDK = 'sdk:'

const SDK_LOG = SDK + '/log'

/** What the last "build SDK" returned: the files of share/tsugumi/api/ by
 *  their shown name, or the build failure and its log. Held only while the
 *  editor is open. */
type SdkState = { building: boolean, files?: { id: string, name: string, text: string }[], failure?: string, log?: string, truncated?: boolean }

export function sdkBuild(result: R.EvaluateNixResultT): SdkState {
  if (result.failure) return { building: false, failure: sOpt(result.failure.diagnostic) ?? D.FailureKind[result.failure.kind], log: sOpt(result.log) }
  const directory = 'share/tsugumi/api/'
  const decoder = new TextDecoder()
  const files = result.files.flatMap(file => {
    const fullPath = s(file.path)
    if (!fullPath.startsWith(directory)) return []
    const name = fullPath.slice(directory.length)
    return [{ id: SDK + name, name, text: decoder.decode(Uint8Array.from(file.content)) }]
  })
  return { building: false, files, truncated: result.truncated }
}

/** File tree, tabs and editor for a definition's sources, `_outputs.fbs` and
 *  `default.nix`, with formatting, errors in place and the Card's generated
 *  API (the "SDK" section: what the builder placed under share/tsugumi/api/).
 *  The open files, the shown one and the expanded folders live on the model,
 *  so switching categories or applying keeps them. */
function SourceCategory({ model }: { model: CardEditorModel }) {
  useObserve(model, prefs)
  const session = model.session
  const prefix = session.definitionDir(model.cardKey) ?? ''
  const files = model.files
  const [showNew, setShowNew] = useState(false)
  const [renaming, setRenaming] = useState<string>()
  const [formatting, setFormatting] = useState(false)
  const [formatMessage, setFormatMessage] = useState<string>()
  const [formatMarkers, setFormatMarkers] = useState<EditorMarker[]>([])
  const [sdk, setSdk] = useState<SdkState>({ building: false })
  const shown = model.shownFile

  useEffect(() => {
    if (shown === undefined) {
      const f = files[0]
      if (f) model.openFile(f)
    }
    // eslint-disable-next-line react-hooks/exhaustive-deps
  }, [])

  // Reads the shown file (again after a reload).
  useEffect(() => {
    setFormatMarkers([])
    setFormatMessage(undefined)
    if (shown && !shown.startsWith(SDK) && model.files.includes(shown)) void model.text(shown).catch(() => {})
    // eslint-disable-next-line react-hooks/exhaustive-deps
  }, [shown, model.generation])

  // Build the saved Card's API derivation with the current wiring.
  const buildSdk = async () => {
    const rpc = session.rpc
    if (!rpc || sdk.building) return
    setSdk({ building: true })
    try {
      const result = await rpc.evaluateNix(path(model.cardKey), '(import ./. { inherit params inputs; }).api or null', { build: true, atRev: session.rev })
      setSdk(sdkBuild(result))
    } catch (e) {
      setSdk({ building: false, failure: rpcErrorText(e) })
    }
  }

  const canFormat = (p: string) => /[^/]\.(json|nix)$/.test(p)

  const format = async (p: string) => {
    const rpc = session.rpc
    const source = model.loadedText(p)
    if (!rpc || !canFormat(p) || source === undefined || formatting) return
    setFormatting(true)
    try {
      const r = await hostCall<H.FileFormatResultT>(H.RequestPayload.FileFormatRequest,
        new H.FileFormatRequestT(p, source), H.ReplyPayload.FileFormatResult)
      if (!r.diagnostics.length) {
        model.setText(p, s(r.text))
        setFormatMessage(L('整形しました'))
        setFormatMarkers([])
      } else {
        setFormatMarkers(r.diagnostics.map((d) => ({ offset: d.offset ?? 0n, message: s(d.message) })))
        setFormatMessage(L('構文エラーがあります（テキストは変更していません）'))
      }
    } catch (e) {
      setFormatMessage(e instanceof RPCFailure && e.kind === D.FailureKind.unsupported ? e.diagnostic ?? L('この形式の整形には対応していません') : rpcErrorText(e))
    }
    setFormatting(false)
  }

  const menu = (e: React.MouseEvent, n: FileNode) => showMenu(e, [
    { label: L('開く'), action: () => model.openFile(n.path) },
    { label: L('名前を変更…'), action: () => setRenaming(n.path) },
    { label: L('削除'), destructive: true, action: () => { model.removeFile(n.path); model.closeFile(n.path) } },
  ])

  const tree = (nodes: FileNode[], depth: number): ReactNode[] => nodes.flatMap((n) => {
    if (n.children) {
      const expanded = !model.collapsedFolders.has(n.path)
      return [
        <FileRow key={n.path} name={n.name} icon={expanded ? 'folder.fill' : 'folder'} depth={depth} folder={expanded} selected={false}
          onClick={() => model.update((m) => { if (expanded) m.collapsedFolders.add(n.path); else m.collapsedFolders.delete(n.path) })} />,
        ...(expanded ? tree(n.children, depth + 1) : []),
      ]
    }
    return [
      <FileRow key={n.path} name={n.name} icon={fileIcon(n.name)} depth={depth} selected={shown === n.path} edited={model.isEdited(n.path)}
        onClick={() => model.openFile(n.path)} onContextMenu={(e) => menu(e, n)} help={n.path} />,
    ]
  })

  const sdkName = (f: string) => f === SDK_LOG ? L('ビルドログ') : sdk.files?.find((file) => file.id === f)?.name ?? f.split('/').pop() ?? f
  const displayName = (f: string) => (f.startsWith(SDK) ? sdkName(f) : f).split('/').pop() ?? f

  const header = (p: string, generatedFile: boolean) => {
    const rel = generatedFile ? sdkName(p) : p.slice(prefix.length)
    const parts = rel.split('/')
    return (
      <div className="src-head">
        <Icon name={generatedFile ? 'lock.doc' : fileIcon(p)} className="secondary" />
        <span className="callout mono headline">{parts[parts.length - 1] ?? rel}</span>
        <span className="caption secondary row center gap4 ellipsis">
          {model.definitionId}
          {parts.slice(0, -1).map((x, i) => <span key={i} className="row center gap4"><Icon name="chevron.right" size={8} />{x}</span>)}
        </span>
        {generatedFile && <ReadOnlyMark why={READ_ONLY_WHY} />}
        {model.created.has(p) ? <span className="caption2" style={{ color: 'var(--orange)' }}>{L('新規')}</span>
          : model.isEdited(p) ? <span className="caption2" style={{ color: 'var(--orange)' }}>{L('未適用')}</span> : null}
        <span className="spacer" />
        {formatMessage && <span className="caption secondary ellipsis">{formatMessage}</span>}
        {!generatedFile && canFormat(p) && (
          <Button small disabled={formatting || model.loadedText(p) === undefined} help={L('ソースコードを整形（{0}）', prefs.label('formatSource'))}
            onClick={() => void format(p)}>{L('整形')}</Button>
        )}
      </div>
    )
  }

  let pane: ReactNode
  if (shown?.startsWith(SDK)) {
    const text = shown === SDK_LOG ? sdk.log : sdk.files?.find((file) => file.id === shown)?.text
    pane = (
      <>
        {header(shown, true)}
        {text !== undefined ? (
          <CodeEditor text={text} language={shown === SDK_LOG ? undefined : shown.split('.').pop()} editable={false} documentId={shown} className="src-editor" />
        ) : (
          <Empty title={L('SDK をビルドすると表示されます')} icon="doc.text" />
        )}
      </>
    )
  } else if (shown && model.files.includes(shown)) {
    const markers = [
      ...(session.resolution.get(model.cardKey)?.diagnostics ?? []).filter((d) => d.path === shown).map((d) => ({ offset: d.offset ?? 0n, message: d.message })),
      ...formatMarkers,
    ]
    const text = model.loadedText(shown)
    const load = model.loads.get(shown)
    pane = (
      <>
        {header(shown, false)}
        {text !== undefined ? (
          <CodeEditor text={text} language={shown.split('.').pop()} markers={markers} documentId={shown} revealLine={model.sourceLine} className="src-editor"
            onChange={(t) => {
              model.setText(shown, t)
              if (formatMarkers.length) setFormatMarkers([])
            }} />
        ) : load?.state === 'failed' ? (
          // Never an editable empty file: the content is unknown.
          <Empty title={L('ファイルを読み込めませんでした')} icon="exclamationmark.triangle" description={<span className="wrap-pre">{L('内容が不明なため、編集・名前変更・保存はできません。\n{0}', load.error)}</span>}>
            <Button onClick={() => void model.text(shown).catch(() => {})}>{L('再試行')}</Button>
          </Empty>
        ) : (
          <div className="center-fill col gap8"><Spinner /><span className="secondary">{L('読み込んでいます…')}</span></div>
        )}
        {markers.length > 0 && (
          <div className="src-markers">
            {markers.map((m, i) => <span key={i} className="label caption selectable" style={{ color: 'var(--red)' }}><Icon name="xmark.octagon" />{m.message}</span>)}
          </div>
        )}
      </>
    )
  } else {
    pane = <Empty title={L('ファイルを選んでください')} icon="doc.text" />
  }

  const editor = (
    <div key="editor" className="src-pane" onKeyDown={(e) => {
      if (e.nativeEvent.isComposing || !shown || shown.startsWith(SDK) || !canFormat(shown)) return
      if (prefs.action(e.nativeEvent, false) === 'formatSource') {
        e.preventDefault()
        e.stopPropagation()
        void format(shown)
      }
    }}>
      {model.openFiles.length > 1 && (
        <div className="src-tabs" role="tablist">
          {model.openFiles.map((f) => (
            <div key={f} role="tab" aria-selected={shown === f} className={`src-tab${shown === f ? ' shown' : ''}`} title={f} onClick={() => model.openFile(f)}>
              <Icon name={f.startsWith(SDK) ? 'lock.doc' : fileIcon(f)} size={11} />
              <span className="caption ellipsis">{displayName(f)}</span>
              {model.isEdited(f) && <span className="edited-dot" title={L('未適用の変更')} />}
              <button type="button" className="src-tab-close" title={L('タブを閉じる（内容は保持されます）')} aria-label={L('タブを閉じる')}
                onClick={(e) => { e.stopPropagation(); model.closeFile(f) }}>
                <Icon name="xmark" size={8} />
              </button>
            </div>
          ))}
        </div>
      )}
      {pane}
    </div>
  )

  return (
    <div className="src-view">
      <HSplit sizes={[220, null]} min={[170, 320]} storageKey="tsugumi.sourceSplit">
          {[
            <div key="files" className="src-files">
              <div className="scroll flex1 src-tree">
                {tree(fileTree(files.map((f) => f.slice(prefix.length)), prefix), 0)}
                {model.kind === 'code' && (
                  <>
                    <div className="src-section caption row center gap4">
                      <span className="spacer">{L('SDK')}</span>
                      <Button small disabled={sdk.building || !session.rpc} onClick={() => void buildSdk()}
                        help={L('保存済みの定義と現在の接続で SDK をビルドし、share/tsugumi/api/ のファイルを表示します')}>
                        {sdk.building ? L('ビルドしています…') : L('SDK をビルド')}
                      </Button>
                    </div>
                    {sdk.failure !== undefined && (
                      <>
                        <div className="caption selectable pad6 wrap-pre" style={{ color: 'var(--red)' }}>{L('ビルドできませんでした: {0}', sdk.failure)}</div>
                        {sdk.log && (
                          <FileRow name={L('ビルドログ')} icon="doc.text" depth={0} selected={shown === SDK_LOG} readOnly onClick={() => model.openFile(SDK_LOG)} />
                        )}
                      </>
                    )}
                    {sdk.truncated && <div className="caption pad6">{L('出力の上限に達したため、一部のファイルのみ表示しています')}</div>}
                    {sdk.files?.length === 0 && (
                      <div className="caption pad6">{L('ビルドで生成された SDK ファイルはありません')}</div>
                    )}
                    {sdk.files?.map((file) => (
                      <FileRow key={file.id} name={file.name} icon="lock.doc" depth={0} selected={shown === file.id} readOnly help={file.name} onClick={() => model.openFile(file.id)} />
                    ))}
                  </>
                )}
              </div>
              <div className="row gap4 pad6 border-top">
                <Button kind="borderless" iconOnly icon="plus" help={L('ファイルを作成')} onClick={() => setShowNew(true)} />
                <Button kind="borderless" iconOnly icon="minus" help={L('表示中のファイルを削除')} disabled={!shown || shown.startsWith(SDK)}
                  onClick={() => { if (shown && !shown.startsWith(SDK)) { model.removeFile(shown); model.closeFile(shown) } }} />
              </div>
            </div>,
            editor,
          ]}
        </HSplit>
      {showNew && <Prompt title={L('ファイルを作成')} initial="src/" placeholder={L('パス（例: src/util.py）')} confirm={L('作成')} onCancel={() => setShowNew(false)}
        onConfirm={(v) => { model.createFile(v); model.openFile(prefix + v) }} />}
      {renaming && <Prompt title={L('名前を変更')} initial={renaming.slice(prefix.length)} placeholder={L('新しいパス')} confirm={L('変更')} onCancel={() => setRenaming(undefined)}
        onConfirm={(v) => {
          const from = renaming
          void model.rename(from, v).then((ok) => {
            if (!ok) return
            model.closeFile(from)
            model.openFile(prefix + v)
          })
        }} />}
    </div>
  )
}
