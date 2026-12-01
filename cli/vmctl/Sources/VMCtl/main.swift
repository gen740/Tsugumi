// tsugumi-vmctl: drives the shared VM without the app (tests, diagnosis).
//
//   tsugumi-vmctl --support DIR [--console]
//   (TSUGUMI_VM_CMDLINE replaces the kernel command line, for diagnosis)
//
// Reads commands from stdin, one per line, and answers on stdout:
//   start <project folder>   -> ready <id> <ws url> <control folder> | error <message>
//   stop <project folder>    -> stopped | error <message>
//   delete <project folder>  -> deleted | error <message>
//   vm <request>             -> ok <reply> | error <message> (explicit supervisor diagnosis via hostd)
//   sh <id> <command>        -> the command's terminal output, then "exit <status>"
//                               (runs in the project's terminal environment)
//   quit                     -> stops every project and the VM, then exits
// With --console the VM console goes to stderr.
// The sibling tsugumi-vmhost needs the com.apple.security.virtualization entitlement.
import Darwin
import Foundation
import TsugumiLauncher
import TsugumiRPC

signal(SIGPIPE, SIG_IGN)  // a closed socket is an error, never the end of the process

var support: URL?
var echoConsole = false
var args = CommandLine.arguments.dropFirst()
while let a = args.popFirst() {
  switch a {
  case "--support": support = args.popFirst().map { URL(fileURLWithPath: $0) }
  case "--console": echoConsole = true
  default:
    FileHandle.standardError.write(Data("usage: tsugumi-vmctl --support DIR [--console]\n".utf8))
    exit(2)
  }
}
guard let support else {
  FileHandle.standardError.write(Data("--support is required\n".utf8))
  exit(2)
}
setvbuf(stdout, nil, _IOLBF, 0)
let manager = EnvironmentManager(support: support)
if echoConsole {
  _ = manager.vm.console.observe { line in FileHandle.standardError.write(Data((line + "\n").utf8)) }
}

let stopSources = [SIGTERM, SIGINT, SIGHUP].map { number in
  signal(number, SIG_IGN)
  let source = DispatchSource.makeSignalSource(signal: number, queue: .global())
  source.setEventHandler { Task { await manager.shutdownForUpdate(); exit(0) } }
  source.resume()
  return source
}

func say(_ s: String) { print(s) }

Task {
  while let line = readLine() {
    let parts = line.split(separator: " ", maxSplits: 1).map(String.init)
    guard let cmd = parts.first else { continue }
    let arg = parts.count > 1 ? parts[1] : ""
    do {
      switch cmd {
      case "start":
        let p = try ProjectIdentity(url: URL(fileURLWithPath: arg))
        let ep = try await manager.start(p)
        say("ready \(p.id) \(ep.url.absoluteString) \(manager.controlDir(p).path)")
      case "stop":
        try await manager.stop(try ProjectIdentity(url: URL(fileURLWithPath: arg)))
        say("stopped")
      case "delete":
        try await manager.deleteData(try ProjectIdentity(url: URL(fileURLWithPath: arg)))
        say("deleted")
      case "vm":
        // The operator's words for the supervisor diagnoses.
        let commands: [String: Tsugumi_Host_RuntimeCommand] = ["cache-usage": .cacheUsage, "gc": .gc, "verify-store": .verifyStore]
        guard let command = commands[arg] else { say("error unknown VM runtime command \(arg)"); continue }
        say("ok " + (try await manager.runtimeCommand(command)))
      case "sh":
        let sp = arg.split(separator: " ", maxSplits: 1).map(String.init)
        guard sp.count == 2 else { say("error usage: sh <id> <command>"); continue }
        let terminal = try await manager.openTerminal(id: sp[0], rows: 50, cols: 200)
        let fd = terminal.fd
        defer { close(fd) }
        // No echo, a fixed marker for the status, then leave.
        let script = "stty -echo; PS1=; \(sp[1]); echo __TSUGUMI_EXIT=$?; exit\n"
        _ = script.withCString { write(fd, $0, strlen($0)) }
        var out = Data()
        var buf = [UInt8](repeating: 0, count: 65536)
        while true {
          let n = read(fd, &buf, buf.count)
          if n <= 0 { break }
          out.append(contentsOf: buf[0..<n])
        }
        let text = String(decoding: out, as: UTF8.self).replacingOccurrences(of: "\r\n", with: "\n")
        var status = "?"
        for line in text.split(separator: "\n", omittingEmptySubsequences: false) {
          if let r = line.range(of: "__TSUGUMI_EXIT=") { status = String(line[r.upperBound...]).trimmingCharacters(in: .whitespaces) }
          else if !line.contains("stty -echo") { print(line) }
        }
        say("exit \(status)")
      case "quit":
        await manager.shutdownForUpdate()
        say("bye")
        exit(0)
      default:
        say("error unknown command \(cmd)")
      }
    } catch {
      say("error " + "\(error)".replacingOccurrences(of: "\n", with: " "))
    }
  }
  await manager.shutdownForUpdate()
  exit(0)
}
dispatchMain()
