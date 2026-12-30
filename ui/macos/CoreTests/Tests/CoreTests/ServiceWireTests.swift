import FlatBuffers
import Foundation
import TsugumiRPC
import Testing
@testable import TsugumiAgentClient

@Suite struct ServiceWireTests {
  @Test func separateContractsMatchSharedFlatcGoldens() throws {
    let url = URL(fileURLWithPath: #filePath).deletingLastPathComponent()
      .appendingPathComponent("../../../../../tests/fixtures/service-contract.json").standardizedFileURL
    let fixture = try #require(JSONSerialization.jsonObject(with: Data(contentsOf: url)) as? [String: Any])
    func bytes(_ hex: String) -> Data {
      let chars = Array(hex)
      return Data(stride(from: 0, to: chars.count, by: 2).map { UInt8(String(chars[$0...$0 + 1]), radix: 16)! })
    }
    for c in try #require(fixture["requests"] as? [[String: Any]]) {
      let method = try #require(c["method"] as? String), host = try #require(c["host"] as? Bool)
      var fields = try #require(c["fields"] as? [String: Any])
      // Requests that Swift callers make with the generated object API have no dictionary form.
      if method == "VersionNoteRequest" {
        #expect(!ServiceWire.hostMethod(method), "\(method)")
        #expect(throws: (any Error).self) { try ServiceWire.encode(method, fields: fields, id: 7, host: host) }
        continue
      }
      if method == "IdentifierReserveRequest" {
        let kinds: [String: Tsugumi_Host_IdentifierKind] = ["note": .note, "group": .group, "comment": .comment]
        fields["kind"] = try #require(kinds[fields["kind"] as? String ?? ""])
      }
      #expect(ServiceWire.hostMethod(method) == host, "\(method)")
      let encoded = try ServiceWire.encode(method, fields: fields, id: 7, host: host)
      let golden = bytes(try #require(c["hex"] as? String))
      if host {
        func request(_ data: Data) throws -> Tsugumi_Host_RequestPayloadUnion {
          var buffer = ByteBuffer(data: data)
          let message: Tsugumi_Host_Message = try getCheckedRoot(byteBuffer: &buffer, fileId: "TSH0")
          let native = Tsugumi_Host_MessageT(message)
          #expect(native.requestId == 7)
          return try #require((native.payload?.value as? Tsugumi_Host_RequestT)?.value)
        }
        let actual = try request(encoded), expected = try request(golden)
        #expect(actual.type == expected.type, "\(method)")
        switch (actual.value, expected.value) {
        case (_ as Tsugumi_Host_DemoListRequestT, _ as Tsugumi_Host_DemoListRequestT):
          break
        case let (a as Tsugumi_Host_DemoReadRequestT, b as Tsugumi_Host_DemoReadRequestT):
          #expect(a.path == b.path)
        case let (a as Tsugumi_Host_IdentifierReserveRequestT, b as Tsugumi_Host_IdentifierReserveRequestT):
          #expect(a.projectId == b.projectId)
          #expect(a.kind == b.kind)
          #expect(a.scope == b.scope)
          #expect(Set(a.occupied.compactMap { $0 }) == Set(b.occupied.compactMap { $0 }))
        default:
          Issue.record("Unexpected Host request for \(method)")
        }
      } else {
        func request(_ data: Data) throws -> Tsugumi_Agent_RequestPayloadUnion {
          var buffer = ByteBuffer(data: data)
          let message: Tsugumi_Agent_Message = try getCheckedRoot(byteBuffer: &buffer, fileId: "TSA0")
          let native = Tsugumi_Agent_MessageT(message)
          #expect(native.requestId == 7)
          return try #require((native.payload?.value as? Tsugumi_Agent_RequestT)?.value)
        }
        let actual = try request(encoded), expected = try request(golden)
        #expect(actual.type == expected.type, "\(method)")
        switch (actual.value, expected.value) {
        case let (a as Tsugumi_Agent_EventsRequestT, b as Tsugumi_Agent_EventsRequestT):
          #expect(a.conversationId == b.conversationId)
          #expect(a.afterSeq == b.afterSeq && a.limit == b.limit)
        case let (a as Tsugumi_Agent_HandoffRequestT, b as Tsugumi_Agent_HandoffRequestT):
          #expect(a.projectId == b.projectId)
          #expect(a.kind == b.kind)
          #expect(a.cards == b.cards)
        case let (a as Tsugumi_Agent_DecisionResolveRequestT, b as Tsugumi_Agent_DecisionResolveRequestT):
          #expect(a.requestId == b.requestId)
          #expect(a.allow == b.allow)
        default:
          Issue.record("Unexpected Agent request for \(method)")
        }
      }
      #expect(throws: (any Error).self) { try ServiceWire.encode(method, fields: fields, id: 7, host: !host) }
    }
    for c in try #require(fixture["replies"] as? [[String: Any]]) {
      let host = try #require(c["host"] as? Bool)
      let decoded = try ServiceWire.decode(bytes(try #require(c["hex"] as? String)), host: host)
      if let expected = c["expect"] as? [String] {
        #expect(decoded["value"] as? [String] == expected)
      } else {
        let expected = try #require(c["expect"] as? [String: Any])
        for (key, value) in expected {
          let actual = try JSONSerialization.data(withJSONObject: [decoded[key] ?? NSNull()], options: [.sortedKeys])
          let wanted = try JSONSerialization.data(withJSONObject: [value], options: [.sortedKeys])
          #expect(actual == wanted, "\(key)")
        }
      }
    }
  }

  @Test func inheritedProjectTrustCarriesItsHostFolder() throws {
    let trust = Tsugumi_Host_ProjectTrustT()
    trust.decision = .trusted
    trust.trustedFolder = "/trials"
    let reply = try ServiceWire.decode(hostReply(trust, type: .projecttrust), host: true)
    #expect(reply["decision"] as? Int == 1)
    #expect(reply["trusted_folder"] as? String == "/trials")
    trust.trustedFolder = nil
    let individual = try ServiceWire.decode(hostReply(trust, type: .projecttrust), host: true)
    #expect(individual["trusted_folder"] as? String == "")
  }

  @Test func attachmentIsOneHostRequestWithReadyEndpointAndResources() throws {
    let request = Tsugumi_Host_AttachFoldersRequestT()
    request.project = "/project"
    let bytes = ServiceWire.encodeHost(.attachfoldersrequest, request, id: 1)
    var buffer = ByteBuffer(data: bytes)
    let message: Tsugumi_Host_Message = try getCheckedRoot(byteBuffer: &buffer, fileId: "TSH0")
    let input = try #require((Tsugumi_Host_MessageT(message).payload?.value as? Tsugumi_Host_RequestT)?.value?.value as? Tsugumi_Host_AttachFoldersRequestT)
    #expect(input.project == "/project")
    #expect(input.folders.isEmpty)
    let state = Tsugumi_Host_EnvironmentStateT()
    state.project = "/project"; state.key = "key"; state.phase = .ready
    state.endpoint = "ws://localhost:123/rpc"; state.projectId = "project"
    let folder = Tsugumi_Host_FolderAttachmentT()
    folder.folder = "/data"; folder.resource = "folder:project:data"
    let attached = Tsugumi_Host_AttachedFoldersT()
    attached.state = state; attached.folders = [folder]
    let reply = try #require(ServiceWire.decodeReply(hostReply(attached, type: .attachedfolders), host: true) as? Tsugumi_Host_AttachedFoldersT)
    #expect(reply.state.projectId == "project")
    #expect(reply.state.phase == .ready)
    let root = try #require(reply.folders.first ?? nil)
    #expect(root.folder == "/data")
    #expect(root.resource == "folder:project:data")
  }

  @Test func runtimeResetPolicySurvivesTheAdapter() throws {
    let runtime = Tsugumi_Host_HostRuntimeT()
    runtime.vmState = .stopped
    runtime.resetDeletesVmFolder = true
    let reply = try #require(ServiceWire.decodeReply(hostReply(runtime, type: .hostruntime), host: true) as? Tsugumi_Host_HostRuntimeT)
    #expect(reply.resetDeletesVmFolder)
  }

  @Test func handoffKeepsNestedCardPaths() throws {
    let bytes = try ServiceWire.encode("HandoffRequest", fields: [
      "project_id": "p", "kind": "comments", "cards": ["outer/one", "outer/two"],
    ], id: 1, host: false)
    var buffer = ByteBuffer(data: bytes)
    let root: Tsugumi_Agent_Message = try getCheckedRoot(byteBuffer: &buffer, fileId: "TSA0")
    let request = try #require(Tsugumi_Agent_MessageT(root).payload?.value as? Tsugumi_Agent_RequestT)
    let handoff = try #require(request.value?.value as? Tsugumi_Agent_HandoffRequestT)
    #expect(handoff.projectId == "p")
    #expect(handoff.kind == "comments")
    #expect(handoff.cards.compactMap { $0 } == ["outer/one", "outer/two"])
  }

  @Test func contractsAndExactSequenceNumbers() throws {
    let high = UInt64.max - 1
    let bytes = try ServiceWire.encode("EventsRequest", fields: ["conversation_id": "日本語", "after_seq": high], id: high, host: false)
    var buffer = ByteBuffer(data: bytes)
    let root: Tsugumi_Agent_Message = try getCheckedRoot(byteBuffer: &buffer, fileId: "TSA0")
    let message = Tsugumi_Agent_MessageT(root)
    #expect(message.requestId == high)
    let request = try #require(message.payload?.value as? Tsugumi_Agent_RequestT)
    let events = try #require(request.value?.value as? Tsugumi_Agent_EventsRequestT)
    #expect(events.afterSeq == high)
    #expect(events.conversationId == "日本語")
    #expect(throws: (any Error).self) { try ServiceWire.encode("RegisterProjectRequest", fields: [:], id: 1, host: false) }
    let host = try ServiceWire.encode("HostRecentListRequest", fields: [:], id: 1, host: true)
    #expect(throws: (any Error).self) { try ServiceWire.decode(host, host: false) }
    #expect(ServiceWire.hostMethod("RegisterProjectRequest"))
    #expect(!ServiceWire.hostMethod("HandoffRequest"))
  }

  @Test func guideHostStateHasTopLevelPresentationAndEmptyVectors() throws {
    let bytes = try ServiceWire.encode("GuideAdvanceRequest", fields: ["session_id": "desktop", "language": "en",
      "event": ["kind": Tsugumi_Host_GuideInputKind.message, "text": "Next", "expected_step": "report/start", "project": "/copy"]], id: 1, host: true)
    var buffer = ByteBuffer(data: bytes)
    let root: Tsugumi_Host_Message = try getCheckedRoot(byteBuffer: &buffer, fileId: "TSH0")
    let request = try #require(Tsugumi_Host_MessageT(root).payload?.value as? Tsugumi_Host_RequestT)
    let guide = try #require(request.value?.value as? Tsugumi_Host_GuideAdvanceRequestT)
    #expect(guide.event.expectedStep == "report/start")
    #expect(guide.event.kind == .message)
    #expect(ServiceWire.hostMethod("GuideGetRequest"))
    var b = FlatBufferBuilder(initialSize: 128)
    let session = b.create(string: "desktop")
    let state = Tsugumi_Host_GuideState.createGuideState(&b, sessionIdOffset: session)
    let reply = Tsugumi_Host_Reply.createReply(&b, valueType: .guidestate, valueOffset: state)
    let message = Tsugumi_Host_Message.createMessage(&b, requestId: 1, payloadType: .reply, payloadOffset: reply)
    Tsugumi_Host_Message.finish(&b, end: message)
    let decoded = try ServiceWire.decode(b.data, host: true)
    #expect(decoded["value"] == nil)
    #expect(decoded["sessionId"] as? String == "desktop")
    try #expect(#require(decoded["choices"] as? [String]).isEmpty)
    try #expect(#require(decoded["actions"] as? [Any]).isEmpty)
  }

  @Test func executionSettingsUseTheHostContract() throws {
    for (method, fields) in [
      ("ExecutionServicesRequest", [:]),
      ("ExecutionServicePutRequest", ["id": "compute", "name": "Compute", "endpoint": "unix:/tmp/worker", "workerPublicKey": "ed25519:test"]),
      ("ExecutionProbeRemeasureRequest", ["id": "compute"]),
      ("ExecutionServiceRemoveRequest", ["id": "compute"]),
      ("ExecutionProjectAuthorizeRequest", ["project_id": "project", "path": "/project", "control_dir": "/control"]),
      ("ExecutionProjectRevokeRequest", ["project_id": "project"]),
    ] as [(String, [String: Any])] {
      #expect(ServiceWire.hostMethod(method))
      let bytes = try ServiceWire.encode(method, fields: fields, id: 2, host: true)
      var buffer = ByteBuffer(data: bytes)
      let request: Tsugumi_Host_Message = try getCheckedRoot(byteBuffer: &buffer, fileId: "TSH0")
      #expect(request.requestId == 2)
      if method == "ExecutionServicePutRequest" {
        let envelope = Tsugumi_Host_MessageT(request)
        let body = (envelope.payload?.value as? Tsugumi_Host_RequestT)?.value?.value
        let service = try #require(body as? Tsugumi_Host_ExecutionServicePutRequestT)
        #expect(service.id == "compute")
      }
      #expect(throws: (any Error).self) { try ServiceWire.encode(method, fields: fields, id: 2, host: false) }
    }
  }

  @Test func settingsUseTheHostContract() throws {
    for (method, fields) in [
      ("SettingsGetRequest", ["profile": "desktop"]),
      ("SettingsUpdateRequest", ["profile": "desktop", "revision": "host:0000000000000000001", "changes": [["key": "agent.animateWork", "value": true]]]),
    ] as [(String, [String: Any])] {
      #expect(ServiceWire.hostMethod(method))
      let bytes = try ServiceWire.encode(method, fields: fields, id: 2, host: true)
      var buffer = ByteBuffer(data: bytes)
      let request: Tsugumi_Host_Message = try getCheckedRoot(byteBuffer: &buffer, fileId: "TSH0")
      #expect(request.requestId == 2)
      #expect(throws: (any Error).self) { try ServiceWire.encode(method, fields: fields, id: 2, host: false) }
    }
  }

  @Test func omittedHostListVectorsAreEmpty() throws {
    for type in [Tsugumi_Host_ReplyPayload.recentlist, .demolist, .executionservices] {
      var b = FlatBufferBuilder(initialSize: 128)
      let value: Offset
      switch type {
      case .recentlist: value = Tsugumi_Host_RecentList.createRecentList(&b)
      case .demolist: value = Tsugumi_Host_DemoList.createDemoList(&b)
      default:
        let key = b.create(string: "ed25519:fixture")
        value = Tsugumi_Host_ExecutionServices.createExecutionServices(&b, hostPublicKeyOffset: key)
      }
      let reply = Tsugumi_Host_Reply.createReply(&b, valueType: type, valueOffset: value)
      let message = Tsugumi_Host_Message.createMessage(&b, requestId: 1, payloadType: .reply, payloadOffset: reply)
      Tsugumi_Host_Message.finish(&b, end: message)
      let decoded = try ServiceWire.decode(b.data, host: true)
      let list = try #require(decoded[type == .executionservices ? "services" : "value"] as? [Any])
      #expect(list.isEmpty)
    }
  }

  @Test func omittedSettingsValuesAreEmpty() throws {
    var b = FlatBufferBuilder(initialSize: 128)
    let revision = b.create(string: "host:0")
    let value = Tsugumi_Host_Settings.createSettings(&b, revisionOffset: revision)
    let reply = Tsugumi_Host_Reply.createReply(&b, valueType: .settings, valueOffset: value)
    let message = Tsugumi_Host_Message.createMessage(&b, requestId: 1, payloadType: .reply, payloadOffset: reply)
    Tsugumi_Host_Message.finish(&b, end: message)
    let decoded = try ServiceWire.decode(b.data, host: true)
    try #expect(#require(decoded["values"] as? [Any]).isEmpty)
  }

  @Test func environmentRequestsAndTopLevelReplies() throws {
    let fields: [String: Any] = ["project": "/project", "action": Tsugumi_Host_EnvironmentAction.start,
                                 "origins": ["http://localhost:1234"], "folders": ["/data/reference"]]
    #expect(ServiceWire.hostMethod("EnvironmentRequest"))
    let bytes = try ServiceWire.encode("EnvironmentRequest", fields: fields, id: 4, host: true)
    var buffer = ByteBuffer(data: bytes)
    let root: Tsugumi_Host_Message = try getCheckedRoot(byteBuffer: &buffer, fileId: "TSH0")
    let request = try #require((Tsugumi_Host_MessageT(root).payload?.value as? Tsugumi_Host_RequestT)?.value?.value as? Tsugumi_Host_EnvironmentRequestT)
    #expect(request.action == .start)
    #expect(request.origins.compactMap { $0 } == ["http://localhost:1234"])
    #expect(request.folders.compactMap { $0 } == ["/data/reference"])
    let state = Tsugumi_Host_EnvironmentStateT(); state.project = "/project"; state.key = "key"; state.phase = .ready; state.endpoint = "ws://localhost:1/rpc"
    let reply = Tsugumi_Host_ReplyT(); reply.value = Tsugumi_Host_ReplyPayloadUnion(state, type: .environmentstate)
    let message = Tsugumi_Host_MessageT(); message.requestId = 4; message.payload = Tsugumi_Host_PayloadUnion(reply, type: .reply)
    var builder = FlatBufferBuilder(initialSize: 128); var object: Tsugumi_Host_MessageT? = message
    let offset = Tsugumi_Host_Message.pack(&builder, obj: &object); Tsugumi_Host_Message.finish(&builder, end: offset)
    let decoded = try ServiceWire.decode(builder.data, host: true)
    #expect(decoded["value"] == nil)
    #expect(decoded["phase"] as? Tsugumi_Host_EnvironmentPhase == .ready)
    #expect(decoded["endpoint"] as? String == state.endpoint)
  }

  @Test func runtimeAndTerminalOmittedVectorsAndEvents() throws {
    let runtime = Tsugumi_Host_HostRuntimeT(); runtime.vmState = .stopped
    runtime.virtualizationSupported = true; runtime.imageAvailable = true; runtime.imageVersion = "bundled-image"
    let reply = Tsugumi_Host_ReplyT(); reply.value = Tsugumi_Host_ReplyPayloadUnion(runtime, type: .hostruntime)
    let message = Tsugumi_Host_MessageT(); message.requestId = 1; message.payload = Tsugumi_Host_PayloadUnion(reply, type: .reply)
    var builder = FlatBufferBuilder(initialSize: 128); var object: Tsugumi_Host_MessageT? = message
    let offset = Tsugumi_Host_Message.pack(&builder, obj: &object); Tsugumi_Host_Message.finish(&builder, end: offset)
    let decoded = try #require(ServiceWire.decodeReply(builder.data, host: true) as? Tsugumi_Host_HostRuntimeT)
    #expect(decoded.virtualizationSupported)
    #expect(decoded.imageAvailable)
    #expect(decoded.imageVersion == "bundled-image")
    #expect(decoded.console.isEmpty)
    let terminal = Tsugumi_Host_HostTerminalDataT(); terminal.session = UInt64.max - 1; terminal.closed = true
    let event = Tsugumi_Host_EventT(); event.value = Tsugumi_Host_EventPayloadUnion(terminal, type: .hostterminaldata)
    message.requestId = 0; message.payload = Tsugumi_Host_PayloadUnion(event, type: .event)
    builder = FlatBufferBuilder(initialSize: 128); object = message
    let eventOffset = Tsugumi_Host_Message.pack(&builder, obj: &object); Tsugumi_Host_Message.finish(&builder, end: eventOffset)
    let notification = try ServiceWire.decodeEvent(builder.data)
    let value = try #require(notification["value"] as? [String: Any])
    #expect(value["session"] as? UInt64 == UInt64.max - 1)
    try #expect(#require(value["data"] as? [UInt8]).isEmpty)
  }

  @Test func settingsRepliesExposeTheirTypedFields() throws {
    let setting = Tsugumi_Host_SettingT()
    setting.key = "app.language"
    setting.setDocument(.string("en"))
    let settings = Tsugumi_Host_SettingsT()
    settings.revision = "host:0000000000000000042"
    settings.values = [setting]
    let saved = try ServiceWire.decode(hostReply(settings, type: .settings), host: true)
    #expect(saved["revision"] as? String == "host:0000000000000000042")
    let values = try #require(saved["values"] as? [[String: String]])
    #expect(values == [["key": "app.language", "value": "en"]])
  }

  private func hostReply(_ value: NativeObject, type: Tsugumi_Host_ReplyPayload) -> Data {
    let reply = Tsugumi_Host_ReplyT()
    reply.value = Tsugumi_Host_ReplyPayloadUnion(value, type: type)
    let message = Tsugumi_Host_MessageT()
    message.requestId = 1
    message.payload = Tsugumi_Host_PayloadUnion(reply, type: .reply)
    var object: Tsugumi_Host_MessageT? = message
    var b = FlatBufferBuilder(initialSize: 1024)
    let offset = Tsugumi_Host_Message.pack(&b, obj: &object)
    Tsugumi_Host_Message.finish(&b, end: offset)
    return b.data
  }
}
