"""Run the same GPU decision code as the Vita build, with host sanitizers."""
import os
from pathlib import Path
import shlex
import subprocess
import tempfile
import unittest

from test_vita_photo_fade import function

ROOT = Path(__file__).resolve().parents[1]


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
            finder = gpu[gpu.index("struct FinderDraw"):gpu.index("struct PipelineStorage")]
            definitions = [function(gpu, name) for name in (
                "MikuPan_VitaQueueFinderEffects", "CanQueueFinder", "QueueFinder", "ResolveFinder",
                "MikuPan_VitaFinishFinderEffects")]
            (Path(work) / "finder.inc").write_text(finder + MOCK + "\n".join(definitions), encoding="utf-8")
            subprocess.run(args + ["-I", work, Path(__file__).with_suffix(".cpp"), "-o", exe], check=True)
            subprocess.run([exe], check=True)


MOCK = r"""
static struct {
    FinderDraw pending[3];
    unsigned count, fclip_hits;
    bool queue, copy;
} g_pipeline{};
static void ResolveFinder(const FinderClip::Rect *clip = nullptr);
static void FlushFinder() { if (g_pipeline.count) ResolveFinder(); }
"""


if __name__ == "__main__":
    unittest.main()
