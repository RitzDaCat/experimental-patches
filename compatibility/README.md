# Current CachyOS and upstream test targets

Checked 2026-12-07 against public package listings and exact source
identities. CachyOS kernel ports are current on `7.3.8-1` (`6cbeb8c5e34e`),
KWin is at revision 40 on `6.8.4` (`6.8.4-1` Arch / `6.8.4-1.1` CachyOS), and
all 10 targets (including rolling `for-next`, `scx_cake-nightly`, and
`wine-cachyos`) are current. `current` in `index.json` means
the newest series in this collection; whether it fits the current distribution
is tracked here.

| Target ID | Source | Selected series | Result |
| --- | --- | --- | --- |
| `cachyos` | CachyOS `7.3.8-1`, `6cbeb8c5e34e` | [7.3 `series.all`](../kernel/sched-ext/cachyos-7.3/) | Strict apply; all 12 linked `.o` units (13 touched `.c` files in `kernel/sched/Makefile`) compile (Clang 23.1.5, 0 warnings) |
| `tj-7-4` | TJ `for-7.4`, `1f5dde349ac2` | [for-7.4 `series.all`](../kernel/sched-ext-tj/for-7.4/) | Strict apply; affected objects compile with proxy execution off/on |
| `tj-sched-ext` | TJ `for-next`, `31f4eeaf9b7b` | [for-next `series.all`](../kernel/sched-ext-tj/for-next/) | Strict apply (all 5 patches apply with zero fuzz on refreshed `31f4eeaf`) |
| `usb-hid-poll` | CachyOS `7.3.8-1`, `6cbeb8c5e34e` | [7.3 `series`](../kernel/usb-hid-poll/cachyos-7.3/) | Strict apply; all 3 touched objects compile (Clang 23.1.5, 0 warnings) |
| `scx-cake` | Cake `1.4.3` in scx-scheds `1.1.5-1` | [Release identity](../scheduler/scx-cake/v1.4.3/) | Strict apply; Cargo manifest/lockfile identity matches `1.4.3-exp` |
| `scx-cake-nightly` | Public nightly `2b867d9ceeb9`, Cake `1.4.6` | [Nightly identity](../scheduler/scx-cake/nightly/) | Public pin refreshed; strict apply (`1.4.6-exp`) |
| `kwin` | `6.8.4-1.1` (CachyOS) / `6.8.4-1` (Arch) | [v6.8.4](../compositor/kwin/v6.8.4/) | Strict apply (9 consolidated patches, rev 40); patched KWin compiles and C++ + Python tests pass |
| `goxlr` | Package `1.2.4-3`, source `v1.2.4` | [v1.2.4](../audio/goxlr-utility/v1.2.4/) | Current source; complete series applies |
| `wine-cachyos` | Branch `cachyos_11.0_release/dev`, `c7da0b130ec9` | [11.0 dev 2026-12-07](../wine/cachyos-11.0-20261207/) | Strict apply on fresh `c7da0b13` source (pinned by proton-cachyos `b3f5084f`); earlier base measured with synthetic harnesses |
| `mangohud` | Package `0.8.4-1.1`, source `v0.8.4` | [v0.8.4](../tools/mangohud/v0.8.4/) | Current source; complete series applies |

There is no published CachyOS 7.4 tag in this pass. TJ's `for-7.4` is an explicit
development target whose Makefile still reports `7.3.0-rc1`. See the
[kernel guide](../kernel/) for port changes, build commands and remaining gates.
No refreshed kernel was fully linked, installed, booted, activated or benchmarked.
Earlier measurements apply to their recorded versions only.

Both `scx_cake` release (`1.4.3`, `scx v1.1.5`) and nightly (`1.4.6`) include
the kernel Patch 1 (native bitops) and Patch 4 (wake signals) consumers;
neither consumes Patch 2 (Cake >= 1.4.1 uses a private BPF idle word instead of
`SCX_OPS_LEAN_IDLE`). New `sched_ext` kernel ports default to identity only;
target audits explicitly select `series.all` (while `usb-hid-poll` defaults to
all 3 patches in `series`).

## Repeat the pass

[`targets.json`](targets.json) records exact source identities, public tracking
refs/packages, pristine touched-file hashes, absent files, selected series and
patch hashes.

```bash
# From this collection's root:
python3 scripts/check_compatibility.py --list
python3 scripts/check_compatibility.py --updates \
    --output artifacts/check-compatibility/updates.json
python3 scripts/check_compatibility.py cachyos /path/to/cachyos-7.3.8-1 \
    --output artifacts/check-compatibility/cachyos.json
python3 scripts/check_compatibility.py tj-7-4 /path/to/tj-for-7.4 \
    --output artifacts/check-compatibility/tj-7-4.json
python3 scripts/check_compatibility.py tj-sched-ext /path/to/tj-for-next \
    --output artifacts/check-compatibility/tj-sched-ext.json
```

`--updates` exits 1 when a tracking pin moved, a source could not be checked,
or a target requires a port. Exit 0 means tracking
pins match and every target records application support; it is not a build or
runtime certificate. Multiple package versions on a mirror require review.

Source checks require pristine matching source. They verify its own Git HEAD
when present, every file hash and every expected absent file. Verify release
archive checksums before extraction. Only touched files are copied into
automatically deleted temporary directories; supplied sources are unchanged.

Reports contain `stack` (ordered selected series; failure blocks later entries)
and `isolated_pristine_probes` (every applicable patch attempted on a fresh copy).
Dependent patches can fail isolated probes despite a passing full stack; those
probes are diagnostic. Explicit `upstream`/`superseded` entries retain reasons.
No fuzzy retry or partially applied patch counts as success. Exit codes: 0 =
stack applies; 1 = incompatible; 2 = invalid input/source. Keep reports, logs,
configs and build receipts under gitignored `artifacts/check-compatibility/`.

## Source authority

- Kernel: [CachyOS 7.3.8-1 source](https://github.com/CachyOS/linux/tree/cachyos-7.3.8-1), [release](https://github.com/CachyOS/linux/releases/tag/cachyos-7.3.8-1), [znver4 packages](https://mirror.cachyos.org/repo/x86_64_v4/cachyos-znver4/).
- TJ: [canonical source](https://git.kernel.org/pub/scm/linux/kernel/git/tj/sched_ext.git/) and [kernel.googlesource mirror](https://kernel.googlesource.com/pub/scm/linux/kernel/git/tj/sched_ext/). Branches and commits are explicit; default `master` is not substituted.
- KWin/MangoHud: [optimized packages](https://mirror.cachyos.org/repo/x86_64_v4/cachyos-extra-znver4/), [KWin release](https://download.kde.org/stable/plasma/6.8.4/), [MangoHud v0.8.4](https://github.com/flightlessmango/MangoHud/tree/v0.8.4).
- GoXLR: [CachyOS packages](https://mirror.cachyos.org/repo/x86_64/cachyos/) and [v1.2.4](https://github.com/GoXLR-on-Linux/goxlr-utility/tree/v1.2.4).
- Wine: [wine-cachyos `cachyos_11.0_release/dev`](https://github.com/CachyOS/wine-cachyos/tree/cachyos_11.0_release/dev), the Wine pinned by [proton-cachyos `cachyos_11.0_release/dev`](https://github.com/CachyOS/proton-cachyos/tree/cachyos_11.0_release/dev).
- Scheduler: [CachyOS recipe](https://github.com/CachyOS/CachyOS-PKGBUILDS/blob/master/scx/scx-scheds/scx-scheds/PKGBUILD), [scx v1.1.5](https://github.com/sched-ext/scx/tree/v1.1.5), [public nightly](https://github.com/RitzDaCat/scx/tree/RitzDaCat/scx_cake-nightly).

On 2026-12-06 the znver4 mirror ships `linux-cachyos 7.3.8-1`, which matches
the published tag `cachyos-7.3.8-1`, the pinned source. Package releases without
a tag of their own are checked against the nearest tag before them.

## KWin

Revisions 38–40 eliminate remaining hardcoded timing constants, polling loops,
and hot-path lock contention across the 9 consolidated subsystem patches
(`0001`–`0009`) on KWin `6.8.4` (Arch `6.8.4-1` and CachyOS `6.8.4-1.1` carry
no distribution patches; input fixes `19404161` and `47f03822` and
`importScanoutBuffer` sync fd plumbing `4881e5cd` are part of upstream `6.8.4`).
Key rev 38–40 changes include: outlier-resistant `DrmCommitOverhead` and
interruptible `CLOCK_MONOTONIC` waits in `0005`; lowered adaptive floors
(`min(R/512, 10 us)` wake, `min(R/256, 20 us)` render), time-normalized windows,
`/2` wake decay, `500 ms` cold-wake budget, 4-frame triple-buffering exit,
16-sample trimmed-mean frame estimation, phase-free screencast
`VsyncSource::armInterval()`, 16-handle `EglContext` GL timer query pool with
non-blocking `GL_QUERY_RESULT_AVAILABLE`, and duplicate `glFlush()` /
`steady_clock::now()` removal in `0003`; FP16 HDR direct scanout with cursor
offload in `0007`; and event-driven `ppoll()` VRR cursor delay, lazy
`PreciseTimer` `fallbackTimer`, refresh-scaled `pageflipSlop`, direct
`earliestReadyTarget()` jumps, `EarlyBufferApply` with visible cursor on VRR,
single-surface `Transaction::apply()` sort skip, and split-lock
`LibInput::Connection` with immediate Wayland client flush in `0009`. The
patched KWin compiles and all patched C++ Qt and Python tests pass.

## Organization

Runnable sets have their own base/version directories, source metadata, hashes
and series. Research stays under `kernel/sched-ext/research/`, standalone
proposals under `kernel/sched-ext/upstream/`, TJ development under its
[test section](../kernel/sched-ext-tj/), and build/test helpers under
`proton/proton-cachyos/` and `kernel/usb-hid-poll/vm/`.
For each port, export from matching pristine source, refresh target source/patch
hashes, run the complete selected series, then record `applies`. Build, full
link, boot, stability and performance remain separate gates. Regenerate
`index.json` with `python3 scripts/index.py`.
