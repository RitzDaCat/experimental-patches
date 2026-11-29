# Readers of package metadata and the places the build keeps its results,
# shared by bin/kwin-latencyctl and install.sh. Sourced, not run.

ARTIFACTS_DIR=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/../.." && pwd)/artifacts
PACKAGE_DIR=$ARTIFACTS_DIR/packages
# The promoted revision, version and package file name, as KEY=value lines.
RELEASE_FILE=$ARTIFACTS_DIR/RELEASE
# Machine-local checksums of the packages install.sh promoted.
MANIFEST=$ARTIFACTS_DIR/SHA256SUMS

# Print the version of KWin the configured repository would install, or fail.
# pacman translates the "Version" label, so the query runs in the C locale.
repository_kwin_version() {
    local version
    version=$(LC_ALL=C pacman -Si kwin 2>/dev/null \
        | awk -F ' *: *' '$1 == "Version" { print $2; exit }')
    [[ -n $version ]] && printf '%s\n' "$version"
}

# Print what follows PREFIX on the first .PKGINFO line that starts with it.
# The metadata is read into a variable rather than piped: awk exits on the
# first match, which SIGPIPEs bsdtar, and under `set -o pipefail` that fails
# the whole pipeline.
pkginfo_after() {
    local package=$1 prefix=$2 pkginfo
    pkginfo=$(bsdtar -xOf "$package" .PKGINFO) || return
    awk -v prefix="$prefix" \
        'index($0, prefix) == 1 { print substr($0, length(prefix) + 1); exit }' <<<"$pkginfo"
}

package_name() {
    pkginfo_after "$1" 'pkgname = '
}

# The full pacman version: epoch, pkgver and pkgrel.
package_version() {
    pkginfo_after "$1" 'pkgver = '
}

# The project revision PKGBUILD records as xdata; empty for a stock package.
package_revision() {
    pkginfo_after "$1" 'xdata = kwin-latency-revision='
}
