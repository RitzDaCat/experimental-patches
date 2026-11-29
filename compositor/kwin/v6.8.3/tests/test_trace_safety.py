import tempfile
from pathlib import Path
import pytest

import support

pytestmark = pytest.mark.feature("trace-safety", 34)


ROOT = support.ROOT
GUARD = ROOT / "scripts" / "check_trace_safety.sh"
CAPTURE = ROOT / "scripts" / "capture_pipeline_window.sh"
CONTROL = ROOT / "bin" / "kwin-latencyctl"
DRM_COLOR_PROBE = ROOT / "tools" / "drm_color_pipeline_probe.cpp"


class TraceSafetyTest(support.TestCase):
    def run_guard(self, directory, processes=""):
        """Run the guard on a fake tracefs root with a stubbed process list."""
        base = Path(directory)
        support.install_stubs(base / "stubs", tools=("ps",))
        environment = support.isolated_environment(base)
        (base / "state" / "ps").write_text(processes)
        return support.run([str(GUARD), str(base / "tracefs")], env=environment, capture_output=True)

    def test_guard_rejects_enabled_dma_fence_event(self):
        with tempfile.TemporaryDirectory() as directory:
            event = Path(directory) / "tracefs" / "events" / "dma_fence" / "dma_fence_signaled"
            event.mkdir(parents=True)
            (event / "enable").write_text("1\n")

            result = self.run_guard(directory)

            self.assertNotEqual(result.returncode, 0)
            self.assertIn("refusing latency capture", result.stderr)

    def test_guard_accepts_disabled_dma_fence_events(self):
        with tempfile.TemporaryDirectory() as directory:
            event = Path(directory) / "tracefs" / "events" / "dma_fence" / "dma_fence_signaled"
            event.mkdir(parents=True)
            (event / "enable").write_text("0\n")

            result = self.run_guard(directory)

            self.assertEqual(result.returncode, 0, result.stderr)

    # The kernel oops of 2026-07-23 came from a collector, not a tracefs
    # switch: a running perf recording dma_fence must stop the capture even
    # when every enable file reads 0.
    def test_guard_rejects_a_running_dma_fence_collector(self):
        with tempfile.TemporaryDirectory() as directory:
            result = self.run_guard(directory, "4242 perf record -e dma_fence:dma_fence_signaled -a\n")

            self.assertNotEqual(result.returncode, 0)
            self.assertIn("collector is running as PID 4242", result.stderr)

    def test_capture_preflights_before_creating_artifacts(self):
        script = CAPTURE.read_text()
        guard_call = '"$root/scripts/check_trace_safety.sh"'
        self.assertIn(guard_call, script)
        self.assertLess(script.index(guard_call), script.index('mkdir -p "$destination"'))

    def test_controller_preflights_before_capture_delay(self):
        function = support.shell_function(CONTROL, "trace_command")
        self.assertIn('"$ROOT/scripts/check_trace_safety.sh"', function)
        self.assertLess(
            function.index('"$ROOT/scripts/check_trace_safety.sh"'),
            function.index('sleep "$TRACE_START_DELAY_SECONDS"'),
        )

    def test_runtime_entrypoints_do_not_start_kernel_collectors(self):
        runtime_files = [CONTROL]
        runtime_files.extend(
            path
            for path in (ROOT / "scripts").glob("*.sh")
            if path != GUARD
        )
        forbidden = (
            "perf record",
            "perf trace",
            "trace-cmd",
            "bpftrace",
            "/events/dma_fence/",
        )
        for path in runtime_files:
            source = path.read_text()
            for token in forbidden:
                self.assertNotIn(token, source, f"{path} contains forbidden collector token {token}")

    def test_drm_color_probe_has_no_state_mutation_entrypoints(self):
        source = DRM_COLOR_PROBE.read_text()
        for forbidden in (
            "drmModeAtomicCommit",
            "drmModeObjectSetProperty",
            "drmModeSetCrtc",
            "drmModeSetPlane",
        ):
            self.assertNotIn(forbidden, source)

