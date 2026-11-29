"""Shared public-RPC support for core and remaining integration suites."""

import os
import sys
from pathlib import Path

import pytest

sys.path[:0] = [str(Path(__file__).parent / "core"), str(Path(__file__).parent / "ci")]

from core_platforms import is_native_core


def pytest_configure(config):
    # Apply also to direct pytest invocations and all spawned Web/MCP servers.
    os.environ['TSUGUMI_TEST_NO_SECRET_STORE'] = '1'
    if 'TSUGUMI_TEST_RUN_ROOT' not in os.environ:
        pytest.exit('Run pytest through tsugumi-test-env or tests/run-isolated.py', returncode=4)
    for marker in (
        "native_core: exercises native transport, processes, filesystem or system selection",
        "package_smoke: exercises a packaged client/server or native library",
    ):
        config.addinivalue_line("markers", marker)
    config.addinivalue_line(
        "markers",
        "static: reads only files of the repository (or runs a generator with --check); needs no daemon, "
        "no Nix build of the project and no network. Everything under tests/static is marked so. CI runs "
        "tests/static once, in the Static checks job",
    )


def pytest_collection_modifyitems(items):
    for item in items:
        path = item.path.relative_to(Path(__file__).resolve().parents[1]).as_posix()
        name = getattr(item, "originalname", item.name)
        if path.startswith("tests/static/"):
            item.add_marker(pytest.mark.static)
        if is_native_core(path, name):
            item.add_marker(pytest.mark.native_core)
