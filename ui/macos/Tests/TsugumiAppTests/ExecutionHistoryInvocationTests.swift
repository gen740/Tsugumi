import Testing
import TsugumiRPC
@testable import TsugumiApp

@Test func historyInvocationEntryAndSingleSteps() throws {
  let record = Tsugumi_RPC_RecordResultT()
  record.run.status.endedAt = 1000
  record.aggregate.calls = 525
  var calls = HistoryInvocationSelection()
  calls.update(latest: 0, record: record)
  #expect(calls.text == "525")
  #expect(calls.next == nil)
  #expect(calls.plainLabel == nil)

  calls.select(try #require(calls.previous))
  #expect(calls.number == 524)
  calls.select(try #require(calls.next))
  #expect(calls.number == 525)

  calls.text = "501"
  calls.commit()
  #expect(calls.number == 501)
  for text in ["526", "no", "0", "-1", "1.5", ""] {
    calls.text = text
    calls.commit()
    #expect(calls.number == 501)
    #expect(calls.text == "501")
    #expect(calls.rejected)
  }
  calls.text = "1"
  calls.commit()
  #expect(!calls.rejected)
  #expect(calls.previous == nil)
  #expect(calls.next == 2)
}

@Test func historyInvocationFollowsLatestUntilAnEarlierCallIsSelected() {
  let record = Tsugumi_RPC_RecordResultT()
  record.aggregate.calls = 0
  var calls = HistoryInvocationSelection()
  calls.update(latest: 0, record: record)
  #expect(calls.plainLabel == String(localized: "呼び出しなし"))
  calls.update(latest: 1, record: record)
  #expect(calls.plainLabel == String(localized: "この実行で 1 回だけ"))
  #expect(calls.number == 1 && calls.previous == nil && calls.next == nil)
  calls.update(latest: 2, record: record)
  #expect(calls.number == 2)
  calls.select(1)
  calls.update(latest: 3, record: record)
  #expect(calls.number == 1)
}
