#!/usr/bin/env python3
"""Check Vita undub startup, virtual archive and FMV selection with host SDL3."""
# SPDX-License-Identifier: AGPL-3.0-only
from pathlib import Path
import os
import re
import shlex
import shutil
import struct
import subprocess
import tempfile

TOOLS = Path(__file__).resolve().parent
ROOT = TOOLS.parent
SRC = ROOT / "src"


def sdl_flags():
    if "SDL3_PREFIX" in os.environ:
        root = Path(os.environ["SDL3_PREFIX"])
    elif shutil.which("pkg-config") and subprocess.run(
            ["pkg-config", "--exists", "sdl3"]).returncode == 0:
        args = subprocess.check_output(["pkg-config", "--cflags", "--libs", "sdl3"],
                                       encoding="utf-8")
        return shlex.split(args)
    else:
        root = Path("/opt/homebrew")
    return ["-isystem", str(root / "include"), "-L" + str(root / "lib"), "-lSDL3"]


def write(path, text):
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_text(text, encoding="utf-8")


def movie_table(tmp):
    # Compare both EU video modes to each other by scene index. The localized
    # mpegStaff table has no Japanese equivalent in the loose movie set.
    source = (SRC / "graphics/mov/movie.cpp").read_text(
        encoding="utf-8", errors="surrogateescape")
    eu = source.split("char *mpegName[][40] = {", 1)[1].split("#else", 1)[0]
    table = [p.replace("\\\\", "/") for p in re.findall(
        r"cdrom0:\\\\(MOVIE[0-5]?\\\\[A-Z0-9]+\.PSS);1", eu)]
    if len(table) != 90 or len(set(table)) != 90:
        raise ValueError("Check the EU mpegName and mpegStaff layout")
    japanese = table[40:80]
    rows = []
    for i, request in enumerate(table):
        expected = japanese[i % 40] if i < 80 else ""
        rows.append(f'    {{"{request}", "{expected}"}},\n')
    write(tmp / "movies.inc",
          "struct Movie { const char *request; const char *expected; };\n"
          "static const Movie movies[] = {\n" + "".join(rows) + "};\n")
    return japanese


def compile_test(tmp, compact=False):
    for header in ("mikupan/io/mikupan_file.h", "mikupan/mikupan_config.h",
                   "mikupan/ui/mikupan_ui.h", "os/eeiop/cdvd/eecdvd.h"):
        write(tmp / header, "#pragma once\n")
    write(tmp / "spdlog/spdlog.h", "#pragma once\nnamespace spdlog {\n" + "".join(
        f"template<typename... T> inline void {name}(T&&...) {{}}\n"
        for name in ("warn", "error", "info")) + "}\n")
    flags = ["-std=c++20", "-O1", "-fno-omit-frame-pointer", "-DBUILD_EU_VERSION=1",
             "-I" + str(tmp), "-I" + str(SRC), "-I" + str(ROOT / "sdk")]
    sanitize = os.environ.get("MIKUPAN_SANITIZE")
    if sanitize:
        flags += ["-fsanitize=" + sanitize, "-fno-sanitize-recover=all"]
    if compact:
        pack = (SRC / "mikupan/rendering/mikupan_baked_texture.cpp").read_text(encoding="utf-8")
        # Build the actual pack validator without the renderer or baker.
        types = pack[pack.index("#ifdef MIKUPAN_COMPACT_DATA\nstruct PackStream"):
                     pack.index("std::unique_ptr<Pack> g_pack;")]
        loader = pack[pack.index("const char* PackFileName()"):pack.index("/// First-launch bake")]
        write(tmp / "pack_loader.inc", types + loader)
        flags += ["-DMIKUPAN_COMPACT_DATA", str(SRC / "mikupan/io/mikupan_compact.cpp"),
                  str(SRC / "mikupan/io/mikupan_movies.cpp")]
    binary = tmp / "test-undub"
    subprocess.run([os.environ.get("CXX", "c++"), *flags,
                    str(TOOLS / "test_vita_undub.cpp"),
                    str(SRC / "mikupan/io/mikupan_disc_image.cpp"),
                    *sdl_flags(), *(["-lzstd", "-lz"] if compact else []),
                    "-o", str(binary)], check=True)
    return binary


def make_disc(folder, tag, count):
    folder.mkdir(exist_ok=True, parents=True)
    with (folder / "IMG_HD.BIN").open("wb") as hd, (folder / "IMG_BD.BIN").open("wb") as bd:
        for i in range(count):
            hd.write(struct.pack("<II", i, 2048))
            bd.write(struct.pack("<2sH", tag, i) * 512)


def main():
    with tempfile.TemporaryDirectory() as output:
        tmp = Path(output)
        names = movie_table(tmp)
        binary = compile_test(tmp)

        def launch(mode):
            subprocess.run([str(binary), mode], cwd=tmp, check=True)

        data = tmp / "ux0:data/MikuPan"
        disc = data / "undub"
        make_disc(data, b"EU", 2169)
        launch("absent")
        make_disc(disc, b"JP", 12)
        launch("invalid")
        make_disc(disc, b"JP", 1850)
        for name in names:
            if name != "MOVIE/SCN0010.PSS":
                write(disc / name, name)
        launch("search")
        launch("missing")
        write(disc / "MOVIE/SCN0010.PSS", "MOVIE/SCN0010.PSS")
        launch("active")
        launch("off")
    print("PASS Vita undub, search and restart, 2169 entries, 90 EU movie paths")


if __name__ == "__main__":
    main()
