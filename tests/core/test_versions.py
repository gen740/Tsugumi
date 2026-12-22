"""A project's versions are a git repository, made when the project opens: a
run commits what is saved
(when it changed) and records that commit, its result goes to the commit's
note, a named version is an annotated tag, starting from an older version
opens a branch, and a demo's history file becomes its versions. A run's line
in the note says what ran, from what the run did."""

from __future__ import annotations

import json
import shutil
import sqlite3
import subprocess
from contextlib import closing
from uuid import UUID

import pytest

from harness.document import (
    build_buffer, card_document, document_fields, params_nix, positions, project_table, set_param, write_layout,
)
from harness.control import read_startup_error
from harness.daemon import Daemon
from harness.demos import copy_demo
from harness.file_events import TIMEOUT, wait_for_file
from projects import SINK, MSG_FBS, MSG_SOURCE_NIX, builtin_project, card, conn, run_and_wait, write, write_nix_project
from tsugumi_client import RpcFailure, _request_class, change, enum_name, new_id, path, text
from Tsugumi.Version.CheckoutJournal import CheckoutJournal
from Tsugumi.Data.FailureKind import FailureKind
from Tsugumi.Data.RunState import RunState
from Tsugumi.Document.CardType import CardType
from Tsugumi.RPC.VersionChangeKind import VersionChangeKind
from Tsugumi.RPC.VersionCommitKind import VersionCommitKind
from Tsugumi.RPC.NotificationPayload import NotificationPayload


def git(root, *args) -> str:
    return subprocess.run(["git", "-C", str(root), *args], capture_output=True, text=True, check=True).stdout


def graph(c):
    return c.call("VersionGraphRequest", limit=100)


def notes(c, root, commit: str, n: int = 0, *, run_ids=()) -> list:
    """Wait for the Git note ref to be published by the run reaper."""
    def read():
        runs = next(x.runs or [] for x in graph(c).commits if text(x.id) == commit)
        if len(runs) >= n and set(run_ids) <= {text(r.runId) for r in runs}:
            return runs
        return None

    return wait_for_file(root / ".git/refs/notes/tsugumi", read, timeout=TIMEOUT)


def set_text(c, value: str):
    set_param(c, "src", "text", value)


def src_text(c) -> str:
    snap = c.call("ProjectInspectRequest")
    node = next(r for r in snap.resolution if r.card.segments == [b"src"])
    return text(next(p.value.value for p in node.parameters if p.name == b"text"))


def test_opening_a_plain_folder_makes_it_a_repository_and_the_first_run_starts_from_it(tmp_path, core_factory):
    """Every project is versioned from the moment it opens: its first version
    holds what is saved, and the first run records that commit."""
    root = tmp_path / "p"
    builtin_project(root, text="first")
    assert not (root / ".git").exists() and not (root / ".gitignore").exists()
    c = core_factory(project_root=root).connect()
    assert (root / ".git").is_dir()
    assert (root / ".gitignore").read_text() == ".tsugumi/\n.DS_Store\n"
    g = graph(c)
    created, = g.commits
    first = text(g.head)
    assert text(created.id) == first and not g.dirty
    assert not created.message and created.facts.kind == VersionCommitKind.create and not created.facts.card
    assert "definitions/src/_card.json" in git(root, "ls-tree", "-r", "--name-only", first).split()
    _, st = run_and_wait(c, "start")
    assert st.state == RunState.succeeded and text(st.commit) == first
    assert text(graph(c).head) == first


def test_a_folder_that_cannot_become_a_repository_does_not_open(tmp_path):
    """A read-only project folder is an error when the project opens, not a
    project whose runs keep no version."""
    root = tmp_path / "p"
    builtin_project(root)
    (root / ".tsugumi").mkdir()
    root.chmod(0o555)
    daemon = Daemon(root)
    try:
        daemon.start(expect_exit=True)
        assert daemon.proc.returncode != 0
        startup = read_startup_error(daemon.control / "server.startup-error")
        assert startup["kind"] == "project_open_failed"
        assert "cannot become a git repository" in startup["message"], startup
        assert not (root / ".git").exists()
    finally:
        root.chmod(0o755)
        daemon.close()


def tree_bytes(root):
    """Every file under `root` with its bytes (links by their target), except
    the core's own state folder."""
    out = {}
    for p in sorted(root.rglob("*")):
        rel = str(p.relative_to(root))
        if rel == ".tsugumi" or rel.startswith(".tsugumi/"):
            continue
        if p.is_symlink():
            out[rel] = ("link", str(p.readlink()))
        elif p.is_file():
            out[rel] = p.read_bytes()
        else:
            out[rel] = "dir"
    return out


def test_opening_a_versioned_project_again_keeps_its_repository(tmp_path):
    """A project versioned by an earlier opening opens again on the same
    repository, every time: nothing is initialized or committed over it."""
    root = tmp_path / "p"
    builtin_project(root, text="first")
    first = Daemon(root)
    try:
        first.start()
        c = first.connect()
        _, st = run_and_wait(c, "start")
        assert st.state == RunState.succeeded
    finally:
        first.close()
    log = git(root, "log", "--all", "--format=%H %s")
    head = (root / ".git/HEAD").read_bytes()
    assert log.strip()
    for _ in range(2):
        again = Daemon(root)
        try:
            again.start()
            g = graph(again.connect())
            assert text(g.head) == git(root, "rev-parse", "HEAD").strip()
        finally:
            again.close()
        assert git(root, "log", "--all", "--format=%H %s") == log
        assert (root / ".git/HEAD").read_bytes() == head


@pytest.mark.parametrize("damage", ["objects", "refs", "file"])
def test_a_repository_that_does_not_open_is_left_as_it_is(tmp_path, damage):
    """A `.git` that is there but does not open is someone's history: the
    opening fails and every byte of it (and of the folder) stays."""
    root = tmp_path / "p"
    builtin_project(root, text="first")
    (root / ".gitignore").write_text("own\n")
    subprocess.run(["git", "init", "-q", str(root)], check=True)
    git(root, "add", "-A")
    # The byte-for-byte comparison needs Git to finish touching the fixture.
    git(root, "-c", "maintenance.auto=false", "-c", "user.name=t", "-c", "user.email=t@t", "commit", "-qm", "mine")
    if damage in ("objects", "refs"):
        # libgit2 takes such a folder for something other than a repository,
        # as it does one owned by another user. Without objects, initializing
        # over it again made the first commit against the existing branch
        # ("current tip is not the first parent") and the cleanup that
        # followed removed the whole `.git`.
        (root / ".git" / damage).rename(root / ".git" / f"{damage}.moved")
    else:
        # A worktree's `.git` file pointing nowhere.
        moved = tmp_path / "elsewhere.git"
        (root / ".git").rename(moved)
        (root / ".git").write_text(f"gitdir: {tmp_path / 'missing'}\n")
    before = tree_bytes(root)
    daemon = Daemon(root)
    try:
        daemon.start(expect_exit=True)
        assert daemon.proc.returncode != 0
        startup = read_startup_error(daemon.control / "server.startup-error")
        assert startup["kind"] == "project_open_failed"
        assert "cannot be opened" in startup["message"], startup
    finally:
        daemon.close()
    def git_files(files):
        return {k: v for k, v in files.items() if k.startswith(".git")}
    assert git_files(tree_bytes(root)) == git_files(before)


def test_agent_checkout_preserves_exclusions_and_protected_files(tmp_path, core_factory):
    root = tmp_path / "project"
    builtin_project(root)
    document = root / "tsugumi.json"
    settings = json.loads(document.read_text())
    settings.update(agentExclude=[".git", ".DS_Store"], trackedPaths=[".DS_Store"])
    document.write_text(json.dumps(settings))
    metadata = root / ".DS_Store"
    metadata.write_bytes(b"first")
    c = core_factory(project_root=root).connect()
    first = text(graph(c).head)
    metadata.write_bytes(b"changed")
    revision = c.call("ProjectInspectRequest").rev

    def checkout(target, protected):
        return c.call("VersionCheckoutRequest", baseRev=revision, opId=new_id(),
                      origin="agent", commit=target, protectedPaths=protected)

    with pytest.raises(RpcFailure) as denied:
        checkout(first, [".DS_Store"])
    assert denied.value.kind == "permission_denied"
    assert metadata.read_bytes() == b"changed" and text(graph(c).head) == first

    # Simulate an older version with different human-owned access settings.
    settings["agentExclude"] = []
    document.write_text(json.dumps(settings))
    git(root, "add", "tsugumi.json")
    git(root, "-c", "user.name=Test", "-c", "user.email=test@example.com",
        "commit", "-m", "Historical settings")
    older = git(root, "rev-parse", "HEAD").strip()
    git(root, "reset", "--quiet", first, "--", "tsugumi.json")
    git(root, "restore", "--source", first, "--worktree", "tsugumi.json")
    metadata.write_bytes(b"first")
    with pytest.raises(RpcFailure) as denied:
        checkout(older, [".DS_Store"])
    assert denied.value.kind == "permission_denied"
    assert json.loads(document.read_text())["agentExclude"] == [".git", ".DS_Store"]


def test_runs_commit_note_and_branch(tmp_path, core_factory):
    """Runs record their saved version and checkout can start a separate branch."""
    root = tmp_path / "p"
    builtin_project(root, text="first")
    daemon = core_factory(project_root=root)
    c = daemon.connect()
    first = text(graph(c).head)
    # A run after a change commits it; a run without one shares the commit.
    set_text(c, "second")
    assert graph(c).dirty
    run1, st1 = run_and_wait(c, "start")
    run2, st2 = run_and_wait(c, "start")
    second = text(st1.commit)
    assert second and second != first and text(st2.commit) == second
    c.wait_notification(lambda event: event.valueType == NotificationPayload.VersionRunRecorded
                        and text(event.value.runId) == run2, timeout=10)
    runs = next(entry.runs for entry in graph(c).commits if text(entry.id) == second)
    assert {text(r.runId): r.state for r in runs} == {run1: RunState.succeeded, run2: RunState.succeeded}
    changed = next(x for x in graph(c).commits if text(x.id) == second).changed
    assert [text(k) for k in changed] == ["src"]
    # git selects versions by their runs' results, and names them by tags.
    # (the request's own field is `name`, as call()'s and make()'s first argument)
    mark = _request_class("VersionMarkRequest")()
    mark.opId, mark.origin, mark.name, mark.message = new_id(), "test", "second-text", "二つ目の文"
    c.wait_reply(c.send("VersionMarkRequest", mark))
    assert [text(tag) for entry in graph(c).commits for tag in (entry.tags or [])] == ["second-text"]
    # Starting from the first version: the documents are that version's,
    # and a change there opens a branch; the later one stays.
    original_branch = text(graph(c).branch)
    rev = c.call("ProjectInspectRequest").rev
    c.call("VersionCheckoutRequest", baseRev=rev, opId=new_id(), origin="test", commit=first)
    assert src_text(c) == "first"
    set_text(c, "third")
    _, st3 = run_and_wait(c, "start")
    g = graph(c)
    branches = {text(b) for x in g.commits for b in (x.branches or [])}
    assert text(g.branch) != original_branch and {original_branch, text(g.branch)} <= branches, branches
    third = next(x for x in g.commits if text(x.id) == text(st3.commit))
    assert [text(p) for p in third.parents] == [first]


@pytest.mark.parametrize("history", ["archive", "backup", "repository"])
@pytest.mark.parametrize("changed", [False, True], ids=["same-commit", "new-commit"])
def test_evidence_links_survive_independent_histories(tmp_path, history, changed):
    """A note can outlive the database that held its run, even on the same commit."""
    live, restored = tmp_path / "live", tmp_path / "restored"
    builtin_project(live, text="original")

    def trial(c):
        run, status = run_and_wait(c, "start")
        assert status.state == RunState.succeeded
        parsed = UUID(run)
        assert parsed.version == 4 and str(parsed) == run
        c.wait_notification(lambda e: e.valueType == NotificationPayload.VersionRunRecorded
                            and text(e.value.runId) == run, timeout=TIMEOUT)
        return run, text(status.commit)

    def record(c, run):
        return c.call("RunRecordRequest", runId=run, card=path("start"), invocation=1).run.status

    with Daemon(live) as daemon:
        c = daemon.connect()
        first, commit = trial(c)
        accepted = record(c, first).acceptedAt
    if history == "backup":
        # Keep the first run's database, then restore it alongside newer notes.
        shutil.copytree(live, restored, symlinks=True, ignore=shutil.ignore_patterns(".git"))
    with Daemon(live) as daemon:
        missing, repeated = trial(daemon.connect())
        assert repeated == commit and first != missing
    args = []
    if history == "backup":
        shutil.copytree(live / ".git", restored / ".git", symlinks=True)
    elif history == "repository":
        shutil.copytree(live, restored, symlinks=True, ignore=shutil.ignore_patterns(".tsugumi"))
    else:
        shutil.copytree(live, restored, symlinks=True)
        with closing(sqlite3.connect(restored / ".tsugumi/runs.sqlite")) as db, db:
            # A history from the format with decimal run IDs.
            schema = db.execute("SELECT sql FROM sqlite_schema WHERE name='runs'").fetchone()[0]
            db.execute("ALTER TABLE runs RENAME TO previous")
            db.execute(schema.replace("CHAR(36)", "TEXT"))
            db.execute("INSERT INTO runs SELECT * FROM previous")
        args = ["--move-old-state"]

    with Daemon(restored, args=args) as daemon:
        c = daemon.connect()
        if changed:
            set_text(c, "new definition")
        current, head = trial(c)
        assert (head != commit) == changed
        assert current not in (first, missing)
        assert text(record(c, current).commit) == head
        if history == "backup":
            assert record(c, first).acceptedAt == accepted
        if history == "archive":
            assert list((restored / ".tsugumi").glob("old-*/runs.sqlite"))
        absent = [missing] if history == "backup" else [first, missing]
        for run in absent:
            with pytest.raises(RpcFailure) as error:
                c.call("RunStatusRequest", runId=run)
            assert error.value.kind == "not_found"
            with pytest.raises(RpcFailure) as error:
                record(c, run)
            assert error.value.kind == "not_found"
        assert {text(note.runId): text(version.id) for version in graph(c).commits
                for note in version.runs or []} == {first: commit, missing: commit, current: head}


def test_rejected_run_leaves_dirty_version_uncommitted(tmp_path, core_factory):
    root = tmp_path / "p"
    builtin_project(root, text="original")
    c = core_factory(project_root=root).connect()
    original = text(graph(c).head)
    set_text(c, "dirty")
    with pytest.raises(RpcFailure):
        c.call("RunRequest", baseRev=c.call("ProjectInspectRequest").rev,
               opId=new_id(), origin="test", card=path("missing"))
    versions = graph(c)
    assert text(versions.head) == original and versions.dirty


def test_checkout_rejects_removed_definition_format_before_committing(tmp_path, core_factory):
    root = tmp_path / "p"
    builtin_project(root)
    c = core_factory(project_root=root).connect()
    head = text(graph(c).head)
    branch = text(graph(c).branch)
    git(root, "switch", "-c", "legacy")
    definition = root / "definitions/src/_card.json"
    definition.unlink()
    legacy_link = definition.with_name("_link.json")
    legacy_link.write_text('{"type":"subgraph","external":"old"}')
    git(root, "add", "-A")
    git(root, "-c", "user.name=Test", "-c", "user.email=test@example.test", "commit", "-m", "legacy")
    legacy = git(root, "rev-parse", "HEAD").strip()
    git(root, "switch", branch)

    set_text(c, "saved but uncommitted")
    before = definition.read_bytes()
    snapshot = c.call("ProjectInspectRequest")
    with pytest.raises(RpcFailure) as error:
        c.call("VersionCheckoutRequest", baseRev=snapshot.rev, opId=new_id(),
               origin="test", commit=legacy)
    assert error.value.kind == "invalid_document"
    assert git(root, "rev-parse", "HEAD").strip() == head
    assert git(root, "branch", "--show-current").strip() == branch
    assert definition.read_bytes() == before and not legacy_link.exists()
    assert c.call("ProjectInspectRequest").rev == snapshot.rev


def test_checkout_preserves_git_when_persistence_is_halted(core_factory, project):
    builtin_project(project, text="target")
    client = core_factory().connect()
    target = text(graph(client).head)
    set_text(client, "current")
    _, finished = run_and_wait(client, "start")
    assert finished.state == RunState.succeeded
    head = text(finished.commit)
    assert head != target
    revision = client.call("ProjectInspectRequest").rev
    parameter = project / "definitions/src/params.nix"
    current = parameter.read_bytes()
    index = (project / ".git/index").read_bytes()
    with sqlite3.connect(project / ".tsugumi/document.sqlite") as db:
        db.execute("""
            CREATE TRIGGER reject_new_intent BEFORE INSERT ON pending_file
            BEGIN SELECT RAISE(ABORT, 'test journal write failed'); END
        """)
    with pytest.raises(RpcFailure) as persistence:
        set_text(client, "fails to save")
    assert persistence.value.kind == "persistence_failed"
    with pytest.raises(RpcFailure) as checkout:
        client.call("VersionCheckoutRequest", baseRev=revision, opId=new_id(),
                    origin="test", commit=target)
    assert checkout.value.kind == "persistence_failed"
    assert git(project, "rev-parse", "HEAD").strip() == head
    assert (project / ".git/index").read_bytes() == index
    assert parameter.read_bytes() == current
    assert client.call("ProjectInspectRequest").rev == revision


@pytest.mark.parametrize("blocker", ["untracked-link", "index.lock", "HEAD.lock"])
def test_checkout_failure_preserves_the_project(tmp_path, core_factory, blocker):
    root = tmp_path / "p"
    builtin_project(root, text="target")
    daemon = core_factory(project_root=root)
    c = daemon.connect()
    target = text(graph(c).head)
    set_text(c, "current")
    before = c.call("ProjectInspectRequest")
    head = (root / ".git/HEAD").read_bytes()
    definition = root / "definitions/src/_card.json"
    current = definition.read_bytes()
    # The user's index is distinct from the saved worktree.
    staged = root / "staged.txt"
    staged.write_text("stage only")
    git(root, "add", "staged.txt")
    index = (root / ".git/index").read_bytes()
    if blocker == "untracked-link":
        obstacle = definition.with_name("untracked-link")
        obstacle.symlink_to("_card.json")
    else:
        obstacle = root / ".git" / blocker
        obstacle.touch()

    with pytest.raises(RpcFailure) as error:
        c.call("VersionCheckoutRequest", baseRev=before.rev, opId=new_id(),
               origin="test", commit=target)
    assert error.value.kind == (
        "invalid_path" if blocker == "untracked-link" else "persistence_failed"
    )
    assert (root / ".git/HEAD").read_bytes() == head
    assert git(root, "rev-parse", "HEAD").strip() == target
    assert (root / ".git/index").read_bytes() == index
    assert definition.read_bytes() == current
    assert staged.read_text() == "stage only"
    assert c.call("ProjectInspectRequest").rev == before.rev

    obstacle.unlink()
    daemon.close()
    reopened = core_factory(project_root=root).connect()
    assert src_text(reopened) == "current"
    reopened.call("VersionCheckoutRequest",
                  baseRev=reopened.call("ProjectInspectRequest").rev,
                  opId=new_id(), origin="test", commit=target)
    assert src_text(reopened) == "target"
    assert staged.read_text() == "stage only"


def test_checkout_crash_restores_worktree_index_head_and_branch(tmp_path, core_factory):
    root = tmp_path / "p"
    builtin_project(root, text="target")
    daemon = core_factory(project_root=root)
    c = daemon.connect()
    target = text(graph(c).head)
    git(root, "switch", "-c", "original")
    set_text(c, "current")
    git(root, "add", "definitions")
    git(root, "-c", "user.name=Test", "-c", "user.email=test@example.test",
        "commit", "-m", "original version")
    set_text(c, "unsaved version")
    staged = root / "staged.txt"
    staged.write_text("stage only")
    git(root, "add", "staged.txt")

    def snapshot():
        return (
            {str(path.relative_to(root)): (path.read_bytes(), path.stat().st_mode)
             for path in root.rglob("*") if path.is_file() and
             path.relative_to(root).parts[0] not in {".git", ".tsugumi"}},
            (root / ".git/index").read_bytes(),
            (root / ".git/HEAD").read_bytes(),
            git(root, "for-each-ref", "refs/heads"),
        )

    original = snapshot()
    # These roots are present in both versions. Each contributes two renames.
    roots = ("tsugumi.json", "tsugumi.lock", "layout.bin", "definitions",
             "notes", "externals", "skills", "templates", "sounds")
    step_count = 2 * sum((root / name).exists() for name in roots) + 3
    for step in range(1, step_count + 1):
        daemon.stop()
        daemon.env.update(TSUGUMI_ENABLE_FAULTS="1", TSUGUMI_FAULT=f"checkout:{step}")
        daemon.start()
        c = daemon.connect()
        with pytest.raises((ConnectionError, TimeoutError)):
            c.call("VersionCheckoutRequest",
                   baseRev=c.call("ProjectInspectRequest").rev,
                   opId=new_id(), origin="test", commit=target)
        assert daemon.proc.wait(timeout=5) == 97, step
        assert (root / ".tsugumi/checkout.bin").is_file(), step
        daemon.env.pop("TSUGUMI_ENABLE_FAULTS")
        daemon.env.pop("TSUGUMI_FAULT")
        if step == 1:
            journal = CheckoutJournal.GetRootAs((root / ".tsugumi/checkout.bin").read_bytes())
            backup = root / ".tsugumi" / text(journal.Scratch()) / "index"
            original_index = backup.read_bytes()
            backup.unlink()
            damaged = snapshot()
            daemon.start(expect_exit=True)
            assert daemon.proc.returncode != 0
            assert snapshot() == damaged
            backup.write_bytes(original_index)
        daemon.restart()
        assert src_text(daemon.connect()) == "unsaved version", step
        assert snapshot() == original, step
        assert not (root / ".tsugumi/checkout.bin").exists(), step

    reopened = daemon.connect()
    reopened.call("VersionCheckoutRequest",
                  baseRev=reopened.call("ProjectInspectRequest").rev,
                  opId=new_id(), origin="test", commit=target)
    assert src_text(reopened) == "target"


@pytest.mark.parametrize("fault,committed", [
    ("checkout_before_document", False), ("after_prepare", True),
    ("checkout_after_document", True),
])
def test_checkout_recovers_according_to_document_commit(tmp_path, core_factory, fault, committed):
    root = tmp_path / "project"
    builtin_project(root, text="target")
    daemon = core_factory(project_root=root)
    c = daemon.connect()
    target = text(graph(c).head)
    set_text(c, "current")
    rev = c.call("ProjectInspectRequest").rev
    args = dict(commit=target, opId=new_id(), baseRev=rev, origin="test")
    daemon.env.update(TSUGUMI_ENABLE_FAULTS="1", TSUGUMI_FAULT=fault)
    daemon.restart()
    with pytest.raises((ConnectionError, TimeoutError)):
        daemon.connect().call("VersionCheckoutRequest", **args)
    assert daemon.proc.wait(timeout=5) == 97
    daemon.env.clear()
    daemon.restart()
    c = daemon.connect()
    assert src_text(c) == ("target" if committed else "current")
    assert c.call("ProjectInspectRequest").rev == rev + int(committed)
    result = c.call("VersionCheckoutRequest", **args)
    assert bool(result.replayed) == committed
    assert result.rev == rev + 1


def test_startup_cleans_checkout_previews_and_preserves_saved_originals(
    tmp_path, core_factory
):
    root = tmp_path / "project"
    builtin_project(root)
    state = root / ".tsugumi"
    preview = state / "checkout-Abc123"
    (preview / "target").mkdir(parents=True)
    (preview / "original").mkdir()
    (preview / "target/unused").write_text("incomplete preview")
    backup = state / "checkout-Def456" / "original"
    backup.mkdir(parents=True)
    (backup / "saved").write_text("recoverable")
    core_factory(project_root=root).connect()
    assert not preview.exists()
    assert (backup / "saved").read_text() == "recoverable"


def test_runs_version_definitions_and_explicit_paths_only(tmp_path, core_factory):
    """Run commits and named versions exclude stray files and internal state."""
    root = tmp_path / "p"
    builtin_project(root)
    (root / ".gitignore").write_text("# State is not ignored here\n")
    (root / "result.csv").write_text("stray result")
    (root / "reference.csv").write_text("chosen input")
    (root / "sounds" / "alarms").mkdir(parents=True)
    (root / "sounds" / "alarms" / "bell.wav").write_text("RIFF")
    daemon = core_factory(project_root=root)
    c = daemon.connect()
    first = text(graph(c).head)

    def paths(commit):
        return set(git(root, "ls-tree", "-r", "--name-only", commit).splitlines())

    assert "result.csv" not in paths(first) and "reference.csv" not in paths(first)
    # sounds/ is part of the project, like templates/: no trackedPaths entry.
    assert "sounds/alarms/bell.wav" in paths(first)
    (root / "result.csv").write_text("another stray result")
    (root / ".tsugumi" / "sentinel").write_text("internal state")
    _, unchanged = run_and_wait(c, "start")
    assert unchanged.state == RunState.succeeded and text(unchanged.commit) == first
    assert not graph(c).dirty
    snap = c.call("ProjectInspectRequest")
    document = document_fields(snap.project)
    document["trackedPaths"] = ["reference.csv"]
    c.call("ProjectSaveRequest", baseRev=snap.rev, opId=new_id(), origin="test",
           changes=[change("SetProject", project=project_table(document))])
    set_text(c, "changed definition")
    _, changed = run_and_wait(c, "start")
    second = text(changed.commit)
    assert changed.state == RunState.succeeded and second != first
    assert "reference.csv" in paths(second) and "result.csv" not in paths(second)
    assert "changed definition" in git(root, "show", second + ":definitions/src/params.nix")
    assert not any(".tsugumi" in p.split("/") for p in paths(second))
    (root / "reference.csv").write_text("changed chosen input")
    _, chosen = run_and_wait(c, "start")
    assert chosen.state == RunState.succeeded and text(chosen.commit) != second
    assert git(root, "show", text(chosen.commit) + ":reference.csv") == "changed chosen input"
    (root / "reference.csv").write_text("kept by hand")
    mark = _request_class("VersionMarkRequest")()
    mark.opId, mark.origin, mark.name = new_id(), "test", "chosen-input"
    c.wait_reply(c.send("VersionMarkRequest", mark))
    assert git(root, "show", "chosen-input:reference.csv") == "kept by hand"
    assert "result.csv" not in paths("chosen-input")
    assert not any(".tsugumi" in p.split("/") for p in paths("chosen-input"))
    assert (root / "result.csv").read_text() == "another stray result"
    assert (root / ".tsugumi" / "sentinel").read_text() == "internal state"



def test_a_project_with_a_note_runs_and_versions_the_note(tmp_path, core_factory):
    """Notes are project files: a run accepts them unchanged and commits them."""
    root = tmp_path / "p"
    builtin_project(root)
    (root / "notes").mkdir()
    (root / "notes" / "n1.md").write_text("A note without a final newline")
    daemon = core_factory(project_root=root)
    c = daemon.connect()
    first = text(graph(c).head)
    assert git(root, "show", first + ":notes/n1.md") == "A note without a final newline"
    _, run = run_and_wait(c, "start")
    assert run.state == RunState.succeeded and text(run.commit) == first


def test_a_demo_history_becomes_its_versions(tmp_path, core_factory):
    """An imported project history retains its branches, named versions and run results."""
    root = tmp_path / "p"
    builtin_project(root, text="final")
    tried = params_nix({"text": "tried", "value": True})
    history = {
        "commits": [
            {"id": "plan", "message": "計画", "time": 1793700000, "files": {"definitions/src/params.nix": tried}},
            {"id": "try", "parents": ["plan"], "message": "別の文を試す", "time": 1793700600,
             "runs": [{"run_id": "11111111-1111-1111-1111-111111111111", "state": "failed", "ended": "2026-11-04T01:10:00Z", "seconds": 2.5}]},
            {"id": "final", "parents": ["plan"], "message": "採用", "time": 1793701200, "tag": "adopted",
             "runs": [{"run_id": "22222222-2222-2222-2222-222222222222", "state": "succeeded", "ended": "2026-11-04T01:20:00Z", "seconds": 1.2}]},
        ],
        "branches": {"main": "final", "try-other-text": "try"},
        "head": "main",
    }
    history["branches"] = [{"name": name, "commit": commit} for name, commit in history["branches"].items()]
    for commit in history["commits"]:
        if "files" in commit:
            commit["files"] = [{"path": path, "bytes": list(content.encode())}
                               for path, content in commit["files"].items()]
    (root / ".tsugumi-history").write_bytes(build_buffer("runtime_state", "Tsugumi.State.History", history))
    daemon = core_factory(project_root=root)
    c = daemon.connect()
    g = graph(c)
    assert text(g.branch) == "main" and not g.dirty
    by = {text(x.summary): x for x in g.commits}
    assert set(by) == {"計画", "別の文を試す", "採用"}
    assert [text(t) for t in by["採用"].tags] == ["adopted"]
    assert [r.state for r in by["別の文を試す"].runs] == [RunState.failed]
    assert not by["別の文を試す"].runs[0].summary  # the history file gives none
    assert src_text(c) == "final"



def test_a_history_that_fails_to_import_is_kept_for_the_next_opening(tmp_path, core_factory):
    """A history file that stops partway (here a commit names an unknown
    parent) fails the opening and leaves the folder as it was: the history
    file stays and no repository is left, so the next opening imports it."""
    root = tmp_path / "p"
    builtin_project(root, text="final")

    def write_history(parent: str):
        history = {
            "commits": [
                {"id": "plan", "message": "計画", "time": 1793700000},
                {"id": "final", "parents": [parent], "message": "採用", "time": 1793701200, "tag": "adopted"},
            ],
            "branches": [{"name": "main", "commit": "final"}],
            "head": "main",
        }
        data = build_buffer("runtime_state", "Tsugumi.State.History", history)
        (root / ".tsugumi-history").write_bytes(data)
        return data

    broken = write_history("missing")
    daemon = Daemon(root)
    try:
        daemon.start(expect_exit=True)
        assert daemon.proc.returncode != 0
        startup = read_startup_error(daemon.control / "server.startup-error")
        assert "unknown parent missing" in startup["message"], startup
    finally:
        daemon.close()
    assert (root / ".tsugumi-history").read_bytes() == broken
    assert not (root / ".git").exists()
    assert not (root / ".gitignore").exists()

    # A `.gitignore` that was there before is not what the opening made.
    (root / ".gitignore").write_text("own\n")
    before = tree_bytes(root)
    daemon = Daemon(root)
    try:
        daemon.start(expect_exit=True)
        assert daemon.proc.returncode != 0
    finally:
        daemon.close()
    assert not (root / ".git").exists()
    assert tree_bytes(root) == before
    (root / ".gitignore").unlink()

    write_history("plan")
    c = core_factory(project_root=root).connect()
    g = graph(c)
    assert {text(x.summary) for x in g.commits} == {"計画", "採用"}
    assert not (root / ".tsugumi-history").exists()


@pytest.mark.parametrize("language", ["en", "ja"])
def test_the_casa_demo_carries_its_trials(tmp_path, core_factory, language):
    """The Cas A project exposes its trials and can return to its original Drafts."""
    root = tmp_path / "casa"
    copy_demo(language, "casa", root)
    expected = json.loads((root / "tsugumi.json").read_text())
    daemon = core_factory(project_root=root)
    c = daemon.connect()
    g = graph(c)
    head = text(g.head)
    assert any(run.state == RunState.failed for entry in g.commits for run in entry.runs or [])
    # Going back to the plan gives the Drafts.
    plan = next(x for x in g.commits if not (x.parents or []))
    rev = c.call("ProjectInspectRequest").rev
    c.call("VersionCheckoutRequest", baseRev=rev, opId=new_id(), origin="test", commit=text(plan.id))
    snap = c.call("ProjectInspectRequest")
    drafts = {text(d.id) for d in snap.definitions if document_fields(d.card).get("type") == "draft"}
    assert drafts == {"load", "bands", "rgb"}
    for card in snap.resolution:
        if text(card.card.segments[0]) in drafts:
            assert not card.inputs and not card.outputs
    # The original experiments stay in Git even when their Card types have been removed.
    removed_input_trials = 0
    for entry in g.commits:
        commit = text(entry.id)
        if commit in (text(plan.id), head):
            continue
        load_card = json.loads(git(root, "show", f"{commit}:definitions/load/_card.json"))
        if load_card["type"] == "input":
            with pytest.raises(RpcFailure) as error:
                c.call("VersionCheckoutRequest", baseRev=snap.rev, opId=new_id(), origin="test", commit=commit)
            assert error.value.kind == "invalid_document"
            assert c.call("ProjectInspectRequest").rev == snap.rev
            removed_input_trials += 1
        else:
            c.call("VersionCheckoutRequest", baseRev=snap.rev, opId=new_id(), origin="test", commit=commit)
            snap = c.call("ProjectInspectRequest")
    assert removed_input_trials
    # Returning to the implemented tip restores its real ports and exact document.
    c.call("VersionCheckoutRequest", baseRev=snap.rev, opId=new_id(), origin="test", commit=head)
    restored = c.call("ProjectInspectRequest")
    assert document_fields(restored.project) == expected
    assert not graph(c).dirty



def summary_of(c, root, st) -> dict:
    """Read complete language-neutral facts from the public version graph."""
    runs = notes(c, root, text(st.commit), run_ids=(text(st.runId),))
    run = next(r for r in runs if text(r.runId) == text(st.runId))
    facts = run.facts
    assert facts is not None
    assert not run.summary
    return {"whole": facts.whole, "card": text(facts.card), "propagate": facts.propagate,
            "saved_inputs": facts.savedInputs,
            "ran": [{"card": text(x.card), "count": x.count} for x in facts.ran or []],
            "failures": [{"card": text(x.card), "kind": enum_name(FailureKind, x.kind)} for x in facts.failures or []],
            "never": [text(x) for x in facts.never or []]}


def run_facts(*, whole=False, card="", propagate=True, saved=False, ran=(), failed=(), never=()):
    return {"whole": whole, "card": card, "propagate": propagate, "saved_inputs": saved,
            "ran": [{"card": c, "count": n} for c, n in ran],
            "failures": [{"card": c, "kind": k} for c, k in failed], "never": list(never)}





def test_a_run_record_is_independent_of_the_connection(tmp_path, core_factory):
    """Every connection reads the same complete, neutral facts."""
    root = tmp_path / "p"
    independent = [f"more{i}" for i in range(7)]
    write_nix_project(root,
          defs={"trigger": {"type": "trigger"},
                "source": {"type": "code", "inputs": [{"name": "go"}], "params": {"text": "first", "value": True},
                           "_outputs": MSG_FBS, "_nix": MSG_SOURCE_NIX},
                "merge": {"type": "merge", "inputs": [{"name": "a"}, {"name": "b"}], "maxRuns": 4},
                "sink": dict(SINK, maxRuns=4)},
          cards=[card("start", "trigger"), card("src", "source"), card("both", "merge"), card("sink", "sink")] + [card(name, "source") for name in independent],
          conns=[conn("start", "out", name, "go") for name in ["src", *independent]]
                + [conn("src", "msg", "both", "a"), conn("src", "msg", "both", "b"), conn("both", "out", "sink", "in")])
    daemon = core_factory(project_root=root)
    c = daemon.connect()
    created = graph(c).commits[0]
    assert not created.message and created.facts.kind == VersionCommitKind.create and not created.facts.card
    _, st = run_and_wait(c, "both")
    assert summary_of(c, root, st) == run_facts(card="both", failed=[("both", "input_missing")], never=["sink"])
    set_text(c, "second")
    ran = [("src", 1), ("both", 2), ("sink", 2)]
    ran.extend((name, 1) for name in independent)
    expected = run_facts(whole=True, card="start", ran=ran)
    first_run, st = run_and_wait(c, "start")
    assert summary_of(c, root, st) == expected
    committed = next(entry for entry in graph(c).commits if text(entry.id) == text(st.commit))
    assert not committed.message and committed.facts.kind == VersionCommitKind.run and text(committed.facts.card) == "start"
    _, st = run_and_wait(c, "both")
    assert summary_of(c, root, st) == run_facts(card="both", failed=[("both", "input_missing")], never=["sink"])
    _, st = run_and_wait(c, "sink", propagate=False)
    assert summary_of(c, root, st) == run_facts(card="sink", propagate=False, failed=[("sink", "input_missing")])
    # Another connection, in Japanese, on the same project.
    j = daemon.connect()
    set_text(j, "third")
    second_run, st = run_and_wait(j, "start")
    assert summary_of(j, root, st) == expected
    committed = next(entry for entry in graph(j).commits if text(entry.id) == text(st.commit))
    assert not committed.message and committed.facts.kind == VersionCommitKind.run and text(committed.facts.card) == "start"

    daemon.restart()
    restored = daemon.connect()
    for run_id, expected_value in ((first_run, "second"), (second_run, "third")):
        row = restored.call("RunRecordRequest", runId=run_id, card=path("src"))
        assert text(row.run.status.runId) == run_id
        assert {text(p.name): json.loads(text(p.value)) for p in row.record.params.entries}["text"] == expected_value


def test_a_run_note_names_a_card_that_ran_and_failed(tmp_path, core_factory):
    """A run summary identifies the Card that exceeded its execution limit."""
    root = tmp_path / "p"
    builtin_project(root, extra_cards=[card("feed", "source"), card("both", "merge"), card("sink", "sink")],
                    extra_conns=[conn("feed", "msg", "both", "a"), conn("feed", "msg", "both", "b"), conn("both", "out", "sink", "in")])
    daemon = core_factory(project_root=root)
    c = daemon.connect()
    _, st = run_and_wait(c, "feed")
    assert st.state == RunState.failed
    summary = summary_of(c, root, st)
    assert summary == run_facts(card="feed", ran=[("feed",1),("both",2),("sink",1)], failed=[("both","execution_limit")]), summary
    assert any(run.state == RunState.failed for run in notes(c, root, text(st.commit), 1))



def test_a_versions_canvas_says_what_each_card_is(tmp_path, core_factory):
    """Each version retains its Card kinds, port counts and canvas layout."""
    def commit_all(project):  # these Cards are not wired to run: a version of them is committed by hand
        git(project, "add", "-A")
        git(project, "-c", "user.name=t", "-c", "user.email=t@example.invalid", "commit", "--allow-empty", "-qm", "next")
        return git(project, "rev-parse", "HEAD").strip()

    root = tmp_path / "p"
    builtin_project(root, extra_cards=[card("wide", "merge"), card("m", "merge")],
                    extra_conns=[conn("src", "msg", "m", "a")])
    wide = root / "definitions" / "wide" / "_card.json"
    wide.write_text(json.dumps(card_document({"type": "merge", "inputs": [{"name": "a"}, {"name": "b"}, {"name": "c"}]})))
    daemon = core_factory(project_root=root)
    c = daemon.connect()
    first = text(graph(c).head)
    canvas = c.call("VersionCanvasRequest", commit=first)
    cards = {text(k.id): k for k in canvas.cards}
    assert {k: enum_name(CardType, v.kind) for k, v in cards.items()} == {
        "start": "trigger", "src": "code", "out": "collect", "wide": "merge", "m": "merge"}
    assert (cards["wide"].fan, cards["m"].fan, cards["out"].fan) == (3, 2, 0)
    write_layout(root, {"cards": {"out": {"x": 3, "y": 7}}})
    assert bytes(c.call("VersionCanvasRequest", commit=commit_all(root)).layout) == (root / "layout.bin").read_bytes()
    # An older version keeps what its Cards were.
    wide.write_text(json.dumps(card_document({"type": "merge", "inputs": [{"name": "a"}]})))
    now = {text(k.id): k for k in c.call("VersionCanvasRequest", commit=commit_all(root)).cards}
    assert (enum_name(CardType, now["wide"].kind), now["wide"].fan) == ("merge", 1)
    then = {text(k.id): k for k in c.call("VersionCanvasRequest", commit=first).cards}
    assert (enum_name(CardType, then["wide"].kind), then["wide"].fan) == ("merge", 3)



def test_a_version_has_its_canvas_and_neutral_change_record(tmp_path, core_factory):
    """Each version retains its canvas and value-free change kinds."""
    root = tmp_path / "p"
    builtin_project(root, text="first",
                    extra_cards=[card("later", "source")])
    (root / "definitions" / "src" / "data").mkdir()
    (root / "definitions" / "src" / "data" / "secret.csv").write_text("patient,1\n")
    (root / "definitions" / "src" / "src").mkdir()
    (root / "definitions" / "src" / "src" / "values.csv").write_text("patient,2\n")
    (root / "definitions" / "src" / "src" / "main.py").write_text("print('code one')\n")
    daemon = core_factory(project_root=root)
    c = daemon.connect()
    first = text(graph(c).head)
    # No saved positions: columns by depth, and only real wires.
    canvas = c.call("VersionCanvasRequest", commit=first)
    at = {text(k.id): None for k in canvas.cards}
    assert set(at) == {"start", "src", "out", "later"}
    assert {(text(w.from_), text(w.to)) for w in canvas.wires} == {("start", "src"), ("src", "out")}
    # A later version: its diff is what it changed, and the older version
    # keeps its own Cards.
    set_text(c, "second")
    (root / "definitions" / "src" / "data" / "secret.csv").write_text("patient,3\n")
    write_layout(root, {"cards": {k: {"x": i * 100, "y": 7} for i, k in enumerate(at)}})
    c.call("ProjectReloadRequest", opId=new_id(), origin="test", baseRev=c.call("ProjectInspectRequest").rev)
    _, st = run_and_wait(c, "start")
    second = text(st.commit)
    placed = positions(c.call("VersionCanvasRequest", commit=second).layout)
    assert placed["src"]["y"] == 7 and placed["out"]["x"] == 200
    # Core records neutral kinds without parameter or source values.
    factual = c.call("VersionNoteRequest", commit=second)
    facts = factual.changes
    record = {"added": [text(x) for x in facts.added or []],
              "removed": [text(x) for x in facts.removed or []],
              "changed": [{"card": text(x.card), "kinds": [enum_name(VersionChangeKind, k) for k in x.kinds or []]} for x in facts.changed or []],
              "workflow": facts.workflow}
    assert record == {"added": [], "removed": [], "changed": [{"card": "src", "kinds": ["parameters"]}], "workflow": False}
    from Tsugumi.RPC.VersionChanges import VersionChanges
    raw_note = subprocess.check_output(["git", "-C", str(root), "notes", "--ref=tsugumi-record", "show", second])
    cached = VersionChanges.GetRootAs(raw_note)
    assert cached.Changed(0).Card() == b"src"
    assert cached.Changed(0).Kinds(0) == VersionChangeKind.parameters
    assert all(run.state == RunState.succeeded for run in notes(c, root, second, 1))
    # A commit that is not there is refused, and nothing is kept.
    try:
        c.call("VersionCanvasRequest", commit="0" * 40)
        raise AssertionError("no such version")
    except RpcFailure as e:
        assert e.kind == "not_found"
