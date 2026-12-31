#!/usr/bin/env python3
"""Exercise the EU Battle costume menu. Pass --arm <compile_commands.json>
to compare VitaSDK objects with the pre-change build (or --baseline-dir).
"""
import argparse
import json
import os
from pathlib import Path
import shlex
import subprocess
import tempfile


ROOT = Path(os.environ.get("MIKUPAN_ROOT", Path(__file__).resolve().parents[1])).resolve()


def check_bss(database, baseline):
    entries = json.loads(database.read_text(encoding="utf-8"))
    with tempfile.TemporaryDirectory() as tmp:
        for unit in ("outgame/mode_slct.cpp", "mikupan/mikupan_textoverride.cpp"):
            path = ROOT / "src" / unit
            row, = [e for e in entries if (Path(e["directory"]) / e["file"]).resolve() == path]
            args = row.get("arguments") or shlex.split(row["command"])
            assert args[0].endswith("arm-vita-eabi-g++") and "-c" in args
            assert {"-DBUILD_EU_VERSION=1", "-DMIKUPAN_SINGLE_REGION_EU=1", "-DNDEBUG"} <= set(args)
            output = args.index("-o") + 1
            before = Path(row["directory"]) / args[output]
            if baseline:
                before = baseline / (path.stem + ".o")
            after = Path(tmp) / (path.stem + ".o")
            args[output] = after
            subprocess.run(args, cwd=row["directory"], check=True)
            size = Path(args[0]).with_name("arm-vita-eabi-size")
            rows = subprocess.check_output([size, before, after], text=True).splitlines()
            old, new = (int(line.split()[2]) for line in rows[1:])
            print(f"{path.name} .bss {old} -> {new} B (delta {new-old:+d} B)", flush=True)
            assert old == new


def section(source, start, end):
    begin = source.index(start)
    return source[begin:source.index(end, begin)]


def harness():
    menu = (ROOT / "src/outgame/mode_slct.cpp").read_text(encoding="utf-8")
    xbox = (ROOT / "src/mikupan/io/mikupan_xbox_costume.cpp").read_text(encoding="utf-8")
    message = (ROOT / "src/graphics/graph2d/message.cpp").read_text(encoding="utf-8")
    pad = menu[menu.index("char ModeSlctPad("):]
    parts = {
        "COSTUMES": section(xbox, "struct XboxFile", "constexpr XboxFile kAnm"),
        "SELECTION": section(xbox, "int MikuPan_IsXboxCostume(", "int MikuPan_XboxCostumeBegin("),
        "INIT": section(menu, "dsp_ms.bm_slct[0] = MikuPan_CostumeInstalled", "\n            }"),
        "UNLOCK": section(menu, "void SetCsrInfoBattleMode()", "\n#endif"),
        "INPUT": section(pad, "    case MS_BATTLE_MODE:", "    case MS_OPTION:"),
        "FONT": section(message, "struct MessageFont\n", "int SetMessageV2_2("),
        "WIDTH": section(message, "int GetStrWidthMain(", "\n#else"),
        "DRAW": section(menu, "static void DspBattleXboxCostume(", "void DspMissionSelect("),
    }
    source = HARNESS
    for key, code in parts.items():
        source = source.replace("// " + key, code)
    return source


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--arm", type=Path)
    parser.add_argument("--baseline-dir", type=Path, help="Pre-change mode_slct.o and mikupan_textoverride.o")
    args = parser.parse_args()
    with tempfile.TemporaryDirectory() as tmp:
        exe = Path(tmp) / "battle"
        cmd = shlex.split(os.environ.get("CXX", "c++"))
        cmd += ["-std=gnu++20", "-O1", "-UNDEBUG", "-DBUILD_EU_VERSION",
                "-idirafter", ROOT / "src", "-idirafter", ROOT / "sdk",
                "-ffunction-sections", "-fdata-sections", "-Wl,--gc-sections"]
        if flags := os.environ.get("MIKUPAN_SANITIZE"):
            cmd += ["-fsanitize=" + flags, "-fno-sanitize-recover=all",
                    "-fno-omit-frame-pointer", "-no-pie"]
        subprocess.run(cmd + ["-x", "c++", "-", "-o", exe], cwd=tmp,
                       input=harness(), text=True, encoding="utf-8", check=True)
        subprocess.run([exe], cwd=ROOT, check=True)
    if args.arm:
        check_bss(args.arm, args.baseline_dir)


HARNESS = r'''
#include <cassert>
#include "typedefs.h"
#define __vita__ 1
#define MIKUPAN_LOGGING_H
void info_log(const char*, ...) {}
#include "mikupan/mikupan_textoverride.cpp"
#include "mikupan/mikupan_i18n.cpp"
#include "mikupan/gameplay/mikupan_cheats.h"
#include "outgame/mode_slct.h"
#include "outgame/btl_mode/btl_mode.h"
#include "graphics/graph2d/str_types.h"
#include "data_eu/msel_sprt.h"
#include "data_eu/font_w_b0_e.h"
#include "data_eu/font_w_b0.h"
#include "data_eu/font_w_b1.h"
#include "data_eu/font_w_b2.h"
#include "data_eu/font_w_b3.h"
#include "data_eu/font_w_b4.h"

MikuPan_Config mikupan_configuration{};
SYS_WRK sys_wrk{};
INGAME_WRK ingame_wrk{};
BTL_MODE_WRK btl_wrk{};
CLEAR_BONUS cribo{};
DSP_M_SLCT_WRK dsp_ms{};
u_char sm_csr_info[2];
u_short *key_now[32];
int imports;
bool Installed(int i) { assert(i >= 0 && i < 9); return imports & (1 << i); }
// COSTUMES
// SELECTION
// UNLOCK
void enter(int saved) {
    dsp_ms = {};
    cribo.costume = saved;
    // INIT
    assert(cribo.costume == saved);
}
void SeStartFix(int,int,int,int,int) {}
int Ana2PadDirCnt(int) { return 0; }
int press(int button) {
    u_short keys[32]{};
    for (int i=0; i<32; ++i) key_now[i] = &keys[i];
    keys[button] = 1;
    u_char bm_slct_num[1] = {4};
    int rtrn = 0;
    switch (MS_BATTLE_MODE) {
        // INPUT
    }
    return rtrn;
}

int MikuPan_GetUiLanguage() { return sys_wrk.language; }
bool MikuPan_ResolveBasePath(const char *path, char *out, size_t n) {
    return snprintf(out, n, "%s", path) < (int)n;
}
u_int MikuPan_GetFileSize(const char *path) { return std::filesystem::file_size(path); }
void MikuPan_ReadFullFile(const char *path, char *out) {
    assert(std::ifstream(path, std::ios::binary).read(out, MikuPan_GetFileSize(path)));
}
#include "mikupan/mikupan_japanese_text.h"
namespace JapaneseText {
Pack pack;
bool Pack::Owns(const uint8_t *) const { return false; }
int Pack::Width(int, int) const { abort(); }
}
constexpr int kLatinGlyphs = JapaneseText::ChineseLatinGlyphs;
void SetFontTex(...) { abort(); }
void SetFontPat(...) { abort(); }
// FONT
// WIDTH
#define SetSprFile(...) ((void)0)
void DispCaption(int,int) {}
std::vector<int> sprites;
void PutChrOne(u_short id, short, short, u_char, u_char, u_char) { sprites.push_back(id); }
std::string drawn;
int SetMessageV2(DISP_STR *s) {
    assert(drawn.empty() && s->st == 0 && s->x_wide == 0);
    int width = GetStrWidth(s->str);
    assert(width > 0 && width <= 186 && s->pos_x == 374 + (186-width)/2);
    assert(s->pos_y == 106 && s->pri == msel_sprt[TM_BM_NORMAL].pri);
    assert(s->r == (dsp_ms.side ? 128 : 64) && s->g == s->r && s->b == s->r);
    assert(s->alpha == (dsp_ms.side ? 100 : 50));
    for (auto p = s->str; *p != 255; ++p) drawn += DecodeGameChar(*p);
    return 0;
}
// DRAW
void draw(int id, int side) {
    dsp_ms = {};
    dsp_ms.side = side;
    dsp_ms.bm_slct[0] = id;
    sprites.clear();
    drawn.clear();
    DspBattleMode(100, 0.5f);
    assert(sprites.at(8) == TM_BM_KAKKO_L && sprites.at(9) == TM_BM_KAKKO_R);
    if (id == 0) assert(sprites.size() == 11 && sprites.back() == TM_BM_NORMAL);
    else if (id < 4) assert(sprites.size() == 12 && sprites[10] == TM_BM_SPECIAL &&
                             sprites[11] == TM_BM_1 + id - 1);
    else assert(sprites.size() == 10);
    assert(drawn.empty() == (id < 4));
}

void check_selection() {
    for (imports = 0; imports < 512; ++imports) {
        for (int last : {1,2,3}) {
            cribo.clear_info = last != 1;
            ingame_wrk.clear_count = last;
            std::vector<int> ids;
            for (int i=0; i<=last; ++i) ids.push_back(i);
            for (int i=0; i<9; ++i) if (imports & (1<<i)) ids.push_back(i+4);
            for (int id=4; id<13; ++id) {
                enter(id);
                assert(dsp_ms.bm_slct[0] == ((imports & (1<<(id-4))) ? id : 0));
            }
            enter(255);
            assert(dsp_ms.bm_slct[0] == 0 && sm_csr_info[1] == last);
            for (size_t i=0; i<ids.size(); ++i) {
                enter(ids[i]);
                assert(dsp_ms.bm_slct[0] == ids[i]);
                press(5); // Edit costume
                press(2);
                assert(cribo.costume == ids[(i+ids.size()-1)%ids.size()]);
                press(3);
                assert(cribo.costume == ids[i]);
                press(3);
                int chosen = ids[(i+1)%ids.size()];
                assert(dsp_ms.bm_slct[0] == chosen && cribo.costume == chosen);
                press(5);
                dsp_ms.csr[1] = 4;
                assert(press(5) && dsp_ms.next_mode == MS_MISSION_SELECT);
                assert(MikuPanCheats::Costume(0, cribo.costume) == chosen);
                assert(MikuPanCheats::Costume(2, cribo.costume) == 1 && cribo.costume == chosen);
            }
        }
    }
}

void check_encoding() {
    u_char bytes[32];
    std::vector<u_char> po;
    assert(!EncodeGameString("Normal (Xbox)", 0, po));
    assert(EncodeGameString("chrr{PAGE}É", 4, po));
    assert((po == std::vector<u_char>{0x81,0x83,255,0x67,255}));
    assert(!MikuPan_EncodePlainText("A", nullptr, 1));
    assert(!MikuPan_EncodePlainText(nullptr, bytes, sizeof(bytes)) && bytes[0] == 255);
    for (const char *bad : {"", " ( ) ", "{PAGE}", "{FF}", "\\n", "A\n", "a\xC3", "\xE2\x80"}) {
        assert(!MikuPan_EncodePlainText(bad, bytes, sizeof(bytes)) && bytes[0] == 255);
    }
    for (size_t cap=0; cap<=4; ++cap) {
        memset(bytes, 42, sizeof(bytes));
        size_t n = MikuPan_EncodePlainText(" A (B) ", bytes, cap);
        assert(bytes[cap] == 42 && n == (cap == 4 ? 3 : 0));
        if (cap) assert(bytes[n] == 255);
        if (n) assert(bytes[0] == 1 && bytes[1] == 0 && bytes[2] == 2);
    }
    for (auto [input, expected] : {
            std::pair{"Normal (Xbox)", "Normal Xbox"}, {"SPÉCIAL (Été)", "SPÉCIAL Été"},
            {"GEBLÜMT (grün)", "GEBLUMT grün"}, {"Città (più)", "Città piu"},
            {"Niña (azúl)", "Niña azúl"}, {"L’été – ça", "L'été - ca"}}) {
        auto n = MikuPan_EncodePlainText(input, bytes, sizeof(bytes));
        assert(n && DecodeGameString({bytes,bytes+n+1}, 0, n+1) == expected);
    }
}

int main() {
    check_selection();
    check_encoding();
    for (int lang=0; lang<5; ++lang) {
        sys_wrk.language = lang;
        int fits = 0;
        for (int id=0; id<13; ++id) {
            for (int side : {0,1}) draw(id, side);
            if (id < 4) continue;
            const char *name = MikuPan_XboxCostumeName(id);
            if (lang) assert(g_translations[lang].count(name));
            u_char buf[32];
            size_t n = MikuPan_EncodePlainText(MikuPan_Translate(name), buf, sizeof(buf));
            assert(n);
            std::string fallback = "Xbox " + std::to_string(id-3);
            if (GetStrWidth(buf) <= 186) {
                assert(drawn == DecodeGameString({buf,buf+n+1}, 0, n+1));
                ++fits;
            } else assert(drawn == fallback);
            if (lang) {
                // Nine W glyphs plus Y occupy exactly 186 px in the EU font.
                g_translations[lang][name] = "WWWWWWWWWY";
                draw(id, 1);
                assert(drawn == "WWWWWWWWWY");
                for (auto bad : {"WWWWWWWWWA", "{PAGE}", "xxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxx"}) {
                    g_translations[lang][name] = bad;
                    draw(id, 1);
                    assert(drawn == fallback);
                }
            }
        }
        assert(fits > 0);
        printf("%s: %d translated names fit, %d short labels\n", kLanguageCode[lang], fits, 9-fits);
    }
}
'''

if __name__ == "__main__":
    main()
