import unittest

from tools.analyze_flip_timing import (
    PS_PER_NS, measured_frame_ps, parse_capture, parse_mode, previous_interrupts,
)
import pytest

pytestmark = pytest.mark.feature("flip-timing", 35)


class FlipTimingTest(unittest.TestCase):
    def test_event_before_first_interrupt_has_no_interrupt(self):
        # A flip event at the start of the capture must not pair with the last
        # interrupt of the capture, which would give a gap of minus the whole
        # capture length.
        self.assertEqual(previous_interrupts([100, 200], [50, 250]), [None, 200])

    def test_frame_period_survives_drift_larger_than_half_a_frame(self):
        # DP-3 measured on 2026-11-23: mode 16669661 ns, real 16699492 ns.
        # Over 1200 frames the drift is two whole frames, so dividing the span
        # by the mode period counts the wrong number of frames.
        real_ns = 16_699_492
        events = [index * 30 * real_ns for index in range(41)]
        measured = measured_frame_ps(events, 16_669_661 * PS_PER_NS)
        self.assertEqual(measured // PS_PER_NS, real_ns)

    def test_capture_lines_become_exact_nanoseconds_per_crtc(self):
        # perf script --ns prints seconds and nine fraction digits; a float
        # parse would round the last digits away, and flips must be kept
        # apart by CRTC.
        lines = [
            "  4321 12345.000000001: irq:irq_handler_entry: irq=97 name=gpu\n",
            "  4321 12345.000000999: drm:drm_vblank_event_delivered: crtc=1 seq=10\n",
            "  4321 12345.000000500: drm:drm_vblank_event_delivered: crtc=0 seq=20\n",
            "not a perf line\n",
        ]
        interrupts, events = parse_capture(lines)
        self.assertEqual(interrupts, [12_345_000_000_001])
        self.assertEqual(events, {0: [12_345_000_000_500], 1: [12_345_000_000_999]})

    def test_flip_event_without_a_crtc_is_refused(self):
        with self.assertRaises(ValueError):
            parse_capture(["  1 1.000000000: drm:drm_vblank_event_delivered: seq=1\n"])

    def test_mode_gives_the_frame_period_in_picoseconds(self):
        # 3840x2160 at 240 Hz from modetest: htotal 4000, vtotal 2429,
        # 2332000 kHz pixel clock.
        crtc, mode = parse_mode("0:4000,2429,2160,2332000")
        self.assertEqual(crtc, 0)
        self.assertEqual(mode.frame_ps(), 4_166_380_789)
        self.assertEqual(mode.vblank_lines(), 269)

