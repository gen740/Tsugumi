import { snapToGrid } from './canvasKit'
import type { CardKey } from './documentValues'

/** An output needs this many connected inputs for its wires to branch at a junction (hostd's layout::junction_inputs):
 *  a person may place one from the Card menu. Arrange places one by itself only from three (layout::junction_fan). */
export const JUNCTION_INPUTS = 2
/** Where an output's junction goes (hostd's layout::junctions, the rule Arrange uses). Along the flow:
 *  in the middle of the free lane between the output and its nearest input, past the Cards spanning
 *  the inputs' width that reach into it (two grids past the output when no input is further along),
 *  on the grid when snapping. Across it: at the median of the inputs, moved to the nearer side of a
 *  Card it would fall on. */
export function junctionPlace(source: { x: number; y: number }, inputs: { x: number; y: number }[],
  cards: { x: number; y: number; width: number; height: number }[], grid: number, snap: boolean): { x: number; y: number } {
  const along = source.y, across = source.x
  const sides = inputs.map(p => p.x).sort((a, b) => a - b)
  const nearest = inputs.length ? Math.min(...inputs.map(p => p.y)) : along
  const low = Math.min(across, sides[0] ?? across), high = Math.max(across, sides.at(-1) ?? across)
  const extents = cards.map(r => ({ top: r.y, bottom: r.y + r.height, left: r.x, right: r.x + r.width }))
  let laneLow = along, laneHigh = nearest
  if (nearest > along) {
    for (let moved = true; moved;) {
      moved = false
      for (const e of extents) {
        if (e.left >= high || e.right <= low) continue
        if (e.top <= laneLow && e.bottom > laneLow && e.bottom < laneHigh) { laneLow = e.bottom; moved = true }
        if (e.top < laneHigh && e.bottom >= laneHigh && e.top > laneLow) { laneHigh = e.top; moved = true }
      }
    }
  }
  let at = nearest > along ? laneLow + (laneHigh - laneLow) / 2 : along + 2 * grid
  if (snap) {
    const snapped = snapToGrid(at, grid)
    if (snapped > laneLow && (nearest <= along || snapped < laneHigh)) at = snapped
  }
  const middle = Math.floor(sides.length / 2)
  let side = !sides.length ? across : sides.length % 2 ? sides[middle] : (sides[middle - 1] + sides[middle]) / 2
  const margin = grid / 2
  for (let pass = 0; pass <= extents.length; pass++) {
    let moved = false
    for (const e of extents) {
      if (at <= e.top || at >= e.bottom || side <= e.left - margin || side >= e.right + margin) continue
      side = side - (e.left - margin) <= (e.right + margin) - side ? e.left - margin : e.right + margin
      moved = true
    }
    if (!moved) break
  }
  return { x: side, y: at }
}
/** Where the wires of one output split (world units): layout only, never a Card or a connection. */
export interface JunctionPlace {
  card: CardKey
  port: string
  at: { x: number; y: number }
}
