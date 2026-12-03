# USB HID minimum-interval polling for CachyOS 7.3

Forces USB core to parse every HID-class interrupt endpoint at `bInterval = 1`
(1 ms at low/full speed, 125 us / 8 kHz at high speed and above) before the
host controller programs its endpoint context, drops the ineffective `usbhid`
`mousepoll`/`kbpoll`/`jspoll` module overrides and `HID_QUIRK_FULLSPEED_INTERVAL`,
and appends `-exp` via `localversion.30-exp`.

Pinned to exact CachyOS tag `cachyos-7.3.7-2` (`d2e2a8345394`) in
[base.json](base.json) and [base.sha256](base.sha256).

## Patches

| # | Patch | What it does |
| --- | --- | --- |
| 1 | [usb: core: service HID interrupt endpoints at the shortest interval](0001-usb-core-service-HID-interrupt-endpoints-at-the-shor.patch) | Sets `endpoint->desc.bInterval = 1` for every interrupt endpoint on a `USB_CLASS_HID` interface during descriptor parsing, before xHCI/EHCI builds endpoint contexts |
| 2 | [HID: usbhid: drop the polling interval overrides](0002-HID-usbhid-drop-the-polling-interval-overrides.patch) | Removes `usbhid.mousepoll`, `kbpoll`, `jspoll`, and `HID_QUIRK_FULLSPEED_INTERVAL` (which could only lengthen the interval) |
| 3 | [localversion: identify experimental build](0003-localversion-identify-experimental-build.patch) | Appends `-exp` to `uname -r` |

## Caveats and trade-offs

- **Periodic bus bandwidth**: every attached HID interrupt endpoint (including
  extra composite interfaces such as consumer control, RGB, or headset buttons)
  reserves bandwidth at the shortest interval for its bus speed. On crowded
  low/full-speed hubs or root ports, this can exhaust periodic schedule slots.
- **Link power states**: SuperSpeed HID devices will enter U1/U2 link power
  states less frequently (higher idle power on laptops).
- **Low-speed devices**: low-speed HID endpoints are polled at 1 ms rather than
  their 10 ms descriptor minimum (the kernel already allows overclocked
  descriptors at 1 ms, but some quirky low-speed firmware may misbehave).
- **Removed parameters**: `usbhid.mousepoll`, `usbhid.kbpoll`, and
  `usbhid.jspoll` kernel parameters are removed by patch 2. Remove them from
  your bootloader command line if set.

## Apply

Use a clean checkout of tag `cachyos-7.3.7-2` from
[CachyOS/linux](https://github.com/CachyOS/linux). From this collection's root:

```bash
scripts/apply.sh kernel/usb-hid-poll/cachyos-7.3 /path/to/cachyos-7.3.7-2 --check
scripts/apply.sh kernel/usb-hid-poll/cachyos-7.3 /path/to/cachyos-7.3.7-2
```

This series touches completely disjoint files from
[kernel/sched-ext/cachyos-7.3](../../sched-ext/cachyos-7.3/) (except both add
`localversion.30-exp`), so patches 1–2 compose cleanly on top of the `sched_ext`
series.

## VM verification harness

[kernel/usb-hid-poll/vm/](../vm/) provides a standalone QEMU harness
(`check_usb_hid_poll_vm.sh`, `init.c`, `vm.config`) that boots a patched kernel
with emulated xHCI keyboard/mouse/hub and EHCI tablet devices and asserts that
HID endpoints are serviced at 1000 us (full speed) / 125 us (high speed) while
non-HID hub endpoints retain their own 255 ms descriptor interval.

```bash
kernel/usb-hid-poll/vm/check_usb_hid_poll_vm.sh /path/to/patched-linux /tmp/usb-hid-vm
```

## Test history

| Date | Kernel | Patches | How far | Machine | Result |
| --- | --- | --- | --- | --- | --- |
| 2026-12-03 | CachyOS 7.3.7-2 source | 1-3 | compiles | - | applies with zero fuzz to `cachyos-7.3.7-2` (`d2e2a8345394`); `drivers/usb/core/config.o`, `drivers/hid/hid-quirks.o`, and `drivers/hid/usbhid/hid-core.o` compile with CachyOS 7.3.7-2 config (clang 23.1.5, LLVM=1, ThinLTO), 0 warnings; not booted on bare metal |
