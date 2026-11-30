import assert from 'node:assert/strict'
import { setImmediate } from 'node:timers/promises'
import { act, create } from 'react-test-renderer'
import { L } from '../src/i18n'
import type { CardEditorModel } from '../src/model/cardEditor'
import type { ProjectSession } from '../src/model/session'
import { D, R } from '../src/wire/rpc'
import { CardExecutionView } from '../src/ui/history'

const card = new D.CardPathT(['loop'])
async function update(action: () => void) {
  act(action)
  await setImmediate()
}
const run = Object.assign(new R.RunSummaryT(), {
  status: Object.assign(new R.RunStatusT(), { runId: 'run', state: D.RunState.succeeded, endedAt: 1000n }),
  target: card,
})
for (const count of [525n, 1n, 0n]) {
  const requests: bigint[] = []
  const session = {
    subscribe: () => () => {},
    displayPath: (segments: string[]) => segments.join('/'),
    rpc: {
      history: async () => ({ runs: [run] }),
      latestInvocations: async () => ({
        records: [
          { card: new D.CardPathT(['other']), invocation: 17n },
          ...(count ? [{ card, invocation: count }] : []),
        ],
        batches: [],
      }),
      record: async (id: string, path: string[], number: bigint, followLatest: boolean) => {
        assert.equal(id, 'run')
        assert.deepEqual(path, ['loop'])
        assert.equal(followLatest, false)
        requests.push(number)
        return Object.assign(new R.RecordResultT(), {
          run, exists: true, selectedInvocation: number, aggregate: new R.AggregateT(count),
          status: new R.HistoryStateT(D.CardState.succeeded),
          record: Object.assign(new R.InvocationRecordT(), {
            summary: Object.assign(new R.InvocationSummaryT(), { card, invocation: number, implementationLabel: 'worker-' + number }),
          }),
        })
      },
    },
  } as unknown as ProjectSession
  let tree!: ReturnType<typeof create>
  await update(() => { tree = create(<CardExecutionView session={session} model={{ cardKey: 'loop' } as CardEditorModel} />) })
  try {
    // Mount reads the run, latest invocation and record in successive effects.
    const loaded = count ? 'worker-' + count : L('呼び出しなし')
    const deadline = Date.now() + 5000
    while (!JSON.stringify(tree.toJSON()).includes(loaded)) {
      assert.ok(Date.now() < deadline, 'The initial invocation did not load')
      await setImmediate()
    }
    if (count <= 1n) {
      assert.equal(tree.root.findAllByType('input').length, 0)
      assert.ok(JSON.stringify(tree.toJSON()).includes(count ? L('この実行で 1 回だけ') : L('呼び出しなし')))
      assert.deepEqual(requests, count ? [1n] : [])
      continue
    }
    const field = () => tree.root.findByType('input')
    const button = (name: string) => tree.root.findByProps({ 'aria-label': name })
    const previous = () => button(L('前の呼び出し'))
    const next = () => button(L('次の呼び出し'))
    const edit = (value: string) => act(() => field().props.onChange({ target: { value } }))
    const enter = () => update(() => field().props.onKeyDown({ key: 'Enter', nativeEvent: {} }))
    const blur = () => update(() => field().props.onBlur())
    const click = (control: ReturnType<typeof button>) => update(() => control.props.onClick({ stopPropagation() {} }))

    assert.equal(field().props.value, '525')
    assert.ok(next().props.disabled)
    await click(previous())
    await click(next())
    edit('501')
    await enter()
    assert.ok(JSON.stringify(tree.toJSON()).includes('worker-501'))
    for (const invalid of ['526', '0', 'abc', '1.5', '']) {
      edit(invalid)
      await blur()
      assert.equal(field().props.value, '501')
      assert.equal(tree.root.findByProps({ role: 'alert' }).children.join(''), L('1 から {0} までの整数を入力してください。', count))
    }
    edit('1')
    await blur()
    assert.ok(previous().props.disabled)
    await click(next())
    assert.deepEqual(requests, [525n, 524n, 525n, 501n, 1n, 2n])
  } finally {
    act(() => tree.unmount())
  }
}
