import { type Rect, union } from './canvasKit'
import type { Scene } from './canvas'
import { key, path } from './documentValues'
import type { LiveView } from './liveViews'
import { viewFrames } from './viewFrames'

/** As on macOS, keep a panel's world position until Arrange or detachment. */
export function panelRects(scene: Scene, arrange = false): Map<LiveView, Rect> {
  const result = new Map<LiveView, Rect>()
  if (!scene.session.liveViews?.size) return result
  const scope = key(scene.scope)
  const fresh: LiveView[] = []
  for (const view of scene.session.liveViews.values()) {
    if (key(path(view.card).slice(0, -1)) !== scope || !scene.cardKeys.includes(view.card)) continue
    const frame = viewFrames.frame(view, 0)
    if (frame.placement !== 'panel' || frame.minimized) continue
    if (frame.panel && !arrange) result.set(view, frame.panel)
    else fresh.push(view)
  }
  if (!fresh.length) return result
  const obstacles = [...scene.obstacles(), ...result.values()]
  const groups = new Map<string, LiveView[]>()
  for (const view of fresh) {
    const id = arrange ? view.card : view.session
    const group = groups.get(id)
    if (group) group.push(view)
    else groups.set(id, [view])
  }
  const ordered = arrange ? [...groups].sort(([a], [b]) => a.localeCompare(b)) : groups
  for (const [, views] of ordered) {
    views.sort((a, b) => a.name.localeCompare(b.name) || a.session.localeCompare(b.session))
    const cells = panelGrid(views)
    const bounds = cells.reduce(union)
    const block = placePanel(scene.outlineRect(views[0].card), bounds, obstacles)
    obstacles.push(block)
    views.forEach((view, i) => {
      const cell = cells[i]
      const rect = { ...cell, x: block.x + cell.x, y: block.y + cell.y }
      viewFrames.frame(view, 0).panel = rect
      result.set(view, rect)
    })
  }
  return result
}

/** Arrange a Card's panels in rows with shared column widths. */
function panelGrid(views: LiveView[]): Rect[] {
  const columns = Math.ceil(Math.sqrt(views.length))
  const widths = Array<number>(columns).fill(0)
  const cells = views.map((view, i) => {
    const width = Math.max(240, Math.min(480, view.width || 400))
    const height = Math.max(160, Math.min(360, view.height || 280))
    widths[i % columns] = Math.max(widths[i % columns], width)
    return { x: 0, y: 0, width, height }
  })
  let x = 0, y = 0, bottom = 0
  cells.forEach((cell, i) => {
    if (i && i % columns === 0) { x = 0; y = bottom + 16 }
    cell.x = x
    cell.y = y
    x += widths[i % columns] + 16
    bottom = Math.max(bottom, y + cell.height)
  })
  return cells
}

/** Search outwards on each side, preferring the right at equal distance. */
function placePanel(card: Rect, { width, height }: Rect, obstacles: Rect[]): Rect {
  const free = (x: number, y: number) => !obstacles.some(r =>
    x < r.x + r.width + 16 && r.x < x + width + 16 && y < r.y + r.height + 16 && r.y < y + height + 16)
  let best: Rect | undefined
  let cost = Infinity
  function consider(x: number, y: number) {
    const dx = Math.max(0, x - card.x - card.width, card.x - x - width)
    const dy = Math.max(0, y - card.y - card.height, card.y - y - height)
    const side = x >= card.x + card.width ? 0 : y >= card.y + card.height ? 40 : x + width <= card.x ? 80 : 120
    const score = Math.hypot(dx, dy) + side + Math.abs(dx >= dy ? y - card.y : x - card.x) / 4
    if (score < cost && free(x, y)) {
      best = { x, y, width, height }
      cost = score
    }
  }
  for (let gap = 56; gap <= 1400 && gap < cost; gap += 20) {
    const left = card.x - width - gap, right = card.x + card.width + gap
    const top = card.y - height - gap, bottom = card.y + card.height + gap
    consider(right, card.y)
    if (cost === 56) return best!
    consider(card.x, bottom)
    consider(left, card.y)
    consider(card.x, top)
    for (let y = top; y <= bottom; y += 20) {
      consider(right, y)
      consider(left, y)
    }
    for (let x = left; x <= right; x += 20) {
      consider(x, bottom)
      consider(x, top)
    }
  }
  if (best) return best
  const x = obstacles.reduce((edge, r) => Math.max(edge, r.x + r.width + 16), card.x + card.width + 56)
  return { x, y: card.y, width, height }
}
