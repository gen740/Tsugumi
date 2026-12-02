"""Guest network contract (vm/guest/network.sh), without a VM: DHCP events
keep resolv.conf's inode and follow a changed lease, and the watch takes a new
lease when the router stops answering."""
import os
from pathlib import Path
import signal
import subprocess
import time

ROOT = Path(__file__).resolve().parents[2]
SCRIPT = ROOT / "vm/guest/network.sh"


def tools(tmp_path, commands):
    folder = tmp_path / "bin"
    folder.mkdir(exist_ok=True)
    for name, code in commands.items():
        file = folder / name
        file.write_text("#!/bin/sh\n" + code + "\n")
        file.chmod(0o755)
    return folder


def event_env(tmp_path, **lease):
    folder = tools(tmp_path, {
        "ip": 'echo "ip $*" >> "$CALLS"; case "$*" in "-4 addr show"*) cat "$ADDRESSES" 2>/dev/null;; esac; true',
    })
    env = dict(os.environ, PATH=f"{folder}{os.pathsep}{os.environ['PATH']}",
               CALLS=str(tmp_path / "calls"), ADDRESSES=str(tmp_path / "addresses"),
               interface="eth0")
    env.update(lease)
    return env


def event(tmp_path, run, stage, **lease):
    (tmp_path / "calls").write_text("")
    return subprocess.run(["bash", str(SCRIPT), "event", str(run), stage],
                          env=event_env(tmp_path, **lease), capture_output=True, text=True, check=True)


def test_lease_changes_rewrite_resolv_conf_in_place(tmp_path):
    run = tmp_path / "run"
    run.mkdir()
    first = dict(ip="192.168.64.2", mask="24", router="192.168.64.1", dns="192.168.64.1")
    out = event(tmp_path, run, "bound", **first)
    resolv = run / "resolv.conf"
    assert resolv.read_text() == "nameserver 192.168.64.1\n"
    assert (run / "router").read_text().strip() == "192.168.64.1"
    calls = (tmp_path / "calls").read_text()
    assert "ip addr add 192.168.64.2/24 dev eth0" in calls
    assert "ip route replace default via 192.168.64.1 dev eth0" in calls
    assert "network: 192.168.64.2/24 via 192.168.64.1, dns 192.168.64.1" in out.stdout
    inode, mtime = resolv.stat().st_ino, resolv.stat().st_mtime_ns

    # A renewal of the same lease keeps the address and the file untouched.
    (tmp_path / "addresses").write_text("    inet 192.168.64.2/24 brd 192.168.64.255 scope global eth0\n")
    out = event(tmp_path, run, "renew", **first)
    assert out.stdout == ""
    assert "flush" not in (tmp_path / "calls").read_text()
    assert (resolv.stat().st_ino, resolv.stat().st_mtime_ns) == (inode, mtime)

    # The Mac's NAT network came back under another subnet: new address,
    # router and DNS, in the same resolv.conf inode (sandboxes bind the file).
    second = dict(ip="192.168.65.3", mask="24", router="192.168.65.1", dns="192.168.65.1 192.168.65.2")
    out = event(tmp_path, run, "bound", **second)
    assert resolv.read_text() == "nameserver 192.168.65.1\nnameserver 192.168.65.2\n"
    assert resolv.stat().st_ino == inode
    assert (run / "router").read_text().strip() == "192.168.65.1"
    calls = (tmp_path / "calls").read_text()
    assert "ip addr flush dev eth0" in calls and "ip addr add 192.168.65.3/24 dev eth0" in calls
    assert "dns 192.168.65.1 192.168.65.2" in out.stdout

    out = event(tmp_path, run, "renew", ip="192.168.65.3", mask="24", router="192.168.65.1", dns="")
    assert resolv.read_text() == ""
    assert "dns none in the lease" in out.stdout


def test_watch_takes_a_new_lease_when_the_router_stops_answering(tmp_path):
    run = tmp_path / "run"
    run.mkdir()
    stop = tmp_path / "stop"
    calls = tmp_path / "calls"
    folder = tools(tmp_path, {
        # The daemonized udhcpc: a process the watch may stop, then the lease.
        "udhcpc": ('echo "udhcpc $*" >> "$CALLS"; while [ $# -gt 0 ]; do case "$1" in -s) s=$2;; -p) p=$2;; esac; shift; done; '
                   '/bin/sleep 600 & echo $! > "$p"; exec "$s" bound'),
        # The old router is gone after the network moved; the new one answers.
        "arping": 'echo "arping $*" >> "$CALLS"; [ "$(eval echo \\${$#})" != 192.168.64.1 ]',
        "sleep": 'if [ -e "$STOP" ]; then kill "$PPID"; exit 0; fi; /bin/sleep 0.02',
    })
    lease = tmp_path / "lease"
    lease.write_text("#!/bin/sh\nn=$(cat \"$RUN/n\" 2>/dev/null || echo 64)\n"
                     "echo 192.168.$n.1 > \"$RUN/router\"\necho 65 > \"$RUN/n\"\n")
    lease.chmod(0o755)
    env = dict(os.environ, PATH=f"{folder}{os.pathsep}{os.environ['PATH']}",
               CALLS=str(calls), STOP=str(stop), RUN=str(run))
    # The watch keeps running in the background: its output goes to a file,
    # not a pipe this test would wait on.
    with open(tmp_path / "console", "w") as console:
        result = subprocess.run(["bash", str(SCRIPT), "up", str(run), str(lease)],
                                env=env, stdout=console, stderr=subprocess.STDOUT, timeout=30)
    assert result.returncode == 0
    first = int((run / "udhcpc.pid").read_text())
    deadline = time.monotonic() + 20
    while "arping -q -f -c 3 -w 5 -I eth0 192.168.65.1" not in calls.read_text():
        assert time.monotonic() < deadline, calls.read_text()
        time.sleep(0.05)
    stop.touch()
    try:
        log = calls.read_text().splitlines()
        assert [line for line in log if line.startswith("udhcpc")] == [
            f"udhcpc -i eth0 -s {lease} -t 0 -p {run}/udhcpc.pid"] * 2
        assert log.index("arping -q -f -c 3 -w 5 -I eth0 192.168.64.1") < log.index(
            "arping -q -f -c 3 -w 5 -I eth0 192.168.65.1")
        # The first udhcpc was stopped before the second one started.
        assert subprocess.run(["kill", "-0", str(first)], capture_output=True).returncode != 0
        assert "router 192.168.64.1 does not answer" in (tmp_path / "console").read_text()
    finally:
        for pid in {first, int((run / "udhcpc.pid").read_text())}:
            try:
                os.kill(pid, signal.SIGKILL)
            except ProcessLookupError:
                pass
