"""Offline tests. Set ZERO_JP_DISC to also verify an owner's unmodified disc."""

import hashlib
import os
from pathlib import Path
import struct
import tempfile
import unittest

import make_japanese_text as jp


def words(*values):
    return struct.pack(f"<{len(values)}I", *values)


class JapaneseTextTests(unittest.TestCase):
    def test_out_of_order_categories_and_strings(self):
        blob = (words(12, 28, 18) + words(16) + b"x\xff" +
                words(22) + b"ab\xffcd\xff" + words(38, 36) + b"a\xffb\xff")
        self.assertEqual(jp.messages(blob, 1), [b"b\xff", b"a\xff"])
        self.assertEqual(jp.messages(blob, 2), [b"ab\xffcd\xff"])

    def test_corrupt_pointer_tables(self):
        for blob in (words(4, 4), words(4, 60), words(4, 10, 12) + b"a\xff",
                     words(8, 12, 12, 18) + b"a\xff"):
            with self.subTest(blob=blob), self.assertRaises(ValueError):
                jp.messages(blob, 0)

    def test_puzzle_ids_and_unsupported_slots(self):
        rows = [bytes([i, 255]) for i in range(131)]
        mapped = jp.map_ingame(7, rows)
        self.assertEqual(len(mapped), 137)
        for eu, original in ((31, 31), (45, 44), (72, 71), (79, 78), (83, 79),
                             (88, 84), (91, 85), (136, 130)):
            self.assertEqual(mapped[eu], rows[original])
        self.assertEqual([i for i, value in enumerate(mapped) if not value], [44, 80, 81, 82, 89, 90])
        self.assertEqual(jp.map_ingame(28, rows[:15])[15], rows[11])
        self.assertEqual(jp.map_ingame(49, rows[:30])[14], rows[12])
        self.assertEqual(jp.map_ingame(31, rows), [])
        self.assertEqual(jp.map_ingame(32, rows), [])
        self.assertEqual(jp.map_event(4, rows), [b""] + rows[1:19])

    def test_text_validation(self):
        jp.validate_message(b"\x01\xf0\xd1\xff\xf3\x00\xff", False)
        jp.validate_message(b"\x50\0\x40\x01\0\0\x01\xfa\xff", True)
        for data in (b"\xf0", b"\xf3\xd2\xff", b"\xd2\xff", b"\xfa", b"\xfd\xff",
                     b"\xfb\x01\xff\xff", b"\xf9\x00\x00\x00\xff"):
            with self.subTest(data=data), self.assertRaises(ValueError):
                jp.validate_message(data, False)
        with self.assertRaises(ValueError):
            jp.validate_message(b"bad header\xff", True)

    def test_wrong_region_and_slim_pack(self):
        with tempfile.TemporaryDirectory() as folder:
            root = Path(folder)
            (root / "IMG_BD.BIN").write_bytes(b"")
            for count, reason in ((2169, "SLPS-25074"), (1850, "SLPS_250.74")):
                (root / "IMG_HD.BIN").write_bytes(bytes(count * 8))
                with self.assertRaisesRegex(ValueError, reason):
                    jp.read_disc(root)

    @unittest.skipUnless(os.environ.get("ZERO_JP_DISC"), "set ZERO_JP_DISC for the retail check")
    def test_own_disc(self):
        source = Path(os.environ["ZERO_JP_DISC"])
        with tempfile.TemporaryDirectory() as folder:
            output = Path(folder)
            dest = jp.prepare(source, output)
            self.assertEqual(jp.prepare(source, output), dest)
            pack = dest.read_bytes()
            self.assertEqual(len(pack), 442310)
            self.assertEqual(hashlib.sha256(pack).hexdigest(),
                             "c0332fc5080ebfcf9a8e94e955b69a89debc13e25b2a2a5c293ce28298d582a1")
            dest.write_bytes(b"keep")
            with self.assertRaises(FileExistsError):
                jp.prepare(source, output)
            self.assertEqual(dest.read_bytes(), b"keep")


if __name__ == "__main__":
    unittest.main()
