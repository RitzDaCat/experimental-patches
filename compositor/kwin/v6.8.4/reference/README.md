# KWin source reference

This directory preserves the exact source boundary for the latency experiment.

## Pristine upstream snapshot

`upstream/kwin-6.8.4/` is the complete, unmodified extraction of KDE's
`kwin-6.8.4.tar.xz` release archive. It is optional and not tracked; vendor it
locally when needed with the `bsdtar` line in `.gitignore`, and remove trees
vendored for other releases so no document is read against the wrong baseline.

- Source URL: `https://download.kde.org/stable/plasma/6.8.4/kwin-6.8.4.tar.xz`
- SHA-256: `f5aab060c861f0961b747585da631d7bd781052d5096335af2afbec535daad2b`
- Files in archive snapshot: 3,258

The upstream licenses, copyright notices, build system, tests, backends, render
loop, DRM code, input stack, effects, and Wayland implementation are retained
as shipped so design questions can be answered against the exact baseline.

## Patched-source overlay

`patched-overlay/` contains every source file the package changes, after
applying the patches in PKGBUILD order (Arch `6.8.4-1` / CachyOS `6.8.4-1.1`
carry no distribution patches, so only the 9 series patches apply). It is intentionally an overlay rather than a second 55 MB source copy. The file set
is exactly the set of files those patches touch; list it with:

```bash
ls -R reference/patched-overlay
```

For an existing upstream file, compare the baseline and experiment directly:

```bash
git diff --no-index \
  reference/upstream/kwin-6.8.4/src/core/renderloop.cpp \
  reference/patched-overlay/src/core/renderloop.cpp
```

Run `scripts/verify_reference_sources.sh` to independently extract the archive,
reapply any distribution patch and the series from the PKGBUILD source list,
and byte-compare the pristine tree (when vendored) and the patched overlay.
