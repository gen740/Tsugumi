import { L } from '../i18n'

export function formatMillis(ms: bigint | number | null | undefined): string {
  if (ms === null || ms === undefined) return ''
  return new Date(Number(ms)).toLocaleString('ja-JP', { year: 'numeric', month: 'short', day: 'numeric', hour: '2-digit', minute: '2-digit', second: '2-digit' })
}

/** "Just now", "5 min ago", "3 h ago", "2 days ago": no seconds that tick. */
export function relativeAge(ms: number, now = Date.now()): string {
  const d = Math.max(0, (now - ms) / 1000)
  if (d < 60) return L('たった今')
  if (d < 3600) return L('{0} 分前', Math.floor(d / 60))
  if (d < 86400) return L('{0} 時間前', Math.floor(d / 3600))
  return L('{0} 日前', Math.floor(d / 86400))
}

const twoDigits = (n: number) => String(n).padStart(2, '0')

/** A duration as a Card's face says it: "4.0 s", "3:12", "1:02:03". */
export function formatShortDuration(seconds: number): string {
  const t = Math.max(0, seconds)
  if (t < 1) return `${Math.round(1000 * t)} ms`
  if (t < 59.95) return `${t.toFixed(1)} s`
  const s = Math.floor(t)
  if (s < 3600) return `${Math.floor(s / 60)}:${twoDigits(s % 60)}`
  return `${Math.floor(s / 3600)}:${twoDigits(Math.floor(s / 60) % 60)}:${twoDigits(s % 60)}`
}

/** One form everywhere (run, stages, timeline, history): hh:mm:ss.xx. */
export function formatDuration(seconds: number): string {
  const cs = Math.floor(Math.max(0, seconds) * 100)
  return `${twoDigits(Math.floor(cs / 360_000))}:${twoDigits(Math.floor(cs / 6000) % 60)}:${twoDigits(Math.floor(cs / 100) % 60)}.${twoDigits(cs % 100)}`
}

export function formatBytes(n: number | bigint | null | undefined): string {
  const v = Number(n ?? 0)
  if (v < 1000) return `${v} bytes`
  const units = ['KB', 'MB', 'GB', 'TB']
  let x = v / 1000, i = 0
  while (x >= 1000 && i < units.length - 1) {
    x /= 1000
    i++
  }
  return `${x.toFixed(x < 10 ? 1 : 0)} ${units[i]}`
}

/** A date as the value of a datetime-local field (local time). */
export function localInput(d: Date) {
  return `${d.getFullYear()}-${twoDigits(d.getMonth() + 1)}-${twoDigits(d.getDate())}T${twoDigits(d.getHours())}:${twoDigits(d.getMinutes())}`
}
