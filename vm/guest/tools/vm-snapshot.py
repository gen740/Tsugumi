#!/usr/bin/env python3
"""Snapshot the guest's current owning Nix inputs, including uncommitted files."""
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

repo, stage = map(Path, sys.argv[1:])
# Only files git sees (tracked, and untracked ones that are not ignored): a
# `path:` flake of the checkout itself would copy ignored build outputs and
# nested worktrees into the store on every snapshot.
files = subprocess.check_output(
    ["git", "-C", str(repo), "ls-files", "-z", "--cached", "--others", "--exclude-standard"],
).split(b"\0")
with tempfile.TemporaryDirectory(prefix="tsugumi-snapshot.") as tree:
    for name in filter(None, files):
        src = repo / name.decode()
        if not src.exists() and not src.is_symlink():
            continue  # deleted in the work tree but still in the index
        dst = Path(tree) / name.decode()
        dst.parent.mkdir(parents=True, exist_ok=True)
        shutil.copy2(src, dst, follow_symlinks=False)
    source = subprocess.check_output([
        "nix", "build", "--no-link", "--print-out-paths", f"path:{tree}#guest-source",
    ], text=True).strip()
shutil.copytree(source, stage, symlinks=True, dirs_exist_ok=True)
