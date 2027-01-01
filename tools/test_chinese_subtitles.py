#!/usr/bin/env python3
"""Exercise EU and Chinese timed captions with real engine sources under ASan/UBSan."""

import argparse
import hashlib
import os
from pathlib import Path
import shlex
import subprocess
import tempfile
import unittest

import gen_chinese_subtitles as gen

ROOT = gen.ROOT
SRC = ROOT / "src"


class GeneratorTests(unittest.TestCase):
    def test_fixture(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            (root / "subtitles_test.h").write_text(".mesno = 1,\n.mesno = -1,", encoding="utf-8")
            subs, glyphs = root / "subs.tsv", root / "glyphs.tsv"
            glyphs.write_text("# test\n门\t61\n上\t5e\n移\tf2fe\n动\tf032\n", encoding="utf-8")

            def generate(text):
                subs.write_text(text, encoding="utf-8")
                return gen.generate(subs, glyphs, root)

            data = generate("1\ttest\t门上\\n移动\n2\ttest\t\n")
            self.assertIn("0x61, 0x5e, 0xfe, 0xf2, 0xfe, 0xf0, 0x32, 0xff", data)
            self.assertIn("// 2 []\n    0xff,", data)
            for text, error in [("1\ttest\t不", "unknown character"),
                                ("1\ttest\t门\n1\ttest\t上", "duplicate ID"),
                                ("2\ttest\t门", "missing IDs"),
                                ("1\ttest\t" + "门" * 36, "648 px"),
                                ("1\ttest\t门\\n门\\n门", "too many lines")]:
                with self.subTest(error=error), self.assertRaisesRegex(ValueError, error):
                    generate(text)


def run(work, base, pack):
    (work / "data").symlink_to(gen.TIMELINES, target_is_directory=True)
    flags = [os.getenv("CXX", "c++"), "-std=gnu++20", "-g", "-O1", "-fpermissive",
             "-fms-extensions", "-Wno-write-strings", "-Wno-narrowing", "-DBUILD_EU_VERSION=1",
             "-ffunction-sections", "-fdata-sections", "-Wl,--gc-sections",
             "-fsanitize=address,undefined", "-fno-sanitize-recover=all", "-fno-omit-frame-pointer",
             "-I", str(work), "-I", str(ROOT / "sdk"), "-I", str(SRC)]
    flags += shlex.split(subprocess.check_output(["pkg-config", "--cflags", "sdl3"], text=True))
    pack_cpp = SRC / "mikupan/mikupan_japanese_text.cpp"
    if pack:
        flags.append("-DREAL_PACK")
        subprocess.run(["python3", str(ROOT / "tools/gen_chinese_subtitles.py"),
                        "--pack", str(pack), "--check"], check=True)
    else:
        # Keep the loader, width table and active/font-failure transitions real.
        # Pin the host-only copy to a synthetic pack with narrow Latin advances.
        pack = work / "fixture.bin"
        data = b"PZCNTX01" + bytes([12] * 84) + bytes(642943 - 92)
        pack.write_bytes(data)
        source = pack_cpp.read_text(encoding="utf-8")
        pack_cpp = work / pack_cpp.name
        pack_cpp.write_text(source.replace(gen.PACK_SHA256, hashlib.sha256(data).hexdigest()),
                            encoding="utf-8")
        flags.extend(["-I", str(SRC / "mikupan")])

    def build(graph):
        binary = work / "captions"
        cmd = flags + ["-I", str(SRC / "graphics/graph2d"),
                       str(ROOT / "tools/test_chinese_subtitles.cpp"),
                       str(graph / "message.cpp"),
                       str(pack_cpp), str(SRC / "mikupan/rendering/mikupan_font_identity.cpp"),
                       str(SRC / "mikupan/bake/mikupan_tim2.cpp"), "-o", str(binary)]
        subprocess.run(cmd, check=True)
        return binary

    current = build(SRC / "graphics/graph2d")
    trace = subprocess.check_output([current, pack])
    if base:
        graph = work / "graphics/graph2d"
        graph.mkdir(parents=True)
        for name in ("message.cpp", "subtitles.cpp"):
            (graph / name).write_bytes(subprocess.check_output(
                ["git", "show", f"{base}:src/graphics/graph2d/{name}"], cwd=ROOT))
        reference = subprocess.check_output([build(graph)])
        if trace != reference:
            raise AssertionError(f"EU subtitle draw calls differ from {base}")
        print(f"EU draws and font bindings match {base} ({len(trace.splitlines())} calls)")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--base", help="compare EU draws against this Git revision")
    parser.add_argument("--pack", type=Path, default=os.getenv("ZERO_CN_PACK") or None)
    args = parser.parse_args()
    if not unittest.main(argv=[__file__], exit=False).result.wasSuccessful():
        raise SystemExit(1)
    with tempfile.TemporaryDirectory() as tmp:
        run(Path(tmp), args.base, args.pack)
    print("Simplified Chinese timed subtitles passed")
