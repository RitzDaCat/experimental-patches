#!/usr/bin/env python3

import unittest

from tools.analyze_flip_timing import measured_frame_ps, previous_interrupts

PS_PER_NS = 1000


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


if __name__ == "__main__":
    unittest.main()
