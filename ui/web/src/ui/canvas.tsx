// Workbench overlays hosted above the independently mounted workflow surface.
import { CSSProperties, ReactNode, useEffect, useLayoutEffect, useRef, useState } from 'react'
import { createPortal } from 'react-dom'
import { InlineParamEdit } from '../model/revisionEdit'
import { RevisionEditNotice } from './revisionEdit'
import { app } from '../model/app'
import { HelperBirds } from './helperBirds'
import { WritingPanels } from './writingPanel'
import { canvasFor } from '../model/canvas'
import { CardNodeData, failedStage, markedStages, Pt, Stage, STAGE_INFO, STAGE_STATUS_LABEL, StageItem } from '../model/canvasKit'
import { CardKey, key, portTypeName } from '../model/documentValues'
import { ProjectSession } from '../model/session'
import { definitionIcon, KIND_LABEL, NOTE_COLORS } from '../model/cardDefinition'
import { runStateStage } from '../model/cardRunState'
import { formatDuration } from '../model/format'
import { Workspace, WorkflowTab } from '../model/workspace'
import { arr, dbl, get, J, JObj, obj, real, str } from '../../shared/json'
import { showLog } from './actions'
import { idleText, runText, StageDot } from './cardNode'
import { BatchInvocations } from './batchInvocations'
import { Button, Segmented, Sheet, showMenu, Stepper, TextField, Toggle } from './controls'
import { Icon } from './icons'
import { SECTION_STATUS_LABEL, stageStatusTextColor } from './statusSymbol'
import { Markdown } from './markdown'
import { L } from '../i18n'
import { D } from '../wire/rpc'
import { TemplatePicker, type TemplatePlacement } from './cardTemplates'
import { type CanvasOverlay, type HoverTarget, mountCanvas } from './dom/canvas'
import { noteColor, tint } from './dom/annotations'
export { cardMenu } from './dom/canvas'

export function GraphCanvas({ workspace, session, tab }: { workspace: Workspace; session: ProjectSession; tab: WorkflowTab }) {
  const cv = canvasFor(session, tab)
  const root = useRef<HTMLDivElement>(null)
  const [templatePlacement, setTemplatePlacement] = useState<TemplatePlacement>()
  const [overlay, setOverlay] = useState<CanvasOverlay>()
  const [bubbleSize, setBubbleSize] = useState({ width: 300, height: 120 })
  const bubble = useRef<HTMLDivElement>(null)
  const findField = useRef<HTMLInputElement & HTMLTextAreaElement>(null)
  useLayoutEffect(() => mountCanvas(root.current!, {
    workspace, session, tab, menu: showMenu, template: setTemplatePlacement, overlay: setOverlay,
  }), [workspace, session, tab])

  useEffect(() => {
    if (cv.findText !== undefined) findField.current?.focus()
  }, [cv.findRequest, cv.findText === undefined, !!overlay])

  useLayoutEffect(() => {
    const r = bubble.current?.getBoundingClientRect()
    if (r && (Math.abs(r.width - bubbleSize.width) > 0.5 || Math.abs(r.height - bubbleSize.height) > 0.5)) setBubbleSize({ width: r.width, height: r.height })
  })

  const scene = overlay?.scene
  const scope = tab.scope
  const screen = (p: Pt) => cv.screen(p)
  const focus = () => root.current?.focus({ preventScroll: true })
  const z = cv.camera.zoom
  const shown = overlay?.shown
  return (
    <div ref={root} className="cv-canvas" tabIndex={0} aria-label="Canvas">
      {overlay && scene && <>
        {session.inlineDraft && <div style={{ position: 'absolute', top: 12, left: 12, maxWidth: 520, zIndex: 20 }} onPointerDown={e => e.stopPropagation()}>
          <RevisionEditNotice edit={session.inlineDraft.revision} text={() => session.inlineDraft!.content}
            overwrite={() => void session.finishDraftEdit(true)} reload={() => void session.startDraftEdit(session.inlineDraft!.card, session.inlineDraft!.revision)} />
        </div>}
        {overlay.notes.map(n => createPortal(<Markdown text={n.content} />, n.body, n.id))}
        {overlay.batches.map(k => {
          const batch = session.executionBatch(k)
          if (!batch?.executionList) return null
          const g = scene.geometry(k), origin = screen(scene.origin(k))
          return <div key={k} style={{ position: 'absolute', left: origin.x + (g.outlineRect.x + g.outlineRect.width) * z - 4, top: origin.y + g.outlineRect.y * z - 9 }}>
              <BatchInvocations key={session.currentRunId} session={session} card={k} batch={batch} onLog={(invocation) => showLog(workspace, k, undefined, invocation, session.currentRunId)}
                onHistory={() => app.openWindow(session, { kind: 'card', card: k, category: 'executions' })} />
          </div>
        })}
        <WritingPanels writers={app.chat(session).writers} team={app.chat(session).team} known={(k) => scene.cardKeys.includes(k)} rect={(k) => scene.outlineRect(k)}
          obstacles={() => scene.cardKeys.map((k) => scene.cardRect(k))}
          screen={screen} zoom={z} size={cv.size} />
        <HelperBirds chat={app.chat(session)} known={(k) => scene.cardKeys.includes(k)} rect={(k) => scene.outlineRect(k)} screen={screen} zoom={z} size={cv.size} />

        {shown && (() => {
          const content = hoverContent(session, scope, shown, workspace)
          return (
            <div ref={bubble} className={`cv-bubble-host${content.openLog ? ' takes' : ''}`} style={bubblePosition(overlay.bubbleAt, bubbleSize, cv.size)}
              onPointerDown={(e) => e.stopPropagation()} onDoubleClick={(e) => e.stopPropagation()}>
              <HoverBubble content={content} />
            </div>
          )
        })()}

        {cv.findText !== undefined && (
          <FindBox session={session} keys={scene.cardKeys} text={cv.findText} field={findField}
            onChange={(t) => cv.set('findText', t)}
            onClose={() => {
              cv.set('findText', undefined)
              focus()
            }}
            onPick={(k) => {
              tab.setSelection([k])
              cv.set('findText', undefined)
              cv.reveal(k)
              focus()
            }} />
        )}

        {cv.editingNote && session.note(cv.editingNote) && (
          <NoteEditor session={session} noteId={cv.editingNote} onClose={() => cv.set('editingNote', undefined)} />
        )}
        {cv.editingGroup && session.groups(scope).some((g) => str(g.get('id')) === cv.editingGroup) && (
          <GroupEditor session={session} scope={scope} groupId={cv.editingGroup} onClose={() => cv.set('editingGroup', undefined)} />
        )}
        {templatePlacement && <TemplatePicker session={session} placement={templatePlacement} onClose={() => setTemplatePlacement(undefined)} />}
      </>}
    </div>
  )
}


/** Right below the pointer (its top-left corner just past it), flipped to the
 *  other side where the canvas ends, and kept inside the canvas. */
function bubblePosition(at: Pt, size: { width: number; height: number }, view: { width: number; height: number }): CSSProperties {
  const gap = 14
  let left = at.x + gap
  if (left + size.width > view.width - 6) left = at.x - gap - size.width
  let top = at.y + gap
  if (top + size.height > view.height - 6) top = at.y - gap - size.height
  left = Math.min(Math.max(6, left), Math.max(6, view.width - size.width - 6))
  top = Math.min(Math.max(6, top), Math.max(6, view.height - size.height - 6))
  return { left, top }
}

// ---- Hover details -------------------------------------------------------------------------

export interface BubbleContent {
  title: string
  subtitle: string
  symbol: string
  description?: string
  recording?: CardNodeData['recordingSurface']
  lines?: string[]
  /** A Card's stages with their state and time. */
  stages?: StageItem[]
  facts?: string[]
  status?: string
  statusColor?: string
  problems?: string[]
  warnings?: string[]
  /** What the failed invocation said, whole. */
  failure?: string
  /** Opens the log where the invocation failed. */
  openLog?: () => void
}

/** What a Card's face leaves out: its description, its stages with their
 *  times, its run and the whole failure with a way to the log. */
export function cardHoverContent(d: CardNodeData, details: ReturnType<ProjectSession['cardDetails']>, runId?: string, openLog?: () => void): BubbleContent {
  let status = runText(d) ?? idleText(d)
  if (runId && d.invocation > 0n) status += L('（Run {0} の中でこの Card の {1} 回目の実行）', runId.slice(0, 8), d.invocation)
  // Where it runs, what it waits for, and whether it is working.
  const facts: string[] = []
  if (d.worker) facts.push(L('{0}: {1}', L('実行サービス'), d.worker))
  if (d.activityDetail) facts.push(d.activityDetail)
  if (d.liveness) facts.push(d.liveness)
  const failed = d.state === D.CardState.failed || d.state === D.CardState.blocked
  return {
    title: d.title, subtitle: KIND_LABEL[d.kind], symbol: d.symbol ?? 'xmark.octagon', ...details, status,
    recording: ['draft', 'invalid', 'subgraph'].includes(d.kind) ? undefined : d.recordingSurface ?? 'normal',
    statusColor: failed ? 'var(--stage-failed)' : undefined,
    stages: d.invocation > 0n && d.stage ? markedStages(d.stage, d.state).items : undefined, facts,
    problems: d.errors, warnings: d.warnings, failure: failed ? d.failure : undefined,
    openLog: failed ? openLog : undefined,
  }
}

export function hoverContent(session: ProjectSession, scope: string[], t: HoverTarget, workspace?: Workspace): BubbleContent {
  if (t.kind === 'card') {
    const k = t.k
    const d = session.nodeData(k)
    const st = session.cardStates.get(k)
    const stage: Stage = failedStage(d.stage)?.stage ?? (st ? runStateStage(st) : undefined) ?? Stage.execute
    return cardHoverContent(d, session.cardDetails(k), session.currentRunId,
      workspace ? () => showLog(workspace, k, stage, st?.invocation, session.currentRunId) : undefined)
  }
  const symbol = 'point.topleft.down.to.point.bottomright.curvepath'
  const c = session.connections(scope)[t.i]
  const fc = str(get(c, 'from', 'card')), tc = str(get(c, 'to', 'card'))
  const fp = str(get(c, 'from', 'port')), tp = str(get(c, 'to', 'port'))
  if (!fc || !tc) return { title: L('接続'), subtitle: '', symbol }
  const fk = key([...scope, fc]), tk = key([...scope, tc])
  const out = session.resolution.get(fk)?.outputs.find((p) => p.name === fp)
  const inp = session.resolution.get(tk)?.inputs.find((p) => p.name === tp)
  const label = (card: CardKey, port?: string) => session.displayName(card) + (port === undefined ? '' : `.${port}`)
  const lines = [`${label(fk, fp)}  →  ${label(tk, tp)}`]
  lines.push(L('型: ') + (portTypeName(out) ?? portTypeName(inp) ?? L('未解決')))
  let status = L('この Run ではまだ値が通っていません')
  const st = session.cardStates.get(fk)
  const id = session.currentRunId
  const batch = fp === undefined ? undefined : session.executionWire(fk, fp)
  if (batch?.executionList) status = batch.count === undefined ? L('実行リスト（件数未確定）') : L('実行リスト') + ` ×${batch.count}`
  else if (st && fp !== undefined && st.sentInRun.has(fp) && id) status = L('Run {0} で値が通りました（送信元の最新は実行 #{1}）', id.slice(0, 8), st.invocation)
  return { title: L('接続'), subtitle: '', symbol, lines, status }
}

/** Details shown near the pointer over a Card or a wire. */
export function HoverBubble({ content }: { content: BubbleContent }) {
  return (
    <div className="cv-bubble material">
      <div className="row gap6" style={{ alignItems: 'center' }}>
        <Icon name={content.symbol} className="secondary" />
        <span className="cv-ellipsis" style={{ fontWeight: 600, fontSize: 12 }}>{content.title}</span>
        {content.subtitle && <span className="caption secondary nowrap">{content.subtitle}</span>}
      </div>
      {content.description && <div className="caption wrap-pre">{content.description}</div>}
      {content.recording && (
        <div className="cv-bubble-recording caption">
          <span>{L('入出力保存')}</span><strong>{content.recording === 'normal' ? L('オフ') : L('オン')}</strong>
          {content.recording === 'unrecordedUpstream' && <span className="cv-bubble-upstream">{L('上流オフ')}</span>}
        </div>
      )}
      {content.lines?.map((l, i) => <div key={i} className="caption wrap-pre">{l}</div>)}
      {!!content.stages?.length && (
        <div className="cv-bubble-stages">
          {content.stages.map((item) => (
            <div key={item.stage} className="caption cv-bubble-stage">
              <StageDot status={item.status} size={9} waiting={item.waiting} />
              <span>{STAGE_INFO[item.stage].label}</span>
              <span className="secondary cv-ellipsis" style={{ color: stageStatusTextColor(item.status) }}>{item.waiting && item.status === 'running'
                ? SECTION_STATUS_LABEL.waiting : STAGE_STATUS_LABEL[item.status]}</span>
              <span className="secondary mono-digits" style={{ marginLeft: 'auto' }}>{item.seconds !== undefined ? formatDuration(item.seconds) : '—'}</span>
            </div>
          ))}
        </div>
      )}
      {content.facts?.map((l, i) => <div key={'f' + i} className="caption secondary">{l}</div>)}
      {content.status && <div className="caption secondary" style={{ color: content.statusColor }}>{content.status}</div>}
      {content.problems?.map((p, i) => (
        <div key={'p' + i} className="caption cv-issue" style={{ color: 'var(--stage-failed)' }}><Icon name="xmark.octagon" size={11} /><span className="clamp3">{p}</span></div>
      ))}
      {content.warnings?.map((p, i) => (
        <div key={'w' + i} className="caption cv-issue" style={{ color: 'var(--orange)' }}><Icon name="exclamationmark.triangle" size={11} /><span className="clamp3">{p}</span></div>
      ))}
      {content.failure && <div className="caption mono wrap-pre cv-bubble-failure" style={{ color: 'var(--stage-failed)' }}>{content.failure}</div>}
      {content.openLog && <button type="button" className="cv-bubble-link caption" onClick={content.openLog}>{L('ログの該当箇所を開く')}</button>}
    </div>
  )
}

// ---- Card search (⌘F) -------------------------------------------------------------------------

function FindBox({ session, keys, text, field, onChange, onClose, onPick }: {
  session: ProjectSession; keys: CardKey[]; text: string; field: React.RefObject<HTMLInputElement & HTMLTextAreaElement>
  onChange: (t: string) => void; onClose: () => void; onPick: (k: CardKey) => void
}) {
  const q = text.trim().toLowerCase()
  const matches = q ? keys.filter((k) => session.displayName(k).toLowerCase().includes(q) || k.toLowerCase().includes(q)
    || (session.cardDescription(k) ?? '').toLowerCase().includes(q)) : []
  return (
    <div className="cv-find material" onPointerDown={(e) => e.stopPropagation()} onDoubleClick={(e) => e.stopPropagation()}>
      <div className="row gap6" style={{ alignItems: 'center' }}>
        <Icon name="magnifyingglass" className="secondary" />
        <input ref={field} className="cv-find-field" value={text} placeholder={L('Card を検索（名前・説明）')} spellCheck={false}
          onChange={(e) => onChange(e.target.value)}
          onKeyDown={(e) => {
            e.stopPropagation()
            if (e.key === 'Enter' && !e.nativeEvent.isComposing && matches[0]) onPick(matches[0])
            if (e.key === 'Escape') onClose()
          }} />
        <button type="button" className="cv-icon-button secondary" aria-label={L('閉じる')} onClick={onClose}><Icon name="xmark.circle.fill" /></button>
      </div>
      {matches.slice(0, 8).map((k) => (
        <button key={k} type="button" className="cv-find-item" onClick={() => onPick(k)}>
          <Icon name={definitionIcon(session.cardDefinition(k))} />
          <span className="flex1 cv-ellipsis" style={{ textAlign: 'left' }}>{session.displayName(k)}</span>
          <span className="caption secondary">{KIND_LABEL[session.kind(k)]}</span>
        </button>
      ))}
      {q !== '' && !matches.length && <div className="caption secondary">{L('見つかりません')}</div>}
    </div>
  )
}

// ---- Editors -------------------------------------------------------------------------------

function ColorPicker({ value, onChange }: { value: string; onChange: (c: string) => void }) {
  return (
    <div className="row gap8" style={{ alignItems: 'center' }}>
      <span>{L('色')}</span>
      <Segmented value={value} options={NOTE_COLORS.map((c) => ({ value: c.id, label: c.label }))} onChange={onChange} />
    </div>
  )
}

function EditorButtons({ remove, removeLabel, onClose }: { remove: () => void; removeLabel: string; onClose: () => void }) {
  return (
    <div className="row gap8" style={{ alignItems: 'center' }}>
      <Button kind="destructive" onClick={() => { remove(); onClose() }}>{removeLabel}</Button>
      <span className="flex1" />
      <Button onClick={onClose}>{L('キャンセル')}</Button>
      <Button kind="prominent" type="submit">{L('適用')}</Button>
    </div>
  )
}

function EditorSheet({ title, width, onClose, onApply, children }: { title: string; width: number; onClose: () => void; onApply: () => Promise<boolean>; children: ReactNode }) {
  return (
    <Sheet onClose={onClose} width={width}>
      <form className="sheet-body" onSubmit={(e) => { e.preventDefault(); void onApply().then(ok => { if (ok) onClose() }) }}
        onKeyDown={(e) => {
          if (e.key === 'Enter' && (e.metaKey || e.ctrlKey)) {
            e.preventDefault()
            void onApply().then(ok => { if (ok) onClose() })
          }
        }}>
        <div className="title2">{title}</div>
        {children}
      </form>
    </Sheet>
  )
}

/** Edits a sticky note: Markdown text, color, size. */
function NoteEditor({ session, noteId, onClose }: { session: ProjectSession; noteId: string; onClose: () => void }) {
  const [init] = useState(() => session.note(noteId))
  const [text, setText] = useState(str(get(init, 'text')) ?? '')
  const [color, setColor] = useState(str(get(init, 'color')) ?? 'yellow')
  const [width, setWidth] = useState(dbl(get(init, 'width')) ?? 240)
  const [height, setHeight] = useState(dbl(get(init, 'height')) ?? 120)
  const [fontSize, setFontSize] = useState(dbl(get(init, 'fontSize')) ?? 13)
  const value = () => JSON.stringify([text, color, width, height, fontSize])
  const [edit] = useState(() => { const e = new InlineParamEdit(); e.beginField(value(), session, (session.projectPrefix(session.scopeHolding('notes', noteId) ?? []) ?? '') + 'layout.bin', ['notes', obj([['id', noteId]])], init); return e })
  const reload = () => {
    const n = session.note(noteId)
    const t = str(get(n, 'text')) ?? '', c = str(get(n, 'color')) ?? 'yellow', w = dbl(get(n, 'width')) ?? 240, h = dbl(get(n, 'height')) ?? 120, f = dbl(get(n, 'fontSize')) ?? 13
    setText(t); setColor(c); setWidth(w); setHeight(h); setFontSize(f)
    edit.beginField(JSON.stringify([t, c, w, h, f]), session, (session.projectPrefix(session.scopeHolding('notes', noteId) ?? []) ?? '') + 'layout.bin', ['notes', obj([['id', noteId]])], n)
  }
  const apply = (overwrite = false) => edit.commitField(session, value(), overwrite, n => {
    if (!(n instanceof JObj)) return n
    n.set('text', text)
    n.set('color', color)
    n.set('width', real(width))
    n.set('height', real(height))
    n.set('fontSize', fontSize === 13 ? undefined : real(fontSize))
    return n
  })
  return (
    <EditorSheet title={L('付箋を編集')} width={560} onClose={onClose} onApply={() => apply()}>
      <RevisionEditNotice edit={edit} text={value} overwrite={() => void apply(true).then(ok => { if (ok) onClose() })} reload={reload} />
      <div className="row gap8" style={{ height: 220 }}>
        <TextField multiline mono value={text} onChange={setText} autoFocus style={{ flex: 1, minWidth: 220, height: '100%', resize: 'none', fontSize: 13 }} />
        <div className="cv-note-preview" style={{ background: tint(noteColor(color), 0.2), fontSize: fontSize }}><Markdown text={text} /></div>
      </div>
      <div className="caption secondary">{L('Markdown（見出し・太字・リスト・表・コード）と数式（$…$、$$…$$）を使えます。付箋は実行には参加しません。')}</div>
      <Stepper label={L('文字の大きさ {0}', Math.round(fontSize))} value={fontSize} onChange={setFontSize} min={8} max={48} step={1} />
      <ColorPicker value={color} onChange={setColor} />
      <div className="row gap16">
        <Stepper label={L('幅 {0}', Math.round(width))} value={width} onChange={setWidth} min={120} max={800} step={20} />
        <Stepper label={L('高さ {0}', Math.round(height))} value={height} onChange={setHeight} min={60} max={600} step={20} />
      </div>
      <EditorButtons removeLabel={L('削除')} remove={() => session.removeNote(noteId)} onClose={onClose} />
    </EditorSheet>
  )
}

/** Edits a group: name, members and the outputs shown on the frame. */
function GroupEditor({ session, scope, groupId, onClose }: { session: ProjectSession; scope: string[]; groupId: string; onClose: () => void }) {
  const [init] = useState(() => session.groups(scope).find((g) => str(g.get('id')) === groupId))
  const [name, setName] = useState(str(init?.get('name')) ?? '')
  const [color, setColor] = useState(str(init?.get('color')) ?? 'blue')
  const [members, setMembers] = useState(() => new Set((arr(init?.get('cards')) ?? []).map((c) => str(c)).filter((x): x is string => !!x)))
  const [outputs, setOutputs] = useState(() => new Set((arr(init?.get('outputs')) ?? []).flatMap((o) => {
    const c = str(get(o, 'card')), p = str(get(o, 'port'))
    return c && p ? [`${c}\t${p}`] : []
  })))
  const ids = session.cards(scope).map((c) => str(get(c, 'id'))).filter((x): x is string => !!x)
  const flip = (s: Set<string>, v: string, on: boolean) => {
    const n = new Set(s)
    if (on) n.add(v)
    else n.delete(v)
    return n
  }
  const value = () => JSON.stringify([name, color, [...members].sort(), [...outputs].sort()])
  const [edit] = useState(() => { const e = new InlineParamEdit(); e.beginField(value(), session, (session.projectPrefix(scope) ?? '') + 'layout.bin', ['groups', obj([['id', groupId]])], init); return e })
  const reload = () => {
    const g = session.groups(scope).find(g => str(g.get('id')) === groupId)
    const n = str(g?.get('name')) ?? '', c = str(g?.get('color')) ?? 'blue'
    const m = new Set((arr(g?.get('cards')) ?? []).flatMap(c => str(c) ? [str(c)!] : []))
    const o = new Set((arr(g?.get('outputs')) ?? []).flatMap(o => {
      const c = str(get(o, 'card')), p = str(get(o, 'port')); return c && p ? [`${c}\t${p}`] : []
    }))
    setName(n); setColor(c); setMembers(m); setOutputs(o)
    edit.beginField(JSON.stringify([n, c, [...m].sort(), [...o].sort()]), session, (session.projectPrefix(scope) ?? '') + 'layout.bin', ['groups', obj([['id', groupId]])], g)
  }
  const apply = (overwrite = false) => edit.commitField(session, value(), overwrite, g => {
    if (!(g instanceof JObj)) return g
    g.set('name', name)
    g.set('color', color)
    g.set('cards', [...members].sort())
    const outs: J[] = [...outputs].sort().flatMap((t) => {
      const [c, p] = t.split('\t')
      return c && p && members.has(c) ? [obj([['card', c], ['port', p]])] : []
    })
    g.set('outputs', outs.length ? outs : undefined)
    return g
  })
  return (
    <EditorSheet title={L('グループを編集')} width={600} onClose={onClose} onApply={() => apply()}>
      <RevisionEditNotice edit={edit} text={value} overwrite={() => void apply(true).then(ok => { if (ok) onClose() })} reload={reload} />
      <TextField value={name} onChange={setName} placeholder={L('名前')} autoFocus />
      <ColorPicker value={color} onChange={setColor} />
      <div className="row gap12" style={{ height: 240 }}>
        <div className="col flex1">
          <div className="headline">{L('所属する Card')}</div>
          <div className="cv-list">
            {ids.map((id) => (
              <Toggle key={id} kind="checkbox" checked={members.has(id)} label={session.displayName(key([...scope, id]))}
                onChange={(v) => setMembers((m) => flip(m, id, v))} />
            ))}
          </div>
        </div>
        <div className="col flex1">
          <div className="headline">{L('公開する出力')}</div>
          <div className="cv-list">
            {[...members].sort().flatMap((id) => session.ports(key([...scope, id])).outputs.map((p) => {
              const tag = `${id}\t${p}`
              return (
                <Toggle key={tag} kind="checkbox" checked={outputs.has(tag)} label={`${session.displayName(key([...scope, id]))}.${p}`}
                  onChange={(v) => setOutputs((o) => flip(o, tag, v))} />
              )
            }))}
          </div>
        </div>
      </div>
      <div className="caption secondary">{L('グループは見た目のまとまりです。実行順序は変わらず、解除しても Card は残ります。')}</div>
      <EditorButtons removeLabel={L('グループを解除')} remove={() => session.ungroup(groupId)} onClose={onClose} />
    </EditorSheet>
  )
}
