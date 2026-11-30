// Card settings: a local working copy of one Card's settings (its
// `_card.json`), metadata and sources. Nothing reaches the project until
// "Apply". Every Card has its own definition folder, so what is edited here is
// this Card only (inside a Card in Card: the Card of the external, this
// project's copy).
import { recordSettings } from '../model/cardFields'
import { nextInputName } from '../model/names'
import { ReactNode, useEffect, useLayoutEffect, useRef, useState } from 'react'
import * as H from '../../shared/gen/tsugumi/host'
import { useObserve } from '../model/observable'
import { prefs } from '../model/prefs'
import { portTypeName, CardKey, PortInfo } from '../model/documentValues'
import { ProjectSession } from '../model/session'
import { CardEditorModel } from '../model/cardEditor'
import { GeneralCategory } from './cardGeneralSettings'
import { SourceCategory } from './cardSources'
import { CardComment, commentDone } from '../model/cardComments'
import { CardEditorCategory, CATEGORY } from '../model/workspace'
import { BFBS } from '../../shared/bfbs'
import { arr, clone, get, isObj, J, JObj, obj, str } from '../../shared/json'
import { s, sOpt, rpcErrorText } from '../wire/rpc'
import { CardNodeView } from './cardNode'
import { Button, Confirm, Disclosure, Empty, Form, Row, Section, Select, Spinner, TextField, Value } from './controls'
import { CardArtifactsView, CardExecutionView } from './history'
import { CardLogView, DependenciesCategory } from './cardLog'
import { Icon } from './icons'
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
