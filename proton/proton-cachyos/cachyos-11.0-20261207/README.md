# proton-cachyos: build with the Wine set

A patch set and build recipe. [build.sh](build.sh) builds CachyOS Proton
from the commit in [base.json](base.json) with the
[Wine](../../../wine/cachyos-11.0-20261207/),
[DXVK](../../../graphics/dxvk/ac01fcec/),
[dxvk-low-latency](../../../graphics/dxvk-low-latency/f1a4d403/),
[vkd3d-low-latency](../../../graphics/vkd3d-low-latency/da999d4e/), and
Proton wrapper patches applied, and packages it for Steam.

## Before you start

- Base: `CachyOS/proton-cachyos` branch `cachyos_11.0_release/dev` at
  `b3f5084f63c5b3451ad6378a48b82f7ce10900dc`. Its submodules include
  wine-cachyos `c7da0b1321` (the Wine set's base), vkd3d-proton `16ff748bd7`
  and DXVK `ac01fcec0d`. The script stops if the wine submodule is not the
  Wine set's base.
- Needs: Git, Bash, Python 3, Podman or Docker (Proton builds inside the
  Steam Runtime SDK container), network access for the clone and the
  container image, and about 40 GB of free space (measured: 12 GB Git
  data, 6.7 GB sources, 14 GB build tree in WORKDIR, 7 GB for the SDK
  container image, 1.2 GB for ccache).
- Build flags: those of CachyOS's x86_64 release build
  (`CFLAGS="-O3 -march=nocona -mtune=core-avx2"`,
  `RUSTFLAGS="-Copt-level=3 -Ctarget-cpu=nocona"`, `USE_LTO=0`). Set `CFLAGS`,
  `RUSTFLAGS` or `USE_LTO` in the environment to build another variant.
- Keep the stock CachyOS Proton installed so you can switch back per game.

## Install or remove a packaged build

The packages are on the [releases page](https://github.com/RitzDaCat/experimental-patches/releases).
To use one you built yourself, install it with `--file` as described below.

[install.sh](../../install.sh) downloads the newest release, checks its
SHA-512 sum and puts it where Steam looks for Proton versions. It needs Bash,
curl, GNU tar and xz, and about 3 GB of free space. Run it as your normal user:

```bash
curl -fLO https://raw.githubusercontent.com/RitzDaCat/experimental-patches/main/proton/install.sh
bash install.sh install
```

Restart Steam, then pick the build under the game's Properties, Compatibility.

```bash
bash install.sh list
bash install.sh uninstall
```

`uninstall` only removes builds that this script installed. Games, saves and
other Proton versions stay. Close games that use the build first, and pick
another Proton afterwards for games that were set to it. If several builds are
installed, give the name that `list` shows.

Add `--flatpak` for the Flatpak Steam, or `--steam-dir DIR` for a Steam data
folder somewhere else. `--reinstall` replaces a build of the same name.

## Build it yourself

```bash
proton/proton-cachyos/cachyos-11.0-20261207/build.sh --ccache ~/src/proton-exp
proton/install.sh install \
    --file ~/src/proton-exp/proton-cachyos/build/proton-cachyos-exp-11.0-20261207-r11.tar.xz
```

The build prints the second command when it finishes. You can also unpack the
package into Steam's `compatibilitytools.d` yourself, but `install.sh` will not
remove a build that it did not install.

Options: `--build-name NAME` changes the name Steam shows (default
`proton-cachyos-exp-11.0-20261207-r11`), `--container-engine podman|docker`
selects the container runtime (default `podman`), `--jobs N` sets parallel
make jobs (default `nproc`), `--ccache` reuses `~/.ccache`, and `--with-tts`
opts back into text-to-speech libraries. A second run reuses the clone and
resumes where the last run stopped. A first run stops early if WORKDIR has
less than 40 GB free.

Text-to-speech (OpenFST, VOSK, Kaldi and Piper) is left out by default: a
game that asks Windows for a voice gets none. Piper's download of
`onnxruntime-linux-x64-1.14.1.tgz` from GitHub returned 404 on 2026-11-17
and again on 2026-11-27. `--with-tts` builds it when that download works.

## Use

- The raw mouse patches work only with the Wayland driver: set the launch
  options to `PROTON_ENABLE_WAYLAND=1 %command%`. Without it Proton uses
  X11 and the stock input path.
- The game must read raw mouse input. World of Warcraft does when
  `rawMouseEnable` is 1.
- Runtime Wine switches (see the [Wine README](../../../wine/cachyos-11.0-20261207/README.md)):
  - `WINE_RAWINPUT_RING=0` disables the in-process raw mouse and keyboard ring for A/B comparison.
  - `FAUDIO_SHORT_PERIOD=0` disables the hardware-detected short XAudio2 period
    (auto-enabled when PipeWire reports `minPeriod < defaultPeriod`, off on
    Bluetooth or high `clock.min-quantum`); `FAUDIO_SHORT_PERIOD=<frames>`
    overrides the period for A/B comparison.
  - `WINE_AUDIO_SHARED_PERIODS=3` restores the 3-period shared buffer floor
    (default `2` for event-driven `IAudioClient3` render streams).
  - `WINE_TIMER_SLACK_NS=0` restores the Linux default `50,000 ns` timer slack
    (default `1 ns`).
  - `WINE_AFD_INPROC_POLL=0` disables in-process `ppoll()` for `ws2_32`
    `select()` and `WSAPoll()` for A/B comparison (default enabled).
- The Steam overlay, including the in-game store, takes input under
  `PROTON_ENABLE_WAYLAND=1` in Vulkan games, which includes DXVK and
  VKD3D-Proton. Turn the overlay on for the game in Steam.
  `DISABLE_WINE_WAYLAND_STEAM_OVERLAY_LAYER=1` turns the bridge off, and
  `GE_WAYLAND_STEAM_OVERLAY_DEBUG=1` logs what it does.
- Battle.net shows a white window under the Wayland driver; add
  `--in-process-gpu` after `%command%` for the launcher.

## Verify

```bash
~/.local/share/Steam/compatibilitytools.d/proton-cachyos-exp-11.0-20261207-r11/files/bin/wine --version
```

The result ends in `-exp (CachyOS)`. While a game runs,
`grep winewayland /proc/<pid>/maps` shows whether it uses the Wayland
driver.

## Roll back

Pick another Proton for the game in Steam. To remove the build, run
`install.sh uninstall` and restart Steam, or delete its folder under
`compatibilitytools.d` if you unpacked it yourself.

## Known issues

- The released `r11` package has only been tested in a sandbox. The copy that
  was played was put together by hand from `r8`. `r11` has not been played
  with anti-cheat.
- The overlay bridge was tested with a stand-in for Steam's overlay, not yet
  with the real one in a game. It does not cover OpenGL games.
- Typing text in the overlay relies on finding an internal function of Steam's
  `gameoverlayrenderer.so` by its code. A Steam update can break it; mouse
  input does not depend on it. It is not available in 32-bit games.
- Proton's make rules do not rebuild `compatibilitytool.vdf` when the build
  name changes, and `make redist` nests its output if the package folder
  already exists. build.sh removes both before it packages.
- The ritzcustom r3 build in the table below was built with
  `-march=znver5`. It runs only on Zen 5 CPUs and is not for sharing; r5
  (like r4) uses the release flags above.

## Component stack & measured findings (`r6` -> `r7` -> `r8`)

```mermaid
flowchart TB
    P["proton-cachyos wrapper (0001 physical-core DXVK thread count, 0002 Steam overlay bridge, 0003 -exp)"] --> W["wine-cachyos 0001-0026 (raw mouse+kbd ring, zero-IPC queue/wait/cursor/socket, PipeWire/FAudio, clock_nanosleep, no-overlay wineserver)"]
    P --> D["DXVK + dxvk-low-latency (adaptive sleep overshoot + exact ns refresh + MAD outlier filter)"]
    P --> V["vkd3d-proton + vkd3d-low-latency (SleepValueFilter fix + adaptive overshoot + MAD outlier filter)"]
```

| Milestone | Key measured findings (nanosecond resolution) |
| --- | --- |
| `r6` (Audio + Timers + Wayland + DXVK/VKD3D) | `NtDelayExecution(500 us)` p50 `52,000` -> `10,800 ns` (`-41,200 ns`); `xaudio2_9.dll` auto-short-period `30,000,000` -> `5,333,200 ns` (`-24,666,800 ns`, 0 underruns); `detect_shader_compiler_threads() == 8` on 8C/16T |
| `r7` (Socket `ppoll()` + Overlay strip + Wayland mouse) | Live DX12 Warframe `wineserver` `74,350,000 ns/s` (`49,213` vol_cs/s) -> `4,027,012 ns/s` (`2,394` vol_cs/s, `-94.6%`) steady and `15,634,220 ns/s` (`7,014` vol_cs/s, `-79.0%`) active combat; `select(0)`/`WSAPoll(0)` p50 `4,800-5,200` -> `200 ns` (`-96%`) |
| `r8` (Queue masks + `MsgWait(0)` + Cursor + `RIM_TYPEKEYBOARD` ring) | Isolated zero-contention A/B vs `r7`: `wineserver` total CPU `230,000,000` -> `20,000,000 ns` (`-91.3%`), vol_cs `222,056` -> `18,716` (`-91.6%`), alt `MsgWait`+`Peek` p50 `4,200` -> `300 ns` (`-92.9%`), `GetCursor`/`SetCursor` p50 `3,300` -> `100 ns` (`-97.0%`), `SendInput` kbd pair p50 `23,700` -> `16,900 ns` (`-28.7%`) |

## Tested on

Newest first.

| Date | Base | How far | Machine | Result |
| --- | --- | --- | --- | --- |
| 2026-12-23 | b3f5084f | Built by the recipe, tested | Ryzen 7 9800X3D, CachyOS 7.4.0, Podman 6.2.1 | build.sh run from an empty WORKDIR with `--jobs 8` and the default flags, in about 40 minutes with other programs running: `proton-cachyos-exp-11.0-20261207-r11`, a 319 MB package, 33 GB of sources and build files plus the 7 GB SDK image. SHA-512 verified, then installed, run and removed with install.sh in a throwaway Steam folder. x86_64 and i386 lock and condition variable tests pass, and lock speed matches the hand-assembled `r11`. For the release, the path of the build folder inside the files was replaced by one of the same length under `/usr/src`, the package was packed again, and all tests except lock speed were repeated. Through its `proton` script under headless `kwin_wayland --virtual`: cursor position after a hook (also i386), `SetCursorPos` under a lock, 30 key releases with repeats, 600 locked mouse moves (longest idle time 68 ms), and the x86_64 stand-in overlay with and without a pointer lock and switched off. The main x86_64 Wine, DXVK and VKD3D-Proton files need no SSE4, BMI or AVX. Not played |
| 2026-12-23 | b3f5084f | Tested, not built by the recipe | Ryzen 7 9800X3D, CachyOS 7.4.0 | `proton-cachyos-ritzcustom-11.0-20261207-r11` was assembled from `r10` by replacing the x86_64 and i386 `ntdll.dll`, built with the host GCC 16, for Wine patch 25. Through the `r11` `proton` script under headless `kwin_wayland --virtual`: cursor position after a hook, `SetCursorPos` under a lock, 40 key releases with repeats, 1,000 locked mouse moves (longest idle time 68 ms), the x86_64 stand-in overlay with and without a pointer lock, and a prefix made by `r10` opened with `r11` and again with `r10`. Played: World of Warcraft with the Wayland driver; frame times were not measured |
| 2026-12-23 | b3f5084f | Tested, not built by the recipe | Ryzen 7 9800X3D, CachyOS 7.4.0 | `proton-cachyos-ritzcustom-11.0-20261207-r10` was assembled from `r9` by replacing `wineserver` and the x86_64 and i386 `ntdll.so` and `ntdll.dll`, built with the host GCC 16, for Wine patches 21-24. Through the `r10` `proton` script under headless `kwin_wayland --virtual`: cursor position after a hook, `SetCursorPos` under a lock, 40 key releases with repeats, 1,000 locked mouse moves (longest idle time 100 ms), the stand-in overlay with and without a pointer lock and inside the Steam Linux Runtime 4 container, and a prefix made by `r9` opened with `r10` and again with `r9`. `build.sh` has not been run since `r8`. Played: Helldivers 2, with its anti-cheat; frame times were not measured |
| 2026-12-22 | b3f5084f | Tested, not built by the recipe | Ryzen 7 9800X3D, CachyOS 7.4.0 | `proton-cachyos-ritzcustom-11.0-20261207-r9` was assembled from `r8` by replacing the `proton` script, `wineserver` and the four `win32u.so`/`winewayland.so` files and adding the bridge libraries, built with the host GCC 16. `proton run` with `PROTON_ENABLE_WAYLAND=1` on a small Win32 Vulkan program (llvmpipe) under headless `kwin_wayland --virtual` with Xwayland, with input injected and a stand-in for `gameoverlayrenderer.so` whose `XCheckIfEvent` hook opens on Shift+Tab: overlay input works, also inside the Steam Linux Runtime 4 container. Steam's real `gameoverlayrenderer.so` loads and is hooked. `build.sh`, including the new `Makefile.in` rules, has not been run since the change. Not played |
| 2026-12-11 | b3f5084f | Built, installed, measured | Ryzen 7 9800X3D, RTX 4090, CachyOS 7.3.8, XFS | Built locally as `proton-cachyos-ritzcustom-11.0-20261207-r8` (`CFLAGS="-O3 -march=znver5"`, `RUSTFLAGS="-Copt-level=3 -Ctarget-cpu=znver3"`, `--ccache`, zero compiler warnings across all patched files, SHA-512 verified) carrying all five patch sets (Wine 0001-0020, DXVK, dxvk-low-latency, vkd3d-low-latency, Proton wrapper). Isolated zero-contention A/B under `kwin_wayland --virtual` (`r8` vs `r7`): `wineserver` total CPU dropped `230,000,000` to `20,000,000 ns` (`-91.3%`) and vol_cs `222,056` to `18,716` (`-91.6%`); alternating `MsgWait(0, QS_ALLINPUT)`+`PeekMessage` p50 `4,200` to `300 ns` (`-92.9%`); `GetCursor`+no-op `SetCursor` p50 `3,300` to `100 ns` (`-97.0%`); zero-timeout `MsgWait` p50 `300` to `100 ns` (`-66.7%`); empty `PeekMessage` p50 `300` to `200 ns` (`-33.3%`); `SendInput` keydown+keyup+`WM_INPUT`+`WM_KEY*` pair p50 `23,700` to `16,900 ns` (`-28.7%`, `18,400 ns` with `WINE_RAWINPUT_RING=0`); all foreground raw mouse/keyboard, 1×1 `ClipCursor` click preservation, and cross-thread DirectInput-style worker raw input assertions (`200/200` kbd, `100/100` mouse) passed |
| 2026-12-10 | b3f5084f | Built, installed, measured | Ryzen 7 9800X3D, RTX 4090, CachyOS 7.1.4, XFS | Built locally as `proton-cachyos-ritzcustom-11.0-20261207-r7` (`CFLAGS="-O3 -march=znver5"`, `RUSTFLAGS="-Copt-level=3 -Ctarget-cpu=znver3"`, `--ccache`, zero compiler warnings, SHA-512 verified) carrying all five patch sets (Wine 0001-0016, DXVK, dxvk-low-latency, vkd3d-low-latency, Proton wrapper). Live A/B verification: `gameoverlayrenderer.so` stripped from `wineserver` (`False`) while preserved in child Win32 `.exe` (`True`); in-process `ws2_32` `select(0)`/`WSAPoll(0)` p50 dropped from `4,800-5,200 ns` to `200 ns` (`-96%`), UDP `select(50 us)` p99 dropped from `307,000 ns` to `81,200 ns` (`-73.6%`), and `wineserver` CPU across 17,000 polls dropped from `76.97 ms` (`46,292` vol_cs) to `9.35 ms` (`5,786` vol_cs, `-87.9%`); Wayland/win32u input hot-path passed `500/500` key+raw-mouse ordering and `WH_MOUSE_LL` checks under isolated `kwin_wayland --virtual` |
| 2026-12-10 | b3f5084f | Built, installed, measured | Ryzen 7 9800X3D, RTX 4090, CachyOS 7.1.4, XFS | Built locally as `proton-cachyos-ritzcustom-11.0-20261207-r6` (`CFLAGS="-O3 -march=znver5"`, `RUSTFLAGS="-Copt-level=3 -Ctarget-cpu=znver3"`, `--ccache`) carrying all five patch sets (Wine 0001-0013, DXVK, dxvk-low-latency, vkd3d-low-latency, Proton wrapper). Verified `wine --version` (`wine-11.0-exp (CachyOS)`), `detect_shader_compiler_threads() == 8` on 8C/16T, `NtDelayExecution(500 us)` p50 `52,000` to `10,800 ns` (`-41,200 ns`), `xaudio2_9.dll` auto-short-period `30,000,000` to `5,333,200 ns` (`-24,666,800 ns`) with 0 underruns, and Warframe fullscreen Wayland minimize/restore (`r5`) |
| 2026-12-07 | b3f5084f | Updated | - | Recipe and `base.json` updated to `proton-cachyos` `b3f5084f` / `wine-cachyos` `c7da0b13` (default build name `proton-cachyos-exp-11.0-20261207-r5`); `bash -n build.sh` passes and all 8 Wine patches apply cleanly to `c7da0b13`; not yet rebuilt into a Proton tarball on this base |
| 2026-11-17 | 0dc50634 | Built and installed | Ryzen 7 9800X3D, RTX 4090, CachyOS 7.3.4, XFS | Older recipe run from an empty WORKDIR as ritzcustom r3 with the eight Wine patches, `CFLAGS="-O3 -march=znver5"`, `RUSTFLAGS="-Copt-level=3 -Ctarget-cpu=znver3"` (the SDK's rustc 1.68 has no znver5), `--ccache --without-tts --jobs 16` (TTS later became off by default, opt-in via `--with-tts`). Two earlier runs stopped: three `extras` submodules had empty work trees after an interrupted clone, and Piper's download of `onnxruntime-linux-x64-1.14.1.tgz` from GitHub returned 404, which is why text-to-speech is left out. `wine --version` reads `wine-11.0-exp (CachyOS)`; both `xaudio2_9.dll` files hold `FAUDIO_SHORT_PERIOD`. Not yet played |
| 2026-11-08 | 0dc50634 | Built | Ryzen 7 9800X3D, RTX 4090, CachyOS 7.3.3, XFS | build.sh run end to end from an empty WORKDIR, interrupted and resumed several times, with `--ccache`. Stopped in the i386 Wine fonts until Wine patch 6 was added; then built. `wine --version` reads `wine-11.0-exp (CachyOS)`; the fonts match the hand build. Not yet installed or played |
| 2026-11-08 | 0dc50634 | Built and installed | Ryzen 7 9800X3D, RTX 4090, CachyOS 7.3.3, KWin 6.8.2 Wayland | Built by hand with the steps build.sh runs, with Wine patches 1-5 and the identity patch; `wine --version` reads `wine-11.0-exp (CachyOS)`. Not yet played |
