#!/usr/bin/env bash
# Build and install the latest patched KWin.
#
# Usage: ./install.sh [--yes] [--kernel REL]
#
# Runs the preflight checks, builds a kernel-independent KWin package (makepkg
# installs missing build dependencies), installs it, and writes the target
# kernel release to root-owned /etc/kwin-latency/allowed-kernel. Reboot
# afterwards -- a Wayland compositor cannot be replaced in place.
#
# --kernel REL approves that installed kernel in /etc/kwin-latency/allowed-kernel
# instead of the running kernel, for when the next boot is a different installed
# kernel. After future kernel updates, run ./bin/kwin-latencyctl regate instead
# of rebuilding KWin.

set -euo pipefail

cd "$(dirname "$(readlink -f "$0")")"

CTL=./bin/kwin-latencyctl
# shellcheck source=scripts/lib/package-info.sh
source scripts/lib/package-info.sh
GLOBAL=()
target=$(uname -r)
while (( $# )); do
    case $1 in
        --yes) GLOBAL=(--yes); shift ;;
        --kernel) [[ $# -ge 2 ]] || { echo "--kernel needs a release" >&2; exit 1; }; target=$2; shift 2 ;;
        *) echo "unknown option: $1 (usage: ./install.sh [--yes] [--kernel REL])" >&2; exit 1 ;;
    esac
done

# The package is an Arch PKGBUILD and every lifecycle path -- build, install,
# and above all rollback -- goes through pacman. Without it the first failure is
# "pacman: command not found" from a dependency probe, which reads like a broken
# script rather than an unsupported platform. Say so before touching anything.
if ! command -v pacman >/dev/null; then
    echo "ERROR: pacman not found; this package targets Arch-based systems only" >&2
    echo "       see 'Supported scope' in README.md before porting the patches" >&2
    exit 1
fi

# --- Preflight -------------------------------------------------------------
# Four cheap checks. Each one covers a failure that has already cost a session:
# upstream version mismatch, no stock offline rollback, a gate pointing at a
# non-bootable kernel, and a pending update to the target kernel package.
echo "==> Preflight"

# 1. Repository upstream KWin version match. PKGBUILD sets pkgrel from
# KWIN_LATENCY_PKGREL so both vanilla Arch (e.g. 6.8.3-3) and CachyOS
# (e.g. 6.8.3-3.1) build a package that matches their own repository pkgrel
# while still refusing a different upstream pkgver.
build_pkgver=$(set +u; source ./PKGBUILD; printf '%s' "$pkgver")
repository_version=$(repository_kwin_version) \
    || { echo "ERROR: could not read the repository KWin version (pacman -Si kwin)" >&2; exit 1; }
repo_pkgver=$(upstream_pkgver "$repository_version")
repo_pkgrel=$(version_pkgrel "$repository_version")
if [[ $build_pkgver != "$repo_pkgver" ]]; then
    echo "ERROR: PKGBUILD targets kwin $build_pkgver but the repository has $repository_version" >&2
    echo "       the install step refuses a different upstream version; rebase PKGBUILD first" >&2
    echo "       (docs/PACKAGE_VERSIONING.md)" >&2
    exit 1
fi
export KWIN_LATENCY_PKGREL=$repo_pkgrel
echo "    repository KWin version: $repository_version (building pkgver=$build_pkgver pkgrel=$repo_pkgrel)"

# 2. A stock offline way back. Replacing the compositor with no stock package
# in the pacman cache leaves no offline rollback if the new one fails to start
# -- and a compositor that will not start is exactly when you cannot download
# one. Verify the cached archive has no kwin-latency-revision xdata and matches
# the current repository version so a stale or patched archive is never stashed
# as the rollback package.
readarray -t cache_dirs < <(pacman-conf CacheDir)
shopt -s nullglob
rollback_candidates=()
for cache_dir in "${cache_dirs[@]}"; do
    for file in "${cache_dir%/}"/kwin-[0-9]*.pkg.tar.*; do
        [[ $file == *.sig ]] || rollback_candidates+=("$file")
    done
done
shopt -u nullglob
rollback=
for file in "${rollback_candidates[@]}"; do
    version=$(package_version "$file" 2>/dev/null || true)
    [[ -n $version ]] || continue
    [[ -z $(package_revision "$file" 2>/dev/null || true) ]] || continue
    if [[ $(vercmp "$version" "$repository_version") -eq 0 ]]; then
        rollback=$file
        break
    fi
done
if [[ -z $rollback ]]; then
    echo "ERROR: no stock kwin $repository_version package in ${cache_dirs[*]} -- no offline rollback" >&2
    echo "       run: sudo pacman -Sw kwin" >&2
    exit 1
fi
echo "    stock rollback available: $(basename "$rollback")"
# The cache copy can vanish later -- paccache -r keeps three versions and a
# manual cache clean keeps none. Stash a copy the recovery instructions can
# name, so "the cache is empty" never strands a broken desktop.
mkdir -p artifacts/rollback
if [[ ! -e artifacts/rollback/$(basename "$rollback") ]]; then
    cp "$rollback" artifacts/rollback/
fi
echo "    rollback stashed: artifacts/rollback/$(basename "$rollback")"

# 3. The gate must name a kernel that can boot or nothing takes effect.
if [[ ! -d /usr/lib/modules/$target ]]; then
    available=$(find /usr/lib/modules -mindepth 1 -maxdepth 1 -printf '%f\n' 2>/dev/null | sort -V | tr '\n' ' ')
    echo "ERROR: no module tree for '$target' in /usr/lib/modules -- that kernel cannot boot" >&2
    echo "       installed kernels: ${available:-none}" >&2
    echo "       re-run with a bootable kernel: ./install.sh --kernel <release>" >&2
    exit 1
fi
echo "    kernel gate target: $target"

# 4. Target-scoped pending kernel update check. Only check the pacman package
# that owns the target kernel image, so an unrelated -lts/-rc kernel update or
# a self-built custom kernel in /usr/lib/modules never blocks the install.
target_vmlinuz="/usr/lib/modules/$target/vmlinuz"
if [[ -e $target_vmlinuz ]] && target_pkg=$(pacman -Qoq "$target_vmlinuz" 2>/dev/null); then
    command -v checkupdates >/dev/null \
        || { echo "ERROR: checkupdates not found; install pacman-contrib" >&2; exit 1; }
    # checkupdates exits 2 for "nothing to do" and 1 for real failures (e.g.
    # offline). Accept only 0 and 2 so a failed check never looks clean.
    rc=0
    updates=$(checkupdates) || rc=$?
    if (( rc != 0 && rc != 2 )); then
        echo "ERROR: checkupdates failed (exit $rc) -- cannot rule out a pending update for $target_pkg" >&2
        echo "       a wrong-kernel reboot fails closed to stock until you run './bin/kwin-latencyctl regate'." >&2
        exit 1
    fi
    pending=$(awk -v pkg="$target_pkg" '$1 == pkg' <<<"$updates")
    if [[ -n $pending ]]; then
        echo "ERROR: pending update for target kernel package '$target_pkg':" >&2
        sed 's/^/       /' <<<"$pending" >&2
        echo "       apply it and reboot first, or pass --kernel for another installed kernel." >&2
        exit 1
    fi
    echo "    no pending update for target kernel package: $target_pkg"
else
    echo "    target kernel '$target' is unowned by pacman (custom/self-built); skipping pacman update check"
fi

echo "==> Building kernel-independent package (kwin $build_pkgver-$repo_pkgrel)"
"$CTL" "${GLOBAL[@]}" build

# Ask makepkg which file this PKGBUILD writes rather than taking the newest
# file by time, which can be an older or hand-copied package. With debug in
# makepkg.conf OPTIONS (the Arch default) the list also names kwin-debug.
package=$(PKGDEST="$PACKAGE_DIR" KWIN_LATENCY_PKGREL="$repo_pkgrel" makepkg --packagelist | grep -m1 '/kwin-[0-9]' || true)
[[ -f $package ]] || { echo "the build did not produce $package" >&2; exit 1; }

# Record the locally built package in gitignored artifacts/LOCAL_RELEASE (never
# dirtying git-tracked artifacts/RELEASE) and pin its checksum in artifacts/SHA256SUMS.
revision=$(package_revision "$package")
[[ -n $revision ]] || { echo "could not read revision from $(basename "$package")" >&2; exit 1; }

pkgversion=$(package_version "$package")
[[ -n $pkgversion ]] || { echo "could not read pkgver from $(basename "$package")" >&2; exit 1; }

echo "==> Recording local candidate revision $revision, version $pkgversion in artifacts/LOCAL_RELEASE"
cat > "$LOCAL_RELEASE_FILE" <<EOF
# Machine-local validated candidate written by install.sh (gitignored).
PROJECT_REVISION=$revision
PACMAN_VERSION=$pkgversion
CANDIDATE_PACKAGE=$(basename "$package")
EOF

checksum=$(sha256sum "$package" | awk '{ print $1 }')
entry="packages/$(basename "$package")"
if [[ -f $MANIFEST ]] && grep -qs "  ${entry}\$" "$MANIFEST"; then
    sed -i "s|^[0-9a-f]\{64\}  ${entry}\$|${checksum}  ${entry}|" "$MANIFEST"
else
    printf '%s  %s\n' "$checksum" "$entry" >> "$MANIFEST"
fi

echo "==> Installing $(basename "$package") (gate: $target)"
"$CTL" "${GLOBAL[@]}" install --package "$package" --kernel "$target"

cat <<'EOF'

==> Done. Reboot to start the new compositor.

    The reviewed policy is on. Revision 32 and later ship enabled, so the
    compositor you reboot into runs every behaviour, as long as the kernel you
    boot matches /etc/kwin-latency/allowed-kernel.

    After future kernel updates, no KWin rebuild is required -- simply approve
    the new kernel once:

        ./bin/kwin-latencyctl regate

    If something misbehaves, turn the policy off for the whole session:

        ./bin/kwin-latencyctl disable

    Or for one game only, put this in its Steam launch options:

        kwin-latency-game --off -- %command%

    That sets the policy for the title, restores the previous state when it
    exits -- crash or kill included -- and leaves the rest of the session alone.
    Each behaviour also has its own key in the kwinrc LatencyExperiment group,
    so a single one can be set to false.

    Confirm what is actually live:

        ./bin/kwin-latencyctl status

    Read the "Opt-in (kwinrc)" and "Kernel gate" lines. If the gate does not
    match uname -r, every patch fails closed to stock behaviour and any
    measurement you take is meaningless.

    Then confirm the lock screen is back:

        busctl --user list | grep -i screensaver

    That should show org.freedesktop.ScreenSaver owned by kwin_wayland.
    If it does, Meta+L works. To opt back out: ./bin/kwin-latencyctl disable
    To remove the patched compositor entirely: make rollback
EOF
