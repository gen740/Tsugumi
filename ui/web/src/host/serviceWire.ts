import { settingBytes, settingValue } from '../../shared/structuredValue'
import { Client } from '../../shared/gen/tsugumi/trace/client'
import { hostLanguage } from '../i18n'
import * as H from '../../shared/gen/tsugumi/host'
import { RuntimeAction } from '../../shared/gen/tsugumi/host/runtime-action'
import { AttachFoldersRequestT } from '../../shared/gen/tsugumi/host/attach-folders-request'
import { EnvironmentRequestT } from '../../shared/gen/tsugumi/host/environment-request'
import { EnvironmentAction } from '../../shared/gen/tsugumi/host/environment-action'
import { HostRuntimeRequestT } from '../../shared/gen/tsugumi/host/host-runtime-request'
import { EventPayload as HostEventPayload } from '../../shared/gen/tsugumi/host/event-payload'
import { SettingT } from '../../shared/gen/tsugumi/host/setting'
import { SettingsGetRequestT as HSettingsGetRequest } from '../../shared/gen/tsugumi/host/settings-get-request'
import { SettingsUpdateRequestT as HSettingsUpdateRequest } from '../../shared/gen/tsugumi/host/settings-update-request'
import { ExecutionProjectAuthorizeRequestT } from '../../shared/gen/tsugumi/host/execution-project-authorize-request'
import { ExecutionProjectRevokeRequestT } from '../../shared/gen/tsugumi/host/execution-project-revoke-request'
import { DemoListRequestT as HDemoListRequest } from '../../shared/gen/tsugumi/host/demo-list-request'
import { HandoffRequestT } from '../../shared/gen/tsugumi/agent/handoff-request'
import { CallIdRequestT } from '../../shared/gen/tsugumi/agent/call-id-request'
import { HostRecentListRequestT as HHostRecentListRequest } from '../../shared/gen/tsugumi/host/host-recent-list-request'
import { HostProjectDefaultsRequestT as HHostProjectDefaultsRequest } from '../../shared/gen/tsugumi/host/host-project-defaults-request'
// Binary service adapters. Tool inputs remain open-ended JSON.
import * as fb from 'flatbuffers'
import { Message as AgentMessage, MessageT as AgentMessageT } from '../../shared/gen/tsugumi/agent/message'
import { RequestT as AgentRequestT } from '../../shared/gen/tsugumi/agent/request'
import { RequestPayload as AgentRequestPayload } from '../../shared/gen/tsugumi/agent/request-payload'
import { ReplyPayload as AgentReplyPayload } from '../../shared/gen/tsugumi/agent/reply-payload'
import { Payload as AgentPayload } from '../../shared/gen/tsugumi/agent/payload'
import { Message as HostMessage, MessageT as HostMessageT } from '../../shared/gen/tsugumi/host/message'
import { RequestT as HostRequestT } from '../../shared/gen/tsugumi/host/request'
import { RequestPayload as HostRequestPayload } from '../../shared/gen/tsugumi/host/request-payload'
import { Payload as HostPayload } from '../../shared/gen/tsugumi/host/payload'
import { SkillsListRequestT as HSkillsListRequest } from '../../shared/gen/tsugumi/host/skills-list-request'
import { HelloRequestT as AHelloRequest } from '../../shared/gen/tsugumi/service/hello-request'
import { EventsRequestT as AEventsRequest } from '../../shared/gen/tsugumi/agent/events-request'
import { DecisionResolveRequestT as ADecisionResolveRequest } from '../../shared/gen/tsugumi/agent/decision-resolve-request'
import { DecisionListRequestT as ADecisionListRequest } from '../../shared/gen/tsugumi/agent/decision-list-request'
import { DemoReadRequestT as HDemoReadRequest } from '../../shared/gen/tsugumi/host/demo-read-request'
import { HelloRequestT as HHelloRequest } from '../../shared/gen/tsugumi/service/hello-request'
import { RegisterProjectRequestT as HRegisterProjectRequest } from '../../shared/gen/tsugumi/host/register-project-request'
import { RegisterFolderRequestT as HRegisterFolderRequest } from '../../shared/gen/tsugumi/host/register-folder-request'
import { HostProjectInfoRequestT as HHostProjectInfoRequest } from '../../shared/gen/tsugumi/host/host-project-info-request'
import { HostProjectCreateRequestT as HHostProjectCreateRequest } from '../../shared/gen/tsugumi/host/host-project-create-request'
import { HostProjectDuplicateRequestT as HHostProjectDuplicateRequest } from '../../shared/gen/tsugumi/host/host-project-duplicate-request'
import { HostDemoListRequestT as HHostDemoListRequest } from '../../shared/gen/tsugumi/host/host-demo-list-request'
import { HostDemoCopyRequestT as HHostDemoCopyRequest } from '../../shared/gen/tsugumi/host/host-demo-copy-request'
import { HostRecentRememberRequestT as HHostRecentRememberRequest } from '../../shared/gen/tsugumi/host/host-recent-remember-request'
import { HostRecentForgetRequestT as HHostRecentForgetRequest } from '../../shared/gen/tsugumi/host/host-recent-forget-request'

import { GuideGetRequestT } from '../../shared/gen/tsugumi/host/guide-get-request'
import { FailureCode } from '../../shared/gen/tsugumi/service/failure-code'
import { GuideAdvanceRequestT } from '../../shared/gen/tsugumi/host/guide-advance-request'
import { GuideInputT } from '../../shared/gen/tsugumi/host/guide-input'

export class CoreHostError extends Error {
  constructor(readonly code: FailureCode, message: string, readonly requestId?: string) { super(message) }
}

function enumValue(e: any, value: unknown): number {
  if (value === undefined) return 0
  const n = typeof value === 'string' ? e[value] : value
  return n
}
export function hostMethod(method: string): boolean {
  return method !== 'HelloRequest' && typeof (HostRequestPayload as any)[method] === 'number'
}

function request(method: string, v: any, host: boolean): fb.IGeneratedObject {
  if (host) switch (method) {
    case 'DemoListRequest': return new HDemoListRequest()
    case 'DemoReadRequest': return new HDemoReadRequest(v.path)
    case 'GuideGetRequest': return new GuideGetRequestT(v.session_id, hostLanguage(v.language))
    case 'GuideAdvanceRequest': {
      const e = v.event ?? {}
      return new GuideAdvanceRequestT(v.session_id, hostLanguage(v.language), new GuideInputT(e.kind ?? 0, e.text, e.project, e.demo, e.title,
        e.connected, e.active, e.run, e.state ?? 0, e.expected_step))
    }
    case 'AttachFoldersRequest': return new AttachFoldersRequestT(v.project, v.folders ?? [])
    case 'EnvironmentRequest': return new EnvironmentRequestT(v.project, enumValue(EnvironmentAction, v.action), v.origins ?? [], v.folders ?? [])
    case 'HostRuntimeRequest': return new HostRuntimeRequestT(enumValue(RuntimeAction, v.action), v.project_id, v.project, v.command ?? 0)
    case 'SettingsGetRequest': return new HSettingsGetRequest(v.profile)
    case 'SettingsUpdateRequest': return new HSettingsUpdateRequest(v.profile, v.revision ?? '',
      (v.changes ?? []).map((s: any) => new SettingT(s.key, settingBytes(s.value))))
    case 'ExecutionServicesRequest': return new H.ExecutionServicesRequestT()
    case 'ExecutionServicePutRequest': return new H.ExecutionServicePutRequestT(v.id, v.name, v.endpoint, v.workerPublicKey, v.verify)
    case 'ExecutionProbeRemeasureRequest': return new H.ExecutionProbeRemeasureRequestT(v.id ?? null)
    case 'ExecutionServiceRemoveRequest': return new H.ExecutionServiceRemoveRequestT(v.id)
    case 'ExecutionProjectAuthorizeRequest': return new ExecutionProjectAuthorizeRequestT(v.project_id, v.path, v.control_dir, v.guest)
    case 'ExecutionProjectRevokeRequest': return new ExecutionProjectRevokeRequestT(v.project_id)

    case 'HostRecentListRequest': return new HHostRecentListRequest()
    case 'HostProjectDefaultsRequest': return new HHostProjectDefaultsRequest()
    case 'HelloRequest': return new HHelloRequest(v.token, Client.Web)
    case 'RegisterProjectRequest': return new HRegisterProjectRequest(v.project_id, v.endpoint, v.token, v.title, v.path)
    case 'RegisterFolderRequest': return new HRegisterFolderRequest(v.project_id, v.resource_id, v.folder, v.title)
    case 'SkillsListRequest': return new HSkillsListRequest(v.project_path, v.folders)
    case 'HostProjectInfoRequest': return new HHostProjectInfoRequest(v.path)
    case 'HostProjectCreateRequest': return new HHostProjectCreateRequest(v.parent, v.name)
    case 'HostProjectDuplicateRequest': return new HHostProjectDuplicateRequest(v.path, v.parent, v.name)
    case 'HostDemoListRequest': return new HHostDemoListRequest(hostLanguage(v.language))
    case 'HostDemoCopyRequest': return new HHostDemoCopyRequest(v.id, v.parent, hostLanguage(v.language))
    case 'HostRecentRememberRequest': return new HHostRecentRememberRequest(v.path)
    case 'HostRecentForgetRequest': return new HHostRecentForgetRequest(v.paths)
    case 'HostHomeRequest': return new H.HostHomeRequestT()
    case 'HostRevealRequest': return new H.HostRevealRequestT(v.path)
    case 'HostFolderListRequest': return new H.HostFolderListRequestT(v.path)
    case 'HostFolderCreateRequest': return new H.HostFolderCreateRequestT(v.parent, v.name)
    case 'HostActivityRequest': return new H.HostActivityRequestT()
    case 'HostPageRequest': return new H.HostPageRequestT(v.project, !!v.detached)
  }
  else switch (method) {
    case 'CallIdRequest': return new CallIdRequestT(v.conversation_id, v.name, v.arguments_json, v.project_id)
    case 'HandoffRequest': return new HandoffRequestT(v.project_id, v.kind, v.cards)
    case 'HelloRequest': return new AHelloRequest(v.token, Client.Web)
    case 'EventsRequest': return new AEventsRequest(v.conversation_id, BigInt(v.after_seq ?? 0), v.limit)
    case 'DecisionResolveRequest': return new ADecisionResolveRequest(v.request_id, v.allow)
    case 'DecisionListRequest': return new ADecisionListRequest(v.conversation_id, v.request_id, v.project_id, v.pending_only ?? false, BigInt(v.cursor ?? 0))
  }
  throw new Error(`Unknown ${host ? 'Host' : 'Agent'} request: ${method}`)
}
export function encodeRequest(method: string, value: unknown, id: bigint, host: boolean): Uint8Array {
  const builder = new fb.Builder()
  const payload = request(method, value, host)
  if (host) {
    const tag = (HostRequestPayload as any)[method] as HostRequestPayload
    const message = new HostMessageT(id, HostPayload.Request, new HostRequestT(tag, payload as never))
    HostMessage.finishMessageBuffer(builder, message.pack(builder))
  } else {
    const tag = (AgentRequestPayload as any)[method] as AgentRequestPayload
    const message = new AgentMessageT(id, AgentPayload.Request, new AgentRequestT(tag, payload as never))
    AgentMessage.finishMessageBuffer(builder, message.pack(builder))
  }
  return builder.asUint8Array()
}

// Adapt generated native objects to the existing HTTP/SSE presentation DTOs.
// This walks typed fields; it does not parse or generate a JSON envelope.
function view(value: any): any {
  if (value === null || value === undefined) return undefined
  if (value instanceof SettingT) return { key: value.key, value: settingValue(value.value) }
  if (Array.isArray(value)) return value.map(view)
  if (typeof value === 'bigint') return Number(value)
  if (typeof value !== 'object') return value
  const out: Record<string, any> = {}
  const names: Record<string, string> = { projectId: 'project_id', resourceId: 'resource_id', conversationId: 'conversation_id', projectPath: 'project_path',
    trustedFolder: 'trusted_folder', sourceFolder: 'source_folder', nextSeq: 'next_seq', callId: 'call_id',
    inputJson: 'input' }
  for (const [key, v] of Object.entries(value)) {
    const name = names[key] ?? key
    if (v === null || v === undefined) {
      if (['title', 'text', 'projectId', 'conversationId', 'state'].includes(key)) out[name] = ''
      continue
    }
    if (key === 'nextCursor') { out.next_cursor = String(v); continue }
    out[name] = ['seq', 'nextSeq'].includes(key) ? v : view(v)
  }
  return out
}
export function decodeReply(bytes: Uint8Array, host: boolean): { id: bigint; value: any; error?: CoreHostError; event?: { type: string; value: any } } {
  const buffer = new fb.ByteBuffer(bytes)
  const message = host ? HostMessage.getRootAsMessage(buffer).unpack() : AgentMessage.getRootAsMessage(buffer).unpack()
  if (host && message.payloadType === HostPayload.Event && message.requestId === 0n && message.payload) {
    const event = message.payload as any
    return { id: 0n, value: undefined, event: { type: HostEventPayload[event.valueType], value: view(event.value) } }
  }
  const reply = message.payload as any
  if (reply.valueType === (host ? H.ReplyPayload.Failure : AgentReplyPayload.Failure)) {
    const failure = reply.value
    return { id: message.requestId, value: undefined,
      error: new CoreHostError(failure.code, failure.message, failure.requestId ?? undefined) }
  }
  let value = view(reply.value)
  if (host) {
    switch (reply.valueType) {
      case H.ReplyPayload.RecentList: value = value.projects; break
      case H.ReplyPayload.DemoList: value = value.demos; break
      case H.ReplyPayload.DemoPaths: value = value.paths; break
    }
  }
  return { id: message.requestId, value }
}
