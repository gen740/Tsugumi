import { useState } from 'react'
import { L } from '../i18n'
import { ProjectSession } from '../model/session'
import { R, s, rpcErrorText } from '../wire/rpc'
import { Button } from './controls'

export function BrokenArtifactPrompt({ session, artifact, onOpen, onCancel, onDeleted }: {
  session: ProjectSession; artifact: R.ArtifactInfoT
  onOpen: () => void; onCancel: () => void; onDeleted: () => void
}) {
  const [busy, setBusy] = useState(false)
  const [error, setError] = useState<string>()
  const title = L('壊れています。開きますか？削除しますか？')
  return <div role="alertdialog" aria-label={title} className="confirm">
    <strong>{title}</strong>
    <p>{L('削除すると、実行 {0} の成果物がすべて削除されます。元に戻せません。', s(artifact.runId))}</p>
    <div className="row gap8">
      <Button disabled={busy} onClick={onOpen}>{L('開く')}</Button>
      <Button kind="danger" disabled={busy || session.runActive || !session.connected} onClick={() => {
        setBusy(true)
        void session.deleteRunCategory(s(artifact.runId), R.RunRecordCategory.Artifacts)
          .then(onDeleted).catch(e => setError(rpcErrorText(e))).finally(() => setBusy(false))
      }}>{L('削除')}</Button>
      <Button disabled={busy} onClick={onCancel}>{L('キャンセル')}</Button>
    </div>
    {error && <p role="alert">{error}</p>}
  </div>
}
