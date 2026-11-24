# KWin source reference

This directory preserves the exact source boundary for the latency experiment.

## Pristine upstream snapshot

`upstream/kwin-6.8.3/` is the complete, unmodified extraction of KDE's
`kwin-6.8.3.tar.xz` release archive. It is not committed;
`scripts/verify_reference_sources.sh` extracts it from the hash-checked archive.
To keep a local copy for browsing:

```bash
bsdtar -xf artifacts/sources/kwin-6.8.3.tar.xz -C reference/upstream/
```

- Source URL: `https://download.kde.org/stable/plasma/6.8.3/kwin-6.8.3.tar.xz`
- SHA-256: `fd5cb783f220ea4526a9afee2f72b582c3e87ef7f91b19bc5c7a6662ffe7fbdc`
- Files in archive snapshot: 3,248

The upstream licenses, copyright notices, build system, tests, backends, render
loop, DRM code, input stack, effects, and Wayland implementation are retained
as shipped so design questions can be answered against the exact baseline.

## Patched-source overlay

`patched-overlay/` contains every source file the package changes, after
applying the patches in PKGBUILD order: any distribution patch first (Arch
and CachyOS 6.8.3-2 carry the input fixes 1940416 and 47f0382), then the
series. It is intentionally an overlay rather than a second 55 MB source copy. The file set
is exactly the set of files those patches touch; list it with:

```bash
ls -R reference/patched-overlay
```

For an existing upstream file, compare the baseline and experiment directly:

```bash
git diff --no-index \
  reference/upstream/kwin-6.8.3/src/core/renderloop.cpp \
  reference/patched-overlay/src/core/renderloop.cpp
```

Run `scripts/verify_reference_sources.sh` to independently extract the archive,
reapply any distribution patch and the series from the PKGBUILD source list,
and byte-compare the pristine tree (when vendored) and the patched overlay.
