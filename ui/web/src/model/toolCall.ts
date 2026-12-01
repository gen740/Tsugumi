// A tool call read for people: the shell command and its output, a failure's
// own error line, and arguments and results as values instead of JSON text.
// The host sends the call as the model made it; the shaping is the UI's.

export type JSONValue = null | boolean | number | string | JSONValue[] | { [key: string]: JSONValue }
export type JSONObject = { [key: string]: JSONValue }

export function parseJSON(text: string): JSONValue | undefined {
  try { return JSON.parse(text) as JSONValue } catch { return undefined }
}

export function isObject(v: JSONValue | undefined): v is JSONObject {
  return !!v && typeof v === 'object' && !Array.isArray(v)
}

/** What a result says: a value, a failure, or text that is not JSON. */
export type ToolResult =
  | { kind: 'none' }
  | { kind: 'value'; reply?: string; value: JSONValue }
  | { kind: 'failure'; code?: string; diagnostic: string; rest: JSONObject }
  | { kind: 'text'; text: string }

export function readResult(raw: string, failed: boolean): ToolResult {
  if (!raw) return { kind: 'none' }
  const v = parseJSON(raw)
  if (v === undefined) return failed ? { kind: 'failure', diagnostic: raw, rest: {} } : { kind: 'text', text: raw }
  if (isObject(v) && typeof v.reply === 'string') {
    const value = v.value ?? null
    if (v.reply === 'Failure') return failure(isObject(value) ? value : { diagnostic: String(value) })
    return { kind: 'value', reply: v.reply, value }
  }
  if (failed && isObject(v) && (typeof v.error === 'string' || typeof v.diagnostic === 'string' || typeof v.message === 'string')) return failure(v)
  if (failed && typeof v === 'string') return { kind: 'failure', diagnostic: v, rest: {} }
  return { kind: 'value', value: v }
}

function failure(v: JSONObject): ToolResult {
  const rest = { ...v }
  const code = [rest.kind, rest.code].find(x => typeof x === 'string') as string | undefined
  const diagnostic = [rest.diagnostic, rest.message, rest.error].find(x => typeof x === 'string') as string | undefined
  for (const k of ['kind', 'code', 'diagnostic', 'message', 'error']) delete rest[k]
  // Typed failure arguments ([{key, value}]) read as the names they are.
  if (Array.isArray(rest.args) && rest.args.every(a => isObject(a) && typeof a.key === 'string')) {
    const named: JSONObject = {}
    for (const a of rest.args as JSONObject[]) named[a.key as string] = a.value ?? null
    rest.args = named
  }
  return { kind: 'failure', code, diagnostic: diagnostic ?? '', rest }
}

/** The line that names the error: the last `error:` line (where Nix and most
 *  tools put the real cause), else the first line said. */
export function errorLine(text: string, fallbackToFirst = true): string {
  const lines = text.split('\n').map(l => l.trim()).filter(Boolean)
  const found = [...lines].reverse().find(l => /(^|\s)error:/i.test(l))
  return found ?? (fallbackToFirst ? lines[0] ?? '' : '')
}

/** A stream's bytes as text: a JSON string, or base64 that may not be UTF-8. */
export function streamText(v: JSONValue | undefined): { text: string; binary?: number } {
  if (typeof v === 'string') return { text: v }
  if (!isObject(v) || typeof v.base64 !== 'string') return { text: '' }
  let bytes: Uint8Array
  try { bytes = Uint8Array.from(atob(v.base64), c => c.charCodeAt(0)) } catch { return { text: '' } }
  try { return { text: new TextDecoder('utf-8', { fatal: true }).decode(bytes) } } catch { return { text: '', binary: bytes.length } }
}

/** A shell call: the command, and once it ended, what it printed and how it ended. */
export type ShellCall = {
  command: string
  otherArgs: JSONObject
  done: boolean
  stdout: string
  stderr: string
  stdoutOmitted: boolean
  stderrOmitted: boolean
  stdoutBinary?: number
  stderrBinary?: number
  exitCode?: number
  signal?: number
  timedOut: boolean
  cancelled: boolean
  /** Full streams saved by the host, for each stream the call did not show in full. */
  fullOutput: string[]
  changedFiles: string[]
  changedFilesCount?: number
}

const SHELL_HIDDEN = new Set(['command', 'timeout_ms', 'op_id'])

export function readShell(args: string, result: ToolResult): ShellCall | undefined {
  const a = parseJSON(args)
  if (!isObject(a) || typeof a.command !== 'string') return undefined
  const otherArgs: JSONObject = {}
  for (const [k, v] of Object.entries(a)) if (!SHELL_HIDDEN.has(k)) otherArgs[k] = v
  const call: ShellCall = {
    command: a.command, otherArgs, done: result.kind !== 'none',
    stdout: '', stderr: '', stdoutOmitted: false, stderrOmitted: false,
    timedOut: false, cancelled: false, fullOutput: [], changedFiles: [],
  }
  if (result.kind !== 'value' || !isObject(result.value)) return call
  const v = result.value
  // A long stream reached the model as its head and tail; the middle is marked.
  const read = (field: 'stdout' | 'stderr') => {
    const s = streamText(v[`${field}_bytes`])
    const h = v[`${field}_head_bytes`]
    if (h === undefined || v[`${field}_tail_bytes`] === undefined || s.binary !== undefined) return { ...s, omitted: false }
    const bytes = new TextEncoder().encode(s.text)
    const at = Number(h)
    if (!(at >= 0 && at < bytes.length)) return { ...s, omitted: false }
    const dec = new TextDecoder()
    return { text: dec.decode(bytes.slice(0, at)) + '\n…\n' + dec.decode(bytes.slice(at)), omitted: true }
  }
  const so = read('stdout'), se = read('stderr')
  // A stream's final newline ends its last line; it adds no line of its own.
  call.stdout = so.text.replace(/\n$/, ''); call.stderr = se.text.replace(/\n$/, '')
  call.stdoutOmitted = so.omitted; call.stderrOmitted = se.omitted
  call.stdoutBinary = 'binary' in so ? so.binary : undefined
  call.stderrBinary = 'binary' in se ? se.binary : undefined
  if (typeof v.exit_code === 'number') call.exitCode = v.exit_code
  if (typeof v.signal === 'number' && v.signal) call.signal = v.signal
  call.timedOut = v.timed_out === true
  call.cancelled = v.cancelled === true
  const prefix = typeof v.full_output_path === 'string' ? v.full_output_path : ''
  if (prefix) {
    if (v.stdout_truncated === true || call.stdoutOmitted) call.fullOutput.push(prefix + '.stdout')
    if (v.stderr_truncated === true || call.stderrOmitted) call.fullOutput.push(prefix + '.stderr')
  }
  if (Array.isArray(v.changed_files)) call.changedFiles = v.changed_files.map(f => typeof f === 'string' ? f : JSON.stringify(f))
  if (v.changed_files_count !== undefined) call.changedFilesCount = Number(v.changed_files_count)
  return call
}

/** How a shell call ended, in a few words; empty for a plain success. */
export function shellEnding(call: ShellCall, L: (ja: string, ...v: unknown[]) => string): string[] {
  const parts: string[] = []
  if (call.timedOut) parts.push(L('時間切れ'))
  if (call.cancelled) parts.push(L('中止'))
  if (call.signal) parts.push(L('シグナル {0}', call.signal))
  if (call.exitCode !== undefined && call.exitCode !== 0 && !call.timedOut && !call.cancelled && !call.signal) parts.push(L('終了コード {0}', call.exitCode))
  return parts
}

/** The first line of a command, marked when more follows. */
export function firstLine(text: string): string {
  const lines = text.split('\n').filter(l => l.trim())
  return (lines[0] ?? '').trim() + (lines.length > 1 ? ' …' : '')
}

/** What a call acted on, from its arguments: a path, a run, names. */
export function argumentTarget(v: JSONValue | undefined): string | undefined {
  if (!isObject(v)) return undefined
  if (typeof v.command === 'string') return firstLine(v.command)
  for (const k of ['path', 'file_path', 'definition', 'run_id', 'run', 'query', 'url', 'folder', 'name', 'id']) {
    const x = v[k]
    if (typeof x === 'string' && x) return x
  }
  for (const k of ['names', 'paths', 'cards', 'files', 'inputs']) {
    const x = v[k]
    if (Array.isArray(x) && x.length) {
      const names = x.map(i => typeof i === 'string' ? i : isObject(i) ? [i.name, i.path, i.card].find(n => typeof n === 'string') as string | undefined : undefined).filter((n): n is string => !!n)
      if (names.length) return names.slice(0, 3).join(', ') + (names.length > 3 ? ` +${names.length - 3}` : '')
    }
  }
  return undefined
}
