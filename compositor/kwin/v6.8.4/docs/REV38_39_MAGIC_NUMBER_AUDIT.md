# Revisions 38 and 39: Static Timing Constant Audit and Replacements

Revisions 38 and 39 audited the KWin `6.8.4` compositor, DRM commit pipeline,
Wayland surface timing, OpenGL frame-timing path, and patches `0001`–`0009` to
replace hardcoded millisecond/microsecond magic numbers and polling loops with
refresh-derived, wall-clock, or event-driven mechanisms.

All timing numbers below are expressed in nanoseconds (`ns`) with microsecond
(`us`) or millisecond (`ms`) equivalents where helpful. Code-level bounds
describe the scheduling or polling delay removed in source; they are **not** a
claimed physical input-to-photon measurement.

## Summary of Changes

### Patch `0003` — RenderLoop, VRR, Screencast, and OpenGL Frame Timing

| Area | Previous behaviour (stock / rev 37) | Revision 38–39 behaviour |
| --- | --- | --- |
| Adaptive wake floor | `max(R / 256, 1 ns)` (`16,276 ns` @ 240 Hz, `65,104 ns` @ 60 Hz) | `min(R / 512, 10,000 ns)` (`8,138 ns` @ 240 Hz, `10,000 ns` @ 60 Hz) |
| Adaptive render floor | `max(R / 64, 1 ns)` (`65,104 ns` @ 240 Hz, `260,416 ns` @ 60 Hz) | `min(R / 256, 20,000 ns)` (`16,276 ns` @ 240 Hz, `20,000 ns` @ 60 Hz) |
| Wake clean-window descent | Halved slowly (`/ 4` excess per window) | Proportional `/ 2` excess removal per clean window |
| Controller windows & emergency shield | Fixed frame counts (`256` wake / `128` render / `8` emergency) across all refresh rates | Wall-clock normalized by refresh rate (`256` / `128` / `8` @ 240 Hz; `64` / `32` / `2` @ 60 Hz) |
| Cold-wake render budget | `pageflipsSinceLastToTarget > 100` (`416.6 ms` @ 240 Hz) triggered full-frame early wake | Wall-clock `> 500 ms` idle check using measured `coldWakeRenderBudget` |
| Triple-buffering exit | Fixed slow exit count | Fast-exit in `4` frames when render duration stays `< 0.85 * vblankInterval` |
| Stock `renderJournal` overhead | Ran stock `renderJournal.add()`/`result()` every frame even when adaptive budget was active | Skipped when `renderBudgetMode == 2` and debug output is disabled |
| `SurfaceItem::frameTimeEstimation()` | Fixed sample window sensitive to single outliers and static stall threshold | 16-sample outlier-trimmed mean with dynamic stall cutoff `clamp(4 * cadence, 33 ms, 100 ms)` |
| VRR cursor delay & overdue background damage | `maxVrrCursorDelay` uncapped; overdue background damage deferred by fixed `33 ms` (`33,000,000 ns`) | `maxVrrCursorDelay` capped to measured foreground cadence; overdue background damage deferred by one measured cadence |
| PipeWire / Sunshine screencast pacing | `VsyncSource::arm()` snapped every recording tick onto a monotonic-epoch `vblankInterval` grid (`0..vblankInterval` phase lag) | Added phase-free `VsyncSource::armInterval()` wired into `ScreenCastStream::scheduleRecord()` (`VirtualOutput` remains on stock `arm()`) |
| OpenGL timer queries (`EglContext`) | Allocated/deleted a GL timer query object every frame | 16-handle GL timer query pool on `EglContext` (`takeTimerQuery` / `recycleTimerQuery`), recycling only retired queries with `m_result` and cleaning up in `~EglContext()` |
| Duplicate `glFlush()` | Extra `glFlush()` immediately before `EGLNativeFence` creation in `drm_egl_layer_surface.cpp` | Duplicate `glFlush()` removed |

### Patch `0005` — DRM Commit Overhead and Safety Margin

| Area | Previous behaviour (stock / rev 37) | Revision 38–39 behaviour |
| --- | --- | --- |
| DRM commit-thread sleep | Relative uninterruptible `std::this_thread::sleep_until` | Absolute `CLOCK_MONOTONIC` `m_commitPending.wait_until(lock, wakeupTime)` |
| `DrmCommitOverhead` | Stock `1,000,000 ns` (`1 ms`) cold start, `/ 10` single-spike ratchet, and `2,083,159 ns` (240 Hz) / `3,000,000 ns` (60 Hz) VRR/tearing ceiling pin | Outlier-resistant estimator: `250,000 ns` (`250 us`) cold start, warms on commit #1, 8-commit emergency shield, 2nd-peak window |
| `DrmSafetyMargin` windows & caps | Fixed sample windows and uncapped refresh-scaled guard/headroom | Time-normalized windows (`256` @ 240 Hz, `64` @ 60 Hz) with capped guard (`5,000 ns`) and headroom (`25,000 ns`) |

### Patch `0007` — Direct Scanout Eligibility with Linear Cursor Offload

| Area | Previous behaviour (stock / rev 37) | Revision 38–39 behaviour |
| --- | --- | --- |
| Fullscreen >32 bpp (FP16 HDR) surfaces | Rejected as direct-scanout candidates in `workspacescene.cpp` | Opaque fullscreen >32 bpp (FP16 HDR) surfaces remain direct-scanout candidates when `LinearCursorOffload` is active |

### Patch `0009` — Early Buffer Apply, Commit Timing, and Event-Driven Waits

| Area | Previous behaviour (stock / rev 37) | Revision 38–39 behaviour |
| --- | --- | --- |
| VRR cursor-delay loop | Remaining `50,000 ns` (`50 us`) polling loop in `drm_commit_thread.cpp` | Event-driven `ppoll()` via `waitForBuffers(lock, delayedTarget)` + `BufferWaitResult` + `m_commitGeneration` (zero `50 us` polling loops left) |
| `NoUnreadableBuffers` stepping | Advanced target in fixed `+50,000 ns` (`+50 us`) increments | Jumps directly to `earliestReadyTarget()` |
| `DrmAtomicCommit` `pageflipSlop` | Fixed `500,000 ns` (`500 us`) | Refresh-scaled `min(500,000 ns, R / 16)` (`260,395 ns` @ 240 Hz) |
| `SurfaceInterface` `fallbackTimer` | Whole-millisecond `QTimer` (`ceil<milliseconds>`) | Lazily allocated nanosecond `PreciseTimer` (`timerfd`) |
| `EarlyBufferApply` with visible cursor | Disabled whenever a hardware cursor was on the output | Enabled on VRR (`AdaptiveSync` / `AdaptiveAsync`) even when a hardware cursor is visible; `!isOnOutput` guard retained only for non-VRR `Async` tearing |

## Revision 40 — Hot-Path Lock Contention, Non-Blocking GL Queries, and Redundant Work

| Area | Previous behaviour (rev 39) | Revision 40 behaviour |
| --- | --- | --- |
| `GLRenderTimeQuery::query()` (`0003`) | Unconditional `glGetQueryObjecti64v(..., GL_QUERY_RESULT, &end)` | Checks `GL_QUERY_RESULT_AVAILABLE` first and returns `std::nullopt` if unretired, preventing synchronous main-thread GPU stalls |
| `RenderLoop` & `DrmCommitThread` clocks (`0003`/`0009`) | Duplicate `steady_clock::now()` calls in `scheduleNextRepaint()`/`scheduleRepaint()` and `addCommit()` | Reuses a single `steady_clock::now()` timestamp per call |
| `Transaction::apply()` (`0009`) | Ran `std::sort` unconditionally on every commit | Guards `std::sort` with `if (m_entries.size() > 1)` so single-surface commits skip sort setup |
| `LibInput::Connection` (`0009`) | Held `m_mutex` across evdev `read()` syscalls (`handleEvent`), `Q_EMIT eventsRead()`, and the entire Wayland/cursor/DRM signal dispatch loop (`processEvents`); deferred `wl_display_flush_clients()` to `aboutToBlock` | Drains evdev into a local batch unlocked, swaps `m_eventQueue` in O(1) under `m_mutex`, dispatches all signals lock-free, and flushes Wayland client sockets immediately after client input dispatch when `LatencyExperiment` is active |

## Verification Status

- C++ tests (`check()`): `TestColorspaces` (3/3), `DrmTest` (8/8), and `DrmSafetyMarginTest` (9/9) pass.
- Python & provenance suite (`./bin/kwin-latencyctl test`): 111/111 pytest cases pass, README graph checks pass, 58-file patched overlay matches byte-for-byte, and `libKScreenLocker.so.6` linkage is verified.
- Live boot verification: installed and booted on kernel `7.3.8-1-cachyos` with NVIDIA open `620.85.02` (RTX 4090, 240 Hz primary + 60 Hz secondary) with zero KWin/DRM/GL/NVIDIA/PipeWire runtime errors.
- Physical input-to-photon latency has not yet been measured with external hardware; see [SCHEDULING_MODEL_AND_CLAIMS.md](SCHEDULING_MODEL_AND_CLAIMS.md) and [INPUT_TO_PHOTON_MEASUREMENT_PLAN.md](INPUT_TO_PHOTON_MEASUREMENT_PLAN.md).
