<div align="center">

# Linux Interactive Latency

**An experimental KWin build that wakes the compositor later and more precisely,
so a frame carries fresher input.**

![Status: experimental](https://img.shields.io/badge/status-experimental-c98200)
![KWin package: 6.8.4-1.1](https://img.shields.io/badge/KWin_package-6.8.4--1.1-0969da)
![Experiment revision: 44](https://img.shields.io/badge/experiment_revision-44-8250df)
![Tests: passing](https://img.shields.io/badge/tests-passing-1f883d)
![Platform: Arch Linux](https://img.shields.io/badge/platform-Arch_Linux-1793d1)

</div>

> [!WARNING]
> This replaces a core desktop component. Do not install it without a rollback
> path you have tested. `install.sh` refuses to run unless a signed stock `kwin`
> package is already in your pacman cache, because a compositor that will not
> start is exactly when you cannot download one.
>
> Live kernel `dma_fence` tracing is prohibited here. It caused a kernel
> NULL-pointer fault on `7.1.4-1-cachyos`. See the
> [incident report](docs/INCIDENT_2026-07-23_DMA_FENCE_TRACE_KERNEL_OOPS.md).

## What this is

Stock KWin 6.8.4 arms an absolute timerfd deadline, but still adds a fixed
1 ms scheduler allowance to its predicted render and DRM safety time. This
project replaces that allowance with a reserve learned per output and per
presentation path, so the compositor stops overshooting and can be scheduled
later.

The current release is revision 44 on KWin 6.8.4 (`6.8.4-1.1` on CachyOS,
`6.8.4-1` on vanilla Arch — `install.sh` and `kwin-latencyctl build` match the
configured repository `pkgrel` automatically). It builds with zero compiler
warnings in patched files and all patched-path C++ and Python tests pass.

It is a research package, not a general KWin performance preset.

## What is proven, and what is not

Being blunt about this matters more than the badges.

| Claim | Status |
| --- | --- |
| The stock delay carries a fixed 1 ms allowance | Shown, from KWin 6.8.4 source |
| Precise wake delivery and per-output timing distributions | Measured, by instrumented capture |
| Controller behaviour on a captured wake distribution | Shown, by offline replay |
| Zero-copy SDR/HDR direct scanout with NVIDIA vendor plane offload (`NV_PLANE_*`), steady-state FB-only delta commits (`0010`), and async cursor `TEST_ONLY` cache (`0011`) | Verified: live SDR-on-HDR / HDR direct scanout on `7.3.8-1-cachyos` / NVIDIA `620.85.02` + `17/17` mock-DRM C++ tests, `3/3` colorspace, `9/9` safety-margin, and `111/111` Python tests passing |
| **A measured input-to-photon improvement** | **Not shown.** No physical measurement exists yet |

The charts, the replay numbers, and the full claim table live in
[docs/SCHEDULING_MODEL_AND_CLAIMS.md](docs/SCHEDULING_MODEL_AND_CLAIMS.md). The
plan to close the measurement gap is in
[docs/INPUT_TO_PHOTON_MEASUREMENT_PLAN.md](docs/INPUT_TO_PHOTON_MEASUREMENT_PLAN.md).

## Quick start

The full tester path -- install, verify, activate globally or per game, run a
fair comparison, report, recover -- is in [TESTING.md](TESTING.md).

A read-only look at the machine first. It changes no system state.

```bash
./bin/kwin-latencyctl status
```

Build and install. The guided script runs the preflight safety checks, the
build, and the install in one pass, and `makepkg` installs the build
dependencies that are missing. A Wayland compositor cannot be replaced in
place, so a reboot or a full logout follows.

```bash
./install.sh
```

The package itself is kernel-independent. `install.sh` writes the approved
kernel release to root-owned `/etc/kwin-latency/allowed-kernel` (defaulting to
the running kernel; pass `--kernel <release>` to stage another installed
kernel). After a future kernel update, approve the new kernel once without
rebuilding KWin:

```bash
./bin/kwin-latencyctl regate
```

Confirm after the restart.

```bash
./bin/kwin-latencyctl status
```

Since revision 32 the policy is **on by default**: the install runs every
behaviour, as long as the running kernel matches `/etc/kwin-latency/allowed-kernel`.
If something misbehaves, turn it off per game (next section) or session-wide.
Both apply live, with no logout.

```bash
./bin/kwin-latencyctl disable   # back to stock policy, persists across reboots
./bin/kwin-latencyctl enable    # back on, also live
```

## Per-game toggling from Steam

The package installs `kwin-latency-game` into `/usr/bin`. In Steam, set a
game's launch options to:

```text
kwin-latency-game --off -- %command%
```

The wrapper turns the low-latency policy off when the game starts and restores
the exact previous state when it exits, including on a crash or a kill. It
writes the `[LatencyExperiment]` group in `kwinrc` with change notification,
and the compositor picks the change up live through `KConfigWatcher` -- no
restart, no logout.

Without `--off` it turns the policy on for one game after `disable`.

Two limits. SIGKILL cannot be trapped, so a killed wrapper leaves its setting
behind; `./bin/kwin-latencyctl status` shows it, and `enable` or `disable`
sets it. And
Flatpak Steam cannot see `/usr/bin` or the host `kwinrc`, so the wrapper works
from native Steam only. On Flatpak, prefix it with `flatpak-spawn --host`.

From a repo checkout without the installed package, the same wrapper runs as
`./bin/kwin-latencyctl game -- COMMAND`.

The wrapper composes with
[low_latency_layer](https://github.com/Korthos-Software/low_latency_layer),
which paces the game process itself; see
[docs/LOW_LATENCY_LAYER_COMPARISON](docs/LOW_LATENCY_LAYER_COMPARISON_2026-08-10.md).

## If something goes wrong

Three exits, deliberately distinct.

```bash
./bin/kwin-latencyctl disable    # stock policy values, live immediately
./bin/kwin-latencyctl rollback   # restore signed repository KWin (reboot)
```

If the desktop will not start at all, switch to a text console with
`Ctrl+Alt+F3`, log in, and run:

```bash
sudo pacman -U "$(ls -t /var/cache/pacman/pkg/kwin-[0-9]*.pkg.tar.* | grep -v '\.sig$' | head -n 1)"
```

If `pacman-conf CacheDir` names another directory, use that one instead.

Then reboot. The `kwin-[0-9]*` pattern matters: a bare `kwin-*` also matches
`kwin-x11` and every older cached version at once, and pacman then fails on
the conflict -- at the worst possible moment. This is why the preflight insists
on a cached package.

If the pacman cache was cleaned since the install, `install.sh` kept a copy of
the stock package inside the repo:

```bash
sudo pacman -U "$(ls -t ./artifacts/rollback/kwin-[0-9]*.pkg.tar.* | grep -v '\.sig$' | head -n 1)"
```

Run it from the repository root, or prefix the path with wherever you cloned the repo.

## What this project changes

Since revision 35, the patch series is organized into 11 orthogonal subsystem
patches (`patches/0001`–`0011`) applied cleanly (`--fuzz=0`) on top of KWin
6.8.4 (no distribution patches required).
All policy patches (`0003`, `0005`–`0010`, and the cursor test cache in `0011`)
are gated behind patch `0001`'s exact-kernel match and their own
`[LatencyExperiment]` `kwinrc` keys (defaulting on when active, except opt-in
`NvidiaInFenceSubmit`); patch `0002` and the zero-alloc input dispatch
mechanics in `0011` are unconditional hot-path fixes; patch `0004` is
exact-kernel-gated, default-off telemetry controlled by environment variables:

| Patch | Subsystem | Behaviour & `kwinrc` / env controls |
| --- | --- | --- |
| `0001` | Core gate & policy | Exact-kernel fail-closed gate reading root-owned `/etc/kwin-latency/allowed-kernel` (overridable by `KWIN_COMPOSITOR_EXPERIMENT_KERNEL_RELEASE`), plus live `KConfigWatcher` `[LatencyExperiment]` group (`Enabled` and per-feature keys). |
| `0002` | `PreciseTimer` | Unconditionally clamps non-positive deadlines to 1 ns (instead of disarming/aborting) and skips redundant `timerfd_settime`/`read` syscalls when already inactive. |
| `0003` | `RenderLoop` scheduling | Per-output, per-path (VSync, adaptive sync, async, adaptive async) adaptive wake reserve (`min(R/512, 10 us)` floor, `/2` descent, time-normalized windows), per-path adaptive render budget (`min(R/256, 20 us)` floor, `500 ms` cold-wake budget, 4-frame triple-buffer exit, stock `renderJournal` bypass), VRR cadence-aligned unrelated-damage coalescing (16-sample trimmed mean, dynamic stall cutoff, capped VRR cursor delay), phase-free `VsyncSource::armInterval()` for PipeWire/Sunshine screencasts, 16-handle `EglContext` GL timer query pool with non-blocking `GL_QUERY_RESULT_AVAILABLE` checks, duplicate `glFlush()` and `steady_clock::now()` removal (`SchedulerMarginMode` / `KWIN_ADAPTIVE_COMPOSITOR_MARGIN`, `RenderBudgetMode` / `KWIN_ADAPTIVE_RENDER_BUDGET`, `VrrRepaintCoalescing` / `KWIN_VRR_REPAINT_COALESCING`, `SchedulerMarginUs` / `KWIN_COMPOSITOR_SCHEDULING_MARGIN_US`). |
| `0004` | Telemetry & probes | Exact-kernel-gated, default-off bounded capture mode (`KWIN_LATENCY_CAPTURE=1`, or standalone `KWIN_INPUT_LATENCY_TELEMETRY=1`) recording correlated compositor, DRM, cold DRM color-matching, and libinput queue timing in nanoseconds. |
| `0005` | DRM commit allowance | Learns per-output DRM commit allowance (`DrmSafetyMargin`, time-normalized windows, `5 us` guard / `25 us` headroom caps) and outlier-resistant `DrmCommitOverhead` (`250 us` cold start, warms on commit #1, 8-commit emergency shield, 2nd-peak window), with interruptible absolute `CLOCK_MONOTONIC` commit-thread waits (`AdaptiveSafetyMargin` / `KWIN_ADAPTIVE_DRM_SAFETY_MARGIN`). |
| `0006` | NVIDIA output LUT & vendor plane pipeline | Programs NVIDIA's `NV_CRTC_REGAMMA_TF`/`_DIVISOR`/`_LUT` for exact near-black PQ encoding (including under `PreferAccuracy` when `DirectScanoutFirst` is enabled), NVIDIA's refcount-safe vendor plane pipelines (`NV_PLANE_DEGAMMA_TF`/`_LUT`/`_MULTIPLIER`, full ICtCp TMO `NV_PLANE_LMS_CTM` → `CSC0LUT` → `NV_PLANE_LMS_TO_ITP_CTM` [R↔G swap] → `NV_PLANE_TMO_LUT` → `NV_PLANE_ITP_TO_LMS_CTM` [R↔G swap] → `CSC1LUT`, and `NV_PLANE_BLEND_CTM` — Vendor FP Lite, Vendor Lite, Vendor FP Full, and Vendor Full) for zero-copy SDR-on-HDR, FP16-on-HDR, PQ-on-HDR, and >peak-nit tone-mapped HDR direct scanout without `nvidia_drm.color_pipeline=1` / `KWIN_DRM_USE_COLOR_PIPELINE=1`, plus MHC2 ICC split offload (plane 3×3 CTM + CRTC 1D tail without shadow buffer), `ColorClamp` linear-normalization commuting, and mock-DRM/sRGB tests (`NvidiaOutputLut` / `KWIN_NVIDIA_OUTPUT_LUT`). |
| `0007` | Direct-scanout-first multi-plane & bypass lane | Keeps linear post-blend offload, NVIDIA vendor plane offload, and opaque fullscreen direct scanout (including `AR24`/`AB30`/`AB4H` surfaces missing `wl_surface::set_opaque_region` and <20 FPS windows) active alongside visible hardware cursors and composited overlays/underlays; unlocks exclusively-bound per-CRTC hardware `Overlay` planes on multi-monitor setups (`recommendsOverlayUse()=true`, `AB4H` FP16 linear overlays); scopes `blocksDirectScanoutOnOutput()` per output (`ScreenTransform`, `DimInactive`, `ScreenEdge`, `ShakeCursor`, `StartupFeedback`); tolerates sub-0.01 px fractional-scale `sourceRect` rounding noise; sends proactive sticky `dmabufFeedbackV1` scanout tranches; and adds a zero-overhead direct-scanout bypass lane skipping `makeOpenGLContextCurrent()`, `createStackingOrder()` / `preparePaintSimpleScreen()`, and per-frame `ColorPipeline::create()` (`LinearCursorOffload` / `KWIN_LINEAR_CURSOR_OFFLOAD`, `DirectScanoutFirst` / `KWIN_DIRECT_SCANOUT_FIRST`). |
| `0008` | Tearing with other planes & steady-state test cache | Keeps cursor and overlay planes enabled during tearing and decides async presentation per commit, with CRTC and primary-plane color-pipeline change tracking (demoting only transition frames), safety-margin exclusion on demoted commits, and a validated steady-state `DrmPipeline::testPresent()` cache that skips synchronous `DRM_MODE_ATOMIC_TEST_ONLY` ioctls on FB-only dmabuf swapchain flips with automatic invalidation on state, geometry, format/modifier/stride, color, modeset-epoch, or commit-failure changes (`TearingWithOtherPlanes` / `KWIN_TEARING_WITH_OTHER_PLANES`, `DirectScanoutFirst` / `KWIN_DIRECT_SCANOUT_FIRST`). |
| `0009` | Early buffer apply & input dispatch | Applies a lone directly-scanned-out tearing/VRR Wayland surface (explicit sync, including VRR with a visible hardware cursor; non-VRR async still requires no cursor on output) immediately on commit, moves acquire-fence and VRR cursor-delay waits to event-driven `ppoll()` on the DRM commit thread, jumps directly to `earliestReadyTarget()`, scales `pageflipSlop` to `min(500 us, R/16)`, replaces whole-ms `SurfaceInterface` `fallbackTimer` with lazy `PreciseTimer`, skips single-surface `Transaction::apply()` sorting, and splits `LibInput::Connection` mutexes with immediate Wayland client socket flush after input dispatch (`EarlyBufferApply` / `KWIN_EARLY_BUFFER_APPLY`). |
| `0010` | Direct-scanout hot-path & opt-in NVIDIA `IN_FENCE_FD` (rev 43) | Emits minimal 1-object / 1-property (`FB_ID`-only) atomic delta commits on steady-state direct-scanout flips instead of re-sending 30–50 unchanged plane/CRTC properties, adds `ImmediateDispatchScope` to dispatch past-deadline repaints synchronously on batch exit without arming `compositeTimer`, skips sync-fd export on already-signaled acquire fences and shares ref-counted fence fds, and adds an opt-in, default-off `IN_FENCE_FD` submit path for NVIDIA primary planes with automatic rollback on rejection (`DirectScanoutFirst` / `KWIN_DIRECT_SCANOUT_FIRST`, `NvidiaInFenceSubmit` / `KWIN_NVIDIA_IN_FENCE_SUBMIT`). |
| `0011` | Zero-alloc 8 kHz input fast path & cursor test cache (rev 44) | Converts `IdleDetector` to lazy `steady_clock` re-arming (0 timer ops/s during 8 kHz input vs 8,000/s stock), gates `LibInput::Context` debug logging before `vsnprintf`, moves `libinput_dispatch()` ahead of the drain loop, replaces per-batch `std::deque` with pre-reserved re-entrancy-safe `std::vector` queues (with device-checked motion coalescing) and `eventfd` main-thread wakeup (eliminating cross-thread `QMetaCallEvent` allocations), replaces `resourceMap().values()` `QList` allocations in Wayland pointer/relative-pointer/keyboard sends with `equal_range()`, skips stacking-order `update()` and screen-edge checks while pointer-locked, deduplicates `modifiersRelevantForGlobalShortcuts()`, and caches validated steady-state in-bounds hardware cursor moves (`DrmPlane::TypeIndex::Cursor`) in `DrmPipeline::presentAsync()` while keeping `m_validatedPresentState` synchronized for primary `testPresent()` (`DirectScanoutFirst` / `KWIN_DIRECT_SCANOUT_FIRST`). |

Cross-output scheduling and kernel scheduling policy are deliberately unchanged.

### Render & presentation scheduling pipeline (`0002`, `0003`, `0005`–`0010`)

```mermaid
flowchart LR
    R["Repaint request"] --> L["Per-output RenderLoop"]
    L --> V["Foreground-fast / cadence-coalesced VRR policy"]
    V --> P["Per-path adaptive render budget"]
    V --> D["Learned DRM commit allowance"]
    V --> A["Adaptive wake reserve"]
    P --> T["Absolute timerfd or ImmediateDispatchScope (0010)"]
    D --> T
    A --> T
    T --> C["Direct scanout bypass (0007) or GL composite"]
    C --> TC["Validated testPresent cache (0008)"]
    TC --> DC["1-prop FB_ID delta commit (0010) or full atomic commit"]
    DC --> F["Page flip"]
    C -. "raw render span" .-> S["Per-path render state"]
    T -. "wake timing" .-> W["Per-path wake state"]
    S -. "shadow or live" .-> P
    W -. "shadow or live" .-> A
```

### Zero-alloc 8 kHz input & hardware cursor fast path (`0009`, `0011`)

```mermaid
flowchart LR
    EV["evdev 8 kHz HID packets"] --> LI["LibInput RT thread: 1x dispatch() + pre-reserved vector (0011)"]
    LI --> EFD["eventfd wakeup - 0 QMetaCallEvent allocs (0011)"]
    EFD --> MAIN["KWin main thread: O(1) vector swap + device-checked coalesce"]
    MAIN --> IDLE["IdleDetector: steady_clock stamp only, 0 timer ops/s (0011)"]
    MAIN --> LOCK{"Pointer locked? (0011)"}
    LOCK -- "yes" --> WL["Wayland send via resourceMap().equal_range() - 0 QList allocs"]
    LOCK -- "no" --> HIT["Hit-test + ScreenEdge + hardware cursor move"]
    HIT --> CUR["presentAsync: cached in-bounds cursor skips TEST_ONLY (0011)"]
    HIT --> WL
    WL --> FLUSH["Immediate wl_display_flush() (0009)"]
```

## Verification & test findings (revision 44)

All automated suites pass on `kwin 6.8.4-1.1` revision 44 (`PKGBUILD` `check()` + `./bin/kwin-latencyctl test`) with **0 compiler warnings** across all patched files:

| Suite | Result | What it verifies |
| --- | --- | --- |
| `TestColorspaces` | `3 / 3 PASS` | Exact sRGB linear-segment roundtrip (`0006`) |
| `DrmTest` (`testMockDrm`) | `17 / 17 PASS` | `testNvidiaOutputLutReplacesGammaLut`, `testNvidiaOutputLutEncodesPq`, `testNvidiaVendorPlaneColorPipeline`, `testNvidiaVendorPlaneTmoPipeline`, `testMultiMonitorDedicatedOverlayAssignment`, `testSteadyStatePresentCacheAndSourceRectEpsilon`, `testSteadyStateDeltaCommit` (1-object / 1-property `FB_ID` delta commit), `testAsyncCursorMoveSkipsRedundantAtomicTest` (0 `TEST_ONLY` ioctls on in-bounds cursor moves + cache sync for primary `testPresent()`, fail-closed on off-screen/FB/epoch/policy changes), `testExplicitSignaledAcquireFenceSkipsExport`, `testNvidiaInFenceCommitAndFallback`, `testImmediateBatchRenderLoopDispatch`, `testQueuedMergeTearing`, `testUnsignaledReadFenceHoldsCommit`, `testReadFenceWaitNeedsAtomic` (atomic & legacy) |
| `DrmSafetyMarginTest` | `9 / 9 PASS` | Window descent, miss floor locking, transient recovery, low-refresh scaling, outlier-resistant `DrmCommitOverhead` (`0005`) |
| `libKScreenLocker` link check | `PASS` | `objdump -p libkwin.so.6` verifies lock screen linkage (`Meta+L` safe) |
| `./bin/kwin-latencyctl test` | `111 / 111 PASS` | Adaptive margin & render budget models, capture/input analyzers, lifecycle/packaging tests, README graphs, pristine `kwin-6.8.4.tar.xz` SHA-256 + byte-for-byte match of all 94 `reference/patched-overlay/` files, and compiled package checksum + feature markers |

## One reviewed policy, on by default

No preset matrix and no tuning menu. Since revision 32 the reviewed policy is
compiled into the package and **on by default**; revisions 22 to 31 shipped it
off. Turning it off and on, per game or per session, applies live through
`kwinrc`.

| Component | State while on | State while off |
| --- | --- | --- |
| Absolute timerfd wakeup | On (stock in KWin 6.8) | On (stock in KWin 6.8) |
| Per-output, per-path wake reserve | Adaptive | Stock fixed 1 ms allowance |
| Adaptive per-path render budget | Adaptive | Stock prediction |
| VRR unrelated-damage fallback | Cadence aligned; foreground damage stays immediate | Stock 30 Hz fallback |
| DRM commit allowance | Learned from page-flip outcomes, stock as the ceiling | Stock vblank time plus 1 ms |
| NVIDIA output LUT & plane offload | Uses `NV_CRTC_REGAMMA_*` for PQ encoding (including `PreferAccuracy` under `DirectScanoutFirst`), `NV_PLANE_DEGAMMA_*` / full ICtCp TMO / `NV_PLANE_BLEND_CTM` for SDR/FP16/PQ/tone-mapped-HDR direct scanout without `nvidia_drm.color_pipeline=1`, and MHC2 ICC split offload | Startup off / kernel mismatch: stock `GAMMA_LUT` and no vendor plane offload; live toggle off: uniform `NV_CRTC_REGAMMA_LUT` and vendor plane props bypassed |
| Direct-scanout-first multi-plane, bypass & delta commits (`0007`, `0008`, `0010`, `0011`) | Keeps linear post-blend offload active with cursors and FP16 linear overlays/underlays, attaches dedicated per-CRTC overlays on multi-monitor setups, scopes effect direct-scanout blocks per output, normalizes opaque fullscreen windows, sends proactive sticky dmabuf scanout tranches, caches per-layer color pipelines, steady-state `testPresent()`, and in-bounds async cursor `TEST_ONLY` checks, emits 1-object / 1-property `FB_ID`-only delta commits on steady-state flips, dispatches past-deadline batch repaints synchronously, and skips GL context bind + scene prep on pure direct-scanout frames (`DirectScanoutFirst` / `KWIN_DIRECT_SCANOUT_FIRST`) | Stock gamma 2.2 fallback, single-monitor overlays only, global effect scanout blocks, per-frame `TEST_ONLY` and full-property commits, GL/scene prep |
| Opt-in NVIDIA `IN_FENCE_FD` submit (`0010`) | Off by default (`NvidiaInFenceSubmit=false`); when enabled, hands unsignaled primary-plane fences to `nvidia-drm` `IN_FENCE_FD` with automatic fallback on rejection (cursor planes excluded) | Stock commit-thread `ppoll()` acquire-fence wait |
| Tearing while another plane updates | Decided per commit; frames that touch only the game's plane tear | Stock: no tearing while the cursor plane is in use |
| Early buffer apply | A lone directly-scanned-out tearing/VRR surface (explicit sync; VRR works with visible cursor) is applied on commit; DRM commit thread waits via event-driven `ppoll()`, with `PreciseTimer` fallback and refresh-scaled `pageflipSlop` | Stock: transaction waits on the main thread until the acquire fence signals before applying |
| DRM plane colour pipelines | Off unless `KWIN_DRM_USE_COLOR_PIPELINE=1` (stock switch) | Off unless `KWIN_DRM_USE_COLOR_PIPELINE=1` |
| Bounded compositor, DRM, and input capture | Disabled unless staged with `--capture` | Disabled |

The wake controller uses bounded integer work with no allocation, lock, sorting,
or file I/O. Its state is independent per output and per presentation path, and
resets after a refresh change.

## Safety model

Two conditions must both hold before any policy value changes:

1. The kernel release in root-owned `/etc/kwin-latency/allowed-kernel` must
   exactly equal `uname -r` when KWin starts (`KWIN_COMPOSITOR_EXPERIMENT_KERNEL_RELEASE`
   overrides it). Missing, symlinked, or non-root/group-writable gate files fail
   closed.
2. The policy must be on: `Enabled` in the `[LatencyExperiment]` group of
   `kwinrc`, which defaults to the boot-time `KWIN_LATENCY_EXPERIMENT`, itself
   on unless set to `0` (or another non-`1` integer).

A kernel mismatch uses stock KWin 6.8.4 behaviour for every policy row of the
table above, and no experiment telemetry (patch `0002`'s `PreciseTimer`
clamping and idle syscall skip remain active unconditionally). `Enabled=false`
keeps the stock policy values (with `NvidiaOutputLut` CRTC attachment chosen at
startup).

That makes a differently versioned LTS or recovery kernel a fail-closed path. It
does not replace the need to preserve a known-good KWin package.

## Supported scope

Targets the official KWin 6.8.4 release tarball on an Arch-based Plasma system.
Do not install it over a different KWin release; port and rebuild the patches
instead, because internal render-loop APIs change.

Building and installing requires `makepkg` with the `base-devel` group and
`pacman-contrib` (for `checkupdates`). The PKGBUILD declares the KWin build
dependencies, and `makepkg` installs the missing ones. The `test` command and
the analyzers also need Python 3, `python-pytest`, `python-pytest-xdist`, and
`curl`.

The package uses the same pacman-visible version as its repository base, so future
repository KWin updates remain eligible. See
[docs/PACKAGE_VERSIONING.md](docs/PACKAGE_VERSIONING.md).

## Capture and telemetry

To test the package and bounded telemetry after one restart, stage both
together:

```bash
./bin/kwin-latencyctl install --capture
```

Then reproduce a stable scene and collect a window:

```bash
./bin/kwin-latencyctl trace repeatable-game-scene
./bin/kwin-latencyctl capture-off
```

The trace directory holds raw KWin CSVs, GPU and PipeWire windows, scheduler and
IRQ deltas, plus `summary.md` and `summary.json`. See
[docs/BOUNDED_CAPTURE_MODE.md](docs/BOUNDED_CAPTURE_MODE.md).

`snapshot` collects read-only package, kernel, display, GPU, input, USB, IRQ,
scheduler, PipeWire, and DRM evidence under `artifacts/results/` without
enabling any hot-path telemetry.

`enable` and `esports` write both the live `kwinrc` switch and an
`environment.d` profile of boot-time defaults. `esports` additionally pins the
adaptive render budget to its active mode:

```bash
./bin/kwin-latencyctl enable
./bin/kwin-latencyctl esports
```

## Build and verify

```bash
./bin/kwin-latencyctl test
```

`test` needs the package `build` or `install.sh` produced, so it fails on a
fresh clone. It changes no system state. It runs the controller and analyzer tests,
checks the generated graphs, verifies the official archive SHA-256, reapplies
the patch series from the PKGBUILD source list, byte-compares the patched
overlay (every file the series touches), and
validates the newest local package against its pinned checksum and its compiled
feature markers.

The pristine upstream tree is **not** committed. Verification extracts it from
the hash-checked release archive, so a fresh clone verifies without it. To keep
a local copy for browsing:

```bash
mkdir -p reference/upstream
bsdtar -xf artifacts/sources/kwin-6.8.4.tar.xz -C reference/upstream/
```

## Source provenance

The series applies with no fuzz directly to the KWin 6.8.4 release tarball
(Arch `6.8.4-1` and CachyOS `6.8.4-1.1` carry no distribution patches):

- Upstream `6.8.4` includes Arch `6.8.3-3`'s two input fixes (`19404161`,
  `47f03822`) and `4881e5cd` (`compositor: pass sync fd to importScanoutBuffer`),
  which simplified patch `0009` by supplying the `importScanoutBuffer` sync-fd
  plumbing upstream.
- Upstream `6.8.4` also includes `d645dc2d` (skipping `IN_FENCE_FD` on NVIDIA),
  which is compatible with patch `0009` because the DRM commit thread waits on
  `DrmFramebuffer::syncFd()` via `ppoll()` before submitting to KMS.

The crash fix
[`c9d72079`](https://invent.kde.org/plasma/kwin/-/commit/c9d720793bbcef9483ab290673032d39441c0e6f)
that 6.8.2-2 carried is part of 6.8.3, and so is the inverse sRGB fix that
earlier patch `0014` carried (now consolidated into patch `0006`, which keeps
the unit test).

The two upstream commits that earlier revisions backported are part of KWin
6.8:

- [`797d0820`](https://invent.kde.org/plasma/kwin/-/commit/797d0820e692de0907cbd00872abd8b3c016ce69): add `PreciseTimer`.
- [`cd46f9c9`](https://invent.kde.org/plasma/kwin/-/commit/cd46f9c9c34910a95b5ba8c83d8daffc248f4bb4): use it for compositor wakeups.

[`reference/patched-overlay/`](reference/patched-overlay/) holds every changed or
added source file, and [`reference/README.md`](reference/README.md) records the
archive hash, the file boundary, and the comparison commands.

## Repository layout

```text
.
|-- bin/          Lifecycle command and the per-game Steam wrapper
|-- patches/      Patch series in PKGBUILD order
|-- models/       Executable timing reference models
|-- tools/        Offline analyzers and bounded probes
|-- scripts/      Provenance and graph verification
|-- tests/        Deterministic policy and lifecycle tests
|-- packaging/    Pacman hooks the package installs
|-- reference/    Patched overlay; pristine trees are re-vendored locally
|-- docs/         Design, audit, graph data, and SVGs
|-- bench/        Observer-cost microbenchmark
|-- artifacts/    Ignored packages, sources, and test snapshots
|-- Makefile      Short aliases for lifecycle commands
`-- PKGBUILD      Arch package recipe
```

## Documentation

**Start here**

| Document | Covers |
| --- | --- |
| [SCHEDULING_MODEL_AND_CLAIMS](docs/SCHEDULING_MODEL_AND_CLAIMS.md) | The model, the charts, and what the evidence does not support |
| [INPUT_TO_PHOTON_MEASUREMENT_PLAN](docs/INPUT_TO_PHOTON_MEASUREMENT_PLAN.md) | The missing whole-chain number and how to get it |
| [TESTER_OPT_IN_DESIGN](docs/TESTER_OPT_IN_DESIGN_2026-08-10.md) | Making this opt-in and hard to get stuck in |
| [BOUNDED_CAPTURE_MODE](docs/BOUNDED_CAPTURE_MODE.md) | The single capture toggle, schema, and cost boundaries |
| [PACKAGE_VERSIONING](docs/PACKAGE_VERSIONING.md) | Pacman-safe version ordering and upgrade policy |

**Design and audits**

| Document | Covers |
| --- | --- |
| [REV38_39_MAGIC_NUMBER_AUDIT](docs/REV38_39_MAGIC_NUMBER_AUDIT.md) | Static timing constants replaced in revisions 38–39 across `RenderLoop`, DRM, screencast, GL, and Wayland |
| [CAKE_COMPOSITOR_DESIGN](docs/CAKE_COMPOSITOR_DESIGN_2026-07-15.md) | Controller design and acceptance gates |
| [ADAPTIVE_RENDER_BUDGET](docs/ADAPTIVE_RENDER_BUDGET.md) | Timing formulas, state machine, fallback boundary |
| [ULTRA_LOW_LATENCY_STACK_V3_9](docs/ULTRA_LOW_LATENCY_STACK_V3_9.md) | Original rev 3.9 cadence-coalescing and multi-output design note |
| [WAYLAND_FRAME_PIPELINE](docs/WAYLAND_FRAME_PIPELINE.md) | Historical KWin 6.7.3 / NVIDIA 610.43.03 end-to-end pipeline audit |
| [COMPOSITOR_LATENCY_RESEARCH](docs/COMPOSITOR_LATENCY_RESEARCH_2026-08-08.md) | Cross-compositor survey, the Windows gap, ranked levers |
| [FRAME_PACING_CRITIQUE_AND_DESIGN](docs/FRAME_PACING_CRITIQUE_AND_DESIGN_2026-08-10.md) | Reflex-style pacing critiqued, and a deadline-hint design |
| [LOW_LATENCY_LAYER_COMPARISON](docs/LOW_LATENCY_LAYER_COMPARISON_2026-08-10.md) | How this compares to the Vulkan layer, and per-game toggling |
| [VRR_TIMING_AUDIT](docs/VRR_TIMING_AUDIT_2026-07-15.md) | Broader render, VRR, DRM, and input audit |

**Colour pipeline and NVIDIA**

| Document | Covers |
| --- | --- |
| [KWIN_NVIDIA_REFERENCE_MAP](docs/KWIN_NVIDIA_REFERENCE_MAP.md) | Colour, frame timing, and 8 kHz input diagrams for KWin 6.8.4 revision 44 and NVIDIA 620.73.04 / 620.85.02 |
| [HDR_SDR_COLOR_PIPELINE_AUDIT](docs/HDR_SDR_COLOR_PIPELINE_AUDIT.md) | Historical KWin 6.7.3 / NVIDIA 610.43.03 HDR/SDR math audit and inverse-sRGB defect |
| [NVIDIA_FENCE_AND_COMMIT_QUEUE](docs/NVIDIA_FENCE_AND_COMMIT_QUEUE.md) | Historical KWin 6.7.3 / NVIDIA 610.43.03 explicit-fence and commit-queue audit |
| [NVIDIA_SDR_HDR_DIRECT_SCANOUT_UPSTREAM_REPORT](docs/NVIDIA_SDR_HDR_DIRECT_SCANOUT_UPSTREAM_REPORT_2026-07-22.md) | Reproduction, matcher failure, upstream relationship |

**Input, observation, incidents**

| Document | Covers |
| --- | --- |
| [INPUT_LATENCY_TELEMETRY](docs/INPUT_LATENCY_TELEMETRY.md) | Input probe design, capture protocol, redesign gate |
| [EVDEV_INPUT_LATENCY_PROBE](docs/EVDEV_INPUT_LATENCY_PROBE.md) | Gated evdev reader probe and interpretation boundaries |
| [OBSERVER_COST](docs/OBSERVER_COST_2026-07-17.md) | Hot-path audit and nanosecond benchmark |
| [INCIDENT_DMA_FENCE_TRACE_KERNEL_OOPS](docs/INCIDENT_2026-07-23_DMA_FENCE_TRACE_KERNEL_OOPS.md) | Kernel fault, separation from the KWin crash, trace-safety controls |

**Research, reviews, and historical protocols**

Dated records. They describe the state of the tree on that date and are not
updated afterwards.

| Document | Covers |
| --- | --- |
| [WHOLE_SYSTEM_LATENCY_RESEARCH](docs/WHOLE_SYSTEM_LATENCY_RESEARCH_2026-08-23.md) | Ranked latency levers across games, browsers, and the OS |
| [END_TO_END_INTERACTIVE_PIPELINE](docs/END_TO_END_INTERACTIVE_PIPELINE.md) | Early whole-pipeline latency and efficiency policy |
| [HARDENING_FLAG_COST](docs/HARDENING_FLAG_COST_2026-08-07.md) | Runtime cost of the Arch hardening compiler flags |
| [GOXLR_AUDIO_EFFICIENCY](docs/GOXLR_AUDIO_EFFICIENCY.md) | Unrelated audio-capture candidate; now in [audio/goxlr-utility](../../../audio/goxlr-utility/v1.2.4/) |

## Reporting a result

Use the collection's [test-result form](../../../.github/ISSUE_TEMPLATE/test-result.yml)
for a result, or its [bug-report form](../../../.github/ISSUE_TEMPLATE/bug-report.yml) for a build, install, or
rollback failure. A null result is data; report "no perceived difference" as
readily as an improvement, and run the same scene under `disable` as a control.

> [!CAUTION]
> `snapshot` and `trace` collect USB device lists, monitor EDID data, and
> package state. Those can carry device serial numbers and your hostname. Read
> the files and remove what you do not want public before you attach them.

A useful report includes:

- exact KWin package, kernel, GPU, and driver versions;
- monitor models, topology, modes, and refresh rates;
- VRR/tearing policy and whether direct scanout was active;
- game, scene, renderer, frame cap, and duration;
- whether the reviewed policy or stock behaviour was active;
- the snapshot directory and any external measurement output;
- relevant KWin, DRM, and GPU error logs;
- external latency methodology, if latency claims are made.

Do not submit learned-margin values without the presentation-tail and stability
data needed to interpret them.

## Contributing

[CONTRIBUTING.md](../../../CONTRIBUTING.md) covers the collection's patch-series
workflow and validation. The bundled installer retains its lock-screen, source
checksum and offline-recovery checks.

## Licensing

Original collection documentation and helpers use [GPL-2.0-only](../../../LICENSE).
The included KWin patches and `reference/patched-overlay/` retain their
upstream per-file SPDX terms; the [upstream license texts](LICENSES/) are included.
See the collection's [licensing notice](../../../LICENSING.md).
