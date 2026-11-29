# KWin

Current target: KWin 6.8.3-3. The series applies with no fuzz and the
patched KWin compiles and passes its patched-path tests; no package has been
built, installed or run yet (revision 34). See the
[compatibility matrix](../../compatibility/).

The complete [KWin 6.8.3 bundle](v6.8.3/) is included here: all 26 patches,
the Arch package recipe, installer, policy switch and per-game wrappers, capture tools,
tests and source references. No private repository is needed.

Use the bundled installer and [tester guide](v6.8.3/TESTING.md). They preserve
the compositor's install checks and offline rollback path.

| Patch set | Base | In short | Status |
| --- | --- | --- | --- |
| [Interactive latency](v6.8.3/) | KWin 6.8.3 | Wake the compositor later and more precisely, so each frame carries fresher input | Wake timing measured; input-to-photon gain not shown |

## Start here

Arch-based Plasma Wayland systems only. Keep a signed stock KWin package for
offline recovery and follow the exact version checks; other versions need a port.
From this collection's root:

```bash
cd compositor/kwin/v6.8.3
./bin/kwin-latencyctl status
./bin/kwin-latencyctl test --source-only
./install.sh
```

Installation replaces KWin. Restart the desktop afterward, then verify the
kernel gate and policy state with `status`. Since revision 32 the experiment
defaults on. If one game misbehaves, run it on stock policy with
`kwin-latency-game --off -- %command%`, or use the guide's session-wide
switch. Confirm the active/off state in every comparison arm.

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

How to test: Follow the included
[TESTING.md](v6.8.3/TESTING.md):
install, verify, compare against stock KWin, report, and recover.

## The patches

All 23, in apply order, in the included
[`patches/`](v6.8.3/patches/).
Every experimental behaviour stays off unless the running kernel matches the
one the build was made for (patch 5), and the whole policy is off until a
tester opts in (patch 20). Numbers are stable IDs: 1 and 2 (the precise
timer) are part of KWin 6.8, 13 is obsolete in 6.8, 15 is not ported yet, and
16, 21 and 28 were dropped in revision 30.

| # | Patch | What it does |
| --- | --- | --- |
| 3 | `0003-wakeup-instrumentation` | Records when each wake was wanted, set and actually happened, per monitor |
| 4 | `0004-adaptive-wakeup-margin` | Learns how early the compositor needs to wake, within fixed limits, instead of a fixed 1 ms |
| 5 | `0005-kernel-release-gate` | Turns every experimental behaviour off unless the running kernel is exactly the one it was built for |
| 6 | `0006-adaptive-margin-v2` | Learns the margin separately for VSync, adaptive sync and async; a repeated stall restores the safe margin at once |
| 7 | `0007-backends-libinput-add-gated-input-queue-telemetry` | Optional input-queue timing log; off by default |
| 8 | `0008-telemetry-sample-observers-outside-nanosecond-hot-paths` | Logs only a sample of frames, so logging costs less on the hot path |
| 9 | `0009-adaptive-render-budget` | Learns how long rendering takes on each path and budgets for that, scaled to the refresh rate |
| 10 | `0010-vrr-cadence-repaint-coalescing` | With VRR, paces background repaints to the game's frame rate instead of a fixed 30 Hz fallback |
| 11 | `0011-bounded-latency-capture` | Off-by-default capture of wake, render, DRM commit and page-flip timing for a set time |
| 12 | `0012-reason-coded-capture` | Capture also records why direct scanout was refused |
| 14 | `0014-fix-inverse-srgb-linear-segment` | Tests the dark end of KWin's inverse sRGB curve; the fix itself is part of 6.8.3 |
| 17 | `0017-exact-frame-and-color-capture` | Capture links each finished frame to its DRM submit and page flip |
| 18 | `0018-guard-wake-sample-consumption` | Each wake trains the margin once, never twice |
| 19 | `0019-default-low-latency-policy` | Turned the policy on by default. Replaced by patch 20 |
| 20 | `0020-runtime-optin-latency-policy` | Policy is off by default and switched on or off live in `kwinrc` (`[LatencyExperiment]`) |
| 22 | `0022-precisetimer-clamp-nonpositive-deadline` | A timer deadline at or before zero fires at once instead of never firing or aborting KWin |
| 23 | `0023-precisetimer-skip-idle-syscalls` | Stopping a timer that is not armed costs no system calls; three per frame instead of stock's four |
| 24 | `0024-renderloop-margin-stock-start` | The wake margin starts at stock's 1 ms instead of a quarter of the refresh period |
| 25 | `0025-latency-experiment-shared-gate` | The kernel gate and the runtime policy live in one module; no behaviour change |
| 26 | `0026-drm-learned-commit-allowance` | The DRM commit allowance is learned from page flips instead of a fixed 1 ms, starting at stock and backing off on a late flip |
| 27 | `0027-drm-nvidia-output-lut` | On NVIDIA the display head does the exact PQ encode through its own output LUT instead of the 1024-entry gamma LUT |
| 29 | `0029-keep-linear-offload-with-cursor` | Keeps the linear blend, NVIDIA Lite and direct scanout while the hardware cursor is visible |
| 30 | `0030-drm-tearing-with-other-planes` | Keeps the cursor plane enabled while a window tears; a commit that changes another plane is shown without tearing (`TearingWithOtherPlanes`) |
| 31 | `0031-default-latency-policy-on` | Turns the policy on by default; `Enabled=false`, or one behaviour's own key, returns stock live |
| 32 | `0032-early-buffer-apply` | On a tearing or VRR output with no cursor shown, applies a directly scanned out buffer before the game's GPU work on it ends; the DRM commit thread waits for the fence, the display never does (`EarlyBufferApply`) |
| 33 | `0033-latency-cleanup` | Names the numbers the series repeated and shares its duplicated code; no behaviour change |
