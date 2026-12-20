#!/usr/bin/env python3
"""Compile and run the promoted opt-v31 host unit tests.

Run python3 -B -m unittest tools/test_vita_opt_v31.py -v. CXX selects the
compiler and MIKUPAN_SANITIZE=address,undefined enables sanitizers.
"""

import os
from pathlib import Path
import shlex
import subprocess
import tempfile
import unittest


TOOLS = Path(__file__).resolve().parent
ROOT = Path(os.environ.get("MIKUPAN_ROOT", TOOLS.parent)).resolve()
OPT_TESTS = TOOLS / "opt_tests"
ENGINE = ROOT if (ROOT / "src/mikupan").is_dir() else ROOT / "engine/MikuPan"
ENGINE_SRC = ENGINE / "src"
ENGINE_SDK = ENGINE / "sdk"


class OptV31Test(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        temp = tempfile.TemporaryDirectory(prefix="opt-v31-")
        cls.addClassCleanup(temp.cleanup)
        cls.work = Path(temp.name)

    def compile_and_run(self, name, *, extra_sources=(), include_dirs=(), definitions=(), link_flags=()):
        case = self.work / name
        case.mkdir()
        exe = case / name
        command = shlex.split(os.environ.get("CXX", "c++"))
        command += ["-std=c++17", "-O2", "-UNDEBUG", "-fno-fast-math", "-ffp-contract=off",
                    "-Wall", "-Wextra", "-Werror"]
        if os.environ.get("MIKUPAN_SANITIZE"):
            command += ["-fsanitize=" + os.environ["MIKUPAN_SANITIZE"],
                        "-fno-omit-frame-pointer", "-fno-sanitize-recover=all"]
        for definition in definitions:
            command.append("-D" + definition)
        for directory in include_dirs:
            command += ["-I", str(directory)]
        command.append(str(OPT_TESTS / (name + ".cpp")))
        command.extend(str(source) for source in extra_sources)
        command.extend(link_flags)
        command += ["-o", str(exe)]
        subprocess.run(command, cwd=case, check=True)
        subprocess.run([str(exe)], cwd=case, check=True)

    def test_cpu_hotpaths(self):
        self.compile_and_run("test_cpu_hotpaths")

    def test_fmv_yuv(self):
        self.compile_and_run("test_fmv_yuv")

    def test_gpu_skinning_parity(self):
        self.compile_and_run("test_gpu_skinning_parity")

    def test_parallel_light(self):
        self.compile_and_run(
            "test_parallel_light",
            extra_sources=(ENGINE_SRC / "graphics/graph3d/sg_lightpool.cpp",),
            include_dirs=(ENGINE_SRC,),
            link_flags=("-pthread",))

    def test_runtime_res(self):
        self.compile_and_run(
            "test_runtime_res",
            include_dirs=(ENGINE_SRC, ENGINE_SDK),
            definitions=("MIKUPAN_TEST_USE_ENGINE_HEADERS", "MIKUPAN_NAMESPACE=EngineEU", "BUILD_EU_VERSION=1"))

    def test_spot3_grade(self):
        self.compile_and_run("test_spot3_grade")

    def test_vita_shadows(self):
        self.compile_and_run("test_vita_shadows")


if __name__ == "__main__":
    unittest.main()
