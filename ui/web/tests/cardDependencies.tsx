import assert from 'node:assert/strict'
import { setImmediate } from 'node:timers/promises'
import { act, create } from 'react-test-renderer'
import { L } from '../src/i18n'
import { D, R, RPCFailure } from '../src/wire/rpc'
import { ProjectSession } from '../src/model/session'
import { CardEditorModel } from '../src/model/cardEditor'
import { Button } from '../src/ui/controls'
import { DependenciesCategory } from '../src/ui/cardLog'

const session = new ProjectSession('/p', 'k', 'p')
session.kind = () => 'code'
const model = new CardEditorModel(session, 'nested/example')
const calls: string[][] = []
const reason = 'Worker selection can produce different Card build plans'
const output = '/nix/store/example'
const paths = ['/nix/store/dependency', output]
const reply = Object.assign(new R.CardDependenciesResultT(), {
  system: 'aarch64-linux', derivation: output + '.drv', output, built: false, paths: [],
})
Object.defineProperty(session, 'rpc', { value: {
  async cardDependencies(card: string[]) {
    calls.push(card)
    if (calls.length === 3) throw new RPCFailure({ kind: D.FailureKind.unsupported, diagnostic: reason })
    return calls.length === 1 ? reply : { ...reply, built: true, paths }
  },
} })

let tree!: ReturnType<typeof create>
act(() => { tree = create(<DependenciesCategory model={model} />) })
const toggle = async () => {
  act(() => { tree.root.findByProps({ className: 'disclosure-head' }).props.onClick() })
  await setImmediate()
}
const text = () => JSON.stringify(tree.toJSON())
assert.equal(calls.length, 0)
await toggle()
assert.ok(text().includes(L('この Card はまだビルドされていません。ビルド後に依存一覧を表示できます。')))
for (const value of [reply.system, reply.derivation, output]) assert.ok(text().includes(value))
assert.equal(tree.root.findAllByType('input').length, 0)

await toggle()
await toggle()
assert.deepEqual(tree.root.findAllByType('code').map(row => row.children[0]), paths)
act(() => { tree.root.findByType('input').props.onChange({ target: { value: 'DEPEND' } }) })
assert.deepEqual(tree.root.findAllByType('code').map(row => row.children[0]), [paths[0]])
const copied: string[] = []
const original = Object.getOwnPropertyDescriptor(navigator, 'clipboard')
try {
  Object.defineProperty(navigator, 'clipboard', { configurable: true, value: { writeText: (p: string) => copied.push(p) } })
  tree.root.findAllByType(Button).find(b => b.props.children === L('パスをコピー'))!.props.onClick()
  assert.deepEqual(copied, [paths[0]])
} finally {
  if (original) Object.defineProperty(navigator, 'clipboard', original)
  else Reflect.deleteProperty(navigator, 'clipboard')
}

await toggle()
assert.equal(tree.root.findAllByType('code').length, 0)
await toggle()
assert.ok(text().includes(L('この Card の依存を照会できません')))
assert.ok(text().includes(reason))
assert.equal(tree.root.findAllByType('input').length, 0)
assert.deepEqual(calls, Array.from({ length: 3 }, () => ['nested', 'example']))
act(() => { tree.unmount() })
