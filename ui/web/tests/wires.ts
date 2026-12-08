import assert from 'node:assert/strict'
import { WireRouter } from '../src/model/canvasKit'

const upper = { x: 0, y: 0, width: 80, height: 50 }
const lower = { x: -70, y: 70, width: 220, height: 90 }
const down = new WireRouter([upper, lower])
const from = { x: 40, y: upper.y + upper.height }
const to = { x: 52, y: lower.y }
const forward = down.route(from, to).pts
assert.deepEqual(forward[0], from)
assert.deepEqual(forward.at(-1), to)
assert.ok(forward.every((p) => p.y >= from.y && p.y <= to.y), 'a short wire stays between the ports')

const back = down.route({ x: 40, y: lower.y + lower.height }, { x: 40, y: upper.y })
assert.ok(back.pts.some((p) => p.x <= lower.x || p.x >= lower.x + lower.width), 'a feedback wire goes outside')

const wall = { x: 100, y: 45, width: 60, height: 30 }
const start = { x: 40, y: 50 }
const end = { x: 220, y: 60 }
const blocked = new WireRouter([wall]).route(start, end).pts
assert.deepEqual(blocked[0], start)
assert.deepEqual(blocked.at(-1), end)
for (const [index, point] of blocked.slice(1).entries()) {
  const prev = blocked[index]
  // A segment crossing the centerline inside the rectangle cuts through the obstacle.
  const middle = wall.x + wall.width / 2
  if (Math.min(prev.x, point.x) < middle && middle <= Math.max(prev.x, point.x)) {
    const y = prev.y + (point.y - prev.y) * (middle - prev.x) / (point.x - prev.x)
    assert.ok(y <= wall.y || y >= wall.y + wall.height, 'a forward wire detours around a Card')
  }
}
// A Card 20 to the left above another puts its clearance line on the lower
// Card's edge (Cards on a 20 grid are 240 wide). The loop keeps the full
// clearance beside the lower Card instead of running along that edge.
{
  const top = { x: 0, y: 0, width: 240, height: 76 }
  const bottom = { x: 20, y: 200, width: 240, height: 76 }
  const loop = new WireRouter([top, bottom]).route({ x: 200, y: 276 }, { x: 180, y: 0 }).pts
  for (const [index, q] of loop.slice(1).entries()) {
    const p = loop[index]
    if (p.x !== q.x || Math.max(p.y, q.y) <= bottom.y || Math.min(p.y, q.y) >= bottom.y + bottom.height) continue
    assert.ok(p.x >= bottom.x + bottom.width + 20 - 1e-6, `a loop keeps clear of the Card beside it (x ${p.x})`)
  }
}
// A wire that grazes an intermediate Card gets a clear straight lane and
// curved transitions. Hit testing samples those same transitions.
{
  const card = { x: 0, y: 120, width: 120, height: 80 }
  const path = new WireRouter([card]).route({ x: 120, y: 0 }, { x: 120, y: 320 })
  assert.match(path.d, /Q/)
  assert.ok(path.pts.some((q, i, pts) => i > 0 && q.x !== pts[i - 1].x && q.y !== pts[i - 1].y))
  assert.ok(path.pts.some((q, i, pts) => i > 0 && pts[i - 1].y <= 160 && q.y >= 160 &&
    Math.min(pts[i - 1].x, q.x) >= 140))
}
console.log('short wires: passed')
