# DXVK (`ac01fcec`)

Replaces the hardcoded `4 * m_sleepGranularity + duration / 6` busy-spin threshold in
`dxvk::Sleep` with a runtime self-measured overshoot controller and x86 `PAUSE` spin tail.

Applied automatically by [proton-cachyos/cachyos-11.0-20261207/build.sh](../../../proton/proton-cachyos/cachyos-11.0-20261207/build.sh).
