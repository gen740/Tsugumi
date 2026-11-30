// The Card window's Log and Dependencies categories.
import { useEffect, useState } from 'react'
import { L } from '../i18n'
import { useObserve } from '../model/observable'
import { errorText, formatMillis, path, ProjectSession } from '../model/session'
import { R, s } from '../wire/rpc'
import type { CardEditorModel } from './cardSettings'
import { Button, Empty, Spinner } from './controls'
import { Icon } from './icons'
import { StageLogView } from './logs'

/** The latest invocation of this Card (the running one while it runs), or the
 *  one opened from the execution history. */
export function CardLogView({ session, model }: { session: ProjectSession; model: CardEditorModel }) {
  useObserve(session, model)
  const cardKey = model.cardKey
  const [latest, setLatest] = useState<R.RunSummaryT>()
  const [loaded, setLoaded] = useState(false)
  const [error, setError] = useState<string>()
  const inActiveRun = session.runActive && session.cardStates.has(cardKey)
  useEffect(() => {
    const rpc = session.rpc
    if (!rpc) {
      setError(L('実行環境に接続していません'))
      setLoaded(true)
      return
    }
    let alive = true
    void rpc.history(path(cardKey), false, 1).then((p) => {
      if (!alive) return
      setLatest(p.runs[0])
      setError(undefined)
    }).catch((e) => alive && setError(errorText(e))).finally(() => alive && setLoaded(true))
    return () => { alive = false }
  }, [session.rpc, session.lastFinished, session.currentRunId, cardKey])
  const selection = model.logSelection
  const shown = selection ?? (inActiveRun && session.currentRunId ? { runId: session.currentRunId, invocation: undefined }
    : latest ? { runId: s(latest.status!.runId), invocation: undefined } : undefined)
  const runTime = (id: string) => id === s(latest?.status?.runId) ? formatMillis(latest?.status?.acceptedAt) : id
  const caption = selection
    ? L('実行履歴から開いた呼び出し: {0} · {1}', runTime(selection.runId), selection.invocation !== undefined ? L('{0} 回目', String(selection.invocation)) : L('最後の呼び出し'))
    : inActiveRun ? L('進行中の実行（最新の呼び出しを追います）')
    : latest ? L('最後の実行: {0}', formatMillis(latest.status!.acceptedAt)) : ''
  return (
    <div className="col fill min0">
      <div className="row gap8 center pad6 border-bottom">
        <Icon name={selection ? 'pin' : inActiveRun ? 'play.circle' : 'clock'} className="secondary" />
        <span className="callout ellipsis flex1">{caption}</span>
        {selection && <Button small onClick={() => model.update((m) => { m.logSelection = undefined })}>{L('最新の呼び出しに戻る')}</Button>}
        <Button small onClick={() => model.update((m) => { m.category = 'executions' })}>{L('実行履歴')}</Button>
      </div>
      {shown ? <StageLogView session={session} runId={shown.runId} card={path(cardKey)} invocation={shown.invocation} />
        : !loaded ? <div className="center-fill"><Spinner /></div>
        : error ? <Empty title={L('履歴を読み込めませんでした')} icon="exclamationmark.triangle" description={error} />
        : <Empty title={L('まだ実行していません')} icon="text.alignleft" description={L('この Card が実行されると、ここに段階ごとのログが出ます。実行中は出力をそのまま追います。')} />}
    </div>
  )
}

export function DependenciesCategory({ model }: { model: CardEditorModel }) {
  useObserve(model)
  const hasDefinition = model.files.some((f) => f.endsWith('/default.nix'))
  return (
    <div className="scroll pad12 col gap12">
      <div className="callout secondary">{L('この Card が使う SDK、nixpkgs の package、上流 Card の Nix exports は、Nix 定義（default.nix）で決まります。変えるときは default.nix を編集します。')}</div>
      <div className="row gap8 center">
        {hasDefinition ? <Button onClick={() => model.openDefinition()}>{L('default.nix を開く')}</Button>
          : model.kind === 'code' && <span className="secondary">{L('default.nix がありません')}</span>}
      </div>
    </div>
  )
}
