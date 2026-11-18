# proton-cachyos: build with the Wine set

A build recipe, not a patch set. [build.sh](build.sh) builds CachyOS Proton
from the commit in [base.json](base.json) with the
[Wine set](../../../wine/cachyos-11.0-20261108/) applied, and packages it for
Steam. The Wine set's README describes each patch and its evidence.

## Before you start

- Base: `CachyOS/proton-cachyos` branch `cachyos_11.0_release/dev` at
  `0dc506345034ca9b4ab0d74e4ea8b0425fb68215`. Its submodules include
  wine-cachyos `a872ee855b` (the Wine set's base), vkd3d-proton `db5628e`
  and DXVK `829e377`. The script stops if the wine submodule is not the
  Wine set's base.
- Needs: Git, Bash, Python 3, Podman or Docker (Proton builds inside the
  Steam Runtime SDK container), network access for the clone and the
  container image, and about 40 GB of free space (measured: 12 GB Git
  data, 6.7 GB sources, 14 GB build tree in WORKDIR, 7 GB for the SDK
  container image, 1.2 GB for ccache).
- Build flags: those of CachyOS's x86_64 release build
  (`-O3 -march=nocona -mtune=core-avx2`, no LTO). Set `CFLAGS`, `RUSTFLAGS`
  or `USE_LTO` to build another variant.
- Keep the stock CachyOS Proton installed so you can switch back per game.

## Build and install

```bash
proton/proton-cachyos/cachyos-11.0-20261108/build.sh --ccache ~/src/proton-exp
tar -xJf ~/src/proton-exp/proton-cachyos/build/proton-cachyos-ritzcustom-11.0-20261108-r3.tar.xz \
    -C ~/.local/share/Steam/compatibilitytools.d/
```

`--build-name` changes the name Steam shows. A second run reuses the clone
and resumes where the last run stopped. `--without-tts` leaves out the
text-to-speech libraries (OpenFST, VOSK, Kaldi and Piper); a game that asks
Windows for a voice then gets none.

Restart Steam, then pick the build under the game's Properties,
Compatibility.

## Use

- The raw mouse patches work only with the Wayland driver: set the launch
  options to `PROTON_ENABLE_WAYLAND=1 %command%`. Without it Proton uses
  X11 and the stock input path.
- The game must read raw mouse input. World of Warcraft does when
  `rawMouseEnable` is 1.
- Battle.net shows a white window under the Wayland driver; add
  `--in-process-gpu` after `%command%` for the launcher.

## Verify

```bash
~/.local/share/Steam/compatibilitytools.d/proton-cachyos-ritzcustom-11.0-20261108-r3/files/bin/wine --version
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

## Tested on

Newest first.

| Date | Base | How far | Machine | Result |
| --- | --- | --- | --- | --- |
| 2026-11-17 | 0dc50634 | Built and installed | Ryzen 7 9800X3D, RTX 4090, CachyOS 7.3.4, XFS | build.sh run from an empty WORKDIR as ritzcustom r3 with the eight Wine patches, `CFLAGS="-O3 -march=znver5"`, `RUSTFLAGS="-Copt-level=3 -Ctarget-cpu=znver3"` (the SDK's rustc 1.68 has no znver5), `--ccache --without-tts --jobs 16`. Two earlier runs stopped: three `extras` submodules had empty work trees after an interrupted clone, and Piper's download of `onnxruntime-linux-x64-1.14.1.tgz` from GitHub returned 404, which is why text-to-speech is left out. `wine --version` reads `wine-11.0-exp (CachyOS)`; both `xaudio2_9.dll` files hold `FAUDIO_SHORT_PERIOD`. Not yet played |
| 2026-11-08 | 0dc50634 | Built | Ryzen 7 9800X3D, RTX 4090, CachyOS 7.3.3, XFS | build.sh run end to end from an empty WORKDIR, interrupted and resumed several times, with `--ccache`. Stopped in the i386 Wine fonts until Wine patch 6 was added; then built. `wine --version` reads `wine-11.0-exp (CachyOS)`; the fonts match the hand build. Not yet installed or played |
| 2026-11-08 | 0dc50634 | Built and installed | Ryzen 7 9800X3D, RTX 4090, CachyOS 7.3.3, KWin 6.8.2 Wayland | Built by hand with the steps build.sh runs, with Wine patches 1-5 and the identity patch; `wine --version` reads `wine-11.0-exp (CachyOS)`. Not yet played |
