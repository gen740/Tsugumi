"""Black-box admission, scoping and core lifetimes against tsugumi-workerd.

The socket-free C++ suite covers journal races and protocol verification. This
suite runs via tests/ci-remote-worker.sh on Linux, outside the build sandbox.
"""
import concurrent.futures
import fcntl
import hashlib
import http.client
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
import json
import os
from pathlib import Path
import re
import shutil
import signal
import ssl
import socket
import struct
import subprocess
import sys
import threading
import time
from uuid import UUID, uuid4

import pytest
from harness import remote_worker as R
from harness.host import Host, HostFailure
from Tsugumi.RemoteWorker.WorkerReady import WorkerReady
from Tsugumi.RemoteWorker.CachePullSettings import CachePullSettingsT
from Tsugumi.RemoteWorker.CachePushSettings import CachePushSettingsT
from Tsugumi.RemoteWorker.CacheSettings import CacheSettingsT
from Tsugumi.RemoteWorker.CacheTargetKind import CacheTargetKind
from Tsugumi.RemoteWorker.CacheFile import CacheFileT
from Tsugumi.RemoteWorker.CacheMethod import CacheMethod
from Tsugumi.RemoteWorker.DisplayCredit import DisplayCreditT
from Tsugumi.RemoteWorker.JobStatus import JobStatus
from Tsugumi.RemoteWorker.Reply import Reply
from Tsugumi.RemoteWorker.ViewSendRequest import ViewSendRequestT
from harness import peer_tls as TLS
from harness.file_events import TIMEOUT, process_file, wait_for_exit
from Tsugumi.Data.FailureKind import FailureKind
from Tsugumi.Data.LogStream import LogStream
from Tsugumi.Worker.WorkerPort import WorkerPortT
from test_worker_loading import card_package
from Tsugumi.Worker.WorkerCall import WorkerCallT
from Tsugumi.Worker.ViewControlKind import ViewControlKind
from Tsugumi.Worker.ViewEventKind import ViewEventKind
from Tsugumi.Worker.ViewUuid import ViewUuidT
from Tsugumi.Worker.WorkerViewEvent import WorkerViewEventT
from Tsugumi.Worker.WorkerViewReply import WorkerViewReplyT
from Tsugumi.Worker.WorkerMessage import WorkerMessageT
from Tsugumi.Worker.WorkerPayload import WorkerPayload

pytestmark = pytest.mark.skipif(sys.platform != "linux", reason="remote workers require Linux")
ADMIN_PASSWORD = "correct horse battery"


class Worker:
    def __init__(self, root, binary, *, extra=(), env=None, max_jobs=1):
        self.root = root
        self.identity = TLS.identity(root)
        self.scope = "c" * 64
        self.core_life_id = "e" * 64
        self.port = 0
        self.dashboard_port = 0
        self.state = root / "state"
        self.state.mkdir(mode=0o700)
        self.authorized = self.state / "authorized_keys"
        self.authorized.write_text(TLS.public_key(self.identity) + " # test host\n")
        self.authorized.chmod(0o600)
        self.settings_file = self.state / "settings.json"
        self.write_settings(max_jobs=max_jobs)
        self.command = [binary, "--state-dir", str(self.state), *extra]
        self.last_headers = {}
        self.last_certificate = b""
        self.env = env
        self.process = None
        self.cache_pulls = []
        self.cache_push = CachePushSettingsT(kind=CacheTargetKind.NixCopy)
        self.own_signing_key = ""
        try:
            self.start()
            self.initial_password = self.startup_output.partition("Initial administrator password: ")[2].split("\n", 1)[0]
            self.caps = self.call(R.RequestBody.ProbeRequest, R.ProbeRequestT(), scoped=False).body
            self.instance = self.call(R.RequestBody.ProbeRequest, R.ProbeRequestT()).body.instanceId
        except BaseException:
            self.close()
            raise

    def start(self):
        self.log = (self.root / "worker.log").open("ab")
        ready = self.state / "worker.ready"
        ready.unlink(missing_ok=True)
        self.process = subprocess.Popen(self.command, env=self.env, stdout=subprocess.PIPE, stderr=self.log)
        published = process_file(self.process, ready, timeout=TIMEOUT)
        if published is None:
            raise RuntimeError((self.root / "worker.log").read_text())
        # The notice is flushed before readiness. Keep it in memory.
        os.set_blocking(self.process.stdout.fileno(), False)
        self.startup_output = (self.process.stdout.read() or b"").decode()
        ready = WorkerReady.GetRootAs(published.read_bytes())
        first = not self.port
        self.port, self.dashboard_port = ready.Port(), ready.DashboardPort()
        # Reconnect scenarios deliberately keep the same real endpoints, which
        # later starts read from the file.
        if first:
            settings = json.loads(self.settings_file.read_text())
            self.write_settings(**{**settings, "port": self.port, "dashboard_port": self.dashboard_port})

    def write_settings(self, **values):
        settings = {"name": "", "listen_address": "127.0.0.1", "port": self.port,
                    "dashboard_port": self.dashboard_port, "max_jobs": 8, "nix_max_jobs": 0,
                    "nix_cores": 0, "pull_caches": [], **values}
        self.settings_file.write_text(json.dumps(settings, indent=2))
        self.settings_file.chmod(0o600)

    def close(self):
        if self.process:
            if self.process.poll() is None:
                self.process.terminate()
                self.process.wait()
            self.process.stdout.close()
        self.log.close()

    def restart(self):
        self.process.kill()
        self.process.wait()
        self.close()
        self.start()

    def journal(self, job):
        return self.state / "projects" / self.scope / "jobs" / job / "state"

    def wait_state(self, job, *states):
        path = self.journal(job)

        def read():
            try:
                record = R.JournalStateT.InitFromPackedBuf(path.read_bytes())
            except FileNotFoundError:
                return None
            if record.state in states:
                return record
            assert record.state not in (R.JobState.Failed, R.JobState.Cancelled,
                                           R.JobState.Succeeded, R.JobState.Interrupted,
                                           R.JobState.Released), record
            return None

        record = process_file(self.process, path, read, timeout=TIMEOUT)
        assert record is not None, (self.root / "worker.log").read_text()
        return record

    def call(self, kind, body, *, job=None, scoped=True, unix=False, identity=None,
             read_reply=lambda stream: R.read(stream).payload, **routing):
        fields = {}
        if scoped:
            fields.update(projectScope=self.scope, coreLifeId=self.core_life_id)
            if kind != R.RequestBody.ProbeRequest:
                fields["instanceId"] = self.instance
        fields.update(routing)
        if job:
            fields["jobId"] = job
        if kind == R.RequestBody.SubmitRequest:
            body.caches = CacheSettingsT(push=self.cache_push, pull=self.cache_pulls,
                                         ownSigningKey=self.own_signing_key)
        request = R.request(kind, body, **fields)
        peer = socket.socket(socket.AF_UNIX if unix else socket.AF_INET, socket.SOCK_STREAM)
        with peer:
            peer.connect(str(self.state / "worker.sock") if unix else ("127.0.0.1", self.port))
            context = TLS.client_context(identity or self.identity, self.state / "identity.pem")
            with context.wrap_socket(peer, server_hostname=None) as secure:
                secure.sendall(R.frame(request))
                with secure.makefile("rb") as stream:
                    return read_reply(stream)

    def page(self, path, *, body=None, session=None, headers=None):
        """One HTTPS exchange with the dashboard, as a browser on its page sends it."""
        context = ssl.SSLContext(ssl.PROTOCOL_TLS_CLIENT)
        context.check_hostname = False
        context.verify_mode = ssl.CERT_NONE
        with socket.create_connection(("127.0.0.1", self.dashboard_port), timeout=30) as peer:
            with context.wrap_socket(peer) as secure:
                self.last_certificate = secure.getpeercert(binary_form=True)
                data = b"" if body is None else json.dumps(body, separators=(",", ":")).encode()
                method = "GET" if body is None else "POST"
                head = {"Host": f"127.0.0.1:{self.dashboard_port}", "Connection": "close"}
                if body is not None:
                    head.update({"Content-Length": len(data), "Content-Type": "application/json",
                                 "Origin": f"https://127.0.0.1:{self.dashboard_port}"})
                if session:
                    head.update({"Cookie": session["cookie"], "X-Tsugumi-CSRF": session["csrf"]})
                head.update(headers or {})
                request = f"{method} {path} HTTP/1.1\r\n"
                request += "".join(f"{key}: {value}\r\n" for key, value in head.items() if value is not None)
                secure.sendall(request.encode() + b"\r\n" + data)
                with http.client.HTTPResponse(secure) as response:
                    response.begin()
                    self.last_headers = dict(response.getheaders())
                    result = response.read().decode()
                    if response.getheader("Content-Type") == "application/json; charset=utf-8":
                        result = json.loads(result)
                    return response.status, result

    def set_password(self, password=ADMIN_PASSWORD):
        subprocess.run([self.command[0], "admin-password", "--state-dir", str(self.state)],
                       input=password + "\n", text=True, check=True, capture_output=True)

    def login(self, password=None):
        """An administrator session: the cookie and the page's CSRF token."""
        if password is None:
            password = self.initial_password
        status, reply = self.page("/api/login", body={"password": password})
        assert status == 200, reply
        cookie = self.last_headers["Set-Cookie"].split(";")[0]
        status, state = self.page("/api/state", session={"cookie": cookie, "csrf": ""})
        assert status == 200 and state["role"] == "admin"
        return {"cookie": cookie, "csrf": state["csrf"]}

    def admin(self, path, body, session=None):
        return self.page(path, body=body, session=session or self.login())

    def upload(self, job, data):
        digest = hashlib.sha256(data).hexdigest()
        self.put_chunk(job, digest, len(data), 0, data)
        return digest

    def put_chunk(self, job, digest, total, offset, data):
        chunk = R.put_blob_chunk(digest, total, offset, data)
        response = self.call(R.RequestBody.PutBlobRequest, chunk, job=job)
        assert response.bodyType == R.ReplyBody.Ack, vars(response.body)

    def spec(self, digest):
        return R.pack(R.JobSpecT(
            system=self.caps.nativeSystem,
            derivation="/nix/store/00000000000000000000000000000000-test.drv",
            output="/nix/store/00000000000000000000000000000000-test", invocationSha256=digest,
            inputBlobs=[digest], logLimitBytes=8 << 20,
        ))


@pytest.fixture
def worker(tmp_path):
    binary = os.environ.get("TSUGUMI_REMOTE_TEST_DAEMON")
    if not binary:
        pytest.skip("set TSUGUMI_REMOTE_TEST_DAEMON to the packaged tsugumi-workerd")
    instance = Worker(tmp_path, binary)
    try:
        yield instance
    finally:
        instance.close()


def test_probe_authentication_unix_and_private_state(worker):
    assert worker.caps.cpuCapacityMillis > 0 and worker.caps.memoryCapacityBytes > 0
    stranger = TLS.identity(worker.root, "stranger")
    with pytest.raises((ssl.SSLError, OSError, EOFError)):
        worker.call(R.RequestBody.ProbeRequest, R.ProbeRequestT(), scoped=False, identity=stranger)
    local = worker.call(R.RequestBody.ProbeRequest, R.ProbeRequestT(), unix=True)
    assert local.body.instanceId == worker.instance
    before = (worker.caps.serverId, worker.instance)
    worker.restart()
    assert worker.call(R.RequestBody.ProbeRequest, R.ProbeRequestT()).body.instanceId == before[1]
    assert worker.call(R.RequestBody.ProbeRequest, R.ProbeRequestT(), scoped=False).body.serverId == before[0]

    worker.authorized.write_text("# No authorized hosts\n")
    with pytest.raises((ssl.SSLError, OSError, EOFError)):
        worker.call(R.RequestBody.ProbeRequest, R.ProbeRequestT(), scoped=False)

def test_chunks_scopes_hashes_and_limits(worker):
    job = "1" * 64
    data = b"binary\0input\xff" * 100
    digest = worker.upload(job, data)
    response = worker.call(R.RequestBody.GetBlobRequest, R.GetBlobRequestT(digest=digest, offset=3, limit=17), job=job)
    assert bytes(response.body.bytes) == data[3:20]
    wrong = worker.call(R.RequestBody.GetBlobRequest, R.GetBlobRequestT(digest=digest), job=job, projectScope="d" * 64)
    assert wrong.bodyType == R.ReplyBody.Failure
    bad = worker.call(R.RequestBody.PutBlobRequest, R.PutBlobRequestT(digest="a" * 64, total=2, bytes=b"xx"), job=job)
    assert bad.bodyType == R.ReplyBody.Failure
    large = worker.call(R.RequestBody.PutBlobRequest, R.PutBlobRequestT(digest=digest, total=(64 << 30) + 1, bytes=b"x"), job=job)
    assert large.bodyType == R.ReplyBody.Failure
    limit = worker.call(R.RequestBody.GetBlobRequest, R.GetBlobRequestT(digest=digest, limit=(1 << 20) + 1), job=job)
    assert limit.bodyType == R.ReplyBody.Failure


def test_upload_retry_checks_only_overlap_and_charges_only_new_bytes(worker):
    job = "9" * 64
    data = b"staged blob"
    digest = hashlib.sha256(data).hexdigest()

    def put(chunk):
        return worker.call(R.RequestBody.PutBlobRequest,
                           R.PutBlobRequestT(digest=digest, total=len(data),
                                             offset=0, bytes=chunk), job=job)

    assert put(data[:3]).bodyType == R.ReplyBody.Ack
    # A sparse file models an existing upload that uses the remaining budget.
    # Restart to rebuild usage from the journal.
    other = worker.journal(job).parent / "parts" / ("b" * 64)
    with other.open("wb") as file:
        file.truncate((64 << 30) - len(data))
    worker.restart()
    assert put(b"bad").bodyType == R.ReplyBody.Failure
    assert put(data).bodyType == R.ReplyBody.Ack
    assert put(data).bodyType == R.ReplyBody.Ack
    response = worker.call(R.RequestBody.GetBlobRequest,
                           R.GetBlobRequestT(digest=digest, limit=len(data)), job=job)
    assert bytes(response.body.bytes) == data


def test_cancel_before_submit_and_release_tombstone(worker):
    job = "2" * 64
    digest = worker.upload(job, b"input")
    spec = worker.spec(digest)
    fingerprint = hashlib.sha256(spec).hexdigest()
    cancelled = worker.call(R.RequestBody.CancelRequest, R.CancelRequestT(fingerprint=fingerprint), job=job)
    assert cancelled.body.state == R.JobState.Cancelled
    submitted = worker.call(R.RequestBody.SubmitRequest, R.SubmitRequestT(spec=spec), job=job)
    assert submitted.body.state == R.JobState.Cancelled
    status = worker.call(R.RequestBody.StatusRequest, R.StatusRequestT(), job=job)
    assert status.body.state == R.JobState.Cancelled
    released = worker.call(R.RequestBody.ReleaseRequest, R.ReleaseRequestT(fingerprint=fingerprint), job=job)
    assert released.bodyType == R.ReplyBody.Ack
    worker.restart()
    late = worker.call(R.RequestBody.SubmitRequest, R.SubmitRequestT(spec=spec), job=job)
    assert late.body.state == R.JobState.Released
    missing = worker.call(R.RequestBody.GetBlobRequest, R.GetBlobRequestT(digest=digest), job=job)
    assert missing.bodyType == R.ReplyBody.Failure and missing.body.code == R.ErrorCode.NotFound


def test_concurrent_submit_has_one_fingerprint(worker):
    job = "3" * 64
    digest = worker.upload(job, b"not an invocation")
    spec = worker.spec(digest)
    def submit(_):
        return worker.call(R.RequestBody.SubmitRequest, R.SubmitRequestT(spec=spec), job=job)
    with concurrent.futures.ThreadPoolExecutor(max_workers=2) as pool:
        replies = list(pool.map(submit, range(2)))
    assert all(r.bodyType == R.ReplyBody.JobStatus and R.string(r.body.fingerprint) == hashlib.sha256(spec).hexdigest() for r in replies)
    changed = R.JobSpecT.InitFromPackedBuf(spec)
    changed.logLimitBytes *= 2
    mismatch = worker.call(R.RequestBody.SubmitRequest, R.SubmitRequestT(spec=R.pack(changed)), job=job)
    assert mismatch.bodyType == R.ReplyBody.Failure and mismatch.body.code == R.ErrorCode.Rejected


def test_rejects_unsafe_options_before_listening(tmp_path):
    binary = os.environ.get("TSUGUMI_REMOTE_TEST_DAEMON")
    if not binary:
        pytest.skip("needs packaged worker")
    for extra in (["--host", "127.0.0.1"], ["--port", "0"], ["--max-jobs", "2"],
                  ["--authorized-keys", str(tmp_path / "keys")], ["--state-dir", "relative"]):
        result = subprocess.run([binary, "--state-dir", str(tmp_path / "state"), *extra],
                                capture_output=True, check=False)
        assert result.returncode != 0
    invalid = tmp_path / "invalid-settings"
    invalid.mkdir(mode=0o700)
    for text in ('{"listen_address": "not-an-IP"}', '{"listen_address": "127.0.0.1", "max_jobs": 0}',
                 '{"listen_address": "127.0.0.1", "port": 0, "dashboard_port": 0, "unknown": 1}',
                 '{"port": 0}', 'not json'):
        (invalid / "settings.json").write_text(text)
        result = subprocess.run([binary, "--state-dir", str(invalid)], capture_output=True, text=True,
                                check=False, timeout=30)
        assert result.returncode != 0 and "settings.json" in result.stderr, (text, result.stderr)
    # Hand-written text is still checked against the schema, by line and column.
    (invalid / "settings.json").write_text('{\n  listen_address: "127.0.0.1",\n  bogus: 1,\n}\n')
    result = subprocess.run([binary, "--state-dir", str(invalid)], capture_output=True, text=True,
                            check=False, timeout=30)
    assert result.returncode != 0 and "line 3, column" in result.stderr, result.stderr
    assert "unknown field" in result.stderr, result.stderr
    created = tmp_path / "created-settings"
    created.mkdir(mode=0o700)
    result = subprocess.run([binary, "--state-dir", str(created), "--public-key"], capture_output=True, check=False)
    assert result.returncode == 0
    state = tmp_path / "unsafe-state"
    state.mkdir(mode=0o700)
    pem = TLS.identity(state, "identity")
    pem.chmod(0o644)
    result = subprocess.run([binary, "--state-dir", str(state), "--public-key"], capture_output=True, check=False)
    assert result.returncode != 0


def card_spec(peer, job, body, *, deadline_ms=None, outputs=(), inputs=(),
              output_budget=None, build_script=""):
    nix_directory = os.environ.get("TSUGUMI_NIX_DIR")
    if not nix_directory:
        pytest.skip("needs the installed worker build sources")
    expression = """
      { system, nixDirectory }:
      let
        pkgs = import (builtins.getFlake (toString ./.)).inputs.nixpkgs { inherit system; };
        worker = import (nixDirectory + "/worker/worker.nix") { inherit pkgs; };
        card = """ + card_package(body, build_script=build_script) + """;
      in pkgs.writeTextFile {
        name = "remote-card-plan";
        allowSubstitutes = true;
        derivationArgs.__contentAddressed = false;
        text = builtins.toJSON {
          runs = [ "${card}" ];
          views = [];
          worker = "${worker}/bin/tsugumi-worker";
        };
      }
    """
    derivation, output = publish_derivation(peer, expression, nixDirectory=nix_directory)
    return job_spec(peer, job, derivation, output, deadline_ms=deadline_ms, outputs=outputs,
                    inputs=inputs, output_budget=output_budget)


def publish_derivation(peer, expression, **arguments):
    """Instantiates `expression` and publishes its .drv closure to the pull cache."""
    arguments = {"system": R.string(peer.caps.nativeSystem), **arguments}
    derivation = subprocess.check_output(
        ["nix-instantiate", "--extra-experimental-features", "flakes",
         "--impure", "--expr", expression,
         *(item for name, value in arguments.items() for item in ("--argstr", name, value))],
        text=True,
    ).strip()
    output = subprocess.check_output(
        ["nix-store", "--query", "--outputs", derivation], text=True,
    ).strip()
    cache = (peer.root / "nix-cache").as_uri()
    secret_key, public_key = peer.root / "sign", peer.root / "sign.pub"
    if not public_key.exists():
        subprocess.run(["nix-store", "--generate-binary-cache-key", "remote-fixture",
                        str(secret_key), str(public_key)], check=True)
    subprocess.run(["nix", "--extra-experimental-features", "nix-command",
                    "copy", "--to", f"{cache}?secret-key={secret_key}", derivation],
                   check=True)
    peer.cache_pulls = [CachePullSettingsT(endpoint=cache,
                                          publicKey=public_key.read_text().strip())]
    return derivation, output


def job_spec(peer, job, derivation, output, *, deadline_ms=None, outputs=(), inputs=(),
             output_budget=None):
    call = WorkerCallT(
        inputs=list(inputs), outputs=list(outputs), deadlineMs=deadline_ms,
    )
    message = WorkerMessageT(callId=1, valueType=WorkerPayload.WorkerCall, value=call)
    call_digest = peer.upload(job, R.pack(message, b"TSW0"))
    invocation = peer.upload(job, R.pack(R.InvocationT(
        callSha256=call_digest,
        implementationIndex=1,
    )))
    return R.pack(R.JobSpecT(
        system=peer.caps.nativeSystem, derivation=derivation, output=output,
        invocationSha256=invocation, inputBlobs=[call_digest, invocation],
        logLimitBytes=8 << 20, **(output_budget or {}),
    ))


# Nix bind-mounts only this test directory into the private build sandbox.
BUILD_GATE = """
    test -d /tsugumi-test-gate || exit 1
    deadline=$((SECONDS + 300))
    while ! test -e /tsugumi-test-gate/release; do
        if (( SECONDS >= deadline )); then echo "build gate timed out" >&2; exit 1; fi
        sleep 0.1
    done
"""


@pytest.fixture
def gated_worker(tmp_path):
    binary = os.environ.get("TSUGUMI_REMOTE_TEST_DAEMON")
    if not binary:
        pytest.skip("set TSUGUMI_REMOTE_TEST_DAEMON to the packaged tsugumi-workerd")
    gate = tmp_path / "build-gate"
    gate.mkdir()
    config = os.environ.get("NIX_CONFIG", "") + f"\nextra-sandbox-paths = /tsugumi-test-gate={gate}"
    peer = Worker(tmp_path, binary, env={**os.environ, "NIX_CONFIG": config}, max_jobs=2)
    try:
        yield peer, gate / "release"
    finally:
        (gate / "release").touch()
        peer.close()


def slow_plan(peer, tag, wait=":"):
    """Publish a plan depending on a derivation that records its build interval."""
    expression = """
      { system, tag, wait }:
      let
        pkgs = import (builtins.getFlake (toString ./.)).inputs.nixpkgs { inherit system; };
        shell = name: script: derivation {
          inherit name system;
          builder = "${pkgs.bash}/bin/bash";
          PATH = "${pkgs.coreutils}/bin";
          args = [ "-c" script ];
        };
        slow = shell "slow-${tag}" ''
          echo "slow builder ${tag} started"
          mkdir "$out"
          date +%s.%N > "$out/start"
          ${wait}
          date +%s.%N > "$out/end"
        '';
      in shell "slow-plan-${tag}" "echo ${slow} > $out"
    """
    return publish_derivation(peer, expression, tag=tag, wait=wait)


def submit_plan(peer, job, plan):
    spec = job_spec(peer, job, *plan)
    reply = peer.call(R.RequestBody.SubmitRequest, R.SubmitRequestT(spec=spec), job=job)
    assert reply.bodyType == R.ReplyBody.JobStatus, vars(reply.body)
    return hashlib.sha256(spec).hexdigest()


def realised(peer, job):
    """Waits for the job and returns its build log and realization status."""
    peer.wait_state(job, R.JobState.Succeeded)
    result = peer.journal(job).parent / "work/result"
    logs = "".join(text for stream, text in R.read_logs((result / "logs").read_bytes())
                   if stream == LogStream.build)
    environment = R.ResultEnvironmentT.InitFromPackedBuf((result / "environment").read_bytes())
    assert environment.realized
    return logs, environment


def slow_output(peer, plan):
    store = peer.state / "store"
    path = (store / plan[1].lstrip("/")).read_text().strip()
    output = store / path.lstrip("/")
    return output, float((output / "start").read_text()), float((output / "end").read_text())


def test_independent_builds_overlap_and_release_does_not_disturb_them(gated_worker):
    peer, release = gated_worker
    long_job, short_job = "1" * 64, "3" * 64
    long_plan = slow_plan(peer, "long", BUILD_GATE)
    short_plan = slow_plan(peer, "short")
    submit_plan(peer, long_job, long_plan)
    wait_build_log(peer, long_job, "slow builder long started")
    short = submit_plan(peer, short_job, short_plan)
    realised(peer, short_job)
    _, short_start, short_end = slow_output(peer, short_plan)
    # Releasing a finished job removes its scratch while the other job is
    # still building in the shared store.
    released = peer.call(R.RequestBody.ReleaseRequest, R.ReleaseRequestT(fingerprint=short),
                         job=short_job)
    assert released.bodyType == R.ReplyBody.Ack, vars(released.body)
    assert not (peer.journal(short_job).parent / "work").exists()
    running = peer.call(R.RequestBody.StatusRequest, R.StatusRequestT(), job=long_job).body
    assert running.state == R.JobState.Running
    release.touch()
    logs, _ = realised(peer, long_job)
    assert "slow builder long started" in logs
    _, long_start, long_end = slow_output(peer, long_plan)
    assert long_start < short_end and short_start < long_end, "the builds did not overlap"
    assert short_end < long_end


def test_jobs_sharing_a_slow_derivation_build_it_once(gated_worker):
    peer, release = gated_worker
    first, second = "1" * 64, "3" * 64
    plan = slow_plan(peer, "shared", BUILD_GATE)
    submit_plan(peer, first, plan)
    wait_build_log(peer, first, "slow builder shared started")
    submit_plan(peer, second, plan)
    # Preparing is published once the second supervisor acquires the store lock.
    wait_status(peer, second, lambda s: s.state == R.JobState.Running and
                s.activity in (R.JobActivity.Preparing, R.JobActivity.Substituting, R.JobActivity.Building))
    release.touch()
    results = [realised(peer, job) for job in (first, second)]
    builders = [logs.count("slow builder shared started") for logs, _ in results]
    assert sorted(builders) == [0, 1], builders
    assert [environment.built for _, environment in results].count(True) == 1
    slow_output(peer, plan)


def test_host_min_free_never_collects_the_private_store(tmp_path):
    """A host nix.conf asking for automatic GC must not delete finished jobs' paths.

    After realise returns no root protects them, yet Cards still use them.
    """
    binary = os.environ.get("TSUGUMI_REMOTE_TEST_DAEMON")
    if not binary:
        pytest.skip("set TSUGUMI_REMOTE_TEST_DAEMON to the packaged tsugumi-workerd")
    settings = "min-free = 1000000000000000\nmin-free-check-interval = 0"
    config = os.environ.get("NIX_CONFIG", "")
    peer = Worker(tmp_path, binary, env={
        **os.environ, "NIX_CONFIG": (config + "\n" if config else "") + settings})
    try:
        first, second = "1" * 64, "3" * 64
        plan = slow_plan(peer, "kept")
        submit_plan(peer, first, plan)
        realised(peer, first)
        kept, _, _ = slow_output(peer, plan)
        # The second build runs Nix's build loop, where min-free would start
        # a collection of every unrooted path, including the first output.
        submit_plan(peer, second, slow_plan(peer, "later", "sleep 3"))
        realised(peer, second)
        assert (kept / "end").exists()
    finally:
        peer.close()


def test_builds_instead_of_using_an_output_signed_by_an_untrusted_cache_key(worker):
    job = "a" * 64
    # A private fixture output also rules out valid substitutes on shared
    # caches populated by CI.
    spec = card_spec(worker, job, f'std::ofstream("trusted-build") << "{uuid4()}";')
    plan = R.JobSpecT.InitFromPackedBuf(spec)
    derivation, output = R.string(plan.derivation), R.string(plan.output)
    fake_key, fake_public = worker.root / "foreign-key", worker.root / "foreign-key.pub"
    subprocess.run(["nix-store", "--generate-binary-cache-key", "foreign-fixture",
                    str(fake_key), str(fake_public)], check=True)
    subprocess.run(["nix", "build", "--no-link", f"{derivation}^out"], check=True)
    cache = worker.root / "nix-cache"
    subprocess.run(["nix", "copy", "--to", f"{cache.as_uri()}?secret-key={fake_key}", output],
                   check=True)
    narinfo = cache / f"{Path(output).name.split('-')[0]}.narinfo"
    metadata = narinfo.read_text().splitlines()
    assert not any(line.startswith("CA: ") for line in metadata)
    foreign, = [line for line in metadata if line.startswith("Sig: foreign-fixture:")]
    narinfo.write_text("\n".join([line for line in metadata if not line.startswith("Sig: ")] + [foreign]) + "\n")

    reply = worker.call(R.RequestBody.SubmitRequest, R.SubmitRequestT(spec=spec), job=job)
    assert reply.bodyType == R.ReplyBody.JobStatus, vars(reply.body)
    worker.wait_state(job, R.JobState.Succeeded)
    work = worker.journal(job).parent / "work/result"
    result = R.ResultEnvironmentT.InitFromPackedBuf((work / "environment").read_bytes())
    assert result.built, vars(result)
    build_log = list(R.read_logs((work / "logs").read_bytes()))
    assert any(output in line and "not signed" in line for _, line in build_log)


class RelayHost:
    """Plays hostd's side of the built-in cache relay for one submitted job: a
    dictionary of cache files behind the submit connection.

    The first upload waits for `ready`. `card_ran_first` says whether the
    job's log already had the Card's output when the first upload arrived."""

    def __init__(self, worker, job, marker):
        self.worker, self.job, self.marker = worker, job, marker
        self.files = {"nix-cache-info": b"StoreDir: /nix/store\n"}
        self.uploaded = []
        self.ready = threading.Event()
        self.first_upload = threading.Event()
        self.card_ran_first = None
        self.thread = None

    def submit(self, spec):
        """Submits `spec` and serves the relay until the job lets it go."""
        replied = threading.Event()
        status = {}

        def serve(stream, secure):
            status["reply"] = R.read(stream).payload
            replied.set()
            while True:
                try:
                    request = R.read(stream).payload
                except (EOFError, OSError):
                    return
                self.answer(request.body, stream, secure)

        def connect():
            peer = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
            peer.connect(("127.0.0.1", self.worker.port))
            context = TLS.client_context(self.worker.identity, self.worker.state / "identity.pem")
            secure = context.wrap_socket(peer, server_hostname=None)
            body = R.SubmitRequestT(spec=spec)
            body.caches = CacheSettingsT(push=self.worker.cache_push, pull=self.worker.cache_pulls,
                                         ownSigningKey=self.worker.own_signing_key)
            request = R.request(R.RequestBody.SubmitRequest, body, projectScope=self.worker.scope,
                                coreLifeId=self.worker.core_life_id,
                                instanceId=self.worker.instance, jobId=self.job)
            secure.sendall(R.frame(request))
            # The submit connection stays open for the relay.
            with secure, secure.makefile("rb") as stream:
                serve(stream, secure)

        self.thread = threading.Thread(target=connect, daemon=True)
        self.thread.start()
        assert replied.wait(60), "no submit reply"
        assert status["reply"].bodyType == R.ReplyBody.JobStatus, vars(status["reply"].body)

    def send(self, secure, status, size=0):
        secure.sendall(R.frame(R.reply(R.ReplyBody.CacheFile, CacheFileT(status=status, size=size))))

    def answer(self, file, stream, secure):
        name = R.string(file.path)
        if file.method == CacheMethod.Head:
            self.send(secure, 200 if name in self.files else 404)
        elif file.method == CacheMethod.Get:
            if name not in self.files:
                self.send(secure, 404)
            else:
                self.send(secure, 200, len(self.files[name]))
                secure.sendall(self.files[name])
        else:
            if self.card_ran_first is None:
                logs = self.worker.journal(self.job).parent / "work/result/logs"
                self.card_ran_first = logs.exists() and any(
                    stream_kind == LogStream.output and self.marker in text
                    for stream_kind, text in R.read_logs(logs.read_bytes()))
                self.first_upload.set()
            assert self.ready.wait(120), "cache upload was never released"
            self.send(secure, 100)
            data = R.exact(stream, file.size)
            self.files[name] = data
            if name.endswith(".narinfo"):
                self.uploaded.append(next(line.split(": ", 1)[1] for line in data.decode().splitlines()
                                          if line.startswith("StorePath: ")))
            self.send(secure, 200)

    def close(self):
        self.ready.set()
        if self.thread:
            self.thread.join(60)


def with_push(spec):
    plan = R.JobSpecT.InitFromPackedBuf(spec)
    plan.pushOutputs = True
    return R.pack(plan)


def test_outputs_are_pushed_after_the_card_and_only_what_no_pull_cache_serves(worker):
    job = "7" * 64
    marker = f"card-ran-{uuid4()}"
    spec = with_push(card_spec(worker, job, f'std::puts("{marker}");'))
    plan = R.JobSpecT.InitFromPackedBuf(spec)
    derivation, output = R.string(plan.derivation), R.string(plan.output)
    # The Card's package is built here and served by the job's pull cache: the
    # worker substitutes it from there itself and never uploads it. The plan,
    # which only the worker builds, goes to the built-in cache.
    [card_drv] = [path for path in subprocess.check_output(
        ["nix-store", "--query", "--references", derivation], text=True).split()
        if path.endswith("-native-card.drv")]
    card = subprocess.check_output(
        ["nix", "--extra-experimental-features", "nix-command", "build", "--no-link",
         "--print-out-paths", f"{card_drv}^out"], text=True).strip()
    subprocess.run(["nix", "--extra-experimental-features", "nix-command", "copy",
                    "--to", f"{(worker.root / 'nix-cache').as_uri()}?secret-key={worker.root / 'sign'}",
                    card], check=True)
    worker.cache_push = CachePushSettingsT(kind=CacheTargetKind.Own)
    worker.own_signing_key = (worker.root / "sign.pub").read_text().strip()
    relay = RelayHost(worker, job, marker)
    try:
        relay.submit(spec)
        # The first upload waits: the job reports it with its progress.
        pushing = wait_status(worker, job, lambda s: s.state == R.JobState.Running
                              and s.activity == R.JobActivity.Pushing
                              and "/" in R.string(s.activityDetail or b""))
        assert " · " in R.string(pushing.activityDetail), vars(pushing)
        assert relay.first_upload.wait(60), "worker reported pushing but sent no upload"
        assert relay.card_ran_first is True
        relay.ready.set()
        logs, environment = realised(worker, job)
    finally:
        relay.close()
    assert not environment.pushError
    assert output in relay.uploaded, relay.uploaded
    assert card not in relay.uploaded, relay.uploaded
    assert not any("-glibc-" in path for path in relay.uploaded), relay.uploaded
    assert not any("native-card" in line and "building" in line for line in logs.splitlines()), logs


def test_card_succeeds_when_the_push_target_is_unreachable(worker):
    job = "8" * 64
    spec = with_push(card_spec(worker, job, f'std::puts("unreachable-{uuid4()}");'))
    # Nothing listens on the discard port.
    worker.cache_push = CachePushSettingsT(kind=CacheTargetKind.NixCopy,
                                           endpoint="http://127.0.0.1:9")
    reply = worker.call(R.RequestBody.SubmitRequest, R.SubmitRequestT(spec=spec), job=job)
    assert reply.bodyType == R.ReplyBody.JobStatus, vars(reply.body)
    logs, environment = realised(worker, job)
    assert R.string(environment.pushError)
    assert "Could not publish the Nix build outputs" in logs


class DeadCache:
    """A binary cache whose server is down behind its proxy: it still names
    itself (Nix keeps a cache's info for days), then answers every request
    with HTTP 502, as an Attic behind a reverse proxy does when atticd is
    down."""

    def __init__(self):
        self.asked = []
        asked = self.asked

        class Handler(BaseHTTPRequestHandler):
            def answer(self):
                asked.append(self.path)
                if self.command == "GET" and self.path == "/nix-cache-info":
                    body = b"StoreDir: /nix/store\nWantMassQuery: 1\nPriority: 90\n"
                    self.send_response(200)
                else:
                    body = b"<html>502 Bad Gateway</html>"
                    self.send_response(502)
                self.send_header("Content-Length", str(len(body)))
                self.end_headers()
                if self.command != "HEAD":
                    self.wfile.write(body)

            do_GET = do_HEAD = do_PUT = do_POST = answer

            def log_message(self, *args):
                pass

        self.server = ThreadingHTTPServer(("127.0.0.1", 0), Handler)
        self.url = f"http://127.0.0.1:{self.server.server_port}"
        self.thread = threading.Thread(target=self.server.serve_forever, daemon=True)

    def __enter__(self):
        self.thread.start()
        return self

    def __exit__(self, *_):
        self.server.shutdown()
        self.thread.join(30)


def test_a_dead_cache_never_decides_the_cards_result(worker):
    job = "9" * 64
    marker = f"dead-cache-{uuid4()}"
    spec = with_push(card_spec(worker, job, f'std::puts("{marker}");'))
    with DeadCache() as dead:
        # The dead cache is the job's push target and the pull cache Nix asks
        # last (Priority 90): Nix reports a failing substituter only when no
        # later one answers, as for the Attic on ttl.
        worker.cache_pulls = [
            CachePullSettingsT(endpoint=dead.url,
                               publicKey=(worker.root / "sign.pub").read_text().strip()),
            *worker.cache_pulls,
        ]
        worker.cache_push = CachePushSettingsT(kind=CacheTargetKind.NixCopy, endpoint=dead.url)
        reply = worker.call(R.RequestBody.SubmitRequest, R.SubmitRequestT(spec=spec), job=job)
        assert reply.bodyType == R.ReplyBody.JobStatus, vars(reply.body)
        status = wait_status(worker, job, lambda s: s.state != R.JobState.Running
                             and s.state != R.JobState.Queued, timeout=600)
        result = worker.journal(job).parent / "work/result"
        records = list(R.read_logs((result / "logs").read_bytes()))
        assert status.state == R.JobState.Succeeded, (vars(status), records)
    # Nix asked the dead cache, skipped it, and the Card ran.
    outcome = WorkerMessageT.InitFromPackedBuf((result / "worker.fb").read_bytes())
    assert outcome.valueType == WorkerPayload.WorkerResult, vars(outcome.value.failure)
    assert any(path.endswith(".narinfo") for path in dead.asked), dead.asked
    assert any(stream == LogStream.output and marker in text for stream, text in records), records
    # The push failed, is recorded as text, and did not fail the Card.
    environment = R.ResultEnvironmentT.InitFromPackedBuf((result / "environment").read_bytes())
    error = R.string(environment.pushError)
    assert error and "\x1b" not in error, error


def job_status(peer, job, **query):
    reply = peer.call(R.RequestBody.StatusRequest, R.StatusRequestT(**query), job=job)
    assert reply.bodyType == R.ReplyBody.JobStatus, vars(reply.body)
    return reply.body


def wait_status(peer, job, predicate, timeout=300):
    deadline = time.monotonic() + timeout
    while time.monotonic() < deadline:
        status = job_status(peer, job)
        if predicate(status):
            return status
        assert status.state in (R.JobState.Queued, R.JobState.Running), vars(status)
        time.sleep(0.05)
    raise AssertionError((peer.root / "worker.log").read_text())


def result_logs(peer, job, record):
    def blob(digest):
        response = peer.call(R.RequestBody.GetBlobRequest, R.GetBlobRequestT(digest=digest), job=job)
        assert response.bodyType == R.ReplyBody.BlobChunk
        return bytes(response.body.bytes)

    manifest = R.ResultManifestT.InitFromPackedBuf(blob(R.string(record.result)))
    files = {R.string(file.path): R.string(file.sha256) for file in manifest.outputs}
    return list(R.read_logs(blob(files["logs"])))


def test_card_stdout_and_stderr_are_one_output_stream_in_write_order(worker):
    job = "b" * 64
    spec = card_spec(worker, job, r"""
        for (int i = 0; i < 6; ++i) {
            FILE* to = i % 2 ? stderr : stdout;
            std::fprintf(to, "%s %d\n", i % 2 ? "err" : "out", i);
            std::fflush(to);
        }
    """)
    reply = worker.call(R.RequestBody.SubmitRequest, R.SubmitRequestT(spec=spec), job=job)
    assert reply.bodyType == R.ReplyBody.JobStatus, vars(reply.body)
    record = worker.wait_state(job, R.JobState.Succeeded)
    logs = result_logs(worker, job, record)
    assert {stream for stream, _ in logs} <= {LogStream.output, LogStream.build}
    output = "".join(text for stream, text in logs if stream == LogStream.output)
    assert output == "out 0\nerr 1\nout 2\nerr 3\nout 4\nerr 5\n"


def test_invocation_waiting_for_the_store_reports_it_until_it_holds_it(worker):
    job = "d" * 64
    spec = card_spec(worker, job, 'std::puts("after the wait");')
    # Another holder of the worker's Nix store, as another invocation would be.
    lock = os.open(worker.state / "store" / "realise.lock", os.O_RDWR | os.O_CREAT, 0o600)
    try:
        fcntl.flock(lock, fcntl.LOCK_EX)
        reply = worker.call(R.RequestBody.SubmitRequest, R.SubmitRequestT(spec=spec), job=job)
        assert reply.bodyType == R.ReplyBody.JobStatus, vars(reply.body)
        waiting = wait_status(worker, job, lambda s: s.state == R.JobState.Running and
                              s.activity == R.JobActivity.StoreWait)
        assert not waiting.activityDetail
        time.sleep(1)
        assert job_status(worker, job).activity == R.JobActivity.StoreWait
    finally:
        fcntl.flock(lock, fcntl.LOCK_UN)
        os.close(lock)
    wait_status(worker, job, lambda s: s.state != R.JobState.Running or
                s.activity != R.JobActivity.StoreWait)
    worker.wait_state(job, R.JobState.Succeeded)


def complete_log_entries(buffer):
    """The entries at the start of a log slice that are already complete."""
    offset, entries = 0, []
    while offset + 4 <= len(buffer):
        size, = struct.unpack_from("<I", buffer, offset)
        if offset + 4 + size > len(buffer):
            break
        entries += R.read_logs(buffer[offset:offset + 4 + size])
        offset += 4 + size
    return entries


def wait_build_log(worker, job, marker):
    received = b""
    deadline = time.monotonic() + 300
    while True:
        assert time.monotonic() < deadline, (worker.root / "worker.log").read_text()
        status = job_status(worker, job, logOffset=len(received), logLimit=1 << 18)
        received += bytes(status.logBytes or b"")
        entries = complete_log_entries(received)
        if any(stream == LogStream.build and marker in text for stream, text in entries):
            return status
        assert status.state in (R.JobState.Queued, R.JobState.Running), vars(status)
        time.sleep(0.1)


def test_worker_nix_build_log_reaches_the_job_log_while_it_builds(gated_worker):
    worker, release = gated_worker
    job = "e" * 64
    spec = card_spec(worker, job, 'std::puts("built");',
                     build_script="echo remote-build-marker; " + BUILD_GATE)
    reply = worker.call(R.RequestBody.SubmitRequest, R.SubmitRequestT(spec=spec), job=job)
    assert reply.bodyType == R.ReplyBody.JobStatus, vars(reply.body)
    status = wait_build_log(worker, job, "remote-build-marker")
    # The marker arrived while the derivation was still building. Other builds
    # (the worker's own package) may overlap it and name the activity.
    assert status.state == R.JobState.Running
    assert status.activity == R.JobActivity.Building, vars(status)
    building = [R.string(name) for name in status.building]
    assert any("native-card" in name for name in building), building
    assert R.string(status.activityDetail) in building, vars(status)
    release.touch()
    worker.wait_state(job, R.JobState.Succeeded)


def test_silent_cpu_bound_step_reports_growing_cpu_time(worker):
    job = "f" * 64
    spec = card_spec(worker, job, r"""
        std::ofstream("computing").close();
        while (!fs::exists("release")) {
            if (call.effects->cancelled(call.host)) return 1;
        }
    """)
    reply = worker.call(R.RequestBody.SubmitRequest, R.SubmitRequestT(spec=spec), job=job)
    assert reply.bodyType == R.ReplyBody.JobStatus, vars(reply.body)
    scratch = worker.journal(job).parent / "work/scratch/work"
    try:
        first = wait_status(worker, job, lambda s: s.state == R.JobState.Running and
                            s.activity == R.JobActivity.Card and s.cpuMs is not None
                            and (scratch / "computing").exists())
        wait_status(worker, job, lambda s: s.state == R.JobState.Running and
                    s.activity == R.JobActivity.Card and s.cpuMs is not None
                    and s.cpuMs >= first.cpuMs + 1000)
    finally:
        if scratch.is_dir():
            (scratch / "release").touch()
    record = worker.wait_state(job, R.JobState.Succeeded)
    assert not [text for stream, text in result_logs(worker, job, record) if stream == LogStream.output]


def test_global_cap_reconnects_within_one_core_life_and_enforces_call_budget(tmp_path):
    binary = os.environ.get("TSUGUMI_REMOTE_TEST_RAW_WORKER")
    if not binary:
        pytest.skip("needs the raw C++ executable for a controlled namespace launcher")
    tools = tmp_path / "tools"
    tools.mkdir()
    launcher = tools / "unshare"
    gate = tmp_path / "hold"
    os.mkfifo(gate)
    blocker, next_job, deadline_job = [str(n) * 64 for n in (4, 5, 6)]
    # The first two adapters hold their slots on a FIFO until cancelled. The
    # deadline job uses the real namespace launcher and executes a native Card.
    launcher.write_text('''#!/bin/sh
for arg do
    case "$arg" in
        --check-namespace) exit 0 ;;
        */"$TEST_DEADLINE_JOB"/work) exec "$TEST_UNSHARE" "$@" ;;
    esac
done
read -r line < "$TEST_GATE"
''')
    launcher.chmod(0o755)
    unshare = shutil.which("unshare")
    assert unshare, "the deadline job requires the Linux namespace launcher"
    peer = Worker(tmp_path, binary, env={**os.environ, "PATH": str(tools) + os.pathsep + os.environ["PATH"],
        "TEST_GATE": str(gate), "TEST_DEADLINE_JOB": deadline_job, "TEST_UNSHARE": unshare})
    fingerprints = {}

    def submit(job, spec):
        fingerprints[job] = hashlib.sha256(spec).hexdigest()
        accepted = peer.call(R.RequestBody.SubmitRequest, R.SubmitRequestT(spec=spec), job=job)
        assert accepted.bodyType == R.ReplyBody.JobStatus, vars(accepted.body)
        assert accepted.body.state == R.JobState.Queued

    def state(job):
        return peer.call(R.RequestBody.StatusRequest, R.StatusRequestT(), job=job).body.state

    def cancel(job):
        reply = peer.call(R.RequestBody.CancelRequest, R.CancelRequestT(fingerprint=fingerprints[job]), job=job)
        assert reply.bodyType == R.ReplyBody.JobStatus, vars(reply.body)

    try:
        corrupt = peer.journal("f" * 64)
        corrupt.parent.mkdir()
        corrupt.write_bytes(b"corrupt journal record")
        submit(blocker, peer.spec(peer.upload(blocker, b"staged input")))
        peer.wait_state(blocker, R.JobState.Running)
        next_spec = peer.spec(peer.upload(next_job, b"next input"))
        submit(next_job, next_spec)
        assert state(next_job) == R.JobState.Queued
        session = peer.login()
        remove = "/api/jobs/remove"
        status, refusal = peer.admin(remove, {"jobs": [f"{peer.scope}/{blocker}"]}, session)
        assert status == 200 and refusal["results"][0]["status"] == "supervised"
        assert state(blocker) == R.JobState.Running
        status, refusal = peer.admin(remove, {"jobs": [f"{peer.scope}/{next_job}"]}, session)
        assert status == 200 and refusal["results"][0]["status"] == "active"
        discard = "7" * 64
        submit(discard, peer.spec(peer.upload(discard, b"queued data to discard")))
        assert state(discard) == R.JobState.Queued
        # Only the worker's own command line removes a job recorded as queued.
        subprocess.run([peer.command[0], "jobs", "remove", "--active", "--state-dir", str(peer.state),
                        f"{peer.scope}/{discard}"], check=True, capture_output=True)
        assert state(discard) == R.JobState.Released
        peer.restart()
        assert state(blocker) == R.JobState.Running and state(next_job) == R.JobState.Queued
        waiting = peer.call(R.RequestBody.StatusRequest, R.StatusRequestT(), job=next_job).body
        assert waiting.cacheSettingsWanted
        submit(next_job, next_spec)
        cancel(blocker)
        peer.wait_state(blocker, R.JobState.Cancelled)
        peer.wait_state(next_job, R.JobState.Running)
        budget_ms = 1000
        submit(deadline_job, card_spec(peer, deadline_job, r"""
            puts("deadline-card-started");
            fflush(stdout);
            while (!call.effects->cancelled(call.host) &&
                   call.effects->remaining_ms(call.host) != 0)
              usleep(1000);
        """, deadline_ms=budget_ms))
        # A job held in the queue emits no event when its prospective Card
        # budget elapses. Keep the slot occupied for at least one such budget.
        time.sleep(budget_ms / 1000)
        assert state(deadline_job) == R.JobState.Queued
        cancel(next_job)
        # Succeeded means the supervisor imported a result. The Card outcome
        # is carried inside that result as a WorkerFailure.
        record = peer.wait_state(deadline_job, R.JobState.Succeeded)

        def result_bytes(digest):
            response = peer.call(R.RequestBody.GetBlobRequest,
                                 R.GetBlobRequestT(digest=digest), job=deadline_job)
            assert response.bodyType == R.ReplyBody.BlobChunk
            return bytes(response.body.bytes)

        manifest = R.ResultManifestT.InitFromPackedBuf(result_bytes(R.string(record.result)))
        files = {R.string(file.path): R.string(file.sha256) for file in manifest.outputs}
        assert R.ResultEnvironmentT.InitFromPackedBuf(result_bytes(files["environment"])).built
        logs = R.read_logs(result_bytes(files["logs"]))
        assert any(stream == LogStream.output and text.strip() == "deadline-card-started"
                   for stream, text in logs)
        result = WorkerMessageT.InitFromPackedBuf(result_bytes(R.string(manifest.invocationResultSha256)))
        assert result.valueType == WorkerPayload.WorkerFailure
        assert result.value.failure.kind == FailureKind.timeout, R.string(result.value.failure.diagnostic)
    finally:
        try:
            for job in fingerprints:
                cancel(job)
            for job in fingerprints:
                peer.wait_state(job, R.JobState.Cancelled, R.JobState.Succeeded,
                                R.JobState.Failed, R.JobState.Interrupted, R.JobState.Released)
        finally:
            peer.close()


def test_remote_view_control_replay_and_bidirectional_credits(worker):
    job = "8" * 64
    spec = card_spec(worker, job, """
      static uint8_t message[TSUGUMI_MESSAGE_MAX];
      static const tsugumi_view_options kPanelView{TSUGUMI_VIEW_PANEL, 0, 0, 0, 0, 0};
      static const tsugumi_view_options kControlView{TSUGUMI_VIEW_WINDOW, 0, 640, 480, 0, 0};
      tsugumi_route data_route{}, control_route{};
      tsugumi_view_session data{}, control{};
      if (call.effects->view_open(call.host, "data", &kPanelView,
                                  &data_route, &data) ||
          call.effects->view_open(call.host, "control", &kControlView,
                                  &control_route, &control)) return 1;
      for (uint8_t i = 1; i <= 3; ++i) {
        message[0] = i;
        if (call.effects->send(call.host, &data, message, sizeof(message)))
          return 2;
      }
      tsugumi_view_event event{};
      if (call.effects->recv(call.host, &event, 60000) || event.kind != 0 ||
          event.route.bytes[0] != control_route.bytes[0] ||
          event.session.bytes[0] != control.bytes[0] ||
          event.data.size != 1 || event.data.data[0] != 42) return 3;
      if (call.effects->send(call.host, &control, event.data.data, event.data.size))
        return 4;
      bool closed = false, received = false;
      for (int i = 0; i < 2; ++i) {
        if (call.effects->recv(call.host, &event, 60000)) return 5;
        if (!closed && event.kind == 1 && event.route.bytes[0] == control_route.bytes[0] &&
            event.data.size == 0) {
          closed = true;
        } else if (!received && event.kind == 0 && event.route.bytes[0] == data_route.bytes[0] &&
                   event.data.size == 1 && event.data.data[0] == 9) {
          received = true;
        } else {
          return 6;
        }
      }
      if (call.effects->recv(call.host, &event, 100) != 1) return 7;
    """)
    submitted = worker.call(R.RequestBody.SubmitRequest, R.SubmitRequestT(spec=spec), job=job)
    assert submitted.bodyType == R.ReplyBody.JobStatus, vars(submitted.body)
    sequence = 0
    messages = []
    credits = []
    deadline = time.monotonic() + 300

    def read_status(stream):
        # Sample each maximum-size payload without unpacking its entire vector.
        payload = R.read_message(stream).Payload()
        reply = Reply()
        reply.Init(payload.Bytes, payload.Pos)
        assert reply.BodyType() == R.ReplyBody.JobStatus
        body = reply.Body()
        status = JobStatus()
        status.Init(body.Bytes, body.Pos)
        return status

    def poll(view_reply=None):
        nonlocal sequence
        query = R.StatusRequestT(displayAfter=sequence, displayCredits=credits,
                                 viewReply=view_reply)
        status = worker.call(R.RequestBody.StatusRequest, query, job=job, read_reply=read_status)
        assert status.State() in (R.JobState.Queued, R.JobState.Running,
                                  R.JobState.Succeeded), status.Diagnostic()
        if status.DisplaySequence() > sequence:
            sequence = status.DisplaySequence()
            for index in range(status.DisplaysLength()):
                display = status.Displays(index)
                messages.append((display.Session().Bytes(0), display.BytesLength(), display.Bytes(0)))
        return status

    def poll_until(done, view_reply=None):
        while time.monotonic() < deadline:
            status = poll(view_reply)
            if done(status):
                return status
            time.sleep(0.05)
        pytest.fail(f"relay stalled after {messages}")

    data = ViewUuidT(bytes=[1] * 16)
    control = ViewUuidT(bytes=[2] * 16)
    data_route = ViewUuidT(bytes=[3] * 16)
    control_route = ViewUuidT(bytes=[4] * 16)
    fingerprint = hashlib.sha256(spec).hexdigest()
    try:
        first = poll_until(lambda status: status.ViewRequest()).ViewRequest()
        assert first.RequestId() == 1 and first.Kind() == ViewControlKind.Open
        assert first.View() == b"data"
        replay = poll().ViewRequest()
        assert replay.RequestId() == 1 and replay.View() == b"data"
        reply = WorkerViewReplyT(requestId=1, status=0, session=data, route=data_route)
        # Lose the first status outcome and retry the same reply, including while
        # the next request is outstanding. It must only release the first waiter.
        poll(reply)
        second = poll_until(lambda status: status.ViewRequest(), reply).ViewRequest()
        assert second.RequestId() == 2 and second.View() == b"control"
        assert (second.Mode(), second.Width(), second.Height()) == (1, 640, 480)
        reply = WorkerViewReplyT(requestId=2, status=0, session=control, route=control_route)
        maximum = 1 << 24
        poll_until(lambda status: len(messages) >= 2 and status.ViewInputReady(), reply)
        assert messages == [(1, maximum, 1), (1, maximum, 2)]

        def send_event(kind, payload=None, *, session=control, route=control_route):
            event = WorkerViewEventT(kind=kind, session=session, route=route,
                                     bytes=payload)
            sent = worker.call(R.RequestBody.ViewSendRequest,
                               ViewSendRequestT(event=event, offset=0), job=job)
            assert sent.bodyType == R.ReplyBody.Ack, vars(sent.body)

        send_event(ViewEventKind.Message, [42])
        # The reverse message and its echo cross while the data window is full.
        poll_until(lambda _: len(messages) >= 3)
        assert messages[2:] == [(2, 1, 42)]
        send_event(ViewEventKind.Close)
        send_event(ViewEventKind.Close)
        send_event(ViewEventKind.Message, [9], session=data, route=data_route)
        credits.append(DisplayCreditT(address=data, released=maximum))
        status = poll_until(lambda status: status.State() == R.JobState.Succeeded and not status.DisplayPending())
        assert messages[3:] == [(1, maximum, 3)]

        def result_bytes(digest):
            response = worker.call(R.RequestBody.GetBlobRequest,
                                   R.GetBlobRequestT(digest=R.string(digest), offset=0), job=job)
            assert response.bodyType == R.ReplyBody.BlobChunk
            return bytes(response.body.bytes)

        manifest = R.ResultManifestT.InitFromPackedBuf(result_bytes(status.ResultSha256()))
        result = WorkerMessageT.InitFromPackedBuf(result_bytes(manifest.invocationResultSha256))
        assert result.valueType == WorkerPayload.WorkerResult, vars(result.value)
    finally:
        worker.call(R.RequestBody.CancelRequest,
                    R.CancelRequestT(fingerprint=fingerprint), job=job)
        worker.wait_state(job, R.JobState.Cancelled, R.JobState.Succeeded,
                          R.JobState.Failed, R.JobState.Interrupted)
        worker.call(R.RequestBody.ReleaseRequest,
                    R.ReleaseRequestT(fingerprint=fingerprint), job=job)


@pytest.mark.parametrize("case", ["artifact", "symlink", "byte-budget", "entry-budget"])
def test_real_remote_artifact_boundary(worker, case):
    job = "9" * 64
    outputs = [WorkerPortT(name="doc", required=True)]
    inputs = []
    create = """
      tsugumi_artifact_id id;
      const auto directory = fs::path(create_artifact(call, id));
    """
    if case == "artifact":
        capability = uuid4()
        initializer = ",".join(str(byte) for byte in capability.bytes)
        contents = b"staged"
        body = create + """
          tsugumi_artifact_id capability{{CAPABILITY}};
          tsugumi_bytes dir;
          if (call.effects->artifact_open(call.host, &capability, &dir) != 0) return 1;
          const fs::path granted{std::string(reinterpret_cast<const char*>(dir.data), dir.size)};
          if (granted.filename() != "ARTIFACT_UUID" ||
              std::distance(fs::directory_iterator(granted.parent_path()),
                            fs::directory_iterator{}) != 1) return 2;
          capability.bytes[15] ^= 1;
          tsugumi_bytes unused;
          if (call.effects->artifact_open(call.host, &capability, &unused) == 0)
            return 3;
          std::string contents;
          const auto input = granted / "nested/input.txt";
          std::ifstream(input) >> contents;
          if (contents != "staged" ||
              std::ofstream(input, std::ios::app) ||
              chmod(input.c_str(), 0600) == 0) return 4;
          static const uint8_t first[] = {0, 0};
          static const uint8_t second[] = {0, 255, 128};
          static const tsugumi_view_options kPanelView{TSUGUMI_VIEW_PANEL, 0, 0, 0, 0, 0};
          tsugumi_route route{};
          tsugumi_view_session session{};
          if (call.effects->view_open(call.host, "data", &kPanelView,
                                      &route, &session) ||
              call.effects->send(call.host, &session, first, sizeof(first)) ||
              call.effects->send(call.host, &session, second, sizeof(second))) return 1;
          std::ofstream(directory / "report.txt") << "artifact";
          std::ofstream("unrelated") << "not an artifact";
          out.artifact(id);
        """
        body = body.replace("CAPABILITY", initializer).replace("ARTIFACT_UUID", str(capability))
    elif case == "symlink":
        body = create + """
          fs::create_symlink("/etc/passwd", directory / "link");
          out.artifact(id);
        """
    elif case == "byte-budget":
        body = create + """
          std::ofstream(directory / "huge").close();
          fs::resize_file(directory / "huge", (64ull << 30) + 1);
          out.artifact(id);
        """
    else:
        body = create + """
          for (int i = 0; i < 1000; ++i)
            std::ofstream(directory / std::to_string(i)).close();
          out.artifact(id);
        """
    spec = card_spec(worker, job, body, outputs=outputs, inputs=inputs)
    fingerprint = hashlib.sha256(spec).hexdigest()
    try:
        response = worker.call(R.RequestBody.SubmitRequest, R.SubmitRequestT(spec=spec), job=job)
        assert response.bodyType == R.ReplyBody.JobStatus, vars(response.body)
        displays = []
        display_after = 0
        released = {}
        view_reply = None
        session = bytes([1] * 16)
        route = ViewUuidT(bytes=[2] * 16)
        deadline = time.monotonic() + 300
        while True:
            # Advance past replayed displays and return credit for consumed bytes.
            query = R.StatusRequestT(displayAfter=display_after, displayCredits=[
                DisplayCreditT(address=ViewUuidT(bytes=list(view)), released=total)
                for view, total in released.items()
            ], viewReply=view_reply)
            response = worker.call(R.RequestBody.StatusRequest, query, job=job)
            assert response.bodyType == R.ReplyBody.JobStatus, vars(response.body)
            status = response.body
            if status.artifactWanted:
                wanted = R.string(status.artifactWanted)
                found = wanted == str(capability)
                files = []
                if found:
                    files.append(R.InvocationFileT(
                        path="nested/input.txt", sha256=worker.upload(job, contents),
                        size=len(contents)))
                response = worker.call(R.RequestBody.JobArtifactRequest,
                    R.JobArtifactRequestT(id=wanted, fingerprint=fingerprint, found=found,
                                         files=files), job=job)
                assert response.bodyType == R.ReplyBody.Ack, vars(response.body)
            if status.viewRequest:
                assert status.viewRequest.requestId == 1 and status.viewRequest.view == b"data"
                view_reply = WorkerViewReplyT(requestId=1, status=0,
                                              session=ViewUuidT(bytes=list(session)),
                                              route=route)
            if status.displaySequence > display_after:
                display_after = status.displaySequence
                for message in status.displays:
                    view = bytes(message.session.bytes)
                    payload = bytes(message.bytes)
                    displays.append((view, payload))
                    released[view] = released.get(view, 0) + max(1, len(payload))
            if status.state == R.JobState.Succeeded and not status.displayPending:
                break
            assert status.state not in (R.JobState.Failed, R.JobState.Cancelled,
                                        R.JobState.Interrupted, R.JobState.Released), vars(status)
            assert time.monotonic() < deadline, vars(status)
            time.sleep(0.1)

        def result_bytes(digest):
            response = worker.call(R.RequestBody.GetBlobRequest,
                                   R.GetBlobRequestT(digest=digest), job=job)
            assert response.bodyType == R.ReplyBody.BlobChunk
            return bytes(response.body.bytes)

        manifest = R.ResultManifestT.InitFromPackedBuf(result_bytes(R.string(status.resultSha256)))
        entries = {R.string(entry.path): R.string(entry.sha256) for entry in manifest.outputs}
        assert all("display" not in name for name in entries)
        result = WorkerMessageT.InitFromPackedBuf(
            result_bytes(R.string(manifest.invocationResultSha256)))
        if case == "artifact":
            assert result.valueType == WorkerPayload.WorkerResult, vars(result.value)
            assert displays == [(session, b"\x00\x00"), (session, b"\x00\xff\x80")]
            created, = result.value.created
            output, = result.value.outputs
            assert output.bytes is not None
            assert UUID(bytes=bytes(created.id.bytes)).version == 4
            assert created.keep
            artifact_path = "files/artifacts/0/report.txt"
            assert {name for name in entries if name.startswith("files/")} == {artifact_path}
            assert result_bytes(entries[artifact_path]) == b"artifact"
        else:
            assert result.valueType == WorkerPayload.WorkerFailure
            assert result.value.failure.kind == FailureKind.output_invalid
            diagnostic = {
                "symlink": "symbolic link",
                "byte-budget": "output byte budget exceeded",
                "entry-budget": "output entry budget exceeded",
            }[case]
            assert diagnostic in R.string(result.value.failure.diagnostic)
            assert not any(name.startswith("files/") for name in entries)
    finally:
        worker.call(R.RequestBody.ReleaseRequest,
                    R.ReleaseRequestT(fingerprint=fingerprint), job=job)


def test_cancel_after_listener_restart_stops_child_and_reuses_slot(tmp_path):
    binary = os.environ.get("TSUGUMI_REMOTE_TEST_RAW_WORKER")
    if not binary:
        pytest.skip("needs the raw C++ executable for a controlled namespace launcher")
    tools = tmp_path / "tools"
    tools.mkdir()
    child_pid = tmp_path / "child.pid"
    gate = tmp_path / "hold"
    os.mkfifo(gate)
    launcher = tools / "unshare"
    entry = R.log_entries((LogStream.output, "live entry\n"))
    later = R.log_entries((LogStream.build, "after restart\n"))
    entry_file = tmp_path / "entry"
    entry_file.write_bytes(entry)

    def log_slice(job, offset, limit=1 << 20):
        reply = peer.call(R.RequestBody.StatusRequest, R.StatusRequestT(logOffset=offset, logLimit=limit), job=job)
        assert reply.bodyType == R.ReplyBody.JobStatus, vars(reply.body)
        return reply.body.logOffset, reply.body.logSize, bytes(reply.body.logBytes) if reply.body.logBytes is not None else b""

    # Like the invocation, append a flushed log entry to the job's log.
    launcher.write_text('#!/bin/sh\nfor arg do test "$arg" != --check-namespace || exit 0; done\n'
                        'for arg do case "$arg" in */work) mkdir -p "$arg/result" && '
                        'cat "$TEST_ENTRY" >> "$arg/result/logs";; esac; done\n'
                        'echo partial-log\necho $$ > "$TEST_CHILD_PID"\nread -r line < "$TEST_GATE"\n')
    launcher.chmod(0o755)
    peer = Worker(tmp_path, binary, env={**os.environ,
        "PATH": str(tools) + os.pathsep + os.environ["PATH"],
        "TEST_CHILD_PID": str(child_pid), "TEST_GATE": str(gate), "TEST_ENTRY": str(entry_file)})
    first, second = "7" * 64, "8" * 64
    directory = peer.state / "projects" / peer.scope / "jobs" / first

    def child(previous=None):
        try:
            pid = int(child_pid.read_text())
            return pid if pid != previous else None
        except (FileNotFoundError, ValueError):
            return None  # The launcher may still be writing its PID file.

    fingerprints = {}
    try:
        digest = peer.upload(first, b"orphan input")
        spec = peer.spec(digest)
        fingerprints[first] = hashlib.sha256(spec).hexdigest()
        accepted = peer.call(R.RequestBody.SubmitRequest, R.SubmitRequestT(spec=spec), job=first)
        assert accepted.body.state == R.JobState.Queued
        pid = process_file(peer.process, child_pid, child, timeout=TIMEOUT)
        assert pid is not None and Path(f"/proc/{pid}").exists()
        # The running job's log arrives in slices bounded by the worker.
        assert log_slice(first, 0, 5) == (0, len(entry), entry[:5])
        assert log_slice(first, 5) == (5, len(entry), entry[5:])
        # A removal by the external jobs command changes the in-memory
        # queue while the sole execution slot is still held by the first job.
        queued = "6" * 64
        queued_spec = peer.spec(peer.upload(queued, b"queued input"))
        accepted = peer.call(R.RequestBody.SubmitRequest, R.SubmitRequestT(spec=queued_spec), job=queued)
        assert accepted.body.state == R.JobState.Queued

        def wait_for_count(expected):
            deadline = time.monotonic() + 5
            while True:
                caps = peer.call(R.RequestBody.ProbeRequest, R.ProbeRequestT(), scoped=False).body
                if caps.activeJobs == expected:
                    return
                assert time.monotonic() < deadline, vars(caps)
                time.sleep(0.05)

        wait_for_count(2)
        subprocess.run([binary, "jobs", "remove", "--active",
                        f"{peer.scope}/{queued}", "--state-dir", str(peer.state)],
                       check=True, capture_output=True)
        wait_for_count(1)
        assert peer.wait_state(queued, R.JobState.Released).state == R.JobState.Released
        peer.restart()
        # A cursor survives the listener restart and returns only new bytes.
        cursor = len(entry)
        assert log_slice(first, cursor) == (cursor, cursor, b"")
        with (directory / "work" / "result" / "logs").open("ab") as log:
            log.write(later)
        assert log_slice(first, cursor) == (cursor, cursor + len(later), later)
        acknowledged = peer.call(R.RequestBody.CancelRequest,
                                 R.CancelRequestT(fingerprint=fingerprints[first]), job=first)
        assert acknowledged.body.state in (R.JobState.Cancelling, R.JobState.Cancelled)
        wait_for_exit(pid, timeout=TIMEOUT)
        peer.wait_state(first, R.JobState.Cancelled)
        cancelled = peer.call(R.RequestBody.StatusRequest, R.StatusRequestT(), job=first)
        assert cancelled.body.state == R.JobState.Cancelled
        blob = peer.call(R.RequestBody.GetBlobRequest, R.GetBlobRequestT(digest=digest), job=first)
        assert blob.bodyType == R.ReplyBody.BlobChunk and bytes(blob.body.bytes) == b"orphan input"
        assert "partial-log" in (directory / "work" / "adapter.log").read_text()
        # Cancellation keeps the log until release, for the same core life only.
        assert log_slice(first, 0) == (0, cursor + len(later), entry + later)
        with (directory / "work" / "result" / "logs").open("ab") as log:
            log.write(b"x" * (300 << 10))
        assert len(log_slice(first, 0)[2]) == 256 << 10
        # A new life cannot collect the old result, but can use the freed slot.
        peer.core_life_id = "f" * 64
        other = peer.call(R.RequestBody.StatusRequest, R.StatusRequestT(), job=first)
        assert other.bodyType == R.ReplyBody.Failure
        peer.call(R.RequestBody.ProbeRequest, R.ProbeRequestT())
        digest = peer.upload(second, b"next input")
        spec = peer.spec(digest)
        fingerprints[second] = hashlib.sha256(spec).hexdigest()
        peer.call(R.RequestBody.SubmitRequest, R.SubmitRequestT(spec=spec), job=second)
        peer.wait_state(second, R.JobState.Running)
        assert process_file(peer.process, child_pid, lambda: child(previous=pid), timeout=TIMEOUT) is not None
        peer.call(R.RequestBody.CancelRequest,
                  R.CancelRequestT(fingerprint=fingerprints[second]), job=second)
        peer.wait_state(second, R.JobState.Cancelled)
        assert "partial-log" in (directory / "work" / "adapter.log").read_text()
    finally:
        try:
            if peer.process.poll() is not None:
                peer.start()
            for job, fingerprint in fingerprints.items():
                peer.call(R.RequestBody.CancelRequest, R.CancelRequestT(fingerprint=fingerprint), job=job)
                peer.wait_state(job, R.JobState.Failed, R.JobState.Cancelled)
        finally:
            peer.close()


def test_bounded_frames_and_single_listener(worker):
    for raw in (struct.pack("<I", (18 << 20) + 1), struct.pack("<I", 24) + bytes(24)):
        with socket.create_connection(("127.0.0.1", worker.port)) as connection:
            context = TLS.client_context(worker.identity, worker.state / "identity.pem")
            with context.wrap_socket(connection, server_hostname=None) as secure:
                secure.sendall(raw)
                with secure.makefile("rb") as stream:
                    error = R.read(stream).payload
            assert error.bodyType == R.ReplyBody.Failure and error.body.code == R.ErrorCode.Invalid
    command = list(worker.command) + ["--socket", str(worker.root / "duplicate.sock")]
    refused = subprocess.run(command, env=worker.env, capture_output=True, text=True, timeout=30)
    assert refused.returncode != 0 and "already running" in refused.stderr, refused.stderr
    with subprocess.Popen(command, env=worker.env, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL) as duplicate:
        ready = worker.state / "worker.ready"

        def duplicate_ready():
            published = WorkerReady.GetRootAs(ready.read_bytes())
            return published if published.Pid() == duplicate.pid else None

        started = process_file(duplicate, ready, duplicate_ready, timeout=TIMEOUT)
        if started:
            duplicate.terminate()
        assert duplicate.wait() != 0 and started is None
    assert worker.call(R.RequestBody.ProbeRequest, R.ProbeRequestT()).body.instanceId == worker.instance


def test_limits_require_delegation(worker):
    job = "9" * 64
    digest = worker.upload(job, b"input")
    spec = R.JobSpecT.InitFromPackedBuf(worker.spec(digest))
    spec.cpuMillis = 500
    spec.memoryBytes = 256 << 20
    response = worker.call(R.RequestBody.SubmitRequest, R.SubmitRequestT(spec=R.pack(spec)), job=job)
    assert response.bodyType == R.ReplyBody.Failure and response.body.code == R.ErrorCode.Rejected


def test_limits_respect_delegated_parent_capacity(worker, tmp_path):
    # Use only a new, empty subtree of the test runner's existing delegation.
    parent = Path("/sys/fs/cgroup") / ("tsugumi-test-" + uuid4().hex)
    try:
        parent.mkdir()
    except OSError as error:
        pytest.skip(f"no writable test delegation: {error}")
    child = parent / "jobs"
    try:
        if not {"cpu", "memory"} <= set((parent / "cgroup.controllers").read_text().split()):
            pytest.skip("test runner has no delegated CPU and memory controllers")
        (parent / "cgroup.subtree_control").write_text("+cpu +memory")
        (parent / "cpu.max").write_text("25000 100000")
        (parent / "memory.max").write_text(str(128 << 20))
        child.mkdir()
        root = tmp_path / "delegated"
        root.mkdir()
        peer = Worker(root, worker.command[0], extra=("--cgroup-root", str(child)))
        try:
            assert peer.caps.resourceLimits
            assert 0 < peer.caps.cpuCapacityMillis <= 250
            assert 0 < peer.caps.memoryCapacityBytes <= 128 << 20
            job = "a" * 64
            digest = peer.upload(job, b"input")
            spec = R.JobSpecT.InitFromPackedBuf(peer.spec(digest))
            for field, value in (("cpuMillis", 251), ("memoryBytes", 129 << 20)):
                setattr(spec, field, value)
                response = peer.call(R.RequestBody.SubmitRequest, R.SubmitRequestT(spec=R.pack(spec)), job=job)
                assert response.bodyType == R.ReplyBody.Failure and response.body.code == R.ErrorCode.Rejected
                assert "capacity" in R.string(response.body.message)
                setattr(spec, field, 0)
        finally:
            peer.close()
    finally:
        if child.exists():
            child.rmdir()
        parent.rmdir()


def test_card_secret_names_and_delivery_admission(worker):
    """A spec names its Card secrets only; their values are accepted once, for
    the job's fingerprint, while the job waits for them, and never kept."""
    job = "a" * 64
    digest = worker.upload(job, b"input")
    spec = R.JobSpecT.InitFromPackedBuf(worker.spec(digest))
    for names in (["Token"], ["token", "token"], ["x" * 65]):
        spec.secrets = names
        refused = worker.call(R.RequestBody.SubmitRequest, R.SubmitRequestT(spec=R.pack(spec)), job=job)
        assert refused.bodyType == R.ReplyBody.Failure and refused.body.code == R.ErrorCode.Invalid, names
    spec.secrets = ["token"]
    packed = R.pack(spec)
    fingerprint = hashlib.sha256(packed).hexdigest()
    accepted = worker.call(R.RequestBody.SubmitRequest, R.SubmitRequestT(spec=packed), job=job)
    assert accepted.bodyType == R.ReplyBody.JobStatus, vars(accepted.body)
    sentinel = "raw-card-secret-sentinel-0d4c9e"

    def deliver(fingerprint, name="token"):
        body = R.JobSecretsRequestT(fingerprint=fingerprint,
                                    secrets=[R.CardSecretT(name=name, value=sentinel)])
        return worker.call(R.RequestBody.JobSecretsRequest, body, job=job)

    # The fixture derivation never builds, so the job never waits for them.
    for refused in (deliver(fingerprint), deliver("0" * 64), deliver(fingerprint, "other")):
        assert refused.bodyType == R.ReplyBody.Failure and refused.body.code == R.ErrorCode.Rejected
    status = worker.call(R.RequestBody.StatusRequest, R.StatusRequestT(), job=job)
    assert not status.body.secretsWanted
    other = worker.call(R.RequestBody.JobSecretsRequest, R.JobSecretsRequestT(
        fingerprint=fingerprint, secrets=[R.CardSecretT(name="token", value=sentinel)]),
        job=job, coreLifeId="f" * 64)
    assert other.bodyType == R.ReplyBody.Failure and other.body.code == R.ErrorCode.Rejected
    worker.wait_state(job, R.JobState.Succeeded, R.JobState.Failed)
    worker.close()
    leaks = [str(f) for f in worker.root.rglob("*")
             if f.is_file() and not f.is_symlink() and sentinel.encode() in f.read_bytes()]
    assert not leaks


def test_listener_shutdown_unblocks_secret_delivery_to_a_stalled_reader(tmp_path):
    binary = os.environ.get("TSUGUMI_REMOTE_TEST_RAW_WORKER")
    if not binary:
        pytest.skip("needs the raw C++ executable for a controlled namespace launcher")
    tools = tmp_path / "tools"
    tools.mkdir()
    launcher = tools / "unshare"
    reading = tmp_path / "pipe-readable"
    launcher.write_text(f"""#!{sys.executable}
import fcntl, select, sys
from pathlib import Path

if "--check-namespace" in sys.argv:
    sys.exit(0)
work = Path(sys.argv[sys.argv.index("--invoke") + 1])
# Make the fixture independent of the system's default pipe capacity.
fcntl.fcntl(6, fcntl.F_SETPIPE_SZ, 4096)
(work / "secrets-wanted").touch()
if select.select([6], [], [], 20)[0]:
    Path({str(reading)!r}).touch()
# Retain the read end without consuming the frame until cancelled.
select.select([], [], [], 30)
""")
    launcher.chmod(0o755)
    peer = Worker(tmp_path, binary, env={**os.environ,
        "PATH": str(tools) + os.pathsep + os.environ["PATH"]})
    job = "a" * 64
    fingerprint = None

    def wait_for_marker(path):
        deadline = time.monotonic() + 10
        while not path.exists() and time.monotonic() < deadline:
            assert peer.process.poll() is None
            time.sleep(0.02)
        assert path.exists(), (peer.root / "worker.log").read_text()

    try:
        spec = R.JobSpecT.InitFromPackedBuf(peer.spec(peer.upload(job, b"input")))
        spec.secrets = ["token"]
        packed = R.pack(spec)
        accepted = peer.call(R.RequestBody.SubmitRequest, R.SubmitRequestT(spec=packed), job=job)
        assert accepted.bodyType == R.ReplyBody.JobStatus, vars(accepted.body)
        fingerprint = hashlib.sha256(packed).hexdigest()
        marker = peer.journal(job).parent / "work" / "secrets-wanted"
        wait_for_marker(marker)
        body = R.JobSecretsRequestT(fingerprint=fingerprint, secrets=[
            R.CardSecretT(name="token", value="x" * (1 << 17))])
        with concurrent.futures.ThreadPoolExecutor(max_workers=1) as executor:
            delivery = executor.submit(peer.call, R.RequestBody.JobSecretsRequest, body, job=job)
            try:
                wait_for_marker(reading)
                peer.process.terminate()
                assert peer.process.wait(timeout=5) == 0
                assert delivery.result(timeout=5).bodyType == R.ReplyBody.Failure
            finally:
                if peer.process.poll() is None:
                    peer.process.kill()
                    peer.process.wait()
    finally:
        try:
            if fingerprint:
                if peer.process.poll() is not None:
                    peer.log.close()
                    peer.start()
                peer.call(R.RequestBody.CancelRequest, R.CancelRequestT(fingerprint=fingerprint), job=job)
                peer.wait_state(job, R.JobState.Cancelled)
        finally:
            peer.close()


@pytest.fixture
def strace():
    path = shutil.which("strace")
    if not path:
        pytest.skip("needs strace (provided by tests/ci-remote-worker.sh)")
    return path


def test_idle_listener_does_no_io_on_released_jobs(worker, strace):
    worker.close()
    jobs = worker.journal("0" * 64).parent.parent
    tombstone = R.pack(R.JournalStateT(state=R.JobState.Released, fingerprint="a" * 64))
    for i in range(128):
        job = jobs / f"{i:064x}"
        job.mkdir(mode=0o700)
        (job / "state").write_bytes(tombstone)

    trace = worker.root / "idle.trace"
    # Trace the listener from launch while keeping its PID as the test's child.
    # Include fd paths so a directory sync would show even without a new open.
    worker.command[:0] = [
        strace, "-D", "-y", "-s", "4096", "-o", str(trace),
        "-e", "trace=%file,getdents64,fsync,fdatasync,?poll,ppoll",
    ]
    worker.start()
    offset = trace.stat().st_size

    deadline = time.monotonic() + 10
    while True:
        with trace.open() as output:
            output.seek(offset)
            idle = output.readlines()[1:]  # The offset can land mid-syscall.
        if sum("(Timeout)" in line for line in idle) >= 4:
            break
        assert worker.process.poll() is None and time.monotonic() < deadline, "".join(idle)
        time.sleep(0.05)
    assert not [line for line in idle if "/projects" in line], "".join(idle)
    assert all((job / "state").read_bytes() == tombstone for job in jobs.iterdir())


def test_startup_recovers_crash_during_cleanup(worker, strace):
    job = "9" * 64
    blob = worker.upload(job, b"remove after committing the tombstone")
    state_file = worker.journal(job)
    directory = state_file.parent
    worker.close()
    # jobs remove and Release use the same scratch erasure. Kill the remover
    # at the first scratch chmod, after its durable Released write.
    result = subprocess.run(
        [strace, "-o", str(worker.root / "cleanup.trace"),
         "-e", "trace=fchmodat",
         "-e", "inject=fchmodat:signal=SIGKILL",
         worker.command[0], "jobs", "remove", f"{worker.scope}/{job}",
         "--state-dir", str(worker.state)],
        capture_output=True, text=True, check=False,
    )
    assert result.returncode == -signal.SIGKILL, result.stderr
    assert (directory / "blobs" / blob).is_file()
    persisted = state_file.read_bytes()
    assert R.JournalStateT.InitFromPackedBuf(persisted).state == R.JobState.Released

    worker.start()
    assert set(directory.iterdir()) == {state_file}
    assert state_file.read_bytes() == persisted
    late = worker.call(R.RequestBody.PutBlobRequest, R.put_blob_chunk(blob, 0, 0, b""), job=job)
    assert late.bodyType == R.ReplyBody.Failure and late.body.code == R.ErrorCode.Rejected


def test_jobs_command_lists_and_removes_only_chosen_jobs(worker):
    binary = worker.command[0]

    def jobs(*args):
        return subprocess.run([binary, "jobs", *args, "--state-dir", str(worker.state)],
                              capture_output=True, text=True, check=False)

    def listed(*args):
        result = jobs("list", "--json", *args)
        assert result.returncode == 0, result.stderr
        return {row["job_id"]: row for row in json.loads(result.stdout)["jobs"]}

    staged, cancelled, released = "a" * 64, "b" * 64, "f" * 64
    worker.upload(staged, b"staged input")
    for job in (cancelled, released):
        spec = worker.spec(worker.upload(job, b"input"))
        fingerprint = hashlib.sha256(spec).hexdigest()
        worker.call(R.RequestBody.CancelRequest, R.CancelRequestT(fingerprint=fingerprint), job=job)
    worker.call(R.RequestBody.ReleaseRequest, R.ReleaseRequestT(fingerprint=fingerprint), job=released)
    # Queued and running records need a listener that does not act on them.
    worker.close()
    project = worker.state / "projects" / worker.scope
    queued, running = "d" * 64, "e" * 64
    for job, state in ((queued, R.JobState.Queued), (running, R.JobState.Running)):
        (project / "jobs" / job).mkdir(mode=0o700)
        (project / "jobs" / job / "state").write_bytes(R.pack(R.JournalStateT(
            state=state, fingerprint="0" * 64, pid=4242, start=1, coreLifeId=worker.core_life_id)))
    lock = (project / "locks" / f"{running}.supervisor").open("w")
    fcntl.flock(lock, fcntl.LOCK_EX)

    queued_lock = project / "locks" / f"{queued}.supervisor"
    assert not queued_lock.exists()
    rows = listed()
    assert not queued_lock.exists(), "listing created a supervisor lock"
    assert set(rows) == {staged, cancelled, queued, running}
    assert rows[staged]["state"] == "uploading" and "never submitted" in rows[staged]["reason"]
    assert rows[cancelled]["state"] == "cancelled" and "not released" in rows[cancelled]["reason"]
    assert rows[running]["reason"] == "running (supervisor pid 4242)"
    assert all(row["project_scope"] == worker.scope
               and row["core_life_id"] == worker.core_life_id and row["bytes"] > 0
               and row["last_written"].endswith("Z") for row in rows.values())
    assert listed("--all")[released]["state"] == "released"
    text = jobs("list")
    assert text.returncode == 0 and staged[:12] in text.stdout and released[:12] not in text.stdout

    def name(job):
        return f"{worker.scope[:8]}/{job[:8]}"

    assert jobs("remove", staged[:8]).returncode != 0
    assert jobs("remove", f"{worker.scope}/{'9' * 64}").returncode != 0
    result = jobs("remove", name(staged), name(cancelled))
    assert result.returncode == 0, result.stderr
    assert sorted(path.name for path in (project / "jobs" / staged).iterdir()) == ["state"]
    assert set(listed()) == {queued, running}
    assert listed("--all")[cancelled]["state"] == "released"

    refused = jobs("remove", name(queued))
    assert refused.returncode != 0 and "--active" in refused.stderr
    assert listed()[queued]["state"] == "queued"
    refused = jobs("remove", "--active", name(running))
    assert refused.returncode != 0 and "supervisor process is running it" in refused.stderr
    lock.close()
    assert "no supervisor runs it" in listed()[running]["reason"]
    result = jobs("remove", "--active", name(queued), name(running))
    assert result.returncode == 0, result.stderr
    assert listed() == {}
    assert jobs("list").stdout.startswith("No job data")

    # The tombstone still rejects the removed job's late transfer.
    worker.start()
    late = worker.call(R.RequestBody.PutBlobRequest, R.put_blob_chunk(hashlib.sha256(b"x").hexdigest(), 1, 0, b"x"), job=staged)
    assert late.bodyType == R.ReplyBody.Failure and late.body.code == R.ErrorCode.Rejected

def test_dashboard_is_https_with_its_own_pinned_certificate(worker):
    status, html = worker.page("/")
    assert status == 200 and '<html lang="en">' in html
    certificate = worker.last_certificate
    assert worker.last_headers["X-Frame-Options"] == "DENY"
    assert "frame-ancestors 'none'" in worker.last_headers["Content-Security-Policy"]
    assert worker.last_headers["Cache-Control"] == "no-store"
    assert '<html lang="ja">' in worker.page("/", headers={"Accept-Language": "ja,en;q=0.8"})[1]
    assert '<html lang="ja">' in worker.page("/?lang=ja")[1]
    assert 'id="password-edit" hidden' in html
    for autocomplete in ('current-password', 'new-password'):
        assert f'autocomplete="{autocomplete}" required' in html
    for text in ("Change password", "Current password", "New password", "Confirm new password"):
        assert text in html
    # Hosts learn the certificate over the pinned mutual TLS link.
    probe = worker.call(R.RequestBody.ProbeRequest, R.ProbeRequestT(), scoped=False).body
    assert probe.dashboardPort == worker.dashboard_port
    assert R.string(probe.dashboardCertificateSha256) == hashlib.sha256(certificate).hexdigest()
    pem = worker.state / "dashboard-identity.pem"
    assert pem.stat().st_mode & 0o777 == 0o600
    assert "BEGIN PRIVATE KEY" in pem.read_text()
    # The same certificate after a restart.
    worker.restart()
    worker.page("/")
    assert worker.last_certificate == certificate
    # Hosts' mutual TLS jobs listener still refuses a peer without a key.
    stranger = TLS.identity(worker.root, "stranger")
    with pytest.raises((ssl.SSLError, OSError)):
        worker.call(R.RequestBody.ProbeRequest, R.ProbeRequestT(), scoped=False, identity=stranger)


def test_guest_sees_state_without_secrets(worker):
    job = "a" * 64
    worker.upload(job, b"staged input")
    status, state = worker.page("/api/state")
    assert status == 200 and state["role"] == "guest" and state["csrf"] == ""
    assert state["login"] == {"configured": True, "locked_seconds": 0}
    assert state["worker"]["contract"] == R.WORKER_CONTRACT
    assert state["worker"]["version"] == (Path(__file__).parents[2] / "VERSION").read_text().strip()
    assert state["worker"]["listen"] == f"tls://127.0.0.1:{worker.port}"
    assert state["worker"]["dashboard_port"] == worker.dashboard_port
    [row] = state["jobs"]
    assert row["job_id"] == job and row["state"] == "uploading" and row["bytes"] > 0
    assert "core_life_id" not in row
    listing = json.loads(subprocess.check_output(
        [worker.command[0], "jobs", "list", "--json", "--state-dir", str(worker.state)]))
    assert [{key: value for key, value in job.items() if key != "core_life_id"}
            for job in listing["jobs"]] == state["jobs"]
    assert set(state["disk"]) == {"measured", "store_bytes", "jobs_bytes", "free_bytes", "total_bytes"}
    assert state["settings"]["max_jobs"] == 1
    [host] = state["hosts"]
    assert host["key"] == TLS.public_key(worker.identity) and host["comment"] == "test host"
    assert host["last_seen"].endswith("Z")
    assert worker.initial_password not in json.dumps(state)


def test_dashboard_measures_disk_use_without_holding_up_the_page(worker):
    # Walking a large store takes long: state answers at once, and a later
    # state carries the numbers the background walk found.
    worker.upload("a" * 64, b"staged input")
    deadline = time.monotonic() + 30
    while not (state := worker.page("/api/state")[1])["disk"]["measured"]:
        assert time.monotonic() < deadline
        time.sleep(0.1)
    assert state["disk"]["jobs_bytes"] > 0 and state["disk"]["total_bytes"] > 0


def collection(peer, *states, timeout=300):
    """The dashboard's record of the last store cleanup, once in one of `states`."""
    deadline = time.monotonic() + timeout
    while True:
        status, state = peer.page("/api/state")
        assert status == 200, state
        record = state["collection"]
        if record["state"] in states:
            return record
        assert record["state"] != "failed", record
        assert time.monotonic() < deadline, (record, (peer.root / "worker.log").read_text())
        time.sleep(0.1)


def in_store(peer, path):
    return peer.state / "store" / path.lstrip("/")


def test_store_cleanup_keeps_what_running_jobs_use(worker):
    store = worker.state / "store"
    # A finished and released job: nothing uses its output any more.
    done, running, again = "1" * 64, "3" * 64, "5" * 64
    plan = slow_plan(worker, "unused")
    fingerprint = submit_plan(worker, done, plan)
    realised(worker, done)
    unused, _, _ = slow_output(worker, plan)
    released = worker.call(R.RequestBody.ReleaseRequest, R.ReleaseRequestT(fingerprint=fingerprint), job=done)
    assert released.bodyType == R.ReplyBody.Ack, vars(released.body)
    assert collection(worker, "none")["deleted_paths"] == 0
    # A job whose Card runs while the store is cleaned up.
    spec = card_spec(worker, running, r"""
        for (int i = 0; i < 300 && !call.effects->cancelled(call.host); ++i) usleep(100000);
        std::puts("card finished");
    """)
    reply = worker.call(R.RequestBody.SubmitRequest, R.SubmitRequestT(spec=spec), job=running)
    assert reply.bodyType == R.ReplyBody.JobStatus, vars(reply.body)
    wait_status(worker, running, lambda s: s.activity == R.JobActivity.Card)
    output = R.string(R.JobSpecT.InitFromPackedBuf(spec).output)
    card_plan = json.loads(in_store(worker, output).read_text())
    used = [output, *card_plan["runs"], card_plan["worker"]]
    assert all(in_store(worker, path).exists() for path in used)
    # Only an administrator starts a cleanup.
    status, refusal = worker.page("/api/store/gc", body={})
    assert status == 401, refusal
    status, reply = worker.admin("/api/store/gc", {})
    assert status == 200, reply
    record = collection(worker, "done")
    assert record["kept_roots"] == 1, record
    assert record["deleted_paths"] > 0 and record["freed_bytes"] > 0, record
    assert record["started"] and record["finished"] and record["free_after"] > 0, record
    assert not unused.exists()
    assert all(in_store(worker, path).exists() for path in used), used
    # The running Card finishes as if nothing happened.
    record = worker.wait_state(running, R.JobState.Succeeded)
    logs = result_logs(worker, running, record)
    assert "card finished\n" in "".join(text for stream, text in logs if stream == LogStream.output)
    outcome = WorkerMessageT.InitFromPackedBuf(
        (worker.journal(running).parent / "work/result/worker.fb").read_bytes())
    assert outcome.valueType == WorkerPayload.WorkerResult
    # Its root went with its invocation, and a later job realises what the
    # cleanup removed again.
    assert not (worker.journal(running).parent / "work/nix-root").exists()
    submit_plan(worker, again, plan)
    realised(worker, again)
    assert (unused / "end").exists()
    # The CLI cleans up the same way; nothing runs now, so nothing is kept.
    result = subprocess.run([worker.command[0], "store", "gc", "--state-dir", str(worker.state)],
                            capture_output=True, text=True, check=True)
    assert "Deleted " in result.stdout, result.stdout
    record = collection(worker, "done")
    assert record["kept_roots"] == 0 and record["deleted_paths"] > 0, record
    assert not any(in_store(worker, path).exists() for path in used)
    assert not unused.exists()
    assert (store / "nix/store").is_dir()


def test_store_cleanup_waits_for_a_realising_job_and_holds_off_new_ones(gated_worker):
    peer, release = gated_worker
    building, later = "1" * 64, "3" * 64
    plan = slow_plan(peer, "gated", BUILD_GATE)
    submit_plan(peer, building, plan)
    wait_build_log(peer, building, "slow builder gated started")
    status, reply = peer.admin("/api/store/gc", {})
    assert status == 200, reply
    collection(peer, "waiting")
    # One cleanup at a time.
    status, refusal = peer.admin("/api/store/gc", {})
    assert status == 409 and "already running" in refusal["error"], refusal
    time.sleep(1)
    assert collection(peer, "waiting", "collecting")["state"] == "waiting"
    release.touch()
    realised(peer, building)
    record = collection(peer, "done")
    assert record["kept_roots"] <= 1, record
    # The finished build's output stays rooted only while its job runs; a
    # job after the cleanup realises its plan again.
    submit_plan(peer, later, plan)
    realised(peer, later)
    slow_output(peer, plan)


def test_cleanup_waiting_for_the_store_and_one_that_stopped(worker):
    """A cleanup waits while an invocation realises; one killed meanwhile shows as interrupted."""
    lock = os.open(worker.state / "store" / "collect.lock", os.O_RDWR | os.O_CREAT, 0o600)
    try:
        # As an invocation realising its environment holds it.
        fcntl.flock(lock, fcntl.LOCK_SH)
        cleanup = subprocess.Popen([worker.command[0], "store", "gc", "--state-dir", str(worker.state)],
                                   stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True)
        try:
            collection(worker, "waiting")
            status, refusal = worker.admin("/api/store/gc", {})
            assert status == 409, refusal
        finally:
            cleanup.kill()
            cleanup.wait()
        _, state = worker.page("/api/state")
        assert state["collection"]["state"] == "interrupted", state["collection"]
    finally:
        fcntl.flock(lock, fcntl.LOCK_UN)
        os.close(lock)
    # What a build stopped with its supervisor leaves, read-only as Nix's are.
    left = worker.state / "store/nix/var/nix/builds/nix-1-12345"
    (left / "build").mkdir(parents=True)
    (left / "build/partial").write_bytes(b"x" * 65536)
    (left / "build").chmod(0o500)
    status, reply = worker.admin("/api/store/gc", {})
    assert status == 200, reply
    record = collection(worker, "done")
    assert record["kept_roots"] == 0 and record["build_directories"] == 1, record
    assert record["freed_bytes"] >= 65536, record
    assert not left.exists()


def test_initial_admin_password_is_printed_once_and_only_stored_as_a_hash(worker):
    initial = worker.initial_password
    assert re.fullmatch(r"[2-9A-HJ-NP-Z]{20}", initial)
    assert worker.startup_output.splitlines() == [
        f"Initial administrator password: {initial}",
        "Change it on the dashboard or with tsugumi-workerd admin-password.",
    ]
    stored = worker.state / "admin-password"
    assert stored.stat().st_mode & 0o777 == 0o600
    original = stored.read_text()
    algorithm, log_n, r, p, salt, key = original.strip().split("$")
    assert (algorithm, log_n, r, p) == ("scrypt", "15", "8", "1")
    assert len(salt) == 32 and len(key) == 64
    for file in worker.state.rglob("*"):
        if file.is_file():
            assert initial.encode() not in file.read_bytes(), file
    worker.login(initial)
    worker.restart()
    assert worker.startup_output == ""
    assert stored.read_text() == original
    worker.login(initial)


def test_admin_password_cli_replaces_the_generated_password(worker):
    stored = worker.state / "admin-password"
    salt = stored.read_text().split("$")[4]
    worker.set_password()
    assert stored.read_text().split("$")[4] != salt
    assert ADMIN_PASSWORD not in stored.read_text()
    assert worker.page("/api/login", body={"password": worker.initial_password})[0] == 401
    worker.login(ADMIN_PASSWORD)


def test_changes_need_an_administrator_session(worker):
    other = TLS.public_key(TLS.identity(worker.root, "other-host"))
    changes = {
        "/api/jobs/remove": {"jobs": [f"{worker.scope}/{'a' * 64}"]},
        "/api/keys/add": {"key": other},
        "/api/keys/remove": {"key": TLS.public_key(worker.identity)},
        "/api/settings": {"settings": {"name": "x", "listen_address": "127.0.0.1", "port": 1,
                                       "dashboard_port": 2, "max_jobs": 1, "nix_max_jobs": 0,
                                       "nix_cores": 0, "pull_caches": []}},
        "/api/restart": {"mode": "now"},
        "/api/password": {"current_password": worker.initial_password, "new_password": ADMIN_PASSWORD,
                          "confirm_password": ADMIN_PASSWORD},
    }
    keys, settings = worker.authorized.read_bytes(), worker.settings_file.read_bytes()
    for path, body in changes.items():
        assert worker.page(path, body=body)[0] == 401, path
    session = worker.login()
    status, _ = worker.page("/api/login", body={"password": worker.initial_password})
    assert status == 200
    worker_cookie = worker.last_headers["Set-Cookie"]
    assert worker_cookie.startswith("__Host-tsugumi=")
    for attribute in ("Path=/", "Secure", "HttpOnly", "SameSite=Strict", "Max-Age="):
        assert attribute in worker_cookie
    # A session alone is not enough: the page's CSRF token, a JSON body and
    # the page's own origin are required too.
    path, body = "/api/keys/add", changes["/api/keys/add"]
    assert worker.page(path, body=body, session={**session, "csrf": ""})[0] == 403
    assert worker.page(path, body=body, session={**session, "csrf": "0" * 64})[0] == 403
    assert worker.page(path, body=body, session=session,
                       headers={"Origin": "https://attacker.example"})[0] == 403
    assert worker.page(path, body=body, session=session, headers={"Sec-Fetch-Site": "cross-site"})[0] == 403
    assert worker.page(path, body=body, session=session, headers={"Content-Type": "text/plain"})[0] == 403
    assert worker.page(path, body=body, session={**session, "cookie": "__Host-tsugumi=" + "0" * 64})[0] == 401
    assert worker.authorized.read_bytes() == keys and worker.settings_file.read_bytes() == settings

    assert worker.page(path, body=body, session=session)[0] == 200
    assert other in worker.authorized.read_text()
    assert worker.page("/api/keys/remove", body={"key": other}, session=session)[0] == 200
    assert worker.authorized.read_bytes() == keys
    # Logging out ends the session.
    assert worker.page("/api/logout", body={}, session=session)[0] == 200
    assert "Max-Age=0" in worker.last_headers["Set-Cookie"]
    assert worker.page(path, body=body, session=session)[0] == 401
    assert worker.page("/api/state", session=session)[1]["role"] == "guest"


def test_dashboard_changes_the_password_and_ends_other_sessions(worker):
    session, other = worker.login(), worker.login()
    path = "/api/password"
    body = {"current_password": worker.initial_password, "new_password": ADMIN_PASSWORD,
            "confirm_password": ADMIN_PASSWORD}
    assert worker.page(path, body=body, session={**session, "csrf": ""})[0] == 403
    assert worker.page(path, body=body, session=session, headers={"Origin": "https://other.example"})[0] == 403
    assert worker.page(path, body={**body, "confirm_password": "different"}, session=session) == (
        400, {"error": "password_mismatch"})
    for short_or_long in ("é" * 3, "é" * 513):
        assert worker.page(path, body={**body, "new_password": short_or_long,
                                       "confirm_password": short_or_long}, session=session) == (
            400, {"error": "password_length"})
    stored = worker.state / "admin-password"
    salt = stored.read_text().split("$")[4]
    assert worker.admin(path, body, session) == (200, {})
    assert stored.read_text().split("$")[4] != salt
    assert ADMIN_PASSWORD not in stored.read_text()
    assert worker.page("/api/state", session=session)[1]["role"] == "admin"
    assert worker.page("/api/state", session=other)[1]["role"] == "guest"
    assert worker.admin(path, body, other)[0] == 401
    assert worker.page("/api/login", body={"password": worker.initial_password})[0] == 401
    worker.login(ADMIN_PASSWORD)


@pytest.mark.parametrize("change_attempts", [False, True], ids=["login", "shared"])
def test_wrong_passwords_lock_both_password_checks(worker, change_attempts):
    session = worker.login()
    login = {"password": "wrong password"}
    change = {"current_password": "wrong password", "new_password": ADMIN_PASSWORD,
              "confirm_password": ADMIN_PASSWORD}
    for i in range(4):
        if change_attempts and i % 2 == 0:
            status, reply = worker.admin("/api/password", change, session)
        else:
            status, reply = worker.page("/api/login", body=login)
        assert status == 401 and reply == {"error": "wrong_password", "locked_seconds": 0}
    status, reply = (worker.admin("/api/password", change, session) if change_attempts
                     else worker.page("/api/login", body=login))
    assert status == 401 and reply["error"] == "wrong_password" and 55 <= reply["locked_seconds"] <= 60
    # While locked even the right password is not checked.
    status, reply = worker.page("/api/login", body={"password": worker.initial_password})
    assert status == 429 and reply["error"] == "locked" and reply["locked_seconds"] > 0
    assert worker.page("/api/state")[1]["login"]["locked_seconds"] > 0
    assert "Set-Cookie" not in worker.last_headers
    status, reply = worker.admin("/api/password", {**change, "current_password": worker.initial_password}, session)
    assert status == 429 and reply["error"] == "locked" and reply["locked_seconds"] > 0


def test_administrator_removes_jobs_like_the_cli(worker):
    selected, cli, keep = (letter * 64 for letter in "abc")
    for job in (selected, cli, keep):
        worker.upload(job, b"staged input")
    path = "/api/jobs/remove"
    body = {"jobs": [f"{worker.scope}/{selected}"]}
    assert worker.page(path, body=body)[0] == 401
    status, removed = worker.admin(path, body)
    assert status == 200 and removed["results"][0]["status"] == "removed"
    subprocess.run([worker.command[0], "jobs", "remove", "--state-dir", str(worker.state),
                    f"{worker.scope}/{cli}"], check=True, capture_output=True)
    assert list(worker.journal(selected).parent.iterdir()) == [worker.journal(selected)]
    assert worker.journal(selected).read_bytes() == worker.journal(cli).read_bytes()
    assert R.JournalStateT.InitFromPackedBuf(worker.journal(selected).read_bytes()).state == R.JobState.Released
    status, state = worker.page("/api/state")
    assert [row["job_id"] for row in state["jobs"]] == [keep]
    late = worker.call(R.RequestBody.PutBlobRequest,
                       R.put_blob_chunk(hashlib.sha256(b"x").hexdigest(), 1, 0, b"x"), job=selected)
    assert late.bodyType == R.ReplyBody.Failure and late.body.code == R.ErrorCode.Rejected


def settings_of(worker, **values):
    status, state = worker.page("/api/state")
    assert status == 200
    return {**state["settings"], **values}


def test_settings_are_saved_as_text_and_persist(worker):
    session = worker.login()
    chosen = settings_of(worker, name="研究室 GPU", max_jobs=3, nix_max_jobs=2, nix_cores=1,
                         pull_caches=[{"url": "file:///srv/cache", "public_key": "lab-1:AAAA"}])
    before = worker.settings_file.read_bytes()
    for wrong in ({"pull_caches": [{"url": "ftp://cache", "public_key": "k:AAAA"}]},
                  {"pull_caches": [{"url": "https://user@cache", "public_key": "k:AAAA"}]},
                  {"pull_caches": [{"url": "https://cache", "public_key": "nokey"}]},
                  {"name": "two\nlines"}, {"max_jobs": 0}, {"max_jobs": 70000},
                  {"listen_address": "worker.example"}, {"port": 8800, "dashboard_port": 8800}):
        status, reply = worker.admin("/api/settings", {"settings": {**chosen, **wrong}}, session)
        assert status == 400, (wrong, reply)
    missing = dict(chosen)
    del missing["nix_cores"]
    assert worker.admin("/api/settings", {"settings": missing}, session)[0] == 400
    assert worker.settings_file.read_bytes() == before

    status, state = worker.admin("/api/settings", {"settings": chosen}, session)
    assert status == 200 and state["settings"] == chosen
    assert worker.settings_file.stat().st_mode & 0o777 == 0o600
    assert json.loads(worker.settings_file.read_text()) == chosen
    probe = worker.call(R.RequestBody.ProbeRequest, R.ProbeRequestT(), scoped=False).body
    assert R.string(probe.label) == "研究室 GPU" and probe.maxJobs == 3
    assert state["worker"]["name"] == "研究室 GPU"

    worker.restart()
    assert worker.page("/api/state")[1]["settings"] == chosen
    # Concurrency follows a save at once; Nix parallelism waits for a restart.
    status, state = worker.admin("/api/settings", {"settings": {**chosen, "nix_cores": 4}})
    assert status == 200 and state["worker"]["restart_required"]


def test_hand_written_settings_with_unquoted_keys_start_the_worker(worker):
    worker.process.kill()
    worker.process.wait()
    worker.close()
    # What a person writes while the worker is stopped: bare keys, trailing commas.
    worker.settings_file.write_text(f"""{{
  name: "手書き",
  listen_address: "127.0.0.1",
  port: {worker.port},
  dashboard_port: {worker.dashboard_port},
  max_jobs: 2,
  pull_caches: [
    {{ url: "file:///srv/cache", public_key: "lab-1:AAAA", }},
  ],
}}
""")
    worker.start()
    expected = {"name": "手書き", "listen_address": "127.0.0.1", "port": worker.port,
                "dashboard_port": worker.dashboard_port, "max_jobs": 2, "nix_max_jobs": 0, "nix_cores": 0,
                "pull_caches": [{"url": "file:///srv/cache", "public_key": "lab-1:AAAA"}]}
    status, state = worker.page("/api/state")
    assert status == 200 and state["settings"] == expected
    probe = worker.call(R.RequestBody.ProbeRequest, R.ProbeRequestT(), scoped=False).body
    assert R.string(probe.label) == "手書き" and probe.maxJobs == 2
    # The dashboard writes the canonical quoted form back.
    status, _ = worker.admin("/api/settings", {"settings": expected})
    assert status == 200
    text = worker.settings_file.read_text()
    assert text.startswith('{\n  "name": "手書き",\n') and json.loads(text) == expected


def test_saved_concurrency_applies_to_the_next_jobs(tmp_path):
    binary = os.environ.get("TSUGUMI_REMOTE_TEST_DAEMON")
    if not binary:
        pytest.skip("set TSUGUMI_REMOTE_TEST_DAEMON to the packaged tsugumi-workerd")
    peer = Worker(tmp_path, binary, max_jobs=8)
    try:
        assert peer.caps.maxJobs == 8
        session = peer.login()

        def concurrency(count):
            status, state = peer.admin("/api/settings", {"settings": settings_of(peer, max_jobs=count)}, session)
            assert status == 200 and state["settings"]["max_jobs"] == count, state
            probe = peer.call(R.RequestBody.ProbeRequest, R.ProbeRequestT(), scoped=False).body
            assert probe.maxJobs == count

        concurrency(1)
        first, second = "1" * 64, "3" * 64
        first_plan = slow_plan(peer, "one-first", "sleep 4")
        submit_plan(peer, first, first_plan)
        second_plan = slow_plan(peer, "one-second", "sleep 1")
        submit_plan(peer, second, second_plan)
        realised(peer, second)
        _, second_start, _ = slow_output(peer, second_plan)
        realised(peer, first)
        _, _, first_end = slow_output(peer, first_plan)
        assert second_start >= first_end, "a second job started beyond the saved concurrency"

        concurrency(2)
        long_job, short_job = "5" * 64, "7" * 64
        long_job_plan = slow_plan(peer, "two-long", "sleep 15")
        submit_plan(peer, long_job, long_job_plan)
        short_job_plan = slow_plan(peer, "two-short", "sleep 2")
        submit_plan(peer, short_job, short_job_plan)
        realised(peer, short_job)
        _, short_start, short_end = slow_output(peer, short_job_plan)
        realised(peer, long_job)
        _, long_start, long_end = slow_output(peer, long_job_plan)
        assert long_start < short_end and short_start < long_end, "the raised concurrency did not apply"
    finally:
        peer.close()


def test_worker_pull_cache_serves_substitution(worker):
    tag = "cached-" + uuid4().hex[:12]
    derivation, output = slow_plan(worker, tag)
    # The host's pull cache holds only the derivation. The output is in a
    # cache that only the worker's own settings name.
    subprocess.run(["nix", "build", "--no-link", f"{derivation}^out"], check=True)
    cache = worker.root / "worker-cache"
    key, public = worker.root / "worker-key", worker.root / "worker-key.pub"
    subprocess.run(["nix-store", "--generate-binary-cache-key", "worker-fixture",
                    str(key), str(public)], check=True)
    subprocess.run(["nix", "--extra-experimental-features", "nix-command", "copy",
                    "--to", f"{cache.as_uri()}?secret-key={key}", output], check=True)
    status, _ = worker.admin("/api/settings", {"settings": settings_of(worker, pull_caches=[
        {"url": cache.as_uri(), "public_key": public.read_text().strip()}])})
    assert status == 200
    job = "a" * 64
    submit_plan(worker, job, (derivation, output))
    logs, environment = realised(worker, job)
    assert not environment.built, vars(environment)
    assert f"slow builder {tag} started" not in logs
    assert (worker.state / "store" / output.lstrip("/")).exists()


def test_administrator_restarts_the_listener(worker):
    session = worker.login()
    pid = worker.process.pid
    ready = worker.state / "worker.ready"

    def restarted(mode):
        before = ready.stat().st_mtime_ns
        assert worker.admin("/api/restart", {"mode": mode}, session)[0] == 200
        deadline = time.monotonic() + 30
        while not (ready.exists() and ready.stat().st_mtime_ns != before):
            assert worker.process.poll() is None and time.monotonic() < deadline, \
                (worker.root / "worker.log").read_text()
            time.sleep(0.1)
        published = WorkerReady.GetRootAs(ready.read_bytes())
        assert published.Pid() == pid, "the listener starts again in its own process"
        worker.port, worker.dashboard_port = published.Port(), published.DashboardPort()

    status, state = worker.admin("/api/settings", {"settings": settings_of(worker, nix_cores=2)}, session)
    assert state["worker"]["restart_required"]
    restarted("now")
    status, state = worker.page("/api/state")
    assert status == 200 and not state["worker"]["restart_required"]
    # Sessions end with the listener.
    assert state["role"] == "guest" and worker.page("/api/state", session=session)[1]["role"] == "guest"
    session = worker.login()
    restarted("after_jobs")
    assert worker.call(R.RequestBody.ProbeRequest, R.ProbeRequestT()).body.instanceId == worker.instance


def test_host_shows_the_dashboard_by_url_and_certificate(worker):
    host = Host(worker.root / "host")
    try:
        host_key = R.string(host.call("ExecutionServicesRequest").hostPublicKey)
        with worker.authorized.open("a") as keys:
            keys.write(host_key + "\n")
        worker_key = next(line.split("public key: ", 1)[1]
                          for line in (worker.root / "worker.log").read_text().splitlines()
                          if "public key: " in line)
        worker.admin("/api/settings", {"settings": settings_of(worker, name="Scratch")})
        registration = dict(id="scratch-worker", name="Scratch worker",
                            endpoint=f"tls://127.0.0.1:{worker.port}", workerPublicKey=worker_key)
        host.call("ExecutionServicePutRequest", **registration, verify=True)
        [entry] = [service for service in host.call("ExecutionServicesRequest").services
                   if R.string(service.id) == registration["id"]]
        caps = entry.capabilities
        assert R.string(caps.workerLabel) == "Scratch"
        assert R.string(caps.dashboardUrl) == f"https://127.0.0.1:{worker.dashboard_port}/"
        worker.page("/")
        assert R.string(caps.dashboardCertificateSha256) == hashlib.sha256(worker.last_certificate).hexdigest()
    finally:
        host.close()


class OldWorker:
    """A worker that advertises a different contract in its probe reply."""

    revision = "0ld0rev"

    def __init__(self, root):
        self.identity = TLS.identity(root, "old-worker")
        self.public_key = TLS.public_key(self.identity)
        context = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
        context.minimum_version = context.maximum_version = ssl.TLSVersion.TLSv1_3
        context.load_cert_chain(str(self.identity))
        self.listener = socket.create_server(("127.0.0.1", 0))
        self.port = self.listener.getsockname()[1]
        self.thread = threading.Thread(target=self.serve, args=(context,), daemon=True)
        self.thread.start()

    def serve(self, context):
        while True:
            try:
                peer, _ = self.listener.accept()
            except OSError:
                return
            with peer:
                try:
                    with context.wrap_socket(peer, server_side=True) as secure, secure.makefile("rwb") as stream:
                        assert R.read(stream).payload.bodyType == R.RequestBody.ProbeRequest
                        caps = R.CapabilitiesT(serverId="f" * 64, nativeSystem="x86_64-linux",
                                               systems=["x86_64-linux"], maxJobs=1,
                                               workerContract=R.WORKER_CONTRACT + 1, revision=self.revision)
                        stream.write(R.frame(R.reply(R.ReplyBody.Capabilities, caps)))
                        stream.flush()
                except (OSError, EOFError, AssertionError):
                    pass

    def close(self):
        # Closing alone does not wake accept() in the serving thread on Linux.
        self.listener.shutdown(socket.SHUT_RDWR)
        self.listener.close()
        self.thread.join()


def test_a_worker_from_another_revision_is_reported_out_of_date_and_kept_from_runs(worker, tmp_path):
    # The real worker says which contract it speaks and which revision it was built from.
    assert worker.caps.workerContract == R.WORKER_CONTRACT
    revision = R.string(worker.caps.revision) or ""
    status, state = worker.page("/api/state")
    assert status == 200
    assert state["worker"]["contract"] == R.WORKER_CONTRACT and state["worker"]["revision"] == revision
    started = (worker.root / "worker.log").read_text()
    assert f"worker contract {R.WORKER_CONTRACT}, revision {revision or 'unknown'}" in started

    old = OldWorker(tmp_path / "old")
    host = Host(tmp_path / "host")
    try:
        registration = dict(id="old-worker", name="Old worker", endpoint=f"tls://127.0.0.1:{old.port}",
                            workerPublicKey=old.public_key)
        host.call("ExecutionServicePutRequest", **registration, verify=False)
        # Verifying records it as it reports itself, and says it is out of date.
        services = host.call("ExecutionServicePutRequest", **registration, verify=True)
        assert services.workerContract == R.WORKER_CONTRACT
        entry = next(s for s in services.services if R.string(s.id) == "old-worker")
        assert entry.outdated
        assert entry.capabilities.workerContract == R.WORKER_CONTRACT + 1
        assert R.string(entry.capabilities.revision) == OldWorker.revision

        # A project's catalog keeps it from runs, with the sentence a run's failure carries.
        project, control = tmp_path / "project", tmp_path / "control"
        project.mkdir()
        control.mkdir()
        authorization = host.call("ExecutionProjectAuthorizeRequest", projectId="p" * 16,
                                  path=str(project), controlDir=str(control))
        assert authorization.available, "the test filesystem records no birth time"
        capability = Path(R.string(authorization.capabilityFile)).read_text()
        endpoint = R.string(authorization.endpoint).removeprefix("unix:")
        with socket.socket(socket.AF_UNIX, socket.SOCK_STREAM) as peer:
            peer.connect(endpoint)
            peer.sendall(R.frame(R.broker_request(capability, R.RequestBody.CatalogRequest, R.CatalogRequestT())))
            with peer.makefile("rb") as stream:
                catalog = R.read(stream).payload.body
        target = next(t for t in catalog.services if R.string(t.id) == "old-worker")
        assert not target.available
        assert R.string(target.unavailableReason).startswith(
            f"Worker old-worker is out of date (worker contract {R.WORKER_CONTRACT + 1}, revision "
            f"{OldWorker.revision}; this Tsugumi uses contract {R.WORKER_CONTRACT}). Rebuild the worker")
    finally:
        host.close()
        old.close()
