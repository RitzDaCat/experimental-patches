import tempfile
from pathlib import Path
import pytest

import support

pytestmark = pytest.mark.feature("gpu-sampler", 35)


ROOT = support.ROOT
SAMPLER = ROOT / "scripts" / "sample_gpus.sh"


class GpuSamplerTest(support.TestCase):
    # The capture once sampled only NVIDIA GPUs, so AMD and Intel machines
    # got no GPU data and no warning. Pins that a sysfs driver is sampled from
    # the files it has, and that a card with none is named.
    def test_samples_sysfs_driver_and_names_empty_card(self):
        with tempfile.TemporaryDirectory() as scratch:
            scratch = Path(scratch)
            drm = scratch / "drm"
            for card, driver in (("card0", "amdgpu"), ("card1", "simpledrm")):
                (scratch / "drivers" / driver).mkdir(parents=True)
                device = scratch / "devices" / card
                device.mkdir(parents=True)
                (device / "driver").symlink_to(scratch / "drivers" / driver)
                (drm / card).mkdir(parents=True)
                (drm / card / "device").symlink_to(device)
            amd = scratch / "devices" / "card0"
            (amd / "gpu_busy_percent").write_text("37\n")
            # The DRM minor has its own power/ that reads unsupported; the
            # PCI device's is the one that says whether the GPU is suspended.
            (amd / "power").mkdir()
            (amd / "power" / "runtime_status").write_text("active\n")
            (drm / "card0" / "power").mkdir()
            (drm / "card0" / "power" / "runtime_status").write_text("unsupported\n")
            (amd / "hwmon" / "hwmon4").mkdir(parents=True)
            (amd / "hwmon" / "hwmon4" / "power1_average").write_text("41000000\n")
            output = scratch / "out"
            output.mkdir()

            result = support.run(
                ["bash", str(SAMPLER), "1", str(output)],
                env={**support.isolated_environment(scratch), "DRM_CLASS_DIR": str(drm)},
                capture_output=True,
            )

            self.assertEqual(result.returncode, 0, result.stderr)
            self.assertIn("card1 (simpledrm): no readable load, clock or power files", result.stdout)
            rows = (output / "gpu-card0.csv").read_text().splitlines()
            self.assertEqual(rows[0], "epoch_ns,power_runtime_status,gpu_busy_percent,power1_average")
            self.assertEqual(rows[1].split(",")[1:], ["active", "37", "41000000"])

    # xe has one freq directory per tile and GT; only tile0/gt0 was read,
    # which drops the media GT and every tile after the first.
    def test_samples_every_xe_tile_and_gt(self):
        with tempfile.TemporaryDirectory() as scratch:
            scratch = Path(scratch)
            (scratch / "drivers" / "xe").mkdir(parents=True)
            device = scratch / "devices" / "card0"
            for tile, gt in (("tile0", "gt0"), ("tile0", "gt1"), ("tile1", "gt0")):
                freq = device / tile / gt / "freq0"
                freq.mkdir(parents=True)
                (freq / "act_freq").write_text(f"{tile[-1]}{gt[-1]}\n")
            (device / "driver").symlink_to(scratch / "drivers" / "xe")
            drm = scratch / "drm"
            (drm / "card0").mkdir(parents=True)
            (drm / "card0" / "device").symlink_to(device)
            output = scratch / "out"
            output.mkdir()

            result = support.run(
                ["bash", str(SAMPLER), "1", str(output)],
                env={**support.isolated_environment(scratch), "DRM_CLASS_DIR": str(drm)},
                capture_output=True,
            )

            self.assertEqual(result.returncode, 0, result.stderr)
            rows = (output / "gpu-card0.csv").read_text().splitlines()
            self.assertEqual(rows[0], "epoch_ns,tile0_gt0_freq0_act_freq,tile0_gt1_freq0_act_freq,tile1_gt0_freq0_act_freq")
            self.assertEqual(rows[1].split(",")[1:], ["00", "01", "10"])

