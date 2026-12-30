import Foundation
import Testing
import TsugumiRPC
@testable import TsugumiAgentClient
@testable import TsugumiLauncher

@Suite struct EnvironmentSetupTests {
  @Test func failingRuntimeCallIsAFailureRatherThanNegativeChecks() async {
    struct Unavailable: Error, CustomStringConvertible {
      var description: String { "runtime request failed" }
    }
    let status = await EnvironmentManager.SetupStatus.query { throw Unavailable() }
    #expect(status == .failed("runtime request failed"))
    #expect(!status.ready)
  }

  @Test func launchAgentStartupFailuresOfferHostRecovery() async {
    for failure in [HostAgent.StartFailure.missingJob, .exitedBeforeReady] {
      let status = await EnvironmentManager.SetupStatus.query { throw failure }
      #expect(status == .hostServiceStopped(failure))
      #expect(status.canRestartHost)
      #expect(!status.ready)
    }
  }

  @Test func hostLockStartupFailureShowsTheHolderAndHowToRetry() async {
    let status = await EnvironmentManager.SetupStatus.query {
      let locked = Tsugumi_Host_HostStateLockedT()
      locked.message = "Internal diagnostic"
      locked.holder = Tsugumi_Host_LockOwnerT()
      locked.holder?.pid = 2345
      locked.holder?.application = "Tsugumi Dev"
      throw CoreHostFailure.hostStateLocked(locked)
    }
    let shown = String(format: String(localized: "%@（PID %@）がホストの状態フォルダを使用しています。そのプロセスを終了してから再試行してください。"), "Tsugumi Dev", "2345")
    #expect(status == .failed(shown))
    #expect(!status.ready)
  }

  @Test func confirmedNegativeChecksRemainDistinctFromFailure() async {
    let status = await EnvironmentManager.SetupStatus.query {
      Tsugumi_Host_HostRuntimeT()
    }
    #expect(status == .checked(virtualizationSupported: false, imageAvailable: false, imageVersion: nil))
    #expect(!status.ready)
  }

  @Test func successfulRuntimeReplyKeepsBothChecksAndVersion() async {
    let status = await EnvironmentManager.SetupStatus.query {
      let reply = Tsugumi_Host_HostRuntimeT()
      reply.virtualizationSupported = true
      reply.imageAvailable = true
      reply.imageVersion = "bundled-image"
      return reply
    }
    #expect(status == .checked(virtualizationSupported: true, imageAvailable: true, imageVersion: "bundled-image"))
    #expect(status.ready)
  }
}
