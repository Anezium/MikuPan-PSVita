#!/usr/bin/env python3
"""Host tests for the FFVTRACE layouts and scene summaries."""

import contextlib
from dataclasses import replace
import io
import json
from pathlib import Path
import tempfile
import unittest

import parse_frametrace as trace
import analyze_vita_run as benchmark


def frame(frame_id, *, flags=0):
    timestamps = [1000 + frame_id * 1000] + [0] * 15
    return trace.RECORD.pack(*timestamps, frame_id, flags, 1, 123, 3, 2, 2, 0)


def header(version, count):
    return trace.HEADER.pack(b"FFVTRACE", version, trace.HEADER.size, trace.RECORD.size,
                             16384, 1000000, count, 0)


class FrameTraceTest(unittest.TestCase):
    def setUp(self):
        directory = tempfile.TemporaryDirectory()
        self.addCleanup(directory.cleanup)
        self.path = Path(directory.name) / "frametrace.bin"

    def test_native_checks_scene_and_display_separately(self):
        boot = self.path.with_name("boot.log")
        scene = "[FFV] GXM: scene target 960x544 (logical 791x448) color=2 depth=3\n"
        out = "[FFV] GXM: first present 960x544 in 0,0 960x544 on 960x544\n"
        boot.write_text(scene + out + scene, encoding="utf-8")
        self.assertEqual(benchmark.check_native(boot), dict(
            scene="960x544", logical=["791x448"], first_viewport=[0, 0, 960, 544],
            display="960x544"))
        for bad in ("", out, scene, out + scene, scene + out + out,
                    scene + out + scene.replace("960x544", "672x384"),
                    scene.replace("color=2", "color=0") + out,
                    scene.replace("depth=3", "depth=0") + out,
                    scene + out.replace("0,0 960x544", "0,0 960x543"),
                    scene + out.replace("0,0", "0,1"),
                    scene + out.replace("on 960x544", "on 960x5440")):
            with self.subTest(bad=bad), self.assertRaises(ValueError):
                boot.write_text(bad, encoding="utf-8")
                benchmark.check_native(boot)

    def test_rates_count_ticks_of_the_frame_that_owns_each_interval(self):
        rows = [trace.Frame(*trace.RECORD.unpack(frame(i))) for i in range(3)]
        rows[1] = replace(rows[1], ticks=1, interval=1, flags=trace.BACKOFF)
        rows[2] = replace(rows[2], frame_begin=5000)
        self.assertEqual(trace.gameplay_rates(rows[:2], 1000, rows[2]),
                         dict(intervals=2, ticks=3, seconds=4, fps=0.5, ticks_per_second=0.75))
        self.assertEqual(trace.gameplay_rates(rows[:2], 1000)['ticks'], 2)

    def test_rates_do_not_bridge_gaps_or_count_setup(self):
        rows = [trace.Frame(*trace.RECORD.unpack(frame(i))) for i in (0, 1, 3, 4)]
        rows[0] = replace(rows[0], flags=trace.SETUP)
        self.assertIsNone(trace.gameplay_rates(rows[:3], 1000))
        self.assertEqual(trace.gameplay_rates(rows, 1000)['intervals'], 1)
        self.assertIsNone(trace.gameplay_rates([rows[2], replace(rows[3], frame_begin=1)], 1000))

    def test_benchmark_interval_endpoints_and_pacing(self):
        scenes = trace.SceneFrame(0, 0, 0, 0, 0, 0, 0, ())
        rows = {}
        for i in range(4):
            begin = 100 + i * 40
            row = trace.Frame(*trace.RECORD.unpack(frame(i, flags=trace.VSYNC | trace.DELTA)))
            rows[i] = replace(row, frame_begin=begin, tick1_begin=begin + 2, tick1_end=begin + 11,
                              tick2_begin=begin + 12, tick2_end=begin + 32, submit=begin + 35,
                              gate_end=begin + 39, display_exit=begin + 42, gpu_scenes=scenes)
        rows[1] = replace(rows[1], ticks=1, interval=1, tick2_begin=0, tick2_end=0,
                          vcount_delta=2, flags=rows[1].flags | trace.BACKOFF)
        result = benchmark.measure(rows, 1000, 1, 2)
        self.assertEqual((result["fps"], result["ticks_per_second"]), (25, 37.5))
        self.assertEqual(result["hidden_ms"]["p50"], 9)
        self.assertEqual(result["callback_ms"]["p95"], 40)
        self.assertEqual(result["paired_frames"], 1)
        self.assertEqual(result["over_requested_interval"], 2)
        self.assertEqual(result["over_two_refreshes"], 1)
        self.assertEqual(result["fallback"], 1)
        display = result["presentation"]
        self.assertEqual(display["fps"], 25)
        self.assertEqual(display["missed_refreshes"], 2)
        self.assertEqual(display["refresh_intervals"], {2: 1, 3: 1})
        self.assertEqual(display["queue_depth"], {1: 2})
        self.assertEqual(display["submit_wait_ms"]["p99"], 4)
        self.assertNotIn("adaptive", result)
        adaptive = dict(rows)
        for i in (1, 2):
            adaptive[i] = replace(rows[i], interval=1,
                                  flags=trace.ADAPTIVE | trace.VSYNC | trace.DELTA)
        observed = benchmark.measure(adaptive, 1000, 1, 2)
        self.assertEqual(observed["ticks_per_second"], 37.5)
        self.assertEqual(observed["presentation"]["fps"], 25)
        self.assertEqual(observed["adaptive"]["extra_updates"], 1)
        self.assertEqual(observed["adaptive"]["missed_refreshes"], 3)
        self.assertEqual(observed["adaptive"]["single_cpu_ms"]["p50"], 35)
        for bad in (replace(adaptive[2], interval=2),
                    replace(adaptive[2], flags=adaptive[2].flags | trace.BACKOFF)):
            with self.assertRaisesRegex(ValueError, "adaptive pacing"):
                benchmark.measure({**adaptive, 2: bad}, 1000, 1, 2)
        # A queued frame is presented late. Frame production stays unchanged.
        delayed = dict(rows)
        delayed[2] = replace(rows[2], display_exit=rows[2].display_exit + 20,
                             vcount_delta=5, queue_depth=3)
        paced = benchmark.measure(delayed, 1000, 1, 2)
        self.assertEqual(paced["fps"], 25)
        display = paced["presentation"]
        self.assertEqual(display["fps"], 20)
        self.assertEqual(display["missed_refreshes"], 4)
        self.assertEqual(display["longest_gap_ms"], 60)
        self.assertEqual(display["longest_gap_frame"], 2)
        self.assertEqual(display["queue_depth"], {1: 1, 3: 1})
        self.assertEqual(result, benchmark.measure(rows, 1000, 1, 2, finder=False))
        raised = replace(rows[2], flags=rows[2].flags | trace.FINDER)
        with self.assertRaisesRegex(ValueError, "finder state changed at frame 2"):
            benchmark.measure({**rows, 2: raised}, 1000, 1, 2, finder=False)
        with self.assertRaisesRegex(ValueError, "finder state changed at frame 1"):
            benchmark.measure(rows, 1000, 1, 2, finder=True)
        with self.assertRaisesRegex(ValueError, "missing frame"):
            benchmark.measure(rows, 1000, 2, 2)
        bad = replace(rows[1], flags=rows[1].flags | trace.GATE_TIMEOUT)
        with self.assertRaisesRegex(ValueError, "flags"):
            benchmark.measure({**rows, 1: bad}, 1000, 1, 2)
        bad = replace(rows[2], gpu_scenes=replace(scenes, first_stored=1))
        with self.assertRaisesRegex(ValueError, "scene"):
            benchmark.measure({**rows, 2: bad}, 1000, 1, 2)

    def test_shutter_phase_boundaries_do_not_follow_the_slowest_frame(self):
        directory = self.path.parent
        pose = [100, 6, 1, 0, "0,0,0", 1]
        for name, value in (("parameters", {"shutter": 1, "mode": 1}),
                            ("anchors", {"held": pose}), ("shutter", {"last_held": pose})):
            (directory / (name + ".json")).write_text(json.dumps(value), encoding="utf-8")
        flags = trace.VSYNC | trace.DELTA | trace.FINDER
        copy = trace.Scene(0, 0, 0, trace.SCENE_TARGETS.index("copy"), 1, 0, 0)
        scenes = trace.SceneFrame(32, 0, 1, 1, 1, 0, 0, (copy,))
        rows = {}
        for i in range(100, 256):
            f = trace.Frame(*trace.RECORD.unpack(frame(i, flags=flags)))
            ticks = 1 if 101 <= i < 255 else 2
            begin = 50 * i
            rows[i] = replace(f, frame_begin=begin, tick1_begin=begin + 2, tick1_end=begin + 5,
                              submit=begin + (44 if i == 102 else 9), gate_end=begin + 45,
                              display_exit=begin + 46, ticks=ticks, interval=ticks,
                              gpu_scenes=scenes)
        result = benchmark.measure_shutter(directory, rows, 1000, (1, 100))
        self.assertEqual(result["photo"]["peak_cpu_frame"], 102)
        self.assertEqual(result["review"]["copy_scenes"], 129)
        self.assertEqual(result["commit"]["first"], 232)
        self.assertEqual(result["commit"]["peak_cpu_ms"], 9)
        self.assertEqual(result["fade"]["texture_upload_bytes"], 640)
        self.assertEqual(result["exit"]["last"], 254)
        with self.assertRaisesRegex(ValueError, "unconfirmed shutter"):
            benchmark.measure_shutter(directory, rows, 1000, (1, 101))
        with self.assertRaisesRegex(ValueError, "ordinary photo"):
            benchmark.shutter_windows({**rows, 205: replace(rows[205], flags=flags | trace.BACKOFF)}, 100)
        with self.assertRaisesRegex(ValueError, "interrupted finder"):
            benchmark.shutter_windows({**rows, 220: replace(rows[220], flags=flags ^ trace.FINDER)}, 100)
        # Experimental mode can bracket the review with one- or two-tick
        # gameplay frames at interval 1. Only the review drops its ticket.
        alternating = dict(rows)
        for i, ticks in ((100, 2), (255, 1)):
            alternating[i] = replace(rows[i], flags=flags | trace.ADAPTIVE,
                                     interval=1, ticks=ticks)
        (directory / "parameters.json").write_text(json.dumps({"mode": 2, "shutter": 1}), encoding="utf-8")
        self.assertEqual(benchmark.measure_shutter(directory, alternating, 1000, (1, 100)), result)
        with self.assertRaisesRegex(ValueError, "adaptive finder"):
            benchmark.shutter_windows({**alternating, 100: rows[100]}, 100, adaptive=True)
        with self.assertRaisesRegex(ValueError, "ordinary photo"):
            benchmark.shutter_windows({**alternating, 102: replace(rows[102], flags=flags | trace.ADAPTIVE)},
                                      100, adaptive=True)
        del rows[255]
        with self.assertRaisesRegex(ValueError, "interrupted finder"):
            benchmark.shutter_windows(rows, 100)

    def test_benchmark_short_battle_and_finder_pose(self):
        directory = self.path.parent
        params = directory / "parameters.json"
        anchors = directory / "anchors.json"
        params.write_text(json.dumps({"scene": "battle", "limit": 1440}), encoding="utf-8")
        anchors.write_text(json.dumps({"warp": 962}), encoding="utf-8")
        self.assertEqual(benchmark.windows(directory),
                         {"steady": (1262, 300), "first": (1262, 600)})
        params.write_text(json.dumps({"scene": "finder"}), encoding="utf-8")
        case = {"warp": 150, "down": [700, 6, 1, 0, "20,0,45", 0],
                "held": [1500, 6, 1, 0, "20,0,45", 1]}
        anchors.write_text(json.dumps(case), encoding="utf-8")
        self.assertEqual(benchmark.windows(directory), {"down": (820, 400), "held": (1620, 400)})
        case["held"][4] = "21,0,44"
        anchors.write_text(json.dumps(case), encoding="utf-8")
        with self.assertRaisesRegex(ValueError, "pose"):
            benchmark.windows(directory)

    def test_battle_stop_is_exclusive(self):
        directory = self.path.parent
        (directory / "anchors.json").write_text('{"warp": 901}', encoding="utf-8")
        params = directory / "parameters.json"
        for limit, size in ((600, 0), (601, 1), (900, 1), (901, 2), (1860, 2), (1861, 3)):
            with self.subTest(limit=limit):
                params.write_text(json.dumps({"scene": "battle", "limit": limit}), encoding="utf-8")
                if size:
                    windows = benchmark.windows(directory)
                    self.assertEqual(len(windows), size)
                    self.assertTrue(all(begin + count < 901 + limit
                                        for begin, count in windows.values()))
                else:
                    with self.assertRaisesRegex(ValueError, "endpoint"):
                        benchmark.windows(directory)

    def test_finder_windows_must_cover_distinct_states(self):
        directory = self.path.parent
        (directory / "parameters.json").write_text('{"scene":"finder"}', encoding="utf-8")
        for start, held in ((149, 1600), (700, 1219)):
            case = {"warp": 150, "down": [start, 6, 1, 0, "20,0,45", 0],
                    "held": [held, 6, 1, 0, "20,0,45", 1]}
            (directory / "anchors.json").write_text(json.dumps(case), encoding="utf-8")
            with self.assertRaisesRegex(ValueError, "pose"):
                benchmark.windows(directory)

    def test_room_windows_leave_endpoints(self):
        directory = self.path.parent
        params = directory / "parameters.json"
        (directory / "anchors.json").write_text('{"warp": 901}', encoding="utf-8")
        for scene in ("pond", "pond22", "mirror2", "mirror8", "mirror17", "mirror26", "cloth", "court"):
            for limit in (600, 980, 1440, 2000):
                params.write_text(json.dumps({"scene": scene, "limit": limit}), encoding="utf-8")
                self.assertEqual(benchmark.windows(directory),
                                 {scene: (1081, min(limit - 240, 1200))})
        params.write_text('{"scene":"pond","limit":240}', encoding="utf-8")
        with self.assertRaisesRegex(ValueError, "short"):
            benchmark.windows(directory)

    def test_v1(self):
        self.path.write_bytes(header(1, 1) + frame(7))
        freq, capacity, dropped, rows = trace.read_trace(self.path)
        self.assertEqual((freq, capacity, dropped), (1000000, 16384, 0))
        self.assertEqual(rows[0].frame, 7)
        self.assertIsNone(rows[0].gpu_scenes)

    def test_v2_with_missing_and_overwritten_scenes(self):
        a = trace.SCENE_RECORD.pack(1000, 2000, 12000, 0, 64,
                                    trace.SCENE_DQ | trace.SCENE_MONITORED, 0)
        b = trace.SCENE_RECORD.pack(2000, 5000, 17000, 1, 2, trace.SCENE_MONITORED, 0)
        c = trace.SCENE_RECORD.pack(2000, 5000, 0, 1, 4, trace.SCENE_MONITORED, 0)
        self.path.write_bytes(
            header(2, 2)
            + frame(7, flags=trace.FINDER | trace.DELTA)
            + trace.SCENE_HEADER.pack(16, 300, 2, 66, 1, 3, 0, 2) + a + b
            + frame(8, flags=trace.FINDER)
            + trace.SCENE_HEADER.pack(0, 100, 2, 70, 0, 1, 1, 1) + c
        )
        version, *_, rows = trace.read_trace_file(self.path)
        self.assertEqual(version, 2)
        self.assertEqual(rows[0].gpu_scenes.scenes[0].label, "scene+dq")
        self.assertEqual(rows[1].gpu_scenes.first_stored, 1)
        out = io.StringIO()
        with contextlib.redirect_stdout(out):
            trace.print_scene_summary(rows, 0.001)
        self.assertIn("Late interval-two presents: 1/2", out.getvalue())
        self.assertIn("(1 details overwritten)", out.getvalue())
        self.assertIn("#2 window: draws p50 / p99 3.000 / 3.980", out.getvalue())
        self.assertIn("12.000 / 12.000 ms (1/2)", out.getvalue())
        self.assertIn("5.000 / 5.000 ms (n=1)", out.getvalue())

    def test_v2_truncated_scene(self):
        self.path.write_bytes(header(2, 1) + frame(7)
                              + trace.SCENE_HEADER.pack(0, 0, 1, 0, 0, 0, 0, 1))
        with self.assertRaisesRegex(ValueError, "file length"):
            trace.read_trace(self.path)

    def test_v2_invalid_scene_count(self):
        self.path.write_bytes(header(2, 1) + frame(7)
                              + trace.SCENE_HEADER.pack(0, 0, 1, 0, 0, 0, 1, 1))
        with self.assertRaisesRegex(ValueError, "scene record count"):
            trace.read_trace(self.path)


if __name__ == "__main__":
    unittest.main()
