import FlatBuffers
import Foundation
import TsugumiRPC

/// Generated FlatBuffers objects are adapted to the application's presentation
/// values.
enum ServiceWire {
  static func hostMethod(_ method: String) -> Bool {
    return hostMethods.contains(method)
  }
  private static let hostMethods: Set<String> = [
    "IdentifierReserveRequest", "DemoListRequest", "DemoReadRequest", "GuideGetRequest", "GuideAdvanceRequest",
    "EnvironmentRequest", "HostTerminalRequest", "ExecutionServicesRequest", "ExecutionProbeRemeasureRequest",
    "ExecutionServicePutRequest", "ExecutionServiceRemoveRequest", "ExecutionProjectAuthorizeRequest",
    "ExecutionProjectRevokeRequest", "RegisterProjectRequest", "SkillsListRequest", "ProjectTrustRequest",
    "SettingsGetRequest", "SettingsUpdateRequest", "HostProjectDefaultsRequest", "HostProjectInfoRequest",
    "HostProjectCreateRequest", "HostProjectDuplicateRequest", "HostDemoListRequest", "HostDemoCopyRequest",
    "HostRecentListRequest", "HostRecentRememberRequest", "HostRecentForgetRequest",
  ]

  /// The host's language for a request field: the enum itself, or the
  /// language code the app keeps in its settings ("en"; anything else is Japanese).
  static func hostLanguage(_ value: Any?) -> Tsugumi_Host_Language {
    if let language = value as? Tsugumi_Host_Language { return language }
    return value as? String == "en" ? .en : .ja
  }

  static func request(_ method: String, _ fields: [String: Any], host: Bool) throws -> (UInt8, NativeObject) {
    if host {
      switch method {

      case "DemoListRequest": return (Tsugumi_Host_RequestPayload.demolistrequest.rawValue, Tsugumi_Host_DemoListRequestT())
      case "DemoReadRequest":
        let v = Tsugumi_Host_DemoReadRequestT()
        v.path = fields["path"] as? String ?? ""
        return (Tsugumi_Host_RequestPayload.demoreadrequest.rawValue, v)

      case "GuideGetRequest":
        let v = Tsugumi_Host_GuideGetRequestT()
        v.sessionId = fields["session_id"] as? String ?? "desktop"
        v.language = hostLanguage(fields["language"])
        return (Tsugumi_Host_RequestPayload.guidegetrequest.rawValue, v)
      case "GuideAdvanceRequest":
        let v = Tsugumi_Host_GuideAdvanceRequestT()
        v.sessionId = fields["session_id"] as? String ?? "desktop"
        v.language = hostLanguage(fields["language"])
        let f = fields["event"] as? [String: Any] ?? [:]
        let e = Tsugumi_Host_GuideInputT()
        e.kind = f["kind"] as? Tsugumi_Host_GuideInputKind ?? .unspecified
        e.text = f["text"] as? String; e.project = f["project"] as? String
        e.demo = f["demo"] as? String; e.title = f["title"] as? String
        e.connected = f["connected"] as? Bool ?? false; e.active = f["active"] as? Bool ?? false
        e.run = f["run"] as? String; e.state = f["state"] as? Tsugumi_Data_RunState ?? .unspecified
        e.expectedStep = f["expected_step"] as? String
        v.event = e
        return (Tsugumi_Host_RequestPayload.guideadvancerequest.rawValue, v)
      case "EnvironmentRequest":
        let v = Tsugumi_Host_EnvironmentRequestT()
        v.project = fields["project"] as? String ?? ""
        v.action = fields["action"] as? Tsugumi_Host_EnvironmentAction ?? .state
        v.origins = (fields["origins"] as? [String] ?? []).map(Optional.some)
        v.folders = (fields["folders"] as? [String] ?? []).map(Optional.some)
        return (Tsugumi_Host_RequestPayload.environmentrequest.rawValue, v)
      case "HostTerminalRequest":
        let v = Tsugumi_Host_HostTerminalRequestT()
        v.action = fields["action"] as? Tsugumi_Host_TerminalAction ?? .open_
        v.project = fields["project"] as? String
        v.session = (fields["session"] as? NSNumber)?.uint64Value ?? 0
        v.rows = (fields["rows"] as? NSNumber)?.uint32Value ?? 24
        v.cols = (fields["cols"] as? NSNumber)?.uint32Value ?? 80
        v.data = fields["data"] as? [UInt8] ?? []
        return (Tsugumi_Host_RequestPayload.hostterminalrequest.rawValue, v)
      case "SettingsGetRequest":
        let v = Tsugumi_Host_SettingsGetRequestT()
        v.profile = fields["profile"] as? String ?? "desktop"
        return (Tsugumi_Host_RequestPayload.settingsgetrequest.rawValue, v)
      case "SettingsUpdateRequest":
        let v = Tsugumi_Host_SettingsUpdateRequestT()
        v.profile = fields["profile"] as? String ?? "desktop"
        v.revision = fields["revision"] as? String ?? ""
        v.changes = try (fields["changes"] as? [[String: Any]] ?? []).map { item in
          let setting = Tsugumi_Host_SettingT()
          setting.key = item["key"] as? String ?? ""
          setting.setDocument(try JSONValue.settingValue(item["value"] ?? NSNull()))
          return setting
        }
        return (Tsugumi_Host_RequestPayload.settingsupdaterequest.rawValue, v)
      case "ExecutionServicesRequest": return (Tsugumi_Host_RequestPayload.executionservicesrequest.rawValue, Tsugumi_Host_ExecutionServicesRequestT())
      case "ExecutionServicePutRequest":
        let v = Tsugumi_Host_ExecutionServicePutRequestT()
        v.id = fields["id"] as? String ?? ""
        v.name = fields["name"] as? String ?? ""
        v.endpoint = fields["endpoint"] as? String ?? ""
        v.workerPublicKey = fields["workerPublicKey"] as? String ?? ""
        v.verify = fields["verify"] as? Bool ?? false
        return (Tsugumi_Host_RequestPayload.executionserviceputrequest.rawValue, v)
      case "ExecutionProbeRemeasureRequest":
        let v = Tsugumi_Host_ExecutionProbeRemeasureRequestT()
        v.id = fields["id"] as? String
        return (Tsugumi_Host_RequestPayload.executionproberemeasurerequest.rawValue, v)
      case "ExecutionServiceRemoveRequest":
        let v = Tsugumi_Host_ExecutionServiceRemoveRequestT()
        v.id = fields["id"] as? String ?? ""
        return (Tsugumi_Host_RequestPayload.executionserviceremoverequest.rawValue, v)
      case "ExecutionProjectAuthorizeRequest":
        let v = Tsugumi_Host_ExecutionProjectAuthorizeRequestT()
        v.projectId = fields["project_id"] as? String ?? ""
        v.path = fields["path"] as? String ?? ""
        v.controlDir = fields["control_dir"] as? String ?? ""
        v.guest = fields["guest"] as? Bool ?? false
        return (Tsugumi_Host_RequestPayload.executionprojectauthorizerequest.rawValue, v)
      case "ExecutionProjectRevokeRequest":
        let v = Tsugumi_Host_ExecutionProjectRevokeRequestT()
        v.projectId = fields["project_id"] as? String ?? ""
        return (Tsugumi_Host_RequestPayload.executionprojectrevokerequest.rawValue, v)
      case "IdentifierReserveRequest":
        let v = Tsugumi_Host_IdentifierReserveRequestT()
        v.projectId = fields["project_id"] as? String ?? ""
        v.kind = fields["kind"] as? Tsugumi_Host_IdentifierKind ?? .unspecified
        v.scope = fields["scope"] as? String
        v.occupied = (fields["occupied"] as? [String] ?? []).map(Optional.some)
        return (Tsugumi_Host_RequestPayload.identifierreserverequest.rawValue, v)
      case "HostRecentListRequest": return (Tsugumi_Host_RequestPayload.hostrecentlistrequest.rawValue, Tsugumi_Host_HostRecentListRequestT())
      case "HostProjectDefaultsRequest": return (Tsugumi_Host_RequestPayload.hostprojectdefaultsrequest.rawValue, Tsugumi_Host_HostProjectDefaultsRequestT())
      case "HelloRequest":
        let v = Tsugumi_Service_HelloRequestT()
        v.token = fields["token"] as? String ?? ""
        v.client = .macos
        return (Tsugumi_Host_RequestPayload.hellorequest.rawValue, v)
      case "RegisterProjectRequest":
        let v = Tsugumi_Host_RegisterProjectRequestT()
        v.projectId = fields["project_id"] as? String ?? ""
        v.endpoint = fields["endpoint"] as? String ?? ""
        v.token = fields["token"] as? String
        v.title = fields["title"] as? String
        v.path = fields["path"] as? String
        return (Tsugumi_Host_RequestPayload.registerprojectrequest.rawValue, v)
      case "ProjectTrustRequest":
        let v = Tsugumi_Host_ProjectTrustRequestT()
        v.path = fields["path"] as? String ?? ""
        v.decision = Tsugumi_Host_ProjectTrustDecision(rawValue: fields["decision"] as? UInt8 ?? 0) ?? .unknown
        return (Tsugumi_Host_RequestPayload.projecttrustrequest.rawValue, v)
      case "SkillsListRequest":
        let v = Tsugumi_Host_SkillsListRequestT()
        v.projectPath = fields["project_path"] as? String
        v.folders = fields["folders"] as? [String] ?? []
        return (Tsugumi_Host_RequestPayload.skillslistrequest.rawValue, v)

      case "HostProjectInfoRequest":
        let v = Tsugumi_Host_HostProjectInfoRequestT()
        v.path = fields["path"] as? String ?? ""
        return (Tsugumi_Host_RequestPayload.hostprojectinforequest.rawValue, v)
      case "HostProjectCreateRequest":
        let v = Tsugumi_Host_HostProjectCreateRequestT()
        v.parent = fields["parent"] as? String ?? ""
        v.name = fields["name"] as? String ?? ""
        return (Tsugumi_Host_RequestPayload.hostprojectcreaterequest.rawValue, v)
      case "HostProjectDuplicateRequest":
        let v = Tsugumi_Host_HostProjectDuplicateRequestT()
        v.path = fields["path"] as? String ?? ""
        v.parent = fields["parent"] as? String ?? ""
        v.name = fields["name"] as? String ?? ""
        return (Tsugumi_Host_RequestPayload.hostprojectduplicaterequest.rawValue, v)
      case "HostDemoListRequest":
        let v = Tsugumi_Host_HostDemoListRequestT()
        v.language = hostLanguage(fields["language"])
        return (Tsugumi_Host_RequestPayload.hostdemolistrequest.rawValue, v)
      case "HostDemoCopyRequest":
        let v = Tsugumi_Host_HostDemoCopyRequestT()
        v.id = fields["id"] as? String ?? ""
        v.parent = fields["parent"] as? String ?? ""
        v.language = hostLanguage(fields["language"])
        return (Tsugumi_Host_RequestPayload.hostdemocopyrequest.rawValue, v)
      case "HostRecentRememberRequest":
        let v = Tsugumi_Host_HostRecentRememberRequestT()
        v.path = fields["path"] as? String ?? ""
        return (Tsugumi_Host_RequestPayload.hostrecentrememberrequest.rawValue, v)
      case "HostRecentForgetRequest":
        let v = Tsugumi_Host_HostRecentForgetRequestT()
        v.paths = fields["paths"] as? [String] ?? []
        return (Tsugumi_Host_RequestPayload.hostrecentforgetrequest.rawValue, v)
      default: throw CoreHostFailure(code: .protocolError, message: "Unknown Host request: \(method)")
      }
    } else {
      switch method {
      case "CallIdRequest":
        let v = Tsugumi_Agent_CallIdRequestT()
        v.conversationId = fields["conversation_id"] as? String ?? ""
        return (Tsugumi_Agent_RequestPayload.callidrequest.rawValue, v)
      case "HelloRequest":
        let v = Tsugumi_Service_HelloRequestT()
        v.token = fields["token"] as? String ?? ""
        v.client = .macos
        return (Tsugumi_Agent_RequestPayload.hellorequest.rawValue, v)
      case "HandoffRequest":
        let v = Tsugumi_Agent_HandoffRequestT()
        v.projectId = fields["project_id"] as? String ?? ""
        v.kind = fields["kind"] as? String ?? ""
        v.cards = (fields["cards"] as? [String] ?? []).map(Optional.some)
        return (Tsugumi_Agent_RequestPayload.handoffrequest.rawValue, v)
      case "EventsRequest":
        let v = Tsugumi_Agent_EventsRequestT()
        v.conversationId = fields["conversation_id"] as? String ?? ""
        v.afterSeq = (fields["after_seq"] as? NSNumber)?.uint64Value ?? 0
        v.limit = (fields["limit"] as? NSNumber)?.uint32Value ?? 200
        return (Tsugumi_Agent_RequestPayload.eventsrequest.rawValue, v)
      case "DecisionResolveRequest":
        let v = Tsugumi_Agent_DecisionResolveRequestT()
        v.requestId = fields["request_id"] as? String ?? ""
        v.allow = fields["allow"] as? Bool ?? false
        return (Tsugumi_Agent_RequestPayload.decisionresolverequest.rawValue, v)
      case "DecisionListRequest":
        let v = Tsugumi_Agent_DecisionListRequestT()
        v.conversationId = fields["conversation_id"] as? String
        v.requestId = fields["request_id"] as? String
        v.projectId = fields["project_id"] as? String
        v.pendingOnly = fields["pending_only"] as? Bool ?? false
        v.cursor = (fields["cursor"] as? NSNumber)?.int64Value ?? 0
        return (Tsugumi_Agent_RequestPayload.decisionlistrequest.rawValue, v)
      default: throw CoreHostFailure(code: .protocolError, message: "Unknown Agent request: \(method)")
      }
    }
  }

  static func encode(_ method: String, fields: [String: Any], id: UInt64, host: Bool) throws -> Data {
    let (tag, value) = try request(method, fields, host: host)
    if host { return encodeHost(Tsugumi_Host_RequestPayload(rawValue: tag)!, value, id: id) }
    let request = Tsugumi_Agent_RequestT()
    request.value = Tsugumi_Agent_RequestPayloadUnion(value, type: Tsugumi_Agent_RequestPayload(rawValue: tag)!)
    let message = Tsugumi_Agent_MessageT()
    message.requestId = id
    message.payload = Tsugumi_Agent_PayloadUnion(request, type: .request)
    var b = FlatBufferBuilder(initialSize: 1024)
    var object: Tsugumi_Agent_MessageT? = message
    let offset = Tsugumi_Agent_Message.pack(&b, obj: &object)
    Tsugumi_Agent_Message.finish(&b, end: offset)
    return b.data
  }

  static func encodeHost(_ type: Tsugumi_Host_RequestPayload, _ value: NativeObject, id: UInt64) -> Data {
    let request = Tsugumi_Host_RequestT()
    request.value = Tsugumi_Host_RequestPayloadUnion(value, type: type)
    let message = Tsugumi_Host_MessageT()
    message.requestId = id
    message.payload = Tsugumi_Host_PayloadUnion(request, type: .request)
    var b = FlatBufferBuilder(initialSize: 1024)
    var object: Tsugumi_Host_MessageT? = message
    let offset = Tsugumi_Host_Message.pack(&b, obj: &object)
    Tsugumi_Host_Message.finish(&b, end: offset)
    return b.data
  }

  static func decodeReply(_ data: Data, host: Bool) throws -> NativeObject {
    var buffer = ByteBuffer(data: data)
    let value: NativeObject?
    if host {
      let root: Tsugumi_Host_Message = getRoot(byteBuffer: &buffer)
      value = (Tsugumi_Host_MessageT(root).payload?.value as? Tsugumi_Host_ReplyT)?.value?.value
    } else {
      let root: Tsugumi_Agent_Message = getRoot(byteBuffer: &buffer)
      value = (Tsugumi_Agent_MessageT(root).payload?.value as? Tsugumi_Agent_ReplyT)?.value?.value
    }
    guard let value else { throw CoreHostFailure(code: .protocolError, message: "Missing service reply") }
    if let failure = value as? Tsugumi_Service_FailureT {
      throw CoreHostFailure(code: failure.code, message: failure.message)
    }
    return value
  }

  static func decode(_ data: Data, host: Bool) throws -> [String: Any] {
    try replyView(decodeReply(data, host: host))
  }

  static func replyView(_ value: NativeObject) throws -> [String: Any] {
    let result = try view(value)
    return result as? [String: Any] ?? ["value": result]
  }

  static func hostEventValue(_ data: Data) throws -> NativeObject {
    var buffer = ByteBuffer(data: data)
    let root: Tsugumi_Host_Message = getRoot(byteBuffer: &buffer)
    guard let event = Tsugumi_Host_MessageT(root).payload?.value as? Tsugumi_Host_EventT,
          let value = event.value?.value else { throw RPCError.disconnected }
    return value
  }

  static func decodeEvent(_ data: Data) throws -> [String: Any] {
    let value = try hostEventValue(data)
    switch value {
    case let stopped as Tsugumi_Host_EnvironmentStoppedT: return ["type": "EnvironmentState", "value": try view(stopped.state)]
    case let progress as Tsugumi_Host_EnvironmentProgressT: return ["type": "EnvironmentProgress", "key": progress.key, "stage": progress.stage, "preparing": progress.preparing]
    case is Tsugumi_Host_EnvironmentStateT: return ["type": "EnvironmentState", "value": try view(value)]
    case is Tsugumi_Host_HostRuntimeT: return ["type": "HostRuntime", "value": value]
    case is Tsugumi_Host_HostTerminalDataT: return ["type": "HostTerminalData", "value": try view(value)]
    case let changed as Tsugumi_Host_SettingsChangedT: return ["type": "SettingsChanged", "revision": changed.revision]
    case let changed as Tsugumi_Host_ConversationChangedT: return ["type": "ConversationChanged", "conversation": changed.conversationId ?? ""]
    case let show as Tsugumi_Host_PageShowT: return ["type": "PageShow", "project": show.project, "card": show.card ?? "", "page": show.page ?? ""]
    case let dispatch as Tsugumi_Host_ViewActionDispatchT:
      guard let command = HostViewCommand(dispatch) else { throw RPCError.disconnected }
      return ["type": "ViewActionDispatch", "viewCommand": command]
    default: throw RPCError.disconnected
    }
  }

  static func view(_ value: NativeObject) throws -> Any {
    switch value {
    case let v as Tsugumi_Host_IdentifierT: return ["id": v.id]

    case let v as Tsugumi_Host_GuideStateT:
      var out: [String: Any] = ["sessionId": v.sessionId, "revision": v.revision, "answerRevision": v.answerRevision,
        "setupDone": v.setupDone, "demoAnswered": v.demoAnswered, "step": v.step ?? "",
        "text": v.text ?? "", "say": v.say ?? "", "highlight": v.highlight ?? "",
        "choices": v.choices.compactMap { $0 }, "actions": try v.actions.compactMap { try $0.map(view) },
        "open": v.open_ ?? "", "endTour": v.endTour, "present": v.present,
        "project": v.project ?? ""]
      if let tour = v.tour { out["tour"] = try view(tour) }
      return out
    case let v as Tsugumi_Host_GuideTourT:
      return ["demo": v.demo, "title": v.title, "path": v.path, "started": v.started] as [String: Any]
    case let v as Tsugumi_Host_GuideActionT:
      var out: [String: Any] = ["kind": v.kind, "label": v.label]
      if let demo = v.demo { out["demo"] = demo }
      if let card = v.card { out["card"] = card }
      return out

    case let v as Tsugumi_Host_EnvironmentStateT:
      var result: [String: Any] = ["project": v.project, "key": v.key, "phase": v.phase, "endpoint": v.endpoint ?? "", "token": v.token ?? "",
        "project_id": v.projectId ?? "", "control_dir": v.controlDir ?? "",
        "ready_file": v.readyFile ?? "", "message": v.message ?? "", "log": v.log ?? "",
        "folders": v.folders.compactMap { $0 }]
      if let error = v.startupError {
        result["startup_error"] = ["kind": error.kind, "message": error.message ?? "", "path": error.path ?? "",
                                  "missing_run_settings": error.missingRunSettings.compactMap { $0 }] as [String: Any]
      }
      if v.failureCode == .noprojectslot {
        result["slot_holders"] = v.slotHolders.compactMap { $0 }.map { ["name": $0.name ?? "", "reason": $0.reason] as [String: Any] }
      }
      return result
    case let v as Tsugumi_Host_HostTerminalT: return ["session": v.session]
    case let v as Tsugumi_Host_HostTerminalDataT: return ["session": v.session, "data": v.data, "closed": v.closed] as [String: Any]
    case let v as Tsugumi_Host_ExecutionServicesT:
      return ["services": try v.services.compactMap { try $0.map(view) }, "hostPublicKey": v.hostPublicKey,
              "workerContract": v.workerContract] as [String: Any]
    case let v as Tsugumi_Host_ExecutionServiceT:
      return ["id": v.id, "name": v.name, "endpoint": v.endpoint, "workerPublicKey": v.workerPublicKey, "capabilities": try view(v.capabilities),
              "outdated": v.outdated, "recordError": v.recordError ?? ""] as [String: Any]
    case let v as Tsugumi_Host_ExecutionCapabilitiesT:
      return ["serverId": v.serverId, "nativeSystem": v.nativeSystem, "systems": v.systems.compactMap { $0 },
              "resourceLimits": v.resourceLimits,
              "cpuCapacityMillis": v.cpuCapacityMillis, "memoryCapacityBytes": v.memoryCapacityBytes,
              "maxConcurrentJobs": v.maxConcurrentJobs, "workerContract": v.workerContract,
              "workerLabel": v.workerLabel ?? "", "dashboardUrl": v.dashboardUrl ?? "",
              "dashboardCertificateSha256": v.dashboardCertificateSha256 ?? "",
              "revision": v.revision ?? ""] as [String: Any]
    case let v as Tsugumi_Host_ExecutionAuthorizationT:
      return ["endpoint": v.endpoint, "capability_file": v.capabilityFile, "available": v.available] as [String: Any]
    case let v as Tsugumi_Service_HelloResultT:
      var out: [String: Any] = [:]
      out["server_id"] = v.serverId
      out["principal"] = v.principal
      return out
    case let v as Tsugumi_Service_FailureT:
      var out: [String: Any] = [:]
      out["code"] = v.code
      out["message"] = v.message
      out["request_id"] = v.requestId
      return out
    case let v as Tsugumi_Service_AcknowledgementT:
      var out: [String: Any] = [:]
      out["accepted"] = v.accepted
      return out
    case let v as Tsugumi_Agent_CallIdT: return ["id": v.id]
    case let v as Tsugumi_Host_DemoPathsT:
      return v.paths
    case let v as Tsugumi_Service_TextResultT:
      var out: [String: Any] = [:]
      out["text"] = v.text ?? ""
      return out
    case let v as Tsugumi_Host_ProjectDefaultsT:
      var out: [String: Any] = [:]
      out["agentExclude"] = v.agentExclude
      return out
    case let v as Tsugumi_Host_ProjectFileT:
      return ["path": v.path, "bytes": v.bytes]
    case let v as Tsugumi_Host_ProjectInfoT:
      var out: [String: Any] = [:]
      out["path"] = v.path
      out["name"] = v.name
      return out
    case let v as Tsugumi_Host_ProjectLocationT:
      var out: [String: Any] = [:]
      out["path"] = v.path
      return out
    case let v as Tsugumi_Host_RecentProjectT:
      var out: [String: Any] = [:]
      out["path"] = v.path
      out["name"] = v.name
      out["openedAt"] = v.openedAt
      return out
    case let v as Tsugumi_Host_RecentListT:
      return v.projects.compactMap { $0 }
    case let v as Tsugumi_Host_DemoT:
      var out: [String: Any] = [:]
      out["id"] = v.id
      out["path"] = v.path
      out["title"] = v.title
      out["description"] = v.description
      out["tags"] = v.tags
      out["field"] = v.field
      return out
    case let v as Tsugumi_Host_DemoListT:
      return try v.demos.compactMap { item in try item.map { try view($0) } }
    case let v as Tsugumi_Host_SettingT:
      var out: [String: Any] = [:]
      out["key"] = v.key
      out["value"] = try v.document().settingObject
      return out
    case let v as Tsugumi_Host_SettingsT:
      var out: [String: Any] = [:]
      out["revision"] = v.revision
      out["values"] = try v.values.compactMap { try $0.map { try view($0) } }
      return out
    case let v as Tsugumi_Host_ProjectTrustT:
      return ["decision": Int(v.decision.rawValue), "trusted_folder": v.trustedFolder ?? ""]
    case let v as Tsugumi_Host_SkillT:
      return ["name": v.name, "description": v.description ?? "", "path": v.path,
              "source_folder": v.sourceFolder ?? "", "attachment_folder": v.attachmentFolder ?? "", "status": v.status, "scoped": v.scoped, "scope": v.scope]
    case let v as Tsugumi_Host_SkillFolderT:
      return ["path": v.path, "status": v.status]
    case let v as Tsugumi_Host_SkillsListT:
      return ["skills": try v.skills.compactMap { try $0.map { try view($0) } },
              "folders": try v.folders.compactMap { try $0.map { try view($0) } }]
    default: throw CoreHostFailure(code: .protocolError, message: "Unexpected service reply type")
    }
  }
}
