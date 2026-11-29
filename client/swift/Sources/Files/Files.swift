// Generated bindings of protocol/vm_image.fbs and protocol/pack.fbs (FlatcPlugin).
import Foundation
@_exported import FlatBuffers

/// The verified root table of a file, or nil when it is missing or not one.
public func readFlatFile<T: FlatBufferTable & Verifiable>(_ url: URL, fileId: String? = nil) -> T? {
  guard let data = try? Data(contentsOf: url) else { return nil }
  var buffer = ByteBuffer(data: data)
  return try? getCheckedRoot(byteBuffer: &buffer, fileId: fileId)
}

/// One root table's bytes.
public func flatBytes(fileId: String? = nil, _ pack: (inout FlatBufferBuilder) -> Offset) -> Data {
  var builder = FlatBufferBuilder(initialSize: 1024)
  let root = pack(&builder)
  if let fileId { builder.finish(offset: root, fileId: fileId) } else { builder.finish(offset: root) }
  return Data(builder.sizedByteArray)
}
