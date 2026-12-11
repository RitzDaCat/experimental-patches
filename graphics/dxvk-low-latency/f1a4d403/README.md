# dxvk-low-latency (`f1a4d403`)

Fixes the sign-inverted `ThreadedSleep` bug, replaces static `4 * m_sleepGranularity` busy-spinning
with self-measured adaptive overshoot calibration, preserves exact nanosecond display refresh
intervals, replaces the 8 us bucketed `LatencyStats` histogram with a zero-alloc exact ring
quantile, derives VRR present-timing margin from measured `p95 - p50` spread, and switches outlier
detection to `median + 3 * MAD`.

Applied automatically by [proton-cachyos/cachyos-11.0-20261207/build.sh](../../../proton/proton-cachyos/cachyos-11.0-20261207/build.sh).
