#!/usr/bin/env python3
"""Run the real CD sector and file reader against legacy and compact discs."""
# SPDX-License-Identifier: AGPL-3.0-only
import os
from pathlib import Path
import subprocess
import tempfile

import test_vita_undub as u
from vita_data.compact import compact_file


def main():
    with tempfile.TemporaryDirectory() as folder:
        tmp = Path(folder)
        u.write(tmp / "spdlog/spdlog.h", "#pragma once\nnamespace spdlog {\n" + "".join(
            f"template<typename... T> inline void {name}(T&&...) {{}}\n"
            for name in ("error", "critical", "info", "warn")) + "}\n")
        u.write(tmp / "mikupan/debug/mikupan_logging.h", "#define info_log(...) ((void)0)\n")
        u.write(tmp / "mikupan/ui/mikupan_ui.h", "struct SDL_Window; SDL_Window *MikuPan_GetUiWindow();\n")
        u.write(tmp / "os/eeiop/cdvd/eecdvd.h", "int GetFileNameCount();\n")
        binary = tmp / "libcdvd"
        sources = [u.SRC / f"mikupan/io/mikupan_{name}.cpp"
                   for name in ("file", "compact", "movies", "disc_image", "undub")]
        subprocess.run([os.environ.get("CXX", "c++"), "-std=c++20", "-g", "-O1",
                        "-ffunction-sections", "-fdata-sections", "-fno-omit-frame-pointer",
                        "-fsanitize=address,undefined", "-fno-sanitize-recover=all",
                        "-DBUILD_EU_VERSION", "-DMIKUPAN_COMPACT_DATA",
                        "-I", tmp, "-I", u.SRC, "-I", u.ROOT / "sdk",
                        u.TOOLS / "test_vita_libcdvd.cpp", u.ROOT / "sdk/sce/libcdvd.cpp", *sources,
                        "-Wl,--gc-sections,--wrap=SDL_IOFromFile", *u.sdl_flags(), "-lzstd", "-lz",
                        "-pthread", "-o", binary], check=True)

        data = tmp / "data"
        u.make_disc(data, b"EU", 2169)
        u.make_disc(data / "undub", b"JP", 1850)
        subprocess.run([binary], cwd=tmp, check=True)
        for root in (data, data / "undub"):
            bd = root / "IMG_BD.BIN"
            original = bd.rename(root / "legacy")
            compact_file(original, bd, hd=root / "IMG_HD.BIN")
        subprocess.run([binary], cwd=tmp, check=True)
    print("PASS libcdvd legacy and compact reads, shared cursor, short read, undub switch and reset")


if __name__ == "__main__":
    main()
