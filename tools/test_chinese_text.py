#!/usr/bin/env python3
"""Offline and C++ ASan/UBSan tests for Simplified Chinese text & UI support.

Optional env vars:
  ZERO_CN_DISC : path to the Feigao Simplified Chinese SLPS-25074 ISO/folder
  ZERO_EU_DISC : path to the Project Zero EU SLES-50821 ISO/folder
  ZERO_CN_PACK : path to a generated ChineseText.bin
"""

from contextlib import ExitStack
import hashlib
import os
from pathlib import Path
import struct
import subprocess
import tempfile
import unittest

import make_chinese_text as cn

ROOT = Path(__file__).resolve().parents[1]
SOURCE = ROOT / "src"


def words(*values):
    return struct.pack(f"<{len(values)}I", *values)


CPP_HARNESS = r'''
#include <cassert>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

#include "mikupan/mikupan_config.h"
#include "mikupan/mikupan_i18n.h"
#include "mikupan/mikupan_japanese_text.h"
#include "mikupan/rendering/mikupan_font_identity.h"

namespace MIKUPAN_NAMESPACE
{
MikuPan_Config mikupan_configuration{};
static int g_ui_lang = 1; // French

int MikuPan_GetUiLanguage(void) { return g_ui_lang; }

static std::string g_base_dir;

int MikuPan_ResolveBasePath(const char *relative_path, char *out_path, size_t out_size)
{
    std::string full = g_base_dir + "/" + relative_path;
    if (full.size() + 1 > out_size) return 0;
    std::memcpy(out_path, full.c_str(), full.size() + 1);
    return 1;
}

unsigned int MikuPan_GetFileSize(const char *path)
{
    std::ifstream f(path, std::ios::binary | std::ios::ate);
    if (!f) return 0;
    return static_cast<unsigned int>(f.tellg());
}

int MikuPan_ReadFullFile(const char *path, char *buffer)
{
    std::ifstream f(path, std::ios::binary);
    if (!f) return 0;
    f.seekg(0, std::ios::end);
    auto sz = f.tellg();
    f.seekg(0, std::ios::beg);
    f.read(buffer, sz);
    return f.good() ? 1 : 0;
}
}

using namespace MIKUPAN_NAMESPACE;

int main(int argc, char **argv)
{
    assert(argc >= 2);
    g_base_dir = argv[1];

    // 1. Validate production JapaneseText::ResolveChineseGlyphCell boundaries (all 1,400 Hanzi slots)
    {
        int g = 84, ab = 0, ay = 0;
        assert(JapaneseText::ResolveChineseGlyphCell(1, g, ab, ay) && ab == 1 && g == 0 && ay == 96);
        g = 0xef;
        assert(JapaneseText::ResolveChineseGlyphCell(1, g, ab, ay) && ab == 1 && g == 155 && ay == 96);
        g = 0x00;
        assert(JapaneseText::ResolveChineseGlyphCell(2, g, ab, ay) && ab == 1 && g == 156 && ay == 96);
        g = 0x2b;
        assert(JapaneseText::ResolveChineseGlyphCell(2, g, ab, ay) && ab == 1 && g == 199 && ay == 96);
        g = 0x2c;
        assert(JapaneseText::ResolveChineseGlyphCell(2, g, ab, ay) && ab == 2 && g == 0 && ay == 0);
        g = 0xdb;
        assert(JapaneseText::ResolveChineseGlyphCell(6, g, ab, ay) && ab == 5 && g == 299 && ay == 0);
        g = 0xdc;
        assert(!JapaneseText::ResolveChineseGlyphCell(6, g, ab, ay));
        g = 83;
        assert(!JapaneseText::ResolveChineseGlyphCell(1, g, ab, ay));
    }

    // 2. Validate i18n switching between EU (fr.po) and Simplified Chinese (zh-Hans.po)
    {
        MikuPan_TranslationsReset();
        g_ui_lang = 1; // FR
        mikupan_configuration.chinese_text_enabled = 0;
        assert(std::string(MikuPan_Translate("Simplified Chinese")) == "Chinois simplifié");
        assert(MikuPan_GetUiLanguage() == 1);

        mikupan_configuration.chinese_text_enabled = 1;
        assert(std::string(MikuPan_Translate("Simplified Chinese")) == "简体中文");
        assert(std::string(MikuPan_Translate("Frame Rate")) == "帧率");
        assert(std::string(MikuPan_Translate("3D Resolution")) == "3D 分辨率");
        assert(std::string(MikuPan_Translate("Dynamic Shadows")) == "动态阴影");
        assert(MikuPan_GetUiLanguage() == 1); // stays 0..4!

        mikupan_configuration.chinese_text_enabled = 0;
        assert(std::string(MikuPan_Translate("Simplified Chinese")) == "Chinois simplifié");
    }

    // 3. Reject corrupt / mismatched packs
    {
        std::vector<uint8_t> bad(JapaneseText::ChinesePackSize, 0);
        assert(!JapaneseText::Pack::IsValidChinese(bad.data(), bad.size()));
        assert(!JapaneseText::Pack::IsValidJapanese(bad.data(), bad.size()));
        assert(!JapaneseText::pack.LoadChinese(bad));
        assert(!JapaneseText::pack.Installed());
    }

    // 4. Optional real ChineseText.bin end-to-end check
    if (argc >= 3 && argv[2][0] != '\0')
    {
        std::ifstream f(argv[2], std::ios::binary);
        assert(f.good());
        std::vector<uint8_t> bytes((std::istreambuf_iterator<char>(f)), {});
        assert(bytes.size() == JapaneseText::ChinesePackSize);
        assert(JapaneseText::Pack::IsValidChinese(bytes.data(), bytes.size()));
        assert(!JapaneseText::Pack::IsValidJapanese(bytes.data(), bytes.size()));
        // Strict Load() must reject ChineseText.bin
        assert(!JapaneseText::pack.Load(bytes));
        assert(JapaneseText::pack.LoadChinese(bytes));
        assert(JapaneseText::pack.Installed());
        assert(JapaneseText::pack.ChineseAvailable());
        assert(!JapaneseText::pack.Active());

        MikuPanFonts::Atlases atlases;
        std::string error;
        assert(MikuPanFonts::Decode(JapaneseText::pack.Font(), JapaneseText::FontSize,
                                    MikuPanFonts::BankTex0, atlases, error));
        assert(MikuPanFonts::Fingerprint(atlases) ==
               "53c4d79a594591d336dc7056653598d50c1977009725d99c190526d26656bc06");

        JapaneseText::pack.SetFontsReady(true);
        assert(JapaneseText::pack.Active());
        assert(JapaneseText::pack.IsChinese());
        assert(JapaneseText::pack.ActiveChinese());
        assert(!JapaneseText::pack.ActiveJapanese());

        // Widths: Latin from table, Hanzi always 18
        assert(JapaneseText::pack.Width(1, 0) > 0 && JapaneseText::pack.Width(1, 0) <= 24);
        assert(JapaneseText::pack.Width(1, 84) == 18);
        assert(JapaneseText::pack.Width(2, 0) == 18);
        assert(JapaneseText::pack.Width(6, 0xdb) == 18);
        assert(JapaneseText::pack.Width(7, 0) == 0);

        // Captions, mechanism sentence, scratch, and lookup ownership
        for (int i = 0; i < 12; ++i)
        {
            auto *cap = JapaneseText::pack.Caption(i);
            assert(cap != nullptr && JapaneseText::pack.Owns(cap));
        }
        assert(JapaneseText::pack.Caption(12) == nullptr);
        auto *mech = JapaneseText::pack.MechanismActivated();
        assert(mech != nullptr && JapaneseText::pack.Owns(mech));
        const uint8_t sample[] = {0x5f, 0xff};
        auto *scr = JapaneseText::pack.CopyScratch(sample, sizeof(sample));
        assert(scr != nullptr && JapaneseText::pack.Owns(scr) && scr[0] == 0x5f && scr[1] == 0xff);

        // Message lookups & empty stub dropping
        auto yesno = JapaneseText::pack.Ingame(6, 31);
        assert(yesno.data != nullptr && yesno.size > 0 && JapaneseText::pack.Owns(yesno.data));
        assert(JapaneseText::pack.Ingame(5, 195).data == nullptr);  // dropped 6-byte stub
        assert(JapaneseText::pack.Ingame(41, 4).data == nullptr);   // dropped 6-byte stub
        auto ev = JapaneseText::pack.Event(1, 1);
        assert(ev.data != nullptr && ev.size > 6 && JapaneseText::pack.Owns(ev.data));
        assert(JapaneseText::pack.Ingame(53, 0).data == nullptr);   // Timed subtitles live outside the pack
    }

    return 0;
}
'''


class ChineseTextTests(unittest.TestCase):
    def test_fixed_count_relocated_first_string(self):
        # Category 7 in Feigao has pointers pointing past an earlier unused block.
        # Build a 2-pointer fixed-count table with a 4-byte gap between table and first string.
        blob = words(4, 16, 18) + b"\x00\x00\x00\x00" + b"a\xffb\xff"
        self.assertEqual(cn.messages(blob, 0, fixed_count=2), [b"a\xff", b"b\xff"])
        with self.assertRaises(ValueError):
            cn.messages(blob, 0, fixed_count=3)

    def test_trim_trailing_zeros_opcode_aware(self):
        # Valid trailing zeros after 0xFF are trimmed.
        self.assertEqual(cn.trim_trailing_zeros(b"\x5f\xff\x00\x00\x00", False), b"\x5f\xff")
        # Zero operand inside 0xF0 0x00 and 0xFD RGB must never be trimmed.
        self.assertEqual(cn.trim_trailing_zeros(b"\xf0\x00\xfd\x00\x00\x00\xff\x00", False),
                         b"\xf0\x00\xfd\x00\x00\x00\xff")
        # Non-zero trailing garbage after 0xFF is NOT trimmed (so validate_message rejects it).
        self.assertEqual(cn.trim_trailing_zeros(b"\x5f\xff\x01\x00", False), b"\x5f\xff\x01\x00")
        # Multi-page message keeps second page before trimming trailing padding.
        self.assertEqual(cn.trim_trailing_zeros(b"\x5f\xff\x60\xff\x00\x00", False), b"\x5f\xff\x60\xff")

    def test_validate_chinese_opcodes_and_bounds(self):
        cn.validate_message(b"\x01\x54\xef\xf0\x00\xf4\xdb\xfd\x80\x80\x80\xfe\xfa\xff", False)
        cn.validate_message(b"\x50\0\x40\x01\0\0\xf4\xdb\xff", True)
        for bad in (b"\xf0", b"\xf4", b"\xf4\xdc\xff", b"\xf5\x00\x00\x00\xff",
                    b"\xfd\x00\x00\xff", b"\x5f"):
            with self.subTest(bad=bad), self.assertRaises(ValueError):
                cn.validate_message(bad, False)
        # 6-byte dialogue stubs must not pass validate_message directly (build_pack drops them).
        for stub in cn.EMPTY_DIALOGUE_STUBS:
            with self.assertRaises(ValueError):
                cn.validate_message(stub, True)

    def test_puzzle_ids_and_unsupported_slots(self):
        rows = [bytes([i, 255]) for i in range(131)]
        mapped = cn.map_ingame(7, rows)
        self.assertEqual(len(mapped), 137)
        for eu, original in ((31, 31), (45, 44), (72, 71), (79, 78), (83, 79),
                             (88, 84), (91, 85), (136, 130)):
            self.assertEqual(mapped[eu], rows[original])
        self.assertEqual([i for i, value in enumerate(mapped) if not value], [44, 80, 81, 82, 89, 90])
        self.assertEqual(cn.map_ingame(31, rows), [])
        self.assertEqual(cn.map_ingame(32, rows), [])
        self.assertEqual(cn.map_event(4, rows), [b""] + rows[1:19])

    def test_wrong_region_and_missing_exe(self):
        with tempfile.TemporaryDirectory() as folder:
            root = Path(folder)
            (root / "IMG_BD.BIN").write_bytes(b"")
            for count, reason in ((2169, "SLPS-25074"), (1850, "SLPS_250.74")):
                (root / "IMG_HD.BIN").write_bytes(bytes(count * 8))
                with self.assertRaisesRegex(ValueError, reason):
                    cn.read_disc(root)

    def test_subset_font_covers_zh_hans_po(self):
        """Parse the subset TTF cmap table with stdlib struct only (zero CI deps)."""
        ttf = (ROOT / "resources/fonts/LXGWWenKai-Medium-Subset.ttf").read_bytes()
        num_tables = struct.unpack_from(">H", ttf, 4)[0]
        cmap_off = None
        for i in range(num_tables):
            tag, _, off, _ = struct.unpack_from(">4sIII", ttf, 12 + i * 16)
            if tag == b"cmap":
                cmap_off = off
                break
        self.assertIsNotNone(cmap_off, "TTF missing cmap table")
        num_sub = struct.unpack_from(">H", ttf, cmap_off + 2)[0]
        covered = set()
        for i in range(num_sub):
            plat, enc, rel = struct.unpack_from(">HHI", ttf, cmap_off + 4 + i * 8)
            if (plat, enc) not in ((3, 1), (3, 10), (0, 3), (0, 4)):
                continue
            sub = cmap_off + rel
            fmt = struct.unpack_from(">H", ttf, sub)[0]
            if fmt == 4:
                seg_count = struct.unpack_from(">H", ttf, sub + 6)[0] // 2
                ends = struct.unpack_from(f">{seg_count}H", ttf, sub + 14)
                starts = struct.unpack_from(f">{seg_count}H", ttf, sub + 16 + seg_count * 2)
                deltas = struct.unpack_from(f">{seg_count}h", ttf, sub + 16 + seg_count * 4)
                range_offs = struct.unpack_from(f">{seg_count}H", ttf, sub + 16 + seg_count * 6)
                for s_idx in range(seg_count):
                    st, en = starts[s_idx], ends[s_idx]
                    if st == 0xFFFF and en == 0xFFFF:
                        continue
                    ro = range_offs[s_idx]
                    delta = deltas[s_idx]
                    for cp in range(st, en + 1):
                        if ro == 0:
                            gid = (cp + delta) & 0xFFFF
                        else:
                            ro_pos = sub + 16 + seg_count * 6 + s_idx * 2
                            gid_pos = ro_pos + ro + (cp - st) * 2
                            gid = struct.unpack_from(">H", ttf, gid_pos)[0]
                            if gid != 0:
                                gid = (gid + delta) & 0xFFFF
                        if gid != 0:
                            covered.add(cp)
            elif fmt == 12:
                n_groups = struct.unpack_from(">I", ttf, sub + 12)[0]
                for g_idx in range(n_groups):
                    st, en, start_gid = struct.unpack_from(">III", ttf, sub + 16 + g_idx * 12)
                    for cp in range(st, en + 1):
                        if start_gid + (cp - st) != 0:
                            covered.add(cp)
        po_text = (ROOT / "resources/lang/zh-Hans.po").read_text(encoding="utf-8")
        missing = sorted({ch for ch in po_text if ord(ch) >= 0x80 and ord(ch) not in covered})
        self.assertEqual(missing, [], f"Missing glyphs in LXGWWenKai-Medium-Subset.ttf: {missing}")

    def test_cpp_engine_and_i18n(self):
        cxx = os.environ.get("CXX", "c++")
        with tempfile.TemporaryDirectory() as tmp:
            work = Path(tmp)
            harness = work / "test_cn.cpp"
            binary = work / "test_cn"
            harness.write_text(CPP_HARNESS, encoding="utf-8")
            cmd = [
                cxx, "-std=c++20", "-g", "-O1", "-Wall", "-Wextra",
                "-DMIKUPAN_NAMESPACE=EngineEU", "-DBUILD_EU_VERSION=1",
                "-I", str(SOURCE), "-I", str(ROOT / "sdk"),
                str(harness),
                str(SOURCE / "mikupan/mikupan_japanese_text.cpp"),
                str(SOURCE / "mikupan/mikupan_i18n.cpp"),
                str(SOURCE / "mikupan/rendering/mikupan_font_identity.cpp"),
                str(SOURCE / "mikupan/bake/mikupan_tim2.cpp"),
                "-o", str(binary),
            ]
            if os.name != "nt":
                cmd += ["-fsanitize=address,undefined", "-fno-sanitize-recover=all"]
            subprocess.run(cmd, check=True)
            pack_arg = os.environ.get("ZERO_CN_PACK", "")
            subprocess.run([str(binary), str(ROOT), pack_arg], check=True)

    def test_embedded_chinese_ui_roundtrip(self):
        """Verify Vita embedded zlib payloads decompress byte-for-byte via vita_embedded_chinese.cpp."""
        import audit_vita_release as audit
        cxx = os.environ.get("CXX", "c++")
        with tempfile.TemporaryDirectory() as tmp:
            work = Path(tmp)
            inc = work / "embedded_chinese_ui.inc"
            audit.embed_chinese_ui(ROOT, inc)
            harness = work / "test_emb.cpp"
            binary = work / "test_emb"
            harness.write_text(r'''
#include <cassert>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>
#include "mikupan/mikupan_i18n.h"

int main(int argc, char **argv)
{
    assert(argc == 2);
    const std::string root = argv[1];
    for (const char *rel : {"resources/lang/zh-Hans.po", "resources/fonts/LXGWWenKai-Medium-Subset.ttf"})
    {
        std::vector<unsigned char> got;
        assert(MIKUPAN_NAMESPACE::MikuPan_LoadEmbeddedChineseAsset(rel, got));
        std::ifstream f(root + "/" + rel, std::ios::binary);
        assert(f.good());
        std::vector<unsigned char> want((std::istreambuf_iterator<char>(f)), {});
        assert(got == want);
    }
    std::vector<unsigned char> nope;
    assert(!MIKUPAN_NAMESPACE::MikuPan_LoadEmbeddedChineseAsset("resources/lang/fr.po", nope));
    assert(!MIKUPAN_NAMESPACE::MikuPan_LoadEmbeddedChineseAsset(nullptr, nope));
    return 0;
}
''', encoding="utf-8")
            cmd = [
                cxx, "-std=c++20", "-g", "-O1", "-Wall", "-Wextra",
                "-DMIKUPAN_NAMESPACE=EngineEU", "-DMIKUPAN_VITA_EMBEDDED_CHINESE_UI=1",
                "-I", str(work), "-I", str(SOURCE), "-I", str(ROOT / "sdk"),
                str(harness), str(ROOT / "vita/platform/vita_embedded_chinese.cpp"),
                "-lz", "-o", str(binary),
            ]
            if os.name != "nt":
                cmd += ["-fsanitize=address,undefined", "-fno-sanitize-recover=all"]
            subprocess.run(cmd, check=True)
            subprocess.run([str(binary), str(ROOT)], check=True)

    @unittest.skipUnless(os.environ.get("ZERO_CN_DISC") and os.environ.get("ZERO_EU_DISC"),
                         "set both disc paths to check menu layouts")
    def test_european_menu_layouts(self):
        _, entries = cn.read_disc(Path(os.environ["ZERO_CN_DISC"]))
        with ExitStack() as stack:
            eu = cn.Source(Path(os.environ["ZERO_EU_DISC"]), stack)
            hd, bd = eu.open("IMG_HD.BIN"), eu.open("IMG_BD.BIN")
            self.assertEqual(hd.size, 2169 * 8)
            matched = 0
            for record in cn.menu_labels(entries):
                group, offset, size = struct.unpack_from("<III", record)
                self.assertEqual(size, len(record) - 12)
                for file in range(group, group + 5):
                    sector, extent = struct.unpack("<II", hd.read_at(file * 8, 8))
                    self.assertLessEqual(offset + size, extent)
                    header = bd.read_at(sector * cn.SECTOR + offset, 32)
                    self.assertEqual(header, record[12:44])
                    matched += 1
            self.assertEqual(matched, 40)

    @unittest.skipUnless(os.environ.get("ZERO_CN_DISC"), "set ZERO_CN_DISC for the Feigao check")
    def test_feigao_disc(self):
        source = Path(os.environ["ZERO_CN_DISC"])
        with tempfile.TemporaryDirectory() as folder:
            output = Path(folder)
            dest = cn.prepare(source, output)
            self.assertEqual(cn.prepare(source, output), dest)
            pack = dest.read_bytes()
            self.assertEqual(len(pack), 642943)
            self.assertEqual(hashlib.sha256(pack).hexdigest(),
                             "360d63ebf77a0c3d90cb6e96005db7f90bea3e68f83f399710cc37dfdc47839c")
            dest.write_bytes(b"keep")
            with self.assertRaises(FileExistsError):
                cn.prepare(source, output)
            self.assertEqual(dest.read_bytes(), b"keep")


if __name__ == "__main__":
    unittest.main()
