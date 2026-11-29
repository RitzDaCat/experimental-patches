#!/usr/bin/env bash
# Build and install the latest patched KWin.
#
# Usage: ./install.sh [--yes] [--kernel REL]
#
# Runs the preflight checks, builds the package (makepkg installs the missing
# build dependencies), then installs it. Reboot afterwards -- a Wayland
# compositor cannot be replaced in place.
#
# --kernel REL bakes that release in as the experiment gate instead of the
# running kernel, for when the next boot is a different installed kernel.

set -euo pipefail

cd "$(dirname "$(readlink -f "$0")")"

CTL=./bin/kwin-latencyctl
# shellcheck source=scripts/lib/package-info.sh
source scripts/lib/package-info.sh
GLOBAL=()
target=$(uname -r)
# Set only by --kernel. A plain install relies on the gate baked into the
# package and removes the environment.d profile; a named kernel also writes
# the profile.
INSTALL_KERNEL=()
while (( $# )); do
    case $1 in
        --yes) GLOBAL=(--yes); shift ;;
        --kernel) [[ $# -ge 2 ]] || { echo "--kernel needs a release" >&2; exit 1; }; target=$2; INSTALL_KERNEL=(--kernel "$2"); shift 2 ;;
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
# no way back, a gate pointing at the wrong kernel, a reboot that silently
# moves the kernel out from under the gate, and a build the install step then
# refuses.
echo "==> Preflight"

# 1. A way back. Replacing the compositor with no stock package in the pacman
# cache leaves no offline rollback if the new one fails to start -- and a
# compositor that will not start is exactly when you cannot download one.
# Search every CacheDir pacman.conf names, for any compression makepkg or the
# repository uses. Require a digit after "kwin-" so this matches kwin-6.7.4-...
# and not a different package that merely starts with the same prefix, such as
# kwin-x11.
readarray -t cache_dirs < <(pacman-conf CacheDir)
shopt -s nullglob
rollback_candidates=()
for cache_dir in "${cache_dirs[@]}"; do
    for file in "${cache_dir%/}"/kwin-[0-9]*.pkg.tar.*; do
        [[ $file == *.sig ]] || rollback_candidates+=("$file")
    done
done
shopt -u nullglob
# The newest by version, not by file time: a cache restored or copied from
# another machine carries times that say nothing about the versions.
rollback=
rollback_version=
for file in "${rollback_candidates[@]}"; do
    # kwin-VERSION-PKGREL-ARCH.pkg.tar.*
    version=${file##*/kwin-}
    version=${version%.pkg.tar.*}
    version=${version%-*}
    if [[ -z $rollback || $(vercmp "$version" "$rollback_version") -gt 0 ]]; then
        rollback=$file
        rollback_version=$version
    fi
done
if [[ -z $rollback ]]; then
    echo "ERROR: no kwin package in ${cache_dirs[*]} -- no offline rollback" >&2
    echo "       run: sudo pacman -Sw kwin" >&2
    exit 1
fi
echo "    rollback available: $(basename "$rollback")"
# The cache copy can vanish later -- paccache -r keeps three versions and a
# manual cache clean keeps none. Stash a copy the recovery instructions can
# name, so "the cache is empty" never strands a broken desktop. cp -n exits
# nonzero on newer coreutils when the file exists, so test instead.
mkdir -p artifacts/rollback
if [[ ! -e artifacts/rollback/$(basename "$rollback") ]]; then
    cp "$rollback" artifacts/rollback/
fi
echo "    rollback stashed: artifacts/rollback/$(basename "$rollback")"

# 2. A pending kernel update changes uname -r at the next reboot. Every patch
# is gated on an exact kernel release string, so installing now and rebooting
# into a different kernel disables the whole series -- silently, because the
# gate fails closed to stock behaviour rather than erroring.
# checkupdates must exist. With pacman-contrib absent the pipeline failed, the
# trailing `|| true` swallowed it, and this printed "no pending kernel update" --
# the exact false clearance the check is here to prevent.
command -v checkupdates >/dev/null \
    || { echo "ERROR: checkupdates not found; install pacman-contrib" >&2; exit 1; }
# checkupdates exits 2 for "nothing to do" and 1 for real failures -- notably
# `die 'Cannot fetch updates'` with no network (/usr/bin/checkupdates:151). A
# bare `|| true` collapses those two into each other, so an offline run reports
# "no pending kernel update" while a kernel upgrade is queued. Accept only 0
# and 2; anything else means we could not rule a kernel update out.
rc=0
updates=$(checkupdates) || rc=$?
if (( rc != 0 && rc != 2 )); then
    echo "ERROR: checkupdates failed (exit $rc) -- cannot rule out a kernel update" >&2
    echo "       a wrong-kernel install fails closed to stock and measures nothing." >&2
    exit 1
fi
# A kernel package is one that owns a kernel image in /usr/lib/modules, under
# any name (linux, linux-lts, linux-zen, linux-cachyos-*, ...). A name pattern
# such as linux* also catches linux-firmware and linux-api-headers, whose
# updates do not change uname -r.
if ! kernel_owners=$(pacman -Qoq /usr/lib/modules/*/vmlinuz); then
    echo "ERROR: a kernel image in /usr/lib/modules belongs to no package;" >&2
    echo "       cannot tell which updates change uname -r" >&2
    exit 1
fi
kernel_packages=$(sort -u <<<"$kernel_owners")
pending=$(awk 'NR == FNR { kernel[$1]; next } $1 in kernel' \
    <(printf '%s\n' "$kernel_packages") - <<<"$updates")
if [[ -n $pending ]]; then
    echo "ERROR: kernel update pending -- rebooting would change uname -r:" >&2
    sed 's/^/       /' <<<"$pending" >&2
    echo "       apply it and reboot first, then re-run this script." >&2
    exit 1
fi
echo "    no pending kernel update"

# 3. The gate must name a kernel that can boot or nothing takes effect. That is
# the running kernel unless --kernel says otherwise. A stale gate in an
# environment.d profile needs no fix here: the install step below removes the
# profile, or rewrites it for --kernel.
[[ -d /usr/lib/modules/$target ]] \
    || { echo "ERROR: no module tree for '$target' in /usr/lib/modules -- that kernel cannot boot" >&2; exit 1; }
echo "    kernel gate target: $target"

# 4. kwin-latencyctl install refuses a package whose version differs from the
# repository's (docs/PACKAGE_VERSIONING.md). PKGBUILD pins one repository's
# pkgrel, so on another distribution, or after the repository moved, say so
# now rather than after the build.
build_version=$(set +u; source ./PKGBUILD; printf '%s' "${epoch:+$epoch:}$pkgver-$pkgrel")
repository_version=$(repository_kwin_version) \
    || { echo "ERROR: could not read the repository KWin version (pacman -Si kwin)" >&2; exit 1; }
if [[ $(vercmp "$build_version" "$repository_version") -ne 0 ]]; then
    echo "ERROR: PKGBUILD builds kwin $build_version but the repository has $repository_version" >&2
    echo "       the install step refuses a version that differs; rebase PKGBUILD first" >&2
    echo "       (docs/PACKAGE_VERSIONING.md)" >&2
    exit 1
fi
echo "    package version matches the repository: $build_version"

echo "==> Building package (kernel gate: $target)"
"$CTL" "${GLOBAL[@]}" build --kernel "$target"

# Ask makepkg which file this PKGBUILD writes rather than taking the newest
# file by time, which can be an older or hand-copied package. With debug in
# makepkg.conf OPTIONS (the Arch default) the list also names kwin-debug.
package=$(PKGDEST="$PACKAGE_DIR" makepkg --packagelist | grep -m1 '/kwin-[0-9]' || true)
[[ -f $package ]] || { echo "the build did not produce $package" >&2; exit 1; }

# kwin-latencyctl refuses to install a package whose revision does not match
# artifacts/RELEASE, and warns about one whose hash is not pinned in the
# machine-local artifacts/SHA256SUMS. Promote the package just built to be the
# validated candidate. This is the manual review gate -- if you would rather
# review before installing, stop using this script and update RELEASE and
# SHA256SUMS yourself, then run: make install
revision=$(package_revision "$package")
[[ -n $revision ]] || { echo "could not read revision from $(basename "$package")" >&2; exit 1; }

pkgversion=$(package_version "$package")
[[ -n $pkgversion ]] || { echo "could not read pkgver from $(basename "$package")" >&2; exit 1; }

echo "==> Recording revision $revision, version $pkgversion as the validated candidate"
sed -i "s/^PROJECT_REVISION=.*/PROJECT_REVISION=$revision/" "$RELEASE_FILE"
# PACMAN_VERSION and CANDIDATE_PACKAGE have to move with the package. Promoting
# only the revision is what broke the 6.7.3 -> 6.7.4 bump: verify_package
# compares the built version against PACMAN_VERSION and rejects the install as
# an "unsafe candidate" while every other step reports success.
sed -i "s/^PACMAN_VERSION=.*/PACMAN_VERSION=$pkgversion/" "$RELEASE_FILE"
sed -i "s|^CANDIDATE_PACKAGE=.*|CANDIDATE_PACKAGE=$(basename "$package")|" "$RELEASE_FILE"

checksum=$(sha256sum "$package" | awk '{ print $1 }')
entry="packages/$(basename "$package")"
if grep -qs "  ${entry}\$" "$MANIFEST"; then
    sed -i "s|^[0-9a-f]\{64\}  ${entry}\$|${checksum}  ${entry}|" "$MANIFEST"
else
    printf '%s  %s\n' "$checksum" "$entry" >> "$MANIFEST"
fi

echo "==> Installing $(basename "$package")"
"$CTL" "${GLOBAL[@]}" install --package "$package" "${INSTALL_KERNEL[@]}"

cat <<'EOF'

==> Done. Reboot to start the new compositor.

    The reviewed policy is on. Revision 32 and later ship enabled, so the
    compositor you reboot into runs every behaviour, as long as the baked
    kernel gate matches the kernel you boot.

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

    Read the "Opt-in (kwinrc)" line, and check the baked gate matches uname -r.
    If the gate does not match, every patch fails closed to stock behaviour and
    any measurement you take is meaningless. Booting a different installed
    kernel than the one you built on? Rebuild with: ./install.sh --kernel REL

    Then confirm the lock screen is back:

        busctl --user list | grep -i screensaver

    That should show org.freedesktop.ScreenSaver owned by kwin_wayland.
    If it does, Meta+L works. To opt back out: ./bin/kwin-latencyctl disable
    To remove the patched compositor entirely: make rollback
EOF
