import Testing
import TsugumiRPC
@testable import TsugumiApp

struct CardDependencyTests {
  @Test(arguments: [false, true])
  func planAndRuntimePaths(built: Bool) async throws {
    let reply = Tsugumi_RPC_CardDependenciesResultT()
    reply.system = "aarch64-linux"
    reply.derivation = "/nix/store/example.drv"
    reply.output = "/nix/store/example"
    reply.built = built
    reply.paths = built ? ["/nix/store/dependency", reply.output] : []

    let result = await CardDependencyInspection.load { reply }
    guard case let .ready(plan) = result else { Issue.record("Expected a build plan"); return }
    #expect(plan.system == reply.system)
    #expect(plan.derivation == reply.derivation)
    #expect(plan.output == reply.output)
    if built {
      #expect(plan.matchingPaths("") == ["/nix/store/dependency", reply.output])
      #expect(plan.matchingPaths("DEPEND") == ["/nix/store/dependency"])
      #expect(plan.matchingPaths("missing") == [])
    } else {
      #expect(plan.paths == nil)
    }
  }

  @Test func unsupportedShowsCoreReason() async {
    let reason = "Worker selection can produce different Card build plans"
    let result = await CardDependencyInspection.load { throw RPCFailure(kind: .unsupported, diagnostic: reason) }
    guard case let .unsupported(message) = result else { Issue.record("Expected unsupported"); return }
    #expect(message == reason)
  }
}
