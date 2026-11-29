#!/usr/bin/env python3
"""Page flip timestamp timing from a perf capture.

Shows how far each DRM flip event comes after the GPU interrupt that led to
it, the real frame period of each CRTC measured from the flip events, and how
tightly the events sit on that period. With nvidia_drm vblank=N the flip
timestamp is ktime_get() taken just before the drm_vblank_event_delivered
tracepoint. Record with -k CLOCK_MONOTONIC so the tracepoint time is in the
clock of that timestamp; perf's default clock is not NTP-adjusted and drifts
from it by tens of ppm. KWin receives the timestamp truncated to microseconds.

Capture, as a user in the wheel group with perf_event_paranoid <= -1:

    card=card1    # the card driving the display, from /sys/class/drm
    irq=$(cat /sys/class/drm/$card/device/irq)
    perf record -a -k CLOCK_MONOTONIC -o flip.data \
        -e irq:irq_handler_entry --filter "irq == $irq" \
        -e drm:drm_vblank_event_delivered -- sleep 20
    perf script --ns -i flip.data -F tid,time,event,trace > flip.txt

Mode timings come from `modetest -D /dev/dri/$card -p`, CRTC section:

    analyze_flip_timing.py flip.txt --mode 0:4000,2429,2160,2332000 \
        --mode 1:2080,1124,1080,140250 [--csv events.csv]
"""

import argparse
import bisect
import csv
import re
import sys
from dataclasses import dataclass
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
if str(ROOT) not in sys.path:
    sys.path.insert(0, str(ROOT))

from tools.stats import nearest_rank  # noqa: E402

LINE_PATTERN = re.compile(r"\s*\d+\s+(\d+)\.(\d{9}):\s+(\S+):(.*)")
CRTC_PATTERN = re.compile(r"crtc=(\d+)")

PS_PER_NS = 1000
NS_PER_S = 1_000_000_000
PS_PER_S = NS_PER_S * PS_PER_NS


@dataclass(frozen=True)
class ModeTiming:
    htotal: int
    vtotal: int
    vdisplay: int
    clock_khz: int

    def frame_ps(self) -> int:
        return self.htotal * self.vtotal * PS_PER_S // (self.clock_khz * 1000)

    def vblank_lines(self) -> int:
        return self.vtotal - self.vdisplay


def parse_mode(text: str) -> tuple[int, ModeTiming]:
    crtc, values = text.split(":", 1)
    htotal, vtotal, vdisplay, clock_khz = (int(value) for value in values.split(","))
    return int(crtc), ModeTiming(htotal, vtotal, vdisplay, clock_khz)


def parse_capture(lines) -> tuple[list[int], dict[int, list[int]]]:
    """Return sorted interrupt times and flip event times per CRTC, in ns."""
    interrupts: list[int] = []
    events: dict[int, list[int]] = {}
    for line in lines:
        match = LINE_PATTERN.match(line)
        if not match:
            continue
        time_ns = int(match.group(1)) * NS_PER_S + int(match.group(2))
        event = match.group(3)
        if event == "irq:irq_handler_entry":
            interrupts.append(time_ns)
        elif event == "drm:drm_vblank_event_delivered":
            crtc_match = CRTC_PATTERN.search(match.group(4))
            if crtc_match is None:
                raise ValueError(f"flip event without a crtc: {line.strip()}")
            crtc = int(crtc_match.group(1))
            events.setdefault(crtc, []).append(time_ns)
    interrupts.sort()
    for times in events.values():
        times.sort()
    return interrupts, events


def previous_interrupts(interrupts: list[int], events: list[int]) -> list[int | None]:
    """The last interrupt before each event; None when the capture has none."""
    result: list[int | None] = []
    for event in events:
        index = bisect.bisect_left(interrupts, event)
        result.append(interrupts[index - 1] if index > 0 else None)
    return result


def measured_frame_ps(events: list[int], nominal_ps: int) -> int:
    """Frame period from events that all land at one phase of the frame.

    The span between the first and last event alone cannot be divided by the
    nominal period: a real period 0.2 % off the mode loses a frame every 500
    frames. Consecutive gaps are short enough to count their frames from the
    nominal period; their median then counts the frames of the whole span.
    """
    if len(events) < 2:
        raise ValueError("need at least two flip events")
    per_gap = []
    for earlier, later in zip(events, events[1:]):
        gap_ps = (later - earlier) * PS_PER_NS
        frames = round(gap_ps / nominal_ps)
        if frames > 0:
            per_gap.append(gap_ps // frames)
    if not per_gap:
        raise ValueError("flip events are closer than one frame")
    first_estimate = nearest_rank(sorted(per_gap), 0.5)
    span_ps = (events[-1] - events[0]) * PS_PER_NS
    return span_ps // round(span_ps / first_estimate)


def phase_spread_ps(events: list[int], frame_ps: int) -> int:
    """Width of the window, within one frame, that holds every event."""
    half = frame_ps // 2
    phases = [((event - events[0]) * PS_PER_NS + half) % frame_ps - half for event in events]
    return max(phases) - min(phases)


def report(crtc: int, mode: ModeTiming, interrupts: list[int], events: list[int]) -> None:
    nominal_ps = mode.frame_ps()
    frame_ps = measured_frame_ps(events, nominal_ps)
    line_ps = frame_ps // mode.vtotal
    gaps_ns = sorted(event - irq for event, irq in zip(events, previous_interrupts(interrupts, events)) if irq is not None)
    skipped = len(events) - len(gaps_ns)
    ppm = (frame_ps - nominal_ps) * 1_000_000 / nominal_ps
    print(f"crtc {crtc}: {len(events)} flip events")
    print(f"  frame: mode {nominal_ps / PS_PER_NS:.1f} ns, measured {frame_ps / PS_PER_NS:.1f} ns ({ppm:+.0f} ppm)")
    print(f"  vblank: {mode.vblank_lines()} lines x {line_ps / PS_PER_NS:.1f} ns = {mode.vblank_lines() * line_ps / PS_PER_NS / 1000:.1f} us")
    print(f"  event phase spread: {phase_spread_ps(events, frame_ps) / PS_PER_NS / 1000:.1f} us")
    if gaps_ns:
        p90 = nearest_rank(gaps_ns, 0.9)
        print(f"  interrupt to timestamp: min {gaps_ns[0]} ns, median {nearest_rank(gaps_ns, 0.5)} ns,"
              f" p90 {p90} ns, max {gaps_ns[-1]} ns ({len(gaps_ns)} events, {skipped} without an earlier interrupt)")


def write_csv(path: str, interrupts: list[int], events: dict[int, list[int]]) -> None:
    with open(path, "w", newline="") as output:
        writer = csv.writer(output)
        writer.writerow(("crtc", "event_ns", "previous_interrupt_ns"))
        for crtc in sorted(events):
            for event, irq in zip(events[crtc], previous_interrupts(interrupts, events[crtc])):
                writer.writerow((crtc, event, "" if irq is None else irq))


def main(argv: list[str]) -> int:
    parser = argparse.ArgumentParser(description="Page flip timestamp timing from a perf capture.")
    parser.add_argument("capture", help="perf script --ns -F tid,time,event,trace output")
    parser.add_argument("--mode", action="append", type=parse_mode, required=True,
                        help="CRTC:HTOTAL,VTOTAL,VDISPLAY,CLOCK_KHZ for every CRTC in the capture")
    parser.add_argument("--csv", help="write one row per flip event")
    args = parser.parse_args(argv)

    modes = dict(args.mode)
    with open(args.capture) as capture:
        interrupts, events = parse_capture(capture)
    if not events:
        parser.error("no flip events in the capture; was perf script run with --ns?")
    missing = sorted(set(events) - set(modes))
    if missing:
        parser.error(f"no --mode for crtc {', '.join(map(str, missing))}")
    print(f"{len(interrupts)} interrupts")
    for crtc in sorted(events):
        report(crtc, modes[crtc], interrupts, events[crtc])
    if args.csv:
        write_csv(args.csv, interrupts, events)
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
