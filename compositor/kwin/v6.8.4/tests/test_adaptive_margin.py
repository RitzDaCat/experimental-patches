import unittest

from models.adaptive_margin import AdaptiveMarginController
import pytest

import support

pytestmark = pytest.mark.feature("adaptive-margin", 39)


class AdaptiveMarginControllerTest(unittest.TestCase):
    def setUp(self):
        self.controller = AdaptiveMarginController(1_000_000_000 // 240)

    def feed_window(self, path="vsync", values=None):
        values = values or [10_000] * self.controller.window_size
        for value in values:
            self.assertTrue(self.controller.sample(path, value))

    # These assert literal nanosecond values on purpose. Recomputing the
    # controller's own `margin_ns - max(difference_ns // 2, guard_ns)` here made
    # the tests tautological: changing `// 2` to `// 4` in the model changed the
    # expectation with it and the suite stayed green, so the decay rate -- the
    # exact regression these guard -- was unguarded. At 240 Hz the defaults are
    # ceiling 1_000_000 ns, floor 8_138 ns, guard 2_034 ns, and the margin
    # starts at the 1_000_000 ns stock allowance, so a clean 10_000 ns window
    # targets 12_034 ns and decays by (1_000_000 - 12_034) // 2 = 493_983 ns to
    # 506_017 ns.
    ONE_CLEAN_WINDOW_MARGIN_NS = 506_017

    def test_constants_match_the_compositor(self):
        # The model restates renderloop.cpp. A constant changed there alone
        # leaves every other test here simulating a controller nobody runs.
        controller = self.controller
        self.assertEqual(controller.window_size,
                         support.renderloop_constant("s_adaptiveMarginWindowSize"))
        self.assertEqual(controller.external_stall_fallback_count,
                         support.renderloop_constant("s_adaptiveExternalStallFallbackCount"))
        for bound in ("Floor", "Guard", "Hysteresis", "Ceiling"):
            self.assertEqual(getattr(controller, f"{bound.lower()}_ns"),
                             support.renderloop_bound(f"adaptiveMargin{bound}", controller.refresh_ns),
                             bound)

    def test_clean_windows_reduce_only_one_bounded_step(self):
        self.assertEqual(self.controller.ceiling_ns, 1_000_000)
        self.feed_window()
        state = self.controller.states["vsync"]
        self.assertTrue(state.warmed_up)
        self.assertEqual(state.margin_ns, self.ONE_CLEAN_WINDOW_MARGIN_NS)

    def test_one_large_stall_does_not_poison_window(self):
        # A single 6.9 ms outlier must not change the outcome: the controller
        # tracks the second largest sample, so the window still decays exactly
        # as if every sample had been clean.
        self.feed_window(values=[6_900_000] + [10_000] * 255)
        self.assertEqual(
            self.controller.states["vsync"].margin_ns, self.ONE_CLEAN_WINDOW_MARGIN_NS
        )

    def test_two_large_stalls_restore_ceiling_immediately(self):
        self.feed_window()
        state = self.controller.states["vsync"]
        reduced = state.margin_ns
        self.controller.sample("vsync", 2_500_000)
        self.assertEqual(state.margin_ns, reduced)
        self.controller.sample("vsync", 2_500_000)
        self.assertEqual(state.margin_ns, self.controller.ceiling_ns)

    def test_second_largest_rejects_one_in_window_spike(self):
        for _ in range(32):
            self.feed_window()
        state = self.controller.states["vsync"]
        target_ns = max(10_000 + self.controller.guard_ns, self.controller.floor_ns)
        self.assertLessEqual(state.margin_ns, target_ns + self.controller.hysteresis_ns)
        baseline = state.margin_ns
        self.feed_window(values=[500_000] + [10_000] * 255)
        self.assertEqual(state.margin_ns, baseline)

    def test_repeated_tail_is_learned(self):
        for _ in range(32):
            self.feed_window()
        baseline = self.controller.states["vsync"].margin_ns
        self.controller.sample("vsync", 400_000)
        self.assertEqual(self.controller.states["vsync"].margin_ns, baseline)
        self.controller.sample("vsync", 400_000)
        self.assertEqual(self.controller.states["vsync"].margin_ns, 400_000 + self.controller.guard_ns)

    def test_presentation_paths_are_independent(self):
        self.feed_window("vsync")
        self.assertLess(self.controller.states["vsync"].margin_ns, self.controller.initial_ns)
        self.assertEqual(self.controller.states["adaptive-sync"].margin_ns, self.controller.initial_ns)

    def test_refresh_reset_restores_all_paths(self):
        self.feed_window("vsync")
        self.controller.reset()
        self.assertTrue(all(state.margin_ns == self.controller.initial_ns for state in self.controller.states.values()))
        self.assertTrue(all(not state.warmed_up for state in self.controller.states.values()))

    def test_cold_start_uses_stock_allowance_within_bounds(self):
        # Ceiling is capped at stock 1 ms so lower refresh rates never wake
        # earlier than stock even after external stalls.
        sixty = AdaptiveMarginController(1_000_000_000 // 60)
        self.assertEqual(sixty.ceiling_ns, 1_000_000)
        self.assertEqual(sixty.floor_ns, 10_000)
        self.assertEqual(sixty.guard_ns, 4_000)
        self.assertEqual(sixty.hysteresis_ns, 8_000)
        self.assertEqual(sixty.effective_window_size, 64)
        self.assertEqual(sixty.states["vsync"].margin_ns, 1_000_000)
        thousand = AdaptiveMarginController(1_000_000)
        self.assertEqual(thousand.ceiling_ns, 250_000)
        self.assertEqual(thousand.states["vsync"].margin_ns, 250_000)

    def test_ineligible_samples_do_not_train(self):
        for _ in range(256):
            self.assertFalse(self.controller.sample("vsync", 10_000, eligible=False))
        self.assertEqual(self.controller.states["vsync"].sample_count, 0)

