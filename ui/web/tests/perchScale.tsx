// The Agent's bird beside a Card goes with the canvas's zoom, as the helpers' birds
// do: at 39% a bird of 90 points stood over the Cards it was working on.
import assert from 'node:assert/strict'

// The session's module reads the page when it loads, and listens to the server.
const page = globalThis as Record<string, unknown>
page.document ??= { documentElement: { dataset: {}, style: {} }, addEventListener() {} }
page.window ??= globalThis
page.matchMedia ??= () => ({ matches: false, addEventListener() {} })
page.EventSource ??= class { addEventListener() {} close() {} }
const { BIRD, perchScale } = await import('../src/model/helperBirds')

// With the zoom when zoomed out; never too small to see, never past its own size.
assert.equal(perchScale('0.7'), 0.7)
assert.equal(perchScale('0.39'), 0.45)
assert.equal(perchScale('0.2'), 0.45)
assert.equal(perchScale('1'), 1)
assert.equal(perchScale('3'), 1)
// What the guide points at off the canvas has no zoom: the bird is as it is.
assert.equal(perchScale(undefined), 1)

// At 39% it is half its size, and still larger than a helper there.
{
  const lead = 90 * perchScale('0.39')
  const helper = 680 * BIRD.scale * 0.39 * BIRD.helperScale
  assert.ok(lead < 45)
  assert.ok(lead > helper)
}

console.log('perch scale behavior: passed')
