#!/usr/bin/env python3
"""Exercise the boot clock sequence with a simulated power service."""
import os
from pathlib import Path
import shlex
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]


class ClockTest(unittest.TestCase):
    def test_boot_clocks(self):
        with tempfile.TemporaryDirectory() as tmp:
            exe = Path(tmp) / "clocks"
            cmd = shlex.split(os.environ.get("CXX", "c++"))
            cmd += ["-std=c++17", "-O1", "-Wall", "-Wextra", "-Werror", "-UNDEBUG",
                    "-I", ROOT / "vita/platform", ROOT / "tools/test_vita_clocks.cpp"]
            if flags := os.environ.get("MIKUPAN_SANITIZE"):
                cmd += ["-fsanitize=" + flags, "-fno-sanitize-recover=all",
                        "-fno-omit-frame-pointer", "-no-pie"]
            subprocess.run(cmd + ["-o", exe], cwd=tmp, check=True)
            subprocess.run([exe], cwd=tmp, check=True)


if __name__ == "__main__":
    unittest.main()
