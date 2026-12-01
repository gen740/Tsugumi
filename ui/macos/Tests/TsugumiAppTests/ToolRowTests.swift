import Foundation
import TsugumiRPC
import Testing
@testable import TsugumiApp

struct ToolRowTests {
  @Test @MainActor func searchResultsKeepMarkupLiteral() {
    let text = "[**Injected title**](javascript:alert(1)) <b>HTML</b>\nhttps://example.com/source"
    let linked = ToolRow.linked(text)
    #expect(String(linked.characters) == text)
    #expect(linked.runs.allSatisfy { $0.inlinePresentationIntent == nil && $0.presentationIntent == nil })
  }

  @Test @MainActor func searchResultsLinkOnlyHTTPAndHTTPS() {
    let text = "http://example.com/plain\nhttps://example.com/secure\nfile:///etc/passwd\nmailto:person@example.com\njavascript:alert(1)"
    let linked = ToolRow.linked(text)
    #expect(String(linked.characters) == text)
    #expect(Set(linked.runs.compactMap(\.link)) == [URL(string: "http://example.com/plain")!, URL(string: "https://example.com/secure")!])
  }

  // A shell call reads as a terminal: the command, the streams, how it ended
  // and where the full output is; the result's bookkeeping stays hidden.
  @Test func shellCallReadsAsATerminal() throws {
    let args = #"{"command":"cd scratch; nix eval .#x\necho done","timeout_ms":30000}"#
    let result = #"{"reply":"ProjectShellResult","value":{"stdout_bytes":"OUT\n","stderr_bytes":"evaluating\nerror:\n  error: attribute x missing\n","exit_code":1,"signal":0,"cancelled":false,"timed_out":false,"stdout_truncated":true,"stderr_truncated":false,"full_output_path":"/p/out/0a","changed_files":[]}}"#
    let shell = try #require(ShellCall(arguments: args, result: ToolResult(result, failed: false)))
    #expect(shell.command == "cd scratch; nix eval .#x\necho done")
    #expect(shell.otherArgs.isEmpty)
    #expect(shell.stdout == "OUT")
    #expect(shell.exitCode == 1 && shell.signal == nil && !shell.succeeded)
    #expect(shell.fullOutput == ["/p/out/0a.stdout"])
    #expect(toolArgumentTarget(try JSONValue.parse(args)) == "cd scratch; nix eval .#x …")
    let trail = toolTrail(name: "project_shell", arguments: args, result: result, failed: false)
    #expect(trail.hasSuffix("error: attribute x missing"))
  }

  // A failure is named by its last `error:` line, shown in full in the detail.
  @Test func failureNamesItsErrorLine() {
    let result = #"{"reply":"Failure","value":{"kind":"not_found","diagnostic":"Nix evaluation failed\nerror: file x does not exist\n  at line 3","args":[{"key":"path","value":"x"}]}}"#
    #expect(toolTrail(name: "project_file_read", arguments: #"{"path":"x"}"#, result: result, failed: true) == "error: file x does not exist")
    guard case .failure(let code, let diagnostic, let rest) = ToolResult(result, failed: true) else { Issue.record("not a failure"); return }
    #expect(code == "not_found")
    #expect(diagnostic.hasSuffix("at line 3"))
    #expect(rest.first?.1["path"]?.string == "x")
  }
}
