#!/usr/bin/env python3
"""Exercise the native grid and film paths. Pass --arm <compile_commands.json>
to repeat the CMake EU Release commands with syntax-only output.
"""
import json
import os
from pathlib import Path
import shlex
import subprocess
import sys
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]
SRC = ROOT / "src"
SCREEN = SRC / "graphics/graph2d/effect_scr.cpp"
RENDER = SRC / "mikupan/rendering"


def arm(database):
    commands = json.loads(database.read_text(encoding="utf-8"))
    for source in (SCREEN, SCREEN.with_name("effect_obj.cpp"),
                   RENDER / "mikupan_mesh_render.cpp", RENDER / "mikupan_sprite.cpp"):
        entry, = [e for e in commands if (Path(e["directory"]) / e["file"]).resolve() == source]
        args = shlex.split(entry["command"])
        assert args[0].endswith("arm-vita-eabi-g++")
        assert "-DBUILD_EU_VERSION=1" in args and "-DNDEBUG" in args
        args.remove("-c")
        out = args.index("-o")
        del args[out:out + 2]
        subprocess.run(args + ["-fsyntax-only"], cwd=entry["directory"], check=True)
        print(f"ARM syntax OK {source.name}", flush=True)


def section(source, begin, end):
    start = source.index(begin)
    return source[start:source.index(end, start)]


class NativeEffects(unittest.TestCase):
    def test_grid_projection_and_film(self):
        screen = SCREEN.read_text(encoding="utf-8")
        utils = (SRC / "mikupan/mikupan_utils.cpp").read_text(encoding="utf-8")
        projected = section(screen, "void SetDeform2(", "void SetDeform3(")
        wave = section(screen, "    // Both axes use the same phase table.", "#else")
        body = (
            section(utils, "void MikuPan_ConvertPs2ScreenCoordToNDCMaintainAspectRatio(",
                    "void MikuPan_ConvertPs2HalfScreenCoordToNDCMaintainAspectRatio(")
            + section(utils, "float MikuPan_ConvertScaleColor(", "float MikuPan_ConvertOverbrightColor(")
            + section(utils, "void MikuPan_ConvertPs2GSCoordToNDC(", "void MikuPan_ConvertPs2GSSubPixelToNDC(")
            + section(screen, "static u_char EffectScrClampColor", "static float EffectScrFullScreenHalfWidth")
            + section(screen, "static void EffectScrWriteProjectedScreenCopyVertex",
                      "static int EffectScrAppendScreenCopyQuad(")
            + section(screen, "struct EffectScrGridTransform", "// Every full-screen deformation quad")
            + section(screen, "static void EffectScrDitherMotion", "void SubDither3(")
            + "static void wave_test(float vtw[17][25][4], float r, float fw, int type) {\n"
            + "    int i, j, w = 25, h = 17;\n" + wave + "}\n"
            + "static void projected_test(int visible[825], float src_uv[825][2], float dst_ndc[825][3]) {\n"
            + "    const int vnumw=33, pnumw=32, pnumh=24, alp=67; int i, render_vertices=0;\n"
            + section(projected, "        float render_buffer[33 * 25][12];", "#else")
            + section(projected, "#ifdef __vita__\n        auto emit =", "#ifdef __vita__\n        MikuPan_RenderScreenCopyTriangles3DSTQIndexed")
            + "    verify(visible, src_uv, dst_ndc, render_buffer, render_vertices, indices, index_count);\n}\n"
        )
        with tempfile.TemporaryDirectory() as temp:
            path = Path(temp)
            (path / "native.inc").write_text(body, encoding="utf-8")
            args = shlex.split(os.environ.get("CXX", "c++"))
            args += ["-std=c++17", "-O2", "-fno-fast-math", "-ffp-contract=off", "-Wall",
                     "-Wextra", "-Werror", "-I", temp]
            if os.environ.get("MIKUPAN_SANITIZE"):
                args += ["-fsanitize=" + os.environ["MIKUPAN_SANITIZE"], "-fno-sanitize-recover=all"]
            # write() now accepts the final UVs. Feed the original projection
            # fixture its normalized inputs. The radial tests cover remapping.
            fixture = Path(__file__).with_suffix(".cpp").read_text(encoding="utf-8")
            fixture = fixture.replace("grid.write(actual, u, v, x, y);",
                                      "grid.write(actual, u / 1024.f, v / 256.f, x, y);")
            (path / "native.cpp").write_text(fixture, encoding="utf-8")
            subprocess.run(args + [str(path / "native.cpp"), "-o", str(path / "native")],
                           check=True)
            subprocess.run([path / "native"], check=True)

    def test_prologue_pass_contract(self):
        screen = SCREEN.read_text(encoding="utf-8")
        preset = section(screen, "SBTSET screen_effect[7]", "        },\n        {\n            .bl")
        self.assertIn(".type = 2,", section(preset, ".dt =", ".df ="))
        self.assertIn(".sw = 0,", section(preset, ".df =", ".ng ="))
        grain = section(screen, "void SubDither3(", "void SetDither3(")
        self.assertIn("de2.alpha = 0x48", section(grain, "case 2:", "case 3:"))
        for body in (grain, section(screen, "void SubDither4(", "void SetDither4(")):
            # One combined layer on Vita, the three GS layers otherwise.
            self.assertEqual(body.count("EffectScrDrawGrain("), 1)
            self.assertEqual(body.count("SetTexDirectS2("), 3)
            self.assertLess(body.index("EffectScrDrawGrain("), body.index("SetTexDirectS2("))
        self.assertIn("MIKUPAN_GS_ALPHA_ADDITIVE = 0x48",
                      (RENDER / "mikupan_gpu.h").read_text(encoding="utf-8"))
        sprite = (RENDER / "mikupan_sprite.cpp").read_text(encoding="utf-8")
        blend = section(sprite, "static void MikuPan_RenderSprite2DGSAlphaInternal(",
                        "void MikuPan_RenderSprite2DGSAlpha(")
        self.assertEqual(section(blend, "case MIKUPAN_GS_ALPHA_ADDITIVE:", "break;")
                         .count("MikuPan_RenderSprite2DInternal("), 1)
        self.assertEqual(section(blend, "case MIKUPAN_GS_ALPHA_DST_MINUS_SRC:", "break;")
                         .count("MikuPan_RenderSprite2DInternal("), 2)


if __name__ == "__main__":
    if len(sys.argv) == 3 and sys.argv[1] == "--arm":
        arm(Path(sys.argv[2]))
    else:
        unittest.main()
