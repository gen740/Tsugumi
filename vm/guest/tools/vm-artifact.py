#!/usr/bin/env python3
"""Assemble or verify the guest artifact set; release and local builds share this tool."""
import argparse
import hashlib
import json
import os
import shutil
import subprocess
import tarfile
import tempfile
from pathlib import Path

PAYLOAD = "tsugumi-vm.tar.gz"
MANIFEST = "vm-manifest.bin"
# protocol/vm_image.fbs. flatc ($TSUGUMI_FLATC, else on PATH) checks the
# manifest against it in both directions.
SCHEMA = Path(__file__).resolve().parents[3] / "protocol" / "vm_image.fbs"


def digest(path):
    value = hashlib.sha256()
    with path.open("rb") as stream:
        while chunk := stream.read(1024 * 1024):
            value.update(chunk)
    return value.hexdigest()


def payload_identity(payload):
    names = set()
    identity = None
    with tarfile.open(payload, mode="r|gz") as tar:
        for entry in tar:
            if not entry.isfile():
                raise ValueError("unexpected VM payload contents")
            names.add(entry.name)
            if entry.name == "vm-version":
                with tar.extractfile(entry) as stream:
                    identity = stream.read().decode().strip()
    if names != {"vmlinux", "rootfs.erofs", "vm-version"}:
        raise ValueError("unexpected VM payload contents")
    return identity


def flatc(*arguments):
    tool = os.environ.get("TSUGUMI_FLATC") or shutil.which("flatc")
    if not tool:
        raise ValueError("flatc is required: run inside `nix develop` or set TSUGUMI_FLATC")
    result = subprocess.run([tool, *arguments], capture_output=True, text=True)
    if result.returncode != 0:
        raise ValueError(f"VM manifest does not match {SCHEMA.name}: {result.stderr.strip()}")


def write_manifest(path, manifest):
    """Encode the manifest's fields (the schema's text form) as vm-manifest.bin."""
    with tempfile.TemporaryDirectory() as work:
        text = Path(work) / path.with_suffix(".json").name
        text.write_text(json.dumps(manifest))
        flatc("-b", "-o", work, str(SCHEMA), str(text))
        shutil.move(Path(work) / path.name, path)


def read_manifest(path):
    with tempfile.TemporaryDirectory() as work:
        flatc("--json", "--strict-json", "-o", work, str(SCHEMA), "--", str(path))
        manifest = json.loads((Path(work) / path.with_suffix(".json").name).read_text())
    # flatc does not verify a buffer it prints: check the required fields.
    if not all(isinstance(manifest.get(name), str) for name in ("identity", "system", "revision")):
        raise ValueError(f"VM manifest does not match {SCHEMA.name}")
    return manifest


def verify(directory, identity, revision=None):
    manifest = read_manifest(directory / MANIFEST)
    if manifest["identity"] != identity or manifest["system"] != "aarch64-linux":
        raise ValueError("VM artifact definition mismatch")
    if revision is not None and manifest["revision"] != revision:
        raise ValueError("VM artifact revision mismatch")
    if manifest.get("files") != [{"name": PAYLOAD, "sha256": digest(directory / PAYLOAD)}]:
        raise ValueError(f"VM artifact checksum mismatch: {PAYLOAD}")
    if payload_identity(directory / PAYLOAD) != identity:
        raise ValueError("VM payload identity mismatch")
    return manifest


def build(args):
    destination = args.directory.resolve()
    destination.mkdir(parents=True, exist_ok=True)
    payload = destination / PAYLOAD
    shutil.copyfile(args.image / PAYLOAD, payload)
    identity = payload_identity(payload)
    manifest = {"identity": identity, "system": "aarch64-linux", "revision": args.revision,
                "files": [{"name": PAYLOAD, "sha256": digest(payload)}]}
    manifest_path = destination / MANIFEST
    write_manifest(manifest_path, manifest)
    hashes = {PAYLOAD: manifest["files"][0]["sha256"], MANIFEST: digest(manifest_path)}
    (destination / "SHA256SUMS").write_text("".join(f"{hashes[name]}  {name}\n" for name in sorted(hashes)))
    print(identity)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    commands = parser.add_subparsers(dest="command", required=True)
    create = commands.add_parser("build")
    create.add_argument("image", type=Path)
    create.add_argument("directory", type=Path)
    create.add_argument("--revision", required=True)
    check = commands.add_parser("verify")
    check.add_argument("directory", type=Path)
    check.add_argument("identity")
    check.add_argument("--revision")
    args = parser.parse_args()
    if args.command == "build":
        build(args)
    else:
        verify(args.directory, args.identity, args.revision)


if __name__ == "__main__":
    main()
