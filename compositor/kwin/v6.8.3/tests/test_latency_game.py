import os
import shutil
import tempfile
from pathlib import Path

import pytest

import support

pytestmark = pytest.mark.feature("latency-game", 35)


ROOT = support.ROOT
WRAPPER = ROOT / "bin" / "kwin-latency-game"
CTL = ROOT / "bin" / "kwin-latencyctl"
BASH = shutil.which("bash") or "/bin/bash"

class WrapperFixture(support.TestCase):
    """Stubbed KConfig state shared by the wrapper and controller tests."""

    def setUp(self):
        self.directory = tempfile.TemporaryDirectory()
        self.addCleanup(self.directory.cleanup)
        self.base = Path(self.directory.name)
        self.stubs = self.base / "stubs"
        self.state = self.base / "state"
        self.log = self.base / "argv.log"
        support.install_stubs(self.stubs)
        self.state.mkdir()
        self.log.touch()

    def environment(self, isolated_path=False, session=True):
        environment = support.isolated_environment(self.base)
        if isolated_path:
            environment["PATH"] = str(self.stubs)
        if session:
            environment["WAYLAND_DISPLAY"] = "wayland-test"
        return environment

    def writes(self):
        """Every logged kwriteconfig6 argv line, in call order."""
        return [
            line.strip()
            for line in self.log.read_text().splitlines()
            if "--notify" in line
        ]

    def stored(self, key):
        path = self.state / key
        return path.read_text() if path.exists() else None


class LatencyGameWrapperTest(WrapperFixture):
    def run_wrapper(self, *arguments, isolated_path=False, session=True):
        return support.run(
            [BASH, str(WRAPPER), *arguments],
            cwd=ROOT,
            env=self.environment(isolated_path=isolated_path, session=session),
            capture_output=True,
        )

    def test_wrapper_is_executable_standalone_bash(self):
        support.run([BASH, "-n", str(WRAPPER)], check=True)
        self.assertTrue(os.access(WRAPPER, os.X_OK))
        text = WRAPPER.read_text()
        self.assertTrue(text.startswith("#!/usr/bin/env bash"))
        self.assertIn("set -euo pipefail", text)
        # Installed to /usr/bin later, so it must not reach back into the repo.
        self.assertNotIn("BASH_SOURCE", text)
        self.assertNotIn("$ROOT", text)

    def test_enables_then_restores_a_previously_absent_key_by_deleting_it(self):
        result = self.run_wrapper("--", "/bin/true")
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertEqual(
            self.writes(),
            [
                "--file kwinrc --group LatencyExperiment --key Enabled --notify true",
                "--file kwinrc --group LatencyExperiment --key Enabled --notify --delete",
            ],
        )
        self.assertIsNone(self.stored("Enabled"))

    def test_restores_a_previously_set_value_instead_of_deleting_it(self):
        (self.state / "Enabled").write_text("false")
        result = self.run_wrapper("--", "/bin/true")
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertEqual(
            self.writes(),
            [
                "--file kwinrc --group LatencyExperiment --key Enabled --notify true",
                "--file kwinrc --group LatencyExperiment --key Enabled --notify false",
            ],
        )
        self.assertEqual(self.stored("Enabled"), "false")

    def test_failing_command_still_restores_and_propagates_its_status(self):
        result = self.run_wrapper("--", "/bin/sh", "-c", "exit 7")
        self.assertEqual(result.returncode, 7)
        self.assertEqual(
            self.writes()[-1],
            "--file kwinrc --group LatencyExperiment --key Enabled --notify --delete",
        )
        self.assertIsNone(self.stored("Enabled"))

    def test_off_writes_false_for_one_command_and_restores_the_session_value(self):
        (self.state / "Enabled").write_text("true")
        result = self.run_wrapper("--off", "--", "/bin/true")
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertEqual(
            self.writes(),
            [
                "--file kwinrc --group LatencyExperiment --key Enabled --notify false",
                "--file kwinrc --group LatencyExperiment --key Enabled --notify true",
            ],
        )
        self.assertEqual(self.stored("Enabled"), "true")

    def test_only_the_keys_it_changes_are_touched(self):
        (self.state / "RenderBudgetMode").write_text("2")
        self.run_wrapper("--", "/bin/true")
        self.assertEqual(self.stored("RenderBudgetMode"), "2")
        for write in self.writes():
            self.assertNotIn("RenderBudgetMode", write)

    def test_command_arguments_pass_through_unmangled(self):
        result = self.run_wrapper(
            "--", "/bin/sh", "-c", 'printf "%s|" "$@"', "sh", "--off", "--dry-run", "a b"
        )
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertIn("--off|--dry-run|a b|", result.stdout)

    def test_missing_separator_or_command_is_refused(self):
        missing_separator = self.run_wrapper("/bin/true")
        self.assertNotEqual(missing_separator.returncode, 0)
        self.assertIn("unknown option", missing_separator.stderr)

        empty = self.run_wrapper("--")
        self.assertNotEqual(empty.returncode, 0)
        self.assertIn("no command given", empty.stderr)

    def test_missing_kwriteconfig6_is_a_clear_error(self):
        (self.stubs / "kwriteconfig6").unlink()
        result = self.run_wrapper("--", "/bin/true", isolated_path=True)
        self.assertNotEqual(result.returncode, 0)
        self.assertIn("kwriteconfig6 not found", result.stderr)

    def test_absent_session_warns_but_still_runs_the_command(self):
        result = self.run_wrapper("--", "/bin/sh", "-c", "printf ran", session=False)
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertIn("ran", result.stdout)
        self.assertIn("no Wayland or X11 session", result.stderr)


# kwin-latencyctl game only hands its arguments to the wrapper, whose own
# behaviour is tested above; these pin the hand-off.
class LatencyControlGamePassthroughTest(WrapperFixture):
    def run_ctl_game(self, *arguments):
        return support.run(
            [str(CTL), "game", *arguments],
            cwd=ROOT,
            env=self.environment(),
            capture_output=True,
        )

    def test_game_passthrough_reaches_the_wrapper(self):
        result = self.run_ctl_game("--", "/bin/echo", "wrapper-reached")
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertIn("wrapper-reached", result.stdout)
        self.assertIn("kwin-latency-game:", result.stdout)

    # The global option filter must not eat a title's own --off or --dry-run.
    def test_arguments_reach_the_command_unfiltered(self):
        result = self.run_ctl_game(
            "--", "/bin/sh", "-c", 'printf "%s|" "$@"', "sh", "--off", "--dry-run", "a b"
        )
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertIn("--off|--dry-run|a b|", result.stdout)

