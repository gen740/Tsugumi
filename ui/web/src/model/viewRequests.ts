// What a view asks of its window (tsugumi_view_notify, _drag_regions,
// _request_size and _copy in a dawn view; tsugumi.notify, data-tsugumi-drag
// and tsugumi.requestSize in an HTML view), and the window geometry of the
// view ABI's options (UNDECORATED, PLACE). The Mac app does the same in
// ViewWindowing.swift.

export type Rect = { x: number; y: number; width: number; height: number }

export type ViewRequest =
  | { kind: 'notify'; title: string; body: string; sound: string }
  /** Rects in the view's logical pixels, origin top left. */
  | { kind: 'drag'; rects: Rect[] }
  | { kind: 'size'; width: number; height: number }
  | { kind: 'copy'; text: string }

export const notifyLimits = { title: 256, body: 4096, sound: 1024 }
export const dragRegionsMax = 64
export const copyMax = 1 << 20

/** At most 3 notifications in 30 seconds per view instance. */
export class NotificationBudget {
  static readonly burst = 3
  static readonly window = 30_000
  private sent: number[] = []

  allow(now = Date.now()): boolean {
    this.sent = this.sent.filter(at => now - at < NotificationBudget.window)
    if (this.sent.length >= NotificationBudget.burst) return false
    this.sent.push(now)
    return true
  }
}

const utf8Length = (text: string) => new TextEncoder().encode(text).length

/** A notify request checked like the dawn host checks it; undefined when refused. */
export function notifyRequest(value: unknown): ViewRequest | undefined {
  const { title, body = '', sound = '' } = (value ?? {}) as Record<string, unknown>
  if (typeof title !== 'string' || typeof body !== 'string' || typeof sound !== 'string' || !title) return
  if (utf8Length(title) > notifyLimits.title || utf8Length(body) > notifyLimits.body ||
    utf8Length(sound) > notifyLimits.sound) return
  return { kind: 'notify', title, body, sound }
}

/** Drag rects from [x, y, width, height] lists; undefined when one is malformed. */
export function dragRects(value: unknown): Rect[] | undefined {
  if (!Array.isArray(value) || value.length > dragRegionsMax) return
  const rects: Rect[] = []
  for (const r of value) {
    if (!Array.isArray(r) || r.length !== 4 || !r.every(n => typeof n === 'number' && Number.isFinite(n)) ||
      r[2] < 0 || r[3] < 0) return
    rects.push({ x: r[0], y: r[1], width: r[2], height: r[3] })
  }
  return rects
}

export const insideRects = (rects: Rect[], x: number, y: number) =>
  rects.some(r => x >= r.x && y >= r.y && x < r.x + r.width && y < r.y + r.height)

/** A size kept inside the area. */
export function clampSize(size: { width: number; height: number }, area: Rect) {
  return { width: Math.min(Math.max(1, size.width), area.width), height: Math.min(Math.max(1, size.height), area.height) }
}

/** PLACE: the window's own point at fractions x, y goes to the same point of
 *  the area, so 0,0 is flush top left and 1,1 flush bottom right; the window
 *  never leaves the area. */
export function placedRect(size: { width: number; height: number }, x: number, y: number, area: Rect): Rect {
  const s = clampSize(size, area)
  const fx = Math.min(Math.max(x, 0), 1), fy = Math.min(Math.max(y, 0), 1)
  return { x: area.x + fx * (area.width - s.width), y: area.y + fy * (area.height - s.height), ...s }
}

/** A window resized to a content size (plus its title bar), top left kept and
 *  inside the area. */
export function sizedRect(rect: Rect, content: { width: number; height: number }, chrome: number, area: Rect): Rect {
  const s = clampSize({ width: content.width, height: content.height + chrome }, area)
  return {
    x: Math.min(Math.max(rect.x, area.x), area.x + area.width - s.width),
    y: Math.min(Math.max(rect.y, area.y), area.y + area.height - s.height),
    ...s,
  }
}

/** A drag on the window's edges `edges` (any of n, s, e, w) by dx, dy. */
export function edgeResized(start: Rect, edges: string, dx: number, dy: number, min = { width: 240, height: 160 }): Rect {
  let { x, y, width, height } = start
  if (edges.includes('e')) width = Math.max(min.width, start.width + dx)
  if (edges.includes('s')) height = Math.max(min.height, start.height + dy)
  if (edges.includes('w')) {
    width = Math.max(min.width, start.width - dx)
    x = start.x + start.width - width
  }
  if (edges.includes('n')) {
    height = Math.max(min.height, start.height - dy)
    y = start.y + start.height - height
  }
  return { x, y, width, height }
}
