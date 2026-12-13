import { downloadZip } from 'client-zip'
import { L } from '../i18n'
import { RPCClient, s, sOpt } from '../wire/rpc'

function archivePath(path: string, allowDirectories: boolean) {
  const parts = path.split('/')
  if ((!allowDirectories && parts.length !== 1) || /[\\\x00-\x1f]/.test(path)
    || parts.some(p => !p || p === '.' || p === '..' || /^[a-z]:/i.test(p))) {
    throw new Error(L('成果物のパスが無効です。'))
  }
  return path
}

/** All runs of one Card, independent of the run or file selected in the browser. */
export async function cardArtifactArchive(rpc: Pick<RPCClient, 'history' | 'artifacts' | 'artifactChunks'>,
  card: string[], signal: AbortSignal) {
  let included = 0, skipped = 0
  async function* entries() {
    const seen = new Set<string>()
    let cursor: string | null = null
    do {
      signal.throwIfAborted()
      const page = await rpc.history(card, true, 100, cursor)
      for (const run of page.runs) {
        signal.throwIfAborted()
        const id = archivePath(s(run.status?.runId), false)
        if (seen.has(id)) continue
        seen.add(id)
        for (const artifact of await rpc.artifacts(id, card, signal)) {
          if (artifact.broken) { skipped++; continue }
          const uuid = archivePath(s(artifact.artifactId), false)
          const folder = id + '/' + uuid + '/'
          yield { name: folder }
          for (const member of artifact.members) {
            const path = archivePath(s(member.path), true)
            async function* bytes() {
              for await (const chunk of rpc.artifactChunks(uuid, path, false, undefined, s(member.hash))) {
                signal.throwIfAborted()
                yield chunk
              }
            }
            yield { name: folder + path, input: bytes() }
          }
          included++
        }
      }
      cursor = sOpt(page.nextCursor) ?? null
    } while (cursor)
  }
  const blob = await downloadZip(entries()).blob()
  signal.throwIfAborted()
  return { blob: included ? blob : undefined, skipped }
}
