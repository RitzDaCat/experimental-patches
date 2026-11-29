import platform
import struct
import unittest

import pytest

pytestmark = pytest.mark.feature("evdev-probe", 34)

probe = pytest.importorskip("tools.evdev_latency_probe", reason="python-evdev is not installed")

# EVIOCSCLOCKID from <linux/input.h>, _IOW('E', 0xa0, int), as the kernel
# header defines it on asm-generic architectures (printed by a C program
# including the header on x86_64, 2026-11-27).
EVIOCSCLOCKID = 0x400445A0


class EvdevProbeTest(unittest.TestCase):
    # The probe encodes the ioctl itself. A wrong direction bit or size field
    # makes the clock switch fail, and every delay is then measured against
    # CLOCK_REALTIME.
    @unittest.skipUnless(platform.machine() in probe._ASM_GENERIC_IOCTL_MACHINES,
                         "the probe refuses other ioctl layouts")
    def test_clock_ioctl_matches_the_kernel_header(self):
        self.assertEqual(probe._iow(ord("E"), 0xA0, struct.calcsize("i")), EVIOCSCLOCKID)

