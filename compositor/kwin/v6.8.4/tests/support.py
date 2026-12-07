"""Shared test support: bounded commands, host isolation and short failures.

Commands under test run with a time limit and in an environment built from
a per-test directory, so a test never reads or writes the developer's own
kwinrc, profile, user manager or packages, and gives the same answer on any
machine.
"""

from __future__ import annotations

import os
import re
import subprocess
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
RENDERLOOP = ROOT / "reference" / "patched-overlay" / "src" / "core" / "renderloop.cpp"

# A test file has a 10 s budget, so no single command may take longer.
SUBPROCESS_TIMEOUT_SECONDS = 10

# The host tools a command finds after the stubs: the system directories
# only, never the developer's own PATH entries.
SYSTEM_PATH = "/usr/bin:/bin"

KWRITECONFIG_STUB = """#!/usr/bin/env bash
# Record the exact argv, then apply the write to a directory of key files so a
# later kreadconfig6 sees what this call did. Absent key == absent file, which
# is the distinction the wrapper's restore path depends on.
printf '%s ' "$@" >> "$STUB_LOG"
printf '\\n' >> "$STUB_LOG"
key=
value=
delete=0
arguments=("$@")
index=0
while (( index < ${#arguments[@]} )); do
    case ${arguments[index]} in
        --key) key=${arguments[index + 1]}; index=$(( index + 2 )) ;;
        --file|--group|--type) index=$(( index + 2 )) ;;
        --notify) index=$(( index + 1 )) ;;
        --delete) delete=1; index=$(( index + 1 )) ;;
        *) value=${arguments[index]}; index=$(( index + 1 )) ;;
    esac
done
if (( delete )); then
    rm -f "$STUB_STATE/$key"
else
    printf '%s' "$value" > "$STUB_STATE/$key"
fi
exit 0
"""

KREADCONFIG_STUB = """#!/usr/bin/env bash
printf '%s ' "$@" >> "$STUB_LOG"
printf '\\n' >> "$STUB_LOG"
key=
arguments=("$@")
index=0
while (( index < ${#arguments[@]} )); do
    case ${arguments[index]} in
        --key) key=${arguments[index + 1]}; index=$(( index + 2 )) ;;
        --file|--group|--type) index=$(( index + 2 )) ;;
        *) index=$(( index + 1 )) ;;
    esac
done
if [[ -f $STUB_STATE/$key ]]; then
    cat "$STUB_STATE/$key"
    printf '\\n'
fi
exit 0
"""

# Logs its argv and succeeds: the user manager is never touched.
SYSTEMCTL_STUB = """#!/usr/bin/env bash
printf 'systemctl %s\\n' "$*" >> "$STUB_LOG"
exit 0
"""

# Answers the queries kwin-latencyctl makes: -Q kwin for status, and -Si
# (repository version) from a file a test writes to base/state. Every other
# call fails loudly.
PACMAN_STUB = """#!/usr/bin/env bash
case "$1" in
    -Q) [[ $* == "-Q kwin" ]] && { printf 'kwin 6.8.4-1\\n'; exit 0; } ;;
    -Si) cat "$STUB_STATE/pacman-Si" && exit 0 ;;
esac
printf 'pacman stub: unexpected call: %s\\n' "$*" >&2
exit 1
"""

# No compositor or PipeWire is running in a test.
PGREP_STUB = """#!/usr/bin/env bash
exit 1
"""

# Prints the process list a test put in base/state/ps, empty by default, so a
# collector running on the developer's machine cannot change a result.
PS_STUB = """#!/usr/bin/env bash
cat "$STUB_STATE/ps" 2>/dev/null
exit 0
"""

STUBS = {
    "kwriteconfig6": KWRITECONFIG_STUB,
    "kreadconfig6": KREADCONFIG_STUB,
    "systemctl": SYSTEMCTL_STUB,
    "pacman": PACMAN_STUB,
    "pgrep": PGREP_STUB,
    "ps": PS_STUB,
}


def install_stubs(directory: Path, tools=tuple(STUBS)) -> None:
    """Place the named stub tools in a directory destined for PATH."""
    directory.mkdir(parents=True, exist_ok=True)
    for tool in tools:
        path = directory / tool
        path.write_text(STUBS[tool])
        path.chmod(0o755)


def isolated_environment(base: Path) -> dict[str, str]:
    """Return an environment rooted at base: HOME and XDG_CONFIG_HOME are
    base, base/stubs comes first on PATH (see install_stubs), and the stubs
    log to base/argv.log and keep kwinrc keys in base/state."""
    (base / "state").mkdir(exist_ok=True)
    modules = base / "modules"
    (modules / os.uname().release).mkdir(parents=True, exist_ok=True)
    return {
        "PATH": f"{base / 'stubs'}:{SYSTEM_PATH}",
        "HOME": str(base),
        "XDG_CONFIG_HOME": str(base),
        "STUB_LOG": str(base / "argv.log"),
        "STUB_STATE": str(base / "state"),
        "KWIN_LATENCY_MODULES_DIR": str(modules),
        "KWIN_LATENCY_RELEASE_FILE": str(ROOT / "artifacts" / "RELEASE"),
        "LC_ALL": "C",
    }


def release_fields(root: Path) -> dict[str, str]:
    """Return the KEY=value fields of root/artifacts/RELEASE, without comments."""
    fields = {}
    for line in (root / "artifacts" / "RELEASE").read_text().splitlines():
        key, separator, value = line.partition("=")
        if separator and not line.startswith("#"):
            fields[key] = value
    return fields


def bash_array(script: Path, name: str) -> list[str]:
    """The elements of a one-per-line array literal in a shell script."""
    body = script.read_text().split(f"\n{name}=(\n", 1)[1].split("\n)", 1)[0]
    return [line.strip().strip("'") for line in body.splitlines()]


def shell_function(script: Path, name: str) -> str:
    """The body of a shell function, without its name."""
    return script.read_text().split(f"\n{name}() {{\n", 1)[1].split("\n}\n", 1)[0]


def renderloop_constant(name: str) -> int:
    """Return an adaptive controller constant of renderloop.cpp: a literal, or
    another such constant divided by a literal."""
    value = re.search(rf"^static constexpr unsigned int {name} = (.+);$",
                      RENDERLOOP.read_text(), re.M).group(1)
    if value.isdigit():
        return int(value)
    base, divisor = re.fullmatch(r"(\w+) / (\d+)", value).groups()
    return renderloop_constant(base) // int(divisor)


def renderloop_bound(function: str, refresh_ns: int) -> int:
    """Evaluate one of renderloop.cpp's refresh-relative bounds for a refresh
    duration, from the C++ expression it returns."""
    expression = re.search(
        rf"nanoseconds {function}\(std::chrono::nanoseconds refreshDuration\)\s*{{\s*return (.+?);",
        RENDERLOOP.read_text()).group(1)
    multiple = re.fullmatch(r"refreshDuration \* (\d+)", expression)
    if multiple:
        return refresh_ns * int(multiple.group(1))
    capped = re.fullmatch(r"std::min<std::chrono::nanoseconds>\(std::max\(refreshDuration / (\d+), 1ns\), (\d+)(us|ms)\)", expression)
    if capped:
        unit_scale = 1_000 if capped.group(3) == "us" else 1_000_000
        return min(max(refresh_ns // int(capped.group(1)), 1), int(capped.group(2)) * unit_scale)
    fraction = re.fullmatch(r"std::max\(refreshDuration / (\d+), 1ns\)", expression)
    return max(refresh_ns // int(fraction.group(1)), 1)


def run(command: list[str], **options) -> subprocess.CompletedProcess:
    """subprocess.run with text output and the per-command time limit."""
    options.setdefault("text", True)
    options.setdefault("timeout", SUBPROCESS_TIMEOUT_SECONDS)
    return subprocess.run(command, **options)


class TestCase(unittest.TestCase):
    """A failed containment check names the missing text, never the whole
    file or output it searched, which can be thousands of lines."""

    def assertIn(self, member, container, msg=None):
        if member not in container:
            self.fail(msg or f"{member!r} not found in the {type(container).__name__}")

    def assertNotIn(self, member, container, msg=None):
        if member in container:
            self.fail(msg or f"{member!r} unexpectedly found in the {type(container).__name__}")
