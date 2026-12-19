import { rpcErrorText } from '../wire/rpc'
// Left column: workflow hierarchy, new Cards (each with a definition folder
// of its own, copied from the projects in externals) and the Cards shown in
// the current scope.
import { useEffect, useLayoutEffect, useRef, useState } from 'react'
import { api, FolderListing } from '../api'
import { app } from '../model/app'
import type { ProjectSession } from '../model/session'
import type { Workspace, WorkflowTab } from '../model/workspace'
import { dropPoint, mountSidebar } from './dom/sidebar'
import { Button, showMenu, Sheet, Spinner, TextField } from './controls'
import { Icon } from './icons'
import { L } from '../i18n'


export function WorkbenchSidebar({ workspace, session, tab }: { workspace: Workspace; session: ProjectSession; tab: WorkflowTab }) {
  const root = useRef<HTMLDivElement>(null)
  const [importing, setImporting] = useState(false)
  const [importError, setImportError] = useState<string>()
  useLayoutEffect(() => mountSidebar(root.current!, session, tab, workspace, showMenu, () => setImporting(true)),
    [session, tab, workspace])
  return (
    <div className="sidebar">
      <div className="sidebar-scroll" ref={root} />
      <div className="sidebar-footer">
        <Button kind="borderless" iconOnly icon="point.3.connected.trianglepath.dotted" help={L('版の履歴（git）')} guide="versions"
          onClick={() => app.openWindow(session, { kind: 'versions' })} />
        <Button kind="borderless" iconOnly icon="gearshape" help={L('このプロジェクトの設定（設定ウインドウの「このプロジェクト」）')} guide="project_settings"
          onClick={() => app.openWindow(session, { kind: 'workflowSettings' })} />
      </div>
      {importing && (
        <FolderPicker message={L('取り込む Tsugumi のプロジェクト（tsugumi.json のあるフォルダ）を選んでください。externals にコピーされ、元のフォルダとは連動しません。')}
          requireProject confirmLabel={L('取り込む')} onClose={() => setImporting(false)}
          onPick={async (folder) => {
            setImporting(false)
            try {
              tab.setSelection([await session.importProject(folder, tab.scope, dropPoint(session, tab))])
            } catch (e) {
              setImportError(rpcErrorText(e))
            }
          }} />
      )}
      {importError && (
        <Sheet onClose={() => setImportError(undefined)} width={420}>
          <div className="confirm">
            <div className="confirm-title">{L('取り込めませんでした')}</div>
            <div className="secondary selectable">{importError}</div>
            <div className="row end"><Button kind="prominent" onClick={() => setImportError(undefined)}>OK</Button></div>
          </div>
        </Sheet>
      )}
    </div>
  )
}

/** Browses folders on the host (the web counterpart of the open panel). */
export function FolderPicker({ initial, message, onPick, onPickMultiple, onClose, allowCreate, requireProject, confirmLabel }: {
  initial?: string; message: string; onClose: () => void; allowCreate?: boolean; requireProject?: boolean
  /** The choose button's title (an open panel's prompt). */
  confirmLabel?: string
} & ({ onPick: (path: string) => void; onPickMultiple?: never } | { onPick?: never; onPickMultiple: (paths: string[]) => void })) {
  const [listing, setListing] = useState<FolderListing>()
  const [error, setError] = useState<string>()
  const [typed, setTyped] = useState('')
  const [newFolder, setNewFolder] = useState<string | null>(null)
  const [selected, setSelected] = useState<string[]>([])
  const toggle = (folder: string) => setSelected(current => current.includes(folder) ? current.filter(p => p !== folder) : [...current, folder])
  const load = async (p?: string) => {
    try {
      const l = await api<FolderListing>(`/api/fs${p ? `?path=${encodeURIComponent(p)}` : ''}`)
      setListing(l)
      setTyped(l.path)
      setError(undefined)
    } catch (e) {
      setError(rpcErrorText(e))
    }
  }
  useEffect(() => {
    void load(initial)
  }, [initial])
  const can = !!listing && (!requireProject || listing.project)
  return (
    <Sheet onClose={onClose} width={560}>
      <div className="sheet-body">
        <div className="headline">{message}</div>
        <form className="row gap8" onSubmit={(e) => { e.preventDefault(); void load(typed) }}>
          <Button iconOnly icon="chevron.backward" help={L('上のフォルダ')} disabled={!listing?.parent} onClick={() => listing?.parent && void load(listing.parent)} />
          <TextField value={typed} onChange={setTyped} mono style={{ flex: 1 }} />
          <Button type="submit">{L('移動')}</Button>
        </form>
        <div className="list bordered" style={{ height: 300 }}>
          {!listing && !error && <Spinner />}
          {listing?.entries.map((e) => (
            <div key={e.name} className="list-row clickable" onDoubleClick={() => (e.project && requireProject && onPick ? onPick(`${listing.path}/${e.name}`) : void load(`${listing.path}/${e.name}`))}
              onClick={() => void load(`${listing.path}/${e.name}`)}>
              {onPickMultiple && <input type="checkbox" aria-label={`${L('選択')}: ${e.name}`} checked={selected.includes(`${listing.path.replace(/\/$/, '')}/${e.name}`)}
                onClick={event => event.stopPropagation()} onDoubleClick={event => event.stopPropagation()}
                onChange={() => toggle(`${listing.path.replace(/\/$/, '')}/${e.name}`)} />}
              <Icon name={e.project ? 'square.stack.3d.up' : 'folder'} style={{ color: e.project ? 'var(--accent)' : 'var(--secondary)' }} />
              <span className="flex1">{e.name}</span>
              {e.project && <span className="caption2 secondary">{L('プロジェクト')}</span>}
            </div>
          ))}
          {listing && listing.entries.length === 0 && <div className="list-row secondary">{L('サブフォルダはありません')}</div>}
        </div>
        {onPickMultiple && <>
          <Button disabled={!listing} onClick={() => listing && toggle(listing.path)}>{listing && selected.includes(listing.path) ? L('このフォルダの選択を解除') : L('このフォルダを追加')}</Button>
          {selected.length > 0 && <div className="list bordered" style={{ maxHeight: 140, overflowY: 'auto' }}>
            {selected.map(folder => <label key={folder} className="list-row gap8">
              <input type="checkbox" checked onChange={() => toggle(folder)} />
              <span className="selectable" style={{ overflowWrap: 'anywhere' }}>{folder}</span>
            </label>)}
          </div>}
        </>}
        {error && <div style={{ color: 'var(--red)' }} className="callout selectable">{error}</div>}
        {requireProject && listing && !listing.project && <div className="caption secondary">{L('tsugumi.json を含むフォルダを選んでください')}</div>}
        <div className="row gap8">
          {allowCreate && (newFolder === null
            ? <Button onClick={() => setNewFolder('')}>{L('新規フォルダ…')}</Button>
            : (
              <form className="row gap8" onSubmit={async (e) => {
                e.preventDefault()
                if (!newFolder || !listing) return
                try {
                  setListing(await api<FolderListing>('/api/fs/mkdir', { parent: listing.path, name: newFolder }))
                  setNewFolder(null)
                } catch (er) {
                  setError(rpcErrorText(er))
                }
              }}>
                <TextField small value={newFolder} onChange={setNewFolder} placeholder={L('フォルダ名')} autoFocus />
                <Button small type="submit" disabled={!newFolder}>{L('作成')}</Button>
              </form>
            ))}
          <span className="spacer" />
          <Button onClick={onClose}>{L('キャンセル')}</Button>
          <Button kind="prominent" disabled={onPickMultiple ? !selected.length : !can} onClick={() => onPickMultiple ? onPickMultiple(selected) : listing && onPick(listing.path)}>{confirmLabel ?? L('選択')}{onPickMultiple && selected.length > 0 ? ` (${selected.length})` : ''}</Button>
        </div>
      </div>
    </Sheet>
  )
}
