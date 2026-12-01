import assert from 'node:assert/strict'
import { create } from 'react-test-renderer'
import * as H from '../shared/gen/tsugumi/host'
import { McpConnectionRow } from '../src/ui/mcpConnections'

const row = new H.McpConnectionT('grant', 'client', '', 'abcd1234', true)
const actions: H.McpAction[] = []
const render = () => create(<McpConnectionRow row={row} act={(id, action) => {
  assert.equal(id, 'grant')
  actions.push(action)
}} />)
const click = { stopPropagation() {} }
const pending = render()
assert.match(JSON.stringify(pending.toJSON()), /abcd1234/)
for (const button of pending.root.findAllByType('button')) button.props.onClick(click)
row.pending = false
const connected = render()
assert.doesNotMatch(JSON.stringify(connected.toJSON()), /abcd1234/)
connected.root.findByType('button').props.onClick(click)
assert.deepEqual(actions, [H.McpAction.Approve, H.McpAction.Refuse, H.McpAction.Revoke])
