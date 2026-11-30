// Card settings: a local working copy of one Card's settings (its
// `_card.json`), metadata and sources. Nothing reaches the project until
// "Apply". Every Card has its own definition folder, so what is edited here is
// this Card only (inside a Card in Card: the Card of the external, this
// project's copy).
import { ReactNode, useEffect, useLayoutEffect, useRef, useState } from 'react'
import { useObserve } from '../model/observable'
import { prefs } from '../model/prefs'
import { CardKey } from '../model/documentValues'
import { ProjectSession } from '../model/session'
import { CardEditorModel } from '../model/cardEditor'
import { GeneralCategory } from './cardGeneralSettings'
import { BoundaryCategory, PortsCategory } from './cardPortSettings'
import { SourceCategory } from './cardSources'
import { CardComment, commentDone } from '../model/cardComments'
import { CardEditorCategory, CATEGORY } from '../model/workspace'
import { arr, get, isObj, obj, str } from '../../shared/json'
import { CardNodeView } from './cardNode'
import { Button, Confirm, Disclosure, Empty, Spinner, TextField } from './controls'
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
