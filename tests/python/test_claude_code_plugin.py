"""The Claude Code plugin's MCP server (`tsugumi mcp`): it starts the host
when none runs (the same `tsugumi-hostd --ensure` as `tsugumi web`), shows a
project through hostd's ShowRequest as the external principal, and runs the
project tools there; a page is told what to show, and only the
user answers decisions. Needs build/cli/tsugumi, hostd and tsugumid."""

from __future__ import annotations

import json
import os
import queue
import re
import shlex
import socket
import struct
import subprocess
import threading
import tempfile
import time
from concurrent.futures import ThreadPoolExecutor
from contextlib import contextmanager
from pathlib import Path
from uuid import UUID

import pytest

from harness.control import read_host_ready
from projects import conn
from harness.document import NATIVE_SYSTEM
from harness.file_events import TIMEOUT, terminate_process, wait_for_file
from conftest import BUILD, CLI, HOSTD, TSUGUMID, WEB_ROOT, write_project, write_card

from harness.demos import demos_dir

ROOT = Path(__file__).resolve().parents[2]

pytestmark = pytest.mark.skipif(not CLI.exists() or not HOSTD.exists() or not TSUGUMID.exists(),
                                reason="needs build/cli/tsugumi, tsugumi-hostd and tsugumid")


_socket_directories = {}

def isolated_environment(root: Path, **values) -> dict:
    """Keep resident services and credentials inside this test's own folder."""
    if root not in _socket_directories:
        _socket_directories[root] = tempfile.TemporaryDirectory(
            prefix="tsugumi-", dir=os.environ.get("TSUGUMI_SOCKET_DIR", "/tmp"))
    env = dict(os.environ)
    for key in ("TSUGUMI_VMHOST", "TSUGUMI_VM_IMAGE", "ANTHROPIC_API_KEY", "OPENAI_API_KEY"):
        env.pop(key, None)
    env.update(TSUGUMI_HOST_STATE=str(root / "host-core"),
               TSUGUMI_SUPPORT_DIR=str(root / "support"),
               TSUGUMI_WEB_DATA=str(root / "data"),
               TSUGUMI_WEB_ROOT=str(WEB_ROOT),
               TSUGUMI_RUN_SCRATCH_DIR=str(root.resolve() / "run-scratch"),
               TSUGUMI_SOCKET_DIR=_socket_directories[root].name,
               TSUGUMI_HOSTD=str(HOSTD),
               TSUGUMI_REPO=str(ROOT),
               TSUGUMID=str(TSUGUMID))
    env.update(values)
    env.update(TSUGUMI_TEST_RUN_ROOT=os.environ.get('TSUGUMI_TEST_RUN_ROOT', str(root.resolve())))
    home = root / 'home'
    home.mkdir(exist_ok=True)
    env.update(HOME=str(home), CFFIXED_USER_HOME=str(home), USERPROFILE=str(home))
    return env


def _stop_matching_processes(*arguments: str, socket_directory: str | None = None):
    listing = subprocess.check_output(["ps", "-axww", "-o", "pid=,stat=,command="], text=True)
    for line in listing.splitlines():
        fields = line.split(maxsplit=2)
        if len(fields) != 3:
            continue
        pid, state, command = fields
        if state.startswith("Z") or not all(argument in command for argument in arguments):
            continue
        if socket_directory is not None:
            # MCP's detached Web server has no per-test path in its arguments.
            environment = subprocess.run(["ps", "eww", "-p", pid, "-o", "command="],
                                         capture_output=True, text=True)
            if f"TSUGUMI_SOCKET_DIR={socket_directory}" not in environment.stdout.split():
                continue
        terminate_process(int(pid), timeout=TIMEOUT, grace=None)


def stop_resident_services(root: Path, *, vm_helper: Path | None = None):
    """Stop each launcher before looking for the services it can spawn."""
    directory = _socket_directories[root]
    # hostd creates sockets before it publishes host.ready. Its shutdown
    # stops and waits for the native project daemons it launched.
    _stop_matching_processes(f" --state-dir {root / 'host-core'} ",
                             f" --unix {directory.name}/")
    if vm_helper is not None:
        _stop_matching_processes(f" {vm_helper} --support {root / 'support'} --image ")
    directory.cleanup()
    del _socket_directories[root]


class UserAgent:
    """The user's Agent socket, from host.ready (what the page reaches over
    its cookie): it answers decisions, which the plugin cannot."""

    def __init__(self, root: Path):
        self.ready = read_host_ready(root / "host-core/host.ready")
        self.socket = socket.socket(socket.AF_UNIX)
        self.socket.settimeout(60)
        self.socket.connect(self.ready["unix_socket"])
        self.request_id = 0
        self.call("HelloRequest", token=self.ready["user_token"])

    def call(self, name, /, **fields):
        """One request as JSON through flatc (the Agent schema's own text form)."""
        self.request_id += 1
        work = Path(tempfile.mkdtemp(prefix="agent-", dir=os.environ.get("TSUGUMI_SOCKET_DIR", "/tmp")))
        try:
            flatc = os.environ.get("TSUGUMI_FLATC", "flatc")
            schema = str(ROOT / "protocol/agent.fbs")
            message = work / "request.json"
            message.write_text(json.dumps({"request_id": self.request_id, "payload_type": "Request",
                                           "payload": {"value_type": name, "value": fields}}))
            subprocess.run([flatc, "-b", "-o", str(work), schema, str(message)], check=True)
            data = message.with_suffix(".bin").read_bytes()
            self.socket.sendall(struct.pack("<I", len(data)) + data)
            while True:
                size, = struct.unpack("<I", self._exact(4))
                reply = work / "reply.bin"
                reply.write_bytes(self._exact(size))
                subprocess.run([flatc, "-t", "--strict-json", "--defaults-json", "-o", str(work), schema, "--", str(reply)], check=True)
                result = json.loads(reply.with_suffix(".json").read_text())
                if result.get("payload_type") == "Reply" and result.get("request_id") == self.request_id:
                    break
        finally:
            subprocess.run(["rm", "-rf", str(work)])
        value = result["payload"]
        if value["value_type"] == "Failure":
            raise RuntimeError(f"{value['value']['code']}: {value['value']['message']}")
        return value.get("value", {})

    def _exact(self, size):
        data = b""
        while len(data) < size:
            chunk = self.socket.recv(size - len(data))
            assert chunk, "hostd closed the Agent socket"
            data += chunk
        return data

    def close(self):
        self.socket.close()


def allow_pending_decision(mcp, name: str, arguments: dict, user: UserAgent):
    """The call waits for the person; only the authenticated user may answer."""
    text, error = mcp.call(name, arguments)
    assert error, text
    request = json.loads(text)
    assert request["code"] == "decision_required", request
    assert "approval in Tsugumi" in request["message"] and "stop here" in request["message"], request
    repeated, error = mcp.call(name, arguments)
    assert error and json.loads(repeated)["request_id"] == request["request_id"]
    # The status call it names tells whether the person has answered.
    status = request["status"]
    assert status["arguments"]["request_id"] == request["request_id"]
    listed, failed = mcp.call(status["tool"], status["arguments"])
    assert not failed, listed
    page = json.loads(listed)
    assert page["next_cursor"] == 0
    pending, = page["decisions"]
    assert pending["state"] == "pending" and pending["id"] == request["request_id"]
    assert pending["conversation_id"] == status["arguments"]["conversation_id"]
    assert pending["asked"] and pending["call_id"]
    for args in ({"cursor": "abc"}, {"pending_only": "true"}, {"allow": True}):
        assert mcp.call(status["tool"], {**status["arguments"], **args})[1]
    result, denied = mcp.call("agent_decision_resolve", {"request_id": request["request_id"], "allow": True})
    assert denied, result
    user.call("DecisionResolveRequest", request_id=request["request_id"], allow=True)
    listed, failed = mcp.call(status["tool"], {**status["arguments"], "cursor": "0", "pending_only": True})
    assert not failed and json.loads(listed)["decisions"] == []
    listed, failed = mcp.call(status["tool"], status["arguments"])
    assert not failed and json.loads(listed)["decisions"][0]["state"] == "allowed"
    return request["request_id"]


class MCPServer:
    def __init__(self, cwd: Path, **environment):
        env = isolated_environment(cwd, CLAUDE_PROJECT_DIR=str(cwd), **environment)
        self.p = subprocess.Popen([str(CLI), "mcp"], stdin=subprocess.PIPE, stdout=subprocess.PIPE, text=True, env=env)
        self.next = 0
        self.replies = queue.Queue()
        self.received = {}
        def read():
            for line in self.p.stdout:
                self.replies.put(json.loads(line))
            self.replies.put(None)
        self.reader = threading.Thread(target=read, daemon=True)
        self.reader.start()

    def send(self, method: str, params: dict | None = None) -> int:
        self.next += 1
        self.p.stdin.write(json.dumps({"jsonrpc": "2.0", "id": self.next, "method": method, "params": params or {}}) + "\n")
        self.p.stdin.flush()
        return self.next

    def receive(self, request_id: int) -> dict:
        while request_id not in self.received:
            m = self.replies.get(timeout=300)
            assert m is not None, "the MCP server ended"
            self.received[m["id"]] = m
        return self.received.pop(request_id)

    def notify(self, method: str, params: dict):
        self.p.stdin.write(json.dumps({"jsonrpc": "2.0", "method": method, "params": params}) + "\n")
        self.p.stdin.flush()

    def request(self, method: str, params: dict | None = None) -> dict:
        return self.receive(self.send(method, params))

    def call(self, name: str, arguments: dict) -> tuple[str, bool]:
        r = self.request("tools/call", {"name": name, "arguments": arguments})["result"]
        return r["content"][0]["text"], bool(r.get("isError"))

    def close(self):
        if not self.p.stdin.closed:
            self.p.stdin.close()
        self.p.wait(10)
        self.reader.join(1)


def web(root: Path, *arguments) -> str:
    """`tsugumi web --no-browser`: the URL with the page key (the user's)."""
    r = subprocess.run([str(CLI), "web", "--no-browser", *map(str, arguments)], capture_output=True, text=True,
                       env=isolated_environment(root), timeout=300)
    assert r.returncode == 0, r.stderr
    return r.stdout


def page(root: Path):
    """A Web page attached to the host: a Host WebSocket with the page cookie."""
    from test_web_server import page_cookie, page_host
    url = re.search(r"http://127\.0\.0\.1:(\d+)/\?key=([0-9a-f]+)", web(root))
    port, key = int(url.group(1)), url.group(2)
    return page_host(port, page_cookie(port, key))


def told(host, kind: str = "PageShow") -> str:
    from test_web_server import next_event
    return next_event(host, kind).project.decode()


def plugin_at(root, **environment):
    mcp = MCPServer(root, **environment)
    try:
        yield mcp, root
    finally:
        mcp.close()
        stop_resident_services(root)


@pytest.fixture
def plugin(tmp_path):
    yield from plugin_at(tmp_path)


def mock_core(tmp_path):
    # Keep the production core/host/MCP path; only replace Nix evaluation
    # with the same deterministic build gate as the public C++ RPC tests.
    mock = Path(os.environ["TSUGUMI_MOCK_DAEMON"])
    assert mock.is_file()
    control = tmp_path / "mock"
    wrapper = tmp_path / "mock-core"
    wrapper.write_text("#!/bin/sh\nexport TSUGUMI_MOCK_CONTROL=" + shlex.quote(str(control)) +
                       "\nexec " + shlex.quote(str(mock)) + ' "$@"\n')
    wrapper.chmod(0o700)
    return str(wrapper)


@pytest.fixture
def waiting_plugin(tmp_path):
    write_project(tmp_path / "proj", {"name": "wait", "nixPath": [],
                                      "canvas": {"cards": [{"id": "start"}, {"id": "work"}],
                                                 "connections": [conn("start", "out", "work", "go")]}})
    write_card(tmp_path / "proj/definitions/start", "trigger")
    definition = tmp_path / "proj/definitions/work"
    definition.mkdir(parents=True)
    # The mock evaluates in this process: a Linux Card on a Mac would fail
    # for want of the VM before reaching the gate.
    write_card(definition, systems=[NATIVE_SYSTEM], inputs=[{"name": "go"}])
    for name, text in {"default.nix": "{}",
                       "_outputs.fbs": "table Outputs {} root_type Outputs;",
                       "mock-build.json": '{"gate":"web-wait","error":"fixture completion"}'}.items():
        (definition / name).write_text(text)
    yield from plugin_at(tmp_path, TSUGUMID=mock_core(tmp_path))


def test_inspect_card_dependencies_without_running_it(waiting_plugin):
    mcp, root = waiting_plugin
    definition = root / "proj/definitions/work"
    write_card(definition, systems=[NATIVE_SYSTEM], inputs=[{"name": "go"}])
    plan = definition / "mock-build.json"
    plan.write_text(json.dumps({"product": {"runs": ["/mock/package"], "views": []}}))
    message, error = mcp.call("tsugumi_open", {"folder": "proj", "browser": False})
    assert not error, message
    message, error = mcp.call("tools", {
        "family": "sdk", "action": "dependencies", "arguments": {"card": {"segments": ["work"]}},
    })
    assert not error, message
    reply = json.loads(message)
    assert reply["reply"] == "CardDependenciesResult"
    value = reply["value"]
    assert value["built"] is False and value["paths"] == []
    assert value["derivation"].endswith(".drv") and not Path(value["output"]).exists()


def poll_events(events, what, match, *, timeout):
    """The conversation events that match, polled until timeout seconds pass."""
    deadline = time.monotonic() + timeout
    while True:
        listed = events()
        found = [e for e in listed if match(e)]
        if found:
            return found
        if time.monotonic() > deadline:
            raise TimeoutError(f"no {what} within {timeout}s; events: {[(e['kind'], e.get('id')) for e in listed]}")
        time.sleep(0.01)


def start_task(mcp, modern=False):
    version = "2026-07-28" if modern else "2025-11-25"
    meta = {"io.modelcontextprotocol/protocolVersion": version,
            "io.modelcontextprotocol/clientCapabilities": {"extensions": {"io.modelcontextprotocol/tasks": {},
                                                                        "io.modelcontextprotocol/events": {}}}}
    if modern:
        capabilities = mcp.request("server/discover", {"_meta": meta})["result"]["capabilities"]
        assert "io.modelcontextprotocol/tasks" in capabilities["extensions"]
    else:
        caps = mcp.request("initialize", {"protocolVersion": version})["result"]["capabilities"]
        assert "call" in caps["tasks"]["requests"]["tools"]
        tools = mcp.request("tools/list")["result"]["tools"]
        assert [t["name"] for t in tools if t.get("execution", {}).get("taskSupport") == "optional"] == ["run"]
    assert not mcp.call("tsugumi_open", {"folder": "proj", "browser": False})[1]
    revision = json.loads(mcp.call("project_inspect", {})[0])["value"]["rev"]
    options = {"_meta": meta} if modern else {"task": {}}
    reply = mcp.request("tools/call", {**options, "name": "run",
                        "arguments": {"base_rev": str(revision), "mode": "workflow"}})
    result = reply["result"]
    if modern:
        assert result["resultType"] == "task", result
    assert result["_meta"]["io.tsugumi/runId"]
    task = result if modern else result["task"]
    assert task["status"] == "working"
    return {"taskId": task["taskId"], **({"_meta": meta} if modern else {})}


def test_mcp_task_event_reconnect_and_replay(waiting_plugin):
    mcp, root = waiting_plugin
    task = start_task(mcp)
    try:
        wait_for_file(root / "mock/web-wait.started", timeout=TIMEOUT)
        assert mcp.request("tasks/get", task)["result"]["status"] == "working"
        run = json.loads(mcp.call("run_status", {})[0])["value"]["run_id"]
        subscription = {"name": "tsugumi.run.finished", "arguments": {"run_id": run}, "cursor": None}
        page = mcp.request("events/poll", subscription)["result"]
        assert page["events"] == [] and page["cursor"]
        subscription["cursor"] = page["cursor"]
        mcp.close()
        client = MCPServer(root, TSUGUMID=str(root / "mock-core"))
        try:
            client.request("initialize", {"protocolVersion": "2025-11-25"})
            assert "error" in client.request("tasks/get", task)
            assert not client.call("tsugumi_open", {"folder": "proj", "browser": False})[1]
            assert client.request("tasks/get", task)["result"]["status"] == "working"
            assert "error" in client.request("events/poll", {**subscription, "cursor": "wrong"})
            stream = client.send("events/stream", {**subscription, "maxAgeMs": 0})
            active = client.replies.get(timeout=10)
            assert active["method"] == "notifications/events/active", active
            assert active["params"]["_meta"]["io.modelcontextprotocol/subscriptionId"] == stream
            (root / "mock/web-wait.release").touch()
            event = client.replies.get(timeout=20)
            assert event["method"] == "notifications/events/event", event
            assert event["params"]["data"]["state"] == "failed"
            assert event["params"]["data"]["run_id"] == run
            assert "result" in client.receive(stream)
            page = client.request("events/poll", subscription)["result"]
            assert "cursor" not in page["events"][0]
            assert not client.request("events/poll", {**subscription, "maxAgeMs": 0})["result"]["events"]
            assert [e["eventId"] for e in page["events"]] == [event["params"]["eventId"]]
            subscription["cursor"] = page["cursor"]
            assert not client.request("events/poll", subscription)["result"]["events"]
            assert client.request("tasks/get", task)["result"]["status"] == "completed"
            result = client.request("tasks/result", task)["result"]
            assert json.loads(result["content"][0]["text"])["value"]["run_id"] == run
            assert "error" in client.request("tasks/cancel", task)
        finally:
            client.close()
    finally:
        (root / "mock/web-wait.release").touch()


def test_mcp_extension_get_includes_the_terminal_tool_result(waiting_plugin):
    mcp, root = waiting_plugin
    task = start_task(mcp, modern=True)
    try:
        wait_for_file(root / "mock/web-wait.started", timeout=TIMEOUT)
        run = json.loads(mcp.call("run_status", {})[0])["value"]["run_id"]
        (root / "mock/web-wait.release").touch()
        status = poll_events(lambda: [mcp.request("tasks/get", task)["result"]], "terminal Task",
                             lambda e: e["status"] != "working", timeout=20)[0]
        assert status["resultType"] == "complete" and status["status"] == "completed"
        result = status["result"]
        assert result["resultType"] == "complete"
        recorded = json.loads(result["content"][0]["text"])["value"]
        assert recorded["run_id"] == run and recorded["state"] == "failed"
        # A listener first installed after completion has no past transition.
        fresh = mcp.request("events/poll", {"name": "tsugumi.run.finished",
                                             "arguments": {"run_id": run}})["result"]
        assert not fresh["events"]
    finally:
        (root / "mock/web-wait.release").touch()


def test_mcp_close_cancels_waiters_and_isolates_projects(waiting_plugin):
    mcp, root = waiting_plugin
    task = start_task(mcp)
    try:
        wait_for_file(root / "mock/web-wait.started", timeout=TIMEOUT)
        run = json.loads(mcp.call("run_status", {})[0])["value"]["run_id"]
        params = {"name": "tsugumi.run.finished", "arguments": {"run_id": run}, "heartbeatMs": 60000}
        stream = mcp.send("events/stream", params)
        active = mcp.replies.get(timeout=10)
        assert active["method"] == "notifications/events/active"
        params["cursor"] = active["params"]["cursor"]
        pending = mcp.send("tasks/result", task)
        assert not mcp.call("tsugumi_close", {})[1]
        assert mcp.receive(stream)["error"]["code"] == -32800
        assert mcp.receive(pending)["error"]["code"] == -32800
        write_project(root / "other", {"name": "other"})
        text, error = mcp.call("tsugumi_open", {"folder": "other", "browser": False})
        assert not error, text
        assert "error" in mcp.request("tasks/get", task)
        assert "error" in mcp.request("events/poll", params)
        assert not mcp.call("tsugumi_open", {"folder": "proj", "browser": False})[1]
        assert mcp.request("tasks/get", task)["result"]["status"] == "working"
    finally:
        (root / "mock/web-wait.release").touch()


def test_mcp_handoff_stream_resume_and_bounded_history(waiting_plugin):
    mcp, root = waiting_plugin
    assert not mcp.call("tsugumi_open", {"folder": "proj", "browser": False})[1]
    project = (root / "proj/.tsugumi/project-id").read_text().strip()
    subscription = {"name": "tsugumi.handoff.requested", "heartbeatMs": 30000}
    stream = mcp.send("events/stream", subscription)
    active = mcp.replies.get(timeout=10)
    assert active["method"] == "notifications/events/active"
    human = UserAgent(root)
    try:
        assert human.call("HandoffRequest", project_id=project, kind="draft", cards=["work"])["accepted"]
        delivered = mcp.replies.get(timeout=10)
        assert delivered["method"] == "notifications/events/event"
        assert delivered["params"]["data"] == {"kind": "draft", "cards": ["work"]}
        mcp.notify("notifications/cancelled", {"requestId": stream})
        assert mcp.receive(stream)["error"]["code"] == -32800
        params = {"name": subscription["name"], "cursor": delivered["params"]["cursor"]}
        assert not mcp.request("events/poll", params)["result"]["events"]
        for _ in range(65):
            assert human.call("HandoffRequest", project_id=project, kind="comments", cards=["work"])["accepted"]
        page = mcp.request("events/poll", params)["result"]
        assert page["truncated"] and not page["hasMore"]
        assert len({record["eventId"] for record in page["events"]}) == 64
    finally:
        human.close()


def test_mcp_handoff_only_by_human_and_only_in_open_project(waiting_plugin):
    mcp, root = waiting_plugin
    assert not mcp.call("tsugumi_open", {"folder": "proj", "browser": False})[1]
    project = (root / "proj/.tsugumi/project-id").read_text().strip()
    names = {item["name"] for item in mcp.request("events/list")["result"]["events"]}
    assert names == {"tsugumi.run.finished", "tsugumi.handoff.requested"}
    subscription = {"name": "tsugumi.handoff.requested", "cursor": None, "maxEvents": 1}
    first = mcp.request("events/poll", subscription)["result"]
    assert not first["events"]
    subscription["cursor"] = first["cursor"]
    assert mcp.call("agent_handoff", {"project_id": project, "kind": "draft"})[1]
    human = UserAgent(root)
    try:
        for kind in ("draft", "comments"):
            assert human.call("HandoffRequest", project_id=project, kind=kind, cards=["work"])["accepted"]
    finally:
        human.close()
    first = mcp.request("events/poll", subscription)["result"]
    assert first["events"][0]["data"] == {"kind": "draft", "cards": ["work"]}
    assert first["hasMore"]
    subscription["cursor"] = first["cursor"]
    second = mcp.request("events/poll", subscription)["result"]
    assert second["events"][0]["data"]["kind"] == "comments"
    assert not second["hasMore"]
    subscription["cursor"] = second["cursor"]
    assert not mcp.request("events/poll", subscription)["result"]["events"]
    helper = MCPServer(root, TSUGUMID=str(root / "mock-core"))
    try:
        scope = {"read_cards": [], "write_cards": [], "run_cards": []}
        assert not helper.call("tsugumi_open", {"folder": "proj", "browser": False, "scope": scope})[1]
        assert "error" in helper.request("events/poll", {**subscription, "cursor": None})
    finally:
        helper.close()


@pytest.mark.parametrize("modern", [False, True])
def test_mcp_extension_cancel(waiting_plugin, modern):
    mcp, root = waiting_plugin
    task = start_task(mcp, modern=modern)
    try:
        wait_for_file(root / "mock/web-wait.started", timeout=TIMEOUT)
        reply = mcp.request("tasks/cancel", task)["result"]
        if modern:
            assert reply["resultType"] == "complete"
        else:
            assert reply["status"] == "cancelled"
        status = poll_events(lambda: [mcp.request("tasks/get", task)["result"]], "terminal Task",
                             lambda e: e["status"] != "working", timeout=20)[0]
        assert status["status"] == "cancelled"
    finally:
        (root / "mock/web-wait.release").touch()


@pytest.mark.parametrize(("tool", "cancellation"), [
    ("run_status", "immediate"), ("run_status", "notification"), ("run", "kill"), ("run_status", "stdio_close"),
])
def test_external_wait_cancellation_reaches_host_without_stopping_the_run(waiting_plugin, tool, cancellation):
    mcp, root = waiting_plugin
    text, error = mcp.call("tsugumi_open", {"folder": "proj", "browser": False})
    assert not error, text
    user = UserAgent(root)
    text, error = mcp.call("project_inspect", {})
    assert not error, text
    revision = json.loads(text)["value"]["rev"]
    start = {"base_rev": str(revision), "mode": "workflow"}
    conversation = "external-" + (root / "proj/.tsugumi/project-id").read_text().strip()

    def events():
        page = user.call("EventsRequest", conversation_id=conversation, limit=1000)
        return [e["event"] for e in page.get("events", [])]

    if tool == "run_status":
        text, error = mcp.call("run", start)
        assert not error, text
        arguments = {"run_id": json.loads(text)["value"]["run"]["run_id"], "wait_seconds": 300}
    else:
        arguments = {**start, "wait_seconds": 300}
    previous = {e.get("id") for e in events() if e["kind"] == "toolStarted"}
    waiting = MCPServer(root) if cancellation == "kill" else mcp
    if waiting is not mcp:
        assert not waiting.call("tsugumi_open", {"folder": "proj", "browser": False})[1]
    request_id = waiting.send("tools/call", {"name": tool, "arguments": arguments})
    try:
        if cancellation == "immediate":
            mcp.notify("notifications/cancelled", {"requestId": request_id})
            assert mcp.receive(request_id)["result"]["isError"]
            return
        wait_for_file(root / "mock/web-wait.started", timeout=TIMEOUT)
        started = [e.get("id") for e in poll_events(
            events, "the external call's toolStarted",
            lambda e: e["kind"] == "toolStarted" and e.get("id") not in previous, timeout=60)]
        assert len(started) == 1
        if cancellation == "notification":
            mcp.notify("notifications/cancelled", {"requestId": request_id, "reason": "test Stop"})
            assert mcp.receive(request_id)["result"]["isError"]
        elif cancellation == "stdio_close":
            mcp.close()
        else:
            waiting.p.kill()
            waiting.p.wait(10)
        # No push event is available for an external call ending after disconnect.
        finished = poll_events(events, f"toolFinished of {started[0]}",
                               lambda e: e["kind"] == "toolFinished" and e.get("id") == started[0], timeout=60)
        assert not finished[0]["ok"]
    finally:
        (root / "mock/web-wait.release").write_text("release")
        user.close()


@pytest.mark.parametrize("problem,hint", [("missing", "Check the socket path"),
                                          ("refused", "No service is listening"),
                                          ("denied", "Check client access")])
def test_catalog_explains_unreachable_host(tmp_path, problem, hint):
    import flatbuffers
    from Tsugumi.Host.EnsureOutcome import EnsureOutcome
    from Tsugumi.Host.EnsureReply import EnsureReplyT
    from Tsugumi.Host.HostReady import HostReadyT

    if problem == "denied" and os.getuid() == 0:
        pytest.skip("root can access a mode-000 folder")
    # Report a ready host whose endpoint has since disappeared or become inaccessible.
    with tempfile.TemporaryDirectory(dir=os.environ["TSUGUMI_SOCKET_DIR"]) as folder:
        endpoint = str(Path(folder) / "agent.sock")
        if problem != "missing":
            with socket.socket(socket.AF_UNIX) as sock:
                sock.bind(endpoint)
        ready = HostReadyT()
        ready.unixSocket = endpoint
        reply = EnsureReplyT()
        reply.outcomeType, reply.outcome = EnsureOutcome.HostReady, ready
        builder = flatbuffers.Builder(256)
        builder.FinishSizePrefixed(reply.Pack(builder))
        payload = tmp_path / "ready.bin"
        payload.write_bytes(bytes(builder.Output()))
        host = tmp_path / "hostd"
        host.write_text("#!/bin/sh\nexec /bin/cat " + shlex.quote(str(payload)) + "\n")
        host.chmod(0o700)
        mcp = MCPServer(tmp_path, TSUGUMI_HOSTD=str(host))
        try:
            if problem == "denied":
                os.chmod(folder, 0)
            assert "result" in mcp.request("initialize")
            error = mcp.request("tools/list")["error"]["message"]
            assert endpoint in error and hint in error
        finally:
            os.chmod(folder, 0o700)
            mcp.close()


def test_catalog_finishes_after_stdin_closes(plugin):
    mcp, _ = plugin
    request = mcp.send("tools/list")
    mcp.p.stdin.close()
    assert mcp.receive(request)["result"]["tools"]
    assert mcp.p.wait(timeout=10) == 0


def test_mcp_tool_annotations(plugin):
    mcp, _ = plugin
    tools = mcp.request("tools/list")["result"]["tools"]
    hints = {t["name"]: t["annotations"] for t in tools}
    read = dict(readOnlyHint=True, openWorldHint=False)
    write = dict(readOnlyHint=False, destructiveHint=True, idempotentHint=False, openWorldHint=True)
    assert hints == {
        **dict.fromkeys(("read", "project_inspect", "run_status", "tsugumi_projects", "tsugumi_workers",
                         "agent_decision_list"), read),
        **dict.fromkeys(("run", "project_shell", "tools", "tsugumi_worker_put"), write),
        "edit": write | dict(openWorldHint=False),
        "tsugumi_open": write | dict(destructiveHint=False),
        "tsugumi_close": write | dict(openWorldHint=False, idempotentHint=True),
    }


def test_local_worker_management(plugin):
    from harness import peer_tls

    mcp, root = plugin
    names = {t["name"] for t in mcp.request("tools/list")["result"]["tools"]}
    assert {"tsugumi_workers", "tsugumi_worker_put"} <= names

    def workers():
        text, error = mcp.call("tsugumi_workers", {})
        assert not error, text
        return json.loads(text)

    initial = workers()
    assert initial["host_public_key"].startswith("ed25519:")
    assert initial["workers"] == []
    peer = peer_tls.OldWorker(root / "peer")
    try:
        args = dict(id="compute", name="Compute", endpoint=f"tls://127.0.0.1:{peer.port}",
                    worker_public_key=peer.public_key)
        for invalid in (dict(id="local"), dict(endpoint="unix:/tmp/test"), dict(verify=False)):
            assert mcp.call("tsugumi_worker_put", args | invalid)[1]
        assert workers() == initial
        text, error = mcp.call("tsugumi_worker_put", args)
        assert not error, text
        saved, = json.loads(text)["workers"]
        assert args.items() <= saved.items()
        assert saved["outdated"] and saved["server_id"] == "f" * 64
        assert mcp.call("tsugumi_worker_put", args | dict(name="Renamed"))[1] is False
        updated = workers()
        assert updated["workers"] == [saved | dict(name="Renamed")]
        assert mcp.call("tsugumi_worker_put", args | dict(worker_public_key=initial["host_public_key"]))[1]
        assert workers() == updated
    finally:
        peer.close()


def test_tools_instructions_and_demo_catalog(plugin):
    mcp, root = plugin
    init = mcp.request("initialize", {"protocolVersion": "2025-06-18", "capabilities": {}, "clientInfo": {"name": "test", "version": "0"}})["result"]
    assert isinstance(init["capabilities"]["tools"], dict)
    # Claude Code keeps the first 4096 characters of a server's instructions.
    assert len(init["instructions"]) <= 4096
    tools = mcp.request("tools/list")["result"]["tools"]
    names = [t["name"] for t in tools]
    assert "tsugumi_open" in names
    assert len(names) == len(set(names))
    assert {"project_inspect", "read", "edit", "run", "run_status", "project_shell", "tools", "agent_decision_list"} <= set(names)
    assert not {"agent_access", "agent_access_resolve", "agent_decision_resolve"} & set(names)
    # Outside agents have their own subagents, so delegate is omitted from tools/list.
    assert "delegate" not in names
    # The rest is behind read's paths and the `tools` families.
    assert not {"add_note", "project_edit", "run_record", "run_history", "demo_list", "demo_read", "reference_read"} & set(names)
    assert not any(name.startswith(("guide_", "agent_guide_")) for name in names)
    # The prompt replay must describe the same actions and arguments that
    # an external client sees.
    replay = json.loads((ROOT / "tests/fixtures/agent-tools.json").read_text())
    offered = {t["name"]: {k: t[k] for k in ("name", "description", "inputSchema")}
               for t in tools if not t["name"].startswith(("tsugumi_", "agent_"))}
    assert offered == {t["name"]: t for t in replay}
    assert not {"agent_hello", "agent_tool_call_cancel", "agent_call_id", "agent_show", "agent_close"} & set(names)
    # The list is resent every turn: it names only the Agent operations that
    # read pending decisions. Resolution stays on the human side.
    assert {n for n in names if n.startswith("agent_")} == {
        "agent_decision_list"}
    assert "tsugumi_close" in names
    text, error = mcp.call("project_inspect", {})
    assert error
    write_project(root / "proj")
    text, error = mcp.call("tsugumi_open", {"folder": str(root / "proj"), "browser": False})
    assert not error, text
    # Closing ends the session's hold: nothing else shows the project, so its
    # environment stops, and the project tools need tsugumi_open again.
    text, error = mcp.call("tsugumi_close", {})
    assert not error and "environment stopped" in text, text
    text, error = mcp.call("project_inspect", {})
    assert error and "tsugumi_open" in text, text
    # A failed call keeps the JSON shape of a reply.
    assert json.loads(text)["reply"] == "Failure", text
    text, error = mcp.call("tsugumi_open", {"folder": str(root / "proj"), "browser": False})
    assert not error, text
    text, error = mcp.call("tools", {"family": "runs"})
    assert not error, text
    assert json.loads(text) == json.loads((ROOT / "tests/prompt/inspect_runs.json").read_text())
    # read reaches the bundled demos (demo:) and the host's references.
    text, error = mcp.call("read", {"path": "demo:"})
    assert not error, text
    report = next(demo for demo in json.loads(text) if demo['path'] == 'en/report')
    assert report['name'] and report['description']
    guides = ROOT / "hostd/agent/Shared"
    for source in (guides / "cards.md", guides / "project-files.md", guides / "card-settings.md",
                   guides / "start.md", guides / "helpers-skill.md", *sorted((guides / "research-skills").glob("*.md"))):
        name = source.stem.removesuffix("-skill")
        text, error = mcp.call("read", {"path": f"reference:{name}.md"})
        assert not error and text == source.read_text(), text
    text, error = mcp.call("read", {"path": "reference:en/index.json"})
    assert error and "Unknown bundled reference" in text, text
    for path in ("en/index.json", "en/report/definitions/generate/src/main.py"):
        text, error = mcp.call("read", {"path": "demo:" + path})
        assert not error, text
        expected = (demos_dir() / path).read_text()
        assert (json.loads(text) == json.loads(expected)) if path.endswith(".json") else text == expected
    # Malformed requests are JSON-RPC errors, and the server goes on.
    assert mcp.request("initialize", [1])["error"]["code"] == -32602
    assert mcp.request("ping")["result"] == {}


def test_open_directs_creation_to_a_new_or_empty_folder(plugin):
    mcp, root = plugin
    occupied = root / "occupied"
    occupied.mkdir()
    (occupied / "notes.txt").write_text("keep")
    text, failed = mcp.call("tsugumi_open", {"folder": "occupied", "browser": False})
    assert failed and json.loads(text)["value"]["kind"] == "invalid_project"
    assert "new or empty folder" in json.loads(text)["value"]["diagnostic"]
    destination = root / "empty"
    destination.mkdir()
    (destination / ".DS_Store").touch()
    text, failed = mcp.call("tsugumi_open", {"folder": "empty", "create": True, "browser": False})
    assert not failed, text
    assert (destination / "tsugumi.json").is_file()


def test_concurrent_plugin_and_command_starts_share_one_host(plugin):
    first, root = plugin
    write_project(root / "proj")
    second = MCPServer(root)
    try:
        with ThreadPoolExecutor(max_workers=3) as pool:
            calls = [pool.submit(client.call, "tsugumi_open", {"folder": "proj", "browser": False}) for client in (first, second)]
            command = pool.submit(web, root)
            results = [call.result(timeout=300) for call in calls]
            printed = command.result(timeout=300)
        assert all(not error for _, error in results), results
        assert re.search(r"http://127\.0\.0\.1:\d+/", printed), printed
        hosts = subprocess.check_output(["ps", "-axww", "-o", "command="], text=True)
        assert hosts.count(f"--state-dir {root / 'host-core'} ") == 1
    finally:
        second.close()


def test_file_read_names_the_unknown_argument(plugin):
    mcp, root = plugin
    write_project(root / "proj")
    text, error = mcp.call("tsugumi_open", {"folder": "proj", "browser": False})
    assert not error, text
    text, error = mcp.call("project_file_read", {"path": "definitions/initial/params.nix", "id": "initial"})
    assert error, text
    failure = json.loads(text)["value"]
    assert failure["kind"] == "invalid_request"
    assert failure["diagnostic"] == "Unknown field: id"


def test_external_helper_scope_is_sticky_and_enforced_per_session(plugin):
    mcp, root = plugin
    project = root / "proj"
    write_project(project, {"canvas": {"cards": [{"id": "start"}, {"id": "fit"}, {"id": "other"}],
                                       "connections": [conn("start", "out", "fit", "go")]}})
    write_card(project / "definitions/start", "trigger")
    for card in ("fit", "other"):
        write_card(project / "definitions" / card, inputs=[{"name": "go"}])
    opened = dict(folder="proj", browser=False)
    assert mcp.call("tsugumi_open", {**opened, "scope": {"read_cards": ["fit"]}})[1]
    scope = dict(read_cards=["fit"], write_cards=["fit"], run_cards=["fit"])
    text, error = mcp.call("tsugumi_open", {**opened, "scope": scope})
    assert not error, text
    offered = {tool["name"] for tool in mcp.request("tools/list")["result"]["tools"]}
    assert {"read", "edit", "tools", "run", "run_status", "tsugumi_close"} <= offered
    assert offered.isdisjoint({"project_shell", "agent_decision_list", "tsugumi_open",
                               "tsugumi_projects", "tsugumi_workers", "tsugumi_worker_put"})
    actions, error = mcp.call("tools", {"family": "project"})
    assert not error and "copy" not in {item["action"] for item in json.loads(actions)}
    text, error = mcp.call("project_inspect", {})
    assert not error and "fit" in text and "other" not in text, text
    rev = json.loads(text)["value"]["rev"]
    for family in ("runs", "sdk"):
        text, error = mcp.call("tools", {"family": family})
        assert not error, text
        schemas = {item["action"]: item["input_schema"] for item in json.loads(text)}
        if family == "runs":
            assert set(schemas["probe"]["required"]) == {"base_rev", "card", "run_id", "script"}
            assert schemas["probe"]["properties"]["pkgs"]["items"]["type"] == "string"
        else:
            assert "prefetch" not in schemas
    for card in ("start", "fit"):
        text, error = mcp.call("read", {"path": f"definitions/{card}/README.md"})
        assert not error, text
    for name, args in [
            ("tsugumi_open", opened), ("tsugumi_projects", {}), ("tsugumi_workers", {}),
            ("agent_decision_list", {}), ("project_shell", {"command": "true"}),
            ("tools", {"family": "project", "action": "copy", "arguments": {}}),
            ("read", {"path": "definitions/other/README.md"}),
            ("edit", dict(path="definitions/start/README.md", old_string="start", new_string="wrong")),
            ("run", dict(base_rev=rev, mode="experiment", card="other")),
            ("tools", dict(family="runs", action="probe", arguments=dict(
                base_rev=rev, card="other", run_id="b8f65325-3c3c-4415-bd77-0bea910f4b27", script="echo denied"))),
            ("tools", dict(family="sdk", action="prefetch", arguments=dict(
                worker="local", urls=["https://example.org/file"])))]:
        text, error = mcp.call(name, args)
        assert error, (name, text)
    text, error = mcp.call("edit", dict(path="definitions/fit/README.md", old_string="title: fit",
                                        new_string="title: Assigned"))
    assert not error, text
    assert "Assigned" in (project / "definitions/fit/README.md").read_text()
    assert not mcp.call("tsugumi_close", {})[1]
    assert mcp.call("tsugumi_open", opened)[1]


def test_prefetch_needs_a_decision_and_exports_only_pins(tmp_path):
    root = tmp_path
    write_project(root / "proj", {"canvas": {"cards": [{"id": "fit"}], "connections": []}})
    write_card(root / "proj/definitions/fit")
    # Exercise the real CLI boundary without public network access.
    pin = "sha256-" + "A" * 43 + "="
    binary = root / "nix"
    calls = root / "downloads"
    binary.write_text("#!/bin/sh\n" + "echo \"$@\" >> " + shlex.quote(str(calls)) +
                      "\nprintf '%s\\n' '" + json.dumps({"hash": pin}) + "'\n")
    binary.chmod(0o700)
    wrapper = root / "prefetch-core"
    wrapper.write_text("#!/bin/sh\nexport PATH=" + shlex.quote(str(root)) + ':"$PATH"\nexec ' +
                       shlex.quote(str(TSUGUMID)) + ' "$@"\n')
    wrapper.chmod(0o700)
    from contextlib import contextmanager
    with contextmanager(plugin_at)(root, TSUGUMID=str(wrapper)) as (mcp, _):
        assert not mcp.call("tsugumi_open", {"folder": "proj", "browser": False})[1]
        rev = json.loads(mcp.call("project_inspect", {})[0])["value"]["rev"]
        args = dict(worker="local", urls=["https://example.org/001.fits.gz"], concurrency=2)

        def prefetch(arguments):
            return dict(family="sdk", action="prefetch", arguments=arguments)

        assert mcp.call("tools", prefetch(dict(worker="local", urls=["file:///tmp/missing"])))[1]
        user = UserAgent(root)
        try:
            granted = allow_pending_decision(mcp, "tools", prefetch(args), user)
            assert not calls.exists()
        finally:
            user.close()

        def fetch(**params):
            text, error = mcp.call("tools", prefetch(params))
            assert not error, text
            return json.loads(text)["value"]

        page = fetch(**args)
        poll = dict(worker="local", job_id=page["job_id"])
        deadline = time.monotonic() + TIMEOUT
        while page.get("completed", 0) != 1 and time.monotonic() < deadline:
            time.sleep(0.02)
            page = fetch(**poll)
        assert page["entries"][0].get("hash") == pin, page
        assert "store prefetch-file --json --hash-type sha256 --name 001.fits.gz" in calls.read_text()
        path = "definitions/fit/src/observations.json"
        saved = fetch(**poll, manifest=path, base_rev=rev)
        assert saved["manifest"] == path
        assert json.loads((root / "proj" / path).read_text()) == [
            dict(url=args["urls"][0], name="001.fits.gz", hash=pin)]
        # After completion the same arguments need a fresh decision.
        fresh, error = mcp.call("tools", prefetch(args))
        assert error and json.loads(fresh)["code"] == "decision_required"
        assert json.loads(fresh)["request_id"] != granted
        assert len(calls.read_text().splitlines()) == 1


def test_agent_selects_its_run_mode_independently_of_the_ui(plugin):
    mcp, root = plugin
    project = root / "proj"
    write_project(project, {"canvas": {"cards": [{"id": "start"}], "connections": []}})
    write_card(project / "definitions/start", "trigger")

    def call(tool, **arguments):
        result, error = mcp.call(tool, arguments)
        assert not error, result
        return result

    call("tsugumi_open", folder=str(project), browser=False)
    seen = set()

    def run(mode):
        result = call("run", base_rev=revision, mode=mode, wait_seconds=10)
        status = json.loads(result)["value"]["run"]
        assert status["state"] == "succeeded", status
        run_id = status["run_id"]
        assert UUID(run_id).version == 4 and run_id not in seen
        seen.add(run_id)
        record = json.loads(call("read", path=f"run:{run_id}/start#1"))["value"]["record"]
        assert record["summary"]["run_id"] == run_id
        return status.get("partial_run", False)

    revision = json.loads(call("project_inspect"))["value"]["rev"]
    assert not run("workflow")
    saved = json.loads(call("edit", path="tsugumi.json", old_string='"recordIO": false',
                            new_string='"recordIO": false, "reuseWorkflowOutputs": true'))["value"]
    revision = saved["rev"]
    assert json.loads((project / "tsugumi.json").read_text())["reuseWorkflowOutputs"]
    assert run("experiment")
    assert not run("workflow")

    saved = json.loads(call("edit", path="tsugumi.json", old_string='"reuseWorkflowOutputs": true',
                            new_string='"reuseWorkflowOutputs": false'))["value"]
    revision = saved["rev"]
    assert not run("workflow")
    assert run("experiment")


def test_read_trial_results_from_version_history(plugin):
    from harness.daemon import Daemon
    from harness.fixtures import add_worker
    from harness.scenario import Project, worker_launcher
    from projects import run_and_wait
    from test_versions import notes
    from tsugumi_client import new_id, text
    from Tsugumi.Data.RunState import RunState
    from Tsugumi.RPC.RunRecordCategory import RunRecordCategory

    mcp, root = plugin
    project = root / "project"
    write_project(project)
    with Daemon(project, mocked_builds=True, worker=worker_launcher(root)) as daemon:
        client = daemon.connect()
        graph = Project(project).card("start", {"type": "trigger"})
        graph.connect("start", "out", "prepare", "go").connect("prepare", "out", "fit", "input")

        def trial():
            run_id, status = run_and_wait(client, "start")
            assert status.state == RunState.succeeded
            notes(client, project, text(status.commit), run_ids=[run_id])
            return run_id

        # The same bytes and root type represent different values in the two schemas.
        runs = []
        for field in ("long", "ulong"):
            add_worker(graph, "prepare", root / "prepare", [
                {"op": "output", "port": "out", "type": "string", "value": field},
            ], inputs=[{"name": "go"}], params={"format": field})
            schema = f"table Metrics {{ value:{field}; }} table Outputs {{ out:Metrics; }} root_type Outputs;"
            add_worker(graph, "fit", root / "fit", [
                {"op": "output", "port": "out", "type": "int64", "value": -1},
            ], inputs=[{"name": "input"}], outputs=schema)
            graph.save(client)
            runs.append(trial())
        deleted = trial()
        client.call("RunCategoryDeleteRequest", runId=deleted, category=RunRecordCategory.Values, opId=new_id())

    def call(tool, **arguments):
        result, error = mcp.call(tool, arguments)
        assert not error, result
        return result

    call("tsugumi_open", folder=str(project), browser=False)
    actions = json.loads(call("tools", family="versions"))
    assert "find" not in {a["action"] for a in actions}
    versions = json.loads(call("tools", family="versions", action="graph", arguments={}))["value"]
    latest, earlier = [v for v in versions["commits"] if v.get("runs")]
    assert "prepare" in latest["changed"]
    assert {r["run_id"] for r in latest["runs"]} == {runs[1], deleted}
    assert earlier["runs"][0]["run_id"] == runs[0]
    diff = call("tools", family="versions", action="diff",
                arguments={"commit": latest["id"], "from_commit": earlier["id"]})
    assert "prepare/params.nix" in json.loads(diff)["value"]["text"]

    def record(run_id):
        return json.loads(call("read", path=f"run:{run_id}/fit#1"))["value"]["record"]

    for run_id, expected in zip(runs, (-1, 2**64 - 1), strict=True):
        output, = record(run_id)["outputs"]
        assert output["name"] == "out" and output["value"] == {"value": expected}
        assert "content_hash" not in output
    missing = record(deleted)
    assert missing["summary"]["outputs_sent"] == ["out"]
    assert not missing.get("outputs")


def test_open_runs_core_tools_and_only_the_user_answers_decisions(plugin):
    mcp, root = plugin
    mcp.request("initialize", {"protocolVersion": "2025-06-18", "capabilities": {}, "clientInfo": {"name": "test", "version": "0"}})
    write_project(root / "proj")
    template = root / "proj/templates/entry/start"
    template.mkdir(parents=True)
    trigger = write_card(template, "trigger")
    text, error = mcp.call("tsugumi_open", {"folder": "missing"})
    assert error and "create: true" in text
    assert not (root / "missing").exists()
    text, error = mcp.call("tsugumi_open", {"folder": "proj", "browser": False})
    assert not error, text
    _, _, instructions = text.partition("\n\n")
    prompt = (ROOT / "hostd/agent/Shared/system-prompt.md").read_text()
    assert "## Workflow design principles" in prompt
    assert prompt.strip() in instructions
    # The working rules name the tools that reach the person and the references read reads.
    assert {"agent_decision_list", "tsugumi_close", "read"} <= set(re.findall(r"[a-z_]+", instructions))
    assert "reference:" in instructions
    # The external principal gets the Web UI's origin, never the page key.
    assert "key=" not in text
    user = UserAgent(root)
    try:
        text, error = mcp.call("project_inspect", {})
        assert not error, text
        assert "resolution" not in json.loads(text)["value"]
        # The core edit tool saves the project document.
        document = (root / "proj" / "tsugumi.json").read_text()
        name = re.search(r'"name":\s*"[^"]*"', document).group(0)
        text, error = mcp.call("edit", {"path": "tsugumi.json", "old_string": name,
                                        "new_string": '"name": "renamed by Claude Code"'})
        assert not error, text
        assert json.loads((root / "proj" / "tsugumi.json").read_text())["name"] == "renamed by Claude Code"

        text, error = mcp.call("tools", {"family": "templates", "action": "list", "arguments": {}})
        assert not error, text
        assert json.loads(text)["value"]["entries"] == [{"name": "entry", "store": "project"}]
        text, error = mcp.call("tools", {
            "family": "templates", "action": "copy", "arguments": {"store": "project", "name": "entry"},
        })
        assert not error, text
        assert json.loads(text)["reply"] == "SaveResult"
        assert json.loads((root / "proj/definitions/start/_card.json").read_text()) == trigger

        source = root / "local-template"
        (source / "start").mkdir(parents=True)
        code = write_card(source / "start", grants={"network": True, "gui": False})
        add = {"family": "templates", "action": "add", "arguments": {
            "store": "project", "name": "added-via-mcp", "path": str(source),
        }}
        added = root / "proj/templates/added-via-mcp/start/_card.json"
        # Adding a template is the Agent's act when asked; no decision waits.
        text, error = mcp.call("tools", add)
        assert not error, text
        assert json.loads(text)["reply"] == "SaveResult"
        assert added.is_file()

        guarded_copy = {"family": "templates", "action": "copy", "arguments": {
            "store": "project", "name": "added-via-mcp",
        }}
        copied = root / "proj/definitions/start_2/_card.json"
        allow_pending_decision(mcp, "tools", guarded_copy, user)
        assert not copied.exists()
        text, error = mcp.call("tools", guarded_copy)
        assert not error, text
        assert json.loads(text)["reply"] == "SaveResult"
        assert json.loads(copied.read_text()) == code
    finally:
        user.close()
    # A second open reuses the host and repeats no rules; create: true makes a new project.
    text, error = mcp.call("tsugumi_open", {"folder": str(root / "proj"), "browser": False})
    assert not error and instructions not in text
    text, error = mcp.call("tsugumi_open", {"folder": "fresh", "create": True, "browser": False})
    assert not error, text
    assert (root / "fresh" / "tsugumi.json").exists()


def test_reconnect_restores_project_without_raising_its_window(plugin):
    from contextlib import closing
    mcp, root = plugin
    write_project(root / "a", {"canvas": {"cards": [{"id": "start"}], "connections": []}})
    write_card(root / "a/definitions/start", "trigger")
    write_project(root / "b")
    text, error = mcp.call("tsugumi_open", {"folder": "a", "browser": False})
    assert not error, text

    # Keep the MCP client alive across a restart of its isolated host.
    _stop_matching_processes(f" --state-dir {root / 'host-core'} ",
                             f" --unix {_socket_directories[root].name}/")
    with closing(page(root)) as canvas:
        canvas.call("HostPageRequest", project=str((root / "a").resolve()))
        text, error = mcp.call("edit", {"path": "definitions/start/README.md",
                                        "old_string": "title: start", "new_string": "title: Begin"})
        assert not error, text
        revision = json.loads(text)["value"]["rev"]
        text, error = mcp.call("run", {"base_rev": revision, "mode": "workflow", "wait_seconds": 10})
        assert not error, text
        assert json.loads(text)["value"]["run"]["state"] == "succeeded"

        # The first PageShow must be the subsequent explicit open. A raise
        # during reconnect would already have queued a PageShow for a.
        canvas.call("HostPageRequest")
        text, error = mcp.call("tsugumi_open", {"folder": "b", "browser": False})
        assert not error, text
        assert told(canvas) == str((root / "b").resolve())


def test_open_shows_the_project_without_taking_another_tab_away(plugin):
    """Each page has its own project: Claude Code's goes to a page that has it
    or one on Home, never over the project of another page."""
    from contextlib import closing
    mcp, root = plugin
    for name in ("a", "b", "c"):
        write_project(root / name)
    a, b, c = (str((root / n).resolve()) for n in ("a", "b", "c"))
    text, error = mcp.call("tsugumi_open", {"folder": "a", "browser": False})
    assert not error, text
    with closing(page(root)) as on_a, closing(page(root)) as home:
        on_a.call("HostPageRequest", project=a)
        home.call("HostPageRequest")
        # The project of a page: it stays where it is, and that page comes forward.
        text, error = mcp.call("tsugumi_open", {"folder": "a", "browser": False})
        assert not error and "page shows it now" in text, text
        # A page URL opens nothing without its key: the text names the app and `tsugumi web` instead.
        assert "http" not in text and f"`tsugumi web {a}`" in text, text
        assert told(on_a) == a
        # Background tools must leave Home available for the next explicit open.
        inspected = subprocess.run([str(CLI), "tool", "project_inspect", "{}", "--project", c],
                                   env=isolated_environment(root), text=True, capture_output=True, timeout=30)
        assert inspected.returncode == 0, inspected.stderr
        # Another project: the page on Home takes it.
        text, error = mcp.call("tsugumi_open", {"folder": "b", "browser": False})
        assert not error and "page shows it now" in text, text
        assert told(home) == b
        # No page free: nobody loses a project.
        text, error = mcp.call("tsugumi_open", {"folder": "c", "browser": False})
        assert not error and "No Tsugumi window or page shows it" in text, text
        assert "without browser: false" not in text
        # A page back on Home is free again.
        on_a.call("HostPageRequest")
        text, error = mcp.call("tsugumi_open", {"folder": "c", "browser": False})
        assert not error, text
        assert told(on_a) == c


def test_cli_calls_published_tools_as_the_external_principal(tmp_path):
    """CLI and MCP share tool names and JSON, including family actions."""
    for card in ("a", "b"):
        write_card(tmp_path / "proj/definitions" / card, "draft")
    write_project(tmp_path / "proj", {"canvas": {
        "cards": [{"id": "a"}, {"id": "b"}],
        "connections": [{"from": {"card": "a"}, "to": {"card": "b"}}]}})
    env = isolated_environment(tmp_path)

    def tsugumi(*arguments, cwd=tmp_path / "proj", stdin=None):
        return subprocess.run([str(CLI), *arguments], input=stdin, capture_output=True,
                              text=True, env=env, cwd=cwd, timeout=60)

    def action(family, name, **args):
        payload = json.dumps({"family": family, "action": name, "arguments": args})
        return tsugumi("tool", "tools", "-", "--project", str(tmp_path / "proj"), cwd=tmp_path, stdin=payload)

    try:
        listed = tsugumi("tool", "--help", cwd=tmp_path)
        assert listed.returncode == 0, listed.stderr
        names = set(re.findall(r"^  (\w+) - ", listed.stdout, re.M))
        assert {"project_inspect", "tools", "agent_decision_list"} <= names
        assert {n for n in names if n.startswith("agent_")} == {
            "agent_decision_list"}
        decisions = tsugumi("tool", "agent_decision_list", "{}", cwd=tmp_path)
        # The external caller can only inspect decisions for its own conversation.
        assert decisions.returncode == 1
        assert json.loads(decisions.stdout)["value"]["kind"] == "permission_denied"
        schema = tsugumi("tool", "run", "--help", cwd=tmp_path)
        assert schema.returncode == 0, schema.stderr
        assert json.loads(schema.stdout)["properties"]["propagate"]["type"] == "boolean"
        for old in (("call", "DecisionResolveRequest", "{}"), ("run", "--mode", "workflow"),
                    ("project", "inspect"), ("runs", "history"), ("lock", "update"), ("agent", "decision", "list")):
            assert tsugumi(*old).returncode == 64
        for name in ("delegate", "agent_configure", "agent_decision_resolve", "ShowRequest", "run_history"):
            assert name not in names
            assert tsugumi("tool", name, "{}").returncode != 0
        for invalid in ("[]", "null", "bad json", "{} trailing"):
            assert tsugumi("tool", "project_inspect", invalid).returncode != 0
        assert tsugumi("tool", "project_inspect", "--json", "{}").returncode == 64
        inspected = tsugumi("tool", "project_inspect", "{}")
        assert inspected.returncode == 0, inspected.stdout
        assert json.loads(inspected.stdout)["reply"] == "ProjectSnapshot"
        status = tsugumi("tool", "run_status", "{}")
        assert status.returncode == 0, status.stdout
        assert json.loads(status.stdout)["reply"] == "RunStatus"
        actions = tsugumi("tool", "tools", '{"family":"runs"}')
        assert actions.returncode == 0, actions.stderr
        assert {"cancel", "plan"} <= {item["action"] for item in json.loads(actions.stdout)}
        rev = json.loads(inspected.stdout)["value"]["rev"]
        versions = action("versions", "graph")
        assert versions.returncode == 0, versions.stdout
        before = json.loads(versions.stdout)["value"]["head"]
        deleted = action("project", "delete_cards", base_rev=str(rev), cards=["a"])
        assert deleted.returncode == 0, deleted.stdout
        assert not (tmp_path / "proj/definitions/a").exists()
        document = json.loads((tmp_path / "proj/tsugumi.json").read_text())
        assert document["canvas"]["cards"] == [{"id": "b"}]
        assert document["canvas"]["connections"] == []
        stale = action("project", "delete_cards", base_rev=str(rev), cards=["b"])
        assert stale.returncode == 1 and "revision_conflict" in stale.stdout, stale.stdout
        # The default .git exclusion hides repository files; the Agent can
        # still restore a known version over the remote tool interface.
        current = json.loads(tsugumi("tool", "project_inspect", "{}").stdout)["value"]["rev"]
        restored = action("versions", "checkout", commit=before[:7], base_rev=str(current))
        assert restored.returncode == 0, restored.stdout
        assert (tmp_path / "proj/definitions/a/_card.json").is_file()
        assert json.loads((tmp_path / "proj/tsugumi.json").read_text())["agentExclude"] == [".git", ".DS_Store"]
    finally:
        stop_resident_services(tmp_path)


def test_cli_and_mcp_only_propagate_a_card_start_on_explicit_true(tmp_path):
    from harness.daemon import Daemon, WORKERD, write_project as create_project
    from harness.fixtures import add_worker
    from harness.scenario import Project, worker_launcher
    from projects import run_and_wait
    from Tsugumi.Data.RunState import RunState

    project = tmp_path / "proj"
    create_project(project)
    worker = worker_launcher(tmp_path)
    (tmp_path / "tsugumi-workerd").symlink_to(WORKERD)
    graph = Project(project).card("start", {"type": "trigger"})
    add_worker(graph, "fit", tmp_path / "fit", [
        {"op": "output", "type": "string", "value": "ok", "port": "out"}
    ], inputs=[{"name": "go"}])
    graph.card("after", {"type": "collect", "recordIO": "off"})
    graph.connect("start", "out", "fit", "go").connect("fit", "out", "after", "in")
    with Daemon(project, mocked_builds=True, worker=worker) as daemon:
        client = daemon.connect()
        graph.save(client)
        seed, status = run_and_wait(client, "start")
        assert status.state == RunState.succeeded

    settings = dict(TSUGUMID=mock_core(tmp_path), TSUGUMI_WORKER=str(worker))
    env = isolated_environment(tmp_path, **settings)

    def cli(tool, args):
        result = subprocess.run([str(CLI), "tool", tool, json.dumps(args)], cwd=project, env=env,
                                capture_output=True, text=True, timeout=30)
        assert result.returncode in (0, 1), result.stderr
        return result.stdout, result.returncode != 0

    with contextmanager(plugin_at)(tmp_path, **settings) as (mcp, _):
        def value(tool, **args):
            text, error = mcp.call(tool, args)
            assert not error, text
            return json.loads(text)["value"]

        opened, error = mcp.call("tsugumi_open", {"folder": str(project), "browser": False})
        assert not error, opened
        start = dict(base_rev=str(value("project_inspect")["rev"]), mode="experiment",
                     card="fit", from_run=str(seed), wait_seconds=8)
        plan = value("tools", family="runs", action="plan", arguments=dict(card="fit", from_run=seed))
        assert plan["input_run"] == seed and plan["input_invocation"] == "1"
        assert plan["targets"] == [{"segments": ["fit"]}]
        page = value("tools", family="runs", action="invocations",
                     arguments={"card": {"segments": ["fit"]}, "run_id": seed})
        assert page["records"][0]["read_path"] == f"run:{seed}/fit#1"
        missing, error = mcp.call("tools", dict(family="runs", action="plan", arguments=dict(
            card="fit", from_run=seed, invocation="999")))
        assert error and "input_missing" in missing, missing
        accepted = [str(seed)]
        for call in (cli, mcp.call):
            for flag in (None, 0, 1, "false", "true", "off", ""):
                text, error = call("run", dict(start, propagate=flag))
                assert error and "propagate" in text, (flag, text)
            for option in ({}, {"propagate": False}, {"propagate": True}):
                text, error = call("run", {**start, **option})
                assert not error, text
                result = json.loads(text)
                run = result["value"]["run"]
                assert run["state"] == "succeeded", run
                fit = next(row for row in result["finished_cards"] if row["card"]["segments"] == ["fit"])
                assert fit["read_path"] == f'run:{run["run_id"]}/fit#1'
                assert value("read", path=fit["read_path"])["record"]["summary"]["run_id"] == run["run_id"]
                accepted.append(run["run_id"])
                page = value("tools", family="runs", action="latest", arguments={"run_id": run["run_id"]})
                cards = [item["card"]["segments"] for item in page["records"]]
                assert ["fit"] in cards
                assert (["after"] in cards) == option.get("propagate", False), (option, cards)
        history = value("tools", family="runs", action="history", arguments={})
        assert [row["status"]["run_id"] for row in history["runs"]] == accepted[::-1]
        assert [row["read_path"] for row in history["runs"]] == [f"run:{r}" for r in accepted[::-1]]


def test_cli_pages_run_history_before_diagnostics_expand_to_json(tmp_path):
    from harness.daemon import Daemon
    from harness.fixtures import worker_project
    from harness.scenario import run, wait_run, worker_launcher
    from tsugumi_client import text
    from Tsugumi.Data.RunState import RunState

    project = tmp_path / "project"
    write_project(project)
    # Eight diagnostics fit in a project RPC frame. Escaping their quotes in
    # the Agent tool's JSON text would exceed the CLI connection's frame limit.
    diagnostic = '"' * 1_120_000
    run_ids = []
    with Daemon(project, mocked_builds=True, worker=worker_launcher(tmp_path)) as daemon:
        client = daemon.connect()
        worker_project(client, project, tmp_path, [{"op": "failure", "message": diagnostic}])
        for _ in range(9):
            run_id = run(client)
            status = wait_run(client, run_id)
            assert status.state == RunState.failed
            assert diagnostic in text(status.failure.diagnostic)
            run_ids.append(run_id)

    env = isolated_environment(tmp_path)

    def page(cursor=None):
        request = {"family": "runs", "action": "history", "arguments": {"cursor": cursor} if cursor else {}}
        result = subprocess.run([str(CLI), "tool", "tools", json.dumps(request), "--project", str(project)],
                                capture_output=True, text=True, env=env, timeout=60)
        assert result.returncode == 0, result.stderr
        assert len(result.stdout) < 16_384
        return json.loads(result.stdout)["value"]

    try:
        first = page()
        assert len(first["runs"]) == 8
        second = page(first["next_cursor"])
        assert [row["status"]["run_id"] for row in first["runs"] + second["runs"]] == run_ids[::-1]
        assert not second.get("next_cursor")
    finally:
        stop_resident_services(tmp_path)
