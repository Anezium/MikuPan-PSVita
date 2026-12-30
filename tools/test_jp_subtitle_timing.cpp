// Standalone host fixtures for the real EU subtitle dispatcher and cue tables.
// Run with tools/test_jp_subtitle_timing.sh.
#include "common.h"
#include "enums.h"
#include "typedefs.h"
#include "graphics/graph2d/message.h"
#include "graphics/graph2d/subtitles.h"
#include "ingame/menu/ig_menu.h"
#include "main/glob.h"
#include "mikupan/io/mikupan_undub.h"
#include "mikupan/mikupan_textoverride.h"
#include "mikupan/rendering/mikupan_renderer.h"
#include "os/eeiop/adpcm/ea_ctrl.h"
#include "sce/libdma.h"
#include "sce/libgraph.h"

#include <array>
#include <cassert>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

namespace
{
int japanese_entry = -1;
std::array<u_char, 271> text_bank;
bool english_ready = true;
int missing_message = -1;
constexpr int translated_play = 1000;
std::vector<int> drawn;

template <typename Draw>
void Expect(int expected, Draw draw)
{
    drawn.clear();
    draw();
    if (expected < 0 ? !drawn.empty() : drawn != std::vector<int>{expected})
    {
        std::fprintf(stderr, "Expected message %d, saw", expected);
        for (int id : drawn)
        {
            std::fprintf(stderr, " %d", id);
        }
        std::fputc('\n', stderr);
        std::exit(1);
    }
}

void ExpectVoice(int type, int key, unsigned tick, int expected)
{
    subtitles_sys.cnt = tick * 2;
    Expect(expected, [=] { SetSubtitlesNCntOne(type, key); });
}

void ExpectTape(unsigned tick, int expected)
{
    subtitles_sys.cnt = tick * 2;
    Expect(expected, [] { SetSubtitlesNCnt(1, 63); });
}
}

// Stub media provenance and the display sink only. The dispatcher, clocks,
// selector lists, lifecycle and both timing banks are the production code.
SYS_WRK sys_wrk{};
INGAME_WRK ingame_wrk{};
PLYR_WRK plyr_wrk{};
ADPCM_MAP adpcm_map{};
u_short *key_now[32]{};
Q_WORDDATA *mpbuf = nullptr;
int nmdpkt = 0;
int nmdpri = 0;

bool MikuPan_Undub_IsJapaneseEntry(int file_no)
{
    return file_no >= 0 && file_no == japanese_entry;
}

int MikuPan_EnglishSubtitlesReady(void) { return english_ready; }
int64_t GetIngameMSGAddr(u_char type, int msg_no)
{
    assert(type == 53);
    if (msg_no == missing_message) return 0;
    return reinterpret_cast<int64_t>(&text_bank.at(msg_no));
}
void CopyStrDToStr(DISP_STR *out, STR_DAT *) { *out = {}; }
int SetMessageMov(int, int, DISP_STR *str)
{
    const auto p = reinterpret_cast<uintptr_t>(str->str);
    const auto bank = reinterpret_cast<uintptr_t>(text_bank.data());
    if (p >= bank && p - bank < text_bank.size())
        drawn.push_back(static_cast<int>(p - bank));
    else
    {
        std::string decoded;
        for (int i = 0; i < 16 && str->str[i] != 0xff; ++i)
        {
            const auto c = str->str[i];
            if (c == 0x64) decoded += "¡";
            else if (c == 0x97) decoded += '!';
            else if (c == 0) decoded += ' ';
            else if (c <= 26) decoded += char('A' + c - 1);
            else decoded += char('a' + c - 27);
        }
        assert(decoded == "¡Juega conmigo!" && str->str[15] == 0xff);
        drawn.push_back(translated_play);
    }
    return 0;
}
void MesPacketEnd() {}
void MikuPan_BeginLate2DOverlayQueue() {}
void MikuPan_EndLate2DOverlayQueue() {}
sceDmaChan *sceDmaGetChan(int) { return nullptr; }
void sceDmaSend(sceDmaChan *, void *) {}
int sceDmaSync(sceDmaChan *, int, int) { return 0; }
int sceGsSyncPath(int, u_short) { return 0; }

int main()
{
    sys_wrk.language = 1;
    sys_wrk.pal_disp_mode = 1;
    ingame_wrk.mode = 1;
    InitSubtitlesSys();

    // Red Tape 3. In/out are inclusive/exclusive on both tracks.
    adpcm_map.tape.para.file_no = 1907;
    ExpectTape(479, -1);
    ExpectTape(480, 179);
    ExpectTape(539, 179);
    ExpectTape(540, -1);
    japanese_entry = 1907;
    ExpectTape(0, 175);
    ExpectTape(212, 175);
    ExpectTape(213, -1);
    ExpectTape(222, 176); // A below-threshold proposal is still in the JP bank.
    ExpectTape(639, -1);
    ExpectTape(640, 179);
    ExpectTape(696, 179);
    ExpectTape(697, -1);
    adpcm_map.tape.para.file_no = 1908;
    ExpectTape(480, 179); // Another entry is playing, even with undub mounted.

    // Mafuyu uses the entry in the playback request, not table index 0.
    adpcm_map.event.para.file_no = 1880;
    ExpectVoice(2, 0, 0, -1);
    japanese_entry = 1880;
    ExpectVoice(2, 0, 0, 199);
    Expect(199, [] { CallSubtitles(); }); // Voice source persists across ticks.
    ExpectVoice(2, 0, 335, -1);
    assert(!subtitles_sys.flg); // The last JP out tick stops the track.

    // Auto ghost, ghost death and priest take the archive entry as selector.
    ExpectVoice(3, 2039, 0, -1);
    japanese_entry = 2039;
    ExpectVoice(3, 2039, 0, 229);
    ExpectVoice(3, 2039, 28, -1);
    japanese_entry = 2060;
    ExpectVoice(3, 2060, 0, 216);
    japanese_entry = -1;
    ExpectVoice(3, 2060, 25, 216);
    ExpectVoice(4, 1861, 0, -1);
    japanese_entry = 1861;
    ExpectVoice(4, 1861, 0, 237);
    ExpectVoice(5, 1986, 0, -1);
    japanese_entry = 1986;
    ExpectVoice(5, 1986, 0, 253);
    ExpectVoice(5, 1986, 133, -1);

    // SCN2050, EU fallback, alternate intro, localized staff roll, realtime.
    Expect(-1, [] { SetMovieSubtitles(40, 26, false); });
    Expect(58, [] { SetMovieSubtitles(40, 50, false); });
    Expect(58, [] { SetMovieSubtitles(40, 26, true); });
    Expect(60, [] { SetMovieSubtitles(40, 721, true); });
    Expect(-1, [] { SetMovieSubtitles(40, 722, true); });
    Expect(1, [] { SetMovieSubtitles(98, 0, true); });
    Expect(-1, [] { SetMovieSubtitles(96, 48, false); });
    Expect(-1, [] { SetSubtitles(0, 18, 994); });
    Expect(36, [] { SetSubtitles(0, 18, 995); });
    // At resolution 2 both ticks see the same SCN frame. IG3's voice
    // dispatcher must not advance the scene cue a second time.
    InitSubtitlesSys();
    const auto scene_tick = [](int no, unsigned frame) {
        SetSubtitles(0, no, frame);
        MakeMovMes();
        CallSubtitles();
        CheckSubtitlesFlag();
    };
    for (int tick = 0; tick < 2; ++tick) {
        Expect(44, [&] { scene_tick(24, 490); });
        assert(subtitles_sys.alp == 128 && !subtitles_sys.cnt);
    }
    Expect(-1, [&] { scene_tick(24, 640); });
    assert(!subtitles_sys.alp);
    // Exercise the same type-0 dispatcher with a bank entry carrying
    // the 0x20 fade attribute. The EU scene 1250 entries use hard cuts.
    for (int tick = 1; tick <= 2; ++tick) {
        Expect(86, [&] { scene_tick(75, 25); });
        assert(subtitles_sys.alp == tick * 8);
    }
    Expect(86, [&] { scene_tick(75, 60); });
    for (int tick = 1; tick <= 2; ++tick) {
        Expect(86, [&] { scene_tick(75, 84); });
        assert(subtitles_sys.alp == 128 - tick * 8);
    }
    InitSubtitlesSys();
    sys_wrk.pal_disp_mode = 0;
    Expect(-1, [] { SetMovieSubtitles(40, 41, false); });
    Expect(58, [] { SetMovieSubtitles(40, 42, false); });
    Expect(58, [] { SetMovieSubtitles(40, 41, true); });

    // Both EU video modes and all five language selections use the same
    // Japanese movie times. A missing English bank only affects English.
    for (int language = 0; language < 5; ++language)
    {
        sys_wrk.language = language;
        sys_wrk.pal_disp_mode = 1;
        english_ready = false;
        Expect(language ? 58 : -1, [] { SetMovieSubtitles(40, 26, true); });
        english_ready = true;
        Expect(58, [] { SetMovieSubtitles(40, 26, true); });
        sys_wrk.pal_disp_mode = 0;
        Expect(58, [] { SetMovieSubtitles(40, 41, true); });
        sys_wrk.pal_disp_mode = 1;
        // Simulate the single-space placeholders in the EU files.
        text_bank.fill(1);
        text_bank[201] = text_bank[229] = 0;
        text_bank[202] = text_bank[230] = 0xff;
        const bool merged = language == LANG_SPANISH || language == LANG_ITALIEN;
        japanese_entry = 1880;
        ExpectVoice(2, 0, 0, 199);
        ExpectVoice(2, 0, 78, merged ? 199 : -1);
        ExpectVoice(2, 0, 116, merged ? 199 : 200);
        ExpectVoice(2, 0, 222, merged ? 199 : 200);
        ExpectVoice(2, 0, 223, -1);
        ExpectVoice(2, 0, 257, merged ? 200 : 201);
        ExpectVoice(2, 0, 334, merged ? 200 : 201);
        ExpectVoice(2, 0, 335, -1);
        assert(!subtitles_sys.flg);
        // Custom text with three lines must retain three timing windows.
        text_bank[201] = 1;
        ExpectVoice(2, 0, 116, 200);
        ExpectVoice(2, 0, 257, 201);
        japanese_entry = -1;
        ExpectVoice(2, 0, 40, 199);
        ExpectVoice(3, 2039, 25, 229);
        japanese_entry = 2039;
        ExpectVoice(3, 2039, 0, language == LANG_SPANISH ? translated_play : 229);
        text_bank[229] = 1;
        ExpectVoice(3, 2039, 0, 229);
        missing_message = 229;
        ExpectVoice(3, 2039, 0, -1);
        missing_message = -1;
    }
    std::puts("Japanese subtitle timing tests passed for all five EU languages");
}
