# xHCI configurable interrupter moderation (`imod_ns`) for CachyOS 7.3

Makes the xHCI primary interrupter moderation interval (`IMODI`, 250 ns register
increments) configurable via both a kernel/module parameter (`xhci_hcd.imod_ns`)
and a per-controller runtime sysfs attribute (`imod_ns` on each PCI or platform
xHCI controller device), and appends `-exp` via `localversion.30-exp`.

Pinned to exact CachyOS tag `cachyos-7.3.8-1` (`6cbeb8c5e34e`) in
[base.json](base.json) and [base.sha256](base.sha256).

## Motivation

Upstream `xhci-pci` hardcodes `xhci->imod_interval = 40000` (40,000 ns / 40 us)
for all PCI xHCI host controllers — including both `xhci_pci` (e.g. ASMedia
`0000:76:00.0`) and `xhci-pci-prom21` (e.g. AMD Promontory 21 `0000:0c:00.0`).
On 8 kHz (125,000 ns polling) HID mice/keyboards or shared xHCI controllers
carrying 125,000 ns isochronous USB audio alongside 8 kHz HID, a fixed 40,000 ns
hardware moderation timer adds up to 40,000 ns of avoidable interrupt-delivery
delay and coalescing jitter whenever an interrupt fires inside the moderation
window.

With `xhci_hcd.imod_ns=-1` (the default), upstream behavior is preserved
unchanged on every controller. Setting `xhci_hcd.imod_ns=0` on the kernel
command line or writing `0` (or another 250 ns step such as `4000`) to a
controller's `/sys/bus/pci/devices/<bdf>/imod_ns` removes that hardware delay on
just the latency-critical HID controllers while leaving bulk/storage controllers
at their default 40,000 ns.

```mermaid
flowchart LR
    DEV1["Logitech 8 kHz Mouse + GoXLR Audio"] --> P21["AMD Promontory 21 0000:0c:00.0 (xhci-pci-prom21)"]
    DEV2["Wooting 80HE 8 kHz Keyboard"] --> ASM["ASMedia xHCI 0000:76:00.0 (xhci_pci)"]
    P21 --> IMOD{"IMODI register (250 ns steps)"}
    ASM --> IMOD
    IMOD -- "Stock default: 40,000 ns" --> WAIT["Up to 40,000 ns hardware IRQ coalescing hold"]
    IMOD -- "Patched imod_ns=0 (boot param or per-PCI sysfs)" --> IRQ["Immediate MSI/MSI-X delivery to evdev"]
```

## Patches

| # | Patch | What it does |
| --- | --- | --- |
| 1 | [usb: xhci: make interrupter moderation interval configurable via module param and sysfs](0001-usb-xhci-make-interrupter-moderation-interval-config.patch) | Adds `xhci_hcd.imod_ns` (`0..16383750` ns in 250 ns steps; `-1` default keeps controller driver default) and per-controller `imod_ns` sysfs attribute on `hcd->self.controller`, preserving per-controller overrides across suspend/resume with runtime-PM resume protection and lockdep-safe teardown |
| 2 | [localversion: identify experimental build](0002-localversion-identify-experimental-build.patch) | Appends `-exp` to `uname -r` |

## Apply

Use a clean checkout of tag `cachyos-7.3.8-1` from
[CachyOS/linux](https://github.com/CachyOS/linux). From this collection's root:

```bash
scripts/apply.sh kernel/usb-xhci-imod/cachyos-7.3 /path/to/cachyos-7.3.8-1 --check
scripts/apply.sh kernel/usb-xhci-imod/cachyos-7.3 /path/to/cachyos-7.3.8-1
```

Patch 1 touches only `drivers/usb/host/xhci.c`, `drivers/usb/host/xhci.h`, and
the `xhci-hcd` block of `Documentation/admin-guide/kernel-parameters.txt`. It
composes cleanly with both
[kernel/sched-ext/cachyos-7.3](../../sched-ext/cachyos-7.3/) and
[kernel/usb-hid-poll/cachyos-7.3](../../usb-hid-poll/cachyos-7.3/) by applying
patch 1 directly on top of a tree that already carries `localversion.30-exp`:

```bash
patch -d /path/to/cachyos-7.3.8-1 -Np1 --fuzz=0 < kernel/usb-xhci-imod/cachyos-7.3/0001-usb-xhci-make-interrupter-moderation-interval-config.patch
```

## Runtime and boot usage

Keep a stock recovery kernel in your boot menu and follow
[TESTING.md](../../../TESTING.md). After booting the patched kernel:

```bash
# Inspect default per-controller moderation interval (40000 ns on PCI xHCI)
grep -H . /sys/bus/pci/devices/*/imod_ns

# Lower moderation on specific HID controllers at runtime (e.g. 0 ns or 4000 ns)
echo 0 | sudo tee /sys/bus/pci/devices/0000:0c:00.0/imod_ns
echo 0 | sudo tee /sys/bus/pci/devices/0000:76:00.0/imod_ns

# Or apply globally at boot via kernel command line:
#   xhci_hcd.imod_ns=0
```

Values are validated against the xHCI 16-bit `IMODI` maximum (`16383750` ns,
`0xffff * 250` ns; larger values return `-EINVAL`) and quantized down to exact
250 ns register increments. Writing `40000` restores stock PCI moderation
immediately with no reboot.

## Caveats and trade-offs

- **Interrupt rate on bulk/high-throughput controllers**: Setting `imod_ns=0`
  globally via `xhci_hcd.imod_ns=0` can increase CPU IRQ load during heavy USB
  storage or capture transfers. Prefer per-controller sysfs tuning (or a udev
  rule targeting only HID/audio controllers) over a global `0` override when
  high-throughput USB storage shares the system.
- **Controller quirks**: Some older xHCI silicon benefits from a small non-zero
  floor (e.g. `4000` ns / 16 steps) if `0` causes spurious back-to-back IRQs;
  compare `0` vs `4000` vs `40000` using `/proc/interrupts` deltas under active
  mouse/keyboard + audio load.

## Test history

| Date | Kernel | Patches | How far | Machine | Result |
| --- | --- | --- | --- | --- | --- |
| 2026-12-11 | CachyOS 7.3.8-1 source | 1-2 | compiles | - | applies with zero fuzz to `cachyos-7.3.8-1` (`6cbeb8c5e34e`); `drivers/usb/host/xhci.o`, `xhci-mem.o`, `xhci-pci.o`, and `xhci-pci-prom21.o` compile cleanly with `-Werror` against `7.3.8-1-cachyos` headers/config (`clang 23.1.5`, `LLVM=1`, ThinLTO, 0 warnings); `llvm-nm` confirms `__param_imod_ns`, `dev_attr_imod_ns`, `imod_ns_show`, `imod_ns_store`; not booted in VM or on bare metal yet |
