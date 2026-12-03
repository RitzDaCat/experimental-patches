#!/usr/bin/env bash
# Boot a kernel built from SOURCE in QEMU with emulated USB devices and check
# the interval each interrupt endpoint is serviced at.
#
#   kernel/usb-hid-poll/vm/check_usb_hid_poll_vm.sh SOURCE BUILD
#
# SOURCE is a kernel tree with kernel/usb-hid-poll/cachyos-7.3 applied; BUILD is the
# output directory (O=) for the test kernel. Needs clang and lld (LLVM=1),
# zig for the static PID 1 and qemu-system-x86_64; KVM is not needed.
#
# Catches: HID endpoints still serviced at the interval the device asked for
# (the patch missing or reverted), and non-HID endpoints changed by it.

set -euo pipefail

harness=$(cd "$(dirname "$0")" && pwd)
source_tree=$(realpath "$1")
build=$(realpath -m "$2")
vm_timeout_s=150
mkdir -p "$build"

make -C "$source_tree" -s LLVM=1 O="$build" tinyconfig
"$source_tree/scripts/kconfig/merge_config.sh" -m -O "$build" \
    "$build/.config" "$harness/vm.config" >/dev/null
make -C "$source_tree" -s LLVM=1 O="$build" olddefconfig
while IFS= read -r option; do
    grep -qx "$option" "$build/.config" ||
        { echo "test kernel config lacks $option" >&2; exit 1; }
done < "$harness/vm.config"
make -C "$source_tree" -s LLVM=1 O="$build" -j"$(nproc)" bzImage

# The host's busybox and libc may use instructions that QEMU's software CPU
# lacks, so PID 1 is a static musl binary for the baseline x86-64 ISA.
zig cc -target x86_64-linux-musl -mcpu=baseline -static -O2 \
    -Wall -Wextra -Werror -o "$build/usb-hid-poll-init" "$harness/init.c"
printf '%s\n' "dir /dev 0755 0 0" "nod /dev/console 0600 0 0 c 5 1" \
    "dir /proc 0755 0 0" "dir /sys 0755 0 0" \
    "file /init $build/usb-hid-poll-init 0755 0 0" |
    "$build/usr/gen_init_cpio" - > "$build/usb-hid-poll.cpio"

# A full-speed keyboard, a high-speed mouse and a full-speed hub on xHCI, and
# a high-speed tablet on EHCI. With the two root hubs of qemu-xhci and the one
# of usb-ehci that is seven interfaces.
log=$build/usb-hid-poll-vm.log
timeout "$vm_timeout_s" qemu-system-x86_64 -machine q35 -cpu max -m 256M \
    -nographic -no-reboot \
    -kernel "$build/arch/x86/boot/bzImage" -initrd "$build/usb-hid-poll.cpio" \
    -append "console=ttyS0 loglevel=4 panic=-1 usbtest.intf=7" \
    -device qemu-xhci,id=xhci \
    -device usb-kbd,bus=xhci.0,usb_version=1 \
    -device usb-mouse,bus=xhci.0 \
    -device usb-hub,bus=xhci.0 \
    -device usb-ehci,id=ehci \
    -device usb-tablet,bus=ehci.0 2>&1 | tr -d '\r' > "$log"
grep -aq '^DONE' "$log" || { echo "VM did not finish; see $log" >&2; exit 1; }

failed=0
expect() {
    local what=$1 pattern=$2
    if grep -aqE "$pattern" "$log"; then
        echo "ok   $what"
    else
        echo "FAIL $what" >&2
        failed=1
    fi
}

grep -aE 'FOUND|^EP .* class=0[39] .*product=QEMU' "$log"
expect "full-speed HID keyboard parsed at 1 ms" \
    '^EP .* class=03 .* bInterval=01 interval=1ms product=QEMU USB Keyboard$'
expect "high-speed HID mouse parsed at 125 us" \
    '^EP .* class=03 .* bInterval=01 interval=125us product=QEMU USB Mouse$'
expect "high-speed HID tablet parsed at 125 us" \
    '^EP .* class=03 .* bInterval=01 interval=125us product=QEMU USB Tablet$'
expect "hub (not HID) keeps its own 255 ms" \
    '^EP .* class=09 .* bInterval=ff interval=255ms product=QEMU USB Hub$'

# What xHCI services: the keyboard at 1000 us, the mouse at 125 us and the
# hub at 128000 us (xHCI rounds 255 ms down to a power of two).
xhci=$(grep -a 'Type Int IN' "$log" |
    sed -E 's/.* interval ([0-9]+) us .*/\1/' | sort -n | tr '\n' ' ')
echo "xHCI interrupt IN intervals (us): $xhci"
[[ $xhci == "125 1000 128000 " ]] || { echo "FAIL xHCI intervals" >&2; failed=1; }

# EHCI: the tablet's queue head is in every frame with S-mask 0xff, one
# transaction per microframe.
expect "EHCI services the tablet every microframe" '^PERIODIC +0: +qh0-00ff/'

exit "$failed"
