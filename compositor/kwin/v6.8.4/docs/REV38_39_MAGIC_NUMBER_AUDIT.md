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

## Revision 41 — NVIDIA Vendor Plane Color Pipeline for Direct Scanout with `color_pipeline=0`

| Area | Previous behaviour (rev 40) | Revision 41 behaviour |
| --- | --- | --- |
| SDR / FP16 / PQ direct scanout on HDR outputs (`0006`) | Required `nvidia_drm.color_pipeline=1` + `KWIN_DRM_USE_COLOR_PIPELINE=1` (upstream `drm_colorop` path affected by `620.85.02` `fmt_ctm` leak / pageflip stalls); with `color_pipeline=0`, SDR games on HDR monitors fell back to OpenGL compositing and lost `EarlyBufferApply` | Uses NVIDIA's refcount-safe vendor plane properties (`NV_PLANE_DEGAMMA_TF`/`_LUT`/`_MULTIPLIER` + `NV_PLANE_BLEND_CTM`) via `Vendor FP Lite` (matrix-only, ILUT bypassed for FP16) and `Vendor Lite` (PQ VSS TF / 1024-entry 16-bit LUT + multiplier + 3×4 CTM + unit `[0, 1]` head clamp) while keeping `nvidia_drm.color_pipeline=0` and `KWIN_DRM_USE_COLOR_PIPELINE=0`; unlocks `DrmOutput::setPostBlendPipeline()` and `EarlyBufferApply` |
| `ColorPipeline::addMatrix()` (`0006`) | Trailing linear normalization (`1 / maxLuminance`) did not commute past a preceding `ColorClamp`, trapping `ColorClamp` between two matrices on FP16 and high-nit PQ HDR surfaces | Commutes positive uniform affine transforms past `ColorClamp` (`clamp(x, a, b)*s + t == clamp(x*s + t, a*s + t, b*s + t)`), fusing adjacent matrices and leaving a single terminal `[0, 1]` clamp |
| Primary-plane color transition guard (`0008`) | `DrmPipeline` tracked only `m_presentedCrtcColorPipeline` for tearing demotion | Also tracks `m_presentedPrimaryColorPipeline` (`isPrimaryColorChanged()`), demoting only the single entry/exit transition frame to synchronous while keeping all steady-state direct-scanout frames on fast-path async tearing / VRR with cached `DrmBlob` IDs |

## Revision 42 — Direct-Scanout-First Compositor Engine

| Area | Previous behaviour (rev 41) | Revision 42 behaviour |
| --- | --- | --- |
| Full ICtCp tone-mapping offload (`0006`) | Only `Vendor FP Lite` / `Vendor Lite` were exposed; HDR content mastered above panel peak luminance triggered KWin's ICtCp tone mapper and fell back to OpenGL compositing | Adds `Vendor FP Full` and `Vendor Full` using NVIDIA's refcount-safe TMO chain (`NV_PLANE_LMS_CTM` → `CSC0LUT` → `NV_PLANE_LMS_TO_ITP_CTM` [R↔G swap] → `NV_PLANE_TMO_LUT` → `NV_PLANE_ITP_TO_LMS_CTM` [R↔G swap] → `CSC1LUT` → `NV_PLANE_BLEND_CTM`), with atomic `NvidiaVendorTmoBypassOp` cleanup on transitions back to SDR/desktop |
| `PreferAccuracy` & MHC2 ICC offload (`0006`) | Both `PreferAccuracy` and MHC2 ICC profiles forced a composited shadow buffer on NVIDIA | Allows exact NVIDIA PQ VSS CRTC offload under `PreferAccuracy` and splits MHC2 ICC into a linear 3×3 plane matrix (`NV_PLANE_BLEND_CTM`) + 1D wire/VCGT CRTC tail on pure direct-scanout frames (`DirectScanoutFirst`) |
| Multi-monitor dedicated hardware overlays & linear offload (`0007`) | Overlays disabled whenever >1 monitor was active (`recommendsOverlayUse() == false`), and linear post-blend offload disabled whenever any composited layer existed | Attaches exclusively-bound per-CRTC hardware `Overlay` planes (`possibleCrtcs() == (1u << pipeIndex)`), enables `recommendsOverlayUse()`, keeps linear post-blend offload active with `AB4H` FP16 linear overlays/underlays, and normalizes opaque fullscreen windows (`AR24`/`AB30`/`AB4H` missing `opaque_region`, `<20 FPS` screens) |
| Per-output effects, fractional `sourceRect`, & dmabuf scanout hints (`0007`) | Effects blocked direct scanout globally across all monitors; sub-0.01 px fractional scaling noise triggered `FractionalSourceRect`; dmabuf scanout tranches were reactive only | Adds `blocksDirectScanoutOnOutput(const LogicalOutput *)` across `ScreenTransform`/`DimInactive`/`ScreenEdge`/`ShakeCursor`/`StartupFeedback`, tolerates sub-0.01 px fractional `sourceRect` rounding noise (still rejecting genuine subpixel offsets), and sends proactive sticky `dmabufFeedbackV1` scanout tranches for active fullscreen windows |
| Zero-overhead direct-scanout bypass & `testPresent()` cache (`0007`/`0008`) | Every direct-scanout frame bound the GL context, ran scene prep, computed `ColorPipeline::create()` 3 times, re-allocated `linearBlend` (forcing a redundant `TEST_ONLY` in `setPostBlendPipeline()`), and executed synchronous `DRM_MODE_ATOMIC_TEST_ONLY` in `DrmPipeline::testPresent()` | Skips `makeOpenGLContextCurrent()` and `createStackingOrder()`/`preparePaintSimpleScreen()` on pure direct-scanout frames (lazy `ensurePhase2Prepared()`), caches `(baseBlend -> linearBlend, postBlend)` and per-layer `ColorPipeline` (0 `ColorPipeline::create()` calls/frame), and caches validated `DrmPipeline::testPresent()` state on FB-only dmabuf swapchain flips with immediate auto-invalidation on state, geometry, format/modifier/size/stride, color, `modesetEpoch`, or `failedCommitEpoch` changes |

## Verification Status

- C++ tests (`check()`): `TestColorspaces` (3/3), `DrmTest` (12/12 in `check()`, 30/30 full binary), and `DrmSafetyMarginTest` (9/9) pass.
- Python & provenance suite (`./bin/kwin-latencyctl test`): 111/111 pytest cases pass, README graph checks pass, 78-file patched overlay matches byte-for-byte, and `libKScreenLocker.so.6` linkage is verified.
- Live boot verification (revision 42): installed and booted on kernel `7.3.8-1-cachyos` with NVIDIA open `620.85.02` (RTX 4090, DP-2 4K@240 Hz HDR + DP-3 1080p@60 Hz HDR, `KWIN_DRM_USE_COLOR_PIPELINE=0`); live `modetest` + 20-second `nvidia-smi pmon` confirmed 20/20 samples at 0% compositor SM in fullscreen SDR WoW on HDR DP-2 with active `NV_PLANE_DEGAMMA_LUT` + `NV_PLANE_DEGAMMA_MULTIPLIER` + `NV_PLANE_BLEND_CTM`, `NV_CRTC_REGAMMA_TF=PQ`, VRR enabled, hardware cursor & multi-monitor overlays active, and zero KWin/DRM journal errors.
- Physical input-to-photon latency has not yet been measured with external hardware; see [SCHEDULING_MODEL_AND_CLAIMS.md](SCHEDULING_MODEL_AND_CLAIMS.md) and [INPUT_TO_PHOTON_MEASUREMENT_PLAN.md](INPUT_TO_PHOTON_MEASUREMENT_PLAN.md).
