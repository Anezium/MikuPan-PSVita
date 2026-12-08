#!/usr/bin/env python3
"""Summarize a Vita FFVTRACE v1 dump. Timestamps use one SDL counter clock.

With frame tracing enabled, autotest checkpoints and on-demand dumps use
frametrace.bin. Clean exits write frametrace-exit.bin separately.

Run with --from-frame/--to-frame to isolate a settled pose. By default all
late callbacks are printed, including interval-one frames during backoff.
"""

import argparse
from bisect import bisect_left, bisect_right
from collections import Counter, defaultdict
from dataclasses import dataclass
from pathlib import Path
import struct
import sys


HEADER = struct.Struct("<8sIIIIQII")
RECORD = struct.Struct("<16QI4H2BH")
FLAG_NAMES = (
    "backoff", "finder", "vsync", "setup", "fragment", "display-bound",
    "display", "delta", "perf", "state", "gate-timeout", "flag-poll", "sync-diag",
)
(BACKOFF, FINDER, VSYNC, SETUP, FRAGMENT, DISPLAY_BOUND, DISPLAY, DELTA,
 PERF, STATE, GATE_TIMEOUT, FLAG_POLL, SYNC_DIAG) = (1 << bit for bit in range(len(FLAG_NAMES)))


@dataclass(frozen=True)
class Frame:
    frame_begin: int
    tick1_begin: int
    tick1_end: int
    tick2_begin: int
    tick2_end: int
    scene_submit: int
    submit: int
    gate_end: int
    gpu: int
    display_entry: int
    display_arm: int
    display_exit: int
    diag_begin: int
    diag_end: int
    io_begin: int
    io_end: int
    frame: int
    flags: int
    queue_depth: int
    vcount: int
    vcount_delta: int
    ticks: int
    interval: int
    reserved: int

    @property
    def late(self):
        return bool(self.flags & DELTA and self.vcount_delta > self.interval)


def read_trace(path):
    with path.open("rb") as stream:
        raw = stream.read(HEADER.size)
        if len(raw) != HEADER.size:
            raise ValueError("truncated trace header")
        magic, version, header_size, record_size, capacity, frequency, count, dropped = HEADER.unpack(raw)
        if (magic, version, header_size, record_size) != (b"FFVTRACE", 1, HEADER.size, RECORD.size):
            raise ValueError("unsupported trace version or record layout")
        if not frequency or count > capacity or capacity < 16384:
            raise ValueError("invalid trace count, capacity or clock frequency")
        raw = stream.read(count * record_size)
        if len(raw) != count * record_size or stream.read(1):
            raise ValueError("file length does not match trace record count")

    frames = [Frame(*fields) for fields in RECORD.iter_unpack(raw)]
    if any(a.frame >= b.frame for a, b in zip(frames, frames[1:])):
        raise ValueError("frame indices are not strictly increasing")
    if any(f.ticks not in (1, 2) or f.interval not in (1, 2) for f in frames):
        raise ValueError("invalid tick count or present interval")
    return frequency, capacity, dropped, frames


def percentile(ordered, fraction):
    index = (len(ordered) - 1) * fraction
    lower = int(index)
    remainder = index - lower
    return ordered[lower] + remainder * (ordered[min(lower + 1, len(ordered) - 1)] - ordered[lower])


INTERVALS = {
    "frame begin -> tick 1": ("frame_begin", "tick1_begin"),
    "tick 1": ("tick1_begin", "tick1_end"),
    "tick 1 end -> tick 2": ("tick1_end", "tick2_begin"),
    "tick 2": ("tick2_begin", "tick2_end"),
    "frame begin -> submit": ("frame_begin", "submit"),
    "scene submit -> fragment observed": ("scene_submit", "gpu"),
    "display submit -> fragment observed": ("submit", "gpu"),
    "fragment observed -> callback entry": ("gpu", "display_entry"),
    "display submit -> callback entry": ("submit", "display_entry"),
    "display latency gate (incl. queue add)": ("submit", "gate_end"),
    "frame begin -> gate end": ("frame_begin", "gate_end"),
    "callback entry -> arm": ("display_entry", "display_arm"),
    "arm -> callback exit": ("display_arm", "display_exit"),
    "callback duration": ("display_entry", "display_exit"),
    "main-thread diagnostics span": ("diag_begin", "diag_end"),
    "diagnostics worker I/O span": ("io_begin", "io_end"),
}
TAIL_INTERVALS = (
    "frame begin -> next frame begin",
    "gate end -> next frame begin",
    "callback exit -> next callback exit",
)
GPU_INTERVALS = {
    "scene submit -> fragment observed",
    "display submit -> fragment observed",
    "fragment observed -> callback entry",
}


def interval_samples(frames):
    previous = None
    for frame in frames:
        if previous is not None and frame.frame == previous.frame + 1:
            yield "frame begin -> next frame begin", frame.frame_begin - previous.frame_begin
            if previous.gate_end:
                yield "gate end -> next frame begin", frame.frame_begin - previous.gate_end
            if frame.flags & DELTA and previous.display_exit:
                yield "callback exit -> next callback exit", frame.display_exit - previous.display_exit
        previous = frame
        for label, (first, last) in INTERVALS.items():
            if label in GPU_INTERVALS and not frame.flags & FRAGMENT:
                continue
            begin, end = getattr(frame, first), getattr(frame, last)
            if begin and end:
                yield label, end - begin


def print_summary(frames, scale):
    groups = defaultdict(list)
    for label, sample in interval_samples(frames):
        groups[label].append(sample * scale)
    print(f"{'Interval (ms)':44} {'n':>7} {'p50':>10} {'p99':>10} {'p99.9':>10} {'max':>10}")
    for label in (*INTERVALS, *TAIL_INTERVALS):
        samples = sorted(groups[label])
        values = [percentile(samples, p) for p in (0.50, 0.99, 0.999, 1)] if samples else None
        columns = " ".join(f"{n:10.3f}" for n in values) if values else f"{'--':>10}" * 4
        print(f"{label:44} {len(samples):7d} {columns}")

    hist = defaultdict(Counter)
    for frame in frames:
        key = frame.interval, bool(frame.flags & VSYNC)
        hist[key][frame.vcount_delta if frame.flags & DELTA else None] += 1
    print("\nVcount delta histograms (delta=count)")
    for (interval, vsync), counts in sorted(hist.items()):
        deltas = " ".join(f"{delta}={counts[delta]}" for delta in sorted(k for k in counts if k is not None))
        unknown = counts[None]
        print(f"  interval {interval}, vsync {'on' if vsync else 'off (callback samples)'}: "
              f"{deltas or '--'}  unknown={unknown}")
    bound = sum(bool(frame.flags & DISPLAY_BOUND) for frame in frames)
    missing = sum(not frame.gpu for frame in frames)
    print(f"\nGPU observations: {bound} display-ready upper bounds, {missing} missing. "
          "Neither is included in fragment percentiles.")
    print("Fragment observations are CPU samples of GXM notifications, not GPU clock readings. "
          "An observer can run after callback entry.")


def print_timeline(frames, first, last, scale, context):
    # One writer emits I/O spans in order. Absolute timestamps let us find
    # work that originated outside a late frame but overlapped its deadline.
    io = sorted((f.io_begin, f.io_end, f.frame) for f in frames if f.io_begin and f.io_end)
    starts = [event[0] for event in io]
    ends = [event[1] for event in io]

    late_count = sum(f.late for f in frames[first:last])
    print(f"\nLate frames ({late_count}, vcount delta > requested interval)")
    for i in range(first, last):
        late = frames[i]
        if not late.late:
            continue
        lo, hi = max(0, i - context), min(len(frames), i + context + 1)
        window = frames[lo:hi]
        origin = late.frame_begin

        def ms(t):
            return f"{(t - origin) * scale:+.3f}" if t else "-"

        early = min(f.frame_begin for f in window)
        end = max(max(f.display_exit, f.gate_end, f.frame_begin) for f in window)
        concurrent = io[bisect_left(ends, early):bisect_right(starts, end)]
        print(f"\nFrame {late.frame}: vcount delta {late.vcount_delta}, "
              f"interval {late.interval} (ms relative to its frame begin)")
        for f in window:
            flags = ",".join(name for n, name in enumerate(FLAG_NAMES) if f.flags & (1 << n)) or "-"
            vcount = str(f.vcount) if f.flags & DISPLAY else "-"
            delta = str(f.vcount_delta) if f.flags & DELTA else "-"
            print(f" {'*' if f is late else ' '} {f.frame} ticks={f.ticks} interval={f.interval} "
                  f"q={f.queue_depth} vcount={vcount} delta={delta} [{flags}]")
            print(f"    frame={ms(f.frame_begin)} t1={ms(f.tick1_begin)}..{ms(f.tick1_end)} "
                  f"t2={ms(f.tick2_begin)}..{ms(f.tick2_end)} scene={ms(f.scene_submit)} "
                  f"submit={ms(f.submit)} gate={ms(f.gate_end)} gpu={ms(f.gpu)}")
            print(f"    display entry/arm/exit={ms(f.display_entry)}/{ms(f.display_arm)}/{ms(f.display_exit)} "
                  f"diag={ms(f.diag_begin)}..{ms(f.diag_end)} "
                  f"worker I/O={ms(f.io_begin)}..{ms(f.io_end)}")
        if concurrent:
            spans = ", ".join(f"frame {frame}: {ms(begin)}..{ms(end)}" for begin, end, frame in concurrent)
            print(f"    worker I/O overlapping this timeline: {spans}")


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("trace", type=Path,
                        help="frametrace.bin (checkpoint/on demand) or frametrace-exit.bin (clean exit)")
    parser.add_argument("--context", type=int, default=1, help="frames on each side of a late one")
    parser.add_argument("--from-frame", type=int, default=0, help="first frame to summarize (inclusive)")
    parser.add_argument("--to-frame", type=int, help="last frame to summarize (inclusive)")
    parser.add_argument("--summary-only", action="store_true", help="skip the per-late-frame timelines")
    args = parser.parse_args(argv)
    if args.context < 0 or args.from_frame < 0 or (args.to_frame is not None and args.to_frame < args.from_frame):
        parser.error("invalid context or frame range")
    try:
        frequency, capacity, dropped, frames = read_trace(args.trace)
    except (OSError, ValueError) as error:
        print(f"{args.trace}: {error}", file=sys.stderr)
        return 1
    ids = [frame.frame for frame in frames]
    first = bisect_left(ids, args.from_frame)
    last = len(frames) if args.to_frame is None else bisect_right(ids, args.to_frame)
    scale = 1000 / frequency
    selected = frames[first:last]
    print(f"FFVTRACE v1: {len(selected)} selected / {len(frames)} recorded, capacity {capacity}, "
          f"clock {frequency} Hz, deferred lines lost {dropped}")
    print_summary(selected, scale)
    if not args.summary_only:
        print_timeline(frames, first, last, scale, args.context)
    return 0


if __name__ == "__main__":
    sys.exit(main())
