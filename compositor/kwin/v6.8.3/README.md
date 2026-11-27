# Linux Interactive Latency

An experimental KWin build that wakes the compositor later and more precisely,
so a frame carries fresher input. KWin package 6.8.3-3.1, experiment revision
33, Arch Linux.

Warning: This replaces a core desktop component. Do not install it without a rollback
path you have tested. `install.sh` refuses to run unless a signed stock `kwin`
package is already in your pacman cache, because a compositor that will not
start is exactly when you cannot download one.

Live kernel `dma_fence` tracing is prohibited here. It caused a kernel
NULL-pointer fault on `7.1.4-1-cachyos`. See the
[incident report](docs/INCIDENT_2026-07-23_DMA_FENCE_TRACE_KERNEL_OOPS.md).

## What this is

Stock KWin 6.8.3 arms an absolute timerfd deadline, but still adds a fixed
1 ms scheduler allowance to its predicted render and DRM safety time. This
project replaces that allowance with a reserve learned per output and per
presentation path, so the compositor stops overshooting and can be scheduled
later.

Revision 32 is on KWin 6.8.3-3. It builds and its patched-path tests pass.
It ran on the development machine on 2026-11-25, where one session ended in
a hard freeze whose cause is not yet known; the last validated release is
revision 25 on KWin 6.7.5 (`artifacts/RELEASE`).

It is a research package, not a general KWin performance preset.

## What is proven, and what is not

Being blunt about this matters more than the badges.

| Claim | Status |
| --- | --- |
| The stock delay carries a fixed 1 ms allowance | Shown, from KWin 6.8.3 source |
| Precise wake delivery and per-output timing distributions | Measured, by instrumented capture |
| Controller behaviour on a captured wake distribution | Shown, by offline replay |
| A measured input-to-photon improvement | Not shown: No physical measurement exists yet |

The charts, the replay numbers, and the full claim table live in
[docs/SCHEDULING_MODEL_AND_CLAIMS.md](docs/SCHEDULING_MODEL_AND_CLAIMS.md). The
plan to close the measurement gap is in
[docs/INPUT_TO_PHOTON_MEASUREMENT_PLAN.md](docs/INPUT_TO_PHOTON_MEASUREMENT_PLAN.md).

## Quick start

The full tester path -- install, verify, activate globally or per game, run a
fair comparison, report, recover -- is in [TESTING.md](TESTING.md).

Read-only checks first. Neither changes system state.

```bash
./bin/kwin-latencyctl status
./bin/kwin-latencyctl test --source-only
```

Build and install. The guided script runs the preflight safety checks, the
build, and the install in one pass. A Wayland compositor cannot be replaced in
place, so a reboot or a full logout follows.

```bash
./install.sh
```

The gate is baked for the running kernel. To boot a different installed kernel
afterwards, such as one built from this collection's kernel patches, name it:
`./install.sh --kernel 7.2.9-1-cachyos-exp`.

Confirm after the restart.

```bash
./bin/kwin-latencyctl status
```

Since revision 32 the policy is on by default: the install runs every
behaviour, as long as the baked kernel gate matches. If something misbehaves,
turn it off per game (next section) or session-wide. Both apply live, with no
logout.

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

The opposite direction also works. In a session that opted in with `enable`,
force stock policy for one game:

```text
kwin-latency-game --off -- %command%
```

From a repo checkout without the installed package, the same wrapper runs as
`./bin/kwin-latencyctl game -- COMMAND`.

The wrapper composes with
[low_latency_layer](https://github.com/Korthos-Software/low_latency_layer),
which paces the game process itself; see
[docs/LOW_LATENCY_LAYER_COMPARISON](docs/LOW_LATENCY_LAYER_COMPARISON_2026-08-10.md).

## If something goes wrong

Three exits, deliberately distinct.

```bash
./bin/kwin-latencyctl disable    # stock policy values, live on revision 22
./bin/kwin-latencyctl rollback   # restore signed repository KWin (reboot)
./bin/kwin-latencyctl remove     # reinstall repository KWin (reboot)
```

If the desktop will not start at all, switch to a text console with
`Ctrl+Alt+F3`, log in, and run:

```bash
sudo pacman -U "$(ls -t /var/cache/pacman/pkg/kwin-[0-9]*.pkg.tar.zst | head -n 1)"
```

Then reboot. The `kwin-[0-9]*` pattern matters: a bare `kwin-*` also matches
`kwin-x11` and every older cached version at once, and pacman then fails on
the conflict -- at the worst possible moment. This is why the preflight insists
on a cached package.

If the pacman cache was cleaned since the install, `install.sh` kept a copy of
the stock package inside the repo:

```bash
sudo pacman -U "$(ls -t ./artifacts/rollback/kwin-[0-9]*.pkg.tar.zst | head -n 1)"
```

Run it from the repository root, or prefix the path with wherever you cloned the repo.

## What this project changes

Twenty-one behaviours across twenty-four patches, in `patches/` order. Patch
numbers are stable IDs: 0001/0002 (the timerfd wakeup) are part of KWin 6.8,
0013 is obsolete in 6.8, and 0015 waits for a benchmark on 6.8. 0025 moves the
kernel gate and the runtime policy into one module and changes no behaviour.

Wake scheduling

2. Records desired, armed, and actual compositor wake timestamps per output.
3. Learns a bounded wake reserve independently for each output and presentation
   path: VSync, adaptive sync, async, and adaptive async.
4. Learns a bounded per-path render budget from measured render spans, and
   applies it by default since revision 20.
5. Replaces fixed-time live-controller tuning with nanosecond values derived
   from each output's current refresh duration.
6. Fail-closes every experimental behaviour behind an exact running-kernel
   release match.
16. Retires each wake sample once per armed wake, so no future dispatch path can
    train the margin controller twice from one physical wake.
17. Makes the adaptive wake margin, the adaptive render budget, and VRR cadence
    coalescing compiled-in defaults instead of an `environment.d` profile. The
    build machine's kernel release is baked in as the gate (`--kernel REL` on
    `install.sh` or `kwin-latencyctl build` names another installed kernel),
    so a kernel update fails closed to stock until the package is rebuilt.
    Every legacy environment variable still works as an opt-out override.
18. Makes the policy opt-in and runtime-switchable (revision 22). The adaptive
    margin, the render budget, VRR coalescing, and the scheduler margin read
    live from the `[LatencyExperiment]` group in `kwinrc` through
    `KConfigWatcher`, and the default is off: an installed package uses
    stock policy values until a tester opts in. This supersedes the always-on
    part of item 17; the exact-kernel gate stays a hard AND-condition, and
    every environment variable keeps working as the boot-time default.
20. Clamps a `PreciseTimer` deadline at or before zero to 1 ns, so it arms and
    expires at once instead of disarming the timer or aborting in `qFatal`.
21. Skips the timerfd disarm and drain when a `PreciseTimer` is already
    inactive, so stopping the idle VRR coalescing timer on every repaint costs
    no syscalls (revision 27). Patched KWin now makes three syscalls per frame
    against stock's four.
22. Starts each path's wake margin at the stock 1 ms allowance, clamped to the
    floor and ceiling, instead of at the R/4 ceiling, which woke earlier than
    stock below 250 Hz until the first window closed (revision 27).

VRR and presentation

8. Replaces the fixed 30 Hz unrelated-damage fallback on an active VRR output
   with an absolute deadline derived from measured foreground cadence.
23. Learns the DRM commit allowance from page-flip outcomes instead of adding a
    fixed 1 ms to the vblank time (revision 28). It starts at the stock
    allowance, which is also its ceiling, and steps down after every window of
    256 commits that all flipped on their target vblank, to a floor of R/2048.
    A commit that flips one refresh late marks its lead as unsafe: the
    allowance backs off halfway to stock and never again descends below that
    lead plus R/256. Two misses in one window restore stock. Only fixed-refresh,
    non-tearing flips train it; VRR uses the learned value. Stock's additional
    margin, learned from the commit ioctl duration, stays on top. kwinrc key
    `AdaptiveSafetyMargin`; boot-time default
    `KWIN_ADAPTIVE_DRM_SAFETY_MARGIN=1`.

Colour pipeline and direct scanout

11. Corrects KWin's inverse-sRGB low linear segment and adds boundary-focused
    round-trip coverage.
24. On NVIDIA, programs the head output LUT (`NV_CRTC_REGAMMA_TF`,
    `_DIVISOR` and `_LUT`) in place of `GAMMA_LUT` (revision 29). After a
    linear blend the head does the PQ encode itself, exact near black, where
    the 1024-entry gamma LUT was off by up to 188 codes at 12 bits.
26. Keeps the linear blend, and with it NVIDIA Lite and direct scanout, while
    the hardware cursor is visible (revision 30). The cursor layer is drawn
    straight into the linear intermediate, like the scanned out window, so
    the head encode after blending applies to both. Before, a visible cursor
    forced gamma 2.2 blending, which Lite can't encode into. Revision 30 also
    drops the compensation of NVIDIA's mandatory PQ stages (former patches
    0016, 0021 and 0028): any match through them ran RGB through the
    single channel tone-map LUT, which tinted games pink.
27. Keeps the cursor plane enabled while a window tears (revision 31). The
    kernel rejects an async commit that changes anything but the primary
    plane framebuffer, so stock disables the other planes, which puts the
    cursor back into the scene and takes a fullscreen game off direct
    scanout while the pointer shows. Here each commit is decided on its own:
    a commit that updates another plane is presented without tearing, and
    every other frame tears. kwinrc key `TearingWithOtherPlanes`; boot-time
    default `KWIN_TEARING_WITH_OTHER_PLANES=1`.
28. Turns the policy on by default (revision 32), reversing the default of
    item 18. An installed package runs every behaviour above once the kernel
    gate matches. `Enabled=false`, or `false` for one behaviour's own key,
    returns the stock policy live, for a tester with a compatibility problem.
29. Applies a buffer before the client's GPU work on it is done (revision
    33). Stock waits on the main thread for the acquire fence, and only then
    applies the frame, sets up direct scanout and tests the commit. Here a
    lone surface whose last frame was scanned out directly on a tearing or
    VRR output with no cursor shown, and that no other output, screencast or
    thumbnail shows, is applied at once. Its fence goes with the buffer: the DRM commit thread
    holds the commit until the fence signals, and a frame that has to be
    composited after all waits for it on the GPU. The display never waits on
    an unsignaled fence, and fixed refresh keeps the stock path. While it
    tears or runs VRR, the commit thread sleeps on the fences instead of
    checking every 50 µs. kwinrc key `EarlyBufferApply`; boot-time default
    `KWIN_EARLY_BUFFER_APPLY=1`.

Observation

7. Contains an opt-in input telemetry probe, disabled in the reviewed policy.
9. Adds one exact-kernel-gated, default-off capture mode for compositor wake,
   render, direct-scanout decisions, DRM commits, input queues, GPU load, and
   audio.
15. Correlates completed compositor frames with DRM submission and page-flip
    callbacks, records non-overlapping phase boundaries, proves each output's
    buffered capture tail independently, and times cold colour pipeline matching
    in nanoseconds.

Cross-output scheduling, input behaviour, and kernel scheduling policy are
deliberately unchanged.

```mermaid
flowchart LR
    R["Repaint request"] --> L["Per-output RenderLoop"]
    L --> V["Foreground-fast / cadence-coalesced VRR policy"]
    V --> P["Per-path adaptive render budget"]
    V --> D["Learned DRM commit allowance"]
    V --> A["Adaptive wake reserve"]
    P --> T["Absolute timerfd deadline"]
    D --> T
    A --> T
    T --> C["Composite or direct scanout"]
    C --> F["Page flip"]
    C -. "raw render span" .-> S["Per-path render state"]
    T -. "wake timing" .-> W["Per-path wake state"]
    S -. "shadow or live" .-> P
    W -. "shadow or live" .-> A
```

## One reviewed policy, on by default

No preset matrix and no tuning menu. Since revision 32 the reviewed policy is
compiled into the package and on by default; revisions 22 to 31 shipped it
off. Turning it off and on, per game or per session, applies live through
`kwinrc`.

| Component | State while on | State while off |
| --- | --- | --- |
| Absolute timerfd wakeup | On (stock in KWin 6.8) | On (stock in KWin 6.8) |
| Per-output, per-path wake reserve | Adaptive | Stock fixed 1 ms allowance |
| Adaptive per-path render budget | Adaptive | Stock prediction |
| VRR unrelated-damage fallback | Cadence aligned; foreground damage stays immediate | Stock 30 Hz fallback |
| DRM plane colour pipelines | Off unless `KWIN_DRM_USE_COLOR_PIPELINE=1` (stock switch) | Off unless `KWIN_DRM_USE_COLOR_PIPELINE=1` |
| Bounded compositor, DRM, and input capture | Disabled unless staged with `--capture` | Disabled |

The wake controller uses bounded integer work with no allocation, lock, sorting,
or file I/O. Its state is independent per output and per presentation path, and
resets after a refresh change.

## Safety model

Two conditions must both hold before any policy value changes:

1. The kernel release baked in at build time must exactly equal `uname -r`
   when KWin starts; `KWIN_COMPOSITOR_EXPERIMENT_KERNEL_RELEASE` overrides it.
2. The policy must be on: `Enabled` in the `[LatencyExperiment]` group of
   `kwinrc`, which defaults to the boot-time `KWIN_LATENCY_EXPERIMENT`, itself
   on unless set to `0`.

A kernel mismatch uses stock KWin 6.8.3 behaviour throughout: the fixed
scheduler allowance, stock render prediction, stock VRR fallback, and no
experiment telemetry. `Enabled=false` keeps the stock policy values.

That makes a differently versioned LTS or recovery kernel a fail-closed path. It
does not replace the need to preserve a known-good KWin package.

## Supported scope

Targets the official KWin 6.8.3 release tarball on an Arch-based Plasma system.
Do not install it over a different KWin release; port and rebuild the patches
instead, because internal render-loop APIs change.

Requires `makepkg`, a working Arch build environment, Python 3, `patch`, and
`bsdtar`. The PKGBUILD declares the KWin build dependencies.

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

`test` changes no system state. It runs the controller and analyzer tests,
checks the generated graphs, verifies the official archive SHA-256, reapplies
the patch series from the PKGBUILD source list, byte-compares the patched
overlay (every file the series touches), and
validates the newest local package against its pinned checksum and its compiled
feature markers.

The pristine upstream tree is not committed. Verification extracts it from
the hash-checked release archive, so a fresh clone verifies without it. To keep
a local copy for browsing:

```bash
bsdtar -xf artifacts/sources/kwin-6.8.3.tar.xz -C reference/upstream/
```

## Source provenance

The series applies with no fuzz to the KWin 6.8.3 release tarball after the
two distribution patches Arch 6.8.3-3 carries, which the package
applies first:

- [`1940416`](https://invent.kde.org/plasma/kwin/-/commit/19404161bc367b87b794361915b85a14c034ec63): input fix for bug 528824.
- [`47f0382`](https://invent.kde.org/plasma/kwin/-/commit/47f038220448a57e3b071b9d1d70c835e7387128): input fix for bug 528936.

The crash fix
[`c9d72079`](https://invent.kde.org/plasma/kwin/-/commit/c9d720793bbcef9483ab290673032d39441c0e6f)
that 6.8.2-2 carried is part of 6.8.3, and so is the inverse sRGB fix that
patch 0014 carried, which now only adds its test.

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
|-- tools/        Offline analyzers, replay, benchmarks, and bounded probes
|-- scripts/      Provenance and graph verification
|-- tests/        Deterministic policy and lifecycle tests
|-- reference/    Patched overlay; pristine trees are re-vendored locally
|-- docs/         Design, audit, graph data, and SVGs
|-- bench/        Observer-cost microbenchmark
|-- config/       Minimal generated-profile reference
|-- artifacts/    Ignored packages, sources, and test snapshots
|-- Makefile      Short aliases for lifecycle commands
`-- PKGBUILD      Arch package recipe
```

## Documentation

Start here

| Document | Covers |
| --- | --- |
| [SCHEDULING_MODEL_AND_CLAIMS](docs/SCHEDULING_MODEL_AND_CLAIMS.md) | The model, the charts, and what the evidence does not support |
| [INPUT_TO_PHOTON_MEASUREMENT_PLAN](docs/INPUT_TO_PHOTON_MEASUREMENT_PLAN.md) | The missing whole-chain number and how to get it |
| [TESTER_OPT_IN_DESIGN](docs/TESTER_OPT_IN_DESIGN_2026-08-10.md) | Making this opt-in and hard to get stuck in |
| [BOUNDED_CAPTURE_MODE](docs/BOUNDED_CAPTURE_MODE.md) | The single capture toggle, schema, and cost boundaries |
| [PACKAGE_VERSIONING](docs/PACKAGE_VERSIONING.md) | Pacman-safe version ordering and upgrade policy |

Design and audits

| Document | Covers |
| --- | --- |
| [CAKE_COMPOSITOR_DESIGN](docs/CAKE_COMPOSITOR_DESIGN_2026-07-15.md) | Controller design and acceptance gates |
| [ADAPTIVE_RENDER_BUDGET](docs/ADAPTIVE_RENDER_BUDGET.md) | Timing formulas, state machine, fallback boundary |
| [ULTRA_LOW_LATENCY_STACK_V3_9](docs/ULTRA_LOW_LATENCY_STACK_V3_9.md) | Stack diagrams, cadence coalescing, multi-output behaviour |
| [WAYLAND_FRAME_PIPELINE](docs/WAYLAND_FRAME_PIPELINE.md) | End-to-end client, compositor, DRM, VRR, scanout trace |
| [COMPOSITOR_LATENCY_RESEARCH](docs/COMPOSITOR_LATENCY_RESEARCH_2026-08-08.md) | Cross-compositor survey, the Windows gap, ranked levers |
| [FRAME_PACING_CRITIQUE_AND_DESIGN](docs/FRAME_PACING_CRITIQUE_AND_DESIGN_2026-08-10.md) | Reflex-style pacing critiqued, and a deadline-hint design |
| [LOW_LATENCY_LAYER_COMPARISON](docs/LOW_LATENCY_LAYER_COMPARISON_2026-08-10.md) | How this compares to the Vulkan layer, and per-game toggling |
| [VRR_TIMING_AUDIT](docs/VRR_TIMING_AUDIT_2026-07-15.md) | Broader render, VRR, DRM, and input audit |

Colour pipeline and NVIDIA

| Document | Covers |
| --- | --- |
| [KWIN_NVIDIA_REFERENCE_MAP](docs/KWIN_NVIDIA_REFERENCE_MAP.md) | Colour and frame timing diagrams for KWin 6.8.3 revision 30 and NVIDIA 620.73.04 |
| [HDR_SDR_COLOR_PIPELINE_AUDIT](docs/HDR_SDR_COLOR_PIPELINE_AUDIT.md) | HDR/SDR math reconstruction and the inverse-sRGB defect |
| [NVIDIA_FENCE_AND_COMMIT_QUEUE](docs/NVIDIA_FENCE_AND_COMMIT_QUEUE.md) | Explicit-fence workaround and outstanding-commit queue |
| [NVIDIA_SDR_HDR_DIRECT_SCANOUT_UPSTREAM_REPORT](docs/NVIDIA_SDR_HDR_DIRECT_SCANOUT_UPSTREAM_REPORT_2026-07-22.md) | Reproduction, matcher failure, upstream relationship |
| [PURPLE_TINT_COLOR_PIPELINE_REVIEW](docs/PURPLE_TINT_COLOR_PIPELINE_REVIEW_2026-08-08.md) | Negative visual result and ranked colour-error hypotheses |

Input, observation, incidents

| Document | Covers |
| --- | --- |
| [INPUT_LATENCY_TELEMETRY](docs/INPUT_LATENCY_TELEMETRY.md) | Input probe design, capture protocol, redesign gate |
| [EVDEV_INPUT_LATENCY_PROBE](docs/EVDEV_INPUT_LATENCY_PROBE.md) | Gated evdev reader probe and interpretation boundaries |
| [OBSERVER_COST](docs/OBSERVER_COST_2026-07-17.md) | Hot-path audit and nanosecond benchmark |
| [INCIDENT_DMA_FENCE_TRACE_KERNEL_OOPS](docs/INCIDENT_2026-07-23_DMA_FENCE_TRACE_KERNEL_OOPS.md) | Kernel fault, separation from the KWin crash, trace-safety controls |

Research, reviews, and historical protocols

Dated records. They describe the state of the tree on that date and are not
updated afterwards.

| Document | Covers |
| --- | --- |
| [WHOLE_SYSTEM_LATENCY_RESEARCH](docs/WHOLE_SYSTEM_LATENCY_RESEARCH_2026-08-23.md) | Ranked latency levers across games, browsers, and the OS |
| [DIRECT_SCANOUT_NVIDIA_INVESTIGATION](docs/DIRECT_SCANOUT_NVIDIA_INVESTIGATION_2026-08-23.md) | Earlier purple tint theory and the patch 0021 live test; superseded by revision 30 |
| [END_TO_END_INTERACTIVE_PIPELINE](docs/END_TO_END_INTERACTIVE_PIPELINE.md) | Early whole-pipeline latency and efficiency policy |
| [PATCH_REVIEW_6.7.4](docs/PATCH_REVIEW_6.7.4_2026-08-06.md) | Patches 0001-0018 checked against KWin 6.7.4 |
| [PATCH_REVIEW_0021](docs/PATCH_REVIEW_0021_2026-08-27.md) | Review of the selectable CSC PQ scale patch, removed in revision 30 |
| [PATCH_REVIEW_6.8](docs/PATCH_REVIEW_6.8_2026-10-07.md) | Upstream status of each patch against KWin 6.8 and the rebase plan |
| [CODE_REVIEW](docs/CODE_REVIEW_2026-08-07.md) | Findings from a full-tree review and their disposition |
| [HARDENING_FLAG_COST](docs/HARDENING_FLAG_COST_2026-08-07.md) | Runtime cost of the Arch hardening compiler flags |
| [REVISION_14_TEST_PROTOCOL](docs/REVISION_14_TEST_PROTOCOL.md) | HDR direct-scanout test protocol, superseded |
| [REVISION_15_TEST_PROTOCOL](docs/REVISION_15_TEST_PROTOCOL.md) | Corrected capture test protocol, superseded |
| [GOXLR_AUDIO_EFFICIENCY](docs/GOXLR_AUDIO_EFFICIENCY.md) | Unrelated audio-capture candidate; now in [audio/goxlr-utility](../../../audio/goxlr-utility/v1.2.4/) |

## Reporting a result

Use the collection's [test-result form](../../../.github/ISSUE_TEMPLATE/test-result.yml)
for a result, or its [bug-report form](../../../.github/ISSUE_TEMPLATE/bug-report.yml) for a build, install, or
rollback failure. A null result is data; report "no perceived difference" as
readily as an improvement, and run the same scene under `disable` as a control.

Caution: `snapshot` and `trace` collect USB device lists, monitor EDID data, and
package state. Those can carry device serial numbers and your hostname. Read
the files and remove what you do not want public before you attach them.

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
