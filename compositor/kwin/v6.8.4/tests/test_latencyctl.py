import fnmatch
import re
import shutil
import subprocess
import tempfile
import unittest
from pathlib import Path

import pytest

import support

pytestmark = pytest.mark.feature("latencyctl", 43)


ROOT = support.ROOT
CTL = ROOT / "bin" / "kwin-latencyctl"
TRACE = ROOT / "scripts" / "capture_pipeline_window.sh"
COLOR_TEST = ROOT / "scripts" / "run_color_validation.sh"
COMMON = ROOT / "scripts" / "lib" / "capture-common.sh"
GATE = ROOT / "packaging" / "kwin-latency-check-gate.sh"
LATENCY_EXPERIMENT = ROOT / "reference" / "patched-overlay" / "src" / "core" / "latencyexperiment.cpp"


class LatencyControlTest(support.TestCase):
    def setUp(self):
        directory = tempfile.TemporaryDirectory()
        self.addCleanup(directory.cleanup)
        self.home = Path(directory.name)

    def run_ctl(self, *arguments):
        # Stubs stand in for kwriteconfig6, systemctl and pacman, so no test
        # rewrites the developer's kwinrc, user manager or packages.
        support.install_stubs(self.home / "stubs")
        return support.run(
            [str(CTL), *arguments],
            cwd=ROOT,
            env=support.isolated_environment(self.home),
            check=True,
            capture_output=True,
        )

    def test_trace_and_color_scripts_have_valid_bash_syntax(self):
        support.run(["bash", "-n", str(TRACE)], check=True)
        support.run(["bash", "-n", str(COLOR_TEST)], check=True)

    def test_help_exposes_one_policy_without_presets(self):
        output = self.run_ctl("help").stdout
        self.assertIn("one reviewed low-latency policy", output)
        self.assertIn("regate [--kernel REL]", output)
        self.assertIn("/etc/kwin-latency/allowed-kernel", output)
        self.assertIn("capture-on", output)
        self.assertIn("capture-off", output)
        self.assertIn("--capture", output)
        self.assertNotIn("preset", "\n".join(line for line in output.splitlines() if line.startswith("  ")))
        self.assertIn("game [--off] -- CMD", output)
        self.assertIn("kwin-latency-game --off -- %command%", output)
        self.assertIn("defaults ON", output)
        self.assertIn("LatencyExperiment", output)

    def test_install_can_stage_capture_before_the_same_restart(self):
        script = CTL.read_text()
        self.assertIn("--capture) capture=1", script)
        self.assertIn('write_policy "$kernel" "$capture"', script)

    def test_dry_run_enable_writes_only_three_effective_settings(self):
        profile = self.home / "environment.d" / "90-kwin-latency.conf"
        profile.parent.mkdir(parents=True)
        original = "user-owned sentinel\n"
        profile.write_text(original)

        output = self.run_ctl(
            "--dry-run",
            "enable",
            "--kernel",
            "test-kernel",
                    ).stdout

        rendered = output.split(f"Would write {profile}:\n", 1)[1].split("DRY RUN:", 1)[0]
        settings = [line for line in rendered.splitlines() if line.startswith("KWIN_")]
        self.assertEqual(
            settings,
            [
                "KWIN_COMPOSITOR_EXPERIMENT_KERNEL_RELEASE=test-kernel",
                "KWIN_ADAPTIVE_COMPOSITOR_MARGIN=2",
                "KWIN_VRR_REPAINT_COALESCING=1",
            ],
        )
        self.assertEqual(profile.read_text(), original)

    def test_capture_is_one_master_switch_and_render_budget_is_shadow_only(self):
        output = self.run_ctl(
            "--dry-run",
            "capture-on",
            "--kernel",
            "test-kernel",
                    ).stdout
        settings = [line for line in output.splitlines() if line.startswith("KWIN_")]
        self.assertEqual(
            settings,
            [
                "KWIN_COMPOSITOR_EXPERIMENT_KERNEL_RELEASE=test-kernel",
                "KWIN_ADAPTIVE_COMPOSITOR_MARGIN=2",
                "KWIN_VRR_REPAINT_COALESCING=1",
                "KWIN_LATENCY_CAPTURE=1",
                "KWIN_ADAPTIVE_RENDER_BUDGET=1",
            ],
        )
        self.assertIn("shadow-only", output)

    def test_esports_policy_activates_render_budget_control(self):
        output = self.run_ctl(
            "--dry-run",
            "esports",
            "--kernel",
            "test-kernel",
                    ).stdout
        settings = [line for line in output.splitlines() if line.startswith("KWIN_")]
        self.assertEqual(
            settings,
            [
                "KWIN_COMPOSITOR_EXPERIMENT_KERNEL_RELEASE=test-kernel",
                "KWIN_ADAPTIVE_COMPOSITOR_MARGIN=2",
                "KWIN_VRR_REPAINT_COALESCING=1",
                "KWIN_ADAPTIVE_RENDER_BUDGET=2",
            ],
        )
        self.assertIn("ACTIVE", output)
        set_environment = next(
            line for line in output.splitlines() if "--user set-environment" in line
        )
        self.assertNotIn("KWIN_LATENCY_CAPTURE", set_environment)

    def test_capture_off_preserves_performance_policy(self):
        profile = self.home / "environment.d" / "90-kwin-latency.conf"
        profile.parent.mkdir(parents=True)
        profile.write_text(
            "KWIN_COMPOSITOR_EXPERIMENT_KERNEL_RELEASE=test-kernel\n"
            "KWIN_LATENCY_CAPTURE=1\n"
        )
        output = self.run_ctl("--dry-run", "capture-off").stdout
        rendered = output.split(f"Would write {profile}:\n", 1)[1].split("DRY RUN:", 1)[0]
        self.assertNotIn("KWIN_LATENCY_CAPTURE", rendered)
        self.assertIn("KWIN_ADAPTIVE_COMPOSITOR_MARGIN=2", rendered)

    def test_dry_run_disable_preserves_existing_profile(self):
        profile = self.home / "environment.d" / "90-kwin-latency.conf"
        profile.parent.mkdir(parents=True)
        original = "user-owned sentinel\n"
        profile.write_text(original)

        output = self.run_ctl("--dry-run", "disable").stdout

        self.assertIn(f"rm -f {profile}", output)
        self.assertEqual(profile.read_text(), original)

    def test_enable_dry_run_writes_the_live_kwinrc_opt_in(self):
        output = self.run_ctl(
            "--dry-run",
            "enable",
            "--kernel",
            "test-kernel",
                    ).stdout
        self.assertIn(
            "DRY RUN: kwriteconfig6 --file kwinrc --group LatencyExperiment "
            "--key Enabled --notify true",
            output,
        )
        self.assertIn("Opt-in (kwinrc):  enabled", output)
        self.assertIn("applies to the running compositor at once", output)

    def test_disable_dry_run_writes_enabled_false(self):
        # The policy defaults on, so deleting the group alone would leave it
        # enabled: disable has to clear the overrides and then write false.
        output = self.run_ctl(
            "--dry-run",
            "disable",
                    ).stdout
        for key in (
            "Enabled",
            "SchedulerMarginMode",
            "RenderBudgetMode",
            "VrrRepaintCoalescing",
            "SchedulerMarginUs",
            "NvidiaOutputLut",
            "LinearCursorOffload",
            "DirectScanoutFirst",
            "NvidiaInFenceSubmit",
        ):
            self.assertIn(
                "DRY RUN: kwriteconfig6 --file kwinrc --group LatencyExperiment "
                f"--key {key} --notify --delete",
                output,
            )
        disabled = (
            "DRY RUN: kwriteconfig6 --file kwinrc --group LatencyExperiment "
            "--key Enabled --notify false"
        )
        self.assertIn(disabled, output)
        self.assertGreater(
            output.index(disabled),
            output.index("--key Enabled --notify --delete"),
        )
        # Deletion is a mutation, so --dry-run must not have performed it.
        self.assertFalse((self.home / "argv.log").exists())

    def test_status_states_the_opt_in_policy_unambiguously(self):
        output = self.run_ctl(
            "status").stdout
        self.assertIn(
            "Opt-in (kwinrc):  enabled (key absent; revision 32+ defaults "
            "on, revisions 22-31 off)",
            output,
        )
        for key in ("Enabled", "SchedulerMarginMode", "SchedulerMarginUs"):
            self.assertIn(f"  LatencyExperiment/{key}: absent", output)

        (self.home / "state" / "Enabled").write_text("true")
        enabled = self.run_ctl(
            "status").stdout
        self.assertIn("Opt-in (kwinrc):  enabled", enabled)
        self.assertIn("  LatencyExperiment/Enabled: true", enabled)

        (self.home / "state" / "Enabled").write_text("false")
        disabled = self.run_ctl(
            "status").stdout
        self.assertIn("Opt-in (kwinrc):  disabled (stock policy)", disabled)

    def test_status_survives_a_machine_without_the_kconfig_tools(self):
        script = CTL.read_text()
        self.assertIn("command -v kreadconfig6 >/dev/null || return 0", script)
        self.assertIn('note "Opt-in (kwinrc):  unknown (kreadconfig6 not installed)"', script)

    def test_install_and_rollback_never_write_enabled_false(self):
        # Writing false here would leave a reinstalled package switched off.
        install = support.shell_function(CTL, "install_command")
        self.assertNotIn("disable_policy", install)
        self.assertIn("clear_policy", install)
        self.assertIn("kwinrc_delete_group", install)
        self.assertNotIn("disable_policy", support.shell_function(CTL, "rollback_command"))

    def test_install_step_receives_the_named_kernel_and_uses_local_release(self):
        # install.sh must pass --kernel "$target" so /etc/kwin-latency/allowed-kernel
        # tracks the validated kernel, and write local promotion to LOCAL_RELEASE_FILE
        # rather than dirtying git-tracked artifacts/RELEASE.
        installer = (ROOT / "install.sh").read_text()
        self.assertIn('install --package "$package" --kernel "$target"', installer)
        self.assertIn('LOCAL_RELEASE_FILE', installer)
        self.assertNotIn('sed -i "s/^PROJECT_REVISION=', installer)

    def test_snapshot_covers_every_interactive_pipeline_domain(self):
        script = CTL.read_text()
        for artifact in (
            "scheduling.txt",
            "audio.txt",
            "usb-and-irqs.txt",
            "input.txt",
            "output-and-drm.txt",
        ):
            self.assertIn(artifact, script)

    def test_trace_is_fixed_duration_and_does_not_enable_telemetry(self):
        script = TRACE.read_text()
        common = COMMON.read_text()
        self.assertTrue("\nCAPTURE_WINDOW_SECONDS=10\n" in common, "capture window is not 10 s")
        self.assertTrue("\nCAPTURE_STATE_WINDOW_SECONDS=10\n" in common, "state window is not 10 s")
        self.assertTrue("duration_seconds=$CAPTURE_WINDOW_SECONDS" in script, "window not from capture-common.sh")
        self.assertTrue("auxiliary_duration_seconds=$CAPTURE_STATE_WINDOW_SECONDS" in script,
                        "state window not from capture-common.sh")
        self.assertNotIn("KWIN_LOG_PERFORMANCE_DATA=1", script)
        self.assertNotIn("KWIN_INPUT_LATENCY_TELEMETRY=1", script)
        self.assertIn('telemetry_files "${TIMING_TELEMETRY_GLOBS[@]}"', script)
        # GPU driver queries must not perturb the measured window.
        self.assertLess(script.index('sleep "$duration_seconds"'), script.index("sample_gpus.sh"))
        self.assertIn("clock-correlation.tsv", script)
        self.assertIn("probe_drm_color before", script)

    def test_analyzer_reads_every_telemetry_file_the_capture_copies(self):
        from tools import analyze_capture
        analyzer_globs = (analyze_capture.COMPOSITOR_TELEMETRY_GLOB, analyze_capture.DRM_TELEMETRY_GLOB,
                          analyze_capture.INPUT_TELEMETRY_GLOB, analyze_capture.COLOR_TELEMETRY_GLOB)
        copied = support.bash_array(COMMON, "TIMING_TELEMETRY_GLOBS") + support.bash_array(COMMON, "COLOR_TELEMETRY_GLOBS")
        self.assertEqual(len(copied), 5)
        for name in copied:
            self.assertTrue(any(fnmatch.fnmatchcase(name, glob) for glob in analyzer_globs),
                            f"the analyzer reads no file named '{name}'")

    def test_controller_tables_match_the_compositor(self):
        # An environment variable the controller does not list survives
        # "disable" in the user manager; a kwinrc key it does not list is
        # never cleared or shown.
        added = "".join(line for patch in sorted((ROOT / "patches").glob("00*.patch"))
                        for line in patch.read_text().splitlines(keepends=True)
                        if line.startswith("+"))
        self.assertEqual(sorted(support.bash_array(CTL, "managed_variables")),
                         sorted(set(re.findall(r'"(KWIN_[A-Z_]+)"', added))))
        self.assertEqual(support.bash_array(CTL, "kwinrc_keys"),
                         re.findall(r'readEntry\("(\w+)"', LATENCY_EXPERIMENT.read_text()))

    def test_pacman_hook_reads_the_allowed_release_as_status_does(self):
        # The hook is installed alone, so it cannot source the controller; its
        # root-owned gate reader must match the controller's byte-for-byte.
        self.assertEqual(
            support.shell_function(GATE, "allowed_release"),
            support.shell_function(CTL, "allowed_kernel_release"),
        )

    def test_regate_validates_kernel_release_and_module_tree(self):
        # Installed bootable kernels are accepted in dry-run across every Arch
        # kernel naming convention; a missing module tree or whitespace fails.
        for release in ("6.12.1-arch1-1", "6.12.1-zen1-1-zen", "7.3.6-3-cachyos",
                        "7.3.7-2-cachyos", "6.13.0-rc1-1-mainline"):
            (self.home / "modules" / release).mkdir(parents=True, exist_ok=True)
            output = self.run_ctl("--dry-run", "regate", "--kernel", release).stdout
            self.assertIn(f"write '{release}' to /etc/kwin-latency/allowed-kernel", output)

        with self.assertRaises(subprocess.CalledProcessError) as missing:
            self.run_ctl("--dry-run", "regate", "--kernel", "9.9.9-missing")
        self.assertIn("no module tree for '9.9.9-missing'", missing.exception.stderr)

        with self.assertRaises(subprocess.CalledProcessError) as invalid:
            self.run_ctl("--dry-run", "regate", "--kernel", "bad kernel")
        self.assertIn("invalid kernel release", invalid.exception.stderr)

    def test_trace_requires_the_exact_capture_live_schema(self):
        controller = CTL.read_text()
        self.assertIn("completion callback timestamp", controller)
        self.assertIn("scene frame and postpaint duration", controller)
        self.assertIn("queued_ns", controller)
        self.assertIn("lacks the exact-capture schema", controller)

    def test_color_validation_uses_exact_nearest_neighbor_blocks(self):
        script = COLOR_TEST.read_text()
        self.assertIn("--scale=nearest", script)
        self.assertIn("--target-prim=bt.709", script)
        self.assertIn("--target-trc=srgb", script)
        self.assertTrue((ROOT / "tools" / "color-validation-pattern.ppm").exists())


    # Every other policy test is a dry run, so the real write, its mode, and
    # disable's removal of it were never run.
    def test_esports_writes_the_profile_and_disable_removes_it(self):
        profile = self.home / "environment.d" / "90-kwin-latency.conf"
        self.run_ctl("esports", "--kernel", "test-kernel")
        lines = profile.read_text().splitlines()
        self.assertEqual(lines[1:], [
            "KWIN_COMPOSITOR_EXPERIMENT_KERNEL_RELEASE=test-kernel",
            "KWIN_ADAPTIVE_COMPOSITOR_MARGIN=2",
            "KWIN_VRR_REPAINT_COALESCING=1",
            "KWIN_ADAPTIVE_RENDER_BUDGET=2",
        ])
        self.assertEqual(profile.stat().st_mode & 0o777, 0o644)
        self.assertEqual((self.home / "state" / "Enabled").read_text(), "true")
        self.assertEqual((self.home / "state" / "RenderBudgetMode").read_text(), "2")

        self.run_ctl("disable")
        self.assertFalse(profile.exists())
        self.assertEqual((self.home / "state" / "Enabled").read_text(), "false")
        self.assertFalse((self.home / "state" / "RenderBudgetMode").exists())

    # "game" hands every argument to the wrapped command, so an option before
    # it cannot be honoured; it once ran the wrapper and ignored --dry-run.
    def test_an_option_before_game_is_refused_without_running_the_wrapper(self):
        with self.assertRaises(subprocess.CalledProcessError) as raised:
            self.run_ctl("--dry-run", "game", "--", "true")
        self.assertIn("game takes no options before it", raised.exception.stderr)
        self.assertFalse((self.home / "argv.log").exists())



def candidate_markers():
    """The marker strings verify_package requires, read from the script."""
    markers = [row.split("|")[1] for row in support.bash_array(CTL, "candidate_markers")]
    return ["KWIN_COMPOSITOR_EXPERIMENT_KERNEL_RELEASE", *markers]


# verify_package is the gate between install and pacman -U: it must refuse a
# package that is not the promoted build. It had no test, and a manifest
# missing from a fresh checkout made it die instead of warn.
@unittest.skipUnless(all(shutil.which(tool) for tool in ("bsdtar", "strings", "vercmp")),
                     "needs bsdtar, strings and vercmp")
class VerifyPackageTest(support.TestCase):
    def setUp(self):
        directory = tempfile.TemporaryDirectory()
        self.addCleanup(directory.cleanup)
        self.home = Path(directory.name)
        support.install_stubs(self.home / "stubs")
        self.release = support.release_fields(ROOT)

    def build_package(self, revision, markers):
        root = self.home / "package-root"
        (root / "usr" / "lib").mkdir(parents=True)
        library = b"\0".join(marker.encode() for marker in markers) + b"\0"
        (root / "usr" / "lib" / "libkwin.so.6.8.4").write_bytes(library)
        (root / ".PKGINFO").write_text(f"pkgname = kwin\npkgver = {self.release['PACMAN_VERSION']}\n"
            f"xdata = pkgtype=pkg\nxdata = kwin-latency-revision={revision}\n")
        package = self.home / "kwin-test.pkg.tar"
        support.run(["bsdtar", "-cf", str(package), "-C", str(root), ".PKGINFO", "usr"], check=True)
        version = self.release["PACMAN_VERSION"]
        state = support.isolated_environment(self.home)["STUB_STATE"]
        Path(state, "pacman-Si").write_text(f"Version         : {version}\n")
        return package

    def install(self, package):
        return support.run(
            [str(CTL), "--dry-run", "install", "--package", str(package)],
            cwd=ROOT,
            env=support.isolated_environment(self.home),
            capture_output=True,
        )

    def test_accepts_the_promoted_package(self):
        package = self.build_package(self.release["PROJECT_REVISION"], candidate_markers())
        result = self.install(package)
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertIn("DRY RUN: sudo pacman -U", result.stdout)

    def test_refuses_a_package_missing_a_feature(self):
        package = self.build_package(self.release["PROJECT_REVISION"], candidate_markers()[:-1])
        result = self.install(package)
        self.assertNotEqual(result.returncode, 0)
        self.assertIn("error: package lacks", result.stderr)

    def test_refuses_a_package_from_another_revision(self):
        package = self.build_package(int(self.release["PROJECT_REVISION"]) - 1, candidate_markers())
        result = self.install(package)
        self.assertNotEqual(result.returncode, 0)
        self.assertIn("does not identify project revision", result.stderr)

