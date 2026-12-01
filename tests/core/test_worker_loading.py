"""The native ABI using real Card libraries and framed socketpairs."""

import array
import contextlib
import mmap
import os
from pathlib import Path
import select
import shutil
import socket
import struct
import subprocess
import sys
import textwrap

import flatbuffers
import pytest

from harness.native_card import RESULT_WRITER

from Tsugumi.Card.CardFailure import CardFailureT
from Tsugumi.Card.CardPort import CardPortT
from Tsugumi.Card.CardResult import CardResultT
from Tsugumi.Data.FailureKind import FailureKind
from Tsugumi.Worker.EnvVar import EnvVarT
from Tsugumi.Worker.WorkerCall import WorkerCallT
from Tsugumi.Worker.WorkerCancel import WorkerCancelT
from Tsugumi.Worker.ViewControlKind import ViewControlKind
from Tsugumi.Worker.ViewEventKind import ViewEventKind
from Tsugumi.Worker.ViewUuid import ViewUuidT
from Tsugumi.Worker.WorkerDisplay import WorkerDisplay
from Tsugumi.Worker.WorkerDisplayCredit import WorkerDisplayCreditT
from Tsugumi.Worker.WorkerViewEvent import WorkerViewEventT
from Tsugumi.Worker.WorkerViewReply import WorkerViewReplyT
from Tsugumi.Worker.WorkerMessage import WorkerMessage, WorkerMessageT
from Tsugumi.Worker.WorkerPayload import WorkerPayload
from Tsugumi.Worker.WorkerSharedInput import WorkerSharedInputT
from Tsugumi.Worker.WorkerStart import WorkerStartT

ROOT = Path(__file__).resolve().parents[2]
BUILD = Path(os.environ.get("TSUGUMI_BUILD_DIR", ROOT / "build"))
WORKER = Path(os.environ.get("TSUGUMI_WORKER", BUILD / "workerd/tsugumi-worker"))
PARAMS = bytes.fromhex("080000000400040004000000")


def packed(message, *, identifier=None):
    b = flatbuffers.Builder(256)
    b.Finish(message.Pack(b), file_identifier=identifier)
    return bytes(b.Output())


def c_bytes(value):
    return ", ".join(str(byte) for byte in value)


def library(tmp_path, source, name="card", *, result=None, include_abi=True):
    if not shutil.which("cc"):
        pytest.skip("needs a C compiler")
    lib = tmp_path / "lib"
    lib.mkdir(exist_ok=True)
    c = tmp_path / (name + ".c")
    result = packed(CardResultT(outputs=[])) if result is None else result
    preamble = "#include <tsugumi/card_abi.h>\n" + RESULT_WRITER if include_abi else ""
    c.write_text(preamble + textwrap.dedent(source).replace("RESULT_BYTES", c_bytes(result)))
    subprocess.run(
        ["cc", "-shared", "-fPIC", "-pthread", "-I", str(ROOT / "protocol/include"),
         str(c), "-o", str(lib / (name + ".so"))],
        check=True,
    )


@contextlib.contextmanager
def worker(package, *, startup=None, arguments=(), stdin=None):
    with contextlib.ExitStack() as stack:
        data, child_data = socket.socketpair()
        control, child_control = socket.socketpair()
        for channel in (data, child_data, control, child_control):
            stack.enter_context(channel)
        data.settimeout(5)
        launch = textwrap.dedent("""
            import fcntl, os, sys
            a, b = map(int, sys.argv[1:3])
            x, y = [fcntl.fcntl(fd, fcntl.F_DUPFD_CLOEXEC, 10) for fd in (a, b)]
            os.dup2(x, 3)
            os.dup2(y, 4)
            os.execv(sys.argv[3], sys.argv[3:])
        """)
        if not arguments:
            arguments = (str(WORKER), "--package", str(package))
        cwd = package.resolve()
        p = subprocess.Popen(
            [sys.executable, "-c", launch, str(child_data.fileno()),
             str(child_control.fileno()), *arguments],
            pass_fds=(child_data.fileno(), child_control.fileno()),
            cwd=cwd, env={**os.environ, "HOME": str(cwd), "TMPDIR": str(cwd / "tmp")},
            stdin=stdin, stdout=subprocess.PIPE, stderr=subprocess.PIPE,
        )
        child_data.close()
        child_control.close()
        if startup:
            send_message(data, WorkerMessageT(
                valueType=WorkerPayload.WorkerStart,
                value=WorkerStartT(environment=[
                    EnvVarT(name=k, value=v) for k, v in startup.items()
                ]),
            ))
        try:
            yield p, data, control
        finally:
            p.kill()
            out, err = p.communicate(timeout=5)
            if p.returncode not in (-9, 0):
                print("worker exit", p.returncode, out, err)


def send_call(data, tmp_path, call_id=1, *, deadline=None, inputs=(), outputs=(), artifact_directory=None, drain_display=False):
    call = WorkerCallT(inputs=list(inputs), outputs=list(outputs),
                       artifactDirectory=artifact_directory, deadlineMs=deadline,
                       drainDisplay=drain_display)
    send_message(data, WorkerMessageT(
        callId=call_id, valueType=WorkerPayload.WorkerCall, value=call,
    ))


def send_message(data, message):
    frame = packed(message, identifier=b"TSW0")
    data.sendall(struct.pack("<I", len(frame)) + frame)


def receive(data, *, unpack=True):
    def full(n):
        out = bytearray()
        while len(out) < n:
            part = data.recv(n - len(out))
            assert part, "worker ended without a result"
            out.extend(part)
        return out

    size, = struct.unpack("<I", full(4))
    message = WorkerMessage.GetRootAs(full(size))
    return WorkerMessageT.InitFromObj(message) if unpack else message


def test_worker_passes_inputs_and_schema_unopened(tmp_path):
    # Not a FlatBuffer: the worker hands input bytes to the Card's SDK as they are.
    port = CardPortT(name="reading", schema="producer-schema", bytes=list(PARAMS))
    library(tmp_path, f'''
        #include <tsugumi/card_abi.h>
        #include <stdio.h>
        #include <string.h>
        __attribute__((constructor)) static void loaded(void) {{ puts("loaded"); }}
        int tsugumi_main(const tsugumi_call* call, tsugumi_bytes* result) {{
          static const uint8_t wire[] = {{RESULT_BYTES}};
          if (call->abi_version != TSUGUMI_ABI_VERSION || call->input_count != 1) return 4;
          const tsugumi_input* input = &call->inputs[0];
          if (strcmp(input->name, "reading") || !input->schema ||
              strcmp(input->schema, "producer-schema")) return 6;
          static const uint8_t wanted[] = {{{c_bytes(PARAMS)}}};
          if (input->bytes.size != sizeof(wanted) ||
              memcmp(input->bytes.data, wanted, sizeof(wanted))) return 5;
          return write_result(call, result, wire, sizeof(wire));
        }}
    ''')
    with worker(tmp_path) as (p, data, _):
        send_call(data, tmp_path, inputs=[port])
        assert receive(data).valueType == WorkerPayload.WorkerResult
        data.shutdown(socket.SHUT_WR)
        assert p.stdout.read() == b"loaded\n"


def test_probe_uses_null_stdin_and_keeps_its_logs(tmp_path):
    bin_dir = tmp_path / "bin"
    bin_dir.mkdir()
    source = tmp_path / "probe.c"
    source.write_text(textwrap.dedent("""
        #include <stdio.h>
        #include <sys/stat.h>
        #include <unistd.h>
        int main(void) {
          struct stat input, expected;
          if (fstat(STDIN_FILENO, &input) || stat("/dev/null", &expected) ||
              !S_ISCHR(input.st_mode) || input.st_rdev != expected.st_rdev)
            return 1;
          puts("probe stdout");
          fputs("probe stderr\\n", stderr);
          return 0;
        }
    """))
    subprocess.run(["cc", str(source), "-o", str(bin_dir / "probe")], check=True)
    host_stdin = tmp_path / "host-stdin"
    host_stdin.touch()
    args = (str(WORKER), "--package", str(tmp_path), "--probe")
    with host_stdin.open("rb") as input_file, worker(
        tmp_path, arguments=args, stdin=input_file
    ) as (process, data, _):
        send_call(data, tmp_path)
        assert receive(data).valueType == WorkerPayload.WorkerResult
        data.shutdown(socket.SHUT_WR)
        assert process.stdout.read() == b"probe stdout\n"
        assert process.stderr.read() == b"probe stderr\n"


def test_packed_worker_lends_shared_results_and_borrows_upstream_ranges(tmp_path):
    result = packed(CardResultT(outputs=[CardPortT(name="out", bytes=list(PARAMS))]))
    library(tmp_path, f"""
        int tsugumi_main(const tsugumi_call* call, tsugumi_bytes* result) {{
          static const uint8_t wire[] = {{RESULT_BYTES}};
          static const uint8_t wanted[] = {{{c_bytes(PARAMS)}}};
          static unsigned calls;
          if (call->input_count != (calls++ ? 2 : 0)) return 2;
          if (call->input_count) {{
            const tsugumi_input* first = &call->inputs[0];
            const tsugumi_input* second = &call->inputs[1];
            if (strcmp(first->name, "first") || strcmp(second->name, "second") ||
                strcmp(first->schema, "schema") || first->bytes.size != sizeof(wanted) ||
                memcmp(first->bytes.data, wanted, sizeof(wanted)) ||
                first->bytes.data != second->bytes.data) return 3;
          }}
          return write_result(call, result, wire, sizeof(wire));
        }}
    """, result=result)
    size = 16 << 20

    def lend(data, file):
        assert data.sendmsg([b"\x01"], [(socket.SOL_SOCKET, socket.SCM_RIGHTS,
                                         array.array("i", [file.fileno()]))]) == 1

    producer_path = tmp_path / "producer"
    with (worker(tmp_path, arguments=(str(WORKER), "--package", str(tmp_path),
                                     "--packed-debug")) as (_, data, _),
          producer_path.open("w+b") as producer,
          (tmp_path / "consumer").open("w+b") as consumer):
        for file in (producer, consumer):
            file.truncate(size)
        send_message(data, WorkerMessageT(
            callId=1, valueType=WorkerPayload.WorkerCall,
            value=WorkerCallT(inputs=[], outputs=[], sharedInputs=[]),
        ))
        lend(data, producer)
        first = receive(data)
        assert first.valueType == WorkerPayload.WorkerSharedResult
        assert first.value.size == len(result)
        with mmap.mmap(producer.fileno(), size, access=mmap.ACCESS_READ) as mapped:
            assert mapped[:first.value.size] == result
            offset = mapped.find(PARAMS, 0, first.value.size)
        assert offset >= 0

        send_message(data, WorkerMessageT(
            callId=2, valueType=WorkerPayload.WorkerCall,
            value=WorkerCallT(
                inputs=[CardPortT(name=name, schema="schema")
                        for name in ("first", "second")],
                outputs=[],
                sharedInputs=[WorkerSharedInputT(port, 0, offset, len(PARAMS))
                              for port in range(2)],
            ),
        ))
        lend(data, consumer)
        with producer_path.open("rb") as readonly:
            lend(data, readonly)
        second = receive(data)
        assert second.valueType == WorkerPayload.WorkerSharedResult
        assert consumer.read(second.value.size) == result


def test_worker_loads_once_with_launch_secrets_and_no_legacy_environment(tmp_path):
    library(tmp_path, r'''
        #include <tsugumi/card_abi.h>
        #include <stdio.h>
        #include <stdlib.h>
        #include <string.h>
        #include <unistd.h>
        static int loaded;
        __attribute__((constructor)) static void load(void) {
          puts("card constructor");
          loaded = getenv("startup_key") && !strcmp(getenv("startup_key"), "test-value");
        }
        int tsugumi_main(const tsugumi_call* call, tsugumi_bytes* result) {
          static const uint8_t wire[] = {RESULT_BYTES};
          char cwd[4096];
          if (!loaded || !getcwd(cwd, sizeof(cwd)) ||
              strcmp(cwd, getenv("HOME")) || !getenv("TMPDIR")) return 1;
          if (getenv("TSUGUMI_RUN_ID") || getenv("TSUGUMI_CARD") ||
              getenv("TSUGUMI_INVOCATION") || getenv("TSUGUMI_PARAMS_JSON") ||
              getenv("TSUGUMI_OUTPUT_DIR") || getenv("TSUGUMI_TMP_DIR") ||
              getenv("TSUGUMI_WORK_DIR")) return 2;
          if (call->abi_version != TSUGUMI_ABI_VERSION) return 1;
          return write_result(call, result, wire, sizeof(wire));
        }
    ''')
    with worker(tmp_path, startup={"startup_key": "test-value"}) as (p, data, _):
        for call_id in (1, 2):
            send_call(data, tmp_path, call_id)
            assert receive(data).valueType == WorkerPayload.WorkerResult
        data.shutdown(socket.SHUT_WR)
        assert p.stdout.read() == b"card constructor\n"


def test_v8_card_reports_failure_cleanly(tmp_path):
    library(tmp_path, '''
        #include <stdint.h>
        int tsugumi_main(const void* call) {
          if (*(const uint32_t*)call != 8) return 8;
          __builtin_trap();
        }
    ''', include_abi=False)
    with worker(tmp_path) as (_, data, _):
        for call_id in (1, 2):
            send_call(data, tmp_path, call_id)
            result = receive(data)
            assert result.callId == call_id
            assert result.valueType == WorkerPayload.WorkerFailure
            assert result.value.failure.kind == FailureKind.worker_failed
            assert b"returned 8" in result.value.failure.diagnostic


def test_a_build_without_card_library_states_the_missing_library(tmp_path):
    # A run package without lib/card.so. Another library is not loaded in its
    # place, and the failure states only the missing file.
    (tmp_path / "lib").mkdir()
    (tmp_path / "lib/main.so").write_bytes(b"not loaded")
    with worker(tmp_path) as (_, data, _):
        for call_id in (1, 2):
            send_call(data, tmp_path, call_id)
            message = receive(data)
            assert message.callId == call_id
            assert message.valueType == WorkerPayload.WorkerFailure
            failure = message.value.failure
            assert failure.kind == FailureKind.unsupported
            assert failure.diagnostic == (
                b"the Card's build output " + str(tmp_path).encode()
                + b" has no lib/card.so, which the Card ABI requires")
            for word in (b"tsugumi-kit", b"Update", b"update", b"older", b"pin"):
                assert word not in failure.diagnostic
            assert b"cannot open" not in failure.diagnostic
            args = {arg.key: arg.value for arg in failure.args}
            assert args[b"library"] == b"lib/card.so"
            assert args[b"package"] == str(tmp_path).encode()


@pytest.mark.parametrize("kind", [FailureKind.validation_failed, 60000])
def test_encoded_failure_preserves_source(tmp_path, kind):
    library(tmp_path, '''
        #include <tsugumi/card_abi.h>
        int tsugumi_main(const tsugumi_call* call, tsugumi_bytes* result) {
          static const uint8_t wire[] = {RESULT_BYTES};
          return write_result(call, result, wire, sizeof(wire));
        }
    ''', result=packed(CardResultT(failure=CardFailureT(
        kind=kind, message="bad row", source="src/card.cc", line=31, cell="sample",
    ))))
    with worker(tmp_path) as (_, data, _):
        send_call(data, tmp_path)
        message = receive(data)
        assert message.valueType == WorkerPayload.WorkerFailure
        failure = message.value.failure
        assert failure.kind == (kind if kind < 60000 else FailureKind.worker_failed)
        assert failure.diagnostic == b"bad row"
        assert {arg.key: arg.value for arg in failure.args} == {
            b"source": b"src/card.cc", b"line": b"31", b"cell": b"sample",
        }


def test_an_undecodable_result_fails_cleanly(tmp_path):
    """The worker only decodes the result; output names, required outputs and
    grants are checked on the host (accept_outputs, worker_execution_test.cc)."""
    library(tmp_path, '''
        #include <tsugumi/card_abi.h>
        int tsugumi_main(const tsugumi_call* call, tsugumi_bytes* result) {
          static const uint8_t wire[] = {RESULT_BYTES};
          return write_result(call, result, wire, sizeof(wire));
        }
    ''', result=b"invalid")
    with worker(tmp_path) as (_, data, _):
        send_call(data, tmp_path)
        message = receive(data)
        assert message.valueType == WorkerPayload.WorkerFailure
        assert message.value.failure.kind == FailureKind.output_invalid


def test_resident_worker_releases_results(tmp_path):
    library(tmp_path, r"""
        #include <sys/resource.h>
        static long initial_peak;
        int tsugumi_main(const tsugumi_call* call, tsugumi_bytes* result) {
          static const uint8_t wire[] = {RESULT_BYTES};
          static unsigned calls;
          struct rusage usage;
          if (getrusage(RUSAGE_SELF, &usage) != 0) return 2;
          long peak = usage.ru_maxrss;
          #ifndef __APPLE__
          peak *= 1024;
          #endif
          if (calls == 0) initial_peak = peak;
          if (peak - initial_peak > 64 * 1024 * 1024) return 3;

          // Commit one byte on each page. Without free the process grows
          // by 4 MiB on every invocation.
          const size_t allocation_size = 4 * 1024 * 1024;
          uint8_t* data = call->effects->result_alloc(call->host, allocation_size);
          if (!data) return 4;
          volatile uint8_t* pages = data;
          for (size_t i = 0; i < allocation_size; i += 4096) pages[i] = 0;
          memcpy(data, wire, sizeof(wire));
          *result = (tsugumi_bytes){data, sizeof(wire)};
          return ++calls % 2 == 0 ? 0 : 5;
        }
    """)
    with worker(tmp_path) as (_, data, _):
        for call_id in range(1, 49):
            send_call(data, tmp_path, call_id)
            reply = receive(data)
            if call_id % 2:
                assert reply.valueType == WorkerPayload.WorkerFailure
                assert reply.value.failure.diagnostic == b"tsugumi_main returned 5"
            else:
                assert reply.valueType == WorkerPayload.WorkerResult


@pytest.mark.parametrize("stop", ["deadline", "cancel"])
def test_stop_callbacks_are_callable_from_card_threads(tmp_path, stop):
    library(tmp_path, '''
        #include <tsugumi/card_abi.h>
        #include <pthread.h>
        #include <stdio.h>
        #include <unistd.h>
        static void* query(void* data) {
          const tsugumi_call* call = data;
          puts("thread ready");
          fflush(stdout);
          while (!call->effects->cancelled(call->host) &&
                 call->effects->remaining_ms(call->host) != 0) usleep(1000);
          return NULL;
        }
        int tsugumi_main(const tsugumi_call* call, tsugumi_bytes* result) {
          pthread_t thread;
          if (pthread_create(&thread, NULL, query, (void*)call) != 0) return 1;
          pthread_join(thread, NULL);
          return 0;
        }
    ''')
    with worker(tmp_path) as (p, data, control):
        send_call(data, tmp_path, deadline=2000 if stop == "deadline" else None)
        ready, _, _ = select.select([p.stdout, data], [], [], 5)
        if p.stdout not in ready and data in ready:
            early = receive(data)
            pytest.fail(f"worker returned before starting the Card thread: {early.value!r}")
        assert p.stdout in ready, "Card thread did not start"
        assert p.stdout.readline() == b"thread ready\n"
        if stop == "cancel":
            send_message(control, WorkerMessageT(
                callId=1, valueType=WorkerPayload.WorkerCancel, value=WorkerCancelT(),
            ))
        result = receive(data)
        assert result.valueType == WorkerPayload.WorkerFailure
        assert result.value.failure.kind == (
            FailureKind.timeout if stop == "deadline" else FailureKind.cancelled
        )


def test_post_return_open_and_send_keep_opaque_bytes_and_session(tmp_path):
    library(tmp_path, '''
        #include <tsugumi/card_abi.h>
        #include <pthread.h>
        #include <stdio.h>
        #include <unistd.h>
        static void* display(void* host) {
          while (access("send-now", F_OK) != 0) usleep(1000);
          static const uint8_t bytes[] = {0, 255, 128, 'z'};
          extern const tsugumi_effects* effects;
          tsugumi_route route;
          tsugumi_view_session session;
          if (!effects->view_open(host, "notes", &(tsugumi_view_options){TSUGUMI_VIEW_WINDOW, 0, 1, 0, 0, 0}, &route, &session))
            return (void*)1;
          if (effects->view_open(host, "notes", &(tsugumi_view_options){TSUGUMI_VIEW_WINDOW, 0, 480, 320, 0, 0}, &route, &session))
            return (void*)2;
          if (route.bytes[0] != 2 || session.bytes[0] != 1) return (void*)3;
          return (void*)(intptr_t)effects->send(host, &session, bytes, sizeof(bytes));
        }
        const tsugumi_effects* effects;
        int tsugumi_main(const tsugumi_call* call, tsugumi_bytes* result) {
          static const uint8_t wire[] = {RESULT_BYTES};
          static pthread_t thread;
          if (!effects) {
            effects = call->effects;
            if (pthread_create(&thread, NULL, display, call->host) != 0) return 1;
          } else {
            void* status;
            pthread_join(thread, &status);
            if (status) return 2;
          }
          return write_result(call, result, wire, sizeof(wire));
        }
    ''')
    with worker(tmp_path) as (_, data, control):
        send_call(data, tmp_path)
        assert receive(data).valueType == WorkerPayload.WorkerResult
        (tmp_path / "send-now").touch()
        request = receive(data)
        assert request.callId == 0
        assert request.valueType == WorkerPayload.WorkerViewRequest
        assert request.value.requestId == 1
        assert request.value.kind == ViewControlKind.Open and request.value.view == b"notes"
        # The relay decides whether opening options need validation.
        assert (request.value.mode, request.value.width, request.value.height) == (1, 1, 0)
        send_message(control, WorkerMessageT(
            callId=0, valueType=WorkerPayload.WorkerViewReply,
            value=WorkerViewReplyT(requestId=1, status=-1),
        ))
        request = receive(data)
        assert request.callId == 0 and request.valueType == WorkerPayload.WorkerViewRequest
        assert request.value.requestId == 2
        assert request.value.kind == ViewControlKind.Open and request.value.view == b"notes"
        assert (request.value.mode, request.value.width, request.value.height) == (1, 480, 320)
        session, route = ViewUuidT(bytes=[1] * 16), ViewUuidT(bytes=[2] * 16)
        send_message(control, WorkerMessageT(
            callId=0, valueType=WorkerPayload.WorkerViewReply,
            value=WorkerViewReplyT(requestId=2, status=0, route=route, session=session),
        ))
        message = receive(data)
        assert message.callId == 0 and message.valueType == WorkerPayload.WorkerDisplay
        assert bytes(message.value.session.bytes) == bytes(session.bytes)
        assert message.value.viewRequestId == 2
        assert bytes(message.value.bytes) == b"\x00\xff\x80z"
        send_call(data, tmp_path, 2)
        assert receive(data).valueType == WorkerPayload.WorkerResult


def test_idle_routes_recv_close_and_reverse_credit(tmp_path):
    library(tmp_path, r"""
        #include <tsugumi/card_abi.h>
        #include <pthread.h>
        #include <string.h>
        static const tsugumi_effects* effects;
        #include <unistd.h>
        static void* receive_value(void* host) {
          while (access("register-now", F_OK) != 0) usleep(1000);
          const tsugumi_view_session session = {{1}};
          tsugumi_route route;
          if (effects->route_register(host, &session, &route) || route.bytes[0] != 2)
            return (void*)1;
          tsugumi_view_event event;
          if (effects->recv(host, &event, 3000) || event.kind != 0 ||
              memcmp(event.route.bytes, route.bytes, 16) ||
              memcmp(event.session.bytes, session.bytes, 16) ||
              event.data.size != 4 || memcmp(event.data.data, "\x00\xff\x80z", 4))
            return (void*)2;
          if (effects->send(host, &session, event.data.data, event.data.size)) return (void*)3;
          if (effects->recv(host, &event, 3000) || event.kind != 1 ||
              memcmp(event.route.bytes, route.bytes, 16) ||
              memcmp(event.session.bytes, session.bytes, 16) || event.data.size)
            return (void*)4;
          return (void*)(intptr_t)effects->route_unregister(host, &route);
        }
        int tsugumi_main(const tsugumi_call* call, tsugumi_bytes* result) {
          static const uint8_t wire[] = {RESULT_BYTES};
          static pthread_t thread;
          if (!effects) {
            effects = call->effects;
            if (pthread_create(&thread, NULL, receive_value, call->host) != 0) return 1;
          } else {
            void* status;
            pthread_join(thread, &status);
            if (status) return 2;
          }
          return write_result(call, result, wire, sizeof(wire));
        }
    """)
    with worker(tmp_path) as (_, data, control):
        send_call(data, tmp_path)
        assert receive(data).valueType == WorkerPayload.WorkerResult
        session = ViewUuidT(bytes=[1] + [0] * 15)
        route = ViewUuidT(bytes=[2] + [0] * 15)
        (tmp_path / "register-now").touch()
        register = receive(data)
        assert register.valueType == WorkerPayload.WorkerViewRequest
        assert register.value.kind == ViewControlKind.Register
        assert register.value.requestId == 1
        assert bytes(register.value.session.bytes) == bytes(session.bytes)
        send_message(control, WorkerMessageT(
            callId=0, valueType=WorkerPayload.WorkerViewReply,
            value=WorkerViewReplyT(requestId=1, status=0, route=route),
        ))
        payload = b"\x00\xff\x80z"
        for kind, value in ((ViewEventKind.Message, payload), (ViewEventKind.Close, None)):
            send_message(control, WorkerMessageT(
                callId=0, valueType=WorkerPayload.WorkerViewEvent,
                value=WorkerViewEventT(kind=kind, route=route, session=session, bytes=value),
            ))
        frames = [receive(data) for _ in range(3)]
        by_kind = {frame.valueType: frame.value for frame in frames}
        credit = by_kind[WorkerPayload.WorkerDisplayCredit]
        assert bytes(credit.address.bytes) == bytes(route.bytes)
        assert credit.bytes == len(payload)
        echo = by_kind[WorkerPayload.WorkerDisplay]
        assert bytes(echo.session.bytes) == bytes(session.bytes) and bytes(echo.bytes) == payload
        unregister = by_kind[WorkerPayload.WorkerViewRequest]
        assert unregister.kind == ViewControlKind.Unregister and unregister.requestId == 2
        assert bytes(unregister.route.bytes) == bytes(route.bytes)
        send_message(control, WorkerMessageT(
            callId=0, valueType=WorkerPayload.WorkerViewReply,
            value=WorkerViewReplyT(requestId=2, status=0),
        ))
        send_call(data, tmp_path, 2)
        assert receive(data).valueType == WorkerPayload.WorkerResult


def test_one_shot_result_waits_for_queued_view_data(tmp_path):
    library(tmp_path, """
        #include <tsugumi/card_abi.h>
        int tsugumi_main(const tsugumi_call* call, tsugumi_bytes* result) {
          static const uint8_t wire[] = {RESULT_BYTES};
          static uint8_t payload[TSUGUMI_MESSAGE_MAX];
          tsugumi_route route;
          tsugumi_view_session session;
          if (call->effects->view_open(call->host, "plot", &(tsugumi_view_options){TSUGUMI_VIEW_PANEL, 0, 0, 0, 0, 0}, &route, &session)) return 1;
          for (uint8_t i = 1; i <= 3; ++i) {
            payload[0] = i;
            if (call->effects->send(call->host, &session, payload, sizeof(payload)))
              return 2;
          }
          return write_result(call, result, wire, sizeof(wire));
        }
    """)
    with worker(tmp_path) as (_, data, control):
        send_call(data, tmp_path, drain_display=True)
        request = receive(data)
        assert request.valueType == WorkerPayload.WorkerViewRequest
        session, route = ViewUuidT(bytes=[1] * 16), ViewUuidT(bytes=[2] * 16)
        send_message(control, WorkerMessageT(
            callId=0, valueType=WorkerPayload.WorkerViewReply,
            value=WorkerViewReplyT(requestId=request.value.requestId, status=0,
                                   session=session, route=route),
        ))
        maximum = 1 << 24

        def expect_payload(first_byte):
            message = receive(data, unpack=False)
            assert message.ValueType() == WorkerPayload.WorkerDisplay
            table = message.Value()
            display = WorkerDisplay()
            display.Init(table.Bytes, table.Pos)
            assert display.BytesLength() == maximum and display.Bytes(0) == first_byte

        expect_payload(1)
        expect_payload(2)
        assert not select.select([data], [], [], 0.05)[0]
        send_message(control, WorkerMessageT(
            callId=0, valueType=WorkerPayload.WorkerDisplayCredit,
            value=WorkerDisplayCreditT(address=session, bytes=maximum),
        ))
        expect_payload(3)
        assert receive(data).valueType == WorkerPayload.WorkerResult


NUM = 'table Num { value:ulong; } table Outputs { out:Num (required); } root_type Outputs;'
DIRECTORY = 'include "tsugumi/artifact.fbs"; table Outputs { doc:tsugumi.Artifact (required); } root_type Outputs;'


def card_package(body, *, declarations="", build_script=""):
    """Build a tiny native Card without an SDK dependency. `build_script` runs
    in its build before the compiler."""
    import json

    def literal(value):
        return json.dumps(value).replace("${", "\\${")

    sources = {
        "card_abi.h": (ROOT / "protocol/include/tsugumi/card_abi.h").read_text(),
        "card.fbs": (ROOT / "protocol/card.fbs").read_text(),
        "artifact.fbs": (ROOT / "protocol/artifact.fbs").read_text(),
        "card_enums.fbs": (ROOT / "protocol/card_enums.fbs").read_text(),
        "card.cc": _CARD_PREAMBLE + "\n" + declarations +
        "\nint run(const tsugumi_call& call, std::span<const tsugumi_input> in, Result& out) {\n" +
        body + "\nreturn 0;\n}\n" + _CARD_ENTRY,
    }
    bindings = "\n".join(
        f'{name.split(".")[0]} = pkgs.writeText "{name}" {literal(source)};'
        for name, source in sources.items() if name != "card.cc"
    )
    bindings += f'\nsource = pkgs.writeText "card.cc" {literal(sources["card.cc"])};'
    return f"""
let
{bindings}
in pkgs.runCommandCC "native-card" {{
  nativeBuildInputs = [ pkgs.flatbuffers ];
  buildInputs = [ pkgs.flatbuffers ];
}} ''
  cp ${{card_abi}} card_abi.h
  cp ${{card}} card.fbs
  cp ${{card_enums}} card_enums.fbs
  cp ${{artifact}} artifact.fbs
  cp ${{source}} card.cc
  {build_script}
  flatc --cpp --scoped-enums card.fbs card_enums.fbs artifact.fbs
  mkdir -p "$out/lib"
  $CXX -std=c++26 -fPIC -shared -pthread card.cc -o "$out/lib/card.so"
''
"""


def native_card(body, *, inputs=(), outputs=NUM, declarations="", views="[]", **settings):
    return {
        "type": "code", "inputs": [{"name": name} for name in inputs],
        **settings, "_outputs": outputs,
        "_nix": "{ params, inputs }: let pkgs = import <nixpkgs> { }; in {\n  run = " +
        card_package(body, declarations=declarations) +
        f";\n  views = {views};\n}}",
    }


def run_list_card(body, count, *, outputs=NUM, declarations=""):
    """A source whose run list runs one package `count` times in one run. A
    Card wired to it is called once per entry, in that run: the way to call a
    resident Card more than once while its worker lives."""
    return {
        "type": "code", "_outputs": outputs,
        "_nix": "{ params, inputs }: let pkgs = import <nixpkgs> { }; card = " +
        card_package(body, declarations=declarations) +
        f"; in {{\n  run = map (i: {{ label = toString i; run = card; }}) (pkgs.lib.range 1 {count});\n"
        "  views = [];\n}",
    }


def pulse_card(count):
    """`count` pulses (out = 1) in one run."""
    return run_list_card("out.number(1);", count)


_CARD_PREAMBLE = r"""
#include <cstdlib>
#include <cstring>
#include "card_abi.h"
#include "card_generated.h"
#include "artifact_generated.h"
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <sys/stat.h>
#include <unistd.h>
#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <span>
#include <string>
#include <thread>

namespace C = Tsugumi::Card;
namespace D = Tsugumi::Data;
namespace fs = std::filesystem;
namespace fb = flatbuffers;

struct Result {
  fb::FlatBufferBuilder& message;
  std::vector<fb::Offset<C::CardPort>> ports;
  fb::Offset<C::CardFailure> failure;

  void add(const char* name, fb::FlatBufferBuilder& payload,
           fb::uoffset_t table) {
    payload.Finish(fb::Offset<fb::Table>(table));
    message.ForceVectorAlignment(payload.GetSize(), sizeof(uint8_t), FLATBUFFERS_MAX_ALIGNMENT);
    const auto bytes = message.CreateVector(payload.GetBufferPointer(), payload.GetSize());
    ports.push_back(C::CreateCardPort(message, message.CreateString(name), 0, bytes));
  }

  void number(uint64_t value, const char* port = "out") {
    fb::FlatBufferBuilder payload;
    const auto start = payload.StartTable();
    payload.AddElement<uint64_t>(4, value, 0);
    add(port, payload, payload.EndTable(start));
  }

  void artifact(const tsugumi_artifact_id& id, const char* port = "doc") {
    const tsugumi::ArtifactId fixed(fb::span<const uint8_t, 16>(id.bytes, 16));
    fb::FlatBufferBuilder payload;
    add(port, payload, tsugumi::CreateArtifact(payload, &fixed).o);
  }

  void fail(D::FailureKind kind, const char* error) {
    failure = C::CreateCardFailure(message, kind, message.CreateString(error));
  }
};

std::string create_artifact(const tsugumi_call& call, tsugumi_artifact_id& id,
                            uint32_t flags = TSUGUMI_ARTIFACT_KEEP) {
  tsugumi_bytes path;
  if (call.effects->artifact_create(call.host, flags, &id, &path) != 0)
    throw std::runtime_error("artifact_create failed");
  return {reinterpret_cast<const char*>(path.data), path.size};
}

std::string open_artifact(const tsugumi_call& call, std::span<const tsugumi_input> in,
                          std::string_view name = "doc") {
  for (const auto& port : in) {
    if (port.name != name || !port.bytes.data) continue;
    fb::Verifier verify(port.bytes.data, port.bytes.size);
    if (!verify.VerifyBuffer<tsugumi::Artifact>()) continue;
    const auto* artifact = fb::GetRoot<tsugumi::Artifact>(port.bytes.data);
    tsugumi_artifact_id id;
    std::copy_n(artifact->id()->bytes()->data(), 16, id.bytes);
    tsugumi_bytes path;
    if (call.effects->artifact_open(call.host, &id, &path) == 0)
      return {reinterpret_cast<const char*>(path.data), path.size};
  }
  return {};
}

"""

_CARD_ENTRY = r"""
extern "C" int tsugumi_main(const tsugumi_call* call, tsugumi_bytes* result) {
  if (call->abi_version != TSUGUMI_ABI_VERSION) return 1;
  fb::FlatBufferBuilder builder;
  Result output{builder, {}, {}};
  const int code = run(*call, {call->inputs, call->input_count}, output);
  if (code != 0) return code;
  builder.Finish(C::CreateCardResult(builder, builder.CreateVector(output.ports), output.failure));
  auto* owned = call->effects->result_alloc(call->host, builder.GetSize());
  if (!owned) return 1;
  std::memcpy(owned, builder.GetBufferPointer(), builder.GetSize());
  *result = {owned, builder.GetSize()};
  return 0;
}
"""
