"""Read and write the FlatBuffers control and state files of test-owned
daemons and hosts."""
import struct

import flatbuffers

from Tsugumi.Host.EnsureOutcome import EnsureOutcome
from Tsugumi.Host.EnsureReply import EnsureReplyT
from Tsugumi.Host.HostReady import HostReadyT
from Tsugumi.Host.LockOwner import LockOwnerT
from Tsugumi.Document.DeviceKind import DeviceKind
from Tsugumi.State.HostDeviceBinding import HostDeviceBindingT
from Tsugumi.State.HostDeviceBindings import HostDeviceBindingsT
from Tsugumi.State.HostPathBinding import HostPathBindingT
from Tsugumi.State.HostPathBindings import HostPathBindingsT
from Tsugumi.State.ServerReady import ServerReady
from Tsugumi.State.StartupError import StartupError
from Tsugumi.State.StartupErrorKind import StartupErrorKind


def _text(value):
    return value.decode() if isinstance(value, bytes) else value or ""


def _bytes(table):
    builder = flatbuffers.Builder(256)
    builder.Finish(table.Pack(builder))
    return bytes(builder.Output())


def read_ready(path):
    ready = ServerReady.GetRootAs(path.read_bytes())
    return {
        "endpoint": _text(ready.Endpoint()), "project_id": _text(ready.ProjectId()),
        "token": _text(ready.Token()), "unix_socket": _text(ready.UnixSocket()),
        "pid": ready.Pid(),
    }


def _enum_name(enum, value):
    """The name of a generated enum's value, as the schema spells it."""
    return next((name for name, number in vars(enum).items()
                 if not name.startswith("_") and number == value), str(value))


def read_startup_error(path):
    error = StartupError.GetRootAs(path.read_bytes())
    return {
        # Tests name the kind as the schema does.
        "kind": _enum_name(StartupErrorKind, error.Kind()),
        "message": _text(error.Message()), "path": _text(error.Path()),
        "missing_run_settings": [_text(error.MissingRunSettings(i))
                                 for i in range(error.MissingRunSettingsLength())],
    }


_HOST_READY = ("endpoint", "unix_socket", "host_socket", "execution_broker",
               "user_token", "external_token", "server_id")


def _camel(name):
    """The Python object API's attribute name of a schema field."""
    head, *rest = name.split("_")
    return head + "".join(part.title() for part in rest)


def _host_ready(ready):
    value = {name: _text(getattr(ready, _camel(name))) for name in _HOST_READY}
    value["pid"] = ready.pid
    return value


def host_ready(data):
    """hostd's readiness (host.ready) as a dictionary of its fields."""
    return _host_ready(HostReadyT.InitFromPackedBuf(data))


def read_host_ready(path):
    return host_ready(path.read_bytes())


def host_ready_bytes(**fields):
    ready = HostReadyT()
    for name, value in fields.items():
        setattr(ready, _camel(name), value)
    return _bytes(ready)


def read_ensure_reply(stream):
    """The size-prefixed EnsureReply of `tsugumi-hostd --ensure`, as
    ("ready", readiness) or ("locked", {"message", "lock_holder"?})."""
    prefix = stream.read(4)
    assert len(prefix) == 4, "hostd printed no reply"
    size, = struct.unpack("<I", prefix)
    reply = EnsureReplyT.InitFromPackedBuf(stream.read(size))
    if reply.outcomeType == EnsureOutcome.HostReady:
        return "ready", _host_ready(reply.outcome)
    assert reply.outcomeType == EnsureOutcome.HostStateLocked, reply.outcomeType
    locked = {"message": _text(reply.outcome.message)}
    if reply.outcome.holder is not None:
        locked["lock_holder"] = {"pid": reply.outcome.holder.pid,
                                 "application": _text(reply.outcome.holder.application)}
    return "locked", locked


def lock_owner_bytes(pid, application, hostname):
    owner = LockOwnerT()
    owner.pid, owner.application, owner.hostname = pid, application, hostname
    return _bytes(owner)


def read_lock_owner(path):
    owner = LockOwnerT.InitFromPackedBuf(path.read_bytes())
    return {"pid": owner.pid, "application": _text(owner.application),
            "hostname": _text(owner.hostname)}


def write_host_path_bindings(control, bindings):
    """control/host-path-bindings.bin from {scope + name: {"path", "write"}}."""
    table = HostPathBindingsT()
    table.bindings = []
    for key, value in bindings.items():
        binding = HostPathBindingT()
        binding.key, binding.path, binding.write = key, value["path"], value["write"]
        table.bindings.append(binding)
    (control / "host-path-bindings.bin").write_bytes(_bytes(table))


def write_host_device_bindings(control, bindings):
    """control/host-device-bindings.bin from {scope + name: (kind, device)}."""
    table = HostDeviceBindingsT()
    table.bindings = []
    for key, (kind, device) in bindings.items():
        binding = HostDeviceBindingT()
        binding.key, binding.device = key, device
        binding.kind = DeviceKind.usb if kind == "usb" else DeviceKind.serial
        table.bindings.append(binding)
    (control / "host-device-bindings.bin").write_bytes(_bytes(table))
