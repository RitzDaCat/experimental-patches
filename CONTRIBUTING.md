# Contributing

Test results are the main contribution this collection needs. Follow
[TESTING.md](TESTING.md) and use the issue forms. Gains, unchanged results,
regressions and build failures all matter.

## Refreshing a patch set

Develop in a source tree for the matching public upstream. Export the source
changes into this collection; do not require testers to access a private fork.

For each update:

- Record the exact upstream source commit or archive checksum in `base.json`.
- Regenerate patches from that source with Git and refresh `base.sha256` from
  pristine touched files. Do not generate base hashes from a patched tree.
- Keep default `series` order explicit. Put known-failing or unbooted work
  outside the default path and explain how far it was tested.
- End every `series` with `NNNN-identify-experimental-build.patch`, which makes
  the build report a version ending in `-exp`. Refresh it with the base and
  update the table in [TESTING.md](TESTING.md#know-what-you-are-running).
  `scripts/validate.py` enforces this. KWin marks its package description
  and experiment revision instead.
- Include any consumer code, comparison switch and required install/rollback
  tools. Document their baseline and current limitations.
- Update compatibility, known issues, evidence dates and license/author notices.
- Check the whole series against fresh matching source and verify its resulting
  files. A compile, boot, daily-use claim and measured gain are distinct gates.
- For KWin compositor changes, zero-copy direct scanout on fullscreen
  single-surface interactive and gaming workloads is mandatory for latency
  purposes (across SDR, FP16 HDR, and PQ HDR, with or without a visible
  hardware cursor, and even when `nvidia_drm.color_pipeline=0` /
  `KWIN_DRM_USE_COLOR_PIPELINE=0` is set). Do not accept shader compositing as
  a steady-state fallback; resolve scanout blockers with a correct hardware
  offload path while preserving color and synchronization correctness.

`sched_ext` kernel sets are kept in the kernel fork
[RitzDaCat/linux-exp](https://github.com/RitzDaCat/linux-exp) as one branch
per CachyOS minor release, `exp/<minor>`, on top of a CachyOS tag, and exported into one
directory per minor, `kernel/sched-ext/cachyos-<minor>/`. (Standalone USB HID
polling patches live under `kernel/usb-hid-poll/cachyos-<minor>/` with target
`usb-hid-poll`.) Do not edit exported patches by hand. For a new `sched_ext`
point release:

```bash
git fetch --depth 1 cachyos tag cachyos-7.3.8-1
git rebase --onto cachyos-7.3.8-1 cachyos-7.3.7-2 exp/7.3
git range-diff cachyos-7.3.7-2..exp-7.3.7-2 cachyos-7.3.8-1..exp/7.3
# build the touched objects (kernel/README.md), then:
git tag -a exp-7.3.8-1 -m "experimental-patches series on cachyos-7.3.8-1"
scripts/export_series.py --repo /path/to/fork --base cachyos-7.3.8-1 \
    --head exp-7.3.8-1 --target cachyos --version 7.3.8-1 kernel/sched-ext/cachyos-7.3
```

Then add a row to the set's test history. For a new minor, branch
`exp/<new>` from the last `exp/<minor>`, rebase it onto the first tag of the
new minor and export into a new directory. Remove a minor's directory once
nobody runs it; the fork's tags and this collection's history keep it.

For other components, use a new version directory when the source base
changes and keep earlier revisions in Git history.

Keep the [compatibility targets](compatibility/) in sync: exact source identity,
pristine touched-file hashes, patch hashes and public tracking refs/packages.
Keep a requested port marked `port-required` until its complete ordered series
passes. Record the target's selected series explicitly when it is `series.all`.
TJ development candidates belong in `kernel/sched-ext-tj/for-7.4/` or `for-next/`;
standalone upstream proposals remain in `kernel/sched-ext/upstream/`.

## Validation

From the collection's root:

```bash
bash -n scripts/apply.sh proton/install.sh
PYTHONDONTWRITEBYTECODE=1 python3 scripts/index.py --check
PYTHONDONTWRITEBYTECODE=1 python3 scripts/validate.py
PYTHONDONTWRITEBYTECODE=1 python3 -m unittest discover -s tests -v
cd compositor/kwin/v6.8.4
./scripts/test-full -q
PYTHONDONTWRITEBYTECODE=1 python3 scripts/generate_readme_graphs.py --check
```

Metadata and fixture tests do not build, boot, install or measure the patches.
`python3 scripts/check_compatibility.py --updates` performs the separate live
check that every tracked source is still current (exiting 0 when all tracked
targets match and apply, and 1 if a pin moved, a check failed, or a target
needs porting).
Source application checks and per-target commands are in [compatibility/](compatibility/).
Inside `compositor/kwin/v6.8.4/`, `bash scripts/verify_reference_sources.sh`
verifies the 11-patch series and 94-file overlay against the hash-pinned public
release archive (downloading it to `artifacts/sources/` if not already cached
locally); `bin/kwin-latencyctl test` runs the full package-backed verification
against a locally built candidate package.

## Upstream evidence

Keep the upstream proposal focused on one mechanism:

1. Explain the concrete problem and the changed code path, with source identity.
2. Include a minimal patch against the upstream version being reviewed, preserving
   upstream attribution for backports.
3. Link reproducible A/B instructions and raw data from independent testers.
4. Report central and tail outcomes, spread or uncertainty, stability, null results
   and regressions. Separate microbenchmarks from game and physical latency tests.
5. Explain compatibility, resource cost, fallback behavior and remaining issues.
6. Follow that upstream's license, review, testing and sign-off requirements.

Community reports help establish where a change works and where it does not.
They supplement correctness review and maintainers' judgment.
