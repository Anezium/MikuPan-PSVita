#!/usr/bin/env python3
"""Exercise the Vita SPU registers and positional file streams without hardware."""
import os
from pathlib import Path
import shlex
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]


class MemoryTests(unittest.TestCase):
    def build_and_run(self, name, headers, flags):
        with tempfile.TemporaryDirectory() as directory:
            tmp = Path(directory)
            # The C++ fixtures supply the SDL and kernel calls used by each source.
            for header in headers:
                path = tmp / header
                path.parent.mkdir(parents=True, exist_ok=True)
                path.touch()
            cmd = shlex.split(os.environ.get("CXX", "c++"))
            cmd += ["-std=gnu++20", "-O1", "-g", "-UNDEBUG", "-I", tmp, *flags]
            if sanitize := os.environ.get("MIKUPAN_SANITIZE", "address,undefined"):
                cmd += ["-fsanitize=" + sanitize, "-fno-sanitize-recover=all",
                        "-fno-omit-frame-pointer", "-no-pie"]
            exe = tmp / name
            subprocess.run(cmd + [ROOT / f"tools/test_vita_{name}.cpp", "-o", exe],
                           cwd=tmp, check=True)
            subprocess.run([exe], cwd=tmp, check=True, timeout=30)

    def test_spu(self):
        self.build_and_run("spu", [
            "SDL3/SDL_audio.h", "SDL3/SDL_init.h", "SDL3/SDL_platform.h",
            "SDL3/SDL_stdinc.h", "SDL3/SDL_thread.h", "mikupan/debug/mikupan_logging_c.h",
        ], ["-DBUILD_EU_VERSION", "-DMIKUPAN_VITA_AUDIO", "-pthread",
            "-idirafter", ROOT / "sdk/sce", "-idirafter", ROOT / "sdk",
            "-idirafter", ROOT / "src", "-idirafter", ROOT / "src/iop"])

    def test_io_stream(self):
        self.build_and_run("io_stream", [
            "SDL3/SDL_iostream.h", "psp2common/kernel/threadmgr.h",
            "psp2/io/fcntl.h", "psp2/io/stat.h",
        ], ["-D__vita__", "-I", ROOT / "vita/platform"])


if __name__ == "__main__":
    unittest.main()
