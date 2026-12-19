import { L } from '../i18n'
import type { RevisionEdit } from '../model/revisionEdit'
import { useObserve } from './useObserve'
import { Button } from './controls'

export function RevisionEditNotice({ edit, text, overwrite, reload }: { edit: RevisionEdit; text: () => string; overwrite: () => void; reload: () => void }) {
  useObserve(edit)
  return <div className="col gap6">
    {edit.conflictRev !== undefined && <>
      <span className="callout" style={{ color: 'var(--orange)' }}>{L('編集中に別の変更が保存されました。上書きするか、編集内容を保持して最新版を読み込んでください。')}</span>
      <div className="row gap8">
        <Button disabled={edit.applying} onClick={overwrite}>{L('上書き')}</Button>
        <Button disabled={edit.applying} onClick={() => edit.keepAndReload(text(), reload)}>{L('編集内容を保持して再読込')}</Button>
      </div>
    </>}
    {edit.error && <span className="callout selectable" style={{ color: 'var(--red)' }}>{edit.error}</span>}
    {edit.keptText !== undefined && <details><summary>{L('再適用のために保持した編集内容')}</summary><pre className="selectable" style={{ maxHeight: 140, overflow: 'auto' }}>{edit.keptText}</pre></details>}
  </div>
}
