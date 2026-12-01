import Darwin
import FlatBuffers
import Foundation
import TsugumiRPC

/// The bytes of host.ready, as a fixture that serves the Host contract itself
/// (or one that leaves a stale record behind) publishes it.
public func hostReadyBytes(pid: Int32, unixSocket: String, hostSocket: String, userToken: String) -> Data {
  var ready = Tsugumi_Host_HostReadyT()
  ready.pid = Int64(pid)
  ready.unixSocket = unixSocket
  ready.hostSocket = hostSocket
  ready.userToken = userToken
  var builder = FlatBufferBuilder(initialSize: 256)
  builder.finish(offset: Tsugumi_Host_HostReady.pack(&builder, obj: &ready))
  return builder.data
}

/// The bytes of a <lock>-owner record naming `pid` on this machine.
public func lockOwnerBytes(pid: Int32, application: String) -> Data {
  var owner = Tsugumi_Host_LockOwnerT()
  owner.pid = Int64(pid)
  owner.application = application
  var name = [CChar](repeating: 0, count: 256)
  owner.hostname = gethostname(&name, name.count - 1) == 0
    ? String(decoding: name.prefix { $0 != 0 }.map { UInt8(bitPattern: $0) }, as: UTF8.self) : ""
  var builder = FlatBufferBuilder(initialSize: 128)
  builder.finish(offset: Tsugumi_Host_LockOwner.pack(&builder, obj: &owner))
  return builder.data
}
