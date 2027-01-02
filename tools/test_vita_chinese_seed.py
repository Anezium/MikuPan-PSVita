#!/usr/bin/env python3
"""Exercise the EU Chinese text transition installer on a host.

Set ZERO_CN_PACK to a verified ChineseText.bin to run the full end-to-end
install, verification, idempotency, and preservation test.
"""
# SPDX-License-Identifier: AGPL-3.0-only
import os
from pathlib import Path
import subprocess
import tempfile
import unittest
import zlib

import embed_chinese_text as seed

ROOT = Path(__file__).resolve().parents[1]
PLATFORM = ROOT / "vita/platform"
SOURCE = ROOT / "src"
PACK = "ChineseText.bin"


def build(work):
    harness = work / "boot.cpp"
    harness.write_text(r'''
#include "vita_diag.h"
extern "C" void MikuPan_DiagLog(const char *, ...) {}
int main(int argc, char **argv)
{
    if (argc != 3) return 1;
    MikuPan_VitaMigrateUserData(argv[1], argv[2]);
    MikuPan_VitaInstallChineseText(argv[2]);
}
''', encoding="utf-8")
    binary = work / "boot"
    cmd = [os.environ.get("CXX", "c++"), "-std=c++20", "-O1", "-Wall", "-Wextra",
           "-DMIKUPAN_NAMESPACE=EngineEU", "-DMIKUPAN_INSTALL_CHINESE_TEXT",
           "-I", work, "-I", SOURCE, "-I", PLATFORM, harness, PLATFORM / "vita_user_migration.cpp",
           SOURCE / "mikupan/mikupan_japanese_text.cpp",
           SOURCE / "mikupan/rendering/mikupan_font_identity.cpp",
           SOURCE / "mikupan/bake/mikupan_tim2.cpp", "-lz", "-o", binary]
    san = os.environ.get("MIKUPAN_SANITIZE")
    if san:
        cmd += [f"-fsanitize={san}", "-fno-sanitize-recover=all"]
    subprocess.run(cmd, check=True)
    return binary


class ChineseTransitionTests(unittest.TestCase):
    def setUp(self):
        temp = tempfile.TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        self.work = Path(temp.name)
        self.header = self.work / "private_chinese_text.inc"
        self.data = self.work / "data"
        self.data.mkdir()
        self.destination = self.data / PACK
        self.legacy = self.work / "old" / "data"

    def boot(self, binary):
        subprocess.run([binary, self.legacy, self.data], check=True)

    def test_retired_seed_and_wrong_region(self):
        module = ROOT / "vita/install_chinese_text.cmake"

        def configure(region, version, path):
            return subprocess.run(
                ["cmake", "-DMIKUPAN_PLATFORM=vita", f"-DMIKUPAN_REGION={region}",
                 f"-DVITA_VERSION={version}", f"-DMIKUPAN_VITA_CN_SEED:FILEPATH={path}",
                 "-P", module], cwd=self.work, text=True, capture_output=True)

        for version in ("02.31", "02.40", "02.41", "02.50", "03.00"):
            result = configure("EU", version, self.work / PACK)
            self.assertNotEqual(result.returncode, 0)
            self.assertIn("Temporary Chinese text delivery has ended", result.stderr)
            configure("EU", version, "").check_returncode()
        result = configure("US", "02.30", self.work / PACK)
        self.assertNotEqual(result.returncode, 0)
        self.assertIn("requires the EU Vita target", result.stderr)

    def test_bad_input_and_git_output(self):
        source = self.work / PACK
        for size in (0, seed.SIZE, seed.SIZE + 1):
            source.write_bytes(bytes(size))
            with self.assertRaises(ValueError):
                seed.generate(source, self.header)
            self.assertFalse(self.header.exists())
        (self.work / ".git").mkdir()
        with self.assertRaisesRegex(ValueError, "outside Git"):
            seed.generate(source, self.header)

    def test_invalid_readback_does_not_publish(self):
        # A valid zlib stream with the right length but wrong SHA-256.
        data = ",".join(map(str, zlib.compress(bytes(seed.SIZE))))
        self.header.write_text("constexpr unsigned kChineseSeedOffset=0;\n"
                               "constexpr unsigned char kChineseSeed[]={" + data + "};\n",
                               encoding="ascii")
        self.boot(build(self.work))
        self.assertEqual(list(self.data.iterdir()), [])

    @unittest.skipUnless(os.environ.get("ZERO_CN_PACK"), "supply your own ChineseText.bin")
    def test_install_once_after_legacy_migration(self):
        source = Path(os.environ["ZERO_CN_PACK"])
        seed.generate(source, self.header)
        binary = build(self.work)
        (self.data / "mikupan.ini").write_bytes(b"keep")
        (self.data / "saves.dat").write_bytes(b"preserve")
        # A partial copy from a previous launch is never published.
        stage = self.data / ".migration-Cn7NB2"
        stage.mkdir()
        (stage / "mikupan-stage-owner").write_text(stage.name, encoding="ascii")
        (stage / "entry").write_bytes(b"partial")
        self.boot(binary)
        self.assertFalse(stage.exists())
        self.assertEqual(self.destination.read_bytes(), source.read_bytes())
        os.utime(self.destination, ns=(1000000000, 1000000000))
        self.boot(binary)
        self.assertEqual(self.destination.stat().st_mtime_ns, 1000000000)
        self.destination.write_bytes(b"another pack")
        self.boot(binary)
        self.assertEqual(self.destination.read_bytes(), b"another pack")
        self.destination.unlink()
        self.legacy.mkdir(parents=True)
        (self.legacy / PACK).write_bytes(b"legacy")
        self.boot(binary)
        self.assertEqual(self.destination.read_bytes(), b"legacy")
        self.destination.unlink()
        other = self.work / "outside"
        self.destination.symlink_to(other)
        self.boot(binary)
        self.assertTrue(self.destination.is_symlink())
        self.assertFalse(other.exists())
        self.assertEqual((self.data / "mikupan.ini").read_bytes(), b"keep")
        self.assertEqual((self.data / "saves.dat").read_bytes(), b"preserve")
        self.assertEqual(sorted(p.name for p in self.data.iterdir()), [PACK, "mikupan.ini", "saves.dat"])


if __name__ == "__main__":
    unittest.main()
