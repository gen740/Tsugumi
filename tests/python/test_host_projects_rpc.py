"""Host-side project lifecycle through the binary Host contract."""
from __future__ import annotations

import fcntl
import hashlib
import importlib
import io
import re
import socket
import sqlite3
import struct
import sys
import json
import os
import subprocess
import tempfile
from contextlib import contextmanager
from pathlib import Path

from harness.control import (lock_owner_bytes, host_ready_bytes, read_ensure_reply, read_host_ready,
                             read_lock_owner)
from harness.file_events import TIMEOUT, process_file

import pytest

from conftest import BUILD, CLI, EMPTY_PROJECT, TSUGUMID, write_card, write_project

HOST = Path(os.environ.get("TSUGUMI_HOSTD", BUILD / "hostd/tsugumi-hostd"))
BINDINGS = Path(os.environ.get("TSUGUMI_PY_BINDINGS", BUILD / "generated/python"))
sys.path.insert(0, str(BINDINGS))
pytestmark = pytest.mark.skipif(not HOST.exists() or not (BINDINGS / "Tsugumi/Host").exists(),
                                reason="needs built hostd and generated Host bindings")


@contextmanager
def running_host(args, publication, log_path):
    with log_path.open("w") as log:
        proc = subprocess.Popen([str(HOST), *args], stdout=subprocess.DEVNULL, stderr=log)
    try:
        assert process_file(proc, publication, timeout=TIMEOUT) is not None, "hostd did not publish startup state"
        yield proc
    finally:
        if proc.poll() is None:
            proc.terminate()
            try:
                proc.wait(timeout=10)
            except subprocess.TimeoutExpired:
                proc.kill()
                proc.wait(timeout=10)
                raise


def test_ensure_reports_the_live_holder_when_readiness_is_missing(tmp_path):
    state = tmp_path / "state"
    ready = state / "host.ready"
    with tempfile.TemporaryDirectory(prefix="tsugumi-host-") as short:
        args = ["--state-dir", str(state), "--unix", short + "/s",
                "--socket-dir", short + "/b", "--no-websocket"]
        with running_host([*args, "--application-name", "Tsugumi Dev"], ready, tmp_path / "holder.log") as holder:
            reopened = subprocess.run([str(HOST), "--ensure", *args], stdout=subprocess.DEVNULL,
                                      stderr=subprocess.PIPE, timeout=10)
            assert reopened.returncode == 0
            ready.unlink()
            blocked = subprocess.run([str(HOST), "--ensure", *args], capture_output=True, timeout=10)
            assert blocked.returncode == 1
            kind, error = read_ensure_reply(io.BytesIO(blocked.stdout))
            assert kind == "locked"
            assert error["lock_holder"] == {"pid": holder.pid, "application": "Tsugumi Dev"}
            assert "Quit it and retry" in error["message"]
            assert holder.poll() is None
        # A copied or stale record can even name a live PID. Without the
        # record's OS lock it does not identify whoever holds host.lock.
        (state / "host.lock-owner").write_bytes(lock_owner_bytes(os.getpid(), "Stale", socket.gethostname()))
        with (state / "host.lock").open("r+") as lock:
            fcntl.flock(lock, fcntl.LOCK_EX)
            blocked = subprocess.run([str(HOST), "--ensure", *args], capture_output=True, timeout=10)
            assert blocked.returncode == 1
            kind, error = read_ensure_reply(io.BytesIO(blocked.stdout))
            assert kind == "locked"
            assert "lock_holder" not in error
            assert "Stale" not in error["message"]
        with running_host(args, ready, tmp_path / "restarted.log"):
            assert ready.exists()
        assert not ready.exists()


def test_ensure_waits_for_a_stopping_host_and_starts_the_next(tmp_path):
    # Quit and reopen: the released host stops and waits for the guest's
    # poweroff while the reopened app starts a host. That start waits for the
    # stopping host to exit and then becomes the next host; it does not report
    # the state folder as held by the host that is stopping.
    state = tmp_path / "state"
    ready = state / "host.ready"
    support = tmp_path / "support"
    support.mkdir()
    with tempfile.TemporaryDirectory(prefix="tsugumi-host-") as short:
        # The VM helper's socket (vm_process.cc): this test holds the guest's
        # poweroff by not answering the stopping host's Shutdown request.
        name = "v-" + hashlib.sha256(str(support.resolve()).encode()).hexdigest()[:24] + ".sock"
        helper = socket.socket(socket.AF_UNIX)
        helper.bind(str(Path(short) / name))
        helper.listen()
        env = dict(os.environ, TSUGUMI_SOCKET_DIR=short)
        args = ["--state-dir", str(state), "--unix", short + "/s", "--socket-dir", short + "/b",
                "--no-websocket", "--vmhost", "/usr/bin/false", "--vm-support", str(support),
                "--vm-image", str(tmp_path / "image")]
        with (tmp_path / "old.log").open("w") as log:
            old = subprocess.Popen([str(HOST), *args], env=env, stdout=subprocess.DEVNULL, stderr=log)
        ensure = None
        try:
            assert process_file(old, ready, timeout=TIMEOUT) is not None, (tmp_path / "old.log").read_text()
            old.terminate()
            helper.settimeout(TIMEOUT)
            stopping, _ = helper.accept()
            with stopping:
                assert not ready.exists()
                with (tmp_path / "new.log").open("w") as log:
                    ensure = subprocess.Popen([str(HOST), "--ensure", *args], env=env,
                                              stdout=subprocess.PIPE, stderr=log)
                with pytest.raises(subprocess.TimeoutExpired):
                    ensure.wait(timeout=2)
                assert old.poll() is None
            # The guest has powered off: the old host exits, the waiting start publishes.
            assert old.wait(timeout=TIMEOUT) == 0
            kind, published = read_ensure_reply(ensure.stdout)
            assert kind == "ready", published
            assert published["pid"] == ensure.pid
            assert published == read_host_ready(ready)
        finally:
            helper.close()
            for proc in (old, ensure):
                if proc and proc.poll() is None:
                    proc.terminate()
                    proc.wait(timeout=TIMEOUT)


def test_ensure_takes_over_a_publication_left_without_a_lock_owner(tmp_path):
    # An unclean shutdown leaves the files of a host that no longer runs. The
    # recorded PID can even be live (reused after a reboot): only the OS locks
    # on host.lock and its owner record say whether a host holds the folder.
    state = tmp_path / "state"
    state.mkdir(mode=0o700)
    ready = state / "host.ready"
    ready.write_bytes(host_ready_bytes(pid=os.getpid(), unix_socket=str(tmp_path / "gone"),
                                       host_socket=str(tmp_path / "gone"), user_token="stale"))
    (state / "host.starting").write_text("")
    (state / "host.lock").write_text("")
    (state / "host.lock-owner").write_bytes(lock_owner_bytes(os.getpid(), "Tsugumi Dev", socket.gethostname()))
    with tempfile.TemporaryDirectory(prefix="tsugumi-host-") as short:
        args = ["--ensure", "--state-dir", str(state), "--unix", short + "/s",
                "--socket-dir", short + "/b", "--no-websocket"]
        with (tmp_path / "host.log").open("w") as log:
            proc = subprocess.Popen([str(HOST), *args], stdout=subprocess.PIPE, stderr=log)
        try:
            kind, published = read_ensure_reply(proc.stdout)
            assert kind == "ready"
            assert published["pid"] == proc.pid
            assert published["user_token"] != "stale"
            assert published == read_host_ready(ready)
            owner = read_lock_owner(state / "host.lock-owner")
            assert owner == {"pid": proc.pid, "application": "tsugumi-hostd", "hostname": socket.gethostname()}
            assert proc.poll() is None
        finally:
            proc.terminate()
            proc.wait(timeout=10)
    assert not ready.exists()


def test_old_host_exit_preserves_replacement_publication_and_sockets(tmp_path):
    state = tmp_path / "state"
    publication = state / "host.ready"

    def identity(path):
        st = path.stat()
        return st.st_dev, st.st_ino

    with tempfile.TemporaryDirectory(prefix="tsugumi-host-") as short:
        args = ["--state-dir", str(state), "--unix", short + "/s",
                "--socket-dir", short + "/b", "--no-websocket"]
        moved = tmp_path / "moved"
        with running_host(args, publication, tmp_path / "original.log") as original:
            state.rename(moved)
            with running_host(args, publication, tmp_path / "replacement.log") as replacement:
                paths = [publication, Path(short) / "s", Path(short) / "s.host",
                         Path(short) / "b/s", Path(short) / "b/s.c"]
                before = [identity(path) for path in paths]
                original.terminate()
                assert original.wait(timeout=10) == 0
                assert replacement.poll() is None
                assert [identity(path) for path in paths] == before
                for path in paths[1:]:
                    # The replacement listeners still accept connections.
                    with socket.socket(socket.AF_UNIX) as peer:
                        peer.settimeout(3)
                        peer.connect(str(path))
            assert not publication.exists()


@pytest.fixture
def host(tmp_path, request):
    demos = tmp_path / "demos"
    source = demos / "ja/sample"
    source.mkdir(parents=True)
    write_project(source, {"name": "Sample"})
    (source / ".tsugumi").mkdir()
    (source / ".tsugumi/history").write_text("private")
    (demos / "ja/index.json").write_text(json.dumps({"demos": [
        {"id": "sample", "title": "Sample", "path": "sample", "field": ""}]}))
    with tempfile.TemporaryDirectory(prefix="tsugumi-host-") as short:
        state = tmp_path / "state"
        if schema := getattr(request, "param", None):
            state.mkdir(mode=0o700)
            database, ddl = schema
            with sqlite3.connect(state / database) as db:
                db.executescript(ddl)
        with (tmp_path / "host.log").open("w") as log:
            proc = subprocess.Popen([str(HOST), "--state-dir", str(state), "--unix", short + "/s",
                                     "--socket-dir", short + "/b", "--run-scratch-root", str(tmp_path.resolve() / "scratch"),
                                     "--tsugumid", str(TSUGUMID),
                                     "--demos-dir", str(demos), "--no-websocket"], stdout=log, stderr=log)
        try:
            published = process_file(proc, state / "host.ready", timeout=TIMEOUT)
            assert published is not None, (tmp_path / "host.log").read_text()
            ready = read_host_ready(published)

            import flatbuffers
            from Tsugumi.Host.Message import Message, MessageT
            from Tsugumi.Host.Request import RequestT
            from Tsugumi.Host.RequestPayload import RequestPayload
            from Tsugumi.Host.ReplyPayload import ReplyPayload
            from Tsugumi.Host.Payload import Payload

            def read_exact(peer, count):
                data = b""
                while len(data) < count:
                    part = peer.recv(count - len(data))
                    assert part, "Host connection closed"
                    data += part
                return data

            def exchange(peer, i, method, fields):
                ns = "Service" if method in ("HelloRequest", "SavedStateRequest") else "Host"
                table = getattr(importlib.import_module(f"Tsugumi.{ns}.{method}"), method + "T")()
                for key, value in fields.items():
                    setattr(table, re.sub(r"_([a-z])", lambda m: m[1].upper(), key), value)
                request = RequestT(valueType=getattr(RequestPayload, method), value=table)
                envelope = MessageT(requestId=i, payloadType=Payload.Request, payload=request)
                builder = flatbuffers.Builder()
                builder.Finish(envelope.Pack(builder), file_identifier=b"TSH0")
                data = builder.Output()
                peer.sendall(struct.pack("<I", len(data)) + data)
                while True:
                    size, = struct.unpack("<I", read_exact(peer, 4))
                    assert 0 < size <= 16 << 20
                    data = read_exact(peer, size)
                    assert Message.MessageBufferHasIdentifier(data, 0)
                    reply = MessageT.InitFromPackedBuf(data)
                    if reply.requestId == 0 and reply.payloadType == Payload.Event:
                        continue
                    assert reply.requestId == i and reply.payloadType == Payload.Reply
                    return reply.payload

            def view(value):
                if isinstance(value, bytes): return value.decode()
                if isinstance(value, list): return [view(item) for item in value]
                if not hasattr(value, "__dict__"): return value
                names = {"openedAt": "openedAt"}
                return {names.get(k, k): view(v) for k, v in vars(value).items() if v is not None}

            def call(method, fields=None, *, external=False):
                with socket.socket(socket.AF_UNIX) as peer:
                    peer.settimeout(10)
                    peer.connect(ready["host_socket"])
                    hello = exchange(peer, 1, "HelloRequest", {"token": ready["external_token" if external else "user_token"]})
                    if hello.valueType == ReplyPayload.Failure: return {"code": hello.value.code}
                    assert hello.valueType == ReplyPayload.HelloResult
                    reply = exchange(peer, 2, method, fields or {})
                    if reply.valueType == ReplyPayload.Failure: return {"code": reply.value.code}
                    value = view(reply.value)
                    # An empty vector is absent from the unpacked reply.
                    lists = {"HostRecentListRequest": "projects", "HostDemoListRequest": "demos", "ModelsListRequest": "models"}
                    return value.get(lists[method], []) if method in lists else value

            yield call, source, state
        finally:
            proc.terminate()
            assert proc.wait(timeout=10) == 0, (tmp_path / "host.log").read_text()
            for p in source.rglob("*"):
                p.chmod(0o755 if p.is_dir() else 0o644)
            source.chmod(0o755)




@pytest.mark.parametrize("host,database,affected,preserved", [
    (("host.sqlite", """
        CREATE TABLE credentials(id TEXT PRIMARY KEY,json TEXT);
        INSERT INTO credentials VALUES('id','fixture-private-value');
        CREATE TABLE accounts(profile TEXT,id TEXT,record TEXT NOT NULL,PRIMARY KEY(profile,id));
        CREATE TABLE identifiers(scope TEXT NOT NULL,id TEXT NOT NULL,PRIMARY KEY(scope,id));
        INSERT INTO identifiers VALUES('kept','unchanged');
    """), "host.sqlite", ["accounts", "credentials"], "identifiers"),
    (("execution.sqlite", """
        CREATE TABLE services(id TEXT PRIMARY KEY,json TEXT);
        INSERT INTO services VALUES('id','fixture-private-value');
        CREATE TABLE project_registry(project TEXT PRIMARY KEY,registry TEXT NOT NULL);
        INSERT INTO project_registry VALUES('kept','unchanged');
    """), "execution.sqlite", ["services"], "project_registry"),
], indirect=["host"])
def test_old_state_requires_confirmation_and_preserves_other_tables(host, database, affected, preserved):
    from Tsugumi.Service.FailureCode import FailureCode
    call, _, state = host
    status = {"database": database, "tables": affected}
    assert call("SavedStateRequest") == status
    assert call("SettingsGetRequest", {"profile": "desktop"}) == {"code": FailureCode.stale_state}
    assert call("SavedStateRequest", {"database": database, "discard": [preserved]}) == {"code": FailureCode.conflict}
    assert call("SavedStateRequest", external=True) == {"code": FailureCode.permission_denied}
    if CLI.exists():
        env = dict(os.environ, TSUGUMI_HOST_STATE=str(state))
        args = [str(CLI), "call", "SavedStateRequest"]
        result = subprocess.run(args, env=env, capture_output=True, text=True, check=True, timeout=15)
        assert json.loads(result.stdout) == status
        denied = subprocess.run([*args, json.dumps({"database": database, "discard": affected})],
                                env=env, capture_output=True, text=True, timeout=15)
        assert denied.returncode == 1
        assert json.loads(denied.stdout)["code"] == "permission_denied"
        preview = subprocess.check_output([str(CLI), "state"], env=env, text=True, timeout=15)
        assert f"tsugumi state discard {database} {' '.join(affected)}" in preview
        assert "fixture-private-value" not in preview
    old = affected[-1]
    with sqlite3.connect(state / database) as db:
        assert db.execute(f"SELECT json FROM {old}").fetchone() == ("fixture-private-value",)
    confirmation = {"database": database, "discard": affected}
    if CLI.exists() and database == "execution.sqlite":
        subprocess.run([str(CLI), "state", "discard", database, *affected], env=env,
                       capture_output=True, text=True, check=True, timeout=15)
    else:
        assert call("SavedStateRequest", confirmation) == {}
    assert call("SavedStateRequest") == {}
    assert call("SavedStateRequest", confirmation) == {"code": FailureCode.conflict}
    assert "revision" in call("SettingsGetRequest", {"profile": "desktop"})
    with sqlite3.connect(state / database) as db:
        assert db.execute(f"SELECT * FROM {preserved}").fetchall() == [("kept", "unchanged")]
        for table in affected:
            assert db.execute(f"SELECT count(*) FROM {table}").fetchone() == (0,)


@pytest.mark.parametrize("host", [("host.sqlite", "CREATE TABLE credentials(json TEXT)")], indirect=True)
def test_host_can_quit_while_awaiting_a_reset(host):
    call, _, _ = host
    assert call("SavedStateRequest") == {"database": "host.sqlite", "tables": ["credentials"]}


def test_failure_while_redacting_a_handler_error_still_replies(host):
    from Tsugumi.Service.FailureCode import FailureCode
    call, _, state = host
    # Simulate a second exception after dispatch, during exception translation.
    with sqlite3.connect(state / "host.sqlite") as db:
        db.execute("ALTER TABLE credentials RENAME COLUMN record TO json")
    assert call("HostProjectInfoRequest", {"path": "relative"}) == {"code": FailureCode.internal_error}
    assert "code" not in call("HostActivityRequest")


def test_only_the_person_can_move_old_project_state(host, tmp_path):
    from Tsugumi.Service.FailureCode import FailureCode
    from Tsugumi.Host.EnvironmentAction import EnvironmentAction
    from Tsugumi.Host.EnvironmentPhase import EnvironmentPhase

    call, project, state = host
    database = project / ".tsugumi/runs.sqlite"
    with sqlite3.connect(database) as db:
        db.execute("CREATE TABLE runs(old TEXT)")
    old = database.read_bytes()
    request = {"project": str(project), "action": EnvironmentAction.MoveAsideAndOpen}
    assert call("EnvironmentRequest", request, external=True) == {"code": FailureCode.permission_denied}
    env = dict(os.environ, TSUGUMI_HOST_STATE=str(state))
    def cli(*args):
        return subprocess.run([str(CLI), *args], env=env, capture_output=True, text=True, timeout=30)
    seen = cli("call", "ShowRequest", json.dumps({"path": str(project), "browser": False}))
    assert seen.returncode == 1 and json.loads(seen.stdout)["code"] == "stale_project_state"
    blocked = cli("state", "--project", str(project))
    assert blocked.returncode == 1 and "tsugumi state move-aside" in blocked.stderr
    assert database.read_bytes() == old
    assert not list(database.parent.glob("old-*"))
    recovered = cli("state", "move-aside", "--project", str(project))
    assert recovered.returncode == 0, recovered.stderr
    archive, = database.parent.glob("old-*")
    assert str(archive) in recovered.stdout and "can delete" in recovered.stdout
    assert (archive / database.name).read_bytes() == old
    reopened = call("EnvironmentRequest", {**request, "action": EnvironmentAction.Start})
    assert reopened["phase"] == EnvironmentPhase.Ready
    assert not reopened.get("movedState")


def test_creation_writes_all_project_values(host, tmp_path):
    call, _, _ = host
    defaults = call("HostProjectDefaultsRequest")
    created = Path(call("HostProjectCreateRequest", {
        "parent": str(tmp_path), "name": "Fresh Project",
    })["path"])
    assert json.loads((created / "tsugumi.json").read_text()) == {
        **EMPTY_PROJECT, "name": "Fresh Project", "agentExclude": defaults["agentExclude"],
        "runWorkerLimit": 4096, "maxConcurrency": 4, "reuseWorkflowOutputs": False,
    }


def test_demo_and_duplicate_are_writable_and_drop_run_state(host, tmp_path):
    from Tsugumi.Service.FailureCode import FailureCode
    call, source, _ = host
    for p in source.rglob("*"):
        p.chmod(0o555 if p.is_dir() else 0o444)
    source.chmod(0o555)
    from Tsugumi.Host.Language import Language
    demo = call("HostDemoListRequest", {"type": "code", "language": Language.Ja})[0]
    assert demo["id"] == "sample" and demo["description"] == "" and demo.get("tags", []) == []
    assert "field" not in demo
    assert call("HostDemoListRequest", {"type": "code", "language": 7})["code"] == FailureCode.invalid_language
    assert call("HostDemoCopyRequest", {"parent": str(tmp_path), "id": "missing"})["code"] == FailureCode.demo_not_found
    for method, fields in (
        ("HostDemoCopyRequest", {"id": "sample"}),
        ("HostProjectDuplicateRequest", {"path": str(source), "name": "duplicate"}),
    ):
        copied = Path(call(method, {"parent": str(tmp_path), **fields})["path"])
        assert not (copied / ".tsugumi").exists()
        assert (copied / "tsugumi.json").stat().st_mode & 0o200
        (copied / "tsugumi.json").write_text('{"name":"editable"}')
        (copied / "new-directory").mkdir()
    assert Path(call("HostDemoCopyRequest", {"parent": str(tmp_path), "id": "sample"})["path"]).name == "sample-2"


@pytest.mark.parametrize(("field", "value", "diagnostic"), [
    ("workerCapabilities", [], "workerCapabilities is not allowed on type code"),
    ("maxRuns", 0, "maxRuns must be at least 1"),
])
def test_invalid_card_startup_reports_the_project_relative_path(host, project, field, value, diagnostic):
    from Tsugumi.Host.EnvironmentAction import EnvironmentAction
    from Tsugumi.Host.EnvironmentPhase import EnvironmentPhase
    from Tsugumi.State.StartupErrorKind import StartupErrorKind

    call, _, _ = host
    fields = {"project": str(project), "action": EnvironmentAction.Start}
    path = "definitions/record/_card.json"
    write_project(project, {"canvas": {"cards": [{"id": "record"}], "connections": []}})
    write_card(project / "definitions/record", **{field: value})
    result = call("EnvironmentRequest", fields)
    assert result["phase"] == EnvironmentPhase.Failed, result
    assert result["startupError"]["kind"] == StartupErrorKind.invalid_document
    assert result["startupError"]["path"] == path
    assert result["startupError"]["message"] == f"{path}: {diagnostic}"

    write_card(project / "definitions/record")
    result = call("EnvironmentRequest", fields)
    assert result["phase"] == EnvironmentPhase.Ready, result
    assert "startupError" not in result


def test_a_person_adds_missing_run_settings_and_the_project_opens(host, project, tmp_path):
    """A project that leaves out run settings fails with their names; only the
    person's AddRunSettingsAndOpen writes them, at a new project's values,
    into tsugumi.json while no core runs, and the project then opens."""
    from Tsugumi.Host.EnvironmentAction import EnvironmentAction
    from Tsugumi.Host.EnvironmentPhase import EnvironmentPhase
    from Tsugumi.Service.FailureCode import FailureCode
    from Tsugumi.State.StartupErrorKind import StartupErrorKind

    call, _, _ = host
    document = {**EMPTY_PROJECT}
    del document["runWorkerLimit"], document["nixJobs"]
    (project / "tsugumi.json").write_text(json.dumps(document))
    original = (project / "tsugumi.json").read_bytes()
    start = {"project": str(project), "action": EnvironmentAction.Start}
    add = {"project": str(project), "action": EnvironmentAction.AddRunSettingsAndOpen}

    # Before a start has failed for this reason there is nothing to answer.
    assert call("EnvironmentRequest", add) == {"code": FailureCode.conflict}
    assert (project / "tsugumi.json").read_bytes() == original

    result = call("EnvironmentRequest", start)
    assert result["phase"] == EnvironmentPhase.Failed, result
    error = result["startupError"]
    assert error["kind"] == StartupErrorKind.missing_run_settings
    assert error["path"] == "tsugumi.json"
    assert error["missingRunSettings"] == ["runWorkerLimit", "nixJobs"]
    assert error["message"] == "tsugumi.json: runWorkerLimit, nixJobs are required"
    # A failed start writes nothing.
    assert (project / "tsugumi.json").read_bytes() == original

    result = call("EnvironmentRequest", add)
    assert result["phase"] == EnvironmentPhase.Ready, result
    assert "startupError" not in result
    created = Path(call("HostProjectCreateRequest", {"parent": str(tmp_path), "name": "fresh"})["path"])
    fresh = json.loads((created / "tsugumi.json").read_text())
    written = json.loads((project / "tsugumi.json").read_text())
    assert written == {**document, "runWorkerLimit": fresh["runWorkerLimit"], "nixJobs": fresh["nixJobs"]}
    assert (written["runWorkerLimit"], written["nixJobs"]) == (4096, 0)

    # While the core runs the action is refused and the file is left alone.
    before = (project / "tsugumi.json").read_bytes()
    assert call("EnvironmentRequest", add) == {"code": FailureCode.conflict}
    assert (project / "tsugumi.json").read_bytes() == before
    call("EnvironmentRequest", {"project": str(project), "action": EnvironmentAction.Stop})
