import FlatBuffers
import Foundation
import Testing
import TsugumiRPC
@testable import TsugumiAgentClient

struct AgentObservationTests {
  private struct Transport: ToolTransport {
    func project() async throws -> AgentProject? { nil }
  }

  private actor RestartingService {
    var calls: [String] = []
    var cursors: [UInt64] = []
    var polls = 0
    var snapshots = 0
    func call(_ method: String, _ fields: [String: Any]) throws -> NativeObject {
      calls.append(method)
      let conversation = Tsugumi_Agent_ConversationT()
      conversation.id = "observed"
      if method == "ConversationCreateRequest" || method == "ConversationGetRequest" {
        // Even after the event connection has reconnected, the first snapshot
        // read can lose the race with the other connection being closed.
        if polls >= 3 {
          snapshots += 1
          if snapshots == 1 { throw RPCError.disconnected }
        }
        let result = Tsugumi_Agent_ConversationResultT()
        result.conversation = conversation
        result.busy = polls < 3
        result.resumable = polls >= 3
        result.eventSeq = 41
        return result
      }
      if method == "DecisionListRequest" { return Tsugumi_Agent_DecisionListT() }
      guard method == "EventsRequest" else { throw RPCError.unexpectedReply(method) }
      cursors.append(fields["after_seq"] as? UInt64 ?? 0)
      polls += 1
      if polls < 3 { throw RPCError.disconnected }
      // Restart marks the turn interrupted without appending a terminal event.
      let page = Tsugumi_Agent_EventsPageT()
      page.nextSeq = 241
      if polls == 3 {
        page.events = Array(repeating: nil, count: fields["limit"] as? Int ?? 200)
      }
      return page
    }
  }

  @Test func observationSurvivesFailedReconnectsAndReadsTheInterruptedSnapshot() async throws {
    let service = RestartingService()
    let agent = Agent(id: "observed", transport: Transport(), provider: .fixture,
                      request: { try await service.call($0, $1) })
    let events = AsyncStream<AgentEvent>.makeStream()
    await agent.observe { events.continuation.yield($0) }
    defer { events.continuation.finish() }
    var interrupted = false
    for await event in events.stream {
      if case .interrupted = event { interrupted = true; break }
      if case .error(let message, _, _) = event { Issue.record("Observation failed: \(message)"); break }
    }
    await agent.detach()
    #expect(interrupted)
    #expect(await agent.resumable)
    #expect(await agent.hasUnfinishedWork == false)
    #expect(await service.cursors == [41, 41, 41, 241])
    #expect(await service.calls.allSatisfy { !["ConversationSendRequest", "ConversationActionRequest"].contains($0) })
  }

  @Test func observationDoesNotRetryProtocolErrors() async throws {
    var attempts = 0
    do {
      let _: Int = try await AgentObservation.read(pause: { Issue.record("Must not retry a protocol error") }) {
        attempts += 1
        throw RPCError.protocolViolation("invalid frame")
      }
      Issue.record("Expected protocol failure")
    } catch RPCError.protocolViolation { }
    #expect(attempts == 1)
  }
}
