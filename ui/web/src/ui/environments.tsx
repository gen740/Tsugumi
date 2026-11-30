import { useEffect, useMemo, useState } from 'react'
import { L } from '../i18n'
import { EnvironmentIdentity, EnvironmentSource, RecordedEnvironment, environmentPaths, findEnvironment, storeName } from '../model/environments'
import { ProjectSession } from '../model/session'
import { R, RPCClient, s } from '../wire/rpc'
import { Button } from './controls'

export function recordedEnvironmentSource(rpc: RPCClient): EnvironmentSource {
  return {
    async environments(runId, offset) {
      const page = await rpc.call<R.BuildEnvironmentPageT>(R.RequestPayload.RunEnvironmentsRequest,
        Object.assign(new R.RunEnvironmentsRequestT(), { runId, offset, limit: 100 }))
      return { environments: page.environments.map(e => ({ id: s(e.id), manifest: s(e.manifest), derivation: s(e.derivation), system: s(e.system), pathCount: e.pathCount })), next: page.nextOffset }
    },
    async paths(runId, environmentId, offset, query) {
      const page = await rpc.call<R.EnvironmentPathPageT>(R.RequestPayload.RunEnvironmentPathsRequest,
        Object.assign(new R.RunEnvironmentPathsRequestT(), { runId, environmentId, offset, limit: 100, query }))
      return { paths: page.paths.map(s), next: page.nextOffset, total: page.total }
    },
  }
}

function useHistoryPage<T>(read: (offset: bigint) => Promise<{ value: T; next: bigint | null }>, dependencies: unknown[]) {
  const [offsets, setOffsets] = useState([0n])
  const [result, setResult] = useState<{ value: T; next: bigint | null }>()
  const [error, setError] = useState<string>()
  const [attempt, setAttempt] = useState(0)
  const offset = offsets.at(-1)!
  useEffect(() => {
    let alive = true
    setResult(undefined); setError(undefined)
    void read(offset).then(p => { if (alive) setResult(p) }).catch(e => { if (alive) setError(String(e.message ?? e)) })
    return () => { alive = false }
  }, [...dependencies, offset, attempt])
  return { page: result?.value, error, retry: () => setAttempt(a => a + 1), reset: () => setOffsets([0n]),
    controls: <div className="row gap8"><Button disabled={!result || offsets.length === 1} onClick={() => setOffsets(v => v.slice(0, -1))}>{L('前へ')}</Button>
      <span>{L('ページ')} {offsets.length}</span><Button disabled={!result || result.next === null} onClick={() => { if (result?.next != null) setOffsets(v => [...v, result.next!]) }}>{L('次へ')}</Button></div> }
}

export function StorePath({ value }: { value: string }) {
  return <details><summary>{storeName(value)}</summary><code className="selectable wrap-pre">{value}</code></details>
}

/** Every navigation replaces the page; closures are never accumulated in memory. */
export function DependencyPaths({ session, identity }: { session: ProjectSession; identity: EnvironmentIdentity }) {
  const source = useMemo(() => session.rpc && recordedEnvironmentSource(session.rpc), [session.rpc])
  const [query, setQuery] = useState('')
  const paging = useHistoryPage(async offset => {
    if (!source) throw Error(L('実行環境に接続していません'))
    const page = await environmentPaths(source, identity.run, identity.id, offset, query)
    return { value: page, next: page.next }
  }, [source, identity.run, identity.id, query])
  const { page, error } = paging
  return <section className="col gap8">
    <label>{L('依存パスを検索')}<input value={query} onChange={e => { setQuery(e.target.value); paging.reset() }} /></label>
    <p className="caption">{L('検索結果を 100 件ずつ表示します。')} {page && String(page.total)}</p>
    {error ? <p role="alert">{error} <Button onClick={paging.retry}>{L('再試行')}</Button></p>
      : !page ? <p>{L('読み込み中…')}</p> : page.paths.length ? page.paths.map(p => <StorePath key={p} value={p} />) : <p>{L('一致する依存パスはありません')}</p>}
    {paging.controls}
  </section>
}

export async function recordedEnvironmentUses(rpc: RPCClient, runId: string, environmentId: string, offset: bigint) {
  const page = await rpc.call<R.EnvironmentUsePageT>(R.RequestPayload.RunEnvironmentUsesRequest,
    Object.assign(new R.RunEnvironmentUsesRequestT(), { runId, environmentId, offset, limit: 100 }))
  if (page.nextOffset !== null && page.nextOffset <= offset) throw Error('Environment usage pagination did not advance')
  return page
}

function EnvironmentUses({ session, runId, environmentId }: { session: ProjectSession; runId: string; environmentId: string }) {
  const paging = useHistoryPage(async offset => {
    if (!session.rpc) throw Error(L('実行環境に接続していません'))
    const page = await recordedEnvironmentUses(session.rpc, runId, environmentId, offset)
    return { value: page, next: page.nextOffset }
  }, [session.rpc, runId, environmentId])
  const { page, error } = paging
  return <section><h4>{L('この環境を共有する Card と呼び出し')}</h4>
    {error ? <p role="alert">{error}<Button onClick={paging.retry}>{L('再試行')}</Button></p> : !page ? <p>{L('読み込み中…')}</p>
      : page.uses.map(u => <p key={`${s(u.card)}:${u.invocation}`}>{session.displayPath(s(u.card).split('/'))} · #{String(u.invocation)}</p>)}
    {paging.controls}
  </section>
}

/** Mounted by historical run and environment identity; changing selection discards old pages. */
export function EnvironmentView({ session, runId, environmentId }: { session: ProjectSession; runId: string; environmentId: string }) {
  const [environment, setEnvironment] = useState<RecordedEnvironment>()
  const [loaded, setLoaded] = useState(false)
  const [error, setError] = useState<string>()
  const [attempt, setAttempt] = useState(0)
  useEffect(() => {
    const abort = new AbortController()
    setLoaded(false); setEnvironment(undefined); setError(undefined)
    if (!session.rpc) { setError(L('実行環境に接続していません')); setLoaded(true); return }
    void findEnvironment(recordedEnvironmentSource(session.rpc), runId, environmentId, abort.signal)
      .then(e => { if (!abort.signal.aborted) setEnvironment(e) })
      .catch(e => { if (!abort.signal.aborted) setError(String(e.message ?? e)) })
      .finally(() => { if (!abort.signal.aborted) setLoaded(true) })
    return () => abort.abort()
  }, [session.rpc, runId, environmentId, attempt])
  return <section className="col gap8">
    {error && <p role="alert">{error} <Button onClick={() => setAttempt(a => a + 1)}>{L('再試行')}</Button></p>}
    {!loaded ? <p>{L('読み込み中…')}</p> : !environment && !error ? <p>{L('この呼び出しの環境は記録されていません')}</p> : null}
    {environment && <>
      <p>{L('対象システム')}: {environment.system}</p>
      <h4>{L('Manifest の出力パス')}</h4><StorePath value={environment.manifest} />
      <h4>{L('Derivation')}</h4><StorePath value={environment.derivation} />
      <EnvironmentUses key={`${runId}:${environmentId}`} session={session} runId={runId} environmentId={environmentId} />
      <h4>{L('実行時の依存パス')} ({String(environment.pathCount)})</h4>
      <p>{L('実行時の closure は、ビルド時の依存関係の完全な一覧ではありません。')}</p>
      <DependencyPaths key={`${runId}:${environmentId}`} session={session} identity={{ run: runId, id: environmentId }} />
    </>}
  </section>
}
