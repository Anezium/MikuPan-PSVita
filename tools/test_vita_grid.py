#!/usr/bin/env python3
"""Exercise the actual screen-copy planner and serial tracking with a CPU blit.

Run python3 tools/test_vita_grid.py -v. On ARM the test also compiles the
NEON bounds path. MIKUPAN_SANITIZE=address,undefined enables sanitizers.
"""

import os
from pathlib import Path
import shlex
import subprocess
import tempfile
import unittest


TOOLS = Path(__file__).resolve().parent
ROOT = Path(os.environ.get("MIKUPAN_ROOT", TOOLS.parent)).resolve()


SRC = ROOT / "src"


def section(text, begin, end):
    start = text.index(begin)
    return text[start:text.index(end, start)].rstrip() + "\n"


open_grid = r"""
    constexpr unsigned MIKUPAN_SKIP_ACTOR_GRID=1u<<19, EF_ENEFIRE=0, EF_NEGA=1;
    unsigned MikuPan_VitaFinderSkipMask=mask;
    (void)MikuPan_VitaFinderSkipMask; (void)MIKUPAN_SKIP_ACTOR_GRID;
    struct EFFECT_CONT { struct { unsigned char uc8[1]; } dat; void *pnt[2]; } fire{}, eff{}, efcnt[2]{};
    struct Enemy { int d_pd, d_pd2, nee_col; float nee_rate; EFFECT_CONT *nee; } ene_wrk[1]{};
    auto &en=ene_wrk[0];
    en.nee=&fire; en.nee_rate=primary_fire ? 1.f : 0.f;
    fire.pnt[1]=&en.nee_col;
    efcnt[EF_NEGA].dat.uc8[0]=negative;
    auto *deform=&eff;
    eff.pnt[1]=secondary ? &en.d_pd2 : &en.d_pd;
    float uv[289][2]{}, gl_ndc[289][3]{}, (*src_uv)[2]=uv;
    unsigned char gl_clip[289]{}, use_alpha[289]{};
    float aprate=.75f;
    const int total=289, pnumw=16;
    auto PrepareGhostGrid=[](int,int,float (*)[2],float (*)[3],unsigned char*) {};
    auto SampleEnemyFire=[](const EFFECT_CONT*,float (*)[2],float (*light)[3],int n) {
        for(int i=0;i<n;++i) for(float &v:light[i]) v+=.25f;
    };
    auto FilterGhostLight=[](int,int n,float (*)[3],float (*soft)[2]) {
        for(int i=0;i<n;++i) for(float &v:soft[i]) v+=.5f;
    };
"""
check_grid = r"""
    assert(ghost);
    const bool lit=primary_fire && !negative && !secondary;
    for(int i=0;i<total;++i) {
        if(clipped && i%5==1) continue;
        float v[12];
        memset(v,0x55,sizeof v);
        use_alpha[i]=i%129;
        write_vertex(v,i);
        for(int j=2;j<=6;++j) assert(v[j]==(lit ? (j<4 ? .5f : .25f) : 0.f));
        assert(v[7]==(unsigned char)(use_alpha[i]*aprate)/128.f);
        if (!mask && !lit) assert(light[i][0]==.25f && soft[i][0]==.5f);
    }
"""


def generate(work):
    render = SRC / "mikupan/rendering"
    info = (render.parents[1] / "ingame/info/inf_disp.cpp").read_text(encoding="utf-8")
    effect = (render.parents[1] / "graphics/graph2d/effect.cpp").read_text(encoding="utf-8")
    sprite = (render / "mikupan_sprite.cpp").read_text(encoding="utf-8")
    renderer = (render / "mikupan_renderer.h").read_text(encoding="utf-8")
    gpu = (ROOT / "vita/gpu_gxm/mikupan_gpu_gxm.cpp").read_text(encoding="utf-8")
    # Keep both sides of the actual partial/full contract. Only the memory
    # transfer and unrelated rendering state are supplied by the test.
    types = (
        section(renderer, "typedef enum MikuPan_ScreenCopyReason", "} MikuPan_ScreenCopyReason;")
        + "} MikuPan_ScreenCopyReason;\n"
        + section(sprite, "typedef enum MikuPan_ScreenCopySample", "} MikuPan_ScreenCopySample;")
        + "} MikuPan_ScreenCopySample;\n"
        + section(sprite, "#define MIKUPAN_SCREEN_COPY_DIRTY_BOXES", 'extern "C"')
        + section(gpu, "static uint32_t g_texture_write_serial =", "/* --- Planar YUV420p")
        + section(gpu, "struct LastCopy", "static LastCopy g_last_copy;")
        + "static LastCopy g_last_copy;\n"
    )
    api = (
        section(gpu, 'extern "C" int MikuPan_VitaGpuIsSceneTargetActive(', "\n}")
        + "}\n"
        + section(gpu, 'extern "C" unsigned int MikuPan_VitaGpuTextureWriteSerial(',
                  "unsigned int MikuPan_GPUGetRequestedSceneWidth(")
        + section(gpu, 'extern "C" void MikuPan_VitaGpuNoteGridWrite(', "\n}")
        + "}\n"
        + section(gpu, "static bool GridReadTiles(", "\n#endif\n\nbool MikuPan_GPUCopyTexture(")
        + section(gpu, "bool MikuPan_GPUCopyTexture(", "unsigned int MikuPan_GPURegisterVertexArray(")
    )
    draws = (
        "#ifdef __vita__\n"  # the bounds/dirty box helpers are Vita-only
        + section(sprite, "static inline float MikuPan_FastMinF(",
                  "\nstatic int MikuPan_UpdateScreenCopyTexture(")
    )
    # Keep the actual finder transition and effect dispatch. A new reader
    # invalidates the last-aura condition and should fail the phase test.
    ordered = section(effect, "void EffectZSort2()", "void EffectZSort3()")
    last_loop = "    for (i = 0; i < num; i++)"
    dispatch = (
        section(info, "bool InformationDispMayDrawFinder(void)", "\n}") + "}\n"
        + section(info, "static void FndrFade()\n{", "\n}") + "}\n"
        + section(info, "void InformationDispModeCtrl()\n{", "\n}") + "}\n"
        + "static void dispatch(int num)\n{\n    int i, j;\n    Effect *ec;\n"
        + ordered[ordered.rindex(last_loop):]
    )
    obj = (SRC / "graphics/graph2d/effect_obj.cpp").read_text(encoding="utf-8")
    grid = (section(obj, "static inline void WritePartsVertex", "static inline bool PartsDeformNeedsProjection")
            + "static void ghost_pass(bool primary_fire, bool negative, bool secondary, bool clipped, unsigned mask) {\n"
            + open_grid
            + section(obj, "        static float warped[289]", "#ifdef __vita__\n        if (full)")
            + check_grid + "}\n")
    for name, code in (("ghost_vertices", grid), ("grid_types", types), ("grid_gpu", api),
                       ("grid_draws", draws), ("grid_phase", dispatch)):
        (work / (name + ".inc")).write_text(code, encoding="utf-8")


class GridCopyTest(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        temp = tempfile.TemporaryDirectory()
        cls.addClassCleanup(temp.cleanup)
        cls.work = Path(temp.name)
        cls.exe = cls.work / "grid"
        generate(cls.work)
        command = shlex.split(os.environ.get("CXX", "c++"))
        command += ["-std=c++17", "-O2", "-UNDEBUG", "-fno-fast-math", "-ffp-contract=off",
                    "-I", str(cls.work), "-Wall", "-Wextra", "-Werror"]
        if os.environ.get("MIKUPAN_SANITIZE"):
            command += ["-fsanitize=" + os.environ["MIKUPAN_SANITIZE"], "-fno-sanitize-recover=all"]
        subprocess.run(command + [str(TOOLS / "test_vita_grid.cpp"), "-o", str(cls.exe)],
                       cwd=cls.work, check=True)

    def test_bounds(self):
        subprocess.run([self.exe, "bounds"], cwd=self.work, check=True)

    def test_reuse(self):
        subprocess.run([self.exe, "reuse"], cwd=self.work, check=True)

    def test_fallback(self):
        subprocess.run([self.exe, "fallback"], cwd=self.work, check=True)

    def test_aura_and_finder(self):
        subprocess.run([self.exe, "aura"], cwd=self.work, check=True)


if __name__ == "__main__":
    unittest.main()
