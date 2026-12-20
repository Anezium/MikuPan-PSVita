#!/usr/bin/env python3
"""Measure a complete window of V2 gameplay intervals from a Vita capture.

Pass a trace file with --start and --count, or a run directory containing
frametrace.bin, parameters.json and anchors.json for the V30 scene protocol.
Use --shutter on a single ordinary hall photo with a shutter.json marker.
Use --require-native to verify scene allocation and the first presentation
rectangle in the adjacent boot.log before accepting a 960x544 comparison.
Use --require-scene 672x384 (or any other 3D Resolution preset) for the same
check on a run that rendered the scene below the native size.
The result is JSON. Timing percentiles are milliseconds unless stated.
"""

import argparse
from collections import Counter
import json
from pathlib import Path
import re
import sys

import parse_frametrace as trace


DISPLAY_WIDTH = 960
DISPLAY_HEIGHT = 544


def check_geometry(log, scene_w=DISPLAY_WIDTH, scene_h=DISPLAY_HEIGHT):
    """Validate one boot: one scene allocation and one full-screen Auto present.

    A run that changed the 3D Resolution has more than one allocation, so the
    set of logical sizes below still has to be a single value and every
    allocation has to name the size the caller expects.
    """
    scene = "GXM: scene target "
    present = "GXM: first present "
    logical = set()
    presentations = 0
    allocations = f"{scene_w}x{scene_h}"
    pattern = (re.escape(allocations)
               + r" \(logical ([1-9]\d*x[1-9]\d*)\) color=[1-9]\d* depth=[1-9]\d*")
    expected_present = (f"{allocations} in 0,0 "
                        f"{DISPLAY_WIDTH}x{DISPLAY_HEIGHT} on "
                        f"{DISPLAY_WIDTH}x{DISPLAY_HEIGHT}")
    with log.open(encoding="utf-8", errors="replace") as stream:
        for line in stream:
            if scene in line:
                details = line.partition(scene)[2].strip()
                found = re.fullmatch(pattern, details)
                if not found:
                    raise ValueError(f"unexpected scene allocation in {log}: {details}")
                logical.add(found[1])
            if present in line:
                details = line.partition(present)[2].strip()
                if not logical or details != expected_present:
                    raise ValueError(f"unexpected first presentation in {log}: {details}")
                presentations += 1
    if not logical or presentations != 1:
        raise ValueError(f"expected a scene allocation and one first presentation in {log}")
    return dict(scene=allocations, logical=sorted(logical),
                first_viewport=[0, 0, DISPLAY_WIDTH, DISPLAY_HEIGHT],
                display=f"{DISPLAY_WIDTH}x{DISPLAY_HEIGHT}")


def check_native(log):
    """Validate measurements from a single boot with the full-screen Auto aspect."""
    return check_geometry(log)


def quantiles(values):
    ordered = sorted(values)
    if not ordered:
        return None
    return {f"p{p}": round(trace.percentile(ordered, p / 100), 3) for p in (50, 95, 99)}


def measure(rows, hz, start, count, *, finder=None):
    """Keep the previous callback and the following frame as endpoints."""
    if start < 1 or count < 1 or count + 2 > len(rows) or hz <= 0:
        raise ValueError(f"invalid or incomplete interval range {start}..{start + count - 1}")
    try:
        frames = [rows[i] for i in range(start, start + count)]
        before, after = rows[start - 1], rows[start + count]
    except KeyError as error:
        raise ValueError(f"missing frame {error.args[0]}") from error
    if not before.display_exit:
        raise ValueError(f"missing previous callback at frame {start - 1}")

    previous = before
    for f in frames:
        if finder is not None and bool(f.flags & trace.FINDER) != finder:
            raise ValueError(f"finder state changed at frame {f.frame}")
        if f.flags & trace.ADAPTIVE and (f.interval != 1 or f.flags & trace.BACKOFF):
            raise ValueError(f"inconsistent adaptive pacing at frame {f.frame}")
        if (not f.flags & trace.DELTA or not f.flags & trace.VSYNC
                or f.flags & (trace.SETUP | trace.GATE_TIMEOUT)):
            raise ValueError(f"incomplete gameplay flags at frame {f.frame}")
        if (not 0 < f.frame_begin <= f.tick1_begin <= f.tick1_end <= f.submit
                or not f.submit <= f.gate_end <= rows[f.frame + 1].frame_begin
                or f.frame_begin >= rows[f.frame + 1].frame_begin
                or f.display_exit <= previous.display_exit
                or (f.ticks == 2 and not f.tick1_end <= f.tick2_begin <= f.tick2_end <= f.submit)):
            raise ValueError(f"inconsistent timing at frame {f.frame}")
        g = f.gpu_scenes
        if not g or g.first_stored or any(s.flags & trace.SCENE_END_FAILED for s in g.scenes):
            raise ValueError(f"incomplete scene record at frame {f.frame}")
        previous = f

    scale = 1000 / hz

    def times(sample):
        paired = [f for f in sample if f.ticks == 2]
        return dict(
            frames=len(sample),
            paired_frames=len(paired),
            cpu_ms=quantiles((f.submit - f.frame_begin) * scale for f in sample),
            paired_cpu_ms=quantiles((f.submit - f.frame_begin) * scale for f in paired),
            hidden_ms=quantiles((f.tick1_end - f.tick1_begin) * scale for f in paired),
            visible_ms=quantiles(((f.tick2_end - f.tick2_begin) if f.ticks == 2
                                  else (f.tick1_end - f.tick1_begin)) * scale for f in sample),
            callback_ms=quantiles((f.display_exit - rows[f.frame - 1].display_exit) * scale
                                  for f in sample),
            period_ms=quantiles((rows[f.frame + 1].frame_begin - f.frame_begin) * scale
                                for f in sample),
            cpu_over_33_37_ms=sum((f.submit - f.frame_begin) * scale > 33.37 for f in sample),
            over_two_refreshes=sum(f.vcount_delta > 2 for f in sample),
            over_requested_interval=sum(f.late for f in sample),
            fallback=sum(bool(f.flags & trace.BACKOFF) for f in sample),
        )

    rates = trace.gameplay_rates(frames, hz, after)
    if not rates or rates["intervals"] != count:
        raise ValueError("incomplete gameplay intervals")
    result = dict(first=start, last=after.frame - 1, **rates, **times(frames))
    # Frame production and presentation have different endpoints. A frame
    # may already be queued when the window opens. Pair each display callback
    # with its predecessor, including the callback just before the window.
    elapsed = frames[-1].display_exit - before.display_exit
    gaps = [f.display_exit - rows[f.frame - 1].display_exit for f in frames]
    refreshes = Counter(f.vcount_delta for f in frames)
    result["presentation"] = dict(
        fps=count * hz / elapsed,
        seconds=elapsed / hz,
        refresh_intervals=dict(sorted(refreshes.items())),
        missed_refreshes=sum(max(0, f.vcount_delta - f.interval) for f in frames),
        longest_gap_ms=round(max(gaps) * scale, 3),
        longest_gap_frame=start + gaps.index(max(gaps)),
        queue_depth=dict(sorted(Counter(f.queue_depth for f in frames).items())),
        submit_wait_ms=quantiles((f.gate_end - f.submit) * scale for f in frames),
    )
    adaptive = [f for f in frames if f.flags & trace.ADAPTIVE]
    if adaptive:
        # A flip can be delivered several frames after submission. Report
        # observations separately, including partial windows and long stalls.
        result["adaptive"] = dict(
            frames=len(adaptive),
            extra_updates=sum(f.ticks - 1 for f in adaptive),
            missed_refreshes=sum(max(0, f.vcount_delta - 1) for f in adaptive),
            long_stalls=sum(f.vcount_delta > 3 for f in adaptive),
            single_cpu_ms=quantiles((f.submit - f.frame_begin) * scale for f in adaptive if f.ticks == 1),
        )
    result["scene_counts"] = dict(sorted(Counter(f.gpu_scenes.count for f in frames).items()))
    # These are packet signatures. They do not prove which ghost or effect
    # caused a draw. Never stitch disjoint subsets together to estimate FPS.
    for combination, subset in (
        ("eight_scenes", [f for f in frames if f.gpu_scenes.count == 8]),
        ("six_scenes_one_draw", [f for f in frames if f.gpu_scenes.count == 6
                                 and f.gpu_scenes.scenes[2].label == "scene"
                                 and f.gpu_scenes.scenes[2].draws == 1]),
    ):
        if subset:
            result[combination] = times(subset)
    return result


def windows(directory):
    def read(name):
        return json.loads((directory / name).read_text(encoding="utf-8"))

    parameters = read("parameters.json")
    anchors = read("anchors.json")
    warp = anchors["warp"]
    scene = parameters["scene"]
    if scene == "battle":
        spans = {"steady": (300, 300), "first": (300, 600), "long": (360, 1500)}
        # Autotest stops at warp + limit. The last queued frame is at
        # warp + limit - 1 and can serve as the following endpoint.
        selected = {name: (warp + offset, count) for name, (offset, count) in spans.items()
                    if offset + count < parameters["limit"]}
        if not selected:
            raise ValueError("battle capture needs a complete steady window and its endpoint")
        return selected
    if scene == "finder":
        down, held = anchors["down"], anchors["held"]
        if (down[0] < warp or held[0] < down[0] + 520
                or down[1:5] != held[1:5] or down[5] != 0 or held[5] != 1):
            raise ValueError("finder pose or state changed")
        return {"down": (down[0] + 120, 400), "held": (held[0] + 120, 400)}
    if scene in ("cloth", "hall", "court", "pond", "pond22", "mirror2", "mirror8", "mirror17", "mirror26"):
        count = min(parameters["limit"] - 240, 1200)
        if count <= 0:
            raise ValueError(f"{scene} capture is too short to exclude startup and shutdown")
        return {scene: (warp + 180, count)}
    raise ValueError(f"unknown benchmark scene {scene!r}")


def shutter_windows(rows, held, *, adaptive=False):
    """Recognize the full in-memory hall photo schedule, independent of CPU cost."""
    # E4 spent most of its time in CAP. An optimization can move the peak
    # to the shutter, so never use the slowest frame to locate validation.
    singles = sorted(f.frame for f in rows.values() if f.frame > held
                     and f.ticks == 1 and f.interval == 1
                     and not f.flags & (trace.BACKOFF | trace.ADAPTIVE))
    if len(singles) != 154 or singles[-1] - singles[0] != 153:
        raise ValueError("expected one complete 154-frame ordinary photo")
    first = singles[0]
    for i in range(held, singles[-1] + 2):
        f = rows.get(i)
        if not f or not f.flags & trace.FINDER or f.flags & trace.BACKOFF:
            raise ValueError(f"interrupted finder at frame {i}")
        if i < first or i > singles[-1]:
            if adaptive:
                if not f.flags & trace.ADAPTIVE or f.interval != 1 or f.ticks not in (1, 2):
                    raise ValueError(f"missing adaptive finder frame at {i}")
            elif (f.ticks, f.interval) != (2, 2) or f.flags & trace.ADAPTIVE:
                raise ValueError(f"missing paired finder frame at {i}")
    return {
        "photo": (first, 154),
        "entry": (first, 2),
        "review": (first + 2, 129),
        "settled": (first + 118, 13),
        "commit": (first + 131, 1),
        "fade": (first + 132, 20),
        "exit": (first + 152, 2),
    }


def measure_shutter(path, rows, hz, held):
    parameters = json.loads((path / "parameters.json").read_text(encoding="utf-8"))
    marker = json.loads((path / "shutter.json").read_text(encoding="utf-8"))["last_held"]
    pose = json.loads((path / "anchors.json").read_text(encoding="utf-8"))["held"]
    start_held, count_held = held
    if (parameters.get("shutter") != 1 or parameters.get("mode") not in (1, 2)
            or marker[0] < start_held + count_held - 1 or marker[1:] != pose[1:]):
        raise ValueError("unconfirmed shutter marker or changed finder pose")
    copy_target = trace.SCENE_TARGETS.index("copy")
    result = {}
    for key, (start, count) in shutter_windows(rows, marker[0], adaptive=parameters["mode"] == 2).items():
        metrics = measure(rows, hz, start, count, finder=True)
        subset = [rows[i] for i in range(start, start + count)]
        peak = max(subset, key=lambda f: f.submit - f.frame_begin)
        metrics.update(
            peak_cpu_frame=peak.frame,
            peak_cpu_ms=round((peak.submit - peak.frame_begin) * 1000 / hz, 3),
            max_callback_ms=round(max(f.display_exit - rows[f.frame - 1].display_exit
                                      for f in subset) * 1000 / hz, 3),
            copy_scenes=sum(s.target == copy_target for f in subset for s in f.gpu_scenes.scenes),
            texture_upload_bytes=sum(f.gpu_scenes.texture_bytes for f in subset),
        )
        result[key] = metrics
    return result


def analyze(path, start=None, count=None, *, shutter=False):
    if (start is None) != (count is None):
        raise ValueError("specify both --start and --count")
    if start is None and not path.is_dir():
        raise ValueError("individual trace files require --start and --count")
    ranges = windows(path) if start is None else {"selected": (start, count)}
    if shutter and "held" not in ranges:
        raise ValueError("--shutter requires a finder run directory without --start or --count")
    file = path / "frametrace.bin" if path.is_dir() else path
    version, hz, _, dropped, frames = trace.read_trace_file(file)
    if version != 2 or dropped:
        raise ValueError("expected a V2 trace without dropped diagnostic lines")
    rows = {f.frame: f for f in frames}
    if len(rows) != len(frames):
        raise ValueError("duplicate frame number")
    if shutter:
        return measure_shutter(path, rows, hz, ranges["held"])
    finder_states = {"down": False, "held": True}
    return {key: measure(rows, hz, *span, finder=finder_states.get(key))
            for key, span in ranges.items()}


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("capture", type=Path)
    parser.add_argument("--start", help="first frame, inclusive", type=int)
    parser.add_argument("--count", help="number of complete intervals", type=int)
    parser.add_argument("--shutter", action="store_true", help="measure the ordinary hall photo")
    parser.add_argument("--require-native", action="store_true",
                        help="require a 960x544 scene and full 1:1 first presentation in boot.log")
    parser.add_argument("--require-scene", metavar="WxH",
                        help="require this 3D Resolution scene size in boot.log, e.g. 672x384")
    args = parser.parse_args(argv)
    try:
        wanted = None
        if args.require_native and args.require_scene:
            raise ValueError("use either --require-native or --require-scene")
        if args.require_native:
            wanted = (DISPLAY_WIDTH, DISPLAY_HEIGHT)
        if args.require_scene:
            match = re.fullmatch(r"([1-9]\d{1,3})x([1-9]\d{1,3})", args.require_scene)
            if not match:
                raise ValueError(f"--require-scene wants WIDTHxHEIGHT, got {args.require_scene}")
            wanted = (int(match[1]), int(match[2]))
        if wanted is not None:
            folder = args.capture if args.capture.is_dir() else args.capture.parent
            geometry = check_geometry(folder / "boot.log", *wanted)
        result = analyze(args.capture, args.start, args.count, shutter=args.shutter)
        if wanted is not None:
            for window in result.values():
                window["geometry"] = geometry
    except (OSError, ValueError, KeyError, TypeError, IndexError) as error:
        print(f"{args.capture}: {error}", file=sys.stderr)
        return 1
    print(json.dumps(result, indent=2))
    return 0


if __name__ == "__main__":
    sys.exit(main())
