import Darwin
import Foundation

func adapterFrames(_ handle: FileHandle) -> AsyncStream<Data> {
  AsyncStream { output in
    let read = Task.detached {
      defer { output.finish() }
      var pending = Data()
      var chunk = Data(count: 65536)
      while !Task.isCancelled {
        // FileHandle fills its requested byte count on a live pipe. Each
        // RPC reply must be read even when it is shorter than a chunk.
        let count = chunk.withUnsafeMutableBytes {
          Darwin.read(handle.fileDescriptor, $0.baseAddress, $0.count)
        }
        if count < 0, errno == EINTR { continue }
        guard count > 0 else { return }
        // Compact JSON uses up to five bytes per message byte ("255, ").
        // Allow room for the envelope around a legal 16 MiB display message.
        let limit = 5 * (1 << 24) + (1 << 20)
        var bytes = chunk.prefix(count)
        while !bytes.isEmpty {
          let end = bytes.firstIndex(of: 10) ?? bytes.endIndex
          guard pending.count + end - bytes.startIndex <= limit else { return }
          pending.append(contentsOf: bytes[..<end])
          if end == bytes.endIndex { break }
          output.yield(pending)
          pending = Data()
          bytes = bytes[(end + 1)...]
        }
      }
    }
    output.onTermination = { _ in read.cancel() }
  }
}
