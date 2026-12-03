#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-only
#
# Build a CachyOS Proton package that carries this collection's Wine set.
#
# Clones proton-cachyos at the commit in base.json, checks that its wine
# submodule is the base of the Wine set, applies the set with apply.sh and
# runs Proton's own container build to "make redist". The result is a
# <build-name>.tar.xz that unpacks into Steam's compatibilitytools.d.
set -euo pipefail

here=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd)
root=$(cd -- "$here/../../.." && pwd)
wine_set="$root/wine/cachyos-11.0-20261203"

build_name=proton-cachyos-exp-11.0-20261203-r5
engine=podman
jobs=$(nproc)
# Piper's onnxruntime-linux-x64-1.14.1.tgz download from GitHub returns 404
# (checked 2026-11-27), so a build with text-to-speech fails; it is opt-in.
with_tts=0
configure_options=()
# Measured for this base: 12 GB Git data, 6.7 GB sources, 14 GB build tree,
# 7 GB SDK container image and 1.2 GB ccache.
required_free_gib=40

usage() {
	cat <<EOF
usage: $0 [options] WORKDIR

Builds into WORKDIR/proton-cachyos/build (about 40 GB free space needed,
including the SDK container image).

  --build-name NAME        name shown in Steam (default: $build_name)
  --container-engine NAME  podman or docker (default: $engine)
  --jobs N                 parallel make jobs (default: $jobs)
  --ccache                 reuse ~/.ccache between builds
  --with-tts               build the text-to-speech libraries (their
                           download is currently broken upstream)
EOF
}

die() {
	echo "build.sh: $*" >&2
	exit 1
}

json_field() {
	python3 -c 'import json, sys; print(json.load(open(sys.argv[1]))[sys.argv[2]])' "$1" "$2"
}

workdir=
while [ $# -gt 0 ]; do
	case $1 in
	--build-name) build_name=${2:?}; shift 2 ;;
	--container-engine) engine=${2:?}; shift 2 ;;
	--jobs) jobs=${2:?}; shift 2 ;;
	--ccache) configure_options+=(--enable-ccache); shift ;;
	--with-tts) with_tts=1; shift ;;
	-h|--help) usage; exit 0 ;;
	-*) usage >&2; exit 2 ;;
	*) [ -z "$workdir" ] || die "only one WORKDIR"; workdir=$1; shift ;;
	esac
done
[ -n "$workdir" ] || { usage >&2; exit 2; }
[ "$with_tts" = 1 ] || configure_options+=(--without-tts)

repository=$(json_field "$here/base.json" repository)
proton_commit=$(json_field "$here/base.json" commit)
wine_commit=$(json_field "$wine_set/base.json" commit)

mkdir -p "$workdir"
src=$(cd -- "$workdir" && pwd)/proton-cachyos

free_gib=$(df --output=avail -BG "$workdir" | tail -n 1 | tr -dc 0-9)
if [ ! -d "$src/.git" ] && [ "$free_gib" -lt "$required_free_gib" ]; then
	die "$workdir has ${free_gib} GB free; a first build needs about ${required_free_gib} GB"
fi

if [ ! -d "$src/.git" ]; then
	git clone --no-checkout "$repository" "$src"
fi
# A resumed run already has the commit, and may have no network.
git -C "$src" cat-file -e "$proton_commit^{commit}" 2>/dev/null ||
	git -C "$src" fetch origin "$proton_commit"
git -C "$src" checkout -q --detach "$proton_commit"
# An interrupted clone leaves untracked files that block the next checkout;
# a forced update replaces them.  It also reverts the Wine set, which the
# stamp check below then applies again.  Local changes in any other
# submodule are someone's work, so name them and stop instead of
# discarding them.
if ! git -C "$src" submodule update --init --recursive; then
	changed=$(git -C "$src" submodule foreach --quiet --recursive \
		'[ "$sm_path" = wine ] || git diff --quiet HEAD 2>/dev/null || echo "$displaypath"')
	[ -z "$changed" ] ||
		die "submodule update failed and these submodules have local changes: $changed"
	echo "build.sh: submodule update failed, retrying with --force" >&2
	git -C "$src" submodule update --init --recursive --force
fi

pinned=$(git -C "$src" rev-parse "HEAD:wine")
[ "$pinned" = "$wine_commit" ] ||
	die "proton-cachyos pins wine $pinned, the Wine set needs $wine_commit"

# The stamp records the series and the diff it produced, so a run that was
# interrupted resumes and a tree holding an older version of the set is
# reverted and patched again; any other change to the wine tree stops the
# build.
stamp="$src/.experimental-patches-wine"
series_id=$(cd "$wine_set" && cat series $(cat series) | sha256sum | cut -d' ' -f1)
wine_diff_id() { git -C "$src/wine" diff | sha256sum | cut -d' ' -f1; }
stamp_series= stamp_diff= applied=0
[ -f "$stamp" ] && read -r stamp_series stamp_diff < "$stamp"
if [ -n "$stamp_diff" ] && [ "$stamp_diff" = "$(wine_diff_id)" ]; then
	if [ "$stamp_series" = "$series_id" ]; then
		applied=1
	else
		echo "Reverting an older version of the Wine set"
		git -C "$src/wine" checkout -- .
	fi
fi
if [ "$applied" = 1 ]; then
	echo "Wine set already applied"
elif git -C "$src/wine" diff --quiet; then
	bash "$root/scripts/apply.sh" "$wine_set" "$src/wine"
	echo "$series_id $(wine_diff_id)" > "$stamp"
else
	die "$src/wine has other local changes; reset it with: git -C $src/wine checkout -- ."
fi

# The flags of CachyOS's x86_64 release build (.github/workflows/release.yml
# and _job_build.yml at the pinned commit); set them in the environment to
# build another variant.
export CFLAGS=${CFLAGS:--O3 -march=nocona -mtune=core-avx2}
export RUSTFLAGS=${RUSTFLAGS:--Copt-level=3 -Ctarget-cpu=nocona}
export USE_LTO=${USE_LTO:-0}

mkdir -p "$src/build"
cd "$src/build"
../configure.sh --build-name="$build_name" --container-engine="$engine" "${configure_options[@]}"

# Proton's make rules do not regenerate compatibilitytool.vdf when the build
# name changes, and "make redist" moves its output into an existing folder of
# the same name instead of replacing it.  Remove both so the package is clean.
rm -f dist/compatibilitytool.vdf
rm -rf "$build_name" "$build_name.tar.xz" "$build_name.sha512sum"

make -j"$jobs" redist

echo
echo "Package: $src/build/$build_name.tar.xz"
echo "Install into the compatibilitytools.d of the Steam you use:"
echo "  native:  tar -xJf $src/build/$build_name.tar.xz -C ~/.local/share/Steam/compatibilitytools.d/"
echo "  Flatpak: tar -xJf $src/build/$build_name.tar.xz -C ~/.var/app/com.valvesoftware.Steam/data/Steam/compatibilitytools.d/"
