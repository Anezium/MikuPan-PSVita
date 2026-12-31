#!/usr/bin/env python3
"""Exercise the actual compact readers with sanitizers and optional prepared data."""
import argparse
from pathlib import Path
import os
import random
import struct
import subprocess
import tempfile
from zlib import crc32

import test_vita_undub as undub
from vita_data import compact as c


def mixed_archives(tmp, test):
    root = tmp / "ux0:data/MikuPan"
    raw, compact = tmp / "discs", tmp / "compressed"
    undub.make_disc(raw, b"EU", 2169)
    undub.make_disc(raw / "undub", b"JP", 1850)
    (root / "undub").mkdir(parents=True)
    for folder in (Path("."), Path("undub")):
        hd, bd = folder / "IMG_HD.BIN", folder / "IMG_BD.BIN"
        (root / hd).symlink_to(raw / hd)
        c.compact_file(raw / bd, compact / bd, hd=raw / hd)
    for eu, jp in ((raw, raw), (compact, raw), (raw, compact), (compact, compact)):
        for name, origin in (("IMG_BD.BIN", eu), ("undub/IMG_BD.BIN", jp)):
            (root / name).unlink(missing_ok=True)
            (root / name).symlink_to(origin / name)
        subprocess.run([test, "mixed"], cwd=tmp, check=True)
    print("PASS 2169 virtual entries and both gap boundaries for all EU/JP combinations", flush=True)


def probes(tmp, test, raw, compact):
    root = tmp / "ux0:data/MikuPan"
    for name in ("IMG_HD.BIN", "undub/IMG_HD.BIN"):
        (root / name).unlink()
        (root / name).symlink_to(raw / name)
    # EU/JP combinations cover both legacy and compact texture bases and archives.
    for eu, jp in ((raw, raw), (compact, raw), (raw, compact), (compact, compact)):
        for name, origin in (("IMG_BD.BIN", eu), ("undub/IMG_BD.BIN", jp), (c.EU, eu), (c.JP, jp)):
            (root / name).unlink(missing_ok=True)
            (root / name).symlink_to(origin / name)
        for mode in ("probe-eu", "probe-jp"):
            subprocess.run([test, mode], cwd=tmp, check=True)
    print("PASS real pack source checks and altered probes for all EU/JP combinations", flush=True)


def pack(jp):
    raw = bytearray(c.PACK.size)

    def put(data):
        at = len(raw)
        raw.extend(data)
        return at

    palette = put(bytes(range(256)) * 256)
    high = put(b"".join(struct.pack("<I", i % 300) for i in range(16384)))
    rgba = put(random.Random(9).randbytes(65536))
    pixels = put(b"RGBA" * 2048)
    entry = bytearray(random.Random(5).randbytes(98304))
    entry[1024] = int(jp)
    model = put(entry)
    directory = put(b"".join(struct.pack("<QHHI", at, 128, 128, i)
                             for i, at in enumerate((palette, high, rgba))))
    override = put(struct.pack("<QII", model, len(entry), 0))
    probe = put(bytes(16))
    tex2d = put(struct.pack("<QQHHIII", pixels, 0, 64, 32, 0, 0, 0))
    patch = put(bytes(8))
    hd = put(struct.pack("<II", 0, len(entry)))
    c.PACK.pack_into(raw, 0, b"MPTX", 4, 17 + jp, 3, 1, directory, override, hd, 8, 0,
                     len(entry), len(raw), probe, tex2d, 1, 0, patch, patch, patch, 0, 0)
    return raw


def fixtures(raw, out):
    rng = random.Random(1)
    block = rng.randbytes(65536)
    for folder in (raw, raw / "undub"):
        folder.mkdir(parents=True, exist_ok=True)
        data = block + b"ABCD" * 16384 + bytes(c.CHUNK) + block + rng.randbytes(65536 * 8)
        (folder / "IMG_BD.BIN").write_bytes(data)
        hd = folder / "IMG_HD.BIN"
        hd.write_bytes(struct.pack("<IIII", 0, 4 * c.CHUNK, 131, 300))
        c.compact_file(folder / "IMG_BD.BIN", out / folder.relative_to(raw) / "IMG_BD.BIN", hd=hd)
    for name in (c.EU, c.JP):
        (raw / name).write_bytes(pack(name == c.JP))
        c.compact_file(raw / name, out / name, base=raw / c.EU if name == c.JP else None)

    def records(blob, prefix):
        count = c.HEADER.unpack_from(blob, prefix)[4]
        start = prefix + c.HEADER.size
        return list(c.RECORD.iter_unpack(blob[start:start + count * c.RECORD.size]))

    archive = (out / "IMG_BD.BIN").read_bytes()
    chunks = records(archive, 0)
    assert [r[1] for r in chunks[:4]] == [c.RAW, c.ZSTD, c.ZERO, c.RAW]
    assert chunks[0][2:] == chunks[3][2:]
    base = (out / c.EU).read_bytes()
    assert [r[1] for r in records(base, 128)[:3]] == [c.P8, c.ZSTD, c.RAW]
    overlay = (out / c.JP).read_bytes()
    assert {c.BASE, c.XOR} <= {r[1] for r in records(overlay, 128)}
    wrong = pack(False)
    wrong[8] ^= 1
    (out / "wrong-base").write_bytes(wrong)
    reject = out / "reject"
    reject.mkdir()
    invalid = out / "invalid-index"
    invalid.mkdir()
    (reject / "truncated").write_bytes(archive[:-1])
    (reject / "short").write_bytes(archive[:8])
    (reject / "truncated.tex").write_bytes(base[:-1])
    (reject / "missing-base.tex").write_bytes(overlay)
    for prefix, blob, suffix in ((0, archive, ""), (128, base, ".tex")):
        for i in (0, 8, 12, 16, 20, 24, 28, 44, 48):
            bad = bytearray(blob)
            bad[prefix+i] ^= 1
            ((invalid if i >= 48 else reject) / f"crc{i}{suffix}").write_bytes(bad)
        # Recompute checksums to exercise structural checks separately.
        for i in (8, 12, 16, 20, 24, 48, 52, 56, 60, 64, 72):
            bad = bytearray(blob)
            struct.pack_into("<I", bad, prefix+i, 0xffffffff)
            end = prefix + 48 + len(records(blob, prefix)) * 24
            struct.pack_into("<I", bad, prefix+28, crc32(bad[prefix+48:end]))
            struct.pack_into("<I", bad, prefix+44, crc32(bad[:prefix+44]))
            ((invalid if i >= 48 else reject) / f"bounds{i}{suffix}").write_bytes(bad)
    broken = out / "broken"
    broken.mkdir()
    for name, blob, pos in (("raw", archive, chunks[0][2]), ("zstd", archive, chunks[1][2]),
                             ("p8.tex", base, records(base, 128)[0][2])):
        bad = bytearray(blob)
        bad[pos] ^= 1
        (broken / name).write_bytes(bad)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--prepared", nargs=2, type=Path, metavar=("ORIGINAL", "COMPACT"))
    args = parser.parse_args()
    with tempfile.TemporaryDirectory() as folder:
        tmp = Path(folder)
        for header in ("psp2/io/fcntl.h", "psp2/io/stat.h"):
            undub.write(tmp / header, "#pragma once\n")
        binary = tmp / "compact"
        subprocess.run([os.environ.get("CXX", "c++"), "-std=c++20", "-g", "-O1", "-Wall",
                        "-Wextra", "-Werror", "-fno-omit-frame-pointer", "-fsanitize=address,undefined",
                        "-fno-sanitize-recover=all", "-I", tmp, "-I", undub.SRC,
                        undub.TOOLS / "test_vita_compact.cpp", undub.SRC / "mikupan/io/mikupan_compact.cpp",
                        "-Wl,--wrap=SDL_IOFromFile", *undub.sdl_flags(), "-lzstd", "-lz", "-pthread",
                        "-o", binary], check=True)
        raw, out = tmp / "raw", tmp / "out"
        fixtures(raw, out)
        result = subprocess.run([binary, raw, out, "--fixture"], check=True, stderr=subprocess.PIPE, text=True)
        for marker in ("crc48: compact index: CRC mismatch", "crc48.tex: compact index: CRC mismatch",
                       "IMG_BD.BIN: compact index: short read",
                       "raw: chunk 0 codec 1: CRC mismatch", "zstd: chunk 1 codec 2:", "p8.tex: chunk 0 codec 3:"):
            assert result.stderr.count(marker) == 1, result.stderr
        print("PASS compact codecs, malformed inputs, independent readers and Vita reopen", flush=True)
        undub.movie_table(tmp)
        os.environ.setdefault("MIKUPAN_SANITIZE", "address,undefined")
        test = undub.compile_test(tmp, compact=True)
        mixed_archives(tmp, test)
        if args.prepared:
            raw, out = (path.resolve() for path in args.prepared)
            probes(tmp, test, raw, out)
            subprocess.run([binary, raw, out], check=True)


if __name__ == "__main__":
    main()
