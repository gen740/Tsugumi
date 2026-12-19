import Testing
@testable import TsugumiApp

@Test func invocationTraceSeparatesBatchMembers() {
  var graph = InvocationTrace()
  let first = InvocationTrace.ID(card: "fit", number: 1)
  let second = InvocationTrace.ID(card: "fit", number: 2)
  let score = InvocationTrace.ID(card: "score", number: 1)
  let source = InvocationTrace.Link(id: second, port: "model")
  graph.insert(score, sources: [source])
  graph.insert(score, sources: [source])
  #expect(graph.outputs[first] == nil)
  #expect(graph.outputs[second] == [.init(id: score, port: "model")])
  #expect(graph.inputs[score] == [source])
  #expect(graph.highlights(first) == ["fit": .focus])
}

@Test func invocationTraceFollowsNestedCardsAndMultiplePorts() {
  var graph = InvocationTrace()
  let fit = InvocationTrace.ID(card: "physics/fit", number: 2)
  let obs = InvocationTrace.ID(card: "inputs/data", number: 1)
  let score = InvocationTrace.ID(card: "physics/score", number: 1)
  graph.insert(fit, sources: [.init(id: obs, port: "image"), .init(id: obs, port: "counts")])
  graph.insert(score, sources: [.init(id: fit, port: "model")])
  #expect(graph.outputs[obs]?.map(\.port) == ["image", "counts"])
  #expect(graph.highlights(fit) == ["physics": .focus, "physics/fit": .focus,
    "inputs": .producer, "inputs/data": .producer, "physics/score": .consumer])
}

@Test func invocationTraceKeepsLoopIterationsDistinct() {
  var graph = InvocationTrace()
  let steps = (1...3).map { InvocationTrace.ID(card: "loop", number: UInt64($0)) }
  graph.insert(steps[1], sources: [.init(id: steps[0], port: "again")])
  graph.insert(steps[2], sources: [.init(id: steps[1], port: "again")])
  #expect(graph.inputs[steps[1]]?.first?.id == steps[0])
  #expect(graph.outputs[steps[1]]?.first?.id == steps[2])
  #expect(graph.highlights(steps[1]) == ["loop": .focus])
}
