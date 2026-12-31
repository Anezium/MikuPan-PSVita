#!/usr/bin/env python3
"""Exercise both movie cursors, JP Search and optional FFmpeg decoding on host."""
import argparse
import os
from pathlib import Path
import random
import shlex
import shutil
import struct
import subprocess
import tempfile
from zlib import crc32

import test_vita_undub as u
from test_vita_compact import pack
from vita_data import compact, compact_movies as m, check_data as kit
from vita_data.compact_zstd import compressor


def fixtures(tmp, binary):
    name = "MOVIE/SCN0010.PSS"
    raw, out = tmp / "raw", tmp / "compact"
    rng = random.Random(99)
    data = b"".join(b"\0\0\1\xe0\x0f\xfa\x83\0\0" + rng.randbytes(4087)
                    + b"\0\0\1\xbd\x0f\xfa\x83\0\0" + bytes(4087) for _ in range(64))
    for folder in (raw, raw / "undub"):
        (folder / "MOVIE").mkdir(parents=True)
        (folder / name).write_bytes(data)
    (out / "undub").mkdir(parents=True)
    pack = out / m.NAME
    base = m.write_movies(raw, pack, [name], compressor())
    m.write_movies(raw / "undub", out / "undub" / m.NAME, [name], compressor(), base)
    blob = pack.read_bytes()
    _, size, v, a, f, at, _ = m.ENTRY.unpack_from(blob, m.HEADER.size)

    def put(folder, contents):
        folder.mkdir(parents=True)
        (folder / m.NAME).write_bytes(contents)

    put(out / "reject/short", blob[:15])
    put(out / "reject/truncated", blob[:-1])
    for i in [0, 8, 24, 36, 40, at, len(blob)-1]:
        bad = bytearray(blob)
        bad[i] ^= 1
        put(out / "reject" / str(i), bad)
    for i in [at, at + 16, at + (size // m.CHUNK) * 16, len(blob)-8]:
        bad = bytearray(blob)
        struct.pack_into("<I", bad, i, 0xffffffff)
        struct.pack_into("<I", bad, m.HEADER.size + m.ENTRY.size - 4, crc32(bad[at:]))
        struct.pack_into("<I", bad, 32, crc32(bad[40:40+m.ENTRY.size]))
        struct.pack_into("<I", bad, 36, crc32(bad[:36]))
        put(out / "reject" / f"bounds{i}", bad)
    bad = bytearray(blob)
    bad[m.HEADER.size + m.ENTRY.size] ^= 1
    put(out / "broken", bad)
    result = subprocess.run([binary, raw, out, "--fixture"], check=True, stderr=subprocess.PIPE, text=True)
    marker = "broken/MOVIES.MPV: MOVIE/SCN0010.PSS block 0 chunk 0 codec raw: CRC mismatch"
    assert result.stderr.count(marker) == 1, result.stderr


def search(tmp):
    names = u.movie_table(tmp)
    test = u.compile_test(tmp, compact=True)
    root = tmp / "ux0:data/MikuPan"
    jp = root / "undub"
    u.make_disc(root, b"EU", 2169)
    u.make_disc(jp, b"JP", 1850)
    for name in names:
        u.write(jp / name, name)
    base = m.write_movies(jp, root / m.NAME, names, compressor())

    def launch(mode):
        subprocess.run([test, mode], cwd=tmp, check=True)

    launch("search")
    launch("active")  # compact EU, loose JP
    (tmp / "selection").unlink()
    m.write_movies(jp, jp / m.NAME, names, compressor(), base)
    for name in names:
        (jp / name).unlink()
    launch("invalid")  # missing JP texture pack
    (root / kit.EU_UNDUB).write_bytes(pack(True))
    (root / m.NAME).rename(root / "backup")
    launch("invalid")  # missing EU base
    m.write_movies(tmp / "raw", root / m.NAME, ["MOVIE/SCN0010.PSS"], compressor())
    launch("invalid")  # wrong base
    (root / "backup").replace(root / m.NAME)
    launch("search")
    launch("active")
    (tmp / "selection").unlink()
    game = root / "game"
    game.mkdir()
    (root / m.NAME).rename(game / m.NAME)
    raw = tmp / "raw"
    (raw / kit.EU_PACK).write_bytes(pack(False))
    (raw / kit.EU_UNDUB).write_bytes(pack(True))
    compact.compact_file(raw / kit.EU_PACK, game / kit.EU_PACK)
    compact.compact_file(raw / kit.EU_UNDUB, root / kit.EU_UNDUB, base=raw / kit.EU_PACK)
    for name in (kit.HD, kit.BD):
        (root / name).rename(raw / name)
    (raw / kit.HD).rename(game / kit.HD)
    compact.compact_file(raw / kit.BD, game / kit.BD, hd=game / kit.HD)
    (root / kit.EU_PACK).write_bytes(b"wrong root copy")
    launch("invalid")
    (root / kit.EU_PACK).unlink()
    (jp / kit.BD).rename(raw / "jp.bin")
    compact.compact_file(raw / "jp.bin", jp / kit.BD, hd=jp / kit.HD)
    for path, prefix in ((jp / kit.BD, 0), (root / kit.EU_UNDUB, compact.PACK.size),
                         (game / kit.EU_PACK, compact.PACK.size)):
        original = path.read_bytes()
        bad = bytearray(original)
        bad[prefix + compact.HEADER.size] ^= 1  # valid header, damaged index
        path.write_bytes(bad)
        launch("invalid")
        launch("invalid-boot")
        path.write_bytes(original)
    launch("search")
    launch("active")
    print("PASS game/ compact EU archives, textures and movies with undub/")
    print("PASS mixed and compact JP Search, pair rejection, activation and 90 movie requests")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--prepared", nargs=2, type=Path, metavar=("ORIGINAL", "COMPACT"))
    args = parser.parse_args()
    os.environ.setdefault("MIKUPAN_SANITIZE", "address,undefined")
    with tempfile.TemporaryDirectory() as folder:
        tmp = Path(folder)
        for header in ("psp2/io/fcntl.h", "psp2/io/stat.h"):
            u.write(tmp / header, "#pragma once\n")
        u.write(tmp / "mikupan/io/mikupan_file.h", "struct SDL_IOStream; SDL_IOStream* MikuPan_OpenStream(const char*);\n")
        u.write(tmp / "mikupan/debug/mikupan_logging.h", "#define info_log(...) ((void)0)\n")
        binary = tmp / "movies"
        av = u.SRC / "mikupan/av"
        libs = ["libavformat", "libavcodec", "libswscale", "libavutil"]
        ff = []
        if shutil.which("pkg-config") and subprocess.run(["pkg-config", "--exists", *libs]).returncode == 0:
            ff = ["-DTEST_FFMPEG", av / "mikupan_video_decoder.cpp", *shlex.split(
                subprocess.check_output(["pkg-config", "--cflags", "--libs", "--static", *libs], text=True))]
        subprocess.run([os.environ.get("CXX", "c++"), "-std=c++20", "-g", "-O1", "-fno-omit-frame-pointer",
                        "-fsanitize=address,undefined", "-fno-sanitize-recover=all", "-I", tmp, "-I", u.SRC,
                        u.TOOLS / "test_vita_movies.cpp", u.SRC / "mikupan/io/mikupan_movies.cpp",
                        av / "mikupan_audio_decoder.cpp", *ff, "-Wl,--wrap=SDL_IOFromFile",
                        *u.sdl_flags(), "-lzstd", "-lz", "-pthread", "-o", binary], check=True)
        fixtures(tmp, binary)
        search(tmp)
        if args.prepared:
            names = [name for name in kit.movie_paths() if not name.endswith("P.PSS")]
            names += ["undub/" + name for name in kit.movie_paths(japanese=True)]
            subprocess.run([binary, *args.prepared, *names], check=True)
            print("PASS 85 movies, seeks, PCM" + (", FFmpeg YUV frames and timestamps" if ff else ""))


if __name__ == "__main__":
    main()
