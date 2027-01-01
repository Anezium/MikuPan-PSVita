#!/usr/bin/env python3
"""Compare Vita and desktop sprite submissions, without a GPU."""
import os
from pathlib import Path
import shlex
import subprocess
import tempfile
import unittest

TOOLS = Path(__file__).resolve().parent
ENGINE = TOOLS.parent
RENDER = ENGINE / "src/mikupan/rendering"


def section(text, begin, end):
    start = text.index(begin)
    return text[start:text.index(end, start)]


def render_code():
    profiler = (RENDER / "mikupan_profiler.cpp").read_text(encoding="utf-8")
    sprite = (RENDER / "mikupan_sprite.cpp").read_text(encoding="utf-8")
    utils = (RENDER.parent / "mikupan_utils.cpp").read_text(encoding="utf-8")
    # Keep both draw wrappers, frame accounting, queues and vertex generation.
    # Leave out the kernel timers, unrelated primitives and screen-copy planner.
    return "\n".join((
        section(profiler, "MIKUPAN_NAMESPACE_BEGIN", "/* ── Vita coarse section timer"),
        section(utils, "void MikuPan_ConvertPs2ScreenCoord", "void MikuPan_ConvertPs2Half"),
        section(utils, "float MikuPan_ConvertScaleColor", "float MikuPan_ConvertOverbright"),
        section(utils, "float MikuPan_ConvertGsDepthToNDC", "void MikuPan_ConvertPs2GSCoord"),
        section(sprite, "#if defined(__vita__) && (defined(__ARM_NEON__",
                "static GLuint g_screen_copy_texture"),
        section(sprite, "static float MikuPan_NormalizeSpriteDepthValue(float z)\n{",
                "static void MikuPan_CopyAndNormalizeSpriteDepth"),
        section(sprite, "static void MikuPan_RenderSpriteInternal(",
                "static void MikuPan_RenderSprite2DInternal("),
        section(sprite, "static int MikuPan_IsLate2DOverlayQueueActive", "void MikuPan_RenderLine("),
        section(sprite, "void MikuPan_FlushTexturedSpriteBatch(", "#ifdef MIKUPAN_USE_GXM_BACKEND"),
    ))


class RenderMemoryTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        temp = tempfile.TemporaryDirectory()
        cls.addClassCleanup(temp.cleanup)
        tmp = Path(temp.name)
        (tmp / "SDL3").mkdir()
        for name in ("SDL_stdinc.h", "SDL_timer.h"):
            (tmp / "SDL3" / name).touch()
        cmd = shlex.split(os.environ.get("CXX", "c++"))
        cmd += ["-std=gnu++20", "-UNDEBUG", "-I", tmp, "-idirafter", ENGINE / "src",
                "-idirafter", ENGINE / "sdk", TOOLS / "test_vita_bss_render.cpp"]
        flags = ["-O1", "-g"]
        if sanitize := os.environ.get("MIKUPAN_SANITIZE", "address,undefined"):
            flags += ["-fsanitize=" + sanitize, "-fno-sanitize-recover=all",
                      "-fno-omit-frame-pointer", "-no-pie"]
        (tmp / "render.inc").write_text(render_code(), encoding="utf-8")
        cls.vita, cls.desktop = tmp / "vita", tmp / "pc"
        cls.sizes = {}
        for exe in (cls.vita, cls.desktop):
            args = cmd + (["-DTEST_VITA"] if exe != cls.desktop else [])
            # Measure before optimization or ASan red zones can change symbol sizes.
            obj = tmp / "render.o"
            subprocess.run([*args, "-O0", "-c", "-o", obj], check=True)
            symbols = subprocess.check_output(["nm", "-S", "-C", "--defined-only", obj], text=True)
            cls.sizes[exe] = {}
            for line in symbols.splitlines():
                fields = line.split(maxsplit=3)
                if len(fields) == 4 and fields[2] in ("b", "B"):
                    cls.sizes[exe][fields[3]] = int(fields[1], 16)
            subprocess.run([*args, *flags, "-o", exe], check=True)

    def test_drawcap_storage(self):
        for name in ("g_drawcap_curr", "g_drawcap_last"):
            self.assertEqual(self.sizes[self.desktop][name], 2048 * 68)
            self.assertEqual(self.sizes[self.vita].get(name, 0), 0, name)
        for name in ("g_perf_diag", "g_perf_diag_last"):
            self.assertEqual(self.sizes[self.vita][name], self.sizes[self.desktop][name])

    def test_sprite_storage(self):
        name = "g_textured_sprite_cpu_buf"
        self.assertEqual(self.sizes[self.desktop][name], 1_179_648)
        self.assertEqual(self.sizes[self.vita][name], 589_824)
        for queue in ("g_message_sprite_queue", "g_late_2d_overlay_queue"):
            self.assertEqual(self.sizes[self.vita][queue], self.sizes[self.desktop][queue])

    def test_vita_draws_and_diagnostics(self):
        subprocess.run([self.vita, "drawcap"], check=True, timeout=30)

    def test_desktop_capture(self):
        subprocess.run([self.desktop, "drawcap"], check=True, timeout=30)

    def test_sprite_order(self):
        for n, draws, extra in ((2047, 1, 0), (2048, 1, 0), (2049, 1, 1),
                                (4096, 1, 1), (4097, 2, 1)):
            with self.subTest(sprites=n):
                # The harness checks every batch boundary, texture, depth and draw
                # count independently. Compare all 12 floats per vertex bit for bit.
                before = subprocess.check_output([self.desktop, str(n), str(draws)], timeout=30)
                after = subprocess.check_output([self.vita, str(n), str(draws + extra)], timeout=30)
                # Direct sprites, two font runs, a nested overlay with three
                # surrounding sprites, and one visible sprite after the skip.
                self.assertEqual(len(before), (4 * n + 4) * 6 * 12 * 4)
                self.assertEqual(len(before), len(after))
                self.assertTrue(before == after, "vertex stream changed")


if __name__ == "__main__":
    unittest.main()
