"""Run the same GPU decision code as the Vita build, with host sanitizers."""
import os
from pathlib import Path
import shlex
import subprocess
import tempfile
import unittest

from test_vita_photo_fade import function

ROOT = Path(__file__).resolve().parents[1]


def hud_definitions(gpu):
    # The upload prefix contains all cache changes, before allocation/tiling.
    start = gpu.index("static void ScanRgba8AlphaFlags")
    scan = gpu[start:gpu.index("static unsigned int CreateTextureInternal(", start)]
    upload = function(gpu, "UploadTextureRGBA8")
    return "\n".join((scan, upload[:upload.index("    /* Up to two frames")] + "    (void)total_bytes;\n}",
                      function(gpu, "MikuPan_GPUReleaseTexture"), function(gpu, "DrawSparseHud")))


def tick_definitions(gpu):
    def source(name):
        return (ROOT / "src" / name).read_text(encoding="utf-8")

    info = source("ingame/info/inf_disp.cpp")
    renderer = source("mikupan/rendering/mikupan_renderer.cpp")
    game = function(source("ingame/ingame.cpp"), "InGameMain")
    tick = function(source("main/main.cpp"), "MikuPan_RunGameTick")
    assert tick.index("EiMain();") < tick.index("GameMain();")
    assert game.index("gra3dDraw();") < game.index("PlyrCtrlMain();") < game.index("gra2dDraw(GRA2D_CALL_IG3)")
    # Follow the actual call site, including the old pre-input prediction.
    early = "InformationPredictFinder();" in function(renderer, "MikuPan_BeginRenderedTick")
    if not early:
        draw = function(source("graphics/graph3d/gra3d.cpp"), "gra3dDraw")
        assert "MikuPan_PredictFinderBeforeDraw();" not in game
        assert draw.index("SgSetRefCamera(&camera);") < draw.index("MikuPan_PredictFinderBeforeDraw();") < draw.index("MikuPan_DrawSourcePush(")
        yield function(renderer, "MikuPan_PredictFinderBeforeDraw")
    yield f"constexpr bool earlyPrediction = {int(early)};"
    yield "\n".join(line for line in source("main/glob.h").splitlines() if "_PRESSED()" in line)
    vu = (ROOT / "sdk/sce/libvu0.cpp").read_text(encoding="utf-8")
    obj = source("graphics/graph2d/effect_obj.cpp")
    for name in ("StoreProjected", "sceVu0RotTransPers"):
        yield function(vu, name)
    for name in ("PartsDeformRejected", "FinderRejectsEntireDeform"):
        yield function(obj, name)
    for name in ("MikuPan_VitaFinderRefused", "RecordFinderOutcome", "MikuPan_VitaPredictFinder", "ClipFinderMesh", "MikuPan_VitaFinder3dClippedThisFrame"):
        if name in gpu:
            yield function(gpu, name)
    screen = source("graphics/graph2d/effect_scr.cpp")
    if "HasActiveBlurOrFocus" in screen:
        yield function(screen, "HasActiveBlurOrFocus")
    yield function(source("graphics/graph2d/effect.cpp"), "FinderHasSceneEffects")
    for name in ("InformationDispCanClip", "InformationPredictFinder", "FndrFade", "InformationDispModeCtrl",
                 "MikuPan_AddFinderMaskQuad", "MikuPan_AddFinderBlurQuad", "MikuPan_DrawFinderViewportMask"):
        yield function(info, name)
    main = function(info, "InformationDispMain")
    yield main[:main.index("    // Keep HUD state")] + "#endif\n    (void)fndr_mx; (void)fndr_my;\n}"


class Pipeline(unittest.TestCase):
    def test_pipeline(self):
        with tempfile.TemporaryDirectory() as work:
            exe = Path(work) / "pipeline"
            args = shlex.split(os.environ.get("CXX", "c++"))
            args += ["-std=c++20", "-O2", "-Wall", "-Wextra", "-Werror", "-UNDEBUG",
                     "-ffp-contract=off", "-fno-fast-math", "-no-pie", "-I", ROOT / "src",
                     "-I", ROOT / "vita/gpu_gxm", "-fno-sanitize-recover=all",
                     "-fsanitize=" + os.getenv("MIKUPAN_SANITIZE", "address,undefined")]
            gpu = (ROOT / "vita/gpu_gxm/mikupan_gpu_gxm.cpp").read_text(encoding="utf-8")
            cg = (ROOT / "vita/shaders/hall_blur_pair_f.cg").read_text(encoding="utf-8")
            (Path(work) / "hall.inc").write_text(cg.split("// Fragment")[0].replace("float3", "float"), encoding="utf-8")
            (Path(work) / "tick.inc").write_text("\n".join(tick_definitions(gpu)), encoding="utf-8")
            (Path(work) / "finish.inc").write_text(function(gpu, "TimedGxmFinish"), encoding="utf-8")
            finder = gpu[gpu.index("struct FinderDraw"):gpu.index("struct PipelineStorage")]
            definitions = [function(gpu, name) for name in (
                "MikuPan_VitaQueueFinderEffects", "CanQueueFinder", "QueueFinder", "ResolveFinder",
                "MikuPan_VitaFinishFinderEffects", "MikuPan_VitaGpuDrawSolidTriangles")]
            (Path(work) / "finder.inc").write_text(finder + MOCK + "\n".join(definitions), encoding="utf-8")
            (Path(work) / "hall_draw.inc").write_text("\n".join(function(gpu,n) for n in
                ("DeferHallBase","HallState","TryHall")), encoding="utf-8")
            (Path(work) / "hud.inc").write_text(hud_definitions(gpu), encoding="utf-8")
            subprocess.run(args + ["-I", work, Path(__file__).with_suffix(".cpp"), "-o", exe], check=True)
            subprocess.run([exe], check=True)


MOCK = r"""
static struct {
    FinderDraw pending[3];
    struct { unsigned current; } hall;
    unsigned count, fclip_hits, fclip3d_hits;
    unsigned refused[unsigned(FinderClip::Refusal::Count)] = {};
    FinderClip::Refusal refusal = FinderClip::Refusal::Other;
    bool queue, copy, predicted;
    FinderClip::Scene finder;
} g_pipeline{};
[[maybe_unused]] static void FlushHallBase() { g_pipeline.hall.current=0; }
static void ResolveFinder(const FinderClip::Rect *clip = nullptr);
static void FlushFinder() { if (g_pipeline.count) ResolveFinder(); }
"""


if __name__ == "__main__":
    unittest.main()
