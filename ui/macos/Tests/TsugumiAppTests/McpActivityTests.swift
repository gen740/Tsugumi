import Foundation
import TsugumiRPC
import Testing
@testable import TsugumiApp

@MainActor struct McpActivityTests {
  @Test func toolsMayFinishOutOfOrderWithoutAffectingOtherCalls() {
    let activity = McpActivity()
    let event = Tsugumi_Agent_EventT()
    event.kind = .toolStarted
    event.id = "one"
    event.name = "project_save"
    activity.record(event, live: false)
    event.id = "two"
    event.name = "run"
    activity.record(event, live: false)
    event.kind = .toolFinished
    event.id = "one"
    event.ok = false
    activity.record(event, live: false)
    #expect(activity.calls == [
      .init(id: "two", name: "run"),
      .init(id: "one", name: "project_save", ok: false),
    ])
    event.id = "two"
    event.ok = true
    activity.record(event, live: false)
    #expect(activity.calls.first?.ok == true)
    activity.stop()
    #expect(activity.calls.isEmpty)
  }

  @Test func replayIsBoundedAndNeverPromptsForOldDecisions() {
    let activity = McpActivity()
    let event = Tsugumi_Agent_EventT()
    event.kind = .toolStarted
    event.name = "run"
    for i in 1...105 {
      event.id = "\(i)"
      activity.record(event, live: false)
    }
    #expect(activity.calls.count == 100)
    #expect(activity.calls.last?.id == "6")
    event.kind = .decision
    event.asked = ["network fetch"]
    activity.record(event, live: false)
    #expect(activity.permissionPrompt == nil)
  }

  @Test func onlyPendingDecisionsBelongingToThisProjectArePresented() throws {
    func decision(_ id: String, _ project: String, _ state: Tsugumi_Agent_DecisionState) -> Tsugumi_Agent_DecisionT {
      let item = Tsugumi_Agent_DecisionT()
      item.id = id
      item.projectId = project
      item.callId = "tool"
      item.state = state
      item.asked = ["operation_approval\nproject_save\n{}"]
      return item
    }
    let page = Tsugumi_Agent_DecisionListT()
    page.decisions = [decision("a", "other", .pending), decision("b", "p", .denied),
                      decision("c", "p", .pending), decision("d", "p", .pending)]
    let prompt = try #require(McpActivity.pending(page, project: "p"))
    #expect(prompt.id == "c")
    #expect(prompt.callId == "tool")
    #expect(prompt.operation?.name == "project_save")
    #expect(McpActivity.pending(page, project: "none") == nil)
  }
}
