import { L } from '../i18n'
import type { R } from '../wire/rpc'

const RUN_MARKS = { partial: L('実験モード'), derived: L('保存済みの入出力を使用') }

/** Show the requested mode and actual reuse independently. */
export function runMark(run?: R.RunSummaryT | R.RunStatusT | null): string | undefined {
  const status = run && ('status' in run ? run.status : run)
  return [status?.partialRun && RUN_MARKS.partial, status?.usesPartialResult && RUN_MARKS.derived]
    .filter(Boolean).join(' · ') || undefined
}
