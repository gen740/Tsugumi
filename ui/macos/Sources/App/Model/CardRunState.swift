import TsugumiRPC

/// One stage of an invocation as the core recorded it (core clock, ms).
struct StageRecord: Equatable, Hashable {
  var stage: Stage
  var outcome: Tsugumi_Data_StageOutcome
  var start: Int64?
  var end: Int64?
}

/// Latest invocation of a Card in the current run, as the core reports it.
struct CardRunState: Equatable {
  var state: Tsugumi_Data_CardState
  /// Number of the latest invocation in this run (1, 2, …); 0 = not run.
  var invocation: UInt64
  var failure: String?
  var buildDiagnostic: String?
  /// Each worker's reason, when no worker could be chosen and so the Card never started.
  var notStarted: String?
  var executionState: Tsugumi_Data_RemoteExecutionState?
  /// The execution service ("local" or a remote worker), and what a remote
  /// job waits for or does now on the worker.
  var reusedRun: String?
  var executionService: String?
  var executionActivity: Tsugumi_Data_ExecutionActivity = .unspecified
  var executionActivityDetail: String?
  /// The last activity the remote job reported, kept after it ended.
  var executionLastActivity: Tsugumi_Data_ExecutionActivity = .unspecified
  /// CPU time of its process tree on a remote worker, and when it last wrote
  /// output or build log (core clock).
  var cpuMs: UInt64?
  var lastOutputAt: Int64?
  var transfer: String?
  /// Stages of the latest invocation, in the order the core ran them.
  var stages: [StageRecord] = []
  var cached = false
  /// Outputs the latest invocation sent, and every output that sent a value
  /// in this run.
  var sent: Set<String> = []
  var sentInRun: Set<String> = []
  var recordedInputs: Set<String> = []
  var recordedOutputs: Set<String> = []
  var startedAt: Int64?
  var endedAt: Int64?

  var stage: Stage? { stages.last.map(\.stage) ?? (state == .waiting || state == .ready ? .waiting : nil) }
}

/// One invocation on the run timeline (times in ms since 1970, from the core).
extension TimelineEntry {
  static func stages(_ list: [Tsugumi_RPC_StageTimeT?]) -> [StageRecord] {
    list.compactMap { $0 }.compactMap { t in Stage(phase: t.phase).map { StageRecord(stage: $0, outcome: t.outcome, start: t.start, end: t.end) } }
  }
}

struct TimelineEntry: Identifiable, Hashable {
  var id: String { "\(card)#\(invocation)" }
  let card: CardKey
  let invocation: UInt64
  var state: Tsugumi_Data_CardState
  var startedAt: Int64?
  var endedAt: Int64?
  /// Stages of this invocation (core clock), for the timeline.
  var stages: [StageRecord] = []
}
