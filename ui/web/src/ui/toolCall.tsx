import { useState } from 'react'
import { api } from '../api'
import { app } from '../model/app'
import { L } from '../i18n'
import { isObject, JSONValue, readResult, readShell, ShellCall, shellEnding, ToolResult } from '../model/toolCall'
import { copyText } from './controls'

/** A tool call unfolded: a shell command as a terminal, other calls as
 *  values to read; the JSON as sent stays one click away. */
export function ToolCallDetail({ name, args, result, failed }: { name: string; args: string; result: string; failed: boolean }) {
  const [raw, setRaw] = useState(false)
  const read = readResult(result, failed)
  const shell = name === 'project_shell' ? readShell(args, read) : undefined
  return (
    <div className="tool-call selectable">
      {raw ? <RawJSON args={args} result={result} />
        : shell ? <ShellDetail call={shell} result={read} />
        : <>
          <ArgumentList args={args} />
          <ResultView result={read} />
        </>}
      <div className="tool-call-foot caption2">
        <button type="button" className="chat-code-copy" onClick={() => setRaw(!raw)}>{raw ? L('整えて表示') : L('JSON を表示')}</button>
        <CopyButton text={args + (result ? '\n' + result : '')} label={L('JSON をコピー')} />
      </div>
    </div>
  )
}

function CopyButton({ text, label }: { text: string; label?: string }) {
  const [copied, setCopied] = useState(false)
  return <button type="button" className="chat-code-copy" onClick={() => void copyText(text).then(() => setCopied(true))}>{copied ? L('コピーしました') : label ?? L('コピー')}</button>
}

function RawJSON({ args, result }: { args: string; result: string }) {
  const pretty = (text: string) => {
    const v = (() => { try { return JSON.parse(text) } catch { return undefined } })()
    return v && typeof v === 'object' ? JSON.stringify(v, null, 2) : text
  }
  return <>
    <div className="tool-call-label caption2">{L('引数')}</div>
    <pre className="tool-call-code">{pretty(args)}</pre>
    {result && <><div className="tool-call-label caption2">{L('結果')}</div><pre className="tool-call-code">{pretty(result)}</pre></>}
  </>
}

function ShellDetail({ call, result }: { call: ShellCall; result: ToolResult }) {
  const ending = shellEnding(call, L)
  const ok = call.exitCode === 0 && !ending.length
  return <>
    <div className="tool-shell-command">
      <span className="tool-shell-prompt">$</span>
      <pre>{call.command}</pre>
      <CopyButton text={call.command} />
    </div>
    {Object.keys(call.otherArgs).length > 0 && <ValueList value={call.otherArgs} />}
    {result.kind === 'value' && <>
      <div className="tool-terminal">
        {call.stdout && <pre>{call.stdout}</pre>}
        {call.stdoutBinary !== undefined && <div className="caption2 secondary">{L('バイナリ出力（{0} バイト）', call.stdoutBinary)}</div>}
        {(call.stderr || call.stderrBinary !== undefined) && <>
          <div className="tool-terminal-label caption2">stderr</div>
          {call.stderr && <pre className="tool-terminal-err">{call.stderr}</pre>}
          {call.stderrBinary !== undefined && <div className="caption2 secondary">{L('バイナリ出力（{0} バイト）', call.stderrBinary)}</div>}
        </>}
        {!call.stdout && !call.stderr && call.stdoutBinary === undefined && call.stderrBinary === undefined && <div className="caption2 secondary">{L('出力なし')}</div>}
      </div>
      {(ok || ending.length > 0) && <div className="tool-shell-status caption2" style={{ color: ok ? 'var(--secondary)' : 'var(--red)' }}>
        {ok ? L('終了コード {0}', 0) : ending.join(' · ')}
      </div>}
      {call.fullOutput.map(p => (
        <div key={p} className="tool-shell-full caption2">
          <span>{L('出力の一部のみ（全体: {0}）', p)}</span>
          <CopyButton text={p} label={L('パスをコピー')} />
          <button type="button" className="chat-code-copy" onClick={() => void api('/api/reveal', { path: p }).catch(e => app.setError(e))}>{L('Finder で表示')}</button>
        </div>
      ))}
      {(call.changedFiles.length > 0 || !!call.changedFilesCount) && <div className="col gap2">
        <div className="tool-call-label caption2">{call.changedFilesCount ? L('変更したファイル（{0} 件）', call.changedFilesCount) : L('変更したファイル')}</div>
        {call.changedFiles.map(f => <code key={f} className="caption2">{f}</code>)}
      </div>}
    </>}
    {result.kind !== 'value' && <ResultView result={result} />}
  </>
}

function ArgumentList({ args }: { args: string }) {
  const v = (() => { try { return JSON.parse(args) as JSONValue } catch { return undefined } })()
  if (v === undefined) return args.trim() ? <><div className="tool-call-label caption2">{L('引数')}</div><pre className="tool-call-code">{args}</pre></> : null
  if (isObject(v) && !Object.keys(v).length) return null
  return <><div className="tool-call-label caption2">{L('引数')}</div><Value value={v} /></>
}

function ResultView({ result }: { result: ToolResult }) {
  if (result.kind === 'none') return null
  if (result.kind === 'failure') return <>
    <div className="tool-call-label caption2" style={{ color: 'var(--red)' }}>{result.code ? L('エラー（{0}）', result.code.replace(/_/g, ' ')) : L('エラー')}</div>
    {result.diagnostic && <pre className="tool-call-code tool-call-error">{result.diagnostic}</pre>}
    {Object.keys(result.rest).length > 0 && <ValueList value={result.rest} />}
  </>
  if (result.kind === 'text') return <><div className="tool-call-label caption2">{L('結果')}</div><pre className="tool-call-code">{result.text}</pre></>
  if (empty(result.value)) return null
  return <><div className="tool-call-label caption2">{L('結果')}</div><Value value={result.value} /></>
}

const empty = (v: JSONValue) => v === null || v === '' || (Array.isArray(v) && !v.length) || (isObject(v) && !Object.keys(v).length)
const plain = (v: JSONValue) => v === null || typeof v !== 'object'

/** A value to read: text as text, long text as a block, nested values folded. */
function Value({ value, depth = 0 }: { value: JSONValue; depth?: number }) {
  if (isObject(value)) return <ValueList value={value} depth={depth} />
  if (Array.isArray(value)) {
    if (value.every(plain) && value.every(v => typeof v !== 'string' || (!v.includes('\n') && v.length < 80)))
      return <span className="tool-value">{value.map(v => String(v)).join(', ')}</span>
    return <ol className="tool-value-list">{value.map((v, i) => <li key={i}><Value value={v} depth={depth + 1} /></li>)}</ol>
  }
  if (typeof value === 'string' && (value.includes('\n') || value.length > 120)) return <pre className="tool-call-code">{value}</pre>
  return <span className="tool-value">{String(value)}</span>
}

function ValueList({ value, depth = 0 }: { value: { [key: string]: JSONValue }; depth?: number }) {
  const entries = Object.entries(value).filter(([, v]) => !empty(v))
  return <div className="tool-values">
    {entries.map(([k, v]) => plain(v) || (Array.isArray(v) && v.every(plain) && depth < 3)
      ? <div key={k} className="tool-value-row"><span className="tool-value-key">{k}</span><Value value={v} depth={depth + 1} /></div>
      : <details key={k} className="tool-value-row" open={depth === 0 && JSON.stringify(v).length < 400}>
        <summary><span className="tool-value-key">{k}</span> <span className="caption2 secondary">{Array.isArray(v) ? L('{0} 件', v.length) : L('{0} 項目', Object.keys(v as object).length)}</span></summary>
        <div className="tool-value-nested"><Value value={v} depth={depth + 1} /></div>
      </details>)}
  </div>
}
