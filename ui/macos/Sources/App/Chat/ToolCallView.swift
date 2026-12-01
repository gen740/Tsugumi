import AppKit
import SwiftUI
import TsugumiRPC

// A tool call read for people: the shell command and its output, a failure's
// own error line, and arguments and results as values instead of JSON text.
// The host sends the call as the model made it; the shaping is the UI's.

/// What a result says: a value, a failure, or text that is not JSON.
enum ToolResult {
  case none
  case value(JSONValue)
  case failure(code: String?, diagnostic: String, rest: [(String, JSONValue)])
  case text(String)

  init(_ raw: String, failed: Bool) {
    guard !raw.isEmpty else { self = .none; return }
    guard let v = try? JSONValue.parse(raw) else { self = failed ? .failure(code: nil, diagnostic: raw, rest: []) : .text(raw); return }
    if let reply = v["reply"]?.string {
      let value = v["value"] ?? .null
      if reply == "Failure" { self = Self.failure(value.object ?? [("diagnostic", .string(value.string ?? ""))]); return }
      self = .value(value)
      return
    }
    if failed, let o = v.object, ["error", "diagnostic", "message"].contains(where: { v[$0]?.string != nil }) { self = Self.failure(o); return }
    if failed, let s = v.string { self = .failure(code: nil, diagnostic: s, rest: []); return }
    self = .value(v)
  }

  private static func failure(_ fields: [(String, JSONValue)]) -> ToolResult {
    let find = { (keys: [String]) in keys.lazy.compactMap { k in fields.first { $0.0 == k }?.1.string }.first }
    var rest = fields.filter { !["kind", "code", "diagnostic", "message", "error"].contains($0.0) }
    // Typed failure arguments ([{key, value}]) read as the names they are.
    if let i = rest.firstIndex(where: { $0.0 == "args" }), let list = rest[i].1.array,
       list.allSatisfy({ $0["key"]?.string != nil }) {
      rest[i].1 = .object(list.map { ($0["key"]!.string!, $0["value"] ?? .null) })
    }
    return .failure(code: find(["kind", "code"]), diagnostic: find(["diagnostic", "message", "error"]) ?? "", rest: rest)
  }
}

/// The line that names the error: the last `error:` line (where Nix and most
/// tools put the real cause), else the first line said.
func toolErrorLine(_ text: String, fallbackToFirst: Bool = true) -> String {
  let lines = text.split(separator: "\n").map { $0.trimmingCharacters(in: .whitespaces) }.filter { !$0.isEmpty }
  if let found = lines.last(where: { $0.range(of: #"(^|\s)error:"#, options: [.regularExpression, .caseInsensitive]) != nil }) { return found }
  return fallbackToFirst ? lines.first ?? "" : ""
}

/// The first line of a command, marked when more follows.
func toolFirstLine(_ text: String) -> String {
  let lines = text.split(separator: "\n").filter { !$0.trimmingCharacters(in: .whitespaces).isEmpty }
  return (lines.first.map { $0.trimmingCharacters(in: .whitespaces) } ?? "") + (lines.count > 1 ? " …" : "")
}

/// What a call acted on, from its arguments: a command, a path, a run, names.
func toolArgumentTarget(_ v: JSONValue?) -> String? {
  guard let v, v.object != nil else { return nil }
  if let c = v["command"]?.string { return toolFirstLine(c) }
  for k in ["path", "file_path", "definition", "run_id", "run", "query", "url", "folder", "name", "id"] {
    if let s = v[k]?.string, !s.isEmpty { return s }
  }
  for k in ["names", "paths", "cards", "files", "inputs"] {
    let names = (v[k]?.array ?? []).compactMap { i in i.string ?? ["name", "path", "card"].lazy.compactMap { i[$0]?.string }.first }
    if !names.isEmpty { return names.prefix(3).joined(separator: ", ") + (names.count > 3 ? " +\(names.count - 3)" : "") }
  }
  return nil
}

/// A shell call: the command, and once it ended, what it printed and how it ended.
struct ShellCall {
  var command: String
  var otherArgs: [(String, JSONValue)]
  var done = false
  var stdout = "", stderr = ""
  var stdoutBinary: Int?, stderrBinary: Int?
  var exitCode: Int?
  var signal: Int?
  var timedOut = false, cancelled = false
  /// Full streams saved by the host, for each stream the call did not show in full.
  var fullOutput: [String] = []
  var changedFiles: [String] = []
  var changedFilesCount: Int?

  init?(arguments: String, result: ToolResult) {
    guard let a = try? JSONValue.parse(arguments), let command = a["command"]?.string else { return nil }
    self.command = command
    otherArgs = (a.object ?? []).filter { !["command", "timeout_ms", "op_id"].contains($0.0) }
    if case .none = result { return }
    done = true
    guard case .value(let v) = result, v.object != nil else { return }
    func stream(_ field: String) -> (String, Int?, Bool) {
      var bytes: [UInt8]
      if let s = v[field + "_bytes"]?.string { bytes = Array(s.utf8) }
      else if let b = v[field + "_bytes"]?["base64"]?.string, let d = Data(base64Encoded: b) {
        bytes = Array(d)
        guard String(validating: bytes, as: UTF8.self) != nil else { return ("", bytes.count, false) }
      } else { return ("", nil, false) }
      // A long stream reached the model as its head and tail; the middle is marked.
      if let h = v[field + "_head_bytes"].flatMap({ $0.string ?? $0.numberText }).flatMap(Int.init),
         v[field + "_tail_bytes"] != nil, h >= 0, h < bytes.count {
        return (String(decoding: bytes[..<h], as: UTF8.self) + "\n…\n" + String(decoding: bytes[h...], as: UTF8.self), nil, true)
      }
      return (String(decoding: bytes, as: UTF8.self), nil, false)
    }
    let out = stream("stdout"), err = stream("stderr")
    (stdout, stdoutBinary) = (out.0, out.1)
    (stderr, stderrBinary) = (err.0, err.1)
    // A stream's final newline ends its last line; it adds no line of its own.
    if stdout.hasSuffix("\n") { stdout.removeLast() }
    if stderr.hasSuffix("\n") { stderr.removeLast() }
    exitCode = v["exit_code"]?.numberText.flatMap(Int.init)
    if let s = v["signal"]?.numberText.flatMap(Int.init), s != 0 { signal = s }
    timedOut = v["timed_out"]?.bool == true
    cancelled = v["cancelled"]?.bool == true
    if let prefix = v["full_output_path"]?.string, !prefix.isEmpty {
      if v["stdout_truncated"]?.bool == true || v["stdout_truncated"]?.string == "true" || out.2 { fullOutput.append(prefix + ".stdout") }
      if v["stderr_truncated"]?.bool == true || v["stderr_truncated"]?.string == "true" || err.2 { fullOutput.append(prefix + ".stderr") }
    }
    changedFiles = (v["changed_files"]?.array ?? []).map { $0.string ?? $0.serialized(pretty: false) }
    changedFilesCount = v["changed_files_count"].flatMap { $0.numberText ?? $0.string }.flatMap(Int.init)
  }

  /// How the call ended, in a few words; empty for a plain success.
  var ending: [String] {
    var parts: [String] = []
    if timedOut { parts.append(String(localized: "時間切れ")) }
    if cancelled { parts.append(String(localized: "中止")) }
    if let signal { parts.append(String(localized: "シグナル \(signal)")) }
    if let exitCode, exitCode != 0, parts.isEmpty { parts.append(String(localized: "終了コード \(exitCode)")) }
    return parts
  }
  var succeeded: Bool { exitCode == 0 && ending.isEmpty }
}

/// What follows the subject on the folded row: how a shell command ended
/// and, for a failure, the line naming the error.
func toolTrail(name: String, arguments: String, result: String, failed: Bool) -> String {
  let read = ToolResult(result, failed: failed)
  if case .failure(_, let diagnostic, _) = read { return toolErrorLine(diagnostic) }
  guard name == "project_shell", let shell = ShellCall(arguments: arguments, result: read), shell.done else { return "" }
  let ending = shell.ending
  return (ending + [ending.isEmpty ? "" : toolErrorLine(shell.stderr, fallbackToFirst: false)]).filter { !$0.isEmpty }.joined(separator: " · ")
}

/// A tool call unfolded: a shell command as a terminal, other calls as values
/// to read; the JSON as sent stays one click away.
struct ToolCallDetail: View {
  let name: String
  let arguments: String
  let result: String
  let failed: Bool
  @State private var raw = false

  var body: some View {
    let read = ToolResult(result, failed: failed)
    VStack(alignment: .leading, spacing: 6) {
      if raw {
        Label2("引数")
        CodeText(text: Self.pretty(arguments))
        if !result.isEmpty { Label2("結果"); CodeText(text: Self.pretty(result)) }
      } else if name == "project_shell", let shell = ShellCall(arguments: arguments, result: read) {
        ShellDetail(call: shell, result: read)
      } else {
        ArgumentList(arguments: arguments)
        ResultView(result: read)
      }
      HStack(spacing: 12) {
        Spacer()
        Button(raw ? "整えて表示" : "JSON を表示") { raw.toggle() }
        CopyButton(text: arguments + (result.isEmpty ? "" : "\n" + result), label: "JSON をコピー")
      }
      .buttonStyle(.link).font(.caption2)
    }
    .font(.caption)
    .textSelection(.enabled)
    .frame(maxWidth: .infinity, alignment: .leading)
    .padding(8)
    .background(.background.secondary, in: RoundedRectangle(cornerRadius: 8))
  }

  static func pretty(_ text: String) -> String {
    guard let v = try? JSONValue.parse(text), v.object != nil || v.array != nil else { return text }
    return v.serialized(pretty: true)
  }
}

private struct Label2: View {
  let text: LocalizedStringKey
  var color: Color = .secondary
  init(_ text: LocalizedStringKey, color: Color = .secondary) { self.text = text; self.color = color }
  var body: some View { Text(text).font(.caption2.weight(.semibold)).foregroundStyle(color) }
}

private struct CopyButton: View {
  let text: String
  var label: LocalizedStringKey = "コピー"
  @State private var copied = false
  var body: some View {
    Button(copied ? "コピーしました" : label) {
      NSPasteboard.general.clearContents()
      NSPasteboard.general.setString(text, forType: .string)
      copied = true
    }
  }
}

/// Monospaced text that wraps; long text folds after 40 lines unless asked.
private struct CodeText: View {
  let text: String
  var color: Color = .primary
  var tint: Color = .secondary
  var fold = true
  @State private var expanded = false
  var body: some View {
    let lines = text.split(separator: "\n", omittingEmptySubsequences: false)
    let folded = fold && !expanded && !DebugOptions.shared.fullErrorDetail && lines.count > 40
    VStack(alignment: .leading, spacing: 2) {
      Text(verbatim: folded ? lines.prefix(40).joined(separator: "\n") : text)
        .font(.caption.monospaced()).foregroundStyle(color)
        .fixedSize(horizontal: false, vertical: true)
      if folded {
        Button(String(localized: "残り \(lines.count - 40) 行を表示")) { expanded = true }.buttonStyle(.link).font(.caption2)
      }
    }
    .frame(maxWidth: .infinity, alignment: .leading)
    .padding(.horizontal, 7).padding(.vertical, 5)
    .background(tint.opacity(0.09), in: RoundedRectangle(cornerRadius: 5))
  }
}

private struct ShellDetail: View {
  let call: ShellCall
  let result: ToolResult
  var body: some View {
    HStack(alignment: .firstTextBaseline, spacing: 6) {
      Text(verbatim: "$").font(.caption.monospaced()).foregroundStyle(.secondary)
      Text(verbatim: call.command).font(.caption.monospaced()).fixedSize(horizontal: false, vertical: true)
        .frame(maxWidth: .infinity, alignment: .leading)
      CopyButton(text: call.command).buttonStyle(.link).font(.caption2)
    }
    .padding(.horizontal, 7).padding(.vertical, 5)
    .background(Color.secondary.opacity(0.09), in: RoundedRectangle(cornerRadius: 5))
    if !call.otherArgs.isEmpty { ValueList(fields: call.otherArgs) }
    if case .value = result {
      VStack(alignment: .leading, spacing: 3) {
        if !call.stdout.isEmpty { Text(verbatim: call.stdout).foregroundStyle(Color(white: 0.9)) }
        if let n = call.stdoutBinary { Text("バイナリ出力（\(n) バイト）").foregroundStyle(Color(white: 0.6)) }
        if !call.stderr.isEmpty || call.stderrBinary != nil {
          Text(verbatim: "stderr").font(.caption2.monospaced()).foregroundStyle(Color(red: 1, green: 0.54, blue: 0.5))
          if !call.stderr.isEmpty { Text(verbatim: call.stderr).foregroundStyle(Color(red: 1, green: 0.71, blue: 0.67)) }
          if let n = call.stderrBinary { Text("バイナリ出力（\(n) バイト）").foregroundStyle(Color(white: 0.6)) }
        }
        if call.stdout.isEmpty && call.stderr.isEmpty && call.stdoutBinary == nil && call.stderrBinary == nil {
          Text("出力なし").foregroundStyle(Color(white: 0.6))
        }
      }
      .font(.caption.monospaced())
      .fixedSize(horizontal: false, vertical: true)
      .frame(maxWidth: .infinity, alignment: .leading)
      .padding(.horizontal, 8).padding(.vertical, 6)
      .background(Color(white: 0.12), in: RoundedRectangle(cornerRadius: 5))
      if call.succeeded || !call.ending.isEmpty {
        Text(verbatim: call.succeeded ? String(localized: "終了コード \(0)") : call.ending.joined(separator: " · "))
          .font(.caption2.monospaced()).foregroundStyle(call.succeeded ? Color.secondary : Color.red)
      }
      ForEach(call.fullOutput, id: \.self) { path in
        HStack(spacing: 10) {
          Text("出力の一部のみ（全体: \(path)）").foregroundStyle(.secondary).fixedSize(horizontal: false, vertical: true)
          CopyButton(text: path, label: "パスをコピー")
          Button("Finder で表示") { NSWorkspace.shared.activateFileViewerSelecting([URL(fileURLWithPath: path)]) }
        }
        .buttonStyle(.link).font(.caption2)
      }
      if !call.changedFiles.isEmpty || call.changedFilesCount != nil {
        if let n = call.changedFilesCount { Label2("変更したファイル（\(n) 件）") } else { Label2("変更したファイル") }
        ForEach(call.changedFiles, id: \.self) { Text(verbatim: $0).font(.caption2.monospaced()) }
      }
    } else {
      ResultView(result: result)
    }
  }
}

private struct ArgumentList: View {
  let arguments: String
  var body: some View {
    if let v = try? JSONValue.parse(arguments) {
      if !(v.object?.isEmpty ?? false) { Label2("引数"); ValueView(value: v) }
    } else if !arguments.trimmingCharacters(in: .whitespacesAndNewlines).isEmpty {
      Label2("引数"); CodeText(text: arguments)
    }
  }
}

private struct ResultView: View {
  let result: ToolResult
  var body: some View {
    switch result {
    case .none: EmptyView()
    case .failure(let code, let diagnostic, let rest):
      if let code { Label2("エラー（\(code.replacingOccurrences(of: "_", with: " "))）", color: .red) } else { Label2("エラー", color: .red) }
      // Never folded: the real error line is often the last one.
      if !diagnostic.isEmpty { CodeText(text: diagnostic, color: .red, tint: .red, fold: false) }
      if !rest.isEmpty { ValueList(fields: rest) }
    case .text(let text): Label2("結果"); CodeText(text: text)
    case .value(let v):
      if !isEmpty(v) { Label2("結果"); ValueView(value: v) }
    }
  }
}

private func isEmpty(_ v: JSONValue) -> Bool {
  switch v {
  case .null: return true
  case .string(let s): return s.isEmpty
  case .array(let a): return a.isEmpty
  case .object(let o): return o.isEmpty
  default: return false
  }
}

private func isPlain(_ v: JSONValue) -> Bool { v.array == nil && v.object == nil }

private func plainText(_ v: JSONValue) -> String {
  switch v {
  case .null: return "null"
  case .bool(let b): return b ? "true" : "false"
  case .number(let n): return n
  case .string(let s): return s
  default: return v.serialized(pretty: false)
  }
}

/// A value to read: text as text, long text as a block, nested values folded.
private struct ValueView: View {
  let value: JSONValue
  var depth = 0
  var body: some View {
    if let fields = value.object {
      ValueList(fields: fields, depth: depth)
    } else if let items = value.array {
      if items.allSatisfy({ isPlain($0) && !(($0.string ?? "").contains("\n")) && ($0.string ?? "").count < 80 }) {
        Text(verbatim: items.map(plainText).joined(separator: ", ")).fixedSize(horizontal: false, vertical: true)
      } else {
        VStack(alignment: .leading, spacing: 3) {
          ForEach(Array(items.enumerated()), id: \.offset) { i, item in
            HStack(alignment: .firstTextBaseline, spacing: 6) {
              Text(verbatim: "\(i + 1).").foregroundStyle(.secondary)
              AnyView(ValueView(value: item, depth: depth + 1))
            }
          }
        }
      }
    } else if let s = value.string, s.contains("\n") || s.count > 120 {
      CodeText(text: s)
    } else {
      Text(verbatim: plainText(value)).fixedSize(horizontal: false, vertical: true)
    }
  }
}

private struct ValueList: View {
  let fields: [(String, JSONValue)]
  var depth = 0
  var body: some View {
    let shown = fields.filter { !isEmpty($0.1) }
    VStack(alignment: .leading, spacing: 3) {
      ForEach(Array(shown.enumerated()), id: \.offset) { _, field in
        let (key, value) = field
        if isPlain(value) || (value.array?.allSatisfy(isPlain) ?? false) && depth < 3 {
          HStack(alignment: .firstTextBaseline, spacing: 8) {
            Text(verbatim: key).font(.caption2.monospaced()).foregroundStyle(.secondary)
            AnyView(ValueView(value: value, depth: depth + 1))
          }
        } else {
          NestedValue(key: key, value: value, depth: depth)
        }
      }
    }
  }
}

private struct NestedValue: View {
  let key: String
  let value: JSONValue
  let depth: Int
  @State private var open: Bool
  init(key: String, value: JSONValue, depth: Int) {
    self.key = key; self.value = value; self.depth = depth
    _open = State(initialValue: depth == 0 && value.serialized(pretty: false).count < 400)
  }
  var body: some View {
    DisclosureGroup(isExpanded: $open) {
      AnyView(ValueView(value: value, depth: depth + 1)).padding(.leading, 4)
        .frame(maxWidth: .infinity, alignment: .leading)
    } label: {
      HStack(spacing: 6) {
        Text(verbatim: key).font(.caption2.monospaced()).foregroundStyle(.secondary)
        Text(value.array.map { String(localized: "\($0.count) 件") } ?? String(localized: "\(value.object?.count ?? 0) 項目"))
          .font(.caption2).foregroundStyle(.secondary)
      }
    }
  }
}
