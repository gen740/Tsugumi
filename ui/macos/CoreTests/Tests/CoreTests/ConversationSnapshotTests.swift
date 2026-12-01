import Foundation
import Testing
import TsugumiRPC
@testable import TsugumiAgentClient

struct ConversationSnapshotTests {
  @Test func nativeSnapshotUsesHostPresentationAndContextSize() throws {
    let source = Tsugumi_Agent_ConversationT()
    source.id = "conversation"
    let row = Tsugumi_Agent_ChatRowT()
    row.id = "reply"
    row.kind = .text
    row.text = "A reply with a citation."
    source.rows = [row]
    let context = Tsugumi_Agent_ContextSizeT()
    context.tokens = 3
    context.windowTokens = 200_000
    source.context = context
    let conversation = try ServiceWire.conversation(source)
    #expect(conversation.id == source.id)
    #expect(conversation.rows.first?.text == row.text)
    #expect(conversation.context.tokens == 3 && conversation.context.windowTokens == 200_000)
  }
}
