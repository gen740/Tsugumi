// The Card window's Log and Dependencies categories.
import { useEffect, useState } from 'react'
import { L } from '../i18n'
import { useObserve } from '../model/observable'
import { ProjectSession } from '../model/session'
import { path } from '../model/documentValues'
import { formatMillis } from '../model/format'
import { D, R, RPCFailure, s, rpcErrorText as errorText } from '../wire/rpc'
import type { CardEditorModel } from '../model/cardEditor'
import { Button, copyText, Disclosure, Empty, Spinner, TextField, Value } from './controls'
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
      {model.session.kind(model.cardKey) === 'code' && <Disclosure key={model.cardKey} label={L('依存を表示')}>
        <CardDependencyView model={model} />
      </Disclosure>}
    </div>
  )
}

function CardDependencyView({ model }: { model: CardEditorModel }) {
  const [result, setResult] = useState<R.CardDependenciesResultT>()
  const [error, setError] = useState<{ message: string; unsupported?: boolean }>()
  const [query, setQuery] = useState('')
  useEffect(() => {
    const rpc = model.session.rpc
    if (!rpc) { setError({ message: L('実行環境に接続していません') }); return }
    let open = true
    void rpc.cardDependencies(path(model.cardKey)).then(reply => {
      if (open) setResult(reply)
    }).catch(e => {
      if (!open) return
      setError(e instanceof RPCFailure && e.kind === D.FailureKind.unsupported
        ? { unsupported: true, message: e.diagnostic || errorText(e) } : { message: errorText(e) })
    })
    return () => { open = false }
  }, [model])

  if (error) return <div role="alert">{error.unsupported && <strong>{L('この Card の依存を照会できません')}</strong>}
    <div className="selectable">{error.message}</div></div>
  if (!result) return <Spinner small />
  const needle = query.toLowerCase()
  const matches = result.paths.map(s).filter(p => p.toLowerCase().includes(needle))
  return <div className="col gap8" style={{ overflowWrap: 'anywhere' }}>
    <Value label={L('システム')} value={s(result.system)} />
    <Value label={L('Derivation パス')} value={s(result.derivation)} />
    <Value label={L('出力パス')} value={s(result.output)} />
    {result.built ? <>
      <TextField value={query} onChange={setQuery} placeholder={L('依存パスを検索')} />
      {matches.length === 0 && <span className="secondary">{L('一致するパスがありません')}</span>}
      {matches.map(p => <div className="row gap8 center" key={p}>
        <code className="flex1 selectable">{p}</code>
        <Button small onClick={() => void copyText(p)}>{L('パスをコピー')}</Button>
      </div>)}
    </> : <span>{L('この Card はまだビルドされていません。ビルド後に依存一覧を表示できます。')}</span>}
  </div>
}
