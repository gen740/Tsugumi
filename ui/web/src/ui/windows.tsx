import type { Workspace } from '../model/workspace'
import { canvasFor } from '../model/canvas'
// Detail windows (Card settings, history, artifacts, ...) floating inside the
// page: movable, resizable, stacked; each one shows one project's session.
import { app, DetailWindow } from '../model/app'
import { useObserve } from '../model/observable'
import { CardSettingsEditor } from './cardSettings'
import { ChatPanel } from './chat'
import { CardArtifactsView } from './history'
import { ProjectCardViews } from './cardViews'
import { Icon } from './icons'
import { CardDatabaseView, WorkflowSettingsView } from './projectViews'
import { ApplicationSettings } from './settings'
import { VersionTreeView } from './versions'
import { L } from '../i18n'
import { EvidenceView } from './evidence'

function title(w: DetailWindow): string {
  const s = w.session
  const name = (k: string) => s?.displayName(k) ?? k
  switch (w.what.kind) {
    case 'card': return L('Card 設定 · {0}', name(w.what.card))
    case 'definitions': return L('Card 定義')
    case 'versions': return L('版の履歴')
    case 'evidence': return L('根拠の記録')
    case 'executions': return L('実行履歴 · {0}', name(w.what.card))
    case 'artifacts': return L('成果物 · {0}', name(w.what.card))
    case 'workflowSettings': return L('Workflow 設定 · {0}', s?.scopeName([]) ?? '')
    case 'chat': return L('チャット')
    case 'appSettings': return L('設定')
  }
}

function Content({ w }: { w: DetailWindow }) {
  const s = w.session
  const close = () => app.closeWindow(w.id)
  const what = w.what
  if (what.kind === 'appSettings') return <ApplicationSettings />
  if (!s) return null
  switch (what.kind) {
    case 'card': return <CardSettingsEditor session={s} card={what.card} initial={what.category} file={what.file} onClose={close} />
    case 'definitions': return <CardDatabaseView session={s} definition={what.definition} />
    case 'versions': return <VersionTreeView session={s} />
    case 'evidence': return <EvidenceView session={s} href={what.href} />
    case 'executions': return <CardSettingsEditor session={s} card={what.card} initial="executions" onClose={close} />
    case 'artifacts': return <CardArtifactsView session={s} cardKey={what.card} />
    case 'workflowSettings': return <WorkflowSettingsView session={s} />
    case 'chat': return <ChatPanel session={s} chat={app.chat(s)} detached />
  }
}

function FloatingWindow({ w }: { w: DetailWindow }) {
  useObserve(w.session)
  const drag = (e: React.PointerEvent, resize: boolean) => {
    if (e.button !== 0) return
    e.preventDefault()
    const x0 = e.clientX, y0 = e.clientY
    const start = { x: w.x, y: w.y, width: w.width, height: w.height }
    const move = (m: PointerEvent) => {
      const dx = m.clientX - x0, dy = m.clientY - y0
      if (resize) app.moveWindow(w.id, { width: Math.max(360, start.width + dx), height: Math.max(240, start.height + dy) })
      else app.moveWindow(w.id, { x: Math.max(-start.width + 80, Math.min(window.innerWidth - 80, start.x + dx)), y: Math.max(0, Math.min(window.innerHeight - 40, start.y + dy)) })
    }
    const up = () => {
      window.removeEventListener('pointermove', move)
      window.removeEventListener('pointerup', up)
      document.body.classList.remove('dragging-window')
    }
    document.body.classList.add('dragging-window')
    window.addEventListener('pointermove', move)
    window.addEventListener('pointerup', up)
  }
  const front = app.frontWindow?.id === w.id
  return (
    <div className={`float-window${front ? ' front' : ''}`} style={{ left: w.x, top: w.y, width: w.width, height: w.height, zIndex: w.z }}
      data-window={w.id} onPointerDownCapture={() => app.focusWindow(w.id)} role="dialog" aria-label={title(w)}>
      <div className="float-title" onPointerDown={(e) => drag(e, false)} onDoubleClick={() => app.moveWindow(w.id, {
        x: 20, y: 20, width: window.innerWidth - 40, height: window.innerHeight - 40,
      })}>
        <div className="traffic">
          <button type="button" className="traffic-close" aria-label={L('閉じる')} title={L('閉じる（⌘W の代わりに Esc）')} onPointerDown={(e) => e.stopPropagation()} onClick={() => app.closeWindow(w.id)}>
            <Icon name="xmark" size={8} />
          </button>
        </div>
        <span className="float-title-text">{title(w)}</span>
        {w.session && <span className="float-subtitle">{w.session.scopeName([])}</span>}
      </div>
      <div className="float-body"><Content w={w} /></div>
      <div className="float-resize" onPointerDown={(e) => drag(e, true)} />
    </div>
  )
}

export function WindowHost({ workspace }: { workspace: Workspace }) {
  useObserve(app, workspace)
  return <>
    {app.windows.map((w) => <FloatingWindow key={w.id} w={w} />)}
    {[...app.sessions.values()].map(session => <ProjectCardViews key={session.key} session={session}
      canvas={workspace.session === session && workspace.active ? canvasFor(session, workspace.active) : undefined} />)}
  </>
}
