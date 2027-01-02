"""Run the indexed and unindexed production spotlight proofs."""
from pathlib import Path
import os
import shlex
import subprocess
import tempfile

root = Path(__file__).resolve().parents[1]
with tempfile.TemporaryDirectory() as work:
    exe = Path(work) / "spots"
    subprocess.run(shlex.split(os.getenv("CXX", "c++")) + [
        "-std=c++17", "-O2", "-fno-fast-math", "-ffp-contract=off", "-UNDEBUG",
        "-no-pie", "-fsanitize=" + os.getenv("MIKUPAN_SANITIZE", "address,undefined"),
        "-fno-sanitize-recover=all", "-I", root / "vita/gpu_gxm",
        Path(__file__).with_suffix(".cpp"), "-o", exe], check=True)
    subprocess.run([exe], check=True)
