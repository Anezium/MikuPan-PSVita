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
            cg = (ROOT / "vita/shaders/hall_temporal_composite_f.cg").read_text(encoding="utf-8")
            (Path(work) / "hall.inc").write_text(cg.split("// Fragment")[0].replace("float3", "float"), encoding="utf-8")
            finder = gpu[gpu.index("struct FinderDraw"):gpu.index("struct PipelineStorage")]
            definitions = [function(gpu, name) for name in (
                "MikuPan_VitaQueueFinderEffects", "CanQueueFinder", "QueueFinder", "ResolveFinder",
                "MikuPan_VitaFinishFinderEffects", "MikuPan_VitaGpuDrawSolidTriangles")]
            (Path(work) / "finder.inc").write_text(finder + MOCK + "\n".join(definitions), encoding="utf-8")
            (Path(work) / "hall_draw.inc").write_text("\n".join(function(gpu,n) for n in
                ("HallState","QueueHallContrast","TryHall")), encoding="utf-8")
            (Path(work) / "hud.inc").write_text(hud_definitions(gpu), encoding="utf-8")
            subprocess.run(args + ["-I", work, Path(__file__).with_suffix(".cpp"), "-o", exe], check=True)
            subprocess.run([exe], check=True)


MOCK = r"""
static struct {
    FinderDraw pending[3];
    unsigned count, fclip_hits;
    bool queue, copy, predicted;
    FinderClip::Scene finder;
} g_pipeline{};
static bool QueueHallContrast(const float *,int) { return false; }
static void ResolveFinder(const FinderClip::Rect *clip = nullptr);
static void FlushFinder() { if (g_pipeline.count) ResolveFinder(); }
"""


if __name__ == "__main__":
    unittest.main()
