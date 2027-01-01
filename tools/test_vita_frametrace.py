#!/usr/bin/env python3
"""Host regression tests for Vita frame phases and interactive OTA time."""
from contextlib import redirect_stdout
from dataclasses import replace
from io import StringIO
import os
from pathlib import Path
import shlex
import subprocess
import tempfile
import unittest

import parse_frametrace as trace

ROOT = Path(__file__).resolve().parents[1]
PLATFORM = ROOT / "vita/platform"


class FramePhases(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.path = Path(tmp.name) / "frametrace.bin"

    def summary(self, *args, path=None):
        output = StringIO()
        with redirect_stdout(output):
            self.assertEqual(trace.main([str(path or self.path), "--summary-only", *args]), 0)
        return output.getvalue()

    def test_interactive_wait_is_not_engine_work(self):
        # Nine 16 ms frames and one 20 ms frame with a 5 s prompt.
        data = trace.HEADER.pack(b"FFVTRACE", 1, 40, 144, 16384, 1000000, 11, 0)
        begin = 100
        for i in range(11):
            flags, wait = (0xc000, 5000) if i == 4 else (0, 0)
            data += trace.RECORD.pack(begin, *([0] * 15), i, flags, 1, 0, 0, 1, 1, wait)
            begin += 5020000 if wait else 16000
        self.path.write_bytes(data)
        report = self.summary()
        rows = report.splitlines()
        # Older reports have only the unadjusted interval.
        engine = next(r for r in rows if r.startswith(("engine frame", "frame begin -> next frame begin")))
        self.assertEqual(float(engine.split()[-1]), 20, "OTA polluted engine max (ms)")
        self.assertEqual(engine.split()[-6:], ["10", "16.000", "18.200", "19.640", "19.964", "20.000"])
        perceived = next(r for r in rows if r.startswith("perceived frame"))
        self.assertEqual(perceived.split()[-1], "5020.000")
        self.assertIn("f4 title perceived=5020.000 engine=20.000", report)
        self.assertIn("OTA=5000", report)

    def test_legacy_sync_diag_is_not_a_wait(self):
        for version in (1, 2):
            data = trace.HEADER.pack(b"FFVTRACE", version, 40, 144, 16384, 1000000, 2, 0)
            for i, begin in enumerate((100, 64245455)):
                data += trace.RECORD.pack(begin, *([0] * 15), i, trace.SYNC_DIAG, 1, 0, 0, 2, 2, 0)
                if version == 2:
                    data += bytes(40)
            self.path.write_bytes(data)
            hz, _, _, rows = trace.read_trace(self.path)
            self.assertEqual(list(trace.frame_times(rows, 1000 / hz)), [(rows[0], 64245.355, 64245.355)])
            self.assertIn("No OTA wait marked", self.summary())
            self.assertEqual(replace(rows[0], reserved=5000).ota_wait_ms, 0)
            self.assertEqual(list(trace.frame_times(rows[:1], 0.001, replace(rows[1], frame=2))), [])

    def test_incomplete_or_inconsistent_measurements(self):
        frame = trace.Frame(*([0] * 16), 1, trace.OTA_WAIT, 1, 0, 0, 1, 1, 5000)
        frame = replace(frame, frame_begin=1000, gate_end=1010)
        following = replace(frame, frame=2, frame_begin=1020)
        self.assertEqual(list(trace.frame_times([frame], 1)), [])
        self.assertEqual(list(trace.frame_times([frame, following], 1)), [(frame, 20, None)])
        scene = trace.Scene(20, 40, 0, 1, 3, 0, 0)
        stats = trace.SceneFrame(32, 0, 2, 6, 1, 0, 1, (scene,))
        self.assertIsNone(replace(frame, gpu_scenes=stats).window_ticks)
        both = replace(stats, first_stored=0, scenes=(scene, replace(scene, begin=50, submit=60)))
        self.assertEqual(replace(frame, gpu_scenes=both).window_ticks, 30)

    def test_message_and_trace_writer(self):
        tmp = self.path.parent
        dialog = (ROOT / "vita/update/dialog.cpp").read_text(encoding="utf-8")
        (tmp / "message.inc").write_text(dialog[dialog.index("bool message("):dialog.index("void progressDialog(")],
                                         encoding="utf-8")
        flags = ["-O1", "-UNDEBUG", "-I", PLATFORM, "-I", tmp]
        if sanitizers := os.environ.get("MIKUPAN_SANITIZE"):
            flags += ["-fsanitize=" + sanitizers, "-fno-sanitize-recover=all", "-fno-omit-frame-pointer", "-no-pie"]
        cc = shlex.split(os.environ.get("CC", "cc"))
        cxx = shlex.split(os.environ.get("CXX", "c++"))
        subprocess.run(cc + ["-std=c11", *flags, "-c", PLATFORM / "vita_diag.c", "-o", "diag.o"],
                       cwd=tmp, check=True)
        subprocess.run(cxx + ["-std=c++17", *flags, "-Wall", "-Wextra", "-Werror",
                              Path(__file__).resolve().with_suffix(".cpp"), "diag.o", "-o", "writer"],
                       cwd=tmp, check=True)
        paths = [tmp / "v1.bin", tmp / "v2.bin"]
        subprocess.run([tmp / "writer", *paths], cwd=tmp, check=True)
        for version, path in enumerate(paths, 1):
            actual, hz, _, _, frames = trace.read_trace_file(path)
            self.assertEqual((actual, hz, len(frames)), (version, 2000000, 5))
            self.assertEqual([f.ota_wait_ms for f in frames], [0, 5000, 64000, None, 0])
            self.assertEqual(frames[1].flags, trace.TITLE | trace.SYNC_DIAG | trace.OTA_WAIT)
            self.assertFalse(frames[0].flags & trace.OTA_WAIT)
            self.assertEqual([(wall, work) for _, wall, work in trace.frame_times(frames, 1000 / hz)],
                             [(16, 16), (5020, 20), (64016, 16), (66016, None)])
            self.assertIn("saturated waits=1", self.summary(path=path))
            report = self.summary("--from-frame", "1", "--to-frame", "1", path=path)
            self.assertIn("f1 title perceived=5020.000 engine=20.000 tick1=8.000", report)
            self.assertIn("gate=2.000 OTA=5000 tail=5.000", report)
            if version == 2:
                self.assertIn("prep=3.000 textures=1/1234 window=2.000 scene-to-submit=1.000", report)
            else:
                self.assertIn("prep=-- textures=-- window=--", report)


if __name__ == "__main__":
    unittest.main()
