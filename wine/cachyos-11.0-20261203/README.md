# wine: CachyOS Proton 11.0 dev 2026-12-03

Patches for the Wine in [CachyOS Proton](https://github.com/CachyOS/wine-cachyos):
a raw mouse input path that skips wineserver, render audio paced by the
PipeWire graph, an opt-in shorter XAudio2 output queue, and a build fix for large XFS
filesystems.

| # | Patch | In short | Status |
| --- | --- | --- | --- |
| 1 | [server-Regenerate-protocol-files](0001-server-Regenerate-protocol-files.patch) | Bring the generated protocol files in line with the base's `protocol.def` | Needed by 3 |
| 2 | [winewayland-Send-raw-mouse-motion-before-the-legacy-](0002-winewayland-Send-raw-mouse-motion-before-the-legacy-.patch) | Raw motion is queued before the cursor move | Part of the measured ring |
| 3 | [server-Publish-the-number-of-background-raw-mouse-re](0003-server-Publish-the-number-of-background-raw-mouse-re.patch) | wineserver shares how many processes take background raw mouse input | Part of the measured ring |
| 4 | [win32u-Deliver-raw-mouse-input-in-process-when-the-f](0004-win32u-Deliver-raw-mouse-input-in-process-when-the-f.patch) | Raw mouse input goes through an in-process ring | Measured: p50 14.0-17.4 to 7.3-7.5 us; r4 ordering fix tested |
| 5 | [winepipewire.drv-Pace-render-streams-by-the-graph](0005-winepipewire.drv-Pace-render-streams-by-the-graph.patch) | Render padding follows the PipeWire graph clock | Measured: 29.9-37.1 ms to 30.0 ms; r4 stall fix tested |
| 6 | [sfnt2fon-Read-the-font-file-before-passing-it-to-Fre](0006-sfnt2fon-Read-the-font-file-before-passing-it-to-Fre.patch) | The i386 build can read fonts whose inode number needs 64 bits | Run in the SDK container: same output as stock |
| 7 | [faudio-Use-a-short-device-period-for-shared-streams](0007-faudio-Use-a-short-device-period-for-shared-streams.patch) | With `FAUDIO_SHORT_PERIOD=1`, XAudio2 mixes 256 frames per update and queues 768, not 480 and 1440 | Off by default. Measured on: p50 26.4-28.7 to 18.5-19.2 ms |
| 8 | [identify-experimental-build](0008-configure-identify-experimental-build.patch) | Build string ends in `-exp` | Built: `wine --version` reads `wine-11.0-exp (CachyOS)` |

## Before you start

- Base: `CachyOS/wine-cachyos` branch `cachyos_11.0_release/dev` at
  `5495ac83216428a4eda73a1ecde5d5030b6db0ca`, the Wine pinned by
  `CachyOS/proton-cachyos` `cachyos_11.0_release/dev` at `c41548ad`.
  Not a release. Earlier snapshots are in this collection's Git history.
- License: LGPL-2.1-or-later, with the [Wine notice](LICENSE) and
  [license text](COPYING.LIB) retained.
- Build a Steam Proton package with the set: the
  [proton-cachyos build recipe](../../proton/proton-cachyos/cachyos-11.0-20261203/).
- Apply to a Wine tree only: `scripts/apply.sh wine/cachyos-11.0-20261203 /path/to/wine-cachyos`
- Patch 8 changes `configure.ac`: run `autoreconf -f` before `configure`
  (Proton's build does this itself).
- Verify: `wine --version` ends in `-exp (CachyOS)`.
- Keep the stock Proton install so you can switch back per game.

## Tested on

Newest first. Tester results get a row here too.

| Date | Base | How far | Machine | Result |
| --- | --- | --- | --- | --- |
| 2026-12-03 | 5495ac8321 | Applies | - | Rebased onto `cachyos_11.0_release/dev` (`5495ac8321`, pinned by `proton-cachyos` `c41548ad`): regenerated protocol headers via `tools/make_requests` (patches 1 and 3) and adapted patch 7 (`FAudio_platform_win32.c`) to upstream's `if (FAILED(hr)) { goto fail; }` error path; all eight apply with zero fuzz via `scripts/apply.sh --check`. Not yet built or measured on this base |
| 2026-11-27 | a872ee855b | Measured | Ryzen 7 9800X3D, CachyOS 7.3.6, PipeWire, headless KWin with Xwayland | r4 fixes to patches 4, 5 and 7, built from a Wine build tree. New user32 test `test_rawinput_order_after_key` fails without the ordering fix and passes with it, on x86_64 and i386. user32:input and user32:msg give the same results with the ring on and off, apart from `button_down_hwnd`, which fails at random in both modes. mmdevapi render and capture tests: 0 failures. xaudio2_7 tests pass with the short period off and on. All eight apply with `scripts/apply.sh --check`. Not packaged as Proton or played |
| 2026-11-17 | a872ee855b | Built and installed | Ryzen 7 9800X3D, RTX 4090, CachyOS 7.3.4, XFS | All eight built into proton-cachyos 0dc50634 as ritzcustom r3 by the build recipe, with `-march=znver5` and without text-to-speech; `wine --version` reads `wine-11.0-exp (CachyOS)`. Not yet played |
| 2026-11-17 | a872ee855b | Measured | Ryzen 7 9800X3D, CachyOS 7.3.4, PipeWire 1.6.11 | All eight apply with `scripts/apply.sh --check`. Patch 7 built as `xaudio2_9.dll` only and loaded into the installed ritzcustom r2 build; measured with a synthetic harness while a game was running on the machine. Not built into a Proton package or played |
| 2026-11-08 | a872ee855b | Built | Ryzen 7 9800X3D, RTX 4090, CachyOS 7.3.3, XFS | All seven apply with `scripts/apply.sh --check`; built into proton-cachyos 0dc50634 by the build recipe; `wine --version` reads `wine-11.0-exp (CachyOS)`. Not yet played |
| 2026-11-08 | a872ee855b | Built and installed | Ryzen 7 9800X3D, RTX 4090, CachyOS 7.3.3 | All six apply with `scripts/apply.sh --check`; built into proton-cachyos 0dc50634 as ritzcustom r2; `wine --version` reads `wine-11.0-exp (CachyOS)`. Not yet played |
| 2026-11-08 | cd14106e4f | Played | Ryzen 7 9800X3D, RTX 4090, CachyOS 7.3.3, KWin 6.8.2 Wayland | Packaged as Proton ritzcustom r1; World of Warcraft ran on it with the Wayland driver (`winewayland.so` mapped). Not measured in game |
| 2026-11-08 | cd14106e4f | Measured | Ryzen 7 9800X3D, CachyOS 7.3.3, KWin 6.8.2 Wayland, PipeWire | Patches 1-5 built from a Wine build tree and measured with synthetic harnesses; mmdevapi tests pass; user32:input and user32:msg show the same failures as stock. Not packaged as Proton or played |

## 1-4. In-process raw mouse input

What it changes: When a process has registered raw mouse input, owns the
foreground window, and no other process takes background (`RIDEV_INPUTSINK`)
raw mouse input, `win32u` (`send_hardware_message`) writes `WM_INPUT` data into
a process-local ring and wakes the owning thread whenever the input originates
in that process (which holds for hardware pointer events under
`winewayland.drv`, whereas `winex11.drv` dispatches hardware input via
`explorer.exe`). `GetRawInputData`, `GetRawInputBuffer`, `PeekMessage`,
`GetQueueStatus` and the message waits read the ring. Otherwise the stock
wineserver path runs. Patch 2 in `winewayland.drv` also queues raw motion
before the legacy cursor move.

Order and loss: a key or button event sent through wineserver is counted.
Raw motion uses the ring only after the thread has seen every counted event,
so `WM_INPUT` never jumps ahead of a key press or click sent before it. A
full ring is never dropped: the event goes through wineserver, and the ring
is skipped until the server queue is read. `WINE_RAWINPUT_RING=0` turns the
ring off for a game, for comparison.

Why: Each raw mouse report made 3.6 wineserver requests with
`RIDEV_NOLEGACY` and 9.0 without. At 8 kHz that is the main cost of a mouse
report in Wine.

Measured: synthetic 8 kHz pointer in a nested KWin session, 24000 reports,
three interleaved rounds, report to `WM_INPUT` in the game thread:

| Mode | Stock p50 / p99 | Patched p50 / p99 | Requests per report |
| --- | --- | --- | --- |
| `RIDEV_NOLEGACY` | 14.0-17.4 / 21.8-27.5 us | 7.3-7.5 / 12.4-13.3 us | 3.57 to 1.05 |
| legacy messages on | 24.9-25.0 / 35.7-36.9 us | 7.4-7.8 / 11.2-12.2 us | 9.04 to 6.99 |

After the r4 order fix, `SendInput` of one raw mouse move and reading its
`WM_INPUT` took about 460 ns less per event with the ring than without it.
The order check itself measured 5446 vs 5549 ns median (-103 ns) against the
version without it, with a standard deviation of 180 ns over 10 alternating
runs each, so its cost is below the run-to-run spread.

Limits: mouse only; 64-bit `win32u` and 32-bit applications running through
WoW64 only (a pure 32-bit `win32u` build without WoW64 keeps the server path).
Entries still queued for a previous owner thread are dropped when the owner
changes. The order of input injected by another process is not tested. Not
measured in a game or end to end.

How to test: play a game that uses raw mouse input, then a game or tool that
reads raw input in the background (some overlays do), and check that both
still see the mouse.

## 5. Render audio paced by the graph

What it changes: For render streams the ring's own count is the padding. The
PipeWire process callback counts the frames the graph pulls and, once per
period, wakes the period thread through an eventfd; that thread sets the
stream event. The period timer still drives capture. When the graph wakes
a period that has only render streams, the timer's next deadline moves out,
so the client is woken once per period, not twice.

If the graph runs no cycle for `2 × max(period, quantum)` (a paused or removed
sink), the timer advances padding and position by one period per tick, as stock
does. A game that paces itself by the audio clock keeps running.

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

Graph stall, r4: the sink node paused with `pw-cli` for 1011 ms while a
client kept its buffer full. Before the fix the stream position moved 5 ms;
after it, 1045 ms.

Base note: `5495ac8321` (since `a872ee855b`) already defines `monotonic_ns()`
in `pipewire.c`, so this copy of the patch does not add its own.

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

## 7. Short XAudio2 device period

Off by default. Set `FAUDIO_SHORT_PERIOD=1` in the game's environment to use
it.

What it changes: FAudio, which is Wine's XAudio2, starts its shared stream
with `IAudioClient3::InitializeSharedAudioStream` and a period of the largest
power of two that fits in the device's default period: 256 frames at 48 kHz.
It mixes one period per update, and mmdevapi sizes the buffer to three
periods, 768 frames. Stock uses `IAudioClient::Initialize`, which gives a
480 frame period and a 1440 frame buffer. A stream created with
`XAUDIO2_1024_QUANTUM` is unchanged. If the audio driver has no short
periods (winepulse and winealsa do not), the call fails and the stock stream
is used.

Why: FAudio keeps the buffer full, so a new sound waits behind the whole
queue. PipeWire already runs a 10 ms stream at a 256 frame cycle, so the
period now matches the cycle and patch 5 wakes the engine once per cycle for
one update.

Measured: UDP marker sent just before `SubmitSourceBuffer` of an 8 frame
click to the click's arrival at the monitor of a null sink, 48 kHz, PipeWire
cycle 256 frames, 56 to 59 clicks per start, interleaved starts. The DLL was
loaded into the installed build, which has patches 1-6. A game was running
on the machine (load average 12 to 14):

| Build | p50 per start | min | max |
| --- | --- | --- | --- |
| Stock DLL | 26.45, 27.34, 28.72 ms | 20.7-23.3 ms | 33.8-34.3 ms |
| Patched, short period off | 28.34, 27.21, 27.78 ms | 21.6-22.3 ms | 33.5-34.5 ms |
| Patched, short period on | 18.85, 18.87, 18.69, 18.46, 19.25, 19.13 ms | 16.0-16.2 ms | 21.3-21.4 ms |

A 20 s 440 Hz tone reached the monitor with no break, twice for each
setting. The device adds its own delay after the monitor; that part is the
same for both.

Why off by default: the three-period buffer underruns whenever the PipeWire
graph runs a longer cycle than 256 frames (for example, a Bluetooth sink or a
`clock.min-quantum` setting, which `GetSharedModeEnginePeriod` does not
report), the shorter queue has less spare audio, and it has not been measured
on an idle machine, under CPU stress, or in a game.

Limits: only games that use XAudio2 through Wine's builtin DLLs, with the
PipeWire driver and a graph cycle at or below 256 frames. The game sees a
5.33 ms XAudio2 update instead of 10 ms: `IXAudio2::GetPerformanceData` reports
512 frames of latency instead of 960, and voice callbacks run about twice as
often. The queue holds two cycles of spare audio where stock holds about four,
so a stall of the engine thread longer than about 10 ms (or a graph quantum
forced above 256 frames by Bluetooth / `clock.min-quantum`) can underrun. Not
measured on an idle machine, under CPU stress, at other sample rates, or in a
game.

How to test: play a game that uses XAudio2 and listen for crackle, mostly
during loading and heavy scenes, with and without `FAUDIO_SHORT_PERIOD=1`.

## 8. Experimental build identity

What it changes: Appends `-exp` to the build string, so `wine --version`
reads like `wine-11.0-exp (CachyOS)` or `<git describe>-exp (CachyOS)`.

How to test: `wine --version`.
