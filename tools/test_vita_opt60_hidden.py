#!/usr/bin/env python3
"""Host checks for the opt60 track-3 hidden-tick diet and light cache.

Compiles and runs the extraction-based SgReadLights cache proof
(tools/opt_tests/test_sgreadlights_cache.cpp with the real sglight.cpp
implementation inserted), the mimCtrlEndsThisTick/mimAddFrame correspondence
proof extracted from mime.cpp, and static source checks pinning the
hidden-tick guard structure in gra3d.cpp, sgsup.cpp, mime.cpp and
ingame.cpp.

Run python3 -B -m unittest tools/test_vita_opt60_hidden.py -v. CXX selects
the compiler and MIKUPAN_SANITIZE=address,undefined enables sanitizers.
"""

import os
from pathlib import Path
import re
import shlex
import subprocess
import tempfile
import unittest


TOOLS = Path(__file__).resolve().parent
ROOT = Path(os.environ.get("MIKUPAN_ROOT", TOOLS.parent)).resolve()
ENGINE_SRC = ROOT / "engine/MikuPan/src"
OPT_TESTS = TOOLS / "opt_tests"


def extract_function(source, signature_start):
    """Extract one function body starting at signature_start using brace matching."""
    start = source.index(signature_start)
    brace = source.index("{", start)
    depth = 0
    i = brace
    while i < len(source):
        if source[i] == "{":
            depth += 1
        elif source[i] == "}":
            depth -= 1
            if depth == 0:
                return source[start : i + 1]
        i += 1
    raise ValueError(f"unbalanced braces after {signature_start}")


def extract_region(source, start_marker, end_marker):
    start = source.index(start_marker)
    end = source.index(end_marker, start)
    return source[start:end]


def compile_and_run(case_dir, name, sources, *, definitions=()):
    case_dir.mkdir(parents=True, exist_ok=True)
    exe = case_dir / name
    command = shlex.split(os.environ.get("CXX", "c++"))
    command += [
        "-std=c++17",
        "-O2",
        "-UNDEBUG",
        "-fno-fast-math",
        "-ffp-contract=off",
        "-Wall",
        "-Wextra",
    ]
    if os.environ.get("MIKUPAN_SANITIZE"):
        command += [
            "-fsanitize=" + os.environ["MIKUPAN_SANITIZE"],
            "-fno-omit-frame-pointer",
            "-fno-sanitize-recover=all",
        ]
    for definition in definitions:
        command.append("-D" + definition)
    command.extend(str(source) for source in sources)
    command += ["-o", str(exe)]
    subprocess.run(command, cwd=case_dir, check=True, capture_output=True, text=True)
    result = subprocess.run([str(exe)], cwd=case_dir, capture_output=True, text=True)
    if result.returncode != 0:
        raise AssertionError(
            f"{name} exited {result.returncode}\nstdout: {result.stdout}\nstderr: {result.stderr}"
        )
    return result


class SgReadLightsCacheTest(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        temp = tempfile.TemporaryDirectory(prefix="opt60-hidden-")
        cls.addClassCleanup(temp.cleanup)
        cls.work = Path(temp.name)

    def test_cache_behavior(self):
        sglight = (ENGINE_SRC / "graphics/graph3d/sglight.cpp").read_text(encoding="utf-8")
        region = extract_region(
            sglight,
            "static void SgReadLightsParse(",
            "u_int *GetNextUnpackAddr(u_int *prim)",
        )
        self.assertIn("SgReadLightsContentHash", region)
        self.assertIn("void SgReadLights(", region)

        harness = (OPT_TESTS / "test_sgreadlights_cache.cpp").read_text(encoding="utf-8")
        marker = "// EXTRACTED_ENGINE_CODE — the driver inserts the sglight.cpp region here."
        self.assertIn(marker, harness)
        combined = harness.replace(marker, region)

        combined_path = self.work / "test_sgreadlights_cache_combined.cpp"
        combined_path.write_text(combined, encoding="utf-8")
        compile_and_run(self.work / "cache", "test_sgreadlights_cache", [combined_path])


class MimHiddenMorphTest(unittest.TestCase):
    """The end-of-animation prediction must agree with mimAddFrame exactly."""

    @classmethod
    def setUpClass(cls):
        temp = tempfile.TemporaryDirectory(prefix="opt60-mim-")
        cls.addClassCleanup(temp.cleanup)
        cls.work = Path(temp.name)

    def test_end_prediction_matches_add_frame(self):
        mime = (ENGINE_SRC / "graphics/motion/mime.cpp").read_text(encoding="utf-8")
        end_pred = extract_function(mime, "static int mimCtrlEndsThisTick(")
        add_frame = extract_function(mime, "u_char mimAddFrame(")
        stop = extract_function(mime, "void mimStop(")

        harness = r"""
#include <cstdio>
#include <cstring>

using u_int = unsigned int;
using u_char = unsigned char;
using u_short = unsigned short;

typedef struct {
    void *mdat;
    int frame;
    u_short furn_id;
    u_short cnt;
    u_char weight_id;
    u_char parts_id;
    u_char reso;
    u_char loop;
    u_char stat;
    u_char rev;
    u_char flg;
    u_char pad;
} MIME_CTRL;

// Frame count is driven by the test through the data pointer value itself:
// the engine treats dat as an opaque blob and only asks mimGetFrameNum.
static u_int g_frame_num = 8;
u_int mimGetFrameNum(u_int *dat)
{
    (void)dat;
    return g_frame_num;
}

""" + stop + "\n" + add_frame + "\n" + end_pred + r"""

static int g_failures = 0;

#define CHECK(cond)                                                          \
    do                                                                       \
    {                                                                        \
        if (!(cond))                                                         \
        {                                                                    \
            printf("FAIL %d: %s\n", __LINE__, #cond);                        \
            g_failures++;                                                    \
        }                                                                    \
    } while (0)

int main()
{
    // Sweep the state space: for every combination the prediction must be 1
    // exactly when mimAddFrame would end the animation (return 1 with a
    // non-looping control), and 0 otherwise.
    for (int rev = 0; rev <= 1; rev++)
    {
        for (int reso = 0; reso <= 4; reso++)
        {
            for (int cnt = 0; cnt <= 4; cnt++)
            {
                for (int frame = -2; frame <= 10; frame++)
                {
                    MIME_CTRL ctrl;
                    memset(&ctrl, 0, sizeof(ctrl));
                    ctrl.stat = 2;
                    ctrl.loop = 0;
                    ctrl.rev = (u_char)rev;
                    ctrl.reso = (u_char)reso;
                    ctrl.cnt = (u_short)cnt;
                    ctrl.frame = frame;
                    ctrl.flg = 0;

                    int predicted = mimCtrlEndsThisTick(&ctrl, (u_int *)0x1000);

                    MIME_CTRL step = ctrl;
                    u_char ended = mimAddFrame(&step, (u_int *)0x1000);

                    if (predicted)
                    {
                        CHECK(ended != 0);
                        CHECK(step.stat == 1);
                    }
                    else
                    {
                        // No prediction: either no end at all, or the control
                        // state makes the skip irrelevant (weighted/looping
                        // are recomputed on the next visible tick anyway).
                        if (ctrl.loop == 0 && (ctrl.flg & 1) == 0)
                        {
                            CHECK(ended == 0);
                        }
                    }

                    if (g_failures > 20)
                    {
                        printf("too many failures\n");
                        return 1;
                    }
                }
            }
        }
    }

    if (g_failures == 0)
    {
        printf("mim end prediction: all checks passed\n");
        return 0;
    }

    printf("mim end prediction: %d failure(s)\n", g_failures);
    return 1;
}
"""
        harness_path = self.work / "test_mim_end.cpp"
        harness_path.write_text(harness, encoding="utf-8")
        compile_and_run(self.work / "mim", "test_mim_end", [harness_path], definitions=("__vita__",))


class HiddenTickGuardSourceTest(unittest.TestCase):
    """Pin the guard structure so later edits cannot silently drop it."""

    def read(self, rel):
        return (ENGINE_SRC / rel).read_text(encoding="utf-8")

    def test_sgsup_hidden_skip_keeps_preprocess(self):
        src = self.read("graphics/graph3d/sgsup.cpp")
        self.assertIn("if (SgShouldPrepareMesh())", src)
        # The block-0 preprocess (texture animation, TRI2 streaming) must run
        # before the guarded per-block loop.
        pre = src.index("SgSortPreProcessP((u_int *) GetTopProcUnitHeaderPtr(hs, 0));")
        guard = src.index("if (SgShouldPrepareMesh())")
        self.assertLess(pre, guard)

    def test_gra3d_mirror_flag_preserved(self):
        src = self.read("graphics/graph3d/gra3d.cpp")
        self.assertIn("Gra3dHiddenVisualTick()", src)
        # Both mirror branches still raise the gameplay-visible mirror flag on
        # hidden ticks.
        hidden_branch = re.compile(
            r"if \(Gra3dHiddenVisualTick\(\)\)\s*\{\s*map_wrk\.mirror_flg = 1;\s*\}"
        )
        self.assertGreaterEqual(len(hidden_branch.findall(src)), 1)

    def test_gra3d_enemy_keeps_cloth_and_motion(self):
        src = self.read("graphics/graph3d/gra3d.cpp")
        enemy = extract_function(src, "int DrawEnemy(int no)")
        self.assertIn("motSetCoord(ani_ctrl, j)", enemy)
        self.assertIn("mimSetVertex(ani_ctrl);", enemy)
        self.assertIn("GetMdlNeckPos", enemy)
        self.assertIn("acsClothCtrl(ani_ctrl,ani_ctrl->mpk_p,mdl_no, 0);", enemy)
        self.assertIn("Gra3dHiddenVisualTick()", enemy)

    def test_gra3d_girl_shadow_pose_kept(self):
        src = self.read("graphics/graph3d/gra3d.cpp")
        girl = extract_function(src, "void DrawGirl(int in_mirror)")
        self.assertIn("ShadowRememberPlayerCaster(", girl)
        self.assertIn("Gra3dHiddenVisualTick()", girl)

    def test_gra3d_calc_girl_coord_conditional_second_pass(self):
        src = self.read("graphics/graph3d/gra3d.cpp")
        calc = extract_function(src, "void CalcGirlCoord()")
        self.assertIn("CalcPlayerActInputCoordinate(cp, hs->blocks - 1);", calc)
        self.assertIn("motPlayerActCtrl(cp)", calc)
        self.assertIn("GetMdlWaistPos(plyr_wrk.bwp, ani_mdl, plyr_mdl_no);", calc)

    def test_mime_hidden_skip_structure(self):
        src = self.read("graphics/motion/mime.cpp")
        self.assertIn("mimCtrlEndsThisTick", src)
        self.assertIn("skip_calc = mikupan_hidden_game_tick && !LoadUncoverPending()", src)
        disp = extract_function(src, "void mimDispChodo(")
        self.assertIn("mimAddFrame(m_ctrl, mdat->dat)", disp)
        self.assertIn("SgSortUnit(mdl_p, -1);", disp)

    def test_ingame_fallen_objects_guarded(self):
        src = self.read("ingame/ingame.cpp")
        self.assertIn("if (!mikupan_hidden_game_tick)", src)
        self.assertIn("FallenObjectsDraw();", src)


if __name__ == "__main__":
    unittest.main()
