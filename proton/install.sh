#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-only
#
# Install, list and remove this collection's Proton builds in Steam.
# Runs as your normal user and only touches Steam's compatibilitytools.d.
set -euo pipefail

repository=RitzDaCat/experimental-patches
prefix=proton-cachyos-exp-
# Left in every folder this script installs; it removes nothing without it.
marker=.installed-by-experimental-patches
# Measured for r11: 1.6 GB unpacked, plus the package while it unpacks.
required_free_mib=3000

usage() {
	cat <<EOF
usage: $0 COMMAND [options]

  install [NAME]        download and install a release (default: the newest)
  install --file FILE   install a package that build.sh made
  uninstall [NAME]      remove a build that this script installed
  list                  show the builds that this script installed

  --reinstall           replace a build that is already installed
  --flatpak             use the Flatpak Steam
  --steam-dir DIR       use the Steam data folder DIR
  -h, --help            show this help
EOF
}

die() {
	echo "install.sh: $*" >&2
	exit 1
}

is_steam_dir() {
	[ -d "$1/steamapps" ] || [ -f "$1/steam.sh" ]
}

find_steam_dir() {
	local flatpak_dir="$HOME/.var/app/com.valvesoftware.Steam/data/Steam" dir

	if [ -n "$steam_dir" ]; then
		is_steam_dir "$steam_dir" || die "$steam_dir is not a Steam data folder"
	elif [ "$flatpak" = 1 ]; then
		is_steam_dir "$flatpak_dir" || die "the Flatpak Steam has no data in $flatpak_dir; start it once first"
		steam_dir=$flatpak_dir
	else
		for dir in "${XDG_DATA_HOME:-$HOME/.local/share}/Steam" "$HOME/.steam/root" "$flatpak_dir"; do
			is_steam_dir "$dir" || continue
			if [ -z "$steam_dir" ]; then
				steam_dir=$dir
			elif [ "$dir" = "$flatpak_dir" ]; then
				echo "Also found the Flatpak Steam; add --flatpak to use that one."
			fi
		done
		[ -n "$steam_dir" ] || die "Steam not found; start it once first, or pass --steam-dir DIR"
	fi
	steam_dir=$(cd -- "$steam_dir" && pwd -P)
	tools=$steam_dir/compatibilitytools.d
}

# A folder on the same file system, so that a build appears in Steam's folder,
# or goes away, in one rename. Steam only looks for builds one level deep.
staging=
make_staging() {
	staging=$(mktemp -d "$tools/.experimental-patches.XXXXXX")
}
cleanup() {
	[ -z "$staging" ] || rm -rf -- "$staging"
}
trap cleanup EXIT
trap 'exit 130' INT
trap 'exit 143' TERM

check_name() {
	[[ $1 =~ ^[A-Za-z0-9][A-Za-z0-9._+-]*$ ]] || die "not a valid build name: $1"
}

is_ours() {
	[ ! -L "$1" ] && [ -f "$1/$marker" ]
}

installed() {
	local dir
	for dir in "$tools"/*/; do
		dir=${dir%/}
		if is_ours "$dir"; then echo "${dir##*/}"; fi
	done
}

check_not_running() {
	local file words
	for file in /proc/[0-9]*/cmdline; do
		words=()
		mapfile -d '' -t words 2>/dev/null < "$file" || continue
		if [[ "${words[*]}" == *"$1/"* ]]; then
			die "a game is using ${1##*/}; close it first"
		fi
	done
}

download() {
	curl -fL --proto '=https' --retry 3 "$@"
}

# Sets package to a downloaded file and expects its checksum next to it.
fetch_release() {
	local wanted=$1 releases url urls=()

	releases=$(download -sS "https://api.github.com/repos/$repository/releases?per_page=100") ||
		die "could not read the list of releases from GitHub"
	mapfile -t urls < <(grep -oE "https://[^\"]*/${prefix}[^\"/]*\.tar\.xz\"" <<< "$releases" | tr -d '"')
	for url in "${urls[@]}"; do
		if [ -z "$wanted" ] || [ "${url##*/}" = "$wanted.tar.xz" ]; then
			package=$staging/${url##*/}
			echo "Downloading ${url##*/}"
			download --progress-bar -o "$package" "$url" || die "download failed: $url"
			download -sS -o "${package%.tar.xz}.sha512sum" "${url%.tar.xz}.sha512sum" ||
				die "the release has no checksum for ${url##*/}"
			return
		fi
	done
	[ -z "$wanted" ] || die "no release has a build named $wanted"
	die "no packaged build has been released yet; build one with build.sh and use --file"
}

verify_package() {
	local sums=${package%.tar.xz}.sha512sum expected actual

	if [ ! -f "$sums" ]; then
		echo "No ${sums##*/} next to the package; not checking it."
		return
	fi
	expected=$(awk -v name="${package##*/}" '{ sub(/^\*/, "", $2); if ($2 == name) print $1 }' "$sums")
	[ -n "$expected" ] || die "${sums##*/} does not list ${package##*/}"
	actual=$(sha512sum < "$package")
	[ "${actual%% *}" = "$expected" ] || die "checksum mismatch: ${package##*/} is damaged or changed"
	echo "Checksum OK"
}

cmd_install() {
	local package=$file name new free entries=()

	if [ -n "$package" ]; then
		[ -f "$package" ] || die "no such file: $package"
		[[ $package == *.tar.xz ]] || die "expected a .tar.xz package: $package"
	fi

	mkdir -p "$tools"
	free=$(df --output=avail -BM "$tools" | tail -n 1 | tr -dc 0-9)
	[ "$free" -ge "$required_free_mib" ] ||
		die "$tools has $free MB free; installing needs about $required_free_mib MB"

	make_staging
	[ -n "$package" ] || fetch_release "$build"
	verify_package

	echo "Unpacking"
	mkdir "$staging/new"
	tar -xJf "$package" --no-same-owner -C "$staging/new" || die "could not unpack ${package##*/}"
	shopt -s nullglob dotglob
	entries=("$staging/new"/*)
	shopt -u nullglob dotglob
	new=${entries[0]:-}
	[ "${#entries[@]}" = 1 ] && [ ! -L "$new" ] && [ -f "$new/proton" ] &&
		[ -f "$new/compatibilitytool.vdf" ] && [ -f "$new/toolmanifest.vdf" ] ||
		die "${package##*/} is not a Proton package"
	name=${new##*/}
	check_name "$name"

	if [ -e "$tools/$name" ] || [ -L "$tools/$name" ]; then
		is_ours "$tools/$name" || die "$tools/$name exists and was not installed by this script; leaving it alone"
		if [ "$reinstall" = 0 ]; then
			echo "$name is already installed. Use --reinstall to replace it."
			return
		fi
		check_not_running "$tools/$name"
		mv -T -- "$tools/$name" "$staging/old"
	fi
	: > "$new/$marker"
	if ! mv -T -- "$new" "$tools/$name"; then
		[ ! -e "$staging/old" ] || mv -T -- "$staging/old" "$tools/$name"
		die "could not move the build into $tools"
	fi

	echo
	echo "Installed $name in $tools"
	echo "Restart Steam, then pick it in the game's Properties, Compatibility."
	echo "To remove it: bash ${0@Q} uninstall $name${location:+ ${location[*]@Q}}"
}

cmd_uninstall() {
	local name=$build names=()

	if [ -z "$name" ]; then
		mapfile -t names < <(installed)
		[ "${#names[@]}" != 0 ] || die "this script has installed nothing in $tools"
		if [ "${#names[@]}" != 1 ]; then
			printf 'Installed: %s\n' "${names[@]}" >&2
			die "more than one build is installed; name the one to remove"
		fi
		name=${names[0]}
	fi
	check_name "$name"
	[ -e "$tools/$name" ] || die "$name is not installed in $tools"
	is_ours "$tools/$name" || die "$tools/$name was not installed by this script; leaving it alone"
	check_not_running "$tools/$name"

	make_staging
	mv -T -- "$tools/$name" "$staging/old"
	cleanup
	staging=

	echo "Removed $name. Your games, saves and other Proton versions were not touched."
	echo "Restart Steam, and pick another Proton for games that were set to it."
}

cmd_list() {
	local names=()

	mapfile -t names < <(installed)
	if [ "${#names[@]}" = 0 ]; then
		echo "Nothing installed by this script in $tools"
	else
		printf '%s\n' "${names[@]}"
	fi
}

command=
build=
file=
reinstall=0
flatpak=0
steam_dir=
location=()
while [ $# -gt 0 ]; do
	case $1 in
	-h|--help) usage; exit 0 ;;
	--file) file=${2:?--file needs a package}; shift 2 ;;
	--steam-dir) steam_dir=${2:?--steam-dir needs a folder}; location=("$1" "$2"); shift 2 ;;
	--flatpak) flatpak=1; location=("$1"); shift ;;
	--reinstall) reinstall=1; shift ;;
	-*) usage >&2; exit 2 ;;
	*)
		if [ -z "$command" ]; then command=$1
		elif [ -z "$build" ]; then build=$1
		else usage >&2; exit 2
		fi
		shift ;;
	esac
done

case $command in
install|uninstall|list) ;;
*) usage >&2; exit 2 ;;
esac
[ "$EUID" != 0 ] || die "run this as your normal user, not as root"
[ -z "$file" ] || [ -z "$build" ] || die "give a build name or --file, not both"
[ -z "$build" ] || check_name "$build"

find_steam_dir
"cmd_$command"
