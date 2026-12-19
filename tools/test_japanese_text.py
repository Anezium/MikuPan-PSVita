"""Offline tests. ZERO_JP_DISC and ZERO_EU_DISC enable checks with local discs."""

from contextlib import ExitStack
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

    @unittest.skipUnless(os.environ.get("ZERO_JP_DISC") and os.environ.get("ZERO_EU_DISC"),
                         "set both disc paths to check menu layouts")
    def test_european_menu_layouts(self):
        _, entries = jp.read_disc(Path(os.environ["ZERO_JP_DISC"]))
        with ExitStack() as stack:
            eu = jp.Source(Path(os.environ["ZERO_EU_DISC"]), stack)
            hd, bd = eu.open("IMG_HD.BIN"), eu.open("IMG_BD.BIN")
            self.assertEqual(hd.size, 2169 * 8)
            matched = 0
            for record in jp.menu_labels(entries):
                group, offset, size = struct.unpack_from("<III", record)
                self.assertEqual(size, len(record) - 12)
                for file in range(group, group + 5):
                    sector, extent = struct.unpack("<II", hd.read_at(file * 8, 8))
                    self.assertLessEqual(offset + size, extent)
                    header = bd.read_at(sector * jp.SECTOR + offset, 32)
                    self.assertEqual(header, record[12:44])
                    matched += 1
            self.assertEqual(matched, 40)

    @unittest.skipUnless(os.environ.get("ZERO_JP_DISC"), "set ZERO_JP_DISC for the retail check")
    def test_own_disc(self):
        source = Path(os.environ["ZERO_JP_DISC"])
        with tempfile.TemporaryDirectory() as folder:
            output = Path(folder)
            dest = jp.prepare(source, output)
            self.assertEqual(jp.prepare(source, output), dest)
            pack = dest.read_bytes()
            self.assertEqual(len(pack), 662118)
            self.assertEqual(hashlib.sha256(pack).hexdigest(),
                             "7a1b5019506622da4406a068dc920dc69a9e304d3b843d490149dd5921fa10ad")
            dest.write_bytes(b"keep")
            with self.assertRaises(FileExistsError):
                jp.prepare(source, output)
            self.assertEqual(dest.read_bytes(), b"keep")


if __name__ == "__main__":
    unittest.main()
