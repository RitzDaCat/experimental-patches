# Testing

Check the [compatibility matrix](compatibility/) first. The CachyOS `7.3.8-1`
and TJ development `sched_ext` kernel ports apply and their touched objects
compile; they have not been booted or measured. Pass `--series series.all` for
all four `sched_ext` kernel features. The CachyOS `7.3.8-1`
[USB HID polling set](kernel/usb-hid-poll/cachyos-7.3/) applies all 3 patches
by default (`series`), compiles all 3 touched objects, and includes a
standalone QEMU VM harness; `7.3.8-1` has not been booted on bare metal. The
KWin bundle targets `6.8.4` (revision 44, matching Arch `6.8.4-1` or CachyOS
`6.8.4-1.1`); it applies cleanly, compiles, and passes its patched C++ and
Python tests.

## Before you start

- Kernel: keep your stock kernel installed and in the boot menu. Boot it
  once to make sure it works before you install the patched one.
- Userspace (KWin, audio, tools): keep the stock package in your package
  cache so you can reinstall it offline.
- Give the patched build its own name (kernel `LOCALVERSION`, package
  identity or recorded build hash), so you can verify what you are running.
  Use the bundled KWin recipe's version policy rather than inventing a `pkgrel`
  that prevents normal distribution upgrades.
- Read the patch set's compatibility table. A successful build does not prove
  that its consumer exists or that the feature activated.

## Know what you are running

Every build from this collection identifies itself, so it cannot be mistaken
for the stock version. Check it after every install, update and reboot:

| Patch set | Check | Patched build | Stock build |
| --- | --- | --- | --- |
| Kernel | `make kernelrelease`, then `uname -r` after boot | Recorded target release with `-exp` (packaging/config may add other suffixes) | matching stock target without experiment identity |
| scx_cake release | `scx_cake --version`, `cat /sys/kernel/sched_ext/root/ops` | `scx_cake 1.4.3-exp...`, `cake_1.4.3_exp...` | no `exp` |
| scx_cake experimental nightly | same checks | `scx_cake 1.4.6-exp...`, `cake_1.4.6_exp...` | no `exp` |
| KWin | `pacman -Qi kwin`, `./bin/kwin-latencyctl status` | Description `KWin 6.8.4 latency experiment revision 44` | Description `An easy to use, but flexible, Wayland compositor` |
| GoXLR Utility | `goxlr-daemon --version`, daemon log | `goxlr-daemon 1.2.4-exp` | `goxlr-daemon 1.2.4` |
| Wine (CachyOS Proton) | `wine --version` with the Proton `files/bin/wine` | ends in `-exp (CachyOS)` | ends in ` (CachyOS)` without `-exp` |
| MangoHud | `mangohud --version`, overlay version line | `v0.8.4-exp` (`v0.8.4+-exp` from a patched git checkout) | `v0.8.4` |

KWin keeps the stock pacman version on purpose, so the next distribution
update replaces it normally; its description and `status` name the experiment.
The KWin kernel gate lives in root-owned `/etc/kwin-latency/allowed-kernel` and
must match the kernel you boot. When testing a new or patched kernel, approve
its release string once with `./bin/kwin-latencyctl regate --kernel <release>`
— no KWin rebuild is required.

## Testing fairly

- Change one thing at a time. Same game, same scene, same settings, same boot
  state for both runs.
- Define A and B precisely before starting. To isolate a kernel change, keep
  the same scheduler build and options in both arms. Comparing a new scheduler
  against another scheduler answers a different question.
- Warm up the game and shader cache first. Keep resolution, frame cap, VRR,
  compositor state, power settings and background workload the same.
- Use repeated A, B, B, A blocks or a recorded randomized order. This helps
  balance gradual drift such as heat; it does not remove all variability.
- Where a patch has an off switch (listed in its README), compare on and off
  within the same boot, and verify its reported state in both arms. Include a
  real stock-source control where the off switch leaves other patched code active.
- One run is not a result. Repeat until the difference is larger than the
  run-to-run spread.
- Record a primary metric before looking at results, retain every valid run,
  and report exclusions with reasons. Compare paired runs and their spread;
  do not treat thousands of correlated frames as independent experiments.
- Kernel callback savings, compositor timing and game frame times are separate
  outcomes. Input-to-photon claims need a physical measurement.

## Reporting

Use the Test result issue form for gains, no difference, regressions and
application/build-only results. Use Bug / regression for failures. Include:

- this collection's commit (`git rev-parse HEAD`), patch set, selected `series`,
  patch filenames, any local changes, and the `-exp` identity check above;
- upstream source tag/commit, compiler, build command and active package or
  kernel identity;
- `uname -r` and your distribution;
- CPU, GPU and driver version;
- scheduler version/build hash and arguments, desktop/session, refresh rate,
  VRR/frame cap, game/Proton versions, and the feature's active/off evidence;
- what you ran and how you measured it (tool, duration, number of runs);
- the numbers for both arms, or the crash log (`journalctl -b -1 -k` for a
  kernel crash from the previous boot).

For gaming comparisons, attach the original frame-time logs and per-run
summaries when possible. Report average FPS, 1% and 0.1% lows, and representative
central and tail frame times (p95, p99 and maximum), with units. Report small
latency changes in nanoseconds when the tool supports that resolution, alongside
percentages. Describe stutters, crashes, audio faults and other regressions even
if the primary metric improves. If a metric was not measured, say so.

Review attached logs for personal information before posting them publicly.

"No difference" is useful evidence. Reports are reviewed before being linked
from a patch set's test history table; missing provenance or raw data stays
explicitly marked. Positive reports support further investigation, not automatic
upstream acceptance. See [CONTRIBUTING.md](CONTRIBUTING.md#upstream-evidence).

## Going back

- Kernel: pick the stock kernel in the boot menu, then uninstall the
  patched one.
- Userspace: reinstall the stock package from your cache
  (`pacman -U /var/cache/pacman/pkg/<package>.pkg.tar.zst` on Arch).
- Proton: pick another Proton for the game in Steam, then run
  `proton/install.sh uninstall`.
