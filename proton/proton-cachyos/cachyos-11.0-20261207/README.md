# proton-cachyos: build with the Wine set

A build recipe, not a patch set. [build.sh](build.sh) builds CachyOS Proton
from the commit in [base.json](base.json) with the
[Wine set](../../../wine/cachyos-11.0-20261207/) applied, and packages it for
Steam. The Wine set's README describes each patch and its evidence.

## Before you start

- Base: `CachyOS/proton-cachyos` branch `cachyos_11.0_release/dev` at
  `b3f5084f63c5992f359d8c512db4b1a2e1430b7d`. Its submodules include
  wine-cachyos `c7da0b1321` (the Wine set's base), vkd3d-proton `020fc94417`
  and DXVK `a541938e36`. The script stops if the wine submodule is not the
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

## Build and install

```bash
proton/proton-cachyos/cachyos-11.0-20261207/build.sh --ccache ~/src/proton-exp
tar -xJf ~/src/proton-exp/proton-cachyos/build/proton-cachyos-exp-11.0-20261207-r5.tar.xz \
    -C ~/.local/share/Steam/compatibilitytools.d/
```

For the Flatpak Steam, unpack into
`~/.var/app/com.valvesoftware.Steam/data/Steam/compatibilitytools.d/`
instead. The script prints both commands when it finishes.

Options: `--build-name NAME` changes the name Steam shows (default
`proton-cachyos-exp-11.0-20261207-r5`), `--container-engine podman|docker`
selects the container runtime (default `podman`), `--jobs N` sets parallel
make jobs (default `nproc`), `--ccache` reuses `~/.ccache`, and `--with-tts`
opts back into text-to-speech libraries. A second run reuses the clone and
resumes where the last run stopped. A first run stops early if WORKDIR has
less than 40 GB free.

Text-to-speech (OpenFST, VOSK, Kaldi and Piper) is left out by default: a
game that asks Windows for a voice gets none. Piper's download of
`onnxruntime-linux-x64-1.14.1.tgz` from GitHub returned 404 on 2026-11-17
and again on 2026-11-27. `--with-tts` builds it when that download works.

Restart Steam, then pick the build under the game's Properties,
Compatibility.

## Use

- The raw mouse patches work only with the Wayland driver: set the launch
  options to `PROTON_ENABLE_WAYLAND=1 %command%`. Without it Proton uses
  X11 and the stock input path.
- The game must read raw mouse input. World of Warcraft does when
  `rawMouseEnable` is 1.
- Runtime Wine switches (see the [Wine README](../../../wine/cachyos-11.0-20261207/README.md)):
  - `WINE_RAWINPUT_RING=0` disables the in-process raw mouse ring for A/B comparison.
  - `FAUDIO_SHORT_PERIOD=1` opts into the shorter 256-frame XAudio2 period on
    PipeWire (off by default; avoid on Bluetooth sinks or systems with
    `clock.min-quantum` above 256 frames).
- Battle.net shows a white window under the Wayland driver; add
  `--in-process-gpu` after `%command%` for the launcher.

## Verify

```bash
~/.local/share/Steam/compatibilitytools.d/proton-cachyos-exp-11.0-20261207-r5/files/bin/wine --version
```

The result ends in `-exp (CachyOS)`. While a game runs,
`grep winewayland /proc/<pid>/maps` shows whether it uses the Wayland
driver.

## Roll back

Pick another Proton for the game in Steam. To remove the build, delete its
folder under `compatibilitytools.d` and restart Steam.

## Known issues

- Proton's make rules do not rebuild `compatibilitytool.vdf` when the build
  name changes, and `make redist` nests its output if the package folder
  already exists. build.sh removes both before it packages.
- The ritzcustom r3 build in the table below was built with
  `-march=znver5`. It runs only on Zen 5 CPUs and is not for sharing; r5
  (like r4) uses the release flags above.

## Tested on

Newest first.

| Date | Base | How far | Machine | Result |
| --- | --- | --- | --- | --- |
| 2026-12-07 | b3f5084f | Updated | - | Recipe and `base.json` updated to `proton-cachyos` `b3f5084f` / `wine-cachyos` `c7da0b13` (default build name `proton-cachyos-exp-11.0-20261207-r5`); `bash -n build.sh` passes and all 8 Wine patches apply cleanly to `c7da0b13`; not yet rebuilt into a Proton tarball on this base |
| 2026-11-17 | 0dc50634 | Built and installed | Ryzen 7 9800X3D, RTX 4090, CachyOS 7.3.4, XFS | Older recipe run from an empty WORKDIR as ritzcustom r3 with the eight Wine patches, `CFLAGS="-O3 -march=znver5"`, `RUSTFLAGS="-Copt-level=3 -Ctarget-cpu=znver3"` (the SDK's rustc 1.68 has no znver5), `--ccache --without-tts --jobs 16` (TTS later became off by default, opt-in via `--with-tts`). Two earlier runs stopped: three `extras` submodules had empty work trees after an interrupted clone, and Piper's download of `onnxruntime-linux-x64-1.14.1.tgz` from GitHub returned 404, which is why text-to-speech is left out. `wine --version` reads `wine-11.0-exp (CachyOS)`; both `xaudio2_9.dll` files hold `FAUDIO_SHORT_PERIOD`. Not yet played |
| 2026-11-08 | 0dc50634 | Built | Ryzen 7 9800X3D, RTX 4090, CachyOS 7.3.3, XFS | build.sh run end to end from an empty WORKDIR, interrupted and resumed several times, with `--ccache`. Stopped in the i386 Wine fonts until Wine patch 6 was added; then built. `wine --version` reads `wine-11.0-exp (CachyOS)`; the fonts match the hand build. Not yet installed or played |
| 2026-11-08 | 0dc50634 | Built and installed | Ryzen 7 9800X3D, RTX 4090, CachyOS 7.3.3, KWin 6.8.2 Wayland | Built by hand with the steps build.sh runs, with Wine patches 1-5 and the identity patch; `wine --version` reads `wine-11.0-exp (CachyOS)`. Not yet played |
