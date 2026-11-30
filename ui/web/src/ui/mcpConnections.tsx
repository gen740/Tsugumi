import { useEffect, useState } from 'react'
import * as H from '../../shared/gen/tsugumi/host'
import { L } from '../i18n'
import { hostCall } from '../wire/host'
import { rpcErrorText, s } from '../wire/rpc'
import { Button } from './controls'

export function McpConnectionRow({ row, act }: {
  row: H.McpConnectionT
  act: (id: string, action: H.McpAction) => void
}) {
  const action = (value: H.McpAction) => act(s(row.id), value)
  return <div className="list-row col-start gap4">
    <b>{s(row.clientId)}</b>
    <span>{s(row.redirectUri)}</span>
    {row.pending ? <>
      <span>{L('許可すると、このクライアントはこのホストのプロジェクトを開き、編集・実行できます。確認コードを照合してください。')} <strong>{s(row.matchCode)}</strong></span>
      <div className="row gap6">
        <Button onClick={() => action(H.McpAction.Approve)}>{L('許可する')}</Button>
        <Button onClick={() => action(H.McpAction.Refuse)}>{L('拒否する')}</Button>
      </div>
    </> : <Button onClick={() => action(H.McpAction.Revoke)}>{L('接続を取り消す')}</Button>}
  </div>
}

export function McpConnections() {
  const [rows, setRows] = useState<H.McpConnectionT[]>([])
  const [problem, setProblem] = useState('')
  useEffect(() => {
    let closed = false
    let timer: ReturnType<typeof setTimeout>
    async function load() {
      try {
        const reply = await hostCall<H.McpConnectionsT>(H.RequestPayload.McpConnectionsRequest,
          new H.McpConnectionsRequestT(), H.ReplyPayload.McpConnections)
        if (!closed) { setRows(reply.connections); setProblem('') }
      } catch (e) { if (!closed) setProblem(rpcErrorText(e)) }
      if (!closed) timer = setTimeout(() => void load(), 2500)
    }
    void load()
    return () => { closed = true; clearTimeout(timer) }
  }, [])
  async function act(id: string, action: H.McpAction) {
    try {
      const reply = await hostCall<H.McpConnectionsT>(H.RequestPayload.McpConnectionActionRequest,
        new H.McpConnectionActionRequestT(id, action), H.ReplyPayload.McpConnections)
      setRows(reply.connections)
      setProblem('')
    } catch (e) { setProblem(rpcErrorText(e)) }
  }
  return <section><h3>{L('外部クライアントからの接続')}</h3>
    {rows.map(row => <McpConnectionRow key={s(row.id)} row={row} act={act} />)}
    {!rows.length && !problem && <span className="secondary">{L('承認待ち・接続中のクライアントはありません。')}</span>}
    {problem && <span role="alert">{problem}</span>}
  </section>
}
