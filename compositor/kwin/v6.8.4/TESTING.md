# Testing guide

This is the complete tester path: install, verify, activate, compare, report,
and get out safely. Each step names the exact command.

## What you are testing

A patched KWin that wakes later and more precisely, so a frame carries fresher
input. No input-to-photon improvement has been measured yet; your report is
how that gap closes. A null result is data -- report "no difference" as readily
as an improvement. The claims table is in
[docs/SCHEDULING_MODEL_AND_CLAIMS.md](docs/SCHEDULING_MODEL_AND_CLAIMS.md).

## Requirements

- An Arch-based system whose repository KWin is 6.8.4, with Plasma on Wayland.
- `makepkg` with the `base-devel` group, and `pacman-contrib` (for
  `checkupdates`). `makepkg` installs the missing KWin build dependencies.
- A tested way back: the install refuses to run without a stock `kwin` package
  in the pacman cache, and stashes a copy in `artifacts/rollback/`.

## Install

A read-only look at the machine first. It changes no system state.

```bash
./bin/kwin-latencyctl status
```

Then build and install in one pass:

```bash
./install.sh
```

Reboot afterwards. A Wayland compositor cannot be replaced in place.

The policy ships enabled. The compositor you reboot into runs every behaviour,
as long as `/etc/kwin-latency/allowed-kernel` matches the kernel you boot. To
return to stock behaviour, run `./bin/kwin-latencyctl disable`, or set one
behaviour's key in the kwinrc `[LatencyExperiment]` group to `false`.

## Verify before you measure

```bash
./bin/kwin-latencyctl status
```

Read two lines, every time, and again after any system update:

- `Kernel gate:` must say it matches the running kernel. On a mismatch every
  patch is inert and any measurement is meaningless; run
  `./bin/kwin-latencyctl regate` (no KWin rebuild needed) and log out/in. A
  pacman hook also warns when a kernel or kwin update breaks this.
- `Opt-in (kwinrc):` says whether the policy is on right now.

## Switch it for the whole session

```bash
./bin/kwin-latencyctl disable
```

```bash
./bin/kwin-latencyctl enable
```

Both apply live through the compositor's config watcher -- no logout for
timing, scanout, tearing, or early-apply policies (CRTC `NvidiaOutputLut`
attachment is chosen at KWin startup, so switching between stock `GAMMA_LUT`
and `NV_CRTC_REGAMMA_*` takes effect on the next login). `enable` is the single
reviewed policy; there are no tuning knobs to sweep.

## Switch it per game from Steam

The package installs `kwin-latency-game` to `/usr/bin`. To run one game on
stock behaviour, set its launch options to:

```text
kwin-latency-game --off -- %command%
```

The policy turns off when the title starts and the previous state returns when
it exits, crash included. After `disable`, `kwin-latency-game -- %command%`
turns it on for one title instead. Two limits: a SIGKILL of the wrapper itself
skips the restore (`status` shows it, `enable` or `disable` sets it), and
Flatpak Steam cannot see the wrapper -- use native Steam, or prefix with
`flatpak-spawn --host`.

## Run a fair comparison

1. Pick one game scene you can repeat, with a fixed FPS cap and fixed display
   settings.
2. Play it with the policy disabled, then enabled, in the same session.
   `enable` and `disable` are live, so nothing else changes between runs.
3. Do not change monitor mode, HDR, VRR, or the game's settings between runs.
4. Note what you felt before you look at any numbers. Swapping the order of
   runs between sessions guards against expectation.

Optional evidence to attach:

```bash
./bin/kwin-latencyctl snapshot mytest
```

With capture staged (`capture-on`, then a fresh login), `trace mytest` also
records a 10 second timing window, then samples every GPU for 10 seconds:
amdgpu, i915, xe and nouveau from their sysfs files, NVIDIA with
`nvidia-smi`. Its percentiles are nearest rank, so each p99 is a frame or
event that really happened.

> [!CAUTION]
> Snapshots collect USB device lists, monitor EDID data, and package state.
> Those can carry device serial numbers and your hostname. Read the files and
> remove what you do not want public before attaching them.

## Report

Open a **Test result** issue for results, good or bad. Open a **Bug / regression**
issue for anything that failed to build, install, or roll back. Both templates
ask for the `status` output; paste it unedited.

## If something breaks

Three exits, from mildest to full removal:

```bash
./bin/kwin-latencyctl disable    # stock policy values, live immediately
./bin/kwin-latencyctl rollback   # restore signed repository KWin (reboot)
```

If the desktop will not start at all: switch to a text console with
`Ctrl+Alt+F3`, log in, and run:

```bash
sudo pacman -U "$(ls -t /var/cache/pacman/pkg/kwin-[0-9]*.pkg.tar.* | grep -v '\.sig$' | head -n 1)"
```

If `pacman-conf CacheDir` names another directory, use that one instead.

Then reboot. If the cache is empty, use the copy the installer stashed in the
repo's `artifacts/rollback/` directory instead.
