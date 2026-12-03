"""Feature tags, stale-test exclusion and feature selection for the suite.

Each test module sets pytestmark = pytest.mark.feature(NAME, REVISION).
tests/features.toml records the revision in which each feature last
changed; see that file for the rules.
"""

from __future__ import annotations

import pytest

from suite import FEATURES_FILE, load_features
# Stale tests found at collection. Under pytest-xdist the workers collect,
# so each sends its list back through workeroutput.
STALE_KEY = pytest.StashKey[set]()


def pytest_addoption(parser):
    parser.addoption(
        "--feature",
        action="append",
        default=[],
        metavar="NAME",
        help="run only tests tagged with this feature (repeatable)",
    )
    parser.addoption(
        "--strict-features",
        action="store_true",
        default=False,
        help="fail if any test is deselected as stale relative to tests/features.toml",
    )


def pytest_configure(config):
    config.addinivalue_line(
        "markers",
        "feature(name, revision): the feature a test checks and the "
        "revision it was last verified against",
    )
    config.stash[STALE_KEY] = set()


def pytest_collection_modifyitems(config, items):
    _, features = load_features()
    selected = set(config.getoption("feature"))
    unknown = selected - features.keys()
    if unknown:
        raise pytest.UsageError(f"unknown feature: {', '.join(sorted(unknown))}")

    keep, drop = [], []
    stale = config.stash[STALE_KEY]
    for item in items:
        marker = item.get_closest_marker("feature")
        if marker is None or len(marker.args) != 2:
            raise pytest.UsageError(
                f"{item.nodeid}: needs pytest.mark.feature(NAME, REVISION)"
            )
        name, revision = marker.args
        if name not in features:
            raise pytest.UsageError(f"{item.nodeid}: feature {name!r} is not in {FEATURES_FILE.name}")
        if selected and name not in selected:
            drop.append(item)
        elif revision < features[name]["revision"]:
            stale.add(f"{item.nodeid} ({name} {revision} < {features[name]['revision']})")
            drop.append(item)
        else:
            keep.append(item)
    if drop:
        config.hook.pytest_deselected(items=drop)
        items[:] = keep
    if hasattr(config, "workeroutput"):
        config.workeroutput["stale"] = sorted(stale)


@pytest.hookimpl(optionalhook=True)
def pytest_testnodedown(node, error):
    node.config.stash[STALE_KEY].update(node.workeroutput.get("stale", []))


def pytest_terminal_summary(terminalreporter, config):
    stale = config.stash.get(STALE_KEY, set())
    if stale:
        terminalreporter.section("stale tests left out")
        for line in sorted(stale):
            terminalreporter.write_line(line)


def pytest_sessionfinish(session, exitstatus):
    if session.config.getoption("strict_features") and session.config.stash.get(STALE_KEY, set()):
        session.exitstatus = pytest.ExitCode.TESTS_FAILED
