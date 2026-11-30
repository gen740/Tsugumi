"""Runs demos for real with a host tsugumid and keeps what the demo player shows:
when each Card ran (the order of the replay) and the artifacts the run kept.
What a Card sends to its views is live and not recorded, so a recording holds
no display; a figure for the page is an artifact or an authored asset.

Nothing here is written by hand: every value comes from RunInvocationsRequest
and RunRecordRequest of the run named in the file's `run` note.

  nix develop --command python3 docs/site/player/harvest.py report collatz ...
  TSUGUMI_BUILD_DIR=<build dir>  (default: <repo>/build; tsugumid/tsugumid, workerd/tsugumi-worker)
  TSUGUMI_PY_BINDINGS=<dir>      (default: <build dir>/generated/python)
  --language {en,ja}             record one language (default: both)
  --ports                        also write assets/<language>-ports.json: the core's resolved ports of every project
Writes docs/site/player-data/assets/<language>-<demo>.run.json.
`card-guide` is the project of docs/CardGuide.md instead of a bundled demo.
"""

from __future__ import annotations

import argparse
import fcntl
import hashlib
import json
import os
import platform
import re
import subprocess
import sys
import tempfile
import time
from datetime import date
from pathlib import Path

ROOT = Path(__file__).resolve().parents[3]
BUILD = Path(os.environ.get("TSUGUMI_BUILD_DIR", ROOT / "build"))
os.environ["TSUGUMI_BUILD_DIR"] = str(BUILD)
os.environ.setdefault("TSUGUMI_PY_BINDINGS", str(BUILD / "generated" / "python"))
sys.path.insert(0, str(ROOT / "tests" / "core"))

from harness.daemon import Daemon  # noqa: E402
from harness.demos import copy_demo, demos_dir  # noqa: E402
from harness.observations import read_pages  # noqa: E402
from harness.views import return_credit  # noqa: E402
from glowroot import GlowrootPlayer  # noqa: E402
from projects import ENDED, start_run, wait_run  # noqa: E402
from tsugumi_client import RpcFailure, path, text  # noqa: E402
from Tsugumi.Document.CardType import CardType  # noqa: E402
from Tsugumi.Data.CardState import CardState  # noqa: E402
from Tsugumi.Data.Phase import Phase  # noqa: E402
from Tsugumi.Data.RunState import RunState  # noqa: E402
from Tsugumi.Data.StageOutcome import StageOutcome  # noqa: E402
from Tsugumi.RPC.NotificationPayload import NotificationPayload  # noqa: E402
from Tsugumi.RPC.RunEventValue import RunEventValue  # noqa: E402
from Tsugumi.Trace.Client import Client  # noqa: E402

OUT = ROOT / "docs" / "site" / "player-data" / "assets"
STATE = {v: k for k, v in vars(CardState).items() if not k.startswith("_")}
PHASE = {v: k for k, v in vars(Phase).items() if not k.startswith("_")}
OUTCOME = {v: k for k, v in vars(StageOutcome).items() if not k.startswith("_")}
RUN = {v: k for k, v in vars(RunState).items() if not k.startswith("_")}


# Preview selected retained results. View messages are never read into a recording.
PREVIEWS = {
    "report": {"render": "report.md"},
    "casa": {"rgb": "casa-rgb.png", "spectrum": "casa-spectrum.png"},
    "gw150914": {"chirp": "chirp.png"},
    "max-flow": {
        "flow": "flow.png",
        "cut": "cut.png",
        "sweep": "sweep.png",
        "verify": "summary.md",
        "whatif": "summary.md",
    },
}


def artifact_preview(client, artifact_id, member, demo, card, staging):
    content = read_pages(client, "ArtifactReadRequest", artifactId=artifact_id,
                         member=member, page_bytes=65536)
    if member.endswith(".md"):
        return {"type": "text", "markdown": True, "text": content.decode("utf-8")}
    filename = f"{demo}-{card}.png"
    (staging / filename).write_bytes(content)
    return {"type": "image", "src": f"assets/{filename}", "alt": f"{demo} · {card}"}


def guide_files() -> dict[str, str]:
    """The project files in named code blocks in docs/CardGuide.md."""
    page = (ROOT / "docs" / "CardGuide.md").read_text()
    files: dict[str, dict[str, str]] = {}
    for m in re.finditer(r"^`([^`\n]+)`(?:（([^）\n]+)）)?\n\n```\w*\n(.*?)^```", page, flags=re.M | re.S):
        files.setdefault(m.group(2) or "", {})[m.group(1)] = m.group(3)
    return files[""]


def project_copy(language: str, demo: str, tmp: Path) -> Path:
    dst = tmp / demo
    if demo == "card-guide":
        for name, content in guide_files().items():
            p = dst / name
            p.parent.mkdir(parents=True, exist_ok=True)
            p.write_text(content)
    else:
        copy_demo(language, demo, dst)
    return dst


def project_cards(root, prefix=()):
    """The paths and kinds of Cards on this canvas and its child canvases."""
    doc = json.loads((root / "tsugumi.json").read_text())
    for card in doc["canvas"]["cards"]:
        cid = card["id"]
        segments = (*prefix, cid)
        kind = json.loads((root / "definitions" / cid / "_card.json").read_text())["type"]
        yield segments, kind
        if kind == "subgraph":
            yield from project_cards(root / "externals" / cid, segments)


def rows(c, request, field, **args):
    cursor = None
    while True:
        extra = {"cursor": cursor} if cursor else {}
        page = c.call(request, limit=500, **args, **extra)
        yield from getattr(page, field)
        cursor = text(page.nextCursor) if page.nextCursor else None
        if not cursor:
            return


def interactive_run(client, run_id, subscription, demo, player, inputs, timeout):
    deadline = time.monotonic() + timeout
    began = time.monotonic()
    while True:
        remaining = deadline - time.monotonic()
        if remaining <= 0:
            raise TimeoutError(f"{demo} did not finish in {timeout} seconds")
        note = client.wait_notification(
            lambda n: n.valueType == NotificationPayload.DisplayUpdated or (
                n.valueType == NotificationPayload.RunEvent and text(n.value.runId) == run_id
                and n.value.valueType == RunEventValue.RunStatusChanged and n.value.value.status.state in ENDED),
            timeout=remaining,
        )
        if note.valueType == NotificationPayload.RunEvent:
            return note.value.value.status
        update = note.value.display
        content = bytes(update.bytes)
        return_credit(client, subscription, update)
        if demo == "live-stream" and not inputs and content == b"\x01":
            action = ("settings", "seed", b"\x0a")
        elif player:
            action = player.action(content)
        else:
            continue
        if action:
            target, name, payload = action
            client.call("ViewSendRequest", session=text(update.session), to=target, bytes=payload)
            inputs.append({"ms": round((time.monotonic() - began) * 1000), "to": target,
                           "button": name} if player else {"to": target, "bytes": list(payload)})


def start_card(snapshot):
    triggers = [text(d.id) for d in snapshot.definitions if d.card.type == CardType.trigger]
    if len(triggers) == 1:
        return triggers[0]
    if len(snapshot.definitions) == 1 and snapshot.definitions[0].card.type == CardType.code:
        return text(snapshot.definitions[0].id)
    raise ValueError("the demo needs an unambiguous starting Card")


def harvest(language: str, demo: str, project: str, tmp: Path, staging: Path, timeout: float) -> dict:
    root = project_copy(language, project, tmp)
    source_hash = subprocess.check_output(
        ["node", str(Path(__file__).with_name("build.mjs")), "--source-hash", str(root)], text=True,
    ).strip()
    daemon = Daemon(root).start()
    began = time.time()
    try:
        interactive = demo in {"live-stream", "glowroot", "point-cloud"}
        c = daemon.connect(client=Client.Web) if interactive else daemon.connect()
        snapshot = c.call("ProjectInspectRequest")
        trigger = start_card(snapshot)
        inputs = []
        player = GlowrootPlayer(root, tmp) if demo == "glowroot" else None
        if interactive:
            subscription = text(c.open().subscriptionId)
        run_id = start_run(c, [trigger], concurrency=4)
        status = (interactive_run(c, run_id, subscription, demo, player, inputs, timeout)
                  if interactive else wait_run(c, run_id, timeout=timeout))
        if status.state != RunState.succeeded:
            state = RUN.get(status.state, str(status.state))
            failure = text(status.failure.diagnostic) if status.failure else None
            raise RuntimeError(f"run {run_id} {state}: {failure}")
        cards = {}
        t0 = None
        artifacts = []
        for card, _ in project_cards(root):
            k = "/".join(card)
            try:
                recs = list(rows(c, "RunInvocationsRequest", "records", runId=run_id, card=path(*card)))
            except RpcFailure as error:
                if error.kind == "not_found" and error.args_map.get("card") == k:
                    continue
                raise
            if not recs:
                continue
            for r in recs:
                if r.startedAt:
                    t0 = r.startedAt if t0 is None else min(t0, r.startedAt)
            cards[k] = recs
        timeline = {}
        for k, recs in cards.items():
            first, last = recs[0], recs[-1]
            timeline[k] = {
                "count": len(recs), "lastState": STATE.get(last.state, str(last.state)),
                "startMs": int(first.startedAt - t0) if first.startedAt and t0 else None,
                "endMs": int(last.endedAt - t0) if last.endedAt and t0 else None,
                "stages": [{"phase": PHASE.get(s.phase, ""), "outcome": OUTCOME.get(s.outcome, ""),
                            "ms": int(s.end - s.start) if s.start and s.end else None} for s in (first.stages or [])],
                # What this Card sent in the whole run (a loop's branches differ per invocation).
                "sent": sorted({text(p) for r in recs for p in (r.outputsSent or [])}),
            }
        outputs = {}
        previews = PREVIEWS.get(demo, {})
        for a in rows(c, "ArtifactListRequest", "artifacts", runId=run_id):
            card = "/".join(text(segment) for segment in a.card.segments)
            artifact_id = text(a.artifactId)
            members = [{"path": text(m.path), "size": int(m.sizeBytes or 0)} for m in a.members]
            artifacts.append({"card": card, "output": artifact_id, "name": artifact_id, "members": members})
            preview = previews.get(card)
            if preview and any(member["path"] == preview for member in members):
                outputs[card] = artifact_preview(c, artifact_id, preview, f"{language}-{demo}", card, staging)
        if demo == "card-guide":
            revision = subprocess.check_output(
                ["git", "log", "-1", "--format=%H", "--", "docs/CardGuide.md"], cwd=ROOT, text=True).strip()
        else:
            revision = json.loads((ROOT / "flake.lock").read_text())["nodes"]["tsugumi-demos"]["locked"]["rev"]
        with daemon.binary.open("rb") as executable:
            daemon_hash = hashlib.file_digest(executable, "sha256").hexdigest()
        return {
            "sourceRevision": revision,
            "sourceHash": source_hash,
            "project": "docs/CardGuide.md" if demo == "card-guide" else f"{language}/{project}",
            "conditions": {"startCard": trigger, "maxConcurrency": 4,
                           "viewInputs": inputs},
            "run": {
                "id": run_id, "state": "succeeded", "date": date.today().isoformat(), "wallSeconds": round(time.time() - began, 1),
                "host": f"{platform.system()} {platform.machine()}, tsugumid on the host",
                "sandbox": "project settings", "daemon": str(daemon.binary.resolve()), "daemonHash": daemon_hash,
            },
            "timeline": timeline, "outputs": outputs, "artifacts": artifacts,
        }
    finally:
        daemon.close()


def resolved_ports(language, names) -> dict:
    """The core's resolved ports of every listed demo and of the guide's project (nothing runs)."""
    out: dict[str, dict] = {}
    for demo in names:
        with tempfile.TemporaryDirectory(prefix="tsg-harvest-") as tmp:
            daemon = Daemon(project_copy(language, demo, Path(tmp))).start()
            try:
                c = daemon.connect()

                def port(p):
                    members = [text(name) for name in p.mergeMemberTypes or []]
                    type_name = " | ".join(members) or text(p.rootType or b"")
                    return {"name": text(p.name), "rootType": type_name}
                out[demo] = {"/".join(text(s) for s in r.card.segments): {"inputs": [port(p) for p in r.inputs], "outputs": [port(p) for p in r.outputs]}
                             for r in c.call("ProjectInspectRequest").resolution}
            finally:
                daemon.close()
        print(f"{demo}: {len(out[demo])} Cards", flush=True)
    return out


def record_demo(language, name, project, key):
    # A second recorder of this demo must not mix its images with the first
    # run, or leave the first record published after its own attempt fails.
    locks = ROOT / "build/player-recording-locks"
    locks.mkdir(parents=True, exist_ok=True)
    with (locks / key).open("a") as lock:
        fcntl.flock(lock, fcntl.LOCK_EX)
        record = OUT / f"{key}.run.json"
        record.unlink(missing_ok=True)
        for card, member in PREVIEWS.get(name, {}).items():
            if member.endswith(".png"):
                (OUT / f"{key}-{card}.png").unlink(missing_ok=True)
        with (
            tempfile.TemporaryDirectory(prefix="tsg-harvest-") as tmp,
            tempfile.TemporaryDirectory(prefix=".harvest-", dir=OUT.parent) as staging_dir,
        ):
            staging = Path(staging_dir)
            timeout = float(os.environ.get("HARVEST_TIMEOUT", 1800 if name == "glowroot" else 600))
            result = harvest(language, name, project, Path(tmp), staging, timeout)
            staged = staging / record.name
            staged.write_text(json.dumps(result, ensure_ascii=False, separators=(",", ":")))
            for asset in staging.glob("*.png"):
                asset.replace(OUT / asset.name)
            staged.replace(record)
            return result


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--language", choices=("en", "ja"))
    parser.add_argument("--ports", action="store_true")
    parser.add_argument("demos", nargs="*", help="defaults to every runnable demo and the Card guide")
    args = parser.parse_args()
    if args.language == "ja" and "card-guide" in args.demos:
        parser.error("the Card guide is published in English")
    OUT.mkdir(parents=True, exist_ok=True)
    code = 0
    for language in [args.language] if args.language else ["en", "ja"]:
        entries = json.loads((demos_dir() / language / "index.json").read_text())["demos"]
        paths = {d["id"]: d["path"] for d in entries}
        if language == "en":
            paths["card-guide"] = "card-guide"
        selected = args.demos or [
            name for name, project in paths.items()
            if name == "card-guide" or all(kind != "draft" for _, kind in project_cards(demos_dir() / language / project))
        ]
        for name in selected:
            if name == "card-guide" and language != "en":
                continue
            if name not in paths:
                parser.error(f"unknown demo: {language}/{name}")
            key = name if name == "card-guide" else f"{language}-{name}"
            print(f"== {key}", flush=True)
            try:
                result = record_demo(language, name, paths[name], key)
            except Exception as e:
                print(f"{key}: FAILED {type(e).__name__}: {e}", flush=True)
                code = 1
                continue
            print(f"{key}: succeeded in {result['run']['wallSeconds']} s, "
                  f"{len(result['timeline'])} Cards, {len(result['artifacts'])} artifacts", flush=True)
        if args.ports:
            ports = resolved_ports(language, paths.values())
            with tempfile.TemporaryDirectory(dir=OUT.parent) as staging_dir:
                staged = Path(staging_dir) / f"{language}-ports.json"
                staged.write_text(json.dumps({key: ports[value] for key, value in paths.items()},
                                             ensure_ascii=False, separators=(",", ":")))
                staged.replace(OUT / staged.name)
    return code


if __name__ == "__main__":
    sys.exit(main())
