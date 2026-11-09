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
  container image, and about 25 GB of free space (measured: 3.3 GB Git
  data, 6.8 GB sources, 15 GB build tree).
- Build flags: those of CachyOS's x86_64 release build
  (`-O3 -march=nocona -mtune=core-avx2`, no LTO). Set `CFLAGS`, `RUSTFLAGS`
  or `USE_LTO` to build another variant.
- Keep the stock CachyOS Proton installed so you can switch back per game.

## Build and install

```bash
proton/proton-cachyos/cachyos-11.0-20261108/build.sh --ccache ~/src/proton-exp
tar -xJf ~/src/proton-exp/proton-cachyos/build/proton-cachyos-ritzcustom-11.0-20261108-r2.tar.xz \
    -C ~/.local/share/Steam/compatibilitytools.d/
```

`--build-name` changes the name Steam shows. A second run reuses the clone
and needs the wine tree reset first; the script prints the command.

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
~/.local/share/Steam/compatibilitytools.d/proton-cachyos-ritzcustom-11.0-20261108-r2/files/bin/wine --version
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
| 2026-11-08 | 0dc50634 | Built and installed | Ryzen 7 9800X3D, RTX 4090, CachyOS 7.3.3, KWin 6.8.2 Wayland | Built by hand with the steps build.sh runs; `wine --version` reads `wine-11.0-exp (CachyOS)`. build.sh itself not yet run end to end; not yet played |
