"""Commands use the public project RPC and the launcher's explicit shell opt-in."""

from concurrent.futures import ThreadPoolExecutor
import os
from pathlib import Path

import pytest

from harness.file_events import TIMEOUT, wait_for_file
from tsugumi_client import RpcFailure, new_id


def shell(client, command, **fields):
    return client.call("ProjectShellRequest", opId=fields.pop("opId", new_id()), command=command, **fields)


def test_shell_is_disabled_without_the_isolated_launchers_opt_in(client):
    """A normal host daemon never silently falls back to a host shell."""
    with pytest.raises(RpcFailure) as failure:
        shell(client, "printf should-not-run")
    assert failure.value.kind == "unsupported"


@pytest.fixture
def shell_daemon(core_factory):
    if os.geteuid() == 0:
        pytest.skip("project shells must use an unprivileged project user")
    return core_factory(args=["--project-shell"])


def test_shell_uses_project_user_and_cwd_and_preserves_binary_output(shell_daemon, project):
    """The shell runs as the project user and returns separate unmodified streams."""
    result = shell(shell_daemon.connect(), r"pwd; id -u; printf '\000\377'; printf '\376' >&2; exit 7")
    expected = f"{project.resolve()}\n{os.geteuid()}\n".encode()
    assert bytes(result.stdoutBytes) == expected + b"\0\xff"
    assert bytes(result.stderrBytes) == b"\xfe"
    assert result.exitCode == 7


def cancelled(shell_daemon, project, command):
    """Starts `command` (which writes ./started first), then cancels it by
    closing the connection, and returns the operation's recorded result."""
    client = shell_daemon.connect()
    operation = new_id()
    with ThreadPoolExecutor(max_workers=1) as threads:
        pending = threads.submit(shell, client, command, opId=operation)
        wait_for_file(project / "started", timeout=TIMEOUT)
        client.close()
        with pytest.raises((ConnectionError, OSError)):
            pending.result()
    return shell(shell_daemon.connect(), command, opId=operation)


@pytest.mark.parametrize("command", ["printf x > started; exec 1>&- 2>&-; sleep 20",
                                     "trap '' TERM; printf x > started; while :; do :; done"])
def test_cancelling_works_after_pipes_close_or_term_is_ignored(shell_daemon, project, command):
    """A command has no time limit of its own, and cannot evade cancellation by
    closing output or ignoring TERM."""
    result = cancelled(shell_daemon, project, command)
    assert result.cancelled
    assert result.exitCode == -1 and result.signal > 0


def test_a_command_limits_itself_with_timeout(shell_daemon):
    """A command that wants a limit runs under coreutils' timeout."""
    result = shell(shell_daemon.connect(), "timeout 0.2 sleep 20")
    assert result.exitCode == 124 and not result.cancelled


def test_output_without_newlines_is_bounded_and_does_not_block_cancelling(shell_daemon, project):
    """Flooding stderr without newlines is truncated while cancellation remains responsive."""
    result = cancelled(shell_daemon, project, "head -c 300000 /dev/zero | tr '\\0' 0 >&2; printf x > started; while :; do printf '012345678901234567890123456789012345678901234567890123456789012345678901234567890123456789' >&2; done")
    assert result.cancelled and result.stderrTruncated
    assert len(result.stderrBytes) == 262144


def test_operation_receipts_prevent_reexecution_after_restart(shell_daemon, project):
    """Retrying an operation after restart returns its result without repeating its side effect."""
    client = shell_daemon.connect()
    operation = new_id()
    command = "printf x >> executions; printf complete"
    assert bytes(shell(client, command, opId=operation).stdoutBytes) == b"complete"
    shell_daemon.stop()
    shell_daemon.start()
    client = shell_daemon.connect()
    assert bytes(shell(client, command, opId=operation).stdoutBytes) == b"complete"
    assert (project / "executions").read_text() == "x"
    with pytest.raises(RpcFailure) as failure:
        shell(client, "printf different", opId=operation)
    assert failure.value.kind == "operation_conflict"


def test_disconnecting_cancels_the_command_and_saves_the_result(shell_daemon, project):
    """Cancelling an Agent connection stops its shell and leaves a queryable operation result."""
    client = shell_daemon.connect()
    observer = shell_daemon.connect()
    operation = new_id()
    os.mkfifo(project / "hold")
    command = "printf ready > ready; read -r ignored < hold; printf escaped > escaped"
    with ThreadPoolExecutor(max_workers=1) as threads:
        pending = threads.submit(shell, client, command, opId=operation)
        wait_for_file(project / "ready", timeout=TIMEOUT)
        client.close()
        with pytest.raises((ConnectionError, OSError)):
            pending.result()
    # Duplicate requests join the pending operation and return its receipt.
    result = shell(observer, command, opId=operation)
    assert result.cancelled
    receipt = observer.call("OperationGetRequest", opId=operation).receipt
    assert receipt.result.cancelled
    assert not (project / "escaped").exists()


@pytest.mark.parametrize("command,fields", [("", {}), ("x\0y", {})])
def test_invalid_shell_requests_do_not_start_a_command(shell_daemon, command, fields):
    """Invalid command strings fail before execution."""
    with pytest.raises(RpcFailure) as failure:
        shell(shell_daemon.connect(), command, **fields)
    assert failure.value.kind == "invalid_request"


def test_a_crash_never_reexecutes_an_operation_with_an_unknown_outcome(shell_daemon, project):
    """After a daemon crash, an uncertain command is reported instead of being executed again."""
    client = shell_daemon.connect()
    operation = new_id()
    # The command kills only its parent: this fixture's dedicated daemon.
    # Closing the client first would exercise cancellation instead of a crash.
    command = 'printf x >> crash-executions; kill -KILL "$PPID"'
    with pytest.raises((ConnectionError, OSError)):
        shell(client, command, opId=operation)
    shell_daemon.stop(crash=True)
    shell_daemon.start()
    with pytest.raises(RpcFailure) as failure:
        shell(shell_daemon.connect(), command, opId=operation)
    assert failure.value.kind == "interrupted"
    assert (project / "crash-executions").read_text() == "x"


def test_running_shell_receipts_are_pending_and_duplicate_calls_join(shell_daemon, project):
    """An in-flight command stays pending and duplicate callers share its final result."""
    from Tsugumi.Data.OperationState import OperationState
    first = shell_daemon.connect()
    second = shell_daemon.connect()
    observer = shell_daemon.connect()
    operation = new_id()
    release = project / "release"
    os.mkfifo(release)
    command = "printf x >> joined-executions; read -r released < release; printf finished"
    with ThreadPoolExecutor(max_workers=2) as threads:
        running = threads.submit(shell, first, command, opId=operation)
        wait_for_file(project / "joined-executions", timeout=TIMEOUT)
        assert observer.call("OperationGetRequest", opId=operation).state == OperationState.pending
        joined = threads.submit(shell, second, command, opId=operation)
        with release.open("w") as gate:
            gate.write("release\n")
        assert bytes(running.result().stdoutBytes) == b"finished"
        assert bytes(joined.result().stdoutBytes) == b"finished"
    assert (project / "joined-executions").read_text() == "x"


def test_output_cap_keeps_head_and_tail(shell_daemon):
    result = shell(shell_daemon.connect(), "printf beginning; head -c 300000 /dev/zero; printf ending")
    output = bytes(result.stdoutBytes)
    assert len(output) == 262144
    assert output.startswith(b"beginning") and output.endswith(b"ending")
    assert result.stdoutTruncated


def test_full_output_is_kept_outside_the_bounded_reply(shell_daemon, project):
    output = project / ".tsugumi/shell-output"
    result = shell(shell_daemon.connect(), "printf begin; head -c 300000 /dev/zero; printf end", outputPrefix=".tsugumi/shell-output")
    complete = Path(str(output) + ".stdout").read_bytes()
    assert complete == b"begin" + b"\0" * 300000 + b"end"
    assert bytes(result.stdoutBytes) == complete[:131072] + complete[-131072:]
    assert Path(str(output) + ".stderr").read_bytes() == b""
