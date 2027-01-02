#!/usr/bin/env python3
"""Run the Vita GXM startup and teardown code against a fault-injecting host driver."""

import os
from pathlib import Path
import shlex
import subprocess
import tempfile
import unittest


ROOT = Path(__file__).resolve().parents[1]
GPU = ROOT / "vita/gpu_gxm"


def startup_source():
    code = (GPU / "mikupan_gpu_gxm.cpp").read_text(encoding="utf-8")

    def section(start, end):
        pos = code.index(start)
        return code[pos:code.index(end, pos)]

    depth = (ROOT / "src/mikupan/gameplay/mikupan_point_depth.h").read_text(encoding="utf-8")
    # Keep both public entry points intact, including their early returns.
    return "\n".join((
        next(line for line in depth.splitlines() if line.startswith("#define MIKUPAN_POINT_DEPTH_KEY_SELFTEST ")),
        section("static constexpr int kDispW =", "static constexpr unsigned int kMaxBuffers"),
        section("/* --- GXM core objects", "struct DeferredFree")
        .replace("static GxmLinearHeap ", "static TestHeap "),
        section("static constexpr size_t kUniRingSliceBytes", "enum GxmMatrixTrack"),
        section("/* --- Patcher memory callbacks", "/* Only the display queue thread"),
        section("namespace dq\n{", "static inline bool KeysEqual"),
        section("static bool Init()\n{", "/* Frame start: retire the previous bank"),
        section("} /* namespace dq */", "/* sceGxmFinish on a runtime path"),
    ))


class GxmInitTest(unittest.TestCase):
    def test_patch_cleanup(self):
        src = (GPU / "mikupan_gpu_gxm.cpp").read_text(encoding="utf-8")
        shutdown = src[src.index("void MikuPan_GPUShutdown("):]
        self.assertIn("i < kFsLayouts; ++i)\n        FreeUniformImage(g_fs_uni[i])", shutdown)
        self.assertIn("i < FS_COUNT; ++i)\n    {\n        if (g_fs_progs[i].patcher_id)", shutdown)
        self.assertIn("sceGxmShaderPatcherUnregisterProgram(g_patcher, g_fs_progs[i].patcher_id)", shutdown)

    def test_startup_faults_and_retries(self):
        with tempfile.TemporaryDirectory() as work:
            tmp = Path(work)
            (tmp / "psp2/kernel").mkdir(parents=True)
            for name in ("psp2/gxm.h", "psp2/kernel/sysmem.h"):
                (tmp / name).touch()
            (tmp / "startup.inc").write_text(startup_source(), encoding="utf-8")
            exe = tmp / "gxm_init"
            cmd = shlex.split(os.environ.get("CXX", "c++"))
            cmd += ["-std=c++17", "-O1", "-Wall", "-Wextra", "-Werror", "-UNDEBUG",
                    "-I", tmp, "-I", GPU, Path(__file__).with_suffix(".cpp")]
            if flags := os.environ.get("MIKUPAN_SANITIZE"):
                cmd += ["-fsanitize=" + flags, "-fno-sanitize-recover=all",
                        "-fno-omit-frame-pointer", "-no-pie"]
            subprocess.run(cmd + ["-o", exe], cwd=tmp, check=True)
            result = subprocess.run([exe], cwd=tmp, text=True, stdout=subprocess.PIPE)
            self.assertEqual(result.returncode, 0, result.stdout.strip())
            print(result.stdout.strip())


if __name__ == "__main__":
    unittest.main()
