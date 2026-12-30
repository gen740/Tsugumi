// Card settings: a local working copy of one Card's settings (its
// `_card.json`), metadata and sources. Nothing reaches the project until
// "Apply". Every Card has its own definition folder, so what is edited here is
// this Card only (inside a Card in Card: the Card of the external, this
// project's copy).
import { ReactNode, useEffect, useLayoutEffect, useRef, useState } from 'react'
import { useObserve } from './useObserve'
import { prefs } from '../model/prefs'
import { CardKey } from '../model/documentValues'
import { ProjectSession } from '../model/session'
import { CardEditorModel } from '../model/cardEditor'
import { CommentsCategory } from './cardCommentSettings'
import { GeneralCategory } from './cardGeneralSettings'
import { BoundaryCategory, PortsCategory } from './cardPortSettings'
import { SourceCategory } from './cardSources'
import { CardEditorCategory, CATEGORY } from '../model/workspace'
import { CardNodeView } from './cardNode'
import { Button, Confirm, Empty, Spinner } from './controls'
import { CardArtifactsView, CardExecutionView } from './history'
import { CardLogView, DependenciesCategory } from './cardLog'
import { Icon } from './icons'
import { L } from '../i18n'
import { RevisionEditNotice } from './revisionEdit'

// history.tsx still imports the type from here.
export type { CardEditorModel }

function categories(m: CardEditorModel): CardEditorCategory[] {
  switch (m.kind) {
    case 'code': return ['general', 'source', 'dependencies', 'ports', 'executions', 'log', 'artifacts', 'notes']
    case 'draft': case 'invalid': return ['general', 'notes']
    case 'subgraph': case 'checkpoint': return ['general', 'ports', 'executions', 'notes']
    default: return ['general', 'ports', 'executions', 'log', 'artifacts', 'notes']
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
  const section = (c: CardEditorCategory) => c === 'dependencies' ? 'source'
    : c === 'artifacts' || c === 'log' ? 'executions' : c
  const category = cats.includes(model.category) ? model.category : 'general'
  const pages = cats.filter(c => section(c) === section(category))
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
        {cats.filter(c => section(c) === c).map((c) => (
          <button key={c} type="button" className={`nav-row${c === section(category) ? ' selected' : ''}`} aria-current={c === section(category)}
            onClick={() => model.update((m) => { m.category = c })}>
            <Icon name={CATEGORY[c].icon} />{c === 'executions' ? L('実行結果') : CATEGORY[c].title}
          </button>
        ))}
      </nav>
      <div className="cse-main">
        {pages.length > 1 && <div className="row gap4 center pad6 border-bottom">
          {pages.map(c => <Button key={c} small pressed={category === c} onClick={() => model.update(m => { m.category = c })}>
            {CATEGORY[c].title}
          </Button>)}
        </div>}
        {/* The preview belongs to General; editors, ports and history use the whole height. */}
        {category === 'general' && <CardPreview session={session} model={model} height={170} />}
        <div className="cse-content">
          {category === 'general' && <GeneralCategory model={model} />}
          {category === 'source' && <SourceCategory model={model} />}
          {category === 'ports' && (model.kind === 'subgraph' ? <BoundaryCategory model={model} /> : <PortsCategory model={model} />)}
          {category === 'log' && <CardLogView session={session} model={model} />}
          {category === 'dependencies' && <DependenciesCategory model={model} />}
          {category === 'executions' && <CardExecutionView session={session} model={model} />}
          {category === 'artifacts' && <CardArtifactsView session={session} cardKey={model.cardKey} model={model} />}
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
