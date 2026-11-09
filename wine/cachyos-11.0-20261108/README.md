# wine: CachyOS Proton 11.0 dev 2026-11-08

Patches for the Wine in [CachyOS Proton](https://github.com/CachyOS/wine-cachyos):
a raw mouse input path that skips wineserver, render audio paced by the
PipeWire graph, and a build fix for large XFS filesystems.

| # | Patch | In short | Status |
| --- | --- | --- | --- |
| 1 | [server-Regenerate-protocol-files](0001-server-Regenerate-protocol-files.patch) | Bring the generated protocol files in line with the base's `protocol.def` | Needed by 3 |
| 2 | [winewayland-Send-raw-mouse-motion-before-the-legacy-](0002-winewayland-Send-raw-mouse-motion-before-the-legacy-.patch) | Raw motion is queued before the cursor move | Part of the measured ring |
| 3 | [server-Publish-the-number-of-background-raw-mouse-re](0003-server-Publish-the-number-of-background-raw-mouse-re.patch) | wineserver shares how many processes take background raw mouse input | Part of the measured ring |
| 4 | [win32u-Deliver-raw-mouse-input-in-process-when-the-f](0004-win32u-Deliver-raw-mouse-input-in-process-when-the-f.patch) | Raw mouse input goes through an in-process ring | Measured: p50 14.0-17.4 to 7.3-7.6 us |
| 5 | [winepipewire.drv-Pace-render-streams-by-the-graph](0005-winepipewire.drv-Pace-render-streams-by-the-graph.patch) | Render padding follows the PipeWire graph clock | Measured: 29.9-37.1 ms to 30.0 ms |
| 6 | [sfnt2fon-Read-the-font-file-before-passing-it-to-Fre](0006-sfnt2fon-Read-the-font-file-before-passing-it-to-Fre.patch) | The i386 build can read fonts whose inode number needs 64 bits | Run in the SDK container: same output as stock |
| 7 | [identify-experimental-build](0007-identify-experimental-build.patch) | Build string ends in `-exp` | Built: `wine --version` reads `wine-11.0-exp (CachyOS)` |

## Before you start

- Base: `CachyOS/wine-cachyos` branch `cachyos_11.0_release/dev` at
  `a872ee855be147e3f5ecf71a56ef8c97da6fafaf`, the Wine pinned by
  `CachyOS/proton-cachyos` `cachyos_11.0_release/dev` at `0dc50634`.
  Not a release. The set for the 20261015 release is in this collection's
  Git history.
- License: LGPL-2.1-or-later, with the [Wine notice](LICENSE) and
  [license text](COPYING.LIB) retained.
- Build a Steam Proton package with the set: the
  [proton-cachyos build recipe](../../proton/proton-cachyos/cachyos-11.0-20261108/).
- Apply to a Wine tree only: `scripts/apply.sh wine/cachyos-11.0-20261108 /path/to/wine-cachyos`
- Patch 7 changes `configure.ac`: run `autoreconf -f` before `configure`
  (Proton's build does this itself).
- Verify: `wine --version` ends in `-exp (CachyOS)`.
- Keep the stock Proton install so you can switch back per game.

## Tested on

Newest first. Tester results get a row here too.

| Date | Base | How far | Machine | Result |
| --- | --- | --- | --- | --- |
| 2026-11-08 | a872ee855b | Built | Ryzen 7 9800X3D, RTX 4090, CachyOS 7.3.3, XFS | All seven apply with `scripts/apply.sh --check`; built into proton-cachyos 0dc50634 by the build recipe; `wine --version` reads `wine-11.0-exp (CachyOS)`. Not yet played |
| 2026-11-08 | a872ee855b | Built and installed | Ryzen 7 9800X3D, RTX 4090, CachyOS 7.3.3 | All six apply with `scripts/apply.sh --check`; built into proton-cachyos 0dc50634 as ritzcustom r2; `wine --version` reads `wine-11.0-exp (CachyOS)`. Not yet played |
| 2026-11-08 | cd14106e4f | Played | Ryzen 7 9800X3D, RTX 4090, CachyOS 7.3.3, KWin 6.8.2 Wayland | Packaged as Proton ritzcustom r1; World of Warcraft ran on it with the Wayland driver (`winewayland.so` mapped). Not measured in game |
| 2026-11-08 | cd14106e4f | Measured | Ryzen 7 9800X3D, CachyOS 7.3.3, KWin 6.8.2 Wayland, PipeWire | Patches 1-5 built from a Wine build tree and measured with synthetic harnesses; mmdevapi tests pass; user32:input and user32:msg show the same failures as stock. Not packaged as Proton or played |

## 1-4. In-process raw mouse input

What it changes: When a process has registered raw mouse input, owns the
foreground window, and no other process takes background (`RIDEV_INPUTSINK`)
raw mouse input, the Wayland driver writes `WM_INPUT` data into a
process-local ring and wakes the owning thread. `GetRawInputData`,
`GetRawInputBuffer`, `PeekMessage`, `GetQueueStatus` and the message waits
read the ring. Otherwise the stock wineserver path runs. The Wayland driver
also queues raw motion before the cursor move.

Why: Each raw mouse report made 3.6 wineserver requests with
`RIDEV_NOLEGACY` and 9.0 without. At 8 kHz that is the main cost of a mouse
report in Wine.

Measured: synthetic 8 kHz pointer in a nested KWin session, 24000 reports,
three interleaved rounds, report to `WM_INPUT` in the game thread:

| Mode | Stock p50 / p99 | Patched p50 / p99 | Requests per report |
| --- | --- | --- | --- |
| `RIDEV_NOLEGACY` | 14.0-17.4 / 21.8-27.5 us | 7.3-7.6 / 12.4-13.3 us | 3.57 to 1.05 |
| legacy messages on | 25.0 / 35.7-36.9 us | 7.5-7.8 / 11.2-12.2 us | 9.04 to 6.99 |

Limits: mouse only. Entries still queued for a previous owner thread are
dropped when the owner changes. Not measured in a game or end to end.

How to test: play a game that uses raw mouse input, then a game or tool that
reads raw input in the background (some overlays do), and check that both
still see the mouse.

## 5. Render audio paced by the graph

What it changes: For render streams the ring's own count is the padding. The
PipeWire process callback counts the frames the graph pulls and, once per
period, wakes the period thread through an eventfd; that thread sets the
stream event. The period timer still drives capture and wakes a render stream
whose graph went a whole period without a cycle.

Why: Stock lowers the padding by one period on each timer tick, while the
graph drains the ring on its own clock. The phase between the two is random
per stream start, so a stream carries 0 to 12 ms of extra latency for its
whole life.

Measured: impulse written after `ReleaseBuffer` to its arrival at the sink
monitor, shared event mode, 48 kHz, 1440 frame buffer, 20 ms queued by the
client, three interleaved stream starts:

| Build | p50 per start |
| --- | --- |
| Stock | 29.91, 37.06, 30.36 ms |
| Patched | 29.99, 30.00, 29.99 ms |

The patched value is the queue plus one graph cycle. With the stream
unlinked for 2 s the client was still woken with no 1 s wait timeouts. The
mmdevapi render and capture tests pass with no failures, as on stock.

Base note: `a872ee855b` already defines `monotonic_ns()` in `pipewire.c`, so
this copy of the patch no longer adds its own.

Limits: the 1440 frame buffer comes from mmdevapi's rule that a shared-mode
buffer holds at least three periods; this patch does not change that.

How to test: listen for crackle or dropouts in games and video playback, and
check that audio and video stay in sync.

## 6. Font tool on large XFS filesystems

What it changes: `sfnt2fon` reads the font file itself and hands the data to
FreeType with `FT_New_Memory_Face()`, instead of letting FreeType open the
file.

Why: The i386 FreeType in the Proton steamrt4 SDK (Debian 13
`libfreetype6:i386` 2.13.3) is built without large file support. Its
`fstat()` fails on a file whose inode number does not fit in 32 bits, which
is most files on an XFS filesystem larger than 1 TiB. The i386 Wine build
then stops with `Error: Cannot open face .../fonts/courier.ttf`. Wine's own
tools are built with large file support.

Shown: in the SDK container the stock tool failed on `courier.ttf` with inode
7287330480 and the patched tool succeeded; its `coue1255.fon` and
`coue1256.fon` match byte for byte the files the stock tool wrote from a copy
with a 32-bit inode number. This changes a build tool only; nothing in the
Proton package differs.

How to test: build on an XFS filesystem larger than 1 TiB.

## 7. Experimental build identity

What it changes: Appends `-exp` to the build string, so `wine --version`
reads like `wine-11.0-exp (CachyOS)` or `<git describe>-exp (CachyOS)`.

How to test: `wine --version`.
