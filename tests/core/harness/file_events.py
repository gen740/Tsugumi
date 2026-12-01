"""Wait for fixture files and process exit using kernel notifications."""

from __future__ import annotations

import ctypes
import os
import select
import time
from contextlib import closing, contextmanager, nullcontext

# The bound callers pass to a wait when nothing shorter is meaningful. Every wait
# takes an explicit timeout, so a fixture that never answers fails the test with
# what it was waiting for instead of hanging the suite.
TIMEOUT = 300


def remaining(deadline, what):
    """Seconds left before deadline, or TimeoutError naming what was awaited."""
    left = deadline - time.monotonic()
    if left <= 0:
        raise TimeoutError(f"timed out waiting for {what}")
    return left


@contextmanager
def changes(path):
    """Watch a file or directory; the caller must recheck after subscribing."""
    if hasattr(select, "kqueue"):
        descriptor = os.open(path, os.O_RDONLY | os.O_NONBLOCK)
        try:
            with closing(select.kqueue()) as queue:
                flags = (select.KQ_NOTE_WRITE | select.KQ_NOTE_EXTEND |
                         select.KQ_NOTE_RENAME | select.KQ_NOTE_DELETE)
                queue.control([select.kevent(descriptor, filter=select.KQ_FILTER_VNODE,
                                            flags=select.KQ_EV_ADD | select.KQ_EV_CLEAR,
                                            fflags=flags)], 0)
                yield queue.fileno()
        finally:
            os.close(descriptor)
    else:
        libc = ctypes.CDLL(None, use_errno=True)
        descriptor = libc.inotify_init1(os.O_CLOEXEC)
        if descriptor < 0:
            raise OSError(ctypes.get_errno(), "inotify_init1")
        try:
            modify, close_write = 0x002, 0x008
            moved_from, moved_to = 0x040, 0x080
            create, delete, delete_self, move_self = 0x100, 0x200, 0x400, 0x800
            events = modify | close_write | moved_from | moved_to | create | delete | delete_self | move_self
            if libc.inotify_add_watch(descriptor, os.fsencode(path), events) < 0:
                raise OSError(ctypes.get_errno(), str(path))
            yield descriptor
        finally:
            os.close(descriptor)


@contextmanager
def process_exit(pid):
    if hasattr(select, "kqueue"):
        with closing(select.kqueue()) as queue:
            queue.control([select.kevent(pid, filter=select.KQ_FILTER_PROC,
                                        flags=select.KQ_EV_ADD | select.KQ_EV_ONESHOT,
                                        fflags=select.KQ_NOTE_EXIT)], 0)
            yield queue.fileno()
    else:
        descriptor = os.pidfd_open(pid)
        try:
            yield descriptor
        finally:
            os.close(descriptor)


def wait_for_exit(pid, *, timeout):
    deadline = time.monotonic() + timeout
    try:
        with process_exit(pid) as exited:
            while not select.select([exited], [], [], remaining(deadline, f"process {pid} to exit"))[0]:
                pass
    except ProcessLookupError:
        pass  # The process exited before the subscription.


def terminate_process(pid, *, timeout, grace=5):
    """Let a fixture shut down gracefully before escalating to KILL.

    grace=None never escalates: the process must exit on TERM within timeout."""
    import signal

    deadline = time.monotonic() + timeout
    try:
        with process_exit(pid) as exited:
            os.kill(pid, signal.SIGTERM)
            if grace is None:
                while not select.select([exited], [], [], remaining(deadline, f"process {pid} to exit on SIGTERM"))[0]:
                    pass
                return
            if not select.select([exited], [], [], min(grace, remaining(deadline, f"process {pid} to exit on SIGTERM")))[0]:
                os.kill(pid, signal.SIGKILL)
                while not select.select([exited], [], [], remaining(deadline, f"process {pid} to exit after SIGKILL"))[0]:
                    pass
    except ProcessLookupError:
        pass


def watchable(path):
    while not path.exists():
        path = path.parent
    return path


def wait_for_file(path, read=None, *, timeout, exited=None):
    """Wait for appearance, or for a reader to accept the file contents.

    Past timeout seconds, raise TimeoutError naming the path and the nearest
    existing folder with its entries, so the failure shows how far it got."""
    deadline = time.monotonic() + timeout

    def expired():
        parent = watchable(path.parent)
        try:
            entries = sorted(entry.name for entry in parent.iterdir())[:40]
        except OSError as error:
            entries = [f"<{error}>"]
        state = "exists, but its reader has not accepted it" if path.exists() else "does not exist"
        return f"{path} ({state}; {parent} holds {entries})"

    if read is None:
        read = lambda: path if path.exists() else None
    result = read()
    if result is not None:
        return result
    while True:
        parent = watchable(path.parent)
        existing_file = path.exists()
        try:
            with changes(parent) as directory:
                with changes(path) if existing_file else nullcontext() as file:
                    result = read()
                    if result is not None:
                        return result
                    # A more specific directory or the file itself appeared
                    # during registration. Subscribe to it before blocking.
                    if watchable(path.parent) != parent or path.exists() != (file is not None):
                        continue
                    descriptors = [fd for fd in (directory, file, exited) if fd is not None]
                    left = deadline - time.monotonic()
                    if left <= 0:
                        raise TimeoutError(f"timed out after {timeout}s waiting for {expired()}")
                    readable, _, _ = select.select(descriptors, [], [], left)
                    if exited is not None and exited in readable:
                        return read()
        except FileNotFoundError:
            if exited is not None and select.select([exited], [], [], 0)[0]:
                return read()
        if time.monotonic() >= deadline:
            raise TimeoutError(f"timed out after {timeout}s waiting for {expired()}")


def process_file(process, path, read=None, *, timeout):
    try:
        with process_exit(process.pid) as exited:
            return wait_for_file(path, read, timeout=timeout, exited=exited)
    except ProcessLookupError:
        return read() if read is not None else path if path.exists() else None
