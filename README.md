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

Current pass, 2026-12-11:

- The CachyOS 7.3 `sched_ext` kernel set is rebased onto `cachyos-7.3.8-1`
  (`6cbeb8c5e34e`, matching the live `linux-cachyos 7.3.8-1` package). All 5
  patches apply with zero fuzz and all 12 linked `.o` units (13 touched `.c`
  files in `kernel/sched/Makefile`) compile with Clang 23.1.5 (`LLVM=1`,
  ThinLTO, 0 warnings); not booted.
- USB HID minimum-interval polling (`kernel/usb-hid-poll/cachyos-7.3/`) is
  rebased onto `cachyos-7.3.8-1` (`6cbeb8c5e34e`), with its standalone QEMU VM
  harness; all 3 touched objects compile cleanly (Clang 23.1.5, 0 warnings).
- **New — xHCI configurable interrupter moderation**
  (`kernel/usb-xhci-imod/cachyos-7.3/`) targets `cachyos-7.3.8-1`
  (`6cbeb8c5e34e`), adding `xhci_hcd.imod_ns` (default `-1` preserving stock
  `40,000 ns` PCI moderation) and a per-controller live runtime sysfs attribute
  `/sys/bus/pci/devices/<bdf>/imod_ns` covering both `xhci_pci` and
  `xhci-pci-prom21`. Applies with zero fuzz and compiles cleanly with `-Werror`
  (Clang 23.1.5, `LLVM=1`, ThinLTO, 0 warnings) across `xhci.o`, `xhci-mem.o`,
  `xhci-pci.o`, and `xhci-pci-prom21.o`; not booted yet.
- The TJ `for-next` track is refreshed to `31f4eeaf9b7b` (2026-12-07, all 5
  patches apply with zero fuzz); `for-7.4` remains current at `1f5dde349ac2`.
- `scx_cake` release identity follows Arch/CachyOS `scx-scheds 1.1.5-1` (Cake
  `1.4.3-exp`), and the nightly identity follows `RitzDaCat/scx_cake-nightly`
  to `2b867d9ceeb9` (Cake `1.4.6-exp`).
- **`wine-cachyos` (26 patches, `r11`) + `proton-cachyos` (`r11`) + `graphics/`
  (`dxvk`, `dxvk-low-latency`, `vkd3d-low-latency`)**: built, installed, and
  A/B-measured locally (`proton-cachyos-ritzcustom-11.0-20261207-r6` through
  `r8`, Zen 5, zero warnings). Covers hardware-detected PipeWire/FAudio short
  periods (`0007`–`0009`), Wayland fullscreen minimize deferral & activation
  token caching (`0010`–`0011`), `clock_nanosleep` + `PR_SET_TIMERSLACK=1`
  (`0012`), stripping `gameoverlayrenderer.so` from `wineserver` only (`0013`),
  in-process `ppoll()` for `ws2_32` `select()`/`WSAPoll()` (`0014`), Wayland
  input & clipped-mouse IPC skipping (`0015`), queue-mask preservation +
  zero-timeout `MsgWait` + `input_shm` cursor fast paths (`0016`), pointer-lock
  click/clip fixes (`0017`), server `QS_HARDWARE` guard & manual-event cache
  (`0018`), and `RIM_TYPEKEYBOARD` in-process lockless `rawinput_ring` +
  `QS_KEY`/HKL/`ImmProcessKey` hot-path optimizations (`0019`).
- **KWin is on `6.8.4` revision 44 (11 consolidated subsystem patches)**,
  supporting both Arch (`6.8.4-1`) and CachyOS (`6.8.4-1.1`) via dynamic
  `pkgrel`, root-owned `/etc/kwin-latency/allowed-kernel` with `regate`,
  NVIDIA vendor plane Lite + full ICtCp TMO hardware offload (`0006`–`0007`),
  validated `testPresent()` cache (`0008`), `EarlyBufferApply` (`0009`),
  1-object/1-property `FB_ID` delta commits + `ImmediateDispatchScope` + opt-in
  NVIDIA `IN_FENCE_FD` (`0010`, rev 43), and zero-alloc 8 kHz libinput/Wayland
  input dispatch (`eventfd` wakeup, pre-reserved vectors, lazy `IdleDetector`,
  `equal_range()`, pointer-lock hit-test bypass) + `DirectScanoutFirst` async
  hardware cursor `TEST_ONLY` cache (`0011`, rev 44), passing `17/17` mock-DRM,
  `3/3` colorspace, `9/9` safety-margin, and `111/111` Python tests with zero
  compiler warnings.
- There is no published CachyOS 7.4 tag yet.

See the [compatibility matrix](compatibility/) and the
[kernel test tracks](kernel/).

## End-to-end latency stack

```mermaid
flowchart LR
    HW["8 kHz USB Mouse / Keyboard"] --> XHCI["Kernel: usb-hid-poll + usb-xhci-imod (0 ns IMOD vs 40,000 ns stock)"]
    XHCI --> KWIN["KWin 6.8.4 Rev 44 (0001-0011): eventfd + zero-alloc 8 kHz dispatch + lazy IdleDetector"]
    KWIN --> WINE["Wine / Proton r11 (0001-0026): in-process rawinput_ring (mouse+kbd) + zero-IPC MsgWait/Peek/cursor/socket"]
    WINE --> GFX["DXVK / dxvk-low-latency / vkd3d-low-latency: adaptive sleep-overshoot pacer + MAD outlier filter"]
    GFX --> SCAN["KWin Direct Scanout (0006-0011): NV_PLANE_* offload + cached testPresent/cursor + 1-prop FB_ID delta commit"]
    SCAN --> DISP["Display Panel"]
```

## Key verified findings

All latency figures below are measured in nanoseconds (with milliseconds where helpful); status distinguishes live gameplay/synthetic A/B measurements from automated unit/compile checks.

| Layer | Workload / Check | Baseline | Patched | Delta / Status |
| --- | --- | --- | --- | --- |
| Proton/Wine (`r7` vs `r6`, live DX12 Warframe) | `wineserver` CPU / vol_cs steady gameplay | `74,350,000 ns/s` / `49,213` vol_cs/s | `4,027,012 ns/s` / `2,394` vol_cs/s | **`-94.6%` CPU / `-95.1%` vol_cs** (live) |
| Proton/Wine (`r7` vs `r6`, live DX12 Warframe) | `wineserver` CPU / vol_cs active `69-85%` GPU combat | `74,350,000 ns/s` / `49,213` vol_cs/s | `15,634,220 ns/s` / `7,014` vol_cs/s | **`-79.0%` CPU / `-85.7%` vol_cs** (live) |
| Proton/Wine (`r8` vs `r7`, isolated zero-contention A/B) | `wineserver` total CPU / vol_cs across full suite | `230,000,000 ns` / `222,056` vol_cs | `20,000,000 ns` / `18,716` vol_cs | **`-91.3%` CPU / `-91.6%` vol_cs** |
| Proton/Wine (`r8` vs `r7`, `0016`) | Alternating `MsgWait(0, QS_ALLINPUT)` + `PeekMessage` p50 / p99 | `4,200` / `4,700 ns` | `300` / `300 ns` | **`-3,900 ns` p50 (`-92.9%`)** / `-4,400 ns` p99 |
| Proton/Wine (`r8` vs `r7`, `0016`) | `GetCursor()` + no-op `SetCursor()` p50 / p99 | `3,300` / `3,600 ns` | `100` / `200 ns` | **`-3,200 ns` p50 (`-97.0%`)** / `-3,400 ns` p99 |
| Proton/Wine (`r8` vs `r7`, `0016`–`0019`) | `SendInput` keydown+keyup + `WM_INPUT` + `WM_KEY*` pair p50 / p99 | `23,700` / `25,700 ns` | `16,900` / `20,200 ns` (`18,400` / `23,600 ns` ring off) | **`-6,800 ns` p50 (`-28.7%`)** / `-5,500 ns` p99 |
| Proton/Wine (`r7`, `0014`) | `ws2_32` `select(0)` / `WSAPoll(0)` p50; `select(50 us)` p99 | `4,800-5,200 ns`; `307,000 ns` | `200 ns`; `81,200 ns` | **`-96%` p50**; **`-73.6%` p99** |
| Proton/Wine (`r6`, `0007`–`0009`, `0012`) | `NtDelayExecution(500 us)` p50; `xaudio2_9.dll` queue | `52,000 ns`; `30,000,000 ns` | `10,800 ns`; `5,333,200 ns` | **`-41,200 ns` timer**; **`-24,666,800 ns` audio** (0 underruns) |
| KWin `6.8.4` Rev 44 (`0001`–`0011`) | Mock-DRM, color, safety-margin, Python & overlay suites | Stock KWin `6.8.4` | Rev 44 (`kwin 6.8.4-1.1`) | **`17/17` DrmTest**, `3/3` Colorspaces, `9/9` SafetyMargin, `111/111` Python, 94 overlay files, 0 warnings (no physical input-to-photon measurement yet) |
| Kernel `usb-xhci-imod` (`cachyos-7.3.8-1`) | Strict apply + Clang 23.1.5 ThinLTO `-Werror` compile | Fixed `40,000 ns` PCI `IMODI` | Configurable `0..16,383,750 ns` (`xhci_hcd.imod_ns` + per-PCI sysfs) | Compiles cleanly across `xhci.o`, `xhci-mem.o`, `xhci-pci.o`, `xhci-pci-prom21.o` (0 warnings; not booted yet) |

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
| Kernel | [usb-xhci-imod 7.3](kernel/usb-xhci-imod/cachyos-7.3/) | CachyOS 7.3.8-1 | configurable xHCI `IMODI` via `xhci_hcd.imod_ns` boot param and per-PCI-controller `imod_ns` sysfs attribute | applies with zero fuzz; `xhci.o`, `xhci-mem.o`, `xhci-pci.o`, and `xhci-pci-prom21.o` compile with `-Werror` (Clang 23.1.5, 0 warnings); not booted yet |
| Kernel | [TJ development tracks](kernel/sched-ext-tj/) | TJ for-7.4 (`1f5dde34`) and for-next (`31f4eeaf`) | the same four features on upstream development | applies with zero fuzz; not booted |
| Kernel | [sched-ext upstream candidates](kernel/sched-ext/upstream/) | CachyOS 7.2.9-1 (archival) | the two measured wins (bitops kfuncs, lean idle), each standalone, for review | archival 7.2 snapshot; each applies and compiles alone; not for testers: no identity patch |
| Scheduler | [scx_cake release identity](scheduler/scx-cake/v1.4.3/) | scx-scheds 1.1.5, Cake 1.4.3 | Arch/CachyOS release source (already consumes kernel patches 1 and 4; falls back on stock kernels); identity patch only | applies with zero fuzz; refreshed series not built |
| Scheduler | [scx_cake nightly identity](scheduler/scx-cake/nightly/) | public scx_cake-nightly 2b867d9ceeb9, Cake 1.4.6 | post-1.4.3 Cake work; consumes kernel patches 1 and 4 (Cake >= 1.4.1 replaces Patch 2 with a private BPF idle word); falls back on stock kernels | applies with zero fuzz; refreshed series not built |
| Compositor | [kwin](compositor/kwin/) | KWin 6.8.4 (Arch `6.8.4-1` / CachyOS `6.8.4-1.1`) | adaptive wake/render scheduling, NVIDIA vendor plane direct scanout, 1-prop `FB_ID` delta commits, zero-alloc 8 kHz input & cursor test cache | 11 consolidated subsystem patches (rev 44) with installer, `regate`, policy switch, capture and rollback tools; `17/17` mock-DRM, `3/3` colorspace, `9/9` safety-margin, and `111/111` Python tests pass (0 warnings); rev 42 live-verified for zero-copy SDR-on-HDR direct scanout on `7.3.8-1-cachyos` / NVIDIA `620.85.02`; no physical input-to-photon measurement yet |
| Audio | [goxlr-utility](audio/goxlr-utility/v1.2.4/) | v1.2.4 | no buffer allocation per sampler read | builds and `--version` verified (debug); not tested live with hardware |
| Wine | [wine](wine/cachyos-11.0-20261207/) | CachyOS Proton 11.0 dev 2026-12-07 (`c7da0b13`) | 26 patches (`r11`): in-process timer reads, cheaper locks that wait briefly before sleeping, cheaper file lookups, Steam overlay input on Wayland, in-process raw mouse & keyboard ring, queue-mask/MsgWait/cursor zero-IPC fast paths, in-process socket `ppoll()`, `wineserver` overlay strip, PipeWire graph-paced/short-period audio, `clock_nanosleep` timers, Wayland minimize/token fixes | built, installed, and measured in `r6`–`r8` (live Warframe PMU `-79%` to `-94.6%` `wineserver` CPU; isolated `r8` vs `r7` `-91.3%` `wineserver` CPU, `-92.9%` alternating wait/peek, `-97.0%` cursor, `-28.7%` kbd pair) |
| Graphics | [dxvk](graphics/dxvk/ac01fcec/), [dxvk-low-latency](graphics/dxvk-low-latency/f1a4d403/), [vkd3d-low-latency](graphics/vkd3d-low-latency/da999d4e/) | Proton 11.0 submodules (`ac01fcec`, `f1a4d403`, `da999d4e`) | adaptive self-measured sleep-overshoot calibration, exact nanosecond refresh, zero-alloc quantile ring, `median + 3 * MAD` outlier rejection, bug fixes | built and shipped inside `proton-cachyos-ritzcustom-11.0-20261207-r6` through `r8` |
| Proton | [proton-cachyos build](proton/proton-cachyos/cachyos-11.0-20261207/) | proton-cachyos dev `b3f5084f` | builds a Steam Proton package with all 5 patch sets (Proton wrapper, Wine 0001–0026, DXVK, dxvk-low-latency, vkd3d-low-latency) | built, SHA-512 verified, installed, and measured (`r6`–`r8`, zero compiler warnings) |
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
