# KWin

Current target: KWin 6.8.3 (`6.8.3-3` on Arch, `6.8.3-3.1` on CachyOS), revision
35. All 9 consolidated subsystem patches apply with zero fuzz, the patched KWin
compiles, and all patched C++ Qt and Python tests pass. See the
[compatibility matrix](../../compatibility/).

The complete [KWin 6.8.3 bundle](v6.8.3/) is included here: all 9 consolidated
patches, the Arch package recipe (`PKGBUILD`), installer (`install.sh`), policy
switch (`kwin-latencyctl`), per-game Steam wrapper (`kwin-latency-game`),
pacman hooks, capture tools, tests and source references. No private repository
is needed.

Use the bundled installer and [tester guide](v6.8.3/TESTING.md). They preserve
the compositor's install checks and offline rollback path.

| Patch set | Base | In short | Status |
| --- | --- | --- | --- |
| [Interactive latency](v6.8.3/) | KWin 6.8.3 | Wake the compositor later and more precisely, so each frame carries fresher input | Wake timing measured; input-to-photon gain not shown |

## Start here

Arch-based Plasma Wayland systems only. Keep a signed stock KWin package for
offline recovery and follow the exact version checks; other KWin versions need
a port. From this collection's root:

```bash
cd compositor/kwin/v6.8.3
./bin/kwin-latencyctl status
bash scripts/verify_reference_sources.sh
./install.sh
```

Installation replaces KWin and records the target kernel release in root-owned
`/etc/kwin-latency/allowed-kernel`. Restart the desktop afterward, then verify
the kernel gate and policy state with `status`. After future kernel updates,
run `./bin/kwin-latencyctl regate` without rebuilding KWin.

Since revision 32 the experiment defaults on. If one game misbehaves, run it on
stock policy with `kwin-latency-game --off -- %command%`, or use the guide's
session-wide switch. Confirm the active/off state in every comparison arm.

For a working desktop, `./bin/kwin-latencyctl disable` restores stock policy;
`rollback` restores a stock package. If the desktop does not start, use a text
console and reinstall the retained signed stock package as described in the
[bundled recovery guide](v6.8.3/README.md#if-something-goes-wrong).

See [IMPORT.md](v6.8.3/IMPORT.md) for the source revision and standalone
adaptations. Source/model checks do not validate this bundle's live compositor.

## Interactive latency

What it changes: KWin decides when to start drawing the next frame. Stock
KWin 6.8.3 waits on a precise absolute `timerfd` deadline but adds a fixed
1 ms safety margin. The patched build learns the margin it actually needs for
each monitor and display path instead.

Why: A compositor that wakes too early draws the frame with older mouse
and keyboard input than it could have used. The fixed margin makes KWin wake
earlier than it needs to.

Expected result: KWin starts each frame later and closer to its deadline,
so the frame shows slightly newer input. Measured so far: the wake-up timing
itself, per monitor. Not shown: an actual input-to-photon improvement. That
needs a physical measurement (a high-speed camera or a photodiode tester),
which has not been done yet.

How to test: Follow the included [TESTING.md](v6.8.3/TESTING.md): install,
verify, compare against stock KWin, report, and recover.

## The patches

All 9 consolidated subsystem patches, in apply order, in
[`patches/`](v6.8.3/patches/). Every experimental behaviour stays off unless
the running kernel matches `/etc/kwin-latency/allowed-kernel` (patch 1), and
each behaviour has its own live `kwinrc` `[LatencyExperiment]` key.

| # | Patch | What it does |
| --- | --- | --- |
| 1 | `0001-core-latency-experiment-gate-and-policy` | Exact-kernel fail-closed gate via root-owned `/etc/kwin-latency/allowed-kernel` (overridable by env) plus live `KConfigWatcher` `[LatencyExperiment]` policy switch |
| 2 | `0002-utils-precisetimer-clamping-and-idle-syscalls` | Clamps non-positive timer deadlines to 1 ns and skips `timerfd` syscalls when stopping an already-inactive timer |
| 3 | `0003-core-renderloop-adaptive-timing-and-vrr-coalescing` | Per-output, per-path adaptive wake reserve (starting at stock 1 ms), adaptive render budget, and VRR cadence-aligned unrelated-damage coalescing |
| 4 | `0004-telemetry-bounded-capture-and-input-probes` | Exact-kernel-gated, default-off bounded capture of compositor, DRM, colour pipeline, and opt-in libinput queue timing |
| 5 | `0005-drm-learned-commit-allowance` | Learns per-output DRM commit allowance (`DrmSafetyMargin`) from fixed-refresh page-flip outcomes with stock 1 ms ceiling (`AdaptiveSafetyMargin`) |
| 6 | `0006-drm-nvidia-output-lut` | Programs NVIDIA `NV_CRTC_REGAMMA_TF`/`_DIVISOR`/`_LUT` for exact near-black PQ encoding (`NvidiaOutputLut`), plus inverse-sRGB round-trip test coverage |
| 7 | `0007-compositor-linear-offload-with-cursor` | Keeps linear blending and NVIDIA Lite direct scanout active while the hardware cursor is visible (`LinearCursorOffload`) |
| 8 | `0008-drm-tearing-with-other-planes` | Keeps the cursor plane enabled during tearing and decides async presentation per commit, tracking CRTC colour state (`TearingWithOtherPlanes`) |
| 9 | `0009-wayland-early-buffer-apply` | Applies a lone directly-scanned-out tearing/VRR surface before its acquire fence signals and waits on the DRM commit thread (`EarlyBufferApply`) |
