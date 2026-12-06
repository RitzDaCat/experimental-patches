# USB HID minimum-interval polling for CachyOS 7.3

Forces USB core to parse every HID-class interrupt endpoint at `bInterval = 1`
(1 ms at low/full speed, 125 us / 8 kHz at high speed and above) before the
host controller programs its endpoint context, drops the ineffective `usbhid`
`mousepoll`/`kbpoll`/`jspoll` module overrides and `HID_QUIRK_FULLSPEED_INTERVAL`,
and appends `-exp` via `localversion.30-exp`.

Pinned to exact CachyOS tag `cachyos-7.3.8-1` (`6cbeb8c5e34e`) in
[base.json](base.json) and [base.sha256](base.sha256).

## Patches

| # | Patch | What it does |
| --- | --- | --- |
| 1 | [usb: core: service HID interrupt endpoints at the shortest interval](0001-usb-core-service-HID-interrupt-endpoints-at-the-shor.patch) | Sets `endpoint->desc.bInterval = 1` for every interrupt endpoint (both IN and OUT) on a `USB_CLASS_HID` interface during descriptor parsing, before xHCI/EHCI builds endpoint contexts |
| 2 | [HID: usbhid: drop the polling interval overrides](0002-HID-usbhid-drop-the-polling-interval-overrides.patch) | Removes `usbhid.mousepoll`, `kbpoll`, `jspoll` (and their `kernel-parameters.txt` entries), `HID_QUIRK_FULLSPEED_INTERVAL`, and the AF9016 IDs only used by that quirk |
| 3 | [localversion: identify experimental build](0003-localversion-identify-experimental-build.patch) | Appends `-exp` to `uname -r` |

## Caveats and trade-offs

- **Periodic bus bandwidth**: every attached HID interrupt endpoint (both IN
  and OUT, including extra composite interfaces such as consumer control, RGB,
  or headset buttons) reserves bandwidth at the shortest interval for its bus
  speed. On crowded low/full-speed hubs or root ports, this can exhaust
  periodic schedule slots.
- **Link power states**: SuperSpeed HID devices will enter U1/U2 link power
  states less frequently (higher idle power on laptops).
- **Low-speed devices**: low-speed HID endpoints are polled at 1 ms rather than
  their 10 ms descriptor minimum (the kernel already allows overclocked
  descriptors at 1 ms, but some quirky low-speed firmware may misbehave).
- **Removed parameters**: `usbhid.mousepoll`, `usbhid.kbpoll`, and
  `usbhid.jspoll` kernel parameters are removed by patch 2. Remove them from
  your bootloader command line if set.

## Apply

Unlike the `sched_ext` kernel sets (whose default `series` is identity-only),
this set's default `series` applies all 3 patches. Use a clean checkout of tag
`cachyos-7.3.8-1` from [CachyOS/linux](https://github.com/CachyOS/linux). From
this collection's root:

```bash
scripts/apply.sh kernel/usb-hid-poll/cachyos-7.3 /path/to/cachyos-7.3.8-1 --check
scripts/apply.sh kernel/usb-hid-poll/cachyos-7.3 /path/to/cachyos-7.3.8-1
```

Patches 1–2 touch completely disjoint files from
[kernel/sched-ext/cachyos-7.3](../../sched-ext/cachyos-7.3/), while patch 3
creates the same `localversion.30-exp` file as `sched_ext` patch 5. Do **not**
run `scripts/apply.sh` on a tree that already has `sched_ext` applied (patch 3
will collide on `localversion.30-exp`); instead, apply patches 1–2 directly on
top of the `sched_ext`-patched tree:

```bash
patch -d /path/to/cachyos-7.3.8-1 -Np1 --fuzz=0 < kernel/usb-hid-poll/cachyos-7.3/0001-usb-core-service-HID-interrupt-endpoints-at-the-shor.patch
patch -d /path/to/cachyos-7.3.8-1 -Np1 --fuzz=0 < kernel/usb-hid-poll/cachyos-7.3/0002-HID-usbhid-drop-the-polling-interval-overrides.patch
```

## VM verification harness

[kernel/usb-hid-poll/vm/](../vm/) provides a standalone QEMU harness
(`check_usb_hid_poll_vm.sh`, `init.c`, `vm.config`) that builds a minimal
test kernel and static baseline x86-64 musl `/init`, boots QEMU (no KVM
required) with emulated xHCI keyboard/mouse/hub and EHCI tablet devices, and
verifies:

- **Sysfs parsed descriptors**: full-speed keyboard at `bInterval=01` / `1ms`,
  high-speed mouse and EHCI tablet at `bInterval=01` / `125us`, and the
  non-HID full-speed hub unchanged at `bInterval=ff` / `255ms`.
- **xHCI hardware endpoint contexts**: interrupt IN intervals `125`, `1000`,
  and `128000` us (xHCI rounds the hub's 255 ms down to a power of two).
- **EHCI periodic schedule**: `qh0-00ff/` (tablet serviced every microframe).

Prerequisites: `clang`, `lld` (`LLVM=1`), `zig` (for the static `/init` binary),
and `qemu-system-x86_64`.

```bash
kernel/usb-hid-poll/vm/check_usb_hid_poll_vm.sh /path/to/patched-linux /tmp/usb-hid-vm
```

## Bare-metal verification and rollback

Keep a stock kernel in your boot menu and follow [TESTING.md](../../../TESTING.md).
After booting the patched kernel:

```bash
uname -r                                            # ends in -exp
grep -H . /sys/bus/usb/devices/*:*/ep_*/{bInterval,interval}
# Optional (requires debugfs mounted at /sys/kernel/debug):
sudo grep -r 'Type Int' /sys/kernel/debug/usb/xhci/
```

HID interfaces (`bInterfaceClass` `03`) should show `bInterval=01` (`1ms` at
low/full speed, `125us` at high speed and above), while non-HID hubs keep their
descriptor interval. To roll back, boot the stock kernel and remove the `-exp`
kernel package.

## Test history

| Date | Kernel | Patches | How far | Machine | Result |
| --- | --- | --- | --- | --- | --- |
| 2026-12-06 | CachyOS 7.3.8-1 source | 1-3 | compiles | - | applies with zero fuzz to `cachyos-7.3.8-1` (`6cbeb8c5e34e`); `drivers/usb/core/config.o`, `drivers/hid/hid-quirks.o`, and `drivers/hid/usbhid/hid-core.o` compile with CachyOS 7.3.8-1 config (clang 23.1.5, LLVM=1, ThinLTO), 0 warnings; not booted in VM or on bare metal on 7.3.8-1 |
| 2026-12-03 | CachyOS 7.3.7-2 source | 1-3 | compiles | - | applies with zero fuzz to `cachyos-7.3.7-2` (`d2e2a8345394`); `drivers/usb/core/config.o`, `drivers/hid/hid-quirks.o`, and `drivers/hid/usbhid/hid-core.o` compile with CachyOS 7.3.7-2 config (clang 23.1.5, LLVM=1, ThinLTO), 0 warnings; not booted in VM or on bare metal on 7.3.7-2 |
