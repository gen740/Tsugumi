import * as H from '../../shared/gen/tsugumi/host'
import { Holder } from '../../shared/gen/tsugumi/service/holder'
import { StartupErrorKind } from '../../shared/gen/tsugumi/state/startup-error-kind'
import { L } from '../i18n'
import { hostCall } from './host'
import { s } from './rpc'

// Words for hostd's stages are presentation: each UI keeps its own text
// rather than hostd sending it.
function stageText(stage: H.EnvironmentStage): string | undefined {
  switch (stage) {
    case H.EnvironmentStage.vm_checking_store:
    case H.EnvironmentStage.vm_checking_store_upgrade: return L('修復中')
    case H.EnvironmentStage.vm_image: return L('展開中')
    case H.EnvironmentStage.vm_disk:
    case H.EnvironmentStage.vm_store:
    case H.EnvironmentStage.vm_nix:
    case H.EnvironmentStage.vm_network: return L('準備中')
    case H.EnvironmentStage.connecting: return L('応答待ち')
    case H.EnvironmentStage.vm_boot:
    case H.EnvironmentStage.vm_supervisor:
    case H.EnvironmentStage.starting_daemon: return L('起動中')
    case H.EnvironmentStage.unspecified: return undefined
  }
}

export interface EnvPublicState {
  executionScopeUnavailable?: boolean
  state: 'stopped' | 'starting' | 'ready' | 'failed'
  message?: string
  /** While starting in the VM: the step, and how far along the start is. */
  stage?: H.EnvironmentStage
  fraction?: number
  log?: string
  staleProjectState?: boolean
  invalidDocument?: { path: string; message: string }
  /** The tsugumi.json at `path` is valid except that it leaves out these run
   *  settings; hostd can add them at a new project's values. */
  missingRunSettings?: { path: string; settings: string[] }
  endpoint?: string
  token?: string
  projectId?: string
  readyFile?: string
}

export function environmentState(value: H.EnvironmentStateT): EnvPublicState {
  switch (value.phase) {
    case H.EnvironmentPhase.Ready:
      return { state: 'ready', endpoint: s(value.endpoint), token: s(value.token), projectId: s(value.projectId),
        readyFile: s(value.readyFile), executionScopeUnavailable: value.executionScopeUnavailable }
    case H.EnvironmentPhase.Starting:
      return { state: 'starting', message: L('起動中') }
    case H.EnvironmentPhase.Failed: {
      const message = s(value.message)
      const error = value.startupError
      const invalidDocument = error?.kind === StartupErrorKind.invalid_document
        ? { path: s(error.path), message: s(error.message) }
        : undefined
      const missingRunSettings = error?.kind === StartupErrorKind.missing_run_settings
        ? { path: s(error.path), settings: error.missingRunSettings.map((name) => s(name)) }
        : undefined
      return { state: 'failed', message: value.failureCode === H.EnvironmentFailureCode.NoProjectSlot ? noProjectSlot(value.slotHolders) : message,
        log: s(value.log), invalidDocument, ...(missingRunSettings && { missingRunSettings }), ...(error?.kind === StartupErrorKind.stale_project_state && { staleProjectState: true }) }
    }
    default:
      return { state: 'stopped' }
  }
}

// hostd's English no_project_slot failure, in this UI's words.
function noProjectSlot(holders: H.SlotHolderT[]): string {
  const list = holders.map((holder) => {
    const name = s(holder.name)
    if (holder.reason === Holder.page) return L('{0}（ウィンドウで表示中）', name)
    if (holder.reason === Holder.session) return L('{0}（MCP またはコマンドのセッションが開いています）', name)
    return L('{0}（実行中）', name)
  }).join(L('、'))
  return L('共有 VM のプロジェクト枠がすべて使われています: {0}。そのどれかのウィンドウを閉じるか、開いたセッションで閉じる（tsugumi_close）かセッションを終えるか、実行が終わるのを待ってください。', list)
}

export function environmentProgress(value: H.EnvironmentProgressT): EnvPublicState {
  const stage = value.stage
  return { state: 'starting', message: stageText(stage), stage, fraction: value.fraction ?? undefined }
}

async function request(project: string, action: H.EnvironmentAction) {
  return environmentState(await hostCall<H.EnvironmentStateT>(H.RequestPayload.EnvironmentRequest,
    new H.EnvironmentRequestT(project, action, action !== H.EnvironmentAction.Stop ? [location.origin] : [], []),
    H.ReplyPayload.EnvironmentState))
}

/** How a start treats the project first: as it is, with its old store moved
 *  aside, or with the run settings its tsugumi.json leaves out added. */
export type StartAction = 'start' | 'moveAside' | 'addRunSettings'
const startActions: Record<StartAction, H.EnvironmentAction> = {
  start: H.EnvironmentAction.Start,
  moveAside: H.EnvironmentAction.MoveAsideAndOpen,
  addRunSettings: H.EnvironmentAction.AddRunSettingsAndOpen,
}

export const environmentHost = {
  start: (project: string, action: StartAction = 'start') => request(project, startActions[action]),
  stop: (project: string) => request(project, H.EnvironmentAction.Stop),
  async list() {
    const result = await hostCall<H.EnvironmentListT>(H.RequestPayload.EnvironmentListRequest,
      new H.EnvironmentListRequestT(), H.ReplyPayload.EnvironmentList)
    return result.environments.map((entry) => ({
      name: s(entry.name), key: s(entry.state!.key), state: environmentState(entry.state!),
    }))
  },
}
