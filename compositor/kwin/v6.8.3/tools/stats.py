"""Percentiles shared by every analyzer, so a p99 means the same in each.

The definition is nearest rank: the p-th percentile of n samples is the
smallest sample with at least ceil(p * n) samples at or below it. It always
returns a measured sample, never an interpolated value, so a tail figure is
a frame or an event that really happened.
"""

from __future__ import annotations

import math


def nearest_rank_index(count: int, fraction: float) -> int:
    """Return the zero-based index of the nearest-rank percentile."""
    if count <= 0:
        raise ValueError("a percentile needs at least one sample")
    if not 0 < fraction <= 1:
        raise ValueError(f"percentile fraction {fraction} is outside (0, 1]")
    return max(1, math.ceil(fraction * count)) - 1


def nearest_rank(sorted_values: list, fraction: float):
    """Return the nearest-rank percentile of an ascending list, or None."""
    if not sorted_values:
        return None
    return sorted_values[nearest_rank_index(len(sorted_values), fraction)]
