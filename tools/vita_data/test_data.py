#!/usr/bin/env python3
"""Offline synthetic regression tests. No game files or compiler required."""
# SPDX-License-Identifier: AGPL-3.0-only
from pathlib import Path
import contextlib
import hashlib
import importlib.util
import io
import struct
import subprocess
import sys
import tempfile
import unittest
import zipfile
from unittest.mock import patch

sys.dont_write_bytecode = True
import check_data as c
import compact
import compact_zstd
import pack_data
import prepare_data as p


def disc():
    count, msg = 2169, 40
    hd, bd = bytearray(count * 8), bytearray(6144)
    struct.pack_into("<II", hd, msg * 8, 0, 384)
    struct.pack_into("<II", hd, 8, 1, 100)
    struct.pack_into("<II", hd, 16, 2, 5)
    struct.pack_into("<50I", bd, 0, 200, 384, 202, *([200] * 47))
    bd[2048:2048+100] = bytes(range(100))
    bd[4096:4101] = b"abcde"
    return hd, bd


def bake(hd, bd):
    count = len(hd) // 8
    raw = bytearray(128)

    def allocate(data):
        at = len(raw)
        raw.extend(data)
        return at

    hd_at = allocate(hd)
    pixels = allocate(b"\x33" * 100)
    textures = allocate(struct.pack("<QHHI", pixels, 1, 1, 0) * 2)
    entries = allocate(b"\0" * (count * 16))
    struct.pack_into("<QII", raw, entries + 16, pixels, 100, 0)
    struct.pack_into("<QII", raw, entries + 32, pixels, 5, 0)
    probes = allocate(b"\0" * (count * 16))
    raw[probes+16:probes+32] = bd[2048+48:2048+64]
    raw[probes+32:probes+37] = bd[4096:4101]
    sprites = allocate(struct.pack("<QQHHIII", pixels, 0, 1, 1, 0, 1, 0))
    derived = allocate(struct.pack("<QIIII", 0, 0, 0, 0, 0))
    patches = allocate(struct.pack("<II16s16s", 84, 0, b"", b""))
    ranges = allocate(b"\0" * (count * 8))
    struct.pack_into("<II", raw, ranges + 8, 0, 1)
    struct.pack_into("<4sIQIIQQQIIQQQQIIQQQII", raw, 0, b"MPTX", 4, 7, 2, count, textures,
                     entries, hd_at, len(hd), 0, len(bd), len(raw), probes, sprites, 1, 1,
                     derived, patches, ranges, 1, 0)
    return raw


def fake_bake(command, *, cwd, check):
    assert check and command[1:] == ["bake", "data/IMG_HD.BIN", "data/IMG_BD.BIN", "--names",
                                     "fnameee.h", "--out", "baked"]
    raw = bake((cwd / "data" / c.HD).read_bytes(), (cwd / "data" / c.BD).read_bytes())
    (cwd / "baked").mkdir()
    (cwd / "baked/IMG_TEX.BIN").write_bytes(raw)


def fake_japanese_bake(command, **kwargs):
    if "bake" in command:
        return fake_bake(command, **kwargs)
    assert kwargs["check"] and command[:3] == [sys.executable, "-B", str(c.UNDUB_TOOL)]
    root = Path(command[command.index("--bake") + 1])
    assert Path(command[command.index("--pack-out") + 1]) == root
    jp = Path(command[4])
    assert jp == root / "undub"
    jp.mkdir()
    spec = importlib.util.spec_from_file_location("make_undub_pack", c.UNDUB_TOOL)
    u = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(u)
    count, entries = u.load_undub_table(u.DATA_HEADER)
    pairs = u.resolve_undub_pairs(entries, u.load_eu_names(u.NAMES_HEADER))
    hd = bytearray((root / c.HD).read_bytes())
    jp_hd = bytearray(count * 8)
    block = b"Japanese sample!"
    for local, remote in pairs:
        c.INDEX.pack_into(jp_hd, remote * 8, 0, len(block))
        c.INDEX.pack_into(hd, local * 8, u.JP_SECTOR_BASE, len(block))
    (jp / c.HD).write_bytes(jp_hd)
    (jp / c.BD).write_bytes(block.ljust(2048, b"\0"))
    for name in c.movie_paths(japanese=True):
        path = jp / name
        path.parent.mkdir(exist_ok=True)
        path.write_bytes(b"movie")
    pack = bake(hd, (root / c.BD).read_bytes())
    header = c.HEADER.unpack_from(pack)
    local = pairs[0][0]
    c.OVERRIDE.pack_into(pack, header[6] + 16 * local, 128, len(block), 0)
    struct.pack_into("<16s", pack, header[12] + 16 * local, block)
    struct.pack_into("<Q", pack, 56, u.JP_OFFSET + 2048)
    (root / c.EU_UNDUB).write_bytes(pack)


def fixture(root, *, pack=True, movies=False):
    root.mkdir(exist_ok=True)
    hd, bd = disc()
    (root / c.HD).write_bytes(hd)
    (root / c.BD).write_bytes(bd)
    if pack:
        (root / c.EU_PACK).write_bytes(bake(hd, bd))
    if movies:
        for movie in c.movie_paths():
            (root / movie).parent.mkdir(exist_ok=True)
            (root / movie).write_bytes(b"fixture")


def synthetic_iso(path, *, duplicate=False, index_size=None):
    def record(name, offset, length, flags=0):
        name = name.encode("ascii")
        raw = bytearray(33 + len(name) + (len(name) % 2 == 0))
        raw[0] = len(raw)
        struct.pack_into("<I", raw, 2, offset)
        struct.pack_into("<I", raw, 10, length)
        raw[25] = flags
        raw[32] = len(name)
        raw[33:33+len(name)] = name
        return raw

    image = bytearray(34 * 2048)
    def write(sector, data):
        image[sector*2048:sector*2048+len(data)] = data

    pvd = bytearray(2048)
    pvd[:7] = b"\1CD001\1"
    struct.pack_into("<H", pvd, 128, 2048)
    pvd[156:190] = record("\x00", 18, 2048, 2)
    write(16, pvd)
    hd, bd = disc()
    hd = hd[:index_size]
    pair = record("img_hd.bin;1", 19, len(hd)) + record("IMG_BD.BIN;1", 28, len(bd))
    root = pair + record("MOVIE", 31, 2048, 2) + record("../BAD", 32, 1)
    write(18, root + (pair if duplicate else b""))
    write(19, hd)
    write(28, bd)
    write(31, record("SCN0010.PSS;1", 32, 7))
    write(32, b"testing")
    path.write_bytes(image)


def snapshot(root):
    return {f.relative_to(root).as_posix(): hashlib.sha256(f.read_bytes()).digest()
            for f in root.rglob("*") if f.is_file()}


class KitTests(unittest.TestCase):
    def setUp(self):
        temp = tempfile.TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        self.root = Path(temp.name)
        self.src = self.root / "source"
        self.dest = self.root / "output"
        self.iso = self.root / "fixture.iso"
        self.pack = self.src / "IMG_TEX_EU.BIN"
        fixture(self.src)

    def prepare(self, src, **kwargs):
        with contextlib.redirect_stdout(io.StringIO()):
            return p.prepare(src, self.dest, baker=Path(__file__), **kwargs)

    def test_missing_zstd_fails_before_source_access(self):
        for backend in ("compressor", "decompressor"):
            for module, call in ((compact, compact.build), (compact_zstd, p.prepare)):
                with patch.object(module, "compressor"), patch.object(module, backend,
                        side_effect=RuntimeError("install zstd")), self.assertRaisesRegex(RuntimeError, "install zstd"):
                    call(self.iso, self.dest, **({"compact": True} if module is compact_zstd else {}))
                self.assertFalse(self.dest.exists())

    def test_incompatible_libzstd_falls_back_to_cli(self):
        for backend in (compact_zstd.compressor, compact_zstd.decompressor):
            for error in (OSError("cannot load"), None):
                with self.subTest(backend=backend.__name__, error=error), \
                        patch.dict(sys.modules, {"compression": None, "zstandard": None}), \
                        patch("ctypes.util.find_library", return_value="libzstd"), \
                        patch("ctypes.CDLL", side_effect=error, return_value=object()), \
                        patch("shutil.which", return_value="zstd") as which:
                    self.assertTrue(callable(backend()))
                    which.assert_called_once_with("zstd")

    def test_extra_files_notice(self):
        for name in ("saves", "config", "xbox_costumes", "BASLUS-123", "MOVIE"):
            (self.src / name).mkdir()
        for name in ("mikupan.ini", "album.png", "MOVIE/extra.png", "MOVIE/expected.PSS"):
            (self.src / name).touch()
        with contextlib.redirect_stdout(io.StringIO()) as notice:
            compact.warn_extras(self.src, [c.HD, c.BD, c.EU_PACK, "MOVIE/expected.PSS"])
        self.assertEqual(notice.getvalue().splitlines()[1:], [
            "  BASLUS-123/", "  MOVIE/extra.png", "  album.png", "  config/", "  mikupan.ini",
            "  saves/", "  xbox_costumes/"])

    def test_compact_kit(self):
        try:
            compact_zstd.compressor()
            compact_zstd.decompressor()
        except RuntimeError as error:
            self.skipTest(str(error))
        fixture(self.src, movies=True)
        before = snapshot(self.src)

        def separate_bake(command, *, cwd, check):
            fake_bake(command, cwd=cwd, check=check)
            # Give each differently sized synthetic extent its own storage.
            path = cwd / "baked/IMG_TEX.BIN"
            data = bytearray(path.read_bytes())
            h = c.HEADER.unpack_from(data)
            for at, n in [(h[6]+16, 100), (h[6]+32, 5), (h[13], 4)]:
                struct.pack_into("<Q", data, at, len(data))
                data.extend(bytes(n))
            struct.pack_into("<Q", data, 64, len(data))
            path.write_bytes(data)

        with patch.object(p.subprocess, "run", side_effect=separate_bake):
            self.prepare(self.src, compact=True)
            result, warnings = c.check_folder(self.dest, require_movies=True)
            self.assertFalse(warnings)
            self.assertIn("45/45", result[-1])
            archive = self.root / "Data-EU.zip"
            self.assertEqual(pack_data.pack(self.dest, archive)[0], 4)
            with zipfile.ZipFile(archive) as z:
                self.assertIn("data/MikuPan/MOVIES.MPV", z.namelist())
            original = self.dest
            self.dest = self.root / "pal"
            self.prepare(self.src, compact=True, keep_pal=True)
            self.assertIn("90/90", c.check_folder(self.dest, require_movies=True)[0][-1])
            self.assertEqual(snapshot(self.src), before)
            for name in (c.BD, c.EU_PACK, "MOVIES.MPV"):
                path = original / name
                if sys.platform != "win32":
                    self.assertEqual(path.stat().st_mode & 0o777, 0o644)
                good = path.read_bytes()
                path.write_bytes(good[:-1] + bytes([good[-1] ^ 1]))
                with self.assertRaises(ValueError):
                    c.check_folder(original)
                path.write_bytes(good)

    def test_eu_read_only(self):
        fixture(self.src, movies=True)
        before = snapshot(self.src)
        result, warnings = c.check_folder(self.src, require_movies=True)
        self.assertIn("EU / SLES-50821 / PZEROEU01", result[0])
        self.assertIn("2 BD probes", result[1])
        self.assertEqual(warnings, [])
        self.assertEqual(snapshot(self.src), before)
        self.assertEqual(len(before), 3 + 90)

    def test_reject_us_disc_before_baking(self):
        # The unsupported disc has a 15,176-byte index.
        (self.src / c.HD).write_bytes(bytes(15176))
        synthetic_iso(self.iso, index_size=15176)
        before = snapshot(self.root)
        with self.assertRaisesRegex(c.InvalidData, "Project Zero EU only"):
            c.check_folder(self.src, archives_only=True)
        with patch.object(p, "find_baker") as command:
            for source in (self.src, self.iso):
                with self.subTest(source=source), self.assertRaisesRegex(c.InvalidData, "Project Zero EU only"):
                    self.prepare(source, allow_missing=True)
            command.assert_not_called()
        self.assertEqual(snapshot(self.root), before)
        self.assertFalse(self.dest.exists())

    def test_reject_us_option(self):
        for script in (p, c):
            result = subprocess.run([sys.executable, "-B", script.__file__, self.src, "--region", "US"],
                                    capture_output=True, text=True)
            self.assertEqual(result.returncode, 2)
            self.assertIn("Project Zero EU only", result.stderr)

    def test_optional_japanese_text_is_checked_and_packed_without_voices(self):
        fixture(self.src, movies=True)
        path = self.src / c.JP_TEXT
        out = self.root / "text.zip"
        path.write_bytes(b"bad")
        with self.assertRaises(c.InvalidData):
            pack_data.pack(self.src, out)
        self.assertFalse(out.exists())
        payload = bytes(662118)
        path.write_bytes(payload)
        with self.assertRaises(c.InvalidData):
            c.check_folder(self.src)
        with patch.object(c, "JP_TEXT_SHA256", hashlib.sha256(payload).hexdigest()):
            pack_data.pack(self.src, out)
        with zipfile.ZipFile(out) as archive:
            self.assertEqual(archive.read("data/MikuPan/" + c.JP_TEXT), payload)
            self.assertEqual(len(archive.namelist()), 94)

    def test_text_only_recovery_zip(self):
        root = self.root / "text"
        root.mkdir()
        target = self.root / "Data-JP-Text.zip"
        for contents in (None, b"wrong", bytes(662118)):
            if contents is not None:
                (root / c.JP_TEXT).write_bytes(contents)
            with self.assertRaises(c.InvalidData):
                pack_data.pack(root, target, text_only=True)
            self.assertFalse(target.exists())
        (root / "mikupan.ini").write_bytes(b"private")
        with patch.object(c, "JP_TEXT_SHA256", hashlib.sha256(bytes(662118)).hexdigest()):
            self.assertEqual(pack_data.pack(root, target, text_only=True)[0], 1)
        with zipfile.ZipFile(target) as archive:
            self.assertEqual(archive.namelist(), ["data/MikuPan/" + c.JP_TEXT])
            self.assertEqual(archive.read(archive.namelist()[0]), bytes(662118))
        with self.assertRaises(c.InvalidData):
            pack_data.pack(root, self.root / "invalid.zip", combined=True, text_only=True)

    def test_full_japanese_disc_prepares_text_once(self):
        fixture(self.src, movies=True)
        self.iso.write_bytes(b"Japanese fixture")
        payload = bytes(662118)

        def fake_prepare(command, **kwargs):
            if command[:3] == [sys.executable, "-B", str(p.TEXT_TOOL)]:
                self.assertEqual(command[3:5], [str(self.iso), "--out"])
                (Path(command[-1]) / c.JP_TEXT).write_bytes(payload)
                return
            return fake_japanese_bake(command, **kwargs)

        with patch.object(c, "JP_TEXT_SHA256", hashlib.sha256(payload).hexdigest()):
            with patch.object(p.subprocess, "run", side_effect=fake_prepare):
                self.prepare(self.src, japanese=self.iso)
            self.assertEqual((self.dest / c.JP_TEXT).read_bytes(), payload)
            for flags, total in (({}, 94), ({"japanese_only": True}, 43), ({"combined": True}, 137)):
                path = self.root / f"{total}.zip"
                with patch.object(zipfile, "ZIP64_LIMIT", 8192):
                    self.assertEqual(pack_data.pack(self.dest, path, **flags)[0], total)
                with zipfile.ZipFile(path) as archive:
                    texts = [n for n in archive.namelist() if n.endswith(c.JP_TEXT)]
                    self.assertEqual(len(texts), 0 if total == 43 else 1)
                    if texts:
                        expected = c.JP_TEXT if total == 137 else "data/MikuPan/" + c.JP_TEXT
                        self.assertEqual(texts, [expected])
                        self.assertEqual(archive.read(expected), payload)

    def test_text_extraction_failure_keeps_output_unpublished(self):
        fixture(self.src, movies=True)
        self.iso.write_bytes(b"Japanese fixture")
        before = snapshot(self.root)
        with self.assertRaisesRegex(c.InvalidData, "requires --japanese"):
            self.prepare(self.src, voices_only=True)
        with patch.object(p.subprocess, "run") as run:
            with self.assertRaisesRegex(c.InvalidData, "produced no file"):
                self.prepare(self.src, japanese=self.iso)
            self.assertEqual(run.call_count, 1)
        self.assertEqual(snapshot(self.root), before)

    def test_zip_contains_only_install_files(self):
        fixture(self.src, movies=True)
        self.iso.write_bytes(b"Japanese fixture")
        with patch.object(p.subprocess, "run", side_effect=fake_japanese_bake):
            self.prepare(self.src, japanese=self.iso, voices_only=True)
        expected = snapshot(self.dest)
        for extra in ("mikupan.ini", "saves.dat", "MOVIE/EXTRA.PSS", "undub/private.ini",
                      "undub/MOVIE/debug.log", "album.png", "autotest.cfg"):
            (self.dest / extra).write_bytes(b"private")
        before = snapshot(self.dest)
        installed = {}
        limit = zipfile.ZIP64_LIMIT
        for addon, total in ((False, 93), (True, 43)):
            path = self.root / ("japonais.zip" if addon else "jeu été.zip")
            self.assertEqual(pack_data.pack(self.dest, path, addon), (total, path.stat().st_size))
            self.assertEqual(zipfile.ZIP64_LIMIT, limit)
            with zipfile.ZipFile(path) as archive:
                self.assertEqual(len(archive.namelist()), total)
                for entry in archive.infolist():
                    self.assertLess(entry.extract_version, 45)
                    self.assertTrue(entry.filename.startswith("data/MikuPan/"))
                    name = entry.filename.removeprefix("data/MikuPan/")
                    self.assertEqual(addon, name == c.EU_UNDUB or name.startswith("undub/"))
                    self.assertNotIn(name, installed)
                    installed[name] = hashlib.sha256(archive.read(entry)).digest()
        self.assertEqual(installed, expected)
        self.assertEqual(snapshot(self.dest), before)

        # Exercise ZIP64 offsets even with the tiny synthetic discs.
        path = self.root / "data.zip"
        with patch.object(zipfile, "ZIP64_LIMIT", 8192):
            self.assertEqual(pack_data.pack(self.dest, path, combined=True),
                             (136, path.stat().st_size))
            self.assertEqual(zipfile.ZIP64_LIMIT, 8192)
        self.assertEqual(zipfile.ZIP64_LIMIT, limit)
        with zipfile.ZipFile(path) as archive:
            self.assertEqual(len(archive.infolist()), 136)
            self.assertEqual(set(archive.namelist()), set(expected))
            self.assertTrue(any(i.extract_version == 45 for i in archive.infolist()))
            self.assertTrue(all(i.compress_type == zipfile.ZIP_DEFLATED for i in archive.infolist()))
            for name, digest in expected.items():
                self.assertEqual(hashlib.sha256(archive.read(name)).digest(), digest)
        self.assertEqual(snapshot(self.dest), before)

    def test_combined_needs_both_discs(self):
        fixture(self.src, movies=True)
        target = self.root / "data.zip"
        for addon in (False, True):
            with self.assertRaises(c.InvalidData):
                pack_data.pack(self.src, target, addon, combined=True)
            self.assertFalse(target.exists())

    def test_zip_failures_keep_existing_files(self):
        target = self.root / "data.zip"
        with self.assertRaises(c.InvalidData):
            pack_data.pack(self.src, target)
        self.assertFalse(target.exists())
        fixture(self.src, movies=True)
        with self.assertRaises(c.InvalidData):
            pack_data.pack(self.src, target, True)
        limit = zipfile.ZIP64_LIMIT
        with patch.object(pack_data.shutil, "copyfileobj", side_effect=OSError("disk full")):
            with self.assertRaisesRegex(OSError, "disk full"):
                pack_data.pack(self.src, target)
        with patch.object(zipfile.ZipFile, "testzip", return_value="broken"):
            with self.assertRaisesRegex(c.InvalidData, "ZIP verification failed for broken"):
                pack_data.pack(self.src, target)
        self.assertEqual(zipfile.ZIP64_LIMIT, limit)
        self.assertFalse(target.exists())
        target.write_bytes(b"keep")
        with self.assertRaises(FileExistsError):
            pack_data.pack(self.src, target)
        self.assertEqual(target.read_bytes(), b"keep")

    def test_zip_rejects_wrong_disc(self):
        target = self.root / "data.zip"
        (self.src / c.HD).write_bytes(bytes(15176))
        with self.assertRaisesRegex(c.InvalidData, "Project Zero EU only"):
            pack_data.pack(self.src, target)
        self.assertFalse(target.exists())

    def test_zip_rejects_foreign_files(self):
        target = self.root / "data.zip"
        fixture(self.src, movies=True)
        foreign = self.root / "save.dat"
        foreign.write_bytes(b"other data")
        movie = self.src / "MOVIE/SCN0010.PSS"
        movie.unlink()
        try:
            movie.symlink_to(foreign)
        except (OSError, NotImplementedError):
            self.skipTest("Symlinks not available on this host")
        with self.assertRaisesRegex(c.InvalidData, "regular"):
            pack_data.pack(self.src, target)
        self.assertFalse(target.exists())

    def test_japanese_pair_and_independent_probe(self):
        fixture(self.src, movies=True)
        self.iso.write_bytes(b"Japanese fixture")
        before = snapshot(self.src)
        with patch.object(p.subprocess, "run", side_effect=fake_japanese_bake):
            self.assertEqual(self.prepare(self.src, japanese=self.iso, voices_only=True), "EU")
        self.assertEqual(before, snapshot(self.src))
        self.assertEqual(self.iso.read_bytes(), b"Japanese fixture")
        result, warnings = c.check_folder(self.dest, japanese=True, require_movies=True)
        self.assertEqual(warnings, [])
        self.assertIn("157 Japanese mappings / 3 BD probes", result[-2])
        self.assertIn("40/40 Japanese", result[-1])
        (self.dest / "undub/MOVIE/SCN2050.PSS").unlink()
        with self.assertRaisesRegex(c.InvalidData, "Japanese movies"):
            c.check_folder(self.dest, japanese=True, require_movies=True)
        with (self.dest / "undub" / c.BD).open("r+b") as f:
            f.write(b"x")
        with self.assertRaisesRegex(c.InvalidData, "probe"):
            c.check_folder(self.dest, japanese=True)
        # A bad optional JP pack must not affect base-only validation.
        c.check_folder(self.dest, require_movies=True)
        (self.dest / c.EU_UNDUB).write_bytes((self.dest / "IMG_TEX_EU.BIN").read_bytes())
        with self.assertRaisesRegex(c.InvalidData, "different disc pair"):
            c.check_folder(self.dest, japanese=True)

    def test_japanese_error_leaves_no_partial_install(self):
        with self.assertRaisesRegex(c.InvalidData, "separate"):
            self.prepare(self.src, japanese=self.src)
        self.iso.write_bytes(b"Japanese fixture")
        before = snapshot(self.root)
        def fail_second(command, **kwargs):
            if "bake" in command:
                return fake_bake(command, **kwargs)
            raise subprocess.CalledProcessError(1, command)
        with patch.object(p.subprocess, "run", side_effect=fail_second):
            with self.assertRaises(subprocess.CalledProcessError):
                self.prepare(self.src, japanese=self.iso, allow_missing=True, voices_only=True)
        self.assertFalse(self.dest.exists())
        self.assertEqual(snapshot(self.root), before)

    def test_priority_and_config(self):
        game = self.src / "game"
        fixture(game)
        (self.src / c.HD).write_bytes(bytes(15176))
        with self.assertRaisesRegex(c.InvalidData, "Project Zero EU only"):
            c.check_folder(self.src)
        (self.src / c.HD).write_bytes(b"")
        (self.src / "mikupan.ini").write_text("[paths]\niso_path = old.iso\n[undub]\nenabled=1\n", encoding="utf-8")
        (self.src / "run_diag.flag").touch()
        self.pack.unlink()
        _, warnings = c.check_folder(self.src)
        self.assertEqual(len(warnings), 4)
        self.pack.touch()
        with self.assertRaisesRegex(c.InvalidData, "incomplete"):
            c.check_folder(self.src)

    def test_split_pair_and_independent_pack(self):
        game = self.src / "game"
        game.mkdir()
        (self.src / c.HD).rename(game / c.HD)
        with self.assertRaisesRegex(c.InvalidData, "same folder"):
            c.check_folder(self.src)
        (self.src / c.BD).rename(game / c.BD)
        c.check_folder(self.src)
        with self.assertRaisesRegex(c.InvalidData, "90 missing"):
            c.check_folder(self.src, require_movies=True)
        self.pack.unlink()
        with self.assertRaisesRegex(c.InvalidData, "Missing IMG_TEX_EU"):
            c.check_folder(self.src)
        c.check_folder(self.src, archives_only=True)

    def test_archive_rejections(self):
        for target, at, n in [(c.HD, 0, 9), (c.HD, 40*8+4, 3), (c.BD, 0, 196), (c.BD, 0, 202),
                              (c.BD, 0, 516), (c.BD, 4, 199), (c.BD, 8, 385)]:
            with self.subTest(target=target, at=at, value=n):
                fixture(self.src)
                with (self.src / target).open("r+b") as f:
                    f.seek(at)
                    f.write(struct.pack("<I", n))
                with self.assertRaises(c.InvalidData):
                    c.check_folder(self.src)
        (self.src / c.HD).write_bytes(b"bad")
        with self.assertRaisesRegex(c.InvalidData, "17352"):
            c.check_folder(self.src)

    def test_probe_comparison(self):
        for at in (2048+48, 4096+4):
            with self.subTest(at=at):
                fixture(self.src)
                with (self.src / c.BD).open("r+b") as f:
                    f.seek(at)
                    f.write(b"x")
                with self.assertRaisesRegex(c.InvalidData, "probe"):
                    c.check_folder(self.src)

    def test_mptx_rejections(self):
        good = self.pack.read_bytes()
        header = c.HEADER.unpack_from(good)
        self.assertEqual(c.HEADER.size, 128)
        changes = [(0, 0), (4, 3), (20, 1), (48, 1), (56, 1), (64, 1),
                   (header[7], 1), (header[5]+12, 4), (header[5]+16, 9),
                   (header[6]+16+8, 101), (header[12]+32+10, 1),
                   (header[13]+16, 0), (header[13]+24, 2),
                   (header[16]+8, 2), (header[17], 85), (header[18]+8, 1)]
        changes.extend((at, len(good)+4) for at in (24, 32, 40, 72, 80, 96, 104, 112))
        for at, value in changes:
            with self.subTest(at=at, value=value):
                bad = bytearray(good)
                struct.pack_into("<I", bad, at, value)
                self.pack.write_bytes(bad)
                with self.assertRaises(c.InvalidData):
                    c.check_folder(self.src)

    def test_existing_destination_or_source_is_protected(self):
        self.dest.mkdir()
        (self.dest / "save").touch()
        prior = snapshot(self.root)
        with self.assertRaisesRegex(c.InvalidData, "already exists"):
            self.prepare(self.src)
        with self.assertRaisesRegex(c.InvalidData, "outside"):
            p.prepare(self.src, self.src / "output")
        self.assertEqual(prior, snapshot(self.root))

    def test_validation_precedes_baker(self):
        with patch.object(p, "find_baker") as command:
            with self.assertRaisesRegex(c.InvalidData, "missing or empty movies"):
                self.prepare(self.src)
            command.assert_not_called()
        self.assertFalse(self.dest.exists())

    def test_bake_failure_cleans_stage(self):
        before = snapshot(self.root)
        with patch.object(p.subprocess, "run", side_effect=subprocess.CalledProcessError(1, ["bake"])):
            with self.assertRaises(subprocess.CalledProcessError):
                self.prepare(self.src, allow_missing=True)
        self.assertEqual(snapshot(self.root), before)
        self.assertEqual(list(self.root.iterdir()), [self.src])

    def test_extracted_allowlist_and_names(self):
        folder = self.root / "EU"
        fixture(folder, pack=False, movies=True)
        (folder / c.HD).rename(folder / "img_hd.bin;1")
        (folder / "MOVIE/DUMMY.PSS").write_bytes(b"padding")
        (folder / "startup.txt").write_bytes(b"unused")
        before = snapshot(folder)
        self.dest = self.root / "EU ready"
        with patch.object(p.subprocess, "run", side_effect=fake_bake):
            self.assertEqual(self.prepare(folder), "EU")
        self.assertEqual(snapshot(folder), before)
        self.assertEqual(set(snapshot(self.dest)), {c.HD, c.BD, c.EU_PACK} | set(c.movie_paths()))

    def test_iso_allowlist(self):
        synthetic_iso(self.iso)
        original = self.iso.read_bytes()
        with patch.object(p.subprocess, "run", side_effect=fake_bake):
            self.prepare(self.iso, allow_missing=True)
        self.assertEqual(self.iso.read_bytes(), original)
        self.assertEqual(set(snapshot(self.dest)), {c.HD, c.BD, c.EU_PACK, "MOVIE/SCN0010.PSS"})
        self.assertEqual((self.dest / "MOVIE/SCN0010.PSS").read_bytes(), b"testing")
        self.assertFalse((self.root / "BAD").exists())

    def test_invalid_isos(self):
        synthetic_iso(self.iso, duplicate=True)
        with self.assertRaisesRegex(c.InvalidData, "duplicate"):
            self.prepare(self.iso)
        synthetic_iso(self.iso)
        self.iso.write_bytes(self.iso.read_bytes()[:23*2048])
        with self.assertRaisesRegex(c.InvalidData, "Truncated ISO"):
            self.prepare(self.iso)
        self.iso.write_bytes(b"no")
        with self.assertRaisesRegex(c.InvalidData, "Truncated ISO"):
            self.prepare(self.iso)

    def test_optional_chinese_text_is_checked_and_packed(self):
        fixture(self.src, movies=True)
        path = self.src / c.CN_TEXT
        out = self.root / "cn.zip"
        path.write_bytes(b"bad")
        with self.assertRaises(c.InvalidData):
            pack_data.pack(self.src, out)
        self.assertFalse(out.exists())
        payload = bytes(c.CN_TEXT_SIZE)
        path.write_bytes(payload)
        with self.assertRaises(c.InvalidData):
            c.check_folder(self.src)
        with patch.object(c, "CN_TEXT_SHA256", hashlib.sha256(payload).hexdigest()):
            pack_data.pack(self.src, out)
            only = self.root / "Data-CN-Text.zip"
            self.assertEqual(pack_data.pack(self.src, only, chinese_text_only=True)[0], 1)
        with zipfile.ZipFile(out) as archive:
            self.assertEqual(archive.read("data/MikuPan/" + c.CN_TEXT), payload)
            self.assertEqual(len(archive.namelist()), 94)
        with zipfile.ZipFile(only) as archive:
            self.assertEqual(archive.namelist(), ["data/MikuPan/" + c.CN_TEXT])
            self.assertEqual(archive.read(archive.namelist()[0]), payload)
        with self.assertRaises(c.InvalidData):
            pack_data.pack(self.src, self.root / "invalid-cn.zip", text_only=True, chinese_text_only=True)

    def test_prepare_with_chinese_disc(self):
        fixture(self.src, movies=True)
        self.iso.write_bytes(b"Chinese fixture")
        payload = bytes(c.CN_TEXT_SIZE)

        def fake_prepare(command, **kwargs):
            if command[:3] == [sys.executable, "-B", str(p.CHINESE_TEXT_TOOL)]:
                self.assertEqual(command[3:5], [str(self.iso), "--out"])
                (Path(command[-1]) / c.CN_TEXT).write_bytes(payload)
                return
            return fake_bake(command, **kwargs)

        with patch.object(c, "CN_TEXT_SHA256", hashlib.sha256(payload).hexdigest()):
            with patch.object(p.subprocess, "run", side_effect=fake_prepare):
                self.prepare(self.src, chinese=self.iso)
            self.assertEqual((self.dest / c.CN_TEXT).read_bytes(), payload)


if __name__ == "__main__":
    unittest.main()
