# Package versioning policy

The project must not outrank future CachyOS KWin packages merely to identify an
internal experiment revision.

## Pacman-visible version

The patched package uses the same `pkgver-pkgrel` as the repository package it
was built to replace: the CachyOS rebuild when CachyOS carries one, otherwise
Arch `extra`. On 2026-12-06 CachyOS carried `6.8.4-1.1` (its x86-64-v4 rebuild
of Arch's `6.8.4-1`: the same file list, dependencies and exported KWin symbols).
`PKGBUILD` defaults `pkgrel` to `1.1` and reads `KWIN_LATENCY_PKGREL` when set,
so `install.sh` and `kwin-latencyctl build` automatically match either vanilla
Arch (`6.8.4-1`) or CachyOS (`6.8.4-1.1`) while still refusing a different
upstream `pkgver`:

```text
pkgver=6.8.4
pkgrel=${KWIN_LATENCY_PKGREL:-1.1}
```

This intentionally compares equal to the current repository package. A later
repository release such as `6.8.4-1.2`, `6.8.4-2`, `6.8.5-1`, or `6.9.0-1`
therefore supersedes it during a normal system upgrade.

`tests/test_package_versioning.py` reads the boundary from `pacman -Si kwin`
rather than a literal, because CachyOS rebuilds KWin for unrelated ABI bumps.

## Project revision

The experiment revision is separate:

```text
_kwin_latency_revision=N
```

It is recorded in `pkgdesc`, package extended metadata (`xdata`), the release
metadata (`artifacts/RELEASE` and `artifacts/LOCAL_RELEASE`), and the
repository documentation. It must not be encoded as a larger
`pkgrel`, an epoch, or a suffix on `pkgver`; each of those can hide legitimate
distribution updates from pacman.

## Required checks

Before publishing or installing a candidate:

1. Read the preferred repository version with `pacman -Si kwin`.
2. Require the candidate version to compare equal to that version.
3. Verify representative future repository versions compare newer with
   `vercmp`.
4. Preserve the signed repository package in `/var/cache/pacman/pkg/` or refresh
   it with `pacman -Sw kwin` before testing.
5. Keep `IgnorePkg=kwin` out of pacman configuration.

If the repository advances KWin, rebase and rebuild the patch series. Do not
force the older experiment back over the newer compositor.
