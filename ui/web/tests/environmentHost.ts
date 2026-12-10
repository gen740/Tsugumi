import assert from 'node:assert/strict'
import * as H from '../shared/gen/tsugumi/host'
import { environmentProgress, environmentState } from '../src/wire/environment'

const ready = Object.assign(new H.EnvironmentStateT(), {
  phase: H.EnvironmentPhase.Ready, endpoint: 'ws://localhost:1/rpc', token: 'session-token',
  projectId: 'project', readyFile: '/ready', executionScopeUnavailable: true,
})
assert.deepEqual(environmentState(ready), {
  state: 'ready', endpoint: 'ws://localhost:1/rpc', token: 'session-token', projectId: 'project',
  readyFile: '/ready', executionScopeUnavailable: true,
})
for (const stage of [H.EnvironmentStage.vm_checking_store, H.EnvironmentStage.vm_checking_store_upgrade]) {
  const progress = environmentProgress(new H.EnvironmentProgressT('/project', 'key', stage, 0.5, true))
  assert.equal(progress.state, 'starting')
  assert.equal(progress.fraction, 0.5)
  assert.equal(progress.message, '修復中')
}
