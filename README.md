# Experimental patches

Patches for the Linux desktop and gaming stack: kernel scheduler,
compositor, audio and tools. Each patch set is a series of patch files for
an exact public source, with its supporting scheduler changes, install and
rollback tools, evidence, known issues and test history. You still need the
build dependencies and the matching public source.

These patches are experimental and for testing only: the point is to find
out whether they improve game performance and latency on Linux. Do not run
them on a machine you depend on. I use AI tools to help develop them, so
read each set's evidence and known issues before you test it.

The aim is reproducible results from testers on many machines (gains, no
change and regressions alike), which then become evidence for upstream
proposals. Some entries are fixes or upstream backports; most have no
proven game-performance benefit yet. Each patch set states its evidence and
limits.

Current pass, 2026-12-07:

- The CachyOS 7.3 `sched_ext` kernel set is rebased onto `cachyos-7.3.8-1`
  (`6cbeb8c5e34e`, matching the live `linux-cachyos 7.3.8-1` package). All 5
  patches apply with zero fuzz and all 12 linked `.o` units (13 touched `.c`
  files in `kernel/sched/Makefile`) compile with Clang 23.1.5 (`LLVM=1`,
  ThinLTO, 0 warnings); not booted.
- USB HID minimum-interval polling (`kernel/usb-hid-poll/cachyos-7.3/`) is
  rebased onto `cachyos-7.3.8-1` (`6cbeb8c5e34e`), with its standalone QEMU VM
  harness; all 3 touched objects compile cleanly (Clang 23.1.5, 0 warnings).
- The TJ `for-next` track is refreshed to `31f4eeaf9b7b` (2026-12-07, all 5
  patches apply with zero fuzz); `for-7.4` remains current at `1f5dde349ac2`.
- `scx_cake` release identity follows Arch/CachyOS `scx-scheds 1.1.5-1` (Cake
  `1.4.3-exp`), and the nightly identity follows `RitzDaCat/scx_cake-nightly`
  to `2b867d9ceeb9` (Cake `1.4.6-exp`).
- `wine-cachyos` and `proton-cachyos` are refreshed to `cachyos_11.0_release/dev`
  (`c7da0b130ec9` / `b3f5084f63c5`, 2026-12-07; all 8 Wine patches apply with
  zero fuzz).
- KWin is on `6.8.4` (revision 42, 9 consolidated subsystem patches),
  supporting both Arch (`6.8.4-1`) and CachyOS (`6.8.4-1.1`) via dynamic
  `pkgrel`, using root-owned `/etc/kwin-latency/allowed-kernel` with
  `./bin/kwin-latencyctl regate` (no KWin rebuild needed on kernel updates),
  replacing remaining hardcoded timing constants and polling loops across
  `0003`/`0005`/`0007`/`0009` (revs 38–40), and adding the direct-scanout-first
  compositor engine (revs 41–42): NVIDIA vendor plane Lite + full ICtCp TMO
  hardware offload, `PreferAccuracy` PQ VSS offload, MHC2 ICC split offload,
  multi-monitor dedicated per-CRTC hardware overlays with FP16 linear blending,
  per-output effect direct-scanout scoping, opaque fullscreen normalization,
  sub-0.01 px fractional `sourceRect` epsilon, proactive sticky dmabuf scanout
  tranches, zero-overhead GL/scene/color-pipeline bypass, and steady-state
  `DrmPipeline::testPresent()` caching while keeping
  `nvidia_drm.color_pipeline=0` / `KWIN_DRM_USE_COLOR_PIPELINE=0`, passing all
  patched C++ Qt and Python tests.
- There is no published CachyOS 7.4 tag yet.

See the [compatibility matrix](compatibility/) and the
[kernel test tracks](kernel/).

## Risks

| Area | Worst case |
| --- | --- |
| Kernel | scheduler and wake-path changes: no boot, a freeze or a crash; unsaved work is lost |
| Compositor | black screen, no desktop |
| Audio and tools | audio dropouts, a crashing daemon, a broken overlay |
| Whole collection | not reviewed upstream as a whole; tested so far only on a Ryzen 7 9800X3D with an RTX 4090; no warranty: if it breaks, go back to stock |

Before you test, make sure that:

- a stock kernel is in your boot menu, or the stock package is in your
  package cache, and you have tried going back to it ([TESTING.md](TESTING.md));
- your work is saved and backed up;
- this is not a work machine or one you need tomorrow.

## Patch sets

| Area | Patch set | Base | In short | Status |
| --- | --- | --- | --- | --- |
| Kernel | [sched-ext 7.3](kernel/sched-ext/cachyos-7.3/) | CachyOS 7.3.8-1 | bitops, lean idle, direct DSQ index, wake signals | series.all applies and all 12 linked `.o` units (13 touched `.c` files) compile on 7.3.8-1; not booted or measured |
| Kernel | [usb-hid-poll 7.3](kernel/usb-hid-poll/cachyos-7.3/) | CachyOS 7.3.8-1 | service HID interrupt endpoints at minimum bus interval (1 ms FS / 125 us HS) | applies and all 3 touched objects compile on 7.3.8-1; standalone QEMU VM harness included (not booted on 7.3.8-1) |
| Kernel | [TJ development tracks](kernel/sched-ext-tj/) | TJ for-7.4 (`1f5dde34`) and for-next (`31f4eeaf`) | the same four features on upstream development | applies with zero fuzz; not booted |
| Kernel | [sched-ext upstream candidates](kernel/sched-ext/upstream/) | CachyOS 7.2.9-1 (archival) | the two measured wins (bitops kfuncs, lean idle), each standalone, for review | archival 7.2 snapshot; each applies and compiles alone; not for testers: no identity patch |
| Scheduler | [scx_cake release identity](scheduler/scx-cake/v1.4.3/) | scx-scheds 1.1.5, Cake 1.4.3 | Arch/CachyOS release source (already consumes kernel patches 1 and 4; falls back on stock kernels); identity patch only | applies with zero fuzz; refreshed series not built |
| Scheduler | [scx_cake nightly identity](scheduler/scx-cake/nightly/) | public scx_cake-nightly 2b867d9ceeb9, Cake 1.4.6 | post-1.4.3 Cake work; consumes kernel patches 1 and 4 (Cake >= 1.4.1 replaces Patch 2 with a private BPF idle word); falls back on stock kernels | applies with zero fuzz; refreshed series not built |
| Compositor | [kwin](compositor/kwin/) | KWin 6.8.4 (Arch `6.8.4-1` / CachyOS `6.8.4-1.1`) | the compositor wakes later and more precisely | 9 consolidated subsystem patches (rev 42) with installer, `regate`, policy switch, capture and rollback tools; C++ and Python tests pass; rev 42 booted and live-verified (zero-copy SDR-on-HDR direct scanout) on `7.3.8-1-cachyos` / NVIDIA `620.85.02`; no physical input-to-photon measurement yet |
| Audio | [goxlr-utility](audio/goxlr-utility/v1.2.4/) | v1.2.4 | no buffer allocation per sampler read | builds and `--version` verified (debug); not tested live with hardware |
| Wine | [wine](wine/cachyos-11.0-20261207/) | CachyOS Proton 11.0 dev 2026-12-07 (`c7da0b13`) | in-process raw mouse input; render audio paced by the PipeWire graph; shorter XAudio2 output queue | rebased onto `c7da0b13`; all 8 patches apply cleanly; earlier base measured with synthetic harnesses |
| Proton | [proton-cachyos build](proton/proton-cachyos/cachyos-11.0-20261207/) | proton-cachyos dev `b3f5084f` | builds a Steam Proton package with the Wine set | updated for `b3f5084f` / Wine `c7da0b13`; not yet rebuilt on this base |
| Tools | [mangohud](tools/mangohud/v0.8.4/) | v0.8.4 | control socket fixes | patches 1-2 in daily use on the author's branch; 3-patch set applies cleanly |

Status words: measured means numbers exist; shown means shown by reading
the source; not shown means there is no evidence yet. A patch that builds
is not a speedup.

## Layout

Each patch set has its own directory:

```
<area>/<component>/<base version or branch>/
    README.md    one section per patch
    series       default apply order (series.<name>: opt-in variants)
    base.json    exact public source identity
    base.sha256  pristine hashes of the touched files
    0001-*.patch
    NNNN-identify-experimental-build.patch
```

Every series ends with an identity patch, so a patched build says what it
is: uname -r, --version or the overlay ends in -exp. KWin marks its package
description and experiment revision instead. See
[Know what you are running](TESTING.md#know-what-you-are-running).

Each patch description says what it changes, why, the expected result and
how to test it; kernel sets add compatibility and known issues. Each README
has a test history: version, machine, and how far it got (applies,
compiles, boots, daily use, measured).

The `sched_ext` kernel patches are developed as commits on the `exp/*` branches
of [RitzDaCat/linux-exp](https://github.com/RitzDaCat/linux-exp), a fork of
CachyOS/linux, and exported here with `scripts/export_series.py`.

Distributions and scripts should read [index.json](index.json), not folder
names. Each entry gives component, version, path, current (the newest set
of that component), base (repository and commit or tag, or archive and
SHA-256) and series (patch lists in apply order). `kernel/sched-ext/upstream/`,
`kernel/sched-ext/research/`, `kernel/usb-hid-poll/vm/`, and
`proton/proton-cachyos/` are not patch sets and are not listed. Whether a set
still fits the current distribution or development source is recorded in
[compatibility/targets.json](compatibility/targets.json).

```bash
jq -r '.sets[] | select(.component == "kernel/sched-ext" and .current) | .path' index.json
```

## Start testing

1. Pick a patch set and read its known issues.
2. Read [TESTING.md](TESTING.md) and try your rollback first.
3. Get the exact public source the set names as its base.
4. Check, apply and build, then verify the -exp identity and that the
   feature is active.
5. File a Test result or a Bug / regression issue.

For the kernel, scheduler, audio and MangoHud sets, from the root of this
collection:

```bash
scripts/apply.sh <patch-set-directory> <source-directory> --check
scripts/apply.sh <patch-set-directory> <source-directory>
```

apply.sh needs Bash, Git, GNU patch and coreutils. It checks the touched
files against base.sha256 and test-applies the whole series first, with no
fuzzy matching. Its temporary copies hold only the touched files and are
removed on exit. Use a source tree you can throw away: a write failure
during the final apply can leave partial changes.

New `sched_ext` kernel ports apply the identity patch only by default while
boot tests are pending. Pass `--series series.all` for every feature.
(`kernel/usb-hid-poll/cachyos-7.3/` applies all 3 patches in its default
`series`.)

For KWin, follow its [bundled guide](compositor/kwin/v6.8.4/TESTING.md) and
use its installer, which keeps the install and recovery checks.

For Wine, use the [Proton build recipe](proton/proton-cachyos/cachyos-11.0-20261207/),
which applies the set and packages Proton for Steam.

## Rules for this repo

- Everything these experiments need lives here; tester steps never depend
  on a private repo.
- One directory per area, component and base version; a new base gets a
  new directory.
- Only current candidates are kept; older versions live in git history.
- Patches are exported with git format-patch or git diff --binary, with the
  base and source identity recorded. Context is regenerated from matching
  source; patch bodies are never edited by hand.
- Each project's installer, verification and rollback tools are included.
- Upstream licenses and attribution are kept ([LICENSING.md](LICENSING.md)).

[CONTRIBUTING.md](CONTRIBUTING.md) covers refreshing patches, validation and
upstream evidence. Report results and bugs as described in
[TESTING.md](TESTING.md#reporting).
