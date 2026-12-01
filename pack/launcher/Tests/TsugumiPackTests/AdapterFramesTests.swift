import Foundation
import Testing
@testable import TsugumiPack

@Test func maximumDisplayAndFollowingReplyAreSeparateFrames() async throws {
  let pipe = Pipe()
  let writer = Task.detached {
    let part = Data(String(repeating: "255,", count: 1 << 14).utf8)
    for _ in 0..<1024 { try pipe.fileHandleForWriting.write(contentsOf: part) }
    try pipe.fileHandleForWriting.write(contentsOf: Data("\n{}\n".utf8))
    try pipe.fileHandleForWriting.close()
  }
  var frames = adapterFrames(pipe.fileHandleForReading).makeAsyncIterator()
  let first = await frames.next()
  let second = await frames.next()
  #expect(first?.count == 4 * (1 << 24))
  #expect(second == Data("{}".utf8))
  try await writer.value
}
