# vkd3d-low-latency (`da999d4e`)

Fixes the missing `return` in `SleepValueFilter::push()` (with frame-interval-scaled debounce),
replaces the hardcoded `125 us` Wine threshold in `util_sleep.cpp` with self-measured adaptive
overshoot calibration, avoids spawning an unused `ThreadedSleep` thread, switches outlier
rejection to `median + 3 * MAD`, and allows signed `VKD3D_LOW_LATENCY_OFFSET`.

Applied automatically by [proton-cachyos/cachyos-11.0-20261207/build.sh](../../../proton/proton-cachyos/cachyos-11.0-20261207/build.sh).
