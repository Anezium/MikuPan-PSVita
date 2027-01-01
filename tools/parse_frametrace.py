#!/usr/bin/env python3
"""Summarize Vita FFVTRACE v1 and v2 dumps. Timestamps use one SDL counter clock.

With frame tracing enabled, autotest checkpoints and on-demand dumps use
frametrace.bin. Clean exits write frametrace-exit.bin separately.
V2 (gpu_scene_markers=1) includes the individual GXM submissions and uploads.
Both versions can mark title frames and timed interactive OTA waits. Only
explicitly timed waits are removed from engine intervals. Legacy captures
cannot distinguish a dialog from another stall after the display gate.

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
from typing import Optional


HEADER = struct.Struct("<8sIIIIQII")
RECORD = struct.Struct("<16QI4H2BH")
SCENE_HEADER = struct.Struct("<2Q6I")
SCENE_RECORD = struct.Struct("<3Q4I")
SCENE_CAPACITY = 65536
SCENE_DQ, SCENE_END_FAILED, SCENE_MONITORED = (1 << bit for bit in range(3))
SCENE_TARGETS = ("scene", "window", "shadow", "copy", "mirror")
FLAG_NAMES = (
    "backoff", "finder", "vsync", "setup", "fragment", "display-bound",
    "display", "delta", "perf", "state", "gate-timeout", "flag-poll", "sync-diag",
    "adaptive", "title", "ota-wait",
)
(BACKOFF, FINDER, VSYNC, SETUP, FRAGMENT, DISPLAY_BOUND, DISPLAY, DELTA,
 PERF, STATE, GATE_TIMEOUT, FLAG_POLL, SYNC_DIAG, ADAPTIVE, TITLE, OTA_WAIT) = (
    1 << bit for bit in range(len(FLAG_NAMES)))


@dataclass(frozen=True)
class Scene:
    begin: int
    submit: int
    observed: int
    target: int
    draws: int
    flags: int
    reserved: int

    @property
    def label(self):
        target = SCENE_TARGETS[self.target] if self.target < len(SCENE_TARGETS) else f"target-{self.target}"
        return f"{target}+dq" if self.flags & SCENE_DQ else target


@dataclass(frozen=True)
class SceneFrame:
    texture_bytes: int
    buffer_bytes: int
    count: int
    draws: int
    texture_uploads: int
    buffer_uploads: int
    first_stored: int
    scenes: tuple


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
    gpu_scenes: Optional[SceneFrame] = None

    @property
    def late(self):
        return bool(self.flags & DELTA and self.vcount_delta > self.interval)

    @property
    def ota_wait_ms(self):
        # The reserved V1/V2 word is in milliseconds, independent of SDL Hz.
        if not self.flags & OTA_WAIT:
            return 0
        return None if self.reserved == 0xffff else self.reserved

    @property
    def window_ticks(self):
        stats = self.gpu_scenes
        if not stats or stats.first_stored:
            return None
        windows = [s for s in stats.scenes if s.target == SCENE_TARGETS.index("window")]
        if not windows or any(not s.begin or s.submit < s.begin for s in windows):
            return None
        return sum(s.submit - s.begin for s in windows)


def read_exact(stream, size):
    raw = stream.read(size)
    if len(raw) != size:
        raise ValueError("file length does not match trace record count")
    return raw


def read_trace_file(path):
    with path.open("rb") as stream:
        raw = stream.read(HEADER.size)
        if len(raw) != HEADER.size:
            raise ValueError("truncated trace header")
        magic, version, header_size, record_size, capacity, frequency, count, dropped = HEADER.unpack(raw)
        if (magic, header_size, record_size) != (b"FFVTRACE", HEADER.size, RECORD.size) or version not in (1, 2):
            raise ValueError("unsupported trace version or record layout")
        if not frequency or count > capacity or capacity < 16384:
            raise ValueError("invalid trace count, capacity or clock frequency")
        if version == 1:
            frames = [Frame(*fields) for fields in RECORD.iter_unpack(read_exact(stream, count * record_size))]
        else:
            frames = []
            for _ in range(count):
                fields = RECORD.unpack(read_exact(stream, record_size))
                *totals, stored = SCENE_HEADER.unpack(read_exact(stream, SCENE_HEADER.size))
                if totals[2] != totals[-1] + stored or stored > SCENE_CAPACITY:
                    raise ValueError("invalid scene record count")
                scenes = tuple(Scene(*scene) for scene in SCENE_RECORD.iter_unpack(
                    read_exact(stream, stored * SCENE_RECORD.size)))
                frames.append(Frame(*fields, gpu_scenes=SceneFrame(*totals, scenes)))
        if stream.read(1):
            raise ValueError("file length does not match trace record count")

    if any(a.frame >= b.frame for a, b in zip(frames, frames[1:])):
        raise ValueError("frame indices are not strictly increasing")
    if any(f.ticks not in (1, 2) or f.interval not in (1, 2) for f in frames):
        raise ValueError("invalid tick count or present interval")
    return version, frequency, capacity, dropped, frames


def read_trace(path):
    # Keep the existing Python API for scripts that read V1 captures.
    return read_trace_file(path)[1:]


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


def complete_intervals(frames, following=None):
    """The next consecutive begin closes the frame, even at a selection boundary."""
    for i, current in enumerate(frames):
        end = frames[i + 1] if i + 1 < len(frames) else following
        if (end is not None and end.frame == current.frame + 1 and current.frame_begin
                and end.frame_begin > current.frame_begin):
            yield current, end.frame_begin - current.frame_begin


def gameplay_rates(frames, frequency, following=None):
    """Measure entire frame intervals. A hidden tick advances gameplay too.

    The next begin closes the previous frame. Do not count the last frame
    without its endpoint, bridge gaps, or assign setup frames to gameplay.
    """
    elapsed = count = ticks = 0
    for current, duration in complete_intervals(frames, following):
        if current.flags & SETUP:
            continue
        elapsed += duration
        count += 1
        ticks += current.ticks
    if not elapsed:
        return None
    return dict(intervals=count, ticks=ticks, seconds=elapsed / frequency,
                fps=count * frequency / elapsed, ticks_per_second=ticks * frequency / elapsed)


def frame_times(frames, scale, following=None):
    """Attribute a complete begin-to-begin interval to its starting frame."""
    for frame, duration in complete_intervals(frames, following):
        perceived = duration * scale
        wait = frame.ota_wait_ms
        # Poll runs after the gate. Allow half a millisecond of rounding.
        gated = max(0, frame.gate_end - frame.frame_begin) * scale
        engine = perceived
        if frame.flags & OTA_WAIT:
            engine = None if wait is None or wait > perceived - gated + 0.5 else max(gated, perceived - wait)
        yield frame, perceived, engine


def print_peaks(times, scale):
    if not times:
        return
    # Show real engine spikes even when several longer prompts dominate wall time.
    peaks = sorted(times, key=lambda row: row[1], reverse=True)[:5]
    measured = [row for row in times if row[2] is not None]
    peaks.extend(sorted(measured, key=lambda row: row[2], reverse=True)[:5])
    peaks.extend(row for row in times if row[0].flags & OTA_WAIT)

    def duration(begin, end):
        return f"{(end - begin) * scale:.3f}" if begin and end >= begin else "--"

    print("\nFrame peaks (ms, five longest perceived and engine intervals plus OTA waits)")
    print("Prep to first scene and window spans can overlap ticks. Texture uploads are counts/bytes only.")
    print("Tail is the time after the gate excluding measured OTA. -- means unavailable or unmarked.")
    seen = set()
    for f, perceived, engine in peaks:
        if f.frame in seen:
            continue
        seen.add(f.frame)
        stats = f.gpu_scenes
        prep = uploads = tail = wait = "--"
        if stats:
            uploads = f"{stats.texture_uploads}/{stats.texture_bytes}"
            if stats.scenes and not stats.first_stored:
                prep = duration(f.frame_begin, stats.scenes[0].begin)
        window_ticks = f.window_ticks
        window = "--" if window_ticks is None else f"{window_ticks * scale:.3f}"
        phase = " title" if f.flags & TITLE else ""
        work = "--" if engine is None else f"{engine:.3f}"
        if f.flags & OTA_WAIT:
            wait = "overflow" if f.ota_wait_ms is None else str(f.ota_wait_ms)
        if f.gate_end and engine is not None:
            tail = f"{engine - (f.gate_end - f.frame_begin) * scale:.3f}"
        print(f"  f{f.frame}{phase} perceived={perceived:.3f} engine={work} "
              f"tick1={duration(f.tick1_begin, f.tick1_end)} tick2={duration(f.tick2_begin, f.tick2_end)} "
              f"prep={prep} textures={uploads} window={window} "
              f"scene-to-submit={duration(f.scene_submit, f.submit)} "
              f"gate={duration(f.submit, f.gate_end)} OTA={wait} tail={tail}")


def print_summary(frames, scale, following=None):
    groups = defaultdict(list)
    for label, sample in interval_samples(frames):
        groups[label].append(sample * scale)
    times = list(frame_times(frames, scale, following))
    engine = "engine frame (excl. measured OTA)"
    perceived = "perceived frame (incl. OTA)"
    title = "title engine frame"
    window = "window pass (begin -> submit)"
    ota = "interactive OTA wait"
    for f, wall, work in times:
        groups[perceived].append(wall)
        if work is not None:
            groups[engine].append(work)
            if f.flags & TITLE:
                groups[title].append(work)
    groups[window] = [ticks * scale for f in frames if (ticks := f.window_ticks) is not None]
    waits = [f.ota_wait_ms for f in frames if f.flags & OTA_WAIT]
    groups[ota] = [ms for ms in waits if ms is not None]
    if not waits:
        print("No OTA wait marked. Uninstrumented waits remain in engine times.")
    elif len(groups[engine]) != len(times) or None in waits:
        print(f"OTA overflow or inconsistent timing: saturated waits={waits.count(None)}, "
              f"{len(times) - len(groups[engine])} complete intervals omitted from engine stats.")
    print(f"{'Interval (ms)':44} {'n':>7} {'p50':>10} {'p95':>10} {'p99':>10} {'p99.9':>10} {'max':>10}")
    for label in (engine, perceived, title, window, ota, *INTERVALS, *TAIL_INTERVALS):
        samples = sorted(groups[label])
        values = [percentile(samples, p) for p in (0.50, 0.95, 0.99, 0.999, 1)] if samples else None
        columns = " ".join(f"{n:10.3f}" for n in values) if values else f"{'--':>10}" * 5
        print(f"{label:44} {len(samples):7d} {columns}")

    print_peaks(times, scale)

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


def print_scene_summary(frames, scale):
    if not frames:
        return
    stats = [f.gpu_scenes for f in frames]
    histogram = Counter(s.count for s in stats)
    finder_up = sum(bool(f.flags & FINDER) for f in frames)
    interval_two = sum(f.interval == 2 for f in frames)
    late_two = sum(f.interval == 2 and f.late for f in frames)
    unknown_two = sum(f.interval == 2 and not f.flags & DELTA for f in frames)
    print(f"\nFinder up/down: {finder_up}/{len(frames) - finder_up}. "
          f"Late interval-two presents: {late_two}/{len(frames)} "
          f"({interval_two} requested interval two, {unknown_two} of them have unknown delta). "
          f"Backoff presents: {sum(bool(f.flags & BACKOFF) for f in frames)}.")
    print("GXM scenes per frame (scenes=frames): " +
          " ".join(f"{n}={histogram[n]}" for n in sorted(histogram)))

    def p50p99(samples):
        samples = sorted(samples)
        if not samples:
            return "-- / --"
        return " / ".join(f"{percentile(samples, p):.3f}" for p in (0.50, 0.99))

    for label, attr in (
        ("GXM draws", "draws"), ("texture uploads", "texture_uploads"),
        ("texture upload bytes", "texture_bytes"), ("buffer uploads", "buffer_uploads"),
        ("buffer upload bytes", "buffer_bytes"),
    ):
        samples = [getattr(s, attr) for s in stats]
        print(f"  {label}/frame p50 / p99: {p50p99(samples)} (total {sum(samples)})")

    grouped = defaultdict(list)
    for s in stats:
        prev = None
        for i, scene in enumerate(s.scenes, s.first_stored + 1):
            gap = (scene.observed - prev.observed) * scale if prev and prev.observed and scene.observed else None
            grouped[i, scene.label].append((scene, gap))
            prev = scene
    overwritten = sum(s.first_stored for s in stats)
    print(f"\nPer-scene samples by submission index and target ({overwritten} details overwritten)")
    for (index, label), rows in sorted(grouped.items()):
        draws = [s.draws for s, _ in rows]
        samples = [(s.observed - s.submit) * scale for s, _ in rows if s.observed]
        gaps = [gap for _, gap in rows if gap is not None]
        failed = sum(bool(s.flags & SCENE_END_FAILED) for s, _ in rows)
        unmonitored = sum(not s.flags & SCENE_MONITORED for s, _ in rows) - failed
        print(f"  #{index} {label}: draws p50 / p99 {p50p99(draws)}, "
              f"submit -> fragment p50 / p99 {p50p99(samples)} ms ({len(samples)}/{len(rows)}), "
              f"previous fragment -> fragment p50 / p99 {p50p99(gaps)} ms (n={len(gaps)}), "
              f"{unmonitored} unmonitored, {failed} failed ends")
    print("Per-scene submit latencies include queueing and can overlap. Do not sum them. "
          "Token-to-token gaps are observation deltas within a frame, not isolated GPU durations.")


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
            if f.gpu_scenes:
                for n, s in enumerate(f.gpu_scenes.scenes, f.gpu_scenes.first_stored + 1):
                    print(f"    GXM #{n} {s.label} draws={s.draws} "
                          f"begin={ms(s.begin)} submit={ms(s.submit)} observed={ms(s.observed)}")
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
        version, frequency, capacity, dropped, frames = read_trace_file(args.trace)
    except (OSError, ValueError) as error:
        print(f"{args.trace}: {error}", file=sys.stderr)
        return 1
    ids = [frame.frame for frame in frames]
    first = bisect_left(ids, args.from_frame)
    last = len(frames) if args.to_frame is None else bisect_right(ids, args.to_frame)
    scale = 1000 / frequency
    selected = frames[first:last]
    print(f"FFVTRACE v{version}: {len(selected)} selected / {len(frames)} recorded, capacity {capacity}, "
          f"clock {frequency} Hz, deferred lines lost {dropped}")
    following = frames[last] if last < len(frames) else None
    rates = gameplay_rates(selected, frequency, following)
    if rates:
        print(f"Gameplay: {rates['fps']:.2f} frames/s, {rates['ticks_per_second']:.2f} ticks/s "
              f"({rates['intervals']} complete intervals, {rates['ticks']} ticks, "
              f"{rates['seconds']:.3f} s)")
    print_summary(selected, scale, following)
    if version == 2:
        print_scene_summary(selected, scale)
    if not args.summary_only:
        print_timeline(frames, first, last, scale, args.context)
    return 0


if __name__ == "__main__":
    sys.exit(main())
