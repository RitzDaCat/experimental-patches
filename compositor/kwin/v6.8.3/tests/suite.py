"""Run the test suite in parallel under a memory cap and a time limit.

Used by scripts/test-changed and scripts/test-full. The suite runs inside a
transient systemd user scope, so a runaway test is killed alone instead of
taking the desktop with it.
"""

from __future__ import annotations

import fnmatch
import importlib.util
import os
import subprocess
import sys
import tomllib
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
FEATURES_FILE = ROOT / "tests" / "features.toml"

# Memory cap for the whole run, and the most one test file may use (the
# owner's per-file budget). Their ratio bounds the worker count.
MEMORY_CAP_GIB = 8
PER_FILE_BUDGET_GIB = 1
# The owner's limit for one tool call is five minutes; stop short of it so
# the run's own report is printed.
SUITE_TIMEOUT_SECONDS = 280


def worker_count() -> int:
    return max(1, min(os.cpu_count() or 1, MEMORY_CAP_GIB // PER_FILE_BUDGET_GIB))


def load_features() -> tuple[list[str], dict[str, dict]]:
    with FEATURES_FILE.open("rb") as handle:
        data = tomllib.load(handle)
    return data["shared"], data["feature"]


def features_for(paths: list[str]) -> tuple[set[str] | None, list[str]]:
    """Return the features covering paths (None means all) and the paths no
    feature covers."""
    shared, features = load_features()
    selected: set[str] = set()
    uncovered = []
    for path in paths:
        if path in shared:
            return None, []
        hits = {
            name
            for name, entry in features.items()
            if any(fnmatch.fnmatchcase(path, pattern) for pattern in entry["paths"])
        }
        if hits:
            selected |= hits
        else:
            uncovered.append(path)
    return selected, uncovered


def run(features: set[str] | None, extra_args: list[str]) -> int:
    """Run the given features, or every feature for None."""
    # Without the plugin pytest rejects -n with a usage error that does not
    # name the missing package.
    if importlib.util.find_spec("xdist") is None:
        sys.exit("pytest-xdist is not installed (Arch: python-pytest-xdist)")
    command = [
        "systemd-run", "--user", "--scope", "--quiet",
        f"--property=MemoryMax={MEMORY_CAP_GIB}G", "--property=MemorySwapMax=0",
        "timeout", str(SUITE_TIMEOUT_SECONDS),
        sys.executable, "-m", "pytest", "-p", "no:cacheprovider",
        "-n", str(worker_count()), "--maxfail=1",
    ]
    for name in sorted(features or ()):
        command += ["--feature", name]
    command += extra_args
    return subprocess.call(command, cwd=ROOT)
