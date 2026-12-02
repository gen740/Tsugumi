import Foundation
import XCTest
import TsugumiRPC
@testable import TsugumiAgentClient
@testable import TsugumiLauncher

final class EnvironmentSetupTests: XCTestCase {
  func testFailingRuntimeCallIsAFailureRatherThanNegativeChecks() async {
    struct Unavailable: Error, CustomStringConvertible {
      var description: String { "runtime request failed" }
    }
    let status = await EnvironmentManager.SetupStatus.query { throw Unavailable() }
    XCTAssertEqual(status, .failed("runtime request failed"))
    XCTAssertFalse(status.ready)
  }

  func testLaunchAgentStartupFailuresOfferHostRecovery() async {
    for failure in [HostAgent.StartFailure.missingJob, .exitedBeforeReady] {
      let status = await EnvironmentManager.SetupStatus.query { throw failure }
      XCTAssertEqual(status, .hostServiceStopped(failure))
      XCTAssertTrue(status.canRestartHost)
      XCTAssertFalse(status.ready)
    }
  }

  func testHostLockStartupFailureShowsTheHolderAndHowToRetry() async {
    let status = await EnvironmentManager.SetupStatus.query {
      let locked = Tsugumi_Host_HostStateLockedT()
      locked.message = "Internal diagnostic"
      locked.holder = Tsugumi_Host_LockOwnerT()
      locked.holder?.pid = 2345
      locked.holder?.application = "Tsugumi Dev"
      throw CoreHostFailure.hostStateLocked(locked)
    }
    let shown = String(format: String(localized: "%@（PID %@）がホストの状態フォルダを使用しています。そのプロセスを終了してから再試行してください。"), "Tsugumi Dev", "2345")
    XCTAssertEqual(status, .failed(shown))
    XCTAssertFalse(status.ready)
  }

  func testConfirmedNegativeChecksRemainDistinctFromFailure() async {
    let status = await EnvironmentManager.SetupStatus.query {
      Tsugumi_Host_HostRuntimeT()
    }
    XCTAssertEqual(status, .checked(virtualizationSupported: false, imageAvailable: false, imageVersion: nil))
    XCTAssertFalse(status.ready)
  }

  func testSuccessfulRuntimeReplyKeepsBothChecksAndVersion() async {
    let status = await EnvironmentManager.SetupStatus.query {
      let reply = Tsugumi_Host_HostRuntimeT()
      reply.virtualizationSupported = true
      reply.imageAvailable = true
      reply.imageVersion = "bundled-image"
      return reply
    }
    XCTAssertEqual(status, .checked(virtualizationSupported: true, imageAvailable: true, imageVersion: "bundled-image"))
    XCTAssertTrue(status.ready)
  }
}
