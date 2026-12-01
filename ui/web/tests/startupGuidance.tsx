import assert from 'node:assert/strict'
import { renderToStaticMarkup } from 'react-dom/server.browser'
import * as H from '../shared/gen/tsugumi/host'
import { StartupErrorKind } from '../shared/gen/tsugumi/state/startup-error-kind'
import { translate } from '../shared/i18n'
import { ProjectSession } from '../src/model/session'
import { Workspace } from '../src/model/workspace'
import { environmentFailureText, WorkflowTabs } from '../src/ui/workbench'
import { R } from '../src/wire/rpc'
import { environmentState } from '../src/wire/environment'

const path = 'definitions/record/_card.json'
const message = `${path}: workerCapabilities is not allowed on type code`
const failed = Object.assign(new H.EnvironmentStateT(), {
  phase: H.EnvironmentPhase.Failed, message: 'tsugumid exited.',
  startupError: Object.assign(new H.StartupErrorT(), { kind: StartupErrorKind.invalid_document, path, message }),
})
const session = new ProjectSession('/project', 'key', 'Project')
const workspace = new Workspace()
session.environment = environmentState(failed)
const markup = renderToStaticMarkup(<WorkflowTabs session={session} workspace={workspace} />)
assert.ok(markup.includes(`プロジェクト内の「${path}」は、このバージョンの Tsugumi では無効です。`))
assert.ok(markup.includes(message))
assert.ok(markup.includes('エラーメッセージで指摘された箇所を修正または削除してから、再試行してください。'))
assert.ok(!markup.includes('ログを確認してから、再試行してください。'))

const en = (text: string, ...values: unknown[]) => translate('en', text, values)
assert.deepEqual(environmentFailureText(session.environment, en), {
  message: `The project file “${path}” is invalid for this version of Tsugumi.\n${message}`,
  recovery: 'Correct or remove what the error message identifies, then retry.',
})

assert.ok(!markup.includes('実行の設定を追加して開く'))

// Only the typed failure "tsugumi.json leaves out run settings" offers to
// add them, naming each one; pressing it asks hostd for that start.
const missingRunSettings = ['runWorkerLimit', 'nixJobs']
failed.startupError = Object.assign(new H.StartupErrorT(), {
  kind: StartupErrorKind.missing_run_settings, path: 'tsugumi.json',
  message: 'tsugumi.json: runWorkerLimit, nixJobs are required', missingRunSettings,
})
session.environment = environmentState(failed)
assert.deepEqual(session.environment.missingRunSettings, { path: 'tsugumi.json', settings: missingRunSettings })
const missing = renderToStaticMarkup(<WorkflowTabs session={session} workspace={workspace} />)
assert.ok(missing.includes('プロジェクト内の「tsugumi.json」に、実行の設定 runWorkerLimit, nixJobs が書かれていません。'))
assert.ok(missing.includes('実行の設定を追加して開く'))
assert.deepEqual(environmentFailureText(session.environment, en), {
  message: 'The project file “tsugumi.json” does not write the run settings runWorkerLimit, nixJobs. This version of Tsugumi requires them.',
  recovery: '“Add Run Settings and Open” writes them into this file at the values a new project gets, then opens the project. You can check and change the values in the project settings.',
})
const actions: (string | undefined)[] = []
session.refreshProjectTrust = async () => {}
session.environmentHost = { ...session.environmentHost, start: async (_project, action) => {
  actions.push(action)
  return environmentState(failed)
} }
session.start('addRunSettings')
await new Promise((resolve) => setTimeout(resolve, 0))
assert.deepEqual(actions, ['addRunSettings'])

failed.startupError.kind = StartupErrorKind.stale_project_state
session.environment = environmentState(failed)
const stale = renderToStaticMarkup(<WorkflowTabs session={session} workspace={workspace} />)
assert.ok(stale.includes('退避して開く'))
assert.ok(stale.includes('このプロジェクトの保存データは古い形式です。'))
const open = Object.assign(new R.OpenResultT(), { snapshot: new R.ProjectSnapshotT(), movedState: '.tsugumi/old-20261130T010203Z' })
const receiver = session as unknown as { applyOpen(open: R.OpenResultT): void }
receiver.applyOpen(open)
assert.equal(session.notice, '古い保存データを「.tsugumi/old-20261130T010203Z」に退避しました。不要になったら削除できます。')
session.notice = undefined
open.movedState = ''
receiver.applyOpen(open)
assert.equal(session.notice, undefined)

failed.startupError = null
failed.log = 'time error cannot open the project: permission denied'
session.environment = environmentState(failed)
const generic = renderToStaticMarkup(<WorkflowTabs session={session} workspace={workspace} />)
assert.ok(generic.includes('ログを確認してから、再試行してください。'))
assert.equal(environmentFailureText(session.environment, en).recovery, 'Check the log, then retry.')
session.dispose()
