# Standalone KWin bundle

Imported from the author's committed KWin experiment revision 24, source
revision `9ab1ecc9e540a559a0dee8581836ad30de88ea80`, on 2026-10-08, and synced
to revision 25 (`dea7b6d4b0d461caa635a622501beb5af32a8341`) on 2026-10-09:
`--kernel REL` for the baked gate and a `check()` that avoids the live DRM node.
Synced to revision 26 (`a2e77692460ded2ac03cf2840b541557d81093fc`) on
2026-11-02: the port to KWin 6.8.2, with this directory moved from
`v6.7.5/` to `v6.8.2/`. Synced to revision 27
(`075ac9dfdb390d2f78625e8252724d5da36afc03`) on 2026-11-02: 0023 skips
the timerfd syscalls on an inactive PreciseTimer, and 0024 starts the wake
margin at the stock 1 ms allowance. Synced to revision 28
(`a8448940c8472ea651fe47b441c895cb4b399949`) on 2026-11-02: 0025 moves
the kernel gate and the runtime policy into one module, and 0026 learns
the DRM commit allowance from page-flip outcomes. Moved to the 6.8.2-2.1
base (`583da7132fe2d1ec067beb783d48d6c03af81108`) on 2026-11-03: the package
applies the upstream crash fix c9d72079 first, as Arch and CachyOS do. Synced
`install.sh` (`eb59a228d2b1d015d57b861b636416049d815f6c`) on 2026-11-07:
`--kernel REL` now reaches the install step, which writes the profile for
REL instead of removing it. Synced to revision 29
(`ea2e8d0a3ec13b7a1ac24c6d235c339aa70c1f8d`) on 2026-11-09: 0027 programs the
NVIDIA head output LUT so the head does the exact PQ encode, and 0028
prefers a plane colour pipeline that needs no compensation, so NVIDIA Lite
is chosen ahead of Full. Synced to revision 31
(`e7164b5f5fb901b198e21a58cd282c814fcb8a5c`) on 2026-11-24, on the
6.8.3-2.1 base, with this directory moved from `v6.8.2/` to `v6.8.3/`.
Revision 30 keeps the linear blend while the hardware cursor is visible
(0029) and drops 0016, 0021 and 0028, whose match through NVIDIA's mandatory
PQ stages ran RGB through the single channel tone-map LUT. Revision 31 applies
the upstream input fixes 1940416 and 47f0382 first, as Arch and CachyOS do,
and 0030 keeps the cursor plane enabled while a window tears. Synced to
revision 32 (`689199fe4ea6c623bc80b5fdbc08327772cd8487`) on 2026-11-24:
0031 turns the policy on by default, `kwin-latencyctl disable` writes
`Enabled=false`, and install, rollback and remove clear the overrides.
Moved to the Arch 6.8.3-3 base
(`494eaaf849cba3cc927ac211ccac71559104c7ef`) on 2026-11-25: a Qt 6.12.1
rebuild with no source change, so only pkgrel moves. Synced to revision 33
(`78451a6ea63766036bcdcff873a6850abf0ec731`) on 2026-11-25: 0032
applies a directly scanned out buffer before its acquire fence signals and
lets the DRM commit thread wait for the fence, and the DRM capture gains
`buffer_ready_ns`. Resynced at `6afdf4699c9b7868139f58fa5217862ac45563e2`
on 2026-11-26: 0032 gains the testMockDrm cases
testUnsignaledReadFenceHoldsCommit and testReadFenceWaitNeedsAtomic, which
`check()` runs; the built package is unchanged. Moved to the CachyOS
6.8.3-3.1 base (`8ac49df8de29a6f9610305498128e2dbce99d6fa`) on 2026-11-27:
CachyOS's x86-64-v4 rebuild of Arch's 6.8.3-3, with the same file list,
dependencies and exported KWin symbols, so only pkgrel moves. Synced to
revision 34 (`19ebad84eb99b721699c3c5228ebdc24dcc25a8b`) on 2026-11-28: the
patches up to 0032 are unchanged. The pacman hook and `kwin-latencyctl` read the baked
kernel release for every kernel naming, `install.sh` compares the package
version with the repository before it builds and picks the rollback package
by version, `trace` samples every GPU, and the tests moved to pytest. The
superseded reviews, test protocols, replay tools and colour harness are
removed. Resynced at
`b15de390833d16145c90fd68f1922401757a02bd` on 2026-11-28: four tests
that another test already covered are removed; nothing a tester builds or
runs changed. Resynced at
`45f9087e77176ef4216ed2a14d75b501afcbd040` on 2026-11-28: patch 0033
names the numbers the series repeated and shares its duplicated code, with
no behaviour change, and `check()` also runs testDrmSafetyMargin.
The files required to build, verify, install, activate, compare, capture and
recover are included in this directory. The development repository is not a
tester dependency.

The public base is KWin 6.8.4, archive SHA-256
`f5aab060c861f0961b747585da631d7bd781052d5096335af2afbec535daad2b`.
The package recipe downloads that public release and distribution dependencies
(no distribution patches are required on 6.8.4); all patches and package helper
scripts are supplied locally.

Standalone adaptations:

- The patches are byte-identical to the development repository's; every one
  applies with no fuzz to the 6.8.4 tarball. The package recipe and the
  source-reference verification forbid fuzzy matching. `patches/base.sha256`
  records the pristine touched files, which `patches/base.json` lists.
- `PKGBUILD` supports both CachyOS (`6.8.4-1.1` in `cachyos-extra-znver4`) and
  vanilla Arch (`6.8.4-1` in `extra`) via `KWIN_LATENCY_PKGREL` (which
  `install.sh` derives automatically from the installed `kwin` package).
  `install.sh` still enforces exact version equality with the repository
  package at install time; future upstream or distribution updates need a
  recipe update before testing.
- Source-only verification without a built package runs
  `bash scripts/verify_reference_sources.sh` (9-patch series and 78-file
  overlay against the hash-pinned public archive), `./scripts/test-full -q`
  (Python tests, requiring `python-pytest` and `python-pytest-xdist`, cache
  disabled), and `python3 scripts/generate_readme_graphs.py --check`.
  `bin/kwin-latencyctl test` additionally requires a locally built candidate
  package.
- Local package hashes start empty and are recorded by `install.sh` after a
  build. No author's binary packages, source archives or machine captures are
  included.
- The observer microbenchmark's source is included; its helper writes only
  to the ignored `artifacts/build/` folder.
- `docs/KWIN_NVIDIA_REFERENCE_MAP.md` omits local filesystem paths. The
  hardware dumps it cites under `docs/data/nvidia-620.73.04/` are machine
  captures and are not included, nor is the maintainer's
  `docs/REVISION_PROCEDURE.md`.

The copied dated research documents describe their original observations and
may cover older bases. The current build base and experiment revision are
specified by `PKGBUILD` and `artifacts/RELEASE`. Revision 42 was compiled in
full against KWin 6.8.4, its patched C++ Qt and Python tests pass, and it has
been installed, booted, and live-verified (zero-copy SDR-on-HDR direct scanout
with VRR and hardware cursor/overlays active) on `7.3.8-1-cachyos` / NVIDIA
`620.85.02`.

Synced to revision 35 (`81fcbbadd373dd0006041778800dda4d810344de`) on 2026-12-03 via `sync_mirror.py`: consolidated the 27-patch stack into 9 orthogonal subsystem patches (0001-0009), replaced the compiled-in kernel gate with root-owned `/etc/kwin-latency/allowed-kernel` and `kwin-latencyctl regate`, gated `NvidiaOutputLut` and `LinearCursorOffload` behind `LatencyExperiment`, added dynamic Arch/CachyOS `KWIN_LATENCY_PKGREL` support and `artifacts/LOCAL_RELEASE`, synced `artifacts/RELEASE` to rev 35, and fixed DRM/RenderLoop edge cases.

Synced to revision 35 (`62aad9f118158803f35d5fff773e19e1fc3685a0`) on 2026-12-03: 2nd-pass documentation audit refresh across README, TESTING, reference map, and living docs for revision 35.

Synced to revision 36 (`987ae09e5b8d4039e1edc5baa2672272b62d57b1`) on 2026-12-06: Rebase KWin series onto 6.8.4 (Arch 6.8.4-1 / CachyOS 6.8.4-1.1), dropping merged 6.8.3-3 input patches and simplifying 0009 onto upstream 4881e5cd.

Synced to revision 37 (`5b98cc42270fc98691933407081d868622289b0a`) on 2026-12-06: Pareto-harden revision 37: cap 0003 margin/bootstrap at stock, faster render-budget decay, overdue VRR stock fallback, 0005 clean-window ratchet relaxation, 0007 identity color short-circuit, 0008 stationary-cursor single TEST_ONLY cache, and 0009 signaled-fence fast path.

Synced to revision 38 (`b006ced`) on 2026-12-06: Eliminate remaining KWin timing magic numbers: event-driven `ppoll()` VRR cursor delay (`0009`), outlier-resistant `DrmCommitOverhead` and interruptible `CLOCK_MONOTONIC` waits (`0005`), wall-clock `500 ms` cold-wake budget, 4-frame triple-buffering exit, 16-sample trimmed-mean frame estimation, capped VRR cursor delay, overdue VRR defer by one measured cadence, time-normalized windows, and `/2` wake-margin descent (`0003`).

Synced to revision 39 (`60d320c`, docs `fa67f1d`) on 2026-12-07: Phase-free `VsyncSource::armInterval()` for PipeWire/Sunshine screencasts, 16-handle `EglContext` GL timer query pool, duplicate `glFlush()` removal, stock `renderJournal` bypass, lowered adaptive floors (`min(R/512, 10 us)` wake / `min(R/256, 20 us)` render), dynamic frame-estimation stall cutoff (`0003`); FP16 HDR direct scanout with cursor offload (`0007`); lazy `PreciseTimer` `fallbackTimer`, refresh-scaled `pageflipSlop`, direct `earliestReadyTarget()` jump, and `EarlyBufferApply` with visible cursor on VRR (`0009`).

Synced to revision 40 (`c84da7f`) on 2026-12-07: Non-blocking `GL_QUERY_RESULT_AVAILABLE` check in `GLRenderTimeQuery::query()` and duplicate `steady_clock::now()` removal in `RenderLoop` (`0003`); split-lock `LibInput::Connection` (`handleEvent()`/`processEvents()`) with immediate Wayland client socket flush, duplicate `steady_clock::now()` removal in `DrmCommitThread::addCommit()`, and single-surface `Transaction::apply()` sort skip (`0009`).

Synced to revision 41 on 2026-12-07: NVIDIA vendor plane color pipeline (`NV_PLANE_DEGAMMA_TF`/`_LUT`/`_MULTIPLIER` + `NV_PLANE_BLEND_CTM`, `Vendor FP Lite` + `Vendor Lite`, `NvidiaVendorOutputClampOp`, `ColorPipeline::addMatrix()` `ColorClamp` commuting, `DrmOutput::setPostBlendPipeline()` vendor pipeline support, and `DrmTest::testNvidiaVendorPlaneColorPipeline`) in `0006` + primary-plane color transition tracking (`isPrimaryColorChanged()`) in `0008`, enabling SDR/FP16/PQ-on-HDR direct scanout without requiring `nvidia_drm.color_pipeline=1` / `KWIN_DRM_USE_COLOR_PIPELINE=1`.

Synced to revision 42 (`120910a`) on 2026-12-07: Direct-scanout-first compositor engine (`DirectScanoutFirst` / `KWIN_DIRECT_SCANOUT_FIRST` in `0001`): NVIDIA Vendor Full ICtCp TMO hardware offload (`NV_PLANE_LMS_CTM` → `CSC0LUT` → `NV_PLANE_LMS_TO_ITP_CTM` [R↔G swap] → `NV_PLANE_TMO_LUT` → `NV_PLANE_ITP_TO_LMS_CTM` [R↔G swap] → `CSC1LUT` → `NV_PLANE_BLEND_CTM`), `PreferAccuracy` exact PQ VSS offload, and MHC2 ICC split offload in `0006`; multi-monitor exclusively-bound per-CRTC hardware `Overlay` planes (`recommendsOverlayUse()=true`, `AB4H` FP16 linear overlays/underlays), per-output `blocksDirectScanoutOnOutput()` across `ScreenTransform`/`DimInactive`/`ScreenEdge`/`ShakeCursor`/`StartupFeedback`, opaque fullscreen normalization, sub-0.01 px fractional `sourceRect` epsilon, proactive sticky `dmabufFeedbackV1` scanout tranches, and zero-overhead GL/scene/color-pipeline bypass in `0007`; validated steady-state `DrmPipeline::testPresent()` cache (skipping `DRM_MODE_ATOMIC_TEST_ONLY` on FB-only dmabuf flips with automatic state/color/format/stride/`modesetEpoch`/`failedCommitEpoch` invalidation) and 3 new `testMockDrm` tests (`testNvidiaVendorPlaneTmoPipeline`, `testMultiMonitorDedicatedOverlayAssignment`, `testSteadyStatePresentCacheAndSourceRectEpsilon`) in `0008`. Booted and live-verified on `7.3.8-1-cachyos` / NVIDIA `620.85.02` (RTX 4090, 20/20 `pmon` samples at 0% compositor SM in fullscreen SDR WoW on 4K@240 Hz HDR DP-2 with VRR and active vendor plane LUT/CTM).

Synced to revision 43 (`2c2d5d245bb6b3b598d1f3be9b749b3e0c2a35c6`) on 2026-12-08: Revision 43: direct-scanout hot-path optimization (immediate post-batch RenderLoop dispatch, steady-state FB_ID-only delta atomic commits, zero-churn shared acquire fences, zero-copy format/color-ID caching, immediate Wayland flush) and opt-in NVIDIA IN_FENCE_FD submission.

Synced to revision 44 (`2c2d5d245bb6b3b598d1f3be9b749b3e0c2a35c6`) on 2026-12-11: Revision 44: zero-alloc 8 kHz libinput/Wayland fast path (eventfd wakeup, pre-reserved vectors, single dispatch, equal_range), lazy IdleDetector, pointer-lock hit-test/screen-edge bypass, and DirectScanoutFirst async cursor TEST_ONLY cache (17/17 mock-DRM tests passing including testAsyncCursorMoveSkipsRedundantAtomicTest).
