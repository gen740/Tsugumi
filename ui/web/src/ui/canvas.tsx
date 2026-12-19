// Workbench overlays hosted above the independently mounted workflow surface.
import { ReactNode, useLayoutEffect, useRef, useState } from 'react'
import { createPortal } from 'react-dom'
import { InlineParamEdit } from '../model/revisionEdit'
import { RevisionEditNotice } from './revisionEdit'
import { app } from '../model/app'
import { HelperBirds } from './helperBirds'
import { WritingPanels } from './writingPanel'
import { canvasFor } from '../model/canvas'
import { type Pt } from '../model/canvasKit'
import { key } from '../model/documentValues'
import { ProjectSession } from '../model/session'
import { NOTE_COLORS } from '../model/cardDefinition'
import { Workspace, WorkflowTab } from '../model/workspace'
import { arr, dbl, get, J, JObj, obj, real, str } from '../../shared/json'
import { showLog } from './actions'
import { BatchInvocations } from './batchInvocations'
import { Button, Segmented, Sheet, showMenu, Stepper, TextField, Toggle } from './controls'
import { Markdown } from './markdown'
import { L } from '../i18n'
import { TemplatePicker, type TemplatePlacement } from './cardTemplates'
import { type CanvasOverlay, mountCanvas } from './dom/canvas'
import { noteColor, tint } from './dom/annotations'
export { cardMenu } from './dom/canvas'

export function GraphCanvas({ workspace, session, tab }: { workspace: Workspace; session: ProjectSession; tab: WorkflowTab }) {
  const cv = canvasFor(session, tab)
  const root = useRef<HTMLDivElement>(null)
  const [templatePlacement, setTemplatePlacement] = useState<TemplatePlacement>()
  const [overlay, setOverlay] = useState<CanvasOverlay>()
  useLayoutEffect(() => mountCanvas(root.current!, {
    workspace, session, tab, menu: showMenu, template: setTemplatePlacement, overlay: setOverlay,
  }), [workspace, session, tab])

  const scene = overlay?.scene
  const scope = tab.scope
  const screen = (p: Pt) => cv.screen(p)
  const z = cv.camera.zoom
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
