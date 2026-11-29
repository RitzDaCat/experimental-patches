#!/usr/bin/env python3
"""Measure evdev timestamp-to-reader latency without grabbing the device."""

from __future__ import annotations

import argparse
import fcntl
from pathlib import Path
import platform
import select
import struct
import sys
import time

from evdev import InputDevice, ecodes, list_devices

ROOT = Path(__file__).resolve().parents[1]
if str(ROOT) not in sys.path:
    sys.path.insert(0, str(ROOT))

from tools.stats import nearest_rank  # noqa: E402


# Architectures whose ioctl numbers use the asm-generic layout
# (include/uapi/asm-generic/ioctl.h). alpha, mips, powerpc and sparc define
# their own layout, so the probe refuses to guess there.
_ASM_GENERIC_IOCTL_MACHINES = frozenset({"x86_64", "i686", "aarch64", "armv7l", "riscv64", "loongarch64"})


def _iow(type_: int, number: int, size: int) -> int:
    if platform.machine() not in _ASM_GENERIC_IOCTL_MACHINES:
        raise SystemExit(f"unknown ioctl layout for {platform.machine()}; EVIOCSCLOCKID not encoded")
    return (1 << 30) | (size << 16) | (type_ << 8) | number


# Changed-report intervals are binned by the polling periods USB can
# encode: one 125 us high-speed microframe doubled up to a 16 ms frame
# interval, the slowest period an input device realistically asks for.
USB_MICROFRAME_US = 125
USB_POLL_PERIODS_US = tuple(USB_MICROFRAME_US << shift for shift in range(8))


def find_device(path: str | None, name: str | None) -> InputDevice:
    if path:
        return InputDevice(path)
    matches = []
    for candidate in list_devices():
        device = InputDevice(candidate)
        if name.casefold() in device.name.casefold():
            matches.append(device)
        else:
            device.close()
    if not matches:
        raise SystemExit(f"no evdev device name contains {name!r}")
    if len(matches) > 1:
        paths = ", ".join(device.path for device in matches)
        raise SystemExit(f"multiple devices match {name!r}: {paths}; pass --device")
    return matches[0]


def distribution(label: str, values_ns: list[int]) -> None:
    values_ns.sort()
    values_us = [nearest_rank(values_ns, fraction) / 1_000 for fraction in (0.5, 0.95, 0.99, 0.999)]
    print(
        f"{label}: p50={values_us[0]:.1f} us p95={values_us[1]:.1f} us "
        f"p99={values_us[2]:.1f} us p99.9={values_us[3]:.1f} us "
        f"max={values_ns[-1] / 1_000:.1f} us"
    )


def parse_args() -> argparse.Namespace:
    parser = argparse.ArgumentParser(description=__doc__)
    target = parser.add_mutually_exclusive_group(required=True)
    target.add_argument("--device", help="evdev path, such as /dev/input/event5")
    target.add_argument("--name", help="part of the device name; see libinput list-devices")
    parser.add_argument("--duration", type=float, default=10.0)
    parser.add_argument("--start-delay", type=float, default=3.0)
    return parser.parse_args()


def main() -> int:
    args = parse_args()
    if args.duration <= 0:
        raise SystemExit("--duration must be positive")
    if args.start_delay < 0:
        raise SystemExit("--start-delay cannot be negative")

    device = find_device(args.device, args.name)
    eviocsclockid = _iow(ord("E"), 0xA0, struct.calcsize("i"))
    fcntl.ioctl(device.fd, eviocsclockid, struct.pack("i", time.CLOCK_MONOTONIC))

    delays_ns: list[int] = []
    timestamps_ns: list[int] = []
    relative_events = 0
    absolute_events = 0
    key_events = 0
    read_wakeups = 0
    syn_dropped = 0
    reports_before_read = 0

    print(f"device: {device.path} ({device.name})")
    if args.start_delay:
        print(f"starting in {args.start_delay:g} seconds")
        time.sleep(args.start_delay)
        # Reports queued during the delay waited in the client buffer, so
        # their delays would measure the sleep. Discard them.
        while True:
            try:
                for _ in device.read():
                    pass
            except BlockingIOError:
                break
    print(f"sampling for {args.duration:g} seconds; use the device continuously")

    deadline = time.monotonic() + args.duration
    while time.monotonic() < deadline:
        ready, _, _ = select.select([device.fd], [], [], max(0.0, deadline - time.monotonic()))
        if not ready:
            break
        events = device.read()
        reader_timestamp_ns = time.monotonic_ns()
        read_wakeups += 1
        for event in events:
            if event.type == ecodes.EV_REL:
                relative_events += 1
            elif event.type == ecodes.EV_ABS:
                absolute_events += 1
            elif event.type == ecodes.EV_KEY:
                key_events += 1
            elif event.type == ecodes.EV_SYN and event.code == ecodes.SYN_DROPPED:
                syn_dropped += 1
            if event.type == ecodes.EV_SYN and event.code == ecodes.SYN_REPORT:
                event_timestamp_ns = event.sec * 1_000_000_000 + event.usec * 1_000
                timestamps_ns.append(event_timestamp_ns)
                delay_ns = reader_timestamp_ns - event_timestamp_ns
                if delay_ns < 0:
                    # Both stamps are CLOCK_MONOTONIC, so this means the clock
                    # switch did not take; report it instead of hiding it.
                    reports_before_read += 1
                    continue
                delays_ns.append(delay_ns)

    device.close()
    print(
        f"reports={len(timestamps_ns)} read_wakeups={read_wakeups} "
        f"relative_events={relative_events} absolute_events={absolute_events} "
        f"key_events={key_events} syn_dropped={syn_dropped}"
    )
    if reports_before_read:
        print(f"{reports_before_read} reports carry a timestamp after their read; the evdev clock is not monotonic")
        return 1
    if not timestamps_ns:
        print("no reports observed; rerun while using the device continuously")
        return 2

    distribution("kernel-to-reader", delays_ns)
    gaps_ns = [later - earlier for earlier, later in zip(timestamps_ns, timestamps_ns[1:]) if later > earlier]
    if gaps_ns:
        distribution("changed-report interval", gaps_ns)
        for cutoff_us in USB_POLL_PERIODS_US:
            active = [gap for gap in gaps_ns if gap <= cutoff_us * 1_000]
            if active:
                median_ns = nearest_rank(sorted(active), 0.5)
                print(
                    f"interval <= {cutoff_us:5d} us: n={len(active):6d} "
                    f"median={median_ns / 1_000:7.1f} us implied={1_000_000_000 / median_ns:7.0f} Hz"
                )
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
