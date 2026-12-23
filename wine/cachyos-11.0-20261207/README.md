# wine: CachyOS Proton 11.0 dev 2026-12-07

Patches for the Wine in [CachyOS Proton](https://github.com/CachyOS/wine-cachyos):
in-process lockless raw mouse and keyboard (`RIM_TYPEMOUSE` + `RIM_TYPEKEYBOARD`)
input delivery, queue-mask preservation and zero-IPC `MsgWait`/`PeekMessage`/
`GetCursor`/`SetCursor` fast paths, pointer-lock click/clip fixes, server
`QS_HARDWARE` guards and manual-event caching, keyboard `QS_KEY`/HKL/`vsc2vk`/
`ImmProcessKey` hot-path optimizations, in-process `ppoll()` for `ws2_32`
`select()` and `WSAPoll()`, stripping Steam's `gameoverlayrenderer.so` from
`wineserver` only, render audio paced by the PipeWire graph with
hardware-detected per-device periods and double-buffered shared `IAudioClient3`
queues, Wayland minimize deferral and event-driven activation token caching,
nanosecond `clock_nanosleep` with `PR_SET_TIMERSLACK=1`, in-process timer reads,
cheaper locks that wait briefly before sleeping, cheaper file opens and lookups
of missing files, and a build fix for large XFS filesystems.

```mermaid
flowchart LR
    WL["Wayland pointer & keyboard events"] --> DR["winewayland.drv (0002, 0010, 0011, 0015, 0017)"]
    DR --> RING["win32u in-process rawinput_ring: mouse + keyboard (0004, 0019)"]
    RING --> GAME["Game / DirectInput8 worker thread"]
    GAME --> QSHM["queue_shm + input_shm zero-IPC fast paths: PeekMessage, MsgWait(0), GetCursor/SetCursor (0016)"]
    GAME --> SOCK["ntdll in-process ppoll() for ws2_32 select/WSAPoll (0014)"]
    GAME --> TIM["ntdll clock_nanosleep + PR_SET_TIMERSLACK=1 (0012), in-process QPC (0021)"]
    GAME --> FILES["ntdll lock fast paths (0022, 0025), directory index (0024)"]
    GAME --> AUD["PipeWire graph-paced 2x shared audio + auto short FAudio (0005, 0007-0009)"]
    DR -. "fallback / ordering" .-> WS["wineserver (0003, 0013 no-overlay, 0018 QS_HARDWARE guard, 0019 QS_KEY auto-accept)"]
```

| # | Patch | In short | Status |
| --- | --- | --- | --- |
| 1 | [server-Regenerate-protocol-files](0001-server-Regenerate-protocol-files.patch) | Bring the generated protocol files in line with the base's `protocol.def` | Needed by 3 |
| 2 | [winewayland-Send-raw-mouse-motion-before-the-legacy-](0002-winewayland-Send-raw-mouse-motion-before-the-legacy-.patch) | Raw motion is queued before the cursor move | Part of the measured ring |
| 3 | [server-Publish-the-number-of-background-raw-mouse-re](0003-server-Publish-the-number-of-background-raw-mouse-re.patch) | wineserver shares how many processes take background raw mouse input | Part of the measured ring |
| 4 | [win32u-Deliver-raw-mouse-input-in-process-when-the-f](0004-win32u-Deliver-raw-mouse-input-in-process-when-the-f.patch) | Raw mouse input goes through an in-process ring | Measured: p50 14.0-17.4 to 7.3-7.5 us; r4 ordering fix tested |
| 5 | [winepipewire.drv-Pace-render-streams-by-the-graph](0005-winepipewire.drv-Pace-render-streams-by-the-graph.patch) | Render padding follows the PipeWire graph clock | Measured: 29.9-37.1 ms to 30.0 ms; r4 stall fix tested |
| 6 | [sfnt2fon-Read-the-font-file-before-passing-it-to-Fre](0006-sfnt2fon-Read-the-font-file-before-passing-it-to-Fre.patch) | The i386 build can read fonts whose inode number needs 64 bits | Run in the SDK container: same output as stock |
| 7 | [winepipewire.drv-Detect-per-device-audio-periods-fro](0007-winepipewire.drv-Detect-per-device-audio-periods-fro.patch) | Detect per-device `min_period` from PipeWire `SPA_PARAM_Latency`, `api.alsa.period-size`, `clock.min-quantum`, and Bluetooth profile without the 3 ms ceiling lie | Measured live: USB/GoXLR `128f` (`2,666,667 ns`), HDMI `32f` (`666,667 ns`) |
| 8 | [mmdevapi-Use-double-buffered-shared-period-floor-for](0008-mmdevapi-Use-double-buffered-shared-period-floor-for.patch) | Double-buffer (`2x`) event-driven `IAudioClient3` shared render streams (`WINE_AUDIO_SHARED_PERIODS` override) | Measured live: `384f` (`8,000,000 ns`) to `256f` (`5,333,333 ns`), 0 underruns |
| 9 | [faudio-Use-a-short-device-period-for-shared-streams](0009-faudio-Use-a-short-device-period-for-shared-streams.patch) | Auto-select hardware-detected power-of-two shared period when `minPeriod < defaultPeriod` (`FAUDIO_SHORT_PERIOD=0` disables) | Measured live (`xaudio2_9.dll`, no env vars): `30,000,000 ns` to `5,333,200 ns` (`-24,666,800 ns`), 0 underruns |
| 10 | [winewayland-Defer-xdg_toplevel_set_minimized-across-](0010-winewayland-Defer-xdg_toplevel_set_minimized-across-.patch) | Defer `xdg_toplevel_set_minimized` to the message queue so transient `SW_MINIMIZE -> SW_RESTORE` bounces do not self-minimize fullscreen games | Verified live in Warframe DX12 Wayland fullscreen (`r5`) |
| 11 | [winewayland-Cache-activation-token-across-steady-inp](0011-winewayland-Cache-activation-token-across-steady-inp.patch) | Event-driven `xdg_activation_token_v1` caching; eliminates per-key/per-click compositor token roundtrips | Built and verified in `winewayland.so` (`ritzcustom r6`) |
| 12 | [ntdll-Use-clock_nanosleep-and-low-timer-slack-for-ti](0012-ntdll-Use-clock_nanosleep-and-low-timer-slack-for-ti.patch) | Process-wide `PR_SET_TIMERSLACK=1` (`WINE_TIMER_SLACK_NS` override), `clock_nanosleep(TIMER_ABSTIME)` in `NtDelayExecution`, and `5000` (0.5 ms) `NtQueryTimerResolution` | Measured live (`500 us` / `1000 us` QPC): p50 `52,000` to `10,800 ns` (`-41,200 ns`), max `119,300` to `23,100 ns` |
| 13 | [ntdll-Strip-gameoverlayrenderer.so-when-spawning-win](0013-ntdll-Strip-gameoverlayrenderer.so-when-spawning-win.patch) | Strip Steam's `gameoverlayrenderer.so` from `LD_PRELOAD` when spawning `wineserver` while leaving the game process overlay untouched | Verified live (`r7`): `wineserver` unmapped (`False`), child Win32 `.exe` keeps `gameoverlayrenderer.so` (`True`), unrelated preload preserved in both |
| 14 | [ntdll-Poll-steady-state-sockets-in-process-for-selec](0014-ntdll-Poll-steady-state-sockets-in-process-for-selec.patch) | In-process `ppoll()` for `ws2_32` `select()` and `WSAPoll()` on steady-state cached sockets (`WINE_AFD_INPROC_POLL=0` disables) plus 64-entry stack buffers | Measured live (`r7`): `select(0)`/`WSAPoll(0)` p50 `4,800-5,200 ns` to `200 ns` (-96%), `50 us` poll p99 `307,000` to `81,200 ns`, `wineserver` CPU `-87.9%` / vol_cs `-87.5%` |
| 15 | [winewayland-win32u-server-Skip-no-op-legacy-mouse-IP](0015-winewayland-win32u-server-Skip-no-op-legacy-mouse-IP.patch) | Publish `mouse_ll_hooks` + `cursor_win` in `desktop_shm_t`, skip no-op clipped legacy mouse IPC, refresh `rawinput_ring` immediately on key/button dequeue, gate `update_mod_state()` on `mods_locked`, and cache focused window scale on `wayland_pointer` | Verified live (`r7`, `kwin_wayland --virtual`): `500/500` key+raw-mouse ordering under 1x1 `ClipCursor`, `WH_MOUSE_LL` hook/unhook verified (`ll_hook_hits=1`, `after_unhook=0`) |
| 16 | [win32u-Eliminate-queue-mask-ping-pong-zero-timeout-M](0016-win32u-Eliminate-queue-mask-ping-pong-zero-timeout-M.patch) | Preserve queue wait masks in `check_for_events`/`check_for_driver_events`, fast-path zero-timeout `NtUserMsgWaitForMultipleObjectsEx` and `NtUserGetCursor`/no-op `NtUserSetCursor`, signal `idle_event` once, guard `thunk_lock_callback`, and use `sched_yield()` on empty `PeekMessage` | Measured (`r8` vs `r7`, zero-contention A/B): alt `MsgWait`+`Peek` p50 `4,200` to `300 ns` (`-92.9%`), `GetCursor`/`SetCursor` p50 `3,300` to `100 ns` (`-97.0%`), `MsgWait(0)` p50 `300` to `100 ns` (`-66.7%`), empty `Peek` p50 `300` to `200 ns` (`-33.3%`) |
| 17 | [win32u-winewayland-Fix-clip_fullscreen_window-thread](0017-win32u-winewayland-Fix-clip_fullscreen_window-thread.patch) | Fix wrong-thread `clip_fullscreen_window()` check on clicks, skip no-op `SEND_HWMSG_NO_MSG` and hidden `RIDEV_NOLEGACY` legacy mouse IPC, update locked `WAYLAND_SetCursorPos` hint directly, and use atomic pointer/keyboard focus loads | Verified (`r8`, `kwin_wayland --virtual`): 1x1 `ClipCursor` preserved across LMB clicks (`clip_preserved=1`), 0 warnings |
| 18 | [server-Guard-internal-get_hardware_message-and-cache](0018-server-Guard-internal-get_hardware_message-and-cache.patch) | Guard `get_message`'s internal hardware scan on `QS_HARDWARE`, skip no-op `clear_queue_bits` seqlock writes, and cache signaled state on server-exclusive manual-reset internal syncs (`queue->sync`) | Measured (`r8` vs `r7`): part of `-91.3%` `wineserver` CPU (`230,000,000` to `20,000,000 ns`) and `-91.6%` vol_cs (`222,056` to `18,716`) |
| 19 | [win32u-server-Optimize-keyboard-and-click-hot-paths-](0019-win32u-server-Optimize-keyboard-and-click-hot-paths-.patch) | Extend lockless `rawinput_ring` to `RIM_TYPEKEYBOARD`, auto-accept `QS_KEY` on `PM_REMOVE`, cache thread HKL and precomputed `vsc2vk[0x300]`, skip no-op `ImmProcessKey` callback, cache `rawinput_size`, and stack-buffer `window_from_point` | Measured (`r8` vs `r7`): `SendInput` kbd pair p50 `23,700` to `16,900 ns` (`-28.7%`, `18,400 ns` with `WINE_RAWINPUT_RING=0`); cross-thread DirectInput-style worker `200/200` kbd + `100/100` mouse passed |
| 20 | [win32u-winewayland-Hand-input-to-the-Steam-overlay-b](0020-win32u-winewayland-Hand-input-to-the-Steam-overlay-b.patch) | While the Steam overlay bridge has the overlay open, drop key/button presses, motion and wheel in `send_hardware_message()` ahead of the raw input ring, let releases through, and hide the game cursor | Verified with a stand-in overlay (`r9`), not yet with Steam's own overlay |
| 21 | [ntdll-Read-the-performance-counter-in-process-on-x86](0021-ntdll-Read-the-performance-counter-in-process-on-x86.patch) | `QueryPerformanceCounter` reads the clock through the vDSO without entering the Unix side (x86_64 only) | Measured (`r10` vs `r9`): 53.5 to 18.2 ns |
| 22 | [ntdll-Skip-wakes-with-no-waiter-and-take-free-SRW-lo](0022-ntdll-Skip-wakes-with-no-waiter-and-take-free-SRW-lo.patch) | A wake returns at once when nobody waits; a free SRW lock is taken with one compare-exchange | Measured (`r10` vs `r9`): exclusive lock and release 28.8 to 13.8 ns, shared 20.3 to 15.0 ns |
| 23 | [server-Look-up-the-path-of-an-opened-file-once](0023-server-Look-up-the-path-of-an-opened-file-once.patch) | Look up the path of an opened file once, through `/proc/self/fd`; the second `realpath()` also leaked its result | Measured with 24 (`r10` vs `r9`): open and close nine folders deep 14.6 to 5.7 us |
| 24 | [ntdll-Index-directories-searched-for-missing-or-diff](0024-ntdll-Index-directories-searched-for-missing-or-diff.patch) | Remember the names in searched directories, so a missing or differently cased name does not read the whole directory | Measured (`r10` vs `r9`): missing file in a 5,000-file folder 542 to 3.0 us |
| 25 | [ntdll-Spin-before-sleeping-on-a-lock-and-do-not-hand](0025-ntdll-Spin-before-sleeping-on-a-lock-and-do-not-hand.patch) | Check a busy SRW lock or critical section for about 3 us before sleeping, free a critical section instead of handing it to a sleeping thread, and release an SRW lock without looking for waiters that are not there | Measured (`r11` vs `r10`), four threads: slowest 0.1% of SRW lock waits 10.2 to 0.9 us, critical section 11.4 to 0.9 us; free exclusive SRW lock 13.8 to 9.1 ns |
| 26 | [identify-experimental-build](0026-configure-identify-experimental-build.patch) | Build string ends in `-exp` | Built: `wine --version` reads `wine-11.0-exp (CachyOS)` |

## Before you start

- Base: `CachyOS/wine-cachyos` branch `cachyos_11.0_release/dev` at
  `c7da0b130ec967f0a4a32c12b2ffa67f7f4a9eac`, the Wine pinned by
  `CachyOS/proton-cachyos` `cachyos_11.0_release/dev` at `b3f5084f`.
  Not a release. Earlier snapshots are in this collection's Git history.
- License: LGPL-2.1-or-later, with the [Wine notice](LICENSE) and
  [license text](COPYING.LIB) retained.
- Build a Steam Proton package with the set: the
  [proton-cachyos build recipe](../../proton/proton-cachyos/cachyos-11.0-20261207/).
- Apply to a Wine tree only: `scripts/apply.sh wine/cachyos-11.0-20261207 /path/to/wine-cachyos`
- Patch 26 changes `configure.ac`: run `autoreconf -f` before `configure`
  (Proton's build does this itself).
- Verify: `wine --version` ends in `-exp (CachyOS)`.
- Keep the stock Proton install so you can switch back per game.

## Tested on

Newest first. Tester results get a row here too.

| Date | Base | How far | Machine | Result |
| --- | --- | --- | --- | --- |
| 2026-12-23 | c7da0b1321 | Built and tested | Ryzen 7 9800X3D, CachyOS 7.4.0, headless KWin 6.8.4 | Patch 25: `ntdll.dll` (x86_64 and i386) rebuilt with the host GCC 16 and put into a copy of `r10` as `ritzcustom r11`. Mean of four alternating runs against `r10`, x86_64, `sched_ext` scheduler running, locks held 100 ns, slowest 0.1% of waits: SRW exclusive with four threads 10.2 to 0.9 us and with seven 24.0 to 5.1 us, critical section with four threads 11.4 to 0.9 us; CPU time per operation 1,468 to 1,302 ns (SRW, four threads). Held 2 us: SRW 53 to 35 us. Free locks: SRW exclusive 13.8 to 9.1 ns, shared 14.9 to 10.7 ns, nested critical section 8.1 to 5.0 ns, plain critical section unchanged (i386: 9.6 to 10.4 ns, slower). Checked on x86_64 and i386, also with a build that always sleeps: lock counts and overlaps, lost wakes, nesting, and process exit with a section held. Wine's own `kernel32` `sync` and `thread` and `ntdll` `rtl`, `sync` and `threadpool` tests (x86_64) give the same results as `r10`, except two `LockCount` checks that now match Windows. Not played |
| 2026-12-23 | c7da0b1321 | Built and tested | Ryzen 7 9800X3D, CachyOS 7.4.0, headless KWin 6.8.4 | Patches 21-24: `ntdll.so` and `ntdll.dll` (x86_64 and i386) and `wineserver` rebuilt with the host GCC 16 and the release flags, and put into a copy of `r9` as `ritzcustom r10`. Best of four alternating runs against `r9` with other programs running, x86_64: `QueryPerformanceCounter` 53.5 to 18.2 ns, exclusive SRW lock 28.8 to 13.8 ns, shared 20.3 to 15.0 ns, wake with no waiter 8.9 to 4.9 ns, open and close `C:\t.bin` 9.4 to 5.8 us, nine folders deep 14.6 to 5.7 us; in a 5,000-file folder a missing file 542 to 3.0 us and a name in the wrong case 123 to 3.1 us. Checked on x86_64 and i386: lock counts and overlaps, lost wakes, timer order across threads, 18 file results the same as `r9` (links, renames, deletes, sharing), 18,450 directory index answers on tmpfs and on XFS with files added from outside, folders of 30,000 and 70,000 files, and threads suspended during lookups. Through the `r10` `proton` script under headless `kwin_wayland --virtual`: cursor position after a hook, `SetCursorPos` under a lock, 40 key releases with repeats, 1,000 locked mouse moves (longest idle time 100 ms), the stand-in overlay with and without a pointer lock and inside the Steam Linux Runtime 4 container, and a prefix made by `r9` opened with `r10` and again with `r9`. Not played |
| 2026-12-22 | c7da0b1321 | Built and tested | Ryzen 7 9800X3D, CachyOS 7.4.0, headless KWin 6.8.4 | Two fixes in patch 15, in the same `r9`. Its skip of clamped moves was off until a program had set or removed a `WH_MOUSE_LL` hook, because the hook count was never set at startup; once on, mouse-only play stopped resetting the idle timer. 1,500 moves in 4.6 s under a 1x1 `ClipCursor`: `wineserver` CPU 13.3 ms before (skip off), 6.5 ms after; longest idle time while moving 4,616 ms before (skip on), 97-103 ms after, also with a game that calls `SetCursorPos` all the time. 2,000 alternating key and mouse events under the lock arrive in order. Not played |
| 2026-12-22 | c7da0b1321 | Built and tested | Ryzen 7 9800X3D, CachyOS 7.4.0, headless KWin 6.8.4 | Three input fixes in patches 17 and 19, in the same `r9`, each reproduced first on `r9` without them. (1) `GetCursorPos` stood still with `RIDEV_NOLEGACY` raw mouse and a hidden cursor once any program had set and removed a `WH_MOUSE_LL` hook: that shortcut is gone. (2) After `SetCursorPos` under a pointer lock, unlocking put the pointer back at its old place (12 of 12 runs, now 0 of 12). (3) A key repeat could be read after the release and leave a raw key down: with a 10 ms delay added before the release request, 107 of 120 releases, now 0 of 120; without the delay, 0 of 150 in both. `SendInput` key press and release: 21.5-22.4 us before, 21.4-23.9 us after (p50, three runs each, with a game running), so the `r8` keyboard figures below are slightly better than `r9`. Not played |
| 2026-12-22 | c7da0b1321 | Built and tested | Ryzen 7 9800X3D, CachyOS 7.4.0, headless KWin 6.8.4 with Xwayland | Patch 20: only `win32u.so` and `winewayland.so` (x86_64 and i386) rebuilt with the host GCC 16 and the release flags, and put into a copy of `r8` as `ritzcustom r9`. `proton run` with `PROTON_ENABLE_WAYLAND=1` on a small Win32 Vulkan program (llvmpipe) under headless `kwin_wayland --virtual` with Xwayland, with input injected and a stand-in for `gameoverlayrenderer.so` whose `XCheckIfEvent` hook opens on Shift+Tab: while open, the hook received every motion, key, button and wheel event and the program received only the releases; after closing, the program received all input again. Same result with the pointer locked by a 1x1 `ClipCursor`, and inside the Steam Linux Runtime 4 container. All 21 apply with `scripts/apply.sh`. Not played |
| 2026-12-11 | c7da0b1321 | Measured | Ryzen 7 9800X3D, RTX 4090, CachyOS 7.3.8, PipeWire, KWin Wayland | All 20 patches built into `proton-cachyos-ritzcustom-11.0-20261207-r8` (`-march=znver5`, zero compiler warnings across all patched files, SHA-512 verified). Isolated zero-contention A/B under `kwin_wayland --virtual` (`r8` vs `r7`): `wineserver` total CPU dropped `230,000,000` to `20,000,000 ns` (`-91.3%`) and vol_cs `222,056` to `18,716` (`-91.6%`); alternating `MsgWait(0, QS_ALLINPUT)`+`PeekMessage` p50/p99 `4,200`/`4,700 ns` to `300`/`300 ns` (`-92.9%` / `-93.6%`); `GetCursor`+no-op `SetCursor` p50/p99 `3,300`/`3,600 ns` to `100`/`200 ns` (`-97.0%`); `MsgWait(0)` p50 `300` to `100 ns` (`-66.7%`); empty `PeekMessage` p50 `300` to `200 ns` (`-33.3%`); `SendInput` keydown+keyup+`WM_INPUT`+`WM_KEY*` pair p50/p99 `23,700`/`25,700 ns` to `16,900`/`20,200 ns` (`-28.7%` / `-21.4%`; `18,400`/`23,600 ns` with `WINE_RAWINPUT_RING=0`); all foreground raw mouse/keyboard, 1x1 `ClipCursor` click preservation, and cross-thread DirectInput-style worker assertions (`200/200` kbd, `100/100` mouse) passed |
| 2026-12-10 | c7da0b1321 | Measured (live game) | Ryzen 7 9800X3D, RTX 4090, CachyOS 7.3.8, PipeWire, KWin Wayland | Live DX12 Warframe HDR direct-scanout gameplay (`r7` vs `r6`, DirectInput 8, hardware PMU `cycles:u` + `/proc` counters): `wineserver` dropped from `74,350,000 ns/s` (`49,213` vol_cs/s) on `r6` to `4,027,012 ns/s` (`2,394` vol_cs/s, `-94.6%` CPU / `-95.1%` vol_cs) steady and `15,634,220 ns/s` (`7,014` vol_cs/s, `-79.0%` CPU / `-85.7%` vol_cs) in active `69-85%` GPU SM gameplay; `req_select`, `req_ioctl`, `poll_socket`, `complete_async_poll`, `async_poll_timeout`, and `gameoverlayrenderer.so` all vanished below `1%` of `wineserver` cycles while Steam Overlay stayed mapped in Warframe |
| 2026-12-10 | c7da0b1321 | Measured | Ryzen 7 9800X3D, RTX 4090, CachyOS 7.1.4, PipeWire, KWin Wayland | All 16 patches built into `proton-cachyos-ritzcustom-11.0-20261207-r7` (`-march=znver5`, zero compiler warnings). Live A/B verification: patch 13 stripped `gameoverlayrenderer.so` from `wineserver` (`False`) while keeping it mapped in child Win32 `.exe` (`True`) and keeping unrelated preloads in both; patch 14 (`IOCTL_AFD_WINE_POLL_SYNC` vs `WINE_AFD_INPROC_POLL=0`) cut UDP `select(0)` p50/p99/max from `4,800`/`38,399`/`905,100 ns` to `200`/`400`/`501 ns`, connected TCP `select(0)` from `5,200`/`34,500`/`764,800 ns` to `200`/`400`/`1,700 ns`, `WSAPoll(0)` from `4,900`/`26,400`/`1,176,400 ns` to `200`/`399`/`12,800 ns`, UDP `select(50 us)` p50/p99/max from `73,101`/`307,000`/`1,169,100 ns` to `60,999`/`81,200`/`399,101 ns`, and total `wineserver` CPU across all 17,000 polls + boot from `76,971,647 ns` (`46,292` vol_cs) to `9,350,969 ns` (`5,786` vol_cs, `-87.9%` CPU / `-87.5%` vol_cs), with TCP EOF, concurrent `closesocket()` wake (`40 ms`), and `WSAEventSelect` passing; patch 15 passed under isolated `kwin_wayland --virtual` (`500/500` key+raw-mouse ordering under 1x1 `ClipCursor`, `WH_MOUSE_LL` `ll_hook_hits=1`, `after_unhook=0`) |
| 2026-12-10 | c7da0b1321 | Measured | Ryzen 7 9800X3D, RTX 4090, CachyOS 7.1.4, PipeWire, KWin Wayland | All 13 patches built into `proton-cachyos-ritzcustom-11.0-20261207-r6` (`-march=znver5`) alongside DXVK / dxvk-low-latency / vkd3d-low-latency / Proton wrapper sets. Live A/B vs `r5`: `NtDelayExecution(500 us)` overshoot dropped from `52,000` / `54,900` / `119,300 ns` (p50/p99/max) to `10,800` / `16,000` / `23,100 ns`; `NtDelayExecution(1000 us)` dropped from `52,400` / `57,200` / `77,100 ns` to `9,700` / `13,800` / `24,800 ns`; `NtQueryTimerResolution` reports `5000` (`500,000 ns`); `IAudioClient3` shared render buffer dropped from `384f` (`8,000,000 ns`) to `256f` (`5,333,333 ns`) with 0 underruns; `xaudio2_9.dll` (FAudio) auto-configured `128f` period / `256f` ring (`5,333,200 ns` vs `30,000,000 ns` stock, `-24,666,800 ns`) with zero env vars. Patch 10 (`winewayland` minimize deferral) verified live in fullscreen DX12 Warframe (`r5`) |
| 2026-12-07 | c7da0b1321 | Applies | - | Rebased onto `cachyos_11.0_release/dev` (`c7da0b1321`, pinned by `proton-cachyos` `b3f5084f`): regenerated protocol headers via `tools/make_requests` (patches 1 and 3) and adapted patch 7 (`FAudio_platform_win32.c`) to upstream's `if (FAILED(hr)) { goto fail; }` error path; all eight apply with zero fuzz via `scripts/apply.sh --check`. Not yet built or measured on this base |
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

Base note: `c7da0b1321` (since `a872ee855b`) already defines `monotonic_ns()`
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

## 8. Defer Wayland minimize across transient restores

What it changes: Instead of calling `xdg_toplevel_set_minimized()` synchronously inside `WAYLAND_WindowPosChanged()` when `WS_MINIMIZE` transitions `0 -> 1`, `winewayland.drv` marks `surface->pending_minimize = TRUE` and posts a driver message (`WM_WAYLAND_SET_MINIMIZED`) after releasing `win_data_mutex`. If `WS_MINIMIZE` clears before the window thread returns to its message loop, the pending minimize is cancelled without sending `set_minimized` or `unset_fullscreen` to the compositor. Real minimizes commit `xdg_toplevel_set_minimized()` as soon as `WM_WAYLAND_SET_MINIMIZED` is dequeued. When restoring from a compositor-committed minimized state (`comitted.minimized == TRUE -> window.minimized == FALSE`) without keyboard focus, it requests `xdg_activation_v1` activation via `wayland_surface_activate()`.

Why: Wayland's `xdg_toplevel` has `set_minimized` with no `unset_minimized` counterpart. Games such as Warframe (`Dx12SwapChain::Reset` in `MODE_FULLSCREEN`) unconditionally call `ShowWindow(mWnd, SW_MINIMIZE)` immediately followed by `ShowWindow(mWnd, SW_RESTORE)` before `IDXGISwapChain::SetFullscreenState(TRUE)`. Flushing `set_minimized` synchronously causes the compositor (e.g. KWin) to minimize the window and emit `wl_keyboard.leave` -> `WM_ACTIVATEAPP 0`, making the game immediately minimize itself again in an endless loop whenever you try to restore it.

Limits: Not yet compiled into a Proton package or tested live in Warframe. A game that intentionally minimizes and pumps its message queue before calling `ShowWindow(SW_RESTORE)` will still commit `set_minimized` and rely on `xdg_activation_v1` to unminimize (subject to compositor focus-stealing policy).

How to test: Run Warframe with `PROTON_ENABLE_WAYLAND=1` in `MODE_FULLSCREEN`, minimize or Alt+Tab away, then click Warframe in the taskbar to restore it and verify it returns to fullscreen cleanly with no repeated `Focus lost while fullscreen; minimizing...` loop in `EE.log`.

## 13. Strip `gameoverlayrenderer.so` when spawning `wineserver`

What it changes: `build_wineserver_envp()` in `dlls/ntdll/unix/loader.c` filters
tokens whose basename is `gameoverlayrenderer.so` out of `LD_PRELOAD` (and
`WINE_LD_PRELOAD`) strictly in the `envp` passed to `execve()` for `wineserver`,
leaving `environ` and all Win32 game processes untouched.

Why: Live hardware PMU profiling of `wineserver` during DX12 Warframe (`r6`)
showed `7.45%` of all `wineserver` user CPU cycles were spent inside Steam's
`gameoverlayrenderer.so` hooks (`read`/`socket` wrappers) even though
`wineserver` is a headless IPC daemon with no graphics context.

Verified: Spawning a Win32 process under `LD_PRELOAD=<tmp>/gameoverlayrenderer.so:<tmp>/keepme.so`
showed `gameoverlayrenderer.so` absent from `/proc/<wineserver>/maps` (`False`),
present in the child Win32 `.exe` (`True`), and `keepme.so` preserved in both.

## 14. In-process `ppoll()` for `ws2_32` `select()` and `WSAPoll()`

What it changes: Adds an internal synchronous poll IOCTL (`IOCTL_AFD_WINE_POLL_SYNC`)
used by `ws2_32` `select()` and `WSAPoll()`, plus 64-entry stack buffers to
avoid per-call heap allocations. In `ntdll/unix/socket.c`, each socket fd in the
client fd cache tracks a lightweight poll-state tag (`SOCK_POLL_DATAGRAM` or
`SOCK_POLL_STREAM_CONN` once connected/accepted). When all polled handles are
steady-state cached sockets requesting pure data readiness (`AFD_POLL_READ`,
`AFD_POLL_WRITE`, `AFD_POLL_OOB`), `ntdll` calls Linux `ppoll()` directly
in-process alongside a per-process close-notification pipe so concurrent
`closesocket()` / `NtClose()` wakes blocked pollers immediately. Listening,
connecting, `AFD_POLL_HUP`/`AFD_POLL_CLOSE`-requesting, or EOF (`MSG_PEEK == 0`)
sockets fall back transparently to `wineserver` `IOCTL_AFD_POLL` so all
state-machine transitions remain authoritative. `WINE_AFD_INPROC_POLL=0`
disables the fast path for A/B comparison.

Why: Live PMU profiling of `wineserver` during DX12 Warframe (`r6`) revealed
`49,213` voluntary context switches/s (`74.35 ms/s` CPU) with ~85% of
`wineserver` time in `req_select`/`req_ioctl`/`poll_socket`/`async_poll_timeout`
driven by the game's networking thread polling sockets via `select()`/`WSAPoll()`.

Measured (`r7`, QPC, `WINE_AFD_INPROC_POLL=1` vs `0` on the same binary):

| Workload | `wineserver` (`=0`) p50 / p99 / max | `r7` in-process (`=1`) p50 / p99 / max | Delta (p50 / p99) |
| --- | --- | --- | --- |
| UDP `select(0)` (`n=5000`) | `4,800` / `38,399` / `905,100 ns` | `200` / `400` / `501 ns` | `-4,600 ns` (-95.8%) / `-37,999 ns` (-99.0%) |
| TCP `select(0)` (`n=5000`) | `5,200` / `34,500` / `764,800 ns` | `200` / `400` / `1,700 ns` | `-5,000 ns` (-96.2%) / `-34,100 ns` (-98.8%) |
| `WSAPoll(0)` (`n=5000`) | `4,900` / `26,400` / `1,176,400 ns` | `200` / `399` / `12,800 ns` | `-4,700 ns` (-95.9%) / `-26,001 ns` (-98.5%) |
| UDP `select(50 us)` (`n=2000`) | `73,101` / `307,000` / `1,169,100 ns` | `60,999` / `81,200` / `399,101 ns` | `-12,102 ns` (-16.6%) / `-225,800 ns` (-73.6%) |

Total `wineserver` cost across all 17,000 polls + process startup dropped from
`76,971,647 ns` (`46,292` vol_cs) to `9,350,969 ns` (`5,786` vol_cs) — `-87.9%`
CPU and `-87.5%` voluntary context switches.

## 15. Wayland and `win32u` input hot-path reductions

What it changes:
- Publishes `mouse_ll_hooks` and `cursor_win` in `desktop_shm_t` (protocol
  version 933) so `win32u` (`send_hardware_message`) can safely skip the
  trailing `SEND_HWMSG_NO_RAW` `wineserver` IPC for relative mouse motion when
  the cursor is already clipped to the same coordinate inside the same
  foreground window with no `WH_MOUSE_LL` hook installed. One such move still
  goes through every 100 ms, because `wineserver` takes the last input time
  (`GetLastInputInfo`) from them.
- Updates `rawinput_ring.ordered_seen` immediately when a key or button message
  is removed in `peek_message()`, avoiding an extra server drain cycle before
  re-enabling the in-process raw mouse ring.
- Gates `update_mod_state()` in `wayland_keyboard.c` on `mods_locked` changes
  or focus enter instead of running key-state sync on every keypress.
- Caches `focused_scale` on `wayland_pointer` (refreshed on pointer enter and
  surface config changes) so `pointer_handle_relative_motion` does not take the
  global `win_data` lock on every relative mouse packet.

Verified (`r7` under isolated `kwin_wayland --virtual`): `500/500` rapid
key-then-raw-mouse pairs under 1×1 `ClipCursor` preserved strict ordering, and
`WH_MOUSE_LL` hook installation/removal fired cleanly (`ll_hook_hits=1`,
`after_unhook=0`).

## 16–19. Queue-mask preservation, pointer-lock/click fixes, server hardware guards, and keyboard + click fast paths (`r8`)

What they change:
- **16 (`win32u` queue/wait/cursor fast paths):** Preserves `queue_shm`'s
  `(wake_mask, changed_mask)` in `check_for_events()` / `check_for_events_noflush()`
  via `process_driver_events_keep_masks()` (eliminating `req_set_queue_mask`
  ping-pong between `MsgWaitForMultipleObjectsEx` and `PeekMessage`); stops
  `check_queue_bits()` from forcing `req_get_message` when an empty `PeekMessage`
  has `wake_mask == 0 && changed_mask == 0`; adds a zero-IPC `queue_shm` +
  `rawinput_ring` fast path for zero-timeout non-alertable
  `NtUserMsgWaitForMultipleObjectsEx(0, NULL, 0, ...)`; makes
  `signal_process_idle_event()` one-shot; guards `thunk_lock_callback` and
  `sched_yield()` on empty `PeekMessage`; removes unnecessary
  `flush_window_surfaces` calls from `GetAsyncKeyState`/`GetQueueStatus`/
  `get_input_state`; and fast-paths `NtUserGetCursor()` and no-op
  `NtUserSetCursor()` via `input_shm`.
- **17 (`win32u` + `winewayland.drv` clip & cursor fixes):** Fixes
  `clip_fullscreen_window()` wrong-thread check via `desktop_shm->cursor.clip`
  so LMB/RMB clicks from `winewayland_dispatcher` preserve 1×1 `ClipCursor` and
  avoid `req_set_cursor` spam; skips no-op `SEND_HWMSG_NO_MSG` when unregistered
  and `rawinput_mouse_sinks == 0`; updates
  `zwp_locked_pointer_v1_set_cursor_position_hint()` directly in
  `WAYLAND_SetCursorPos()` when already locked, with one surface commit so that
  the pointer is there after an unlock; and uses atomic
  loads/stores for `focused_hwnd`, `focused_scale_bits`, and `locked_pointer`.
- **18 (`server` hardware-scan guard & manual event cache):** Guards
  `get_message`'s internal hardware scan on `queue_shm->internal_bits & QS_HARDWARE`,
  skips seqlock writes in `clear_queue_bits()` when bits are already zero, and
  caches `signaled` on `create_inproc_internal_sync` manual-reset events.
- **19 (`win32u` + `server` keyboard & click hot paths):** Publishes
  `rawinput_kbd_sinks` in `desktop_shm_t` (protocol version 934), extends the
  in-process lockless `rawinput_ring` to `RIM_TYPEKEYBOARD` (sharing the ring
  when `mouse_owner == kbd_owner`, e.g. DirectInput 8's `wine_dinput_worker`;
  key releases take the server path, so none can be read before a last key repeat),
  auto-accepts `QS_KEY` on `PM_REMOVE` in `server/queue.c`, strips
  `SEND_HWMSG_NO_RAW` on `desktop->key_repeat.flags`, caches per-process thread
  HKL + precomputed `vsc2vk[0x300]`, skips `ImmProcessKey` user-mode callbacks
  when `is_ime_process_key_noop()` and non-IME HKL, caches `rawinput_size` in
  `thread_info` padding, stack-buffers `window_from_point()`, and only enforces
  `ordered_sent == ordered_seen` when `fg_tid == (DWORD)ring->owner`.

Measured (isolated zero-contention A/B under `kwin_wayland --virtual`, QPC,
`r7` vs `r8` default vs `r8` `WINE_RAWINPUT_RING=0`):

| Workload | `r7` p50 / p99 (mean) | `r8` (`ring=1`) p50 / p99 (mean) | `r8` (`ring=0`) p50 / p99 (mean) | `r8` vs `r7` Delta (p50 / p99) |
| --- | --- | --- | --- | --- |
| `MsgWait(0, QS_ALLINPUT)` + `PeekMessage` alternating (`n=50000`) | `4,200` / `4,700 ns` (`4,256.8 ns`) | `300` / `300 ns` (`334.5 ns`) | `300` / `300 ns` (`339.9 ns`) | `-3,900 ns` (-92.9%) / `-4,400 ns` (-93.6%) |
| `GetCursor()` + no-op `SetCursor()` (`n=50000`) | `3,300` / `3,600 ns` (`3,379.4 ns`) | `100` / `200 ns` (`203.7 ns`) | `100` / `200 ns` (`203.2 ns`) | `-3,200 ns` (-97.0%) / `-3,400 ns` (-94.4%) |
| `MsgWaitForMultipleObjectsEx(0, NULL, 0, QS_ALLINPUT, 0)` (`n=50000`) | `300` / `300 ns` (`351.6 ns`) | `100` / `200 ns` (`171.4 ns`) | `100` / `200 ns` (`169.5 ns`) | `-200 ns` (-66.7%) / `-100 ns` (-33.3%) |
| Empty `PeekMessage(PM_REMOVE)` (`n=50000`) | `300` / `400 ns` (`397.5 ns`) | `200` / `300 ns` (`259.5 ns`) | `200` / `300 ns` (`260.6 ns`) | `-100 ns` (-33.3%) / `-100 ns` (-25.0%) |
| `SendInput` keydown+keyup + `WM_INPUT` + `WM_KEY*` (`n=1000`) | `23,700` / `25,700 ns` (`23,935.9 ns`) | `16,900` / `20,200 ns` (`17,124.1 ns`) | `18,400` / `23,600 ns` (`19,073.4 ns`) | `-6,800 ns` (-28.7%) / `-5,500 ns` (-21.4%) |

Across the entire benchmark run, `wineserver` CPU dropped from `230,000,000 ns`
(`222,056` vol_cs) on `r7` to `20,000,000 ns` (`18,716` vol_cs, `-91.3%` CPU /
`-91.6%` vol_cs) on `r8` (`19,730` vol_cs with `WINE_RAWINPUT_RING=0`), while
passing all `rid_ok=1`, `raw_kbd=2000`, `raw_mouse=3`, `keydown=1100`,
`keyup=1100`, `lbutton=1`, `clip_preserved=1`, and cross-thread DirectInput-style
`worker_raw_kbd=200` / `worker_raw_mouse=100` checks.

## 20. Input for the Steam overlay

Steam's overlay reads X11 input only. On `winewayland` it could be drawn, but
nothing passed it input, so the in-game store could not be used. The
[Proton set](../../proton/proton-cachyos/cachyos-11.0-20261207/) adds
GE-Proton's bridge, which gives Steam's X11 hooks a copy of the Wayland input
and signals the `__wine_steamclient_GameOverlayActivated` event while the
overlay is open. This patch is the Wine side:

- `send_hardware_message()` drops key and button presses, motion and wheel
  while the event is signaled, before the in-process raw input ring. Releases
  still reach the game, so the Shift+Tab that opened the overlay is not left
  held. This replaces the check in `winewayland`, which missed motion and
  wheel and dropped releases.
- `__wine_suppress_driver_cursor()` and `__wine_reapply_driver_cursor()` let
  the bridge hide the game's cursor and restore it, with its clipping, after.

It does nothing unless the Proton script sets
`WINE_WAYLAND_STEAM_OVERLAY_LAYER=1`. It is based on two GE-Proton patches,
named in the commit message.

## 21-24. Timer, locks and files

**21** calls `__vdso_clock_gettime` from the PE side of `ntdll`, with the clock
that `NtQueryPerformanceCounter()` uses. If the vDSO can't read that clock it
does a system call, which syscall user dispatch turns into `SIGSYS`; the handler
does the call. i386 programs keep the old path.

**22** counts the waiters of each `RtlWaitOnAddress()` queue. Releasing an SRW
lock always ended in a wake, which took a spinlock even with nobody waiting.

**23** removes a second `realpath()` in `open_fd()`. It came with a CachyOS
change for Unix sockets, is in neither Wine 11.0 nor Valve's Wine, and leaked
about 75 bytes for each file opened.

**24** keeps the names of up to 64 directories and 65,536 names in each process.
A directory is only kept if it is on ext4, XFS, Btrfs, F2FS or tmpfs and had not
changed for 100 ms (3 s if its times are in whole seconds) when it was read. Its
device, inode and times are compared at every lookup. Generated short names
(`ABCD~123.TXT`) still search the directory.

How to test 24: open a missing file in a large directory many times, with files
being added and removed by a Linux program at the same time.

## 25. Wait briefly before sleeping on a lock

A thread that found an SRW lock busy went to sleep at once, and so did one that
entered a critical section without a spin count. Sleeping and being woken takes
longer than most locks are held. Both now check the lock 256 times first, about
3 us on a Ryzen 7 9800X3D. A spin count set by the program is still used.

Leaving a critical section with waiters handed it to a sleeping thread, and
everybody else had to wait until that thread ran. It now frees the section and
wakes one waiter, which competes for it. `LockCount` has the layout that Windows
has used since Vista (-1 free, -2 held), which Wine's tests already expected.

An SRW lock records whether shared waiters may be asleep, so releasing it only
looks at the wait queues when there is somebody to wake. At most 16,383 threads
can wait for exclusive access to one lock.

Known limit: a thread that releases a lock and takes it back at once can keep
others waiting for a long time. That was already so before this patch.

How to test: let several threads compete for a lock held for a short time and
compare the slowest waits, not the average.

## 26. Experimental build identity

What it changes: Appends `-exp` to the build string, so `wine --version`
reads like `wine-11.0-exp (CachyOS)` or `<git describe>-exp (CachyOS)`.

How to test: `wine --version`.
