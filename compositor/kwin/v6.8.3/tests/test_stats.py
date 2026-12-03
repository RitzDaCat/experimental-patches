import unittest

from tools.stats import nearest_rank
import pytest

pytestmark = pytest.mark.feature("stats", 35)


class NearestRankTest(unittest.TestCase):
    # Pins the one percentile definition every analyzer reports: a measured
    # sample at rank ceil(p * n), never an interpolated value.
    def test_returns_a_measured_sample(self):
        self.assertEqual(nearest_rank([10, 20, 30, 40], 0.5), 20)
        self.assertEqual(nearest_rank([10, 20, 30, 40], 0.99), 40)
        self.assertEqual(nearest_rank([7], 0.01), 7)
        self.assertIsNone(nearest_rank([], 0.5))

