import assert from 'node:assert/strict'

// The session's module reads the page when it loads, and listens to the server.
const page = globalThis as Record<string, unknown>
page.document ??= { documentElement: { dataset: {}, style: {} }, addEventListener() {} }
page.window ??= globalThis
page.matchMedia ??= () => ({ matches: false, addEventListener() {} })
page.EventSource ??= class { addEventListener() {} close() {} }
const { canvasBirdBox, perchScale } = await import('../src/model/guide')

// With the zoom when zoomed out; never too small to see, never past its own size.
assert.equal(perchScale('0.7'), 0.7)
assert.equal(perchScale('0.39'), 0.45)
assert.equal(perchScale('0.2'), 0.45)
assert.equal(perchScale('1'), 1)
assert.equal(perchScale('3'), 1)
// What the guide points at off the canvas has no zoom: the bird is as it is.
assert.equal(perchScale(undefined), 1)

// World offsets scale once. Screen coordinates already include the transform.
const full = canvasBirdBox({ x: 100, y: 50 }, 1)
const half = canvasBirdBox({ x: 100, y: 50 }, 0.5)
assert.equal(half.width, full.width / 2)
assert.equal(half.height, full.height / 2)
assert.ok(Math.abs(half.left - (100 + full.left) / 2) < 1e-10)
assert.ok(Math.abs(half.top - (50 + full.top) / 2) < 1e-10)
