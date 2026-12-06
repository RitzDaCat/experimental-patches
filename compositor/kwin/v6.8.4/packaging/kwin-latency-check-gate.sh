#!/usr/bin/env bash
# alpm hook helper for the kwin latency experiment. Two modes:
#
#   kernel    PostTransaction after a kernel image under /usr/lib/modules/*/vmlinuz
#             changes. Warns when the module tree for the release recorded in
#             /etc/kwin-latency/allowed-kernel is gone, because the next boot
#             fails closed to stock until the gate is refreshed.
#
#   replaced  PreTransaction before the kwin package changes. One neutral line:
#             this fires for the repository package replacing the patched build
#             AND for a new experiment build replacing the old one, so it only
#             points at status.
#
# Runs as root inside a pacman transaction. It must never fail the transaction,
# so every path exits 0, and missing tools degrade to silence rather than error.

set -u

GATE_DIR=/etc/kwin-latency
GATE_FILE=$GATE_DIR/allowed-kernel

# Read the root-owned allowed-kernel gate file, mirroring KWin's own safety
# checks (root-owned dir & regular file, not symlinked, not group/world writable).
allowed_release() {
    [[ -d $GATE_DIR && ! -L $GATE_DIR ]] || return 0
    [[ -f $GATE_FILE && ! -L $GATE_FILE ]] || return 0
    local dir_meta file_meta
    dir_meta=$(stat -c '%u %a' "$GATE_DIR" 2>/dev/null) || return 0
    file_meta=$(stat -c '%u %a' "$GATE_FILE" 2>/dev/null) || return 0
    local dir_uid dir_mode file_uid file_mode
    read -r dir_uid dir_mode <<<"$dir_meta"
    read -r file_uid file_mode <<<"$file_meta"
    [[ $dir_uid == 0 && $file_uid == 0 ]] || return 0
    (( (8#$dir_mode & 0022) == 0 && (8#$file_mode & 0022) == 0 )) || return 0
    local line
    IFS= read -r line < "$GATE_FILE" 2>/dev/null || true
    line=${line%$'\r'}
    printf '%s\n' "$line"
}

case ${1:-} in
    kernel)
        allowed=$(allowed_release)
        [[ -n $allowed ]] || exit 0
        if [[ ! -d /usr/lib/modules/$allowed ]]; then
            echo "==> WARNING: kwin latency experiment gate kernel '$allowed' has no module tree left."
            echo "    After a reboot the compositor fails closed to stock behavior on every patch."
            echo "    No KWin rebuild is required: after booting the new kernel, run:"
            echo "        ./bin/kwin-latencyctl regate"
            echo "    (or stage a specific installed kernel before rebooting: ./bin/kwin-latencyctl regate --kernel REL)"
        fi
        ;;
    replaced)
        echo "==> kwin is being replaced. If this is the repository package, the latency"
        echo "    experiment is removed with it. Run ./bin/kwin-latencyctl status afterwards."
        ;;
esac
exit 0
