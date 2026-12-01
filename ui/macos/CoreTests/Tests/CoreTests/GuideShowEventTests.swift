import Foundation
import TsugumiRPC
import XCTest
@testable import TsugumiAgentClient

/// The guide's bubble and choices are read from guide_show's toolStarted:
/// its arguments are the event's input (ServiceWire's "input" key), whatever
/// its text says.
final class GuideShowEventTests: XCTestCase {
  func testGuideShowCarriesItsArgumentsToTheBubble() throws {
    let arguments = #"{"say":"Choose a demo.","choices":["Collatz"]}"#
    for text in ["", arguments] {
      let value: [String: Any] = [
        "kind": Tsugumi_Agent_EventKind.toolStarted, "id": "show", "name": "guide_show",
        "text": text, "input": arguments, "ok": true, "index": 0,
      ]
      guard case .toolStarted(_, "guide_show", let shown)? = Agent.event(value) else {
        return XCTFail("guide_show is not a toolStarted event")
      }
      XCTAssertEqual(shown, arguments)
      let say = try XCTUnwrap(JSONSerialization.jsonObject(with: Data(shown.utf8)) as? [String: Any])["say"]
      XCTAssertEqual(say as? String, "Choose a demo.")
    }
  }
}
