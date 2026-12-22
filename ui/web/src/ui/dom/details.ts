import { get, str } from '../../../shared/json'
import { L } from '../../i18n'
import { type CardNodeData, failedStage, markedStages, Stage, STAGE_INFO, STAGE_STATUS_LABEL, type StageItem } from '../../model/canvasKit'
import { KIND_LABEL } from '../../model/cardDefinition'
import { runStateStage } from '../../model/cardRunState'
import { type CardKey, key, portTypeName } from '../../model/documentValues'
import { formatDuration } from '../../model/format'
import type { ProjectSession } from '../../model/session'
import type { Workspace } from '../../model/workspace'
import { D } from '../../wire/rpc'
import { showLog } from '../actions'
import { stageDot } from './card'
import { idleText, runText } from './cardVisuals'
import { html, lineIcon } from './elements'
import { SECTION_STATUS_LABEL, stageStatusTextColor } from './stage'

export type HoverTarget = { kind: 'card'; k: CardKey } | { kind: 'wire'; i: number }

export interface BubbleContent {
  title: string
  subtitle: string
  symbol: string
  description?: string
  recording?: CardNodeData['recordingSurface']
  lines?: string[]
  /** A Card's stages with their state and time. */
  stages?: StageItem[]
  facts?: string[]
  status?: string
  statusColor?: string
  problems?: string[]
  warnings?: string[]
  /** What the failed invocation said, whole. */
  failure?: string
  /** Opens the log where the invocation failed. */
  openLog?: () => void
}

/** What a Card's face leaves out: its description, its stages with their
 *  times, its run and the whole failure with a way to the log. */
export function cardHoverContent(d: CardNodeData, details: ReturnType<ProjectSession['cardDetails']>, runId?: string, openLog?: () => void): BubbleContent {
  let status = runText(d) ?? idleText(d)
  if (runId && d.invocation > 0n) status += L('（Run {0} の中でこの Card の {1} 回目の実行）', runId.slice(0, 8), d.invocation)
  // Where it runs, what it waits for, and whether it is working.
  const facts: string[] = []
  if (d.worker) facts.push(L('{0}: {1}', L('実行サービス'), d.worker))
  if (d.activityDetail) facts.push(d.activityDetail)
  if (d.liveness) facts.push(d.liveness)
  const failed = d.state === D.CardState.failed || d.state === D.CardState.blocked
  return {
    title: d.title, subtitle: KIND_LABEL[d.kind], symbol: d.symbol ?? 'xmark.octagon', ...details, status,
    recording: ['draft', 'invalid', 'subgraph'].includes(d.kind) ? undefined : d.recordingSurface ?? 'normal',
    statusColor: failed ? 'var(--stage-failed)' : undefined,
    stages: d.invocation > 0n && d.stage ? markedStages(d.stage, d.state).items : undefined, facts,
    problems: d.errors, warnings: d.warnings, failure: failed ? d.failure : undefined,
    openLog: failed ? openLog : undefined,
  }
}

export function hoverContent(session: ProjectSession, scope: string[], t: HoverTarget, workspace?: Workspace): BubbleContent {
  if (t.kind === 'card') {
    const k = t.k
    const d = session.nodeData(k)
    const st = session.cardStates.get(k)
    const stage: Stage = failedStage(d.stage)?.stage ?? (st ? runStateStage(st) : undefined) ?? Stage.execute
    return cardHoverContent(d, session.cardDetails(k), session.currentRunId,
      workspace ? () => showLog(workspace, k, stage, st?.invocation, session.currentRunId) : undefined)
  }
  const symbol = 'point.topleft.down.to.point.bottomright.curvepath'
  const c = session.connections(scope)[t.i]
  const fc = str(get(c, 'from', 'card')), tc = str(get(c, 'to', 'card'))
  const fp = str(get(c, 'from', 'port')), tp = str(get(c, 'to', 'port'))
  if (!fc || !tc) return { title: L('接続'), subtitle: '', symbol }
  const fk = key([...scope, fc]), tk = key([...scope, tc])
  const out = session.resolution.get(fk)?.outputs.find((p) => p.name === fp)
  const inp = session.resolution.get(tk)?.inputs.find((p) => p.name === tp)
  const label = (card: CardKey, port?: string) => session.displayName(card) + (port === undefined ? '' : `.${port}`)
  const lines = [`${label(fk, fp)}  →  ${label(tk, tp)}`]
  lines.push(L('型: ') + (portTypeName(out) ?? portTypeName(inp) ?? L('未解決')))
  let status = L('この Run ではまだ値が通っていません')
  const st = session.cardStates.get(fk)
  const id = session.currentRunId
  const batch = fp === undefined ? undefined : session.executionWire(fk, fp)
  if (batch?.executionList) status = batch.count === undefined ? L('実行リスト（件数未確定）') : L('実行リスト') + ` ×${batch.count}`
  else if (st && fp !== undefined && st.sentInRun.has(fp) && id) status = L('Run {0} で値が通りました（送信元の最新は実行 #{1}）', id.slice(0, 8), st.invocation)
  return { title: L('接続'), subtitle: '', symbol, lines, status }
}

/** All text, including Card failures and wire names, comes from the project. */
export function detailsBubble(content: BubbleContent) {
  const el = html('div', 'cv-bubble material')
  const header = html('div', 'row center gap6')
  const icon = lineIcon(content.symbol, 14)
  icon.classList.add('secondary')
  header.append(icon, html('strong', 'cv-ellipsis', content.title))
  if (content.subtitle) header.append(html('span', 'caption secondary nowrap', content.subtitle))
  el.append(header)
  if (content.description) el.append(html('div', 'caption wrap-pre', content.description))
  if (content.recording) {
    const row = html('div', 'cv-bubble-recording caption')
    row.append(html('span', '', L('入出力保存')), html('strong', '', content.recording === 'normal' ? L('オフ') : L('オン')))
    if (content.recording === 'unrecordedUpstream') row.append(html('span', 'cv-bubble-upstream', L('上流オフ')))
    el.append(row)
  }
  for (const line of content.lines ?? []) el.append(html('div', 'caption wrap-pre', line))
  if (content.stages?.length) {
    const stages = html('div', 'cv-bubble-stages')
    for (const item of content.stages) {
      const row = html('div', 'caption cv-bubble-stage')
      const status = html('span', 'secondary cv-ellipsis', item.waiting && item.status === 'running'
        ? SECTION_STATUS_LABEL.waiting : STAGE_STATUS_LABEL[item.status])
      status.style.color = stageStatusTextColor(item.status) ?? ''
      const duration = html('span', 'secondary mono-digits', item.seconds !== undefined ? formatDuration(item.seconds) : '—')
      duration.style.marginLeft = 'auto'
      row.append(stageDot(item.status, item.waiting), html('span', '', STAGE_INFO[item.stage].label), status, duration)
      stages.append(row)
    }
    el.append(stages)
  }
  for (const fact of content.facts ?? []) el.append(html('div', 'caption secondary', fact))
  if (content.status) {
    const status = html('div', 'caption secondary', content.status)
    status.style.color = content.statusColor ?? ''
    el.append(status)
  }
  const issues = (messages: string[] | undefined, symbol: string, color: string) => {
    for (const message of messages ?? []) {
      const issue = html('div', 'caption cv-issue')
      issue.style.color = color
      issue.append(lineIcon(symbol, 11), html('span', 'clamp3', message))
      el.append(issue)
    }
  }
  issues(content.problems, 'xmark.octagon', 'var(--stage-failed)')
  issues(content.warnings, 'exclamationmark.triangle', 'var(--orange)')
  if (content.failure) el.append(html('div', 'caption mono wrap-pre cv-bubble-failure', content.failure))
  if (content.openLog) {
    const link = html('button', 'cv-bubble-link caption', L('ログの該当箇所を開く'))
    link.type = 'button'
    link.onclick = content.openLog
    el.append(link)
  }
  return el
}
