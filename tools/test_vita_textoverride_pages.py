#!/usr/bin/env python3
"""Exercise Vita PO extraction and rebuilding against bounded EU message tables."""
import os
from pathlib import Path
import shlex
import subprocess
import tempfile
import unittest


ROOT = Path(os.environ.get("MIKUPAN_ROOT", Path(__file__).resolve().parents[1]))

HARNESS = r'''
#include <cassert>
#include "typedefs.h"
#define __vita__ 1
#define MIKUPAN_LOGGING_H
void info_log(const char*, ...) {}
#include "mikupan/mikupan_textoverride.cpp"

SYS_WRK sys_wrk{};
MikuPan_Config mikupan_configuration{};
const char *MikuPan_GetBaseDirectory() { return "."; }
using Bytes = std::vector<u_char>;
Bytes archive;

std::string MikuPanFonts::HashBytes(const uint8_t*, size_t) {
    return "540a862fc08283823b61d8f56a39d08636348e0c273c5b4c99ddd6a25e343c91";
}
bool MikuPan_ReadDataFileRange(const char *name, int64_t offset, void *out, size_t size) {
    if (!strcmp(name, "IMG_HD.BIN")) {
        assert(size == 8 && offset % 8 == 0);
        const uint32_t entry[] = {1, (uint32_t)archive.size()};
        memcpy(out, entry, size);
    } else {
        assert(!strcmp(name, "IMG_BD.BIN") && offset == 2048 && size == archive.size());
        memcpy(out, archive.data(), size);
    }
    return true;
}

// Exercise the real menu lookup order with a switchable Japanese pack hit.
namespace JapaneseText {
struct Slice { u_char *data; };
struct Pack {
    u_char *hit = nullptr;
    Slice Ingame(u_char, int) { return {hit}; }
} pack;
}
int64_t GetBaseIngameMSGAddr(u_char type, int id) {
    assert(type == 0);
    return MikuPan_GetTextModAddr("ig_msg#0", id);
}
// INSERT_MENU_LOOKUP

int main() {
    // Two categories. First logical ID is physically last. Two aliases share
    // a padded three-page document. ID 3 lacks a terminator.
    archive = {8,0,0,0, 37,0,0,0,
               33,0,0,0, 24,0,0,0, 24,0,0,0, 32,0,0,0,
               1,250,2,255,3,255,255,0, 4, 5,255,6,255,
               41,0,0,0, 7,255,8,255,0};
    auto offsets = SortedMessageOffsets(archive, 8, 37);
    assert((offsets == std::vector<int64_t>{24,24,32,33,37}));
    assert(MessageEnd(archive, 24, offsets) == 31);
    assert(MessageEnd(archive, 32, offsets) < 0);
    assert(MessageEnd(archive, 33, offsets) == 37);
    assert(MessageEnd(archive, -1, offsets) < 0);
    assert(MessageEnd(archive, 25, offsets) < 0);
    assert(MessageEnd(archive, 33, {33,1000}) < 0);
    assert(MessageEnd(archive, 33, {33}) < 0);
    assert(SortedMessageOffsets(archive, 37, 8).empty());
    assert(SortedMessageOffsets(archive, 8, 1000).empty());
    for (int bad : {0, 9, 15, 23, 37, 41, 255}) {
        auto malformed = archive;
        malformed[8] = bad;
        assert(SortedMessageOffsets(malformed, 8, 37).empty());
    }
    const std::string doc = "A{PARABREAK}B{PAGE}C{PAGE}";
    assert(DecodeGameString(archive, 24, 31) == doc);
    Bytes encoded;
    assert(EncodeGameString(doc, 1, encoded));
    assert(encoded == Bytes(archive.begin()+24, archive.begin()+31));
    assert(DecodeGameString(archive, -1, 31).empty());
    assert(DecodeGameString(archive, 24, 999).empty());
    assert(DecodeGameString(archive, 32, 33).empty());
    assert(DecodeGameString({1,0xfd,2,255,3,4,255}, 0, 4) == "A");
    assert(DecodeGameString({0x50,0,255,1,0,0,255}, 0, 3) == "{ICON:LOCK?} ");
    assert(DecodeGameString({0x50,0,255,1,0,0,255}, 0, 7) == "{ICON:FF}");
    assert(DecodeGameString({0xfd,255,0,1,255}, 0, 5) == "{COLOR:FF:00:01}");
    for (const auto &code : kControlCodes) {
        Bytes truncated{1,code.opcode};
        truncated.resize(1 + code.param_count, 2);
        truncated.push_back(255);
        assert(DecodeGameString(truncated, 0, truncated.size()) == "A");
    }

    std::string po;
    int count = 0;
    ExtractTable(archive, "ig_msg#0", 8, 37, po, count);
    ExtractTable(archive, "ig_msg#1", 37, archive.size(), po, count);
    assert(count == 4 && po.find(doc) != std::string::npos);
    assert(po.find("E{PAGE}F") != std::string::npos);
    assert(po.find("G{PAGE}H") != std::string::npos);
    assert(po.find("ig_msg#0#3") == std::string::npos);

    sys_wrk.language = 1;
    mikupan_configuration.text_mods_enabled = true;
    const auto dir = GameTextModsDirectory(1);
    assert(dir == "ux0:data/MikuPan/resources/mods/text/fr");
    std::filesystem::create_directories(dir);
    std::ofstream(dir / "game_text.po")
        << "msgid \"ig_msg#0#0\"\nmsgstr \"X{PAGE}Y\"\n\n"
           "msgid \"ig_msg#0#2\"\nmsgstr \"{COLOR:01}\"\n";
    assert(!MikuPan_GetTextModAddr("ig_msg#1", 0));
    const auto start = MikuPan_GetTextModAddr("ig_msg#0", 0);
    assert(start && MikuPan_GetTextModAddr("ig_msg#0", 1) == start + 4);
    assert(MikuPan_GetTextModAddr("ig_msg#0", 2) == start + 11);
    assert(MikuPan_GetTextModAddr("ig_msg#0", 3) == start + 18);
    assert(MikuPan_GetTextModAddr("ig_msg#0", 4) == start + 19);
    assert(!MikuPan_GetTextModAddr("ig_msg#0", 5));
    Bytes expected{24,255,25,255};
    for (int i=0; i<2; ++i) expected.insert(expected.end(), encoded.begin(), encoded.end());
    expected.push_back(255);
    assert(!memcmp((const void*)start, expected.data(), expected.size()));

    u_char japanese[] = {7,255};
    JapaneseText::pack.hit = japanese;
    assert(GetIngameMSGAddr(0,0) == reinterpret_cast<int64_t>(japanese));
    JapaneseText::pack.hit = nullptr;
    assert(GetIngameMSGAddr(0,0) == start);

    // Event ranges are delimited by header offsets, with no trailing pointer.
    archive = {0,0,0,0, 30,0,0,0, 20,0,0,0, 0,0,0,0, 0,0,0,0,
               24,0,0,0, 1,255,2,255,0,0, 3,255};
    CategoryBuffer event;
    assert(BuildCategoryBuffer({CategoryKind::Event,0,"msg"},1,{},event));
    assert((event.data == Bytes{1,255,2,255}) && event.offsets.at(1)==4);

    // A valid English bank remains available even with mods switched off.
    sys_wrk.language = 0;
    mikupan_configuration.text_mods_enabled = false;
    assert(MikuPan_EnglishSubtitlesReady());
    assert(MikuPan_GetTextModAddr("ig_msg#53", 270));
    assert(!MikuPan_GetTextModAddr("ig_msg#53", 271));
    assert(!BuiltinEnglishSubtitles(1));
    CategoryBuffer rebuilt;
    assert(BuildCategoryBuffer({CategoryKind::IgMsg,53,{}},0,{{0,"A{PAGE}B"}},rebuilt));
    assert(rebuilt.offsets.at(1) == 4 && rebuilt.offsets.at(271) == rebuilt.data.size());
    assert(CategoryAddress(rebuilt,271) == CategoryAddress(rebuilt,0) + (int64_t)rebuilt.data.size());
    count = 0;
    assert(ExtractEnglishSubtitles(po, count) && count == 271);
}
'''


class MessagePagesTest(unittest.TestCase):
    def test_eu_pages(self):
        menu = (ROOT / "src/ingame/menu/ig_menu.cpp").read_text(encoding="utf-8")
        begin = menu.index("int64_t GetIngameMSGAddr(u_char type, int msg_no)\n{")
        source = HARNESS.replace("// INSERT_MENU_LOOKUP", menu[begin:menu.index("\n}", begin)+2])
        with tempfile.TemporaryDirectory() as tmp:
            exe = Path(tmp) / "test"
            cmd = shlex.split(os.environ.get("CXX", "c++"))
            cmd += ["-std=gnu++20", "-O1", "-UNDEBUG", "-DBUILD_EU_VERSION",
                    "-idirafter", ROOT / "src", "-idirafter", ROOT / "sdk"]
            if flags := os.environ.get("MIKUPAN_SANITIZE"):
                cmd += ["-fsanitize=" + flags, "-fno-sanitize-recover=all",
                        "-fno-omit-frame-pointer", "-no-pie"]
            subprocess.run(cmd + ["-x", "c++", "-", "-o", exe], cwd=tmp,
                           input=source, text=True, check=True)
            bank = Path(tmp) / "resources/text/english_subtitles.po"
            bank.parent.mkdir(parents=True)
            bank.write_bytes((ROOT / "resources/text/english_subtitles.po").read_bytes())
            subprocess.run([exe], cwd=tmp, check=True)


if __name__ == "__main__":
    unittest.main()
