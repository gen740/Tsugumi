"""Wire-level behavior of the real core's Unix and WebSocket RPC endpoints."""

from __future__ import annotations

import socket
import struct

import flatbuffers
import pytest

from harness.file_events import TIMEOUT
from harness.fixtures import worker_project
from harness.scenario import Gate, run, wait_run
from harness.transport import (
    hello_frame, port_of, reply_kind, unix_connection, unix_frame, unix_read,
    ws_connect, ws_frame, ws_packet, ws_read,
)
from projects import card, conn, start_run, write
from tsugumi_client import path, decode_message, encode_request, make, text
from Tsugumi.Data.FailureKind import FailureKind
from Tsugumi.Data.RunState import RunState
from Tsugumi.Data.CardState import CardState
from Tsugumi.Data.ValueSide import ValueSide
from Tsugumi.RPC import Message as MessageBuilder, Request
from Tsugumi.RPC.Message import Message
from Tsugumi.RPC.NotificationPayload import NotificationPayload
from Tsugumi.RPC.Payload import Payload
from Tsugumi.RPC.Reply import Reply
from Tsugumi.RPC.ReplyPayload import ReplyPayload
from Tsugumi.RPC.RunEventValue import RunEventValue


@pytest.mark.parametrize("origin,protocol,status_code", [
    ("http://evil.example", "tsugumi.rpc.v0", 403),
    (None, "tsugumi.rpc.v0", 403),
    ("http://rpc.test", None, 400),
    ("http://rpc.test", "something.else", 400),
], ids=["untrusted-origin", "missing-origin", "missing-subprotocol", "wrong-subprotocol"])
def test_websocket_rejects_untrusted_handshakes(daemon, origin, protocol, status_code):
    """WebSocket upgrades require an allowed origin and the RPC subprotocol."""
    connection, status = ws_connect(port_of(daemon), origin, protocol)
    with connection:
        assert status.split()[1] == str(status_code)


@pytest.mark.parametrize("token", [None, "wrong-token"], ids=["missing-token", "wrong-token"])
def test_websocket_requires_the_token(daemon, token):
    """A WebSocket peer without the session token cannot inspect the project."""
    connection, status = ws_connect(port_of(daemon))
    with connection:
        assert status.split()[1] == "101"
        connection.sendall(ws_frame(hello_frame(1, token)))
        data = ws_read(connection)
        if data is not None:
            response = decode_message(data)
            assert response.payloadType == Payload.Reply
            assert response.payload.valueType == ReplyPayload.Failure
            assert response.payload.value.kind == FailureKind.unauthenticated
        try:
            connection.sendall(ws_frame(encode_request(2, "ProjectInspectRequest", make("ProjectInspectRequest"))))
            assert ws_read(connection) is None
        except ConnectionError:
            pass
    assert daemon.connect(websocket=True).call("ProjectInspectRequest").rev == 0


def test_websocket_fragments_and_joined_messages(daemon):
    """WebSocket RPC accepts fragmented and joined messages, including an interleaved ping."""
    connection, status = ws_connect(port_of(daemon))
    with connection:
        assert status.split()[1] == "101"
        hello = hello_frame(1, daemon.ready["token"])
        connection.sendall(ws_frame(hello[:5], fin=False) + ws_frame(hello[5:12], opcode=0x0, fin=False) +
                           ws_frame(hello[12:], opcode=0x0))
        assert reply_kind(ws_read(connection)) == Payload.Reply
        requests = [encode_request(index, "ProjectInspectRequest", make("ProjectInspectRequest")) for index in (2, 3)]
        connection.sendall(b"".join(ws_frame(request) for request in requests))
        replies = [decode_message(ws_read(connection)) for _ in requests]
        assert sorted(reply.requestId for reply in replies) == [2, 3]
        assert all(reply.payload.valueType == ReplyPayload.ProjectSnapshot for reply in replies)
        request = encode_request(4, "ProjectInspectRequest", make("ProjectInspectRequest"))
        connection.sendall(ws_frame(request[:3], fin=False) + ws_frame(b"hi", opcode=0x9) +
                           ws_frame(request[3:], opcode=0x0))
        packets = [ws_packet(connection), ws_packet(connection)]
        assert (0xA, b"hi") in packets
        reply = next(payload for opcode, payload in packets if opcode == 0x2)
        assert Message.GetRootAs(reply).RequestId() == 4


@pytest.mark.parametrize("invalid", [
    b"\x82\x00",
    ws_frame(b"ping", opcode=9, fin=False),
    ws_frame(bytes(126), opcode=9),
], ids=["unmasked", "fragmented-ping", "long-ping"])
def test_server_rejects_invalid_websocket_frame_headers(daemon, invalid):
    connection, status = ws_connect(port_of(daemon))
    with connection:
        assert status.split()[1] == "101"
        connection.sendall(invalid)
        assert ws_read(connection) is None


def test_run_burst_preserves_both_subscriptions_and_every_final_state(tmp_path, core_factory):
    """A subscription has its own contiguous sequence, including after reopening."""
    root = tmp_path / "burst"
    names = ["start"] + [f"step{i}" for i in range(32)]
    write(root, {"trigger": {"type": "trigger"},
                 "merge": {"type": "merge", "inputs": [{"name": "x"}], "recordIO": "off"}},
          [card(name, "merge" if i else "trigger") for i, name in enumerate(names)],
          [conn(a, "out", b, "x") for a, b in zip(names, names[1:])])
    daemon = core_factory(project_root=root, mocked_builds=True)
    unix, web = daemon.connect(), daemon.connect(websocket=True)
    unix.open()
    opened = [unix.open(), web.open()]
    assert opened[0].subscriptionId != opened[1].subscriptionId
    run_id = start_run(unix, "start")
    for client, sub in zip((unix, web), opened):
        seq = sub.seq
        completed = []
        while True:
            note = client.wait_notification(lambda _: True, timeout=TIMEOUT)
            seq += 1
            assert (note.subscriptionId, note.seq) == (sub.subscriptionId, seq)
            if note.valueType != NotificationPayload.RunEvent:
                continue
            event = note.value
            assert text(event.runId) == run_id
            if event.valueType == RunEventValue.RunFinished:
                break
            if event.valueType == RunEventValue.RunCardChanged:
                row = event.value.invocation
                assert text(row.runId) == run_id
                if row.state == CardState.succeeded:
                    completed.append(text(row.card.segments[0]))
        assert completed == names
    rows = web.call("RunLatestInvocationsRequest", runId=run_id).records
    assert len(rows) == len(names)
    assert {text(row.runId) for row in rows} == {run_id}


def test_unix_frames_split_and_joined(daemon):
    """Unix RPC accepts bytewise frames and several frames sent in one write."""
    with unix_connection(daemon) as connection:
        for value in unix_frame(hello_frame(1, None)):
            connection.sendall(bytes([value]))
        assert reply_kind(unix_read(connection)) == Payload.Reply
        requests = [encode_request(index, "ProjectInspectRequest", make("ProjectInspectRequest")) for index in (2, 3, 4)]
        connection.sendall(b"".join(unix_frame(request) for request in requests))
        replies = [decode_message(unix_read(connection)) for _ in requests]
        assert sorted(reply.requestId for reply in replies) == [2, 3, 4]
        assert all(reply.payload.valueType == ReplyPayload.ProjectSnapshot for reply in replies)


@pytest.mark.parametrize("websocket", [False, True], ids=["unix", "websocket"])
def test_pipelined_pages_drain_without_dropping_the_connection(
    project, core_factory, tmp_path, websocket
):
    daemon = core_factory(mocked_builds=True, mocked_worker=True)
    writer = daemon.connect()
    worker_project(writer, project, tmp_path, [
        {"op": "output", "port": "out", "type": "string", "value": "x" * (1 << 20)},
    ], recordIO="on")
    run_id = run(writer)
    assert wait_run(writer, run_id).state == RunState.succeeded

    if websocket:
        peer, status = ws_connect(port_of(daemon))
        assert status.split()[1] == "101"
        frame, read, token = ws_frame, ws_read, daemon.ready["token"]
    else:
        peer = unix_connection(daemon)
        frame, read, token = unix_frame, unix_read, None
    with peer as connection:
        connection.sendall(frame(hello_frame(1, token)))
        assert reply_kind(read(connection)) == Payload.Reply
        method = "RunValueReadRequest"
        page = make(method, runId=run_id, card=path("work"), invocation=1,
                    side=ValueSide.output, port="out", limitBytes=1 << 20)
        pending = set(range(2, 82))
        connection.sendall(b"".join(frame(encode_request(i, method, page))
                                    for i in sorted(pending)))
        waiting_for_pong = websocket
        if websocket:
            assert connection.recv(1, socket.MSG_PEEK)
            connection.sendall(ws_frame(b"busy", opcode=9))
        while pending or waiting_for_pong:
            if websocket:
                opcode, payload = ws_packet(connection)
                if opcode == 0xA:
                    assert waiting_for_pong and payload == b"busy"
                    waiting_for_pong = False
                    continue
                assert opcode == 0x2
            else:
                payload = read(connection)
            assert payload is not None, "connection closed with pages pending"
            message = Message.GetRootAs(payload)
            pending.remove(message.RequestId())
            assert message.PayloadType() == Payload.Reply
            table = message.Payload()
            reply = Reply()
            reply.Init(table.Bytes, table.Pos)
            assert reply.ValueType() == ReplyPayload.FileContent
            assert len(payload) >= 1 << 20


@pytest.mark.parametrize("cancel", [False, True], ids=["finishes-without-starter", "cancelled-by-another-client"])
def test_another_client_can_follow_and_cancel_a_disconnected_run(project, core_factory, tmp_path, cancel):
    """Disconnecting a run's starter leaves the run available to another client."""
    daemon = core_factory(mocked_builds=True, mocked_worker=True)
    starter = daemon.connect()
    gate = Gate(tmp_path, "disconnect")
    worker_project(starter, project, tmp_path, [gate.action(),
                   {"op": "output", "port": "out", "type": "string", "value": "finished"}])
    run_id = run(starter)
    gate.wait(timeout=TIMEOUT)
    starter.close()
    observer = daemon.connect()
    running = observer.call("RunStatusRequest", runId=run_id)
    assert running.state not in (RunState.succeeded, RunState.failed, RunState.cancelled)
    if cancel:
        observer.call("RunCancelRequest", runId=run_id)
    else:
        gate.release()
    assert wait_run(observer, run_id).state == (RunState.cancelled if cancel else RunState.succeeded)
    if cancel:
        result = observer.call("RunRecordRequest", runId=run_id, card=path("work"))
        assert result.status.state == CardState.cancelled
        assert not result.record.outputs


def test_unknown_request_union_closes_only_the_offending_connection(daemon):
    """An unknown request type closes its connection while other clients remain usable."""
    builder = flatbuffers.Builder(64)
    Request.Start(builder)
    Request.AddValueType(builder, 200)
    request = Request.End(builder)
    MessageBuilder.Start(builder)
    MessageBuilder.AddRequestId(builder, 9)
    MessageBuilder.AddPayloadType(builder, Payload.Request)
    MessageBuilder.AddPayload(builder, request)
    builder.Finish(MessageBuilder.End(builder), file_identifier=b"TSG0")
    with unix_connection(daemon) as connection:
        connection.sendall(unix_frame(hello_frame(1, None)))
        assert reply_kind(unix_read(connection)) == Payload.Reply
        connection.sendall(unix_frame(bytes(builder.Output())))
        try:
            assert connection.recv(1) == b""
        except ConnectionError:
            pass
    assert daemon.connect().call("ProjectInspectRequest").rev == 0


@pytest.mark.parametrize("size,authenticated", [(0, False), (17 << 20, True)],
                         ids=["empty-frame", "oversized-authenticated-frame"])
def test_invalid_frame_size_is_rejected_without_waiting_for_its_body(daemon, size, authenticated):
    """Invalid frame lengths close the peer immediately and leave other clients available."""
    with unix_connection(daemon) as connection:
        if authenticated:
            connection.sendall(unix_frame(hello_frame(1, None)))
            assert reply_kind(unix_read(connection)) == Payload.Reply
        connection.sendall(struct.pack("<I", size))
        try:
            assert connection.recv(1) == b""
        except ConnectionError:
            pass
    assert daemon.connect().call("ProjectInspectRequest").rev == 0
