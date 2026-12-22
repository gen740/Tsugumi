import { formatDuration } from './format'
import { L } from '../i18n'
import { D, type R } from '../wire/rpc'
import { Stage, stageOfPhase } from './canvasKit'
import type { CardKey } from './documentValues'

/** One stage of an invocation as the core recorded it (core clock, ms). */
export interface StageRecord {
  stage: Stage
  outcome: D.StageOutcome
  start?: number
  end?: number
}

export function stageRecords(list: R.StageTimeT[]): StageRecord[] {
  const records: StageRecord[] = []
  for (const t of list) {
    const stage = stageOfPhase(t.phase)
    if (stage !== undefined) records.push({ stage, outcome: t.outcome,
      start: t.start !== null ? Number(t.start) : undefined, end: t.end !== null ? Number(t.end) : undefined })
  }
  return records
}

/** Latest invocation of a Card in the current run, as the core reports it. */
export interface CardRunState {
  state: D.CardState
  /** Number of the latest invocation in this run (1, 2, …); 0 = not run. */
  invocation: bigint
  phase: D.Phase
  failure?: string
  buildDiagnostic?: string
  /** Each worker's reason, when no worker could be chosen and so the Card never started. */
  notStarted?: string
  executionState?: D.RemoteExecutionState | null
  /** The execution service ("local" or a remote worker), and what a remote
   *  job waits for or does now on the worker. */
  reusedRun?: string
  executionService?: string
  executionActivity?: D.ExecutionActivity
  executionActivityDetail?: string
  /** The last activity the remote job reported, kept after it ended. */
  executionLastActivity?: D.ExecutionActivity
  /** CPU time of its process tree on a remote worker, and when it last wrote
   *  output or build log (core clock). */
  cpuMs?: number
  lastOutputAt?: number
  transfer?: string
  /** Stages of the latest invocation, in the order the core ran them. */
  stages: StageRecord[]
  cached: boolean
  /** Outputs the latest invocation sent, and every output that sent a value in this run. */
  sent: Set<string>
  sentInRun: Set<string>
  recordedInputs?: Set<string>
  recordedOutputs?: Set<string>
  startedAt?: number
  endedAt?: number
  readyAt?: number
}

/** What a remote execution waits for or does now: `queued` waits for a free
 *  slot on the worker; `text` is the log view's wording, `short` the Card's. */
export interface ExecutionActivityText {
  activity: D.ExecutionActivity
  detail: string
  queued: boolean
  waiting: boolean
  text: string
  short: string
}

export function executionActivityText(state: CardRunState | undefined): ExecutionActivityText | undefined {
  if (!state || (state.state !== D.CardState.running && state.state !== D.CardState.preparing)) return
  if (state.executionState === D.RemoteExecutionState.queued) {
    return { activity: D.ExecutionActivity.waiting_store, detail: '', queued: true, waiting: true, text: L('ワーカーの空きを待っています'), short: L('待機中（ワーカーの空き）') }
  }
  const detail = state.executionActivityDetail ?? ''
  const activity = state.executionActivity ?? D.ExecutionActivity.unspecified
  const of = (waiting: boolean, text: string, short: string) => ({ activity, detail, queued: false, waiting, text, short })
  switch (activity) {
    case D.ExecutionActivity.waiting_store:
      return of(true, L('ワーカーの Nix ストアを待っています（別の実行が使用中）'), L('待機中（Nix ストア）'))
    case D.ExecutionActivity.preparing: return of(false, L('ワーカーで準備中'), L('ワーカーで準備中'))
    case D.ExecutionActivity.building: return of(false, L('ワーカーで Nix ビルド中: {0}', detail), L('ビルド中: {0}', detail))
    case D.ExecutionActivity.substituting: return of(false, L('ワーカーで取得中: {0}', detail), L('取得中: {0}', detail))
    case D.ExecutionActivity.pushing: return of(false, L('ビルド出力をキャッシュへ送信中: {0}', detail), L('キャッシュへ送信中: {0}', detail))
    default: return
  }
}

export function remoteExecutionLabel(state: D.RemoteExecutionState | null | undefined): string | undefined {
  switch (state) {
    case D.RemoteExecutionState.queued: return L('実行サービスで待機中')
    case D.RemoteExecutionState.running: return L('実行中')
    case D.RemoteExecutionState.disconnected: return L('接続断（結果未確認）')
    case D.RemoteExecutionState.cancelling: return L('取り消し確認中')
    case D.RemoteExecutionState.succeeded: return L('成功')
    case D.RemoteExecutionState.failed: return L('失敗')
    case D.RemoteExecutionState.cancelled: return L('停止済み')
    case D.RemoteExecutionState.interrupted: return L('中断')
    default: return undefined
  }
}

export const runStateStage = (st: CardRunState): Stage | undefined =>
  st.stages.length ? st.stages[st.stages.length - 1].stage : st.state === D.CardState.waiting || st.state === D.CardState.ready ? Stage.waiting : undefined

/** One invocation on the run timeline (times in ms since 1970, from the core). */
export interface TimelineEntry {
  card: CardKey
  invocation: bigint
  state: D.CardState
  startedAt?: number
  endedAt?: number
  stages: StageRecord[]
}

const RUN_STATE: Record<number, { label: string; icon: string; color: string }> = {
  [D.RunState.idle]: { label: L('待機中'), icon: 'circle', color: 'secondary' },
  [D.RunState.queued]: { label: L('待機列'), icon: 'hourglass', color: 'orange' },
  [D.RunState.preparing]: { label: L('準備中'), icon: 'hourglass', color: 'orange' },
  [D.RunState.running]: { label: L('実行中'), icon: 'play.circle.fill', color: 'orange' },
  [D.RunState.cancelling]: { label: L('停止中'), icon: 'stop.circle', color: 'orange' },
  [D.RunState.succeeded]: { label: L('成功'), icon: 'checkmark.circle.fill', color: 'green' },
  [D.RunState.failed]: { label: L('失敗'), icon: 'xmark.circle.fill', color: 'red' },
  [D.RunState.cancelled]: { label: L('停止済み'), icon: 'stop.circle.fill', color: 'brown' },
}
export const runState = (st: D.RunState | undefined) => RUN_STATE[st ?? D.RunState.idle] ?? { label: L('未実行'), icon: 'circle', color: 'secondary' }

const CARD_STATE: Record<number, { label: string; icon: string; color: string }> = {
  [D.CardState.not_started]: { label: L('未実行'), icon: 'circle.dotted', color: 'secondary' },
  [D.CardState.waiting]: { label: L('入力待ち'), icon: 'hourglass', color: 'orange' },
  [D.CardState.ready]: { label: L('実行待ち'), icon: 'hourglass', color: 'orange' },
  [D.CardState.preparing]: { label: L('準備中'), icon: 'gearshape', color: 'orange' },
  [D.CardState.running]: { label: L('実行中'), icon: 'play.circle.fill', color: 'orange' },
  // Succeeded, failed and blocked in the stage colours (statusSymbol.tsx STAGE_COLOR).
  [D.CardState.succeeded]: { label: L('成功'), icon: 'checkmark.circle.fill', color: 'stage-done' },
  [D.CardState.failed]: { label: L('失敗'), icon: 'xmark.circle.fill', color: 'stage-failed' },
  [D.CardState.blocked]: { label: L('ブロック'), icon: 'nosign', color: 'stage-failed' },
  [D.CardState.cancelled]: { label: L('停止済み'), icon: 'stop.circle.fill', color: 'brown' },
  [D.CardState.skipped]: { label: L('スキップ'), icon: 'arrow.uturn.right.circle', color: 'secondary' },
}
export const cardState = (st: D.CardState) => CARD_STATE[st] ?? { label: L('不明'), icon: 'circle.dotted', color: 'secondary' }

/** Whether a running invocation is working: "CPU 12m · 最後の出力 4 分前";
 *  once it ended, the CPU time it used. */
export function livenessText(state: CardRunState, now: () => number): string | undefined {
  if (state.state !== D.CardState.running && state.state !== D.CardState.preparing)
    return state.cpuMs !== undefined ? L('CPU {0}', formatDuration(state.cpuMs / 1000)) : undefined
  const parts: string[] = []
  if (state.cpuMs !== undefined) parts.push(L('CPU {0}', formatDuration(state.cpuMs / 1000)))
  if (state.lastOutputAt !== undefined) parts.push(L('最後の出力 {0} 前', formatDuration(Math.max(0, now() - state.lastOutputAt) / 1000)))
  else if (state.stages.some((r) => r.stage === Stage.execute)) parts.push(L('出力はまだありません'))
  return parts.length ? parts.join(' · ') : undefined
}
