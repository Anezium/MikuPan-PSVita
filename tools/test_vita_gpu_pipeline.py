"""Run the same GPU decision code as the Vita build, with host sanitizers."""
import os
from pathlib import Path
import shlex
import subprocess
import tempfile
import unittest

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
            subprocess.run(args + [Path(__file__).with_suffix(".cpp"), "-o", exe], check=True)
            subprocess.run([exe], check=True)


if __name__ == "__main__":
    unittest.main()
