// The page's presenter of checkpoints: a system notification when the browser
// allows it, otherwise a note in the page. Either way a click shows the
// checkpoint Card and its run.
import { useEffect, useState } from 'react'
import { canvasFor } from '../model/canvas'
import { type CheckpointNotice, noticeSubtitle, onCheckpoint, presentCheckpoint } from '../model/checkpoints'
import { path } from '../model/documentValues'
import type { Workspace } from '../model/workspace'
import { Button } from './controls'
import { Icon } from './icons'
import { viewFrames } from './cardViews'
import { L } from '../i18n'

/** Shows the checkpoint's Card selected on its canvas and its run's log. */
export function revealCheckpoint(workspace: Workspace, notice: CheckpointNotice) {
  const session = workspace.session
  if (!session || session.dir !== notice.dir) return
  const { card, invocation, run } = notice.checkpoint
  workspace.openTab(path(card).slice(0, -1))
  const tab = workspace.active
  if (!tab) return
  tab.setSelection([card])
  requestAnimationFrame(() => canvasFor(session, tab).reveal(card))
  // A view's own notification shows the view.
  const view = notice.view ? session.liveViews.get(notice.view) : undefined
  if (view) {
    viewFrames.update(viewFrames.frame(view, 0), { minimized: false })
    return
  }
  workspace.showLog(card, undefined, invocation, run)
}

export function CheckpointNotices({ workspace }: { workspace: Workspace }) {
  const [notes, setNotes] = useState<CheckpointNotice[]>([])
  const [permission, setPermission] = useState(() => typeof Notification === 'undefined' ? undefined : Notification.permission)
  useEffect(() => onCheckpoint((notice) => {
    // Only the page showing the project; another page has its own.
    if (workspace.session?.dir !== notice.dir) return
    presentCheckpoint(notice, () => revealCheckpoint(workspace, notice),
      () => setNotes((previous) => [...previous.slice(-4), notice]))
  }), [workspace])
  if (!notes.length) return null
  const dismiss = (notice: CheckpointNotice) => setNotes((items) => items.filter((item) => item !== notice))
  return (
    <aside className="checkpoint-notices" aria-label={L('チェックポイント')} aria-live="polite">
      {notes.map((notice) => (
        <div key={`${notice.checkpoint.run}/${notice.checkpoint.card}/${notice.checkpoint.invocation}`} className="checkpoint-notice">
          <button type="button" className="checkpoint-notice-body" onClick={() => { dismiss(notice); revealCheckpoint(workspace, notice) }}>
            <Icon name="flag" />
            <span className="checkpoint-notice-text">
              <strong>{notice.checkpoint.title}</strong>
              <span className="secondary caption">{noticeSubtitle(notice)}</span>
              {notice.checkpoint.body && <span>{notice.checkpoint.body}</span>}
            </span>
          </button>
          <Button kind="borderless" small iconOnly icon="xmark" help={L('閉じる')} onClick={() => dismiss(notice)} />
        </div>
      ))}
      {permission === 'default' && (
        <Button small onClick={() => void Notification.requestPermission().then(setPermission).catch(() => {})}>
          {L('ブラウザの通知で知らせる…')}
        </Button>
      )}
    </aside>
  )
}
