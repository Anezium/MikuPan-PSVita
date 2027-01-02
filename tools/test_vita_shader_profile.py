#!/usr/bin/env python3
"""Check every shipped FF1 GXP and the complete generated report on the host."""
import difflib
import hashlib
import json
import os
import subprocess
import sys
import re
import struct
import unittest

from profile_vita_shaders import REPORT, SHADERS, parse, profile, render


class ShaderProfileTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.rows = profile()
        cls.by_name = {r.name: r for r in cls.rows}

    def test_corpus(self):
        manifest = json.loads((SHADERS / "manifest.json").read_text(encoding="utf-8"))["shaders"]
        self.assertEqual(self.by_name.keys(), manifest.keys())
        self.assertEqual(len(self.rows), 80)
        self.assertEqual(self.by_name["heat_ghost_f"].fetches, 6)
        for r in self.rows:
            with self.subTest(shader=r.name):
                data = (SHADERS / (r.name + ".gxp")).read_bytes()
                src = (SHADERS / (r.name + ".cg")).read_text(encoding="utf-8")
                self.assertEqual(hashlib.sha256(data).hexdigest(), manifest[r.name]["gxp_sha256"])
                self.assertEqual(r.size, manifest[r.name]["gxp_bytes"])
                self.assertEqual(r.stage, {"v": "vertex", "f": "fragment"}[re.sub(r"_t[12]$", "", r.name)[-1]])
                # In this corpus the tap sites are unrolled, including the 3x3 kernels.
                src = re.sub(r"/\*.*?\*/|//[^\n]*", "", src, flags=re.S)
                self.assertEqual(r.fetches, len(re.findall(r"\btex2D\s*\(", src)))
                declarations = re.findall(r"\buniform\s+(\w+)\s+(\w+)", src)
                self.assertCountEqual(r.uniforms, [n for t, n in declarations if not t.startswith("sampler")])
                self.assertCountEqual(r.samplers, [n for t, n in declarations if t.startswith("sampler")])
                self.assertEqual(r.instructions, r.primary + r.secondary)
                self.assertGreaterEqual(r.cycles, r.instructions)
                for name in r.attributes:
                    self.assertIn(name, src)

    def test_register_variants(self):
        if os.environ.get("GXPTOOL"):
            subprocess.run([sys.executable, "-B", str(SHADERS.parents[1] / "tools/verify_lot5_usse.py")],
                           check=True)
        for style, extra in (("opaque", 0), ("cutout", 7)):
            for stem, temp, length in (("spot2du_f_t1", 1, 39), ("fast_f_t2", 2, 18),
                                        ("fast_tex0_f", 2, 15)):
                row = self.by_name[f"mesh_{style}_{stem}"]
                self.assertEqual((row.temp, row.primary), (temp, length + extra))
                base = self.by_name[f"mesh_{style}_{stem.split('_')[0]}_f"]
                self.assertEqual((row.uniforms, row.samplers, row.uniform_words, row.secondary),
                                 (base.uniforms, base.samplers, base.uniform_words, base.secondary))

    def test_blur_pair(self):
        pair = self.by_name["hall_blur_pair_f"]
        self.assertLessEqual(pair.instructions, 16)
        self.assertLessEqual(pair.temp, 4)
        self.assertEqual((pair.fetches, pair.prefetch), (2, 2))
        self.assertEqual(pair.samplers, ["uTexture", "uAuxTexture"])
        self.assertNotRegex((SHADERS / "hall_blur_pair_f.cg").read_text(), r"WPOS|discard|floor")
        self.assertEqual(hashlib.sha256((SHADERS / "heat_ghost_f.gxp").read_bytes()).hexdigest(),
                         "2b6ea13da961193b177be3496f85cc4ce9d00cbcaf621d141d28020b2bcc3c4c")

    def test_reference_programs(self):
        # Independent gxptool dump/disasm anchors, including both texture paths.
        skin = self.by_name["mesh_0x2_skin_v"]
        self.assertEqual((skin.primary, skin.secondary, skin.temp, skin.pa, skin.sa),
                         (316, 0, 11, 20, 121))
        self.assertIn("uBoneRows", skin.uniforms)
        yuv = self.by_name["movie_yuv_f"]
        self.assertEqual((yuv.primary, yuv.secondary, yuv.smp, yuv.prefetch), (13, 2, 0, 3))
        self.assertEqual(yuv.uniforms, ["uMovieYuv", "uMovieYuvCoef"])
        self.assertEqual(yuv.uniform_words, 4)
        blur = self.by_name["finder_blur_prefilter_f"]
        self.assertEqual((blur.smp, blur.prefetch), (8, 1))
        spot = self.by_name["mesh_cutout_spot_f"]
        self.assertEqual((spot.instructions, spot.cycles), (89, 92))

    def test_invalid_layout(self):
        data = (SHADERS / "finder_blur_f.gxp").read_bytes()
        for field in (0x08, 0x28, 0x2c, 0x3c, 0x40, 0x44, 0x48, 0x4c):
            with self.subTest(field=hex(field)), self.assertRaises(ValueError):
                bad = bytearray(data)
                struct.pack_into("<I", bad, field, 0xffffffff)
                parse("bad", bad)

    def test_short_vertex_budgets(self):
        for fmt, limit in (("0x2", 82), ("0xA", 81), ("0x12", 84)):
            with self.subTest(fmt=fmt):
                self.assertLessEqual(self.by_name[f"mesh_{fmt}_par_v"].instructions, limit)

    def test_wave2_budgets(self):
        # A source change can trade USSE words for repetitions or registers.
        # Cap each metric separately on the actual packaged GXP.
        budgets = {
            #                         USSE, cycles, T, B, PA, SA, texture reads
            "postprocess_f":          (203, 203, 4, 0, 10, 71, 3),
            "mesh_cutout_f":          (152, 153, 6, 0, 12, 94, 1),
            "mesh_opaque_f":          (129, 130, 6, 0, 12, 92, 1),
            "heat_haze_f":            (89, 89, 5, 0, 8, 33, 2),
            "mesh_0x2_parflat_v":     (80, 80, 0, 0, 12, 114, 0),
            "mesh_0x12_parflat_v":    (82, 82, 0, 0, 16, 114, 0),
            "mesh_0xA_parflat_v":     (80, 80, 1, 0, 12, 102, 0),
        }
        fields = ("instructions", "cycles", "temp", "blend_temp", "pa", "sa", "fetches")
        for name, limits in budgets.items():
            for field, limit in zip(fields, limits, strict=True):
                with self.subTest(shader=name, metric=field):
                    self.assertLessEqual(getattr(self.by_name[name], field), limit)

    def test_report(self):
        actual = REPORT.read_text(encoding="utf-8")
        expected = render(self.rows)
        if actual != expected:
            diff = difflib.unified_diff(actual.splitlines(True), expected.splitlines(True),
                                        fromfile=REPORT.name, tofile="current GXP", n=1)
            self.fail("Run python3 -B tools/profile_vita_shaders.py --write\n" + "".join(diff))


if __name__ == "__main__":
    unittest.main()
