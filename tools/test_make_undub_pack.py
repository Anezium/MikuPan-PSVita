#!/usr/bin/env python3
"""Offline tests for the standalone and portable undub tool. No disc data needed."""
# SPDX-License-Identifier: AGPL-3.0-only
import contextlib
import importlib.util
import io
import os
from pathlib import Path
import shutil
import struct
import subprocess
import sys
import tempfile
import unittest
from unittest.mock import patch

sys.dont_write_bytecode = True
if __package__:
    from . import make_undub_pack as repo
else:
    import make_undub_pack as repo


HD, BD = "IMG_HD.BIN", "IMG_BD.BIN"
BLOCK = repo.SECTOR
JP_TABLE = """#define MIKUPAN_UNDUB_JP_FILE_COUNT 5
static const MikuPan_UndubFile mikupan_undub_files[] = {
    {VOICE_STR, 3, MIKUPAN_UNDUB_VOICE},
    {SOUND_BD, 1, MIKUPAN_UNDUB_SOUND_BANK},
    {MODEL_MDL, 4, MIKUPAN_UNDUB_MODEL},
};
"""
NAMES = """#ifdef BUILD_EU_VERSION
char *file_name[] = {"message.bin", "dir/model.mdl", "sound.bd", "voice.str"};
#else
char *file_name[] = {"voice.str", "sound.bd", "model.mdl"};
#endif
"""


def index(*entries):
    return b"".join(struct.pack("<II", *entry) for entry in entries)


# The Japanese index deliberately reads sectors out of order. One entry spans
# two sectors and the source has nonzero padding which must not be copied.
JP_HD = index((0, 0), (2, 4), (0, 0), (0, BLOCK + 1), (3, 5))
JP_BD = (b"V" * (BLOCK + 1)).ljust(2 * BLOCK, b"*") + b"bank".ljust(BLOCK, b"*") + b"model".ljust(BLOCK, b"*")
SLIM_HD = index((0, 0), (0, 4), (0, 0), (1, BLOCK + 1), (3, 5))
SLIM_BD = b"bank".ljust(BLOCK, b"\0") + (b"V" * (BLOCK + 1)).ljust(2 * BLOCK, b"\0") + b"model".ljust(BLOCK, b"\0")
EU_HD = index((0, 7), (0, 0), (0, 0), (0, 0))
EU_BD = b"message".ljust(BLOCK, b"\0")


def record(name, sector, length, flags=0):
    name = name.encode("ascii")
    raw = bytearray(33 + len(name) + (len(name) % 2 == 0))
    raw[0] = len(raw)
    struct.pack_into("<I", raw, 2, sector)
    struct.pack_into("<I", raw, 10, length)
    raw[25] = flags
    raw[32] = len(name)
    raw[33:33 + len(name)] = name
    return raw


def iso(path, hd=JP_HD, bd=JP_BD, movie="Scn0010.pss;1", extra=b"", movie_flags=0):
    raw = bytearray(26 * BLOCK)

    def put(sector, data):
        raw[sector * BLOCK:sector * BLOCK + len(data)] = data

    put(16, b"\x00CD001\x01")  # Optional boot record before the primary descriptor.
    pvd = bytearray(BLOCK)
    pvd[:7] = b"\x01CD001\x01"
    struct.pack_into("<H", pvd, 128, BLOCK)
    pvd[156:190] = record("\x00", 18, BLOCK, 2)
    put(17, pvd)
    put(18, record("img_hd.bin;1", 20, len(hd)) + record("IMG_BD.BIN;1", 21, len(bd))
        + record("MOVIE", 19, BLOCK, 2) + extra)
    put(19, record(movie, 25, 4, movie_flags) + record("DUMMY.PSS;1", 25, 4))
    put(20, hd)
    put(21, bd)
    put(25, b"film")
    path.write_bytes(raw)


def fake_pack(hd, bd_size):
    data = bytearray(128) + hd
    struct.pack_into("<4sI", data, 0, b"MPTX", 4)
    struct.pack_into("<I", data, 0x14, len(hd) // 8)
    struct.pack_into("<QI4xQQ", data, 0x28, 128, len(hd), bd_size, len(data))
    return data


def files(root):
    return {p.relative_to(root).as_posix(): p.read_bytes() for p in root.rglob("*") if p.is_file()}


class UndubTests(unittest.TestCase):
    def setUp(self):
        temp = tempfile.TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        self.root = Path(temp.name).resolve() / "Extrait été 日本"
        self.kit = self.root / "VitaDataKit"
        src = self.kit / "source/src"
        for header, text in (("mikupan/io/mikupan_undub_data.h", JP_TABLE),
                             ("os/eeiop/cdvd/fnameee.h", NAMES)):
            path = src / header
            path.parent.mkdir(parents=True)
            path.write_text(text, encoding="ascii")
        self.script = self.kit / "make_undub_pack.py"
        shutil.copyfile(repo.__file__, self.script)
        spec = importlib.util.spec_from_file_location("portable_undub", self.script)
        self.tool = importlib.util.module_from_spec(spec)
        spec.loader.exec_module(self.tool)
        # Exercise the actual merge and padding without requiring a 2 GiB file
        # on Windows, where seeking forward need not create a sparse file.
        self.tool.JP_SECTOR_BASE = 8
        self.tool.JP_OFFSET = 8 * BLOCK
        self.jp = self.root / "Disque japonais"
        (self.jp / "Movie").mkdir(parents=True)
        (self.jp / "movie2").mkdir()
        (self.jp / "Img_HD.Bin;1").write_bytes(JP_HD)
        (self.jp / BD).write_bytes(JP_BD)
        (self.jp / "Movie/Scn0010.pss;1").write_bytes(b"film")
        (self.jp / "Movie/DUMMY.PSS").write_bytes(b"padding")
        (self.jp / "movie2/SCN3010.PSS").write_bytes(b"scene")
        self.eu = self.root / "Jeu européen"
        self.eu.mkdir()
        (self.eu / HD).write_bytes(EU_HD)
        (self.eu / BD).write_bytes(EU_BD)
        self.output = self.eu / "undub"
        self.pack = self.eu / "IMG_TEX_EU_UNDUB.BIN"
        self.image = self.root / "Japon.iso"

    def invoke(self, *args):
        with contextlib.redirect_stdout(io.StringIO()):
            self.tool.main(list(map(str, args)))

    def prepare(self, *extra):
        self.invoke(self.jp, self.output, "--bake", self.eu, "--sgdstitch", sys.executable,
                    "--pack-out", self.eu, *extra)

    def baker(self, command, *, cwd, check):
        self.assertTrue(check)
        self.assertEqual(Path(command[0]), Path(sys.executable).resolve())
        self.assertEqual(command[1:5], ["bake", HD, BD, "--names"])
        self.assertEqual(command[6], "--out")
        self.assertIn(" ", str(cwd))
        self.assertFalse(str(cwd).isascii())
        for arg in command[1:]:
            self.assertTrue(arg.isascii() and " " not in arg and not Path(arg).is_absolute())
        self.assertEqual((cwd / command[5]).read_text(encoding="ascii"), NAMES)
        hd = (cwd / HD).read_bytes()
        bd = (cwd / BD).read_bytes()
        self.assertEqual(bd, EU_BD.ljust(8 * BLOCK, b"\0") + SLIM_BD)
        self.assertEqual(hd, index((0, 7), (11, 5), (8, 4), (9, BLOCK + 1)))
        out = cwd / command[7]
        out.mkdir(exist_ok=True)
        (out / "IMG_TEX.BIN").write_bytes(fake_pack(hd, len(bd)))

    def test_repository_tables(self):
        count, entries = repo.load_undub_table(repo.DATA_HEADER)
        self.assertEqual(count, 1850)
        self.assertEqual(len(entries), 157)
        self.assertEqual(repo.JP_OFFSET, 2 ** 31)
        names = repo.load_eu_names(repo.NAMES_HEADER)
        self.assertEqual(len(names), 2169)
        pairs = repo.resolve_undub_pairs(entries, names)
        self.assertEqual(len(pairs), len(entries))
        self.assertEqual(len({n for n, _ in pairs}), len(entries))

    def test_portable_eu_bake_and_movies(self):
        before = files(self.root)
        with patch.object(self.tool.subprocess, "run", side_effect=self.baker) as run:
            self.prepare()
        run.assert_called_once()
        self.assertEqual(files(self.output), {HD: SLIM_HD, BD: SLIM_BD, "MOVIE/SCN0010.PSS": b"film",
                                              "MOVIE2/SCN3010.PSS": b"scene"})
        self.assertTrue(self.pack.is_file())
        self.assertEqual({p.name for p in self.eu.iterdir()}, {HD, BD, "undub", self.pack.name})
        for path, data in before.items():
            self.assertEqual((self.root / path).read_bytes(), data)

    def test_standalone_cli_ascii_redirect_and_no_movies(self):
        self.output.mkdir()
        result = subprocess.run([sys.executable, "-B", str(self.script), str(self.jp / BD),
                                 str(self.output), "--no-movies"], cwd=self.root, capture_output=True,
                                env=dict(os.environ, PYTHONIOENCODING="ascii:strict"))
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertEqual(files(self.output), {HD: SLIM_HD, BD: SLIM_BD})

    def test_wrong_disc_rejected_before_bake(self):
        (self.eu / HD).write_bytes(EU_HD[:24])
        with self.assertRaisesRegex(SystemExit, "Project Zero EU only"):
            self.prepare()
        self.assertFalse(self.output.exists())
        self.assertFalse(self.pack.exists())

    def test_iso_and_keep_merged(self):
        iso(self.image)
        eu = self.root / "EU.iso"
        iso(eu, EU_HD, EU_BD)
        before = files(self.root)
        with patch.object(self.tool.subprocess, "run", side_effect=self.baker):
            self.invoke(self.image, self.output, "--bake", eu, "--sgdstitch", sys.executable,
                        "--keep-merged")
        self.assertEqual(files(self.output), {HD: SLIM_HD, BD: SLIM_BD, "MOVIE/SCN0010.PSS": b"film"})
        self.assertTrue(self.pack.is_file())
        merged, = self.eu.glob("undub-merged-*")
        self.assertEqual({p.name for p in merged.iterdir()}, {HD, BD})
        for name in (self.image, eu):
            self.assertEqual(name.read_bytes(), before[name.name])

    def test_invalid_isos(self):
        for extra, message in ((record("IMG_HD.BIN", 20, len(JP_HD)), "Duplicate"),
                               (b"\x02x", "directory record")):
            iso(self.image, extra=extra)
            with self.assertRaisesRegex(SystemExit, message):
                self.invoke(self.image, self.output)
        iso(self.image, movie_flags=128)
        with self.assertRaisesRegex(SystemExit, "Unsupported ISO"):
            self.invoke(self.image, self.output)
        iso(self.image)
        self.image.write_bytes(self.image.read_bytes()[:24 * BLOCK])
        with self.assertRaisesRegex(SystemExit, "Truncated ISO"):
            self.invoke(self.image, self.output)
        self.assertFalse(self.output.exists())

    def test_hostile_movie_names(self):
        for filename in ("../escape.pss", "..\\escape.pss", "/escape.pss", "C:escape.pss", "NUL.PSS"):
            with self.subTest(filename=filename):
                iso(self.image, movie=filename)
                with self.assertRaisesRegex(SystemExit, "Unsafe movie"):
                    self.invoke(self.image, self.output)
                self.assertEqual({p.name for p in self.eu.iterdir()}, {HD, BD})
        self.invoke(self.image, self.output, "--no-movies")
        self.assertEqual(files(self.output), {HD: SLIM_HD, BD: SLIM_BD})

    def test_archive_rejections_leave_no_output(self):
        for name, data, message in (("Img_HD.Bin;1", EU_HD, "not Zero"),
                                    ("Img_HD.Bin;1", JP_HD[:-8] + index((4, 1)), "Entry 4"),
                                    (BD, JP_BD[:-1], "incomplete")):
            with self.subTest(name=name):
                path = self.jp / name
                original = path.read_bytes()
                path.write_bytes(data)
                with self.assertRaisesRegex(SystemExit, message):
                    self.invoke(self.jp, self.output)
                self.assertFalse(self.output.exists())
                path.write_bytes(original)
        (self.eu / HD).write_bytes(index((10, 4)) + EU_HD[8:])
        with self.assertRaisesRegex(SystemExit, "beyond the local"):
            self.prepare()
        self.assertFalse(self.output.exists())

    def test_originals_and_checkout_protected(self):
        (self.root / ".git").touch()
        with self.assertRaisesRegex(SystemExit, "Git checkout"):
            self.invoke(self.jp, self.output)
        (self.root / ".git").unlink()
        before = files(self.root)
        for target in (self.jp, self.jp / "nested", self.eu):
            with self.assertRaises(SystemExit):
                self.invoke(self.jp, target)
        with self.assertRaisesRegex(SystemExit, "Japanese source"):
            self.invoke(self.jp, self.output, "--bake", self.eu, "--pack-out", self.jp)
        self.assertEqual(files(self.root), before)
        self.pack.write_bytes(b"existing")
        with self.assertRaisesRegex(SystemExit, "overwrite"):
            self.prepare()
        self.assertEqual(self.pack.read_bytes(), b"existing")
        self.assertFalse(self.output.exists())

    def test_symlink_and_duplicate_protection(self):
        (self.jp / "IMG_HD.BIN").write_bytes(JP_HD)
        with self.assertRaisesRegex(SystemExit, "Multiple files"):
            self.invoke(self.jp, self.output)
        (self.jp / "IMG_HD.BIN").unlink()
        try:
            self.output.symlink_to(self.jp, target_is_directory=True)
        except OSError as error:
            self.skipTest(f"Symbolic links unavailable: {error}")
        before = files(self.jp)
        with self.assertRaisesRegex(SystemExit, "symbolic link"):
            self.invoke(self.jp, self.output)
        self.assertEqual(files(self.jp), before)
        self.output.unlink()
        (self.jp / "Movie/link.pss").symlink_to(self.eu / HD)
        with self.assertRaisesRegex(SystemExit, "regular movie"):
            self.invoke(self.jp, self.output)
        self.assertFalse(self.output.exists())

    def test_failed_or_invalid_bake_discards_staging(self):
        def malformed(*args, **kwargs):
            self.baker(*args, **kwargs)
            path = kwargs["cwd"] / args[0][7] / "IMG_TEX.BIN"
            path.write_bytes(path.read_bytes()[:-1] + b"x")

        before = files(self.root)
        for failure, message in ((subprocess.CalledProcessError(2, ["bake"]), "exit code 2"),
                                 (malformed, "does not match the merged")):
            with patch.object(self.tool.subprocess, "run", side_effect=failure):
                with self.assertRaisesRegex(SystemExit, message):
                    self.prepare("--no-movies")
            self.assertEqual(files(self.root), before)
            self.assertEqual({p.name for p in self.eu.iterdir()}, {HD, BD})


if __name__ == "__main__":
    unittest.main()
