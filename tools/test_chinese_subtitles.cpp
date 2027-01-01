// Host fixtures for the real subtitle dispatcher, message renderer and pack.
#include "graphics/graph2d/subtitles.cpp"
#include "graphics/graph2d/sprt.h"
#include "mc/mc_main.h"
#include "mikupan/mikupan_japanese_text.h"
#include "mikupan/rendering/mikupan_font_identity.h"

#include <cassert>
#include <cstdio>
#include <fstream>
#include <iterator>
#include <vector>

namespace expected {
#include "data_eu/subtitles_zh_hans.h"
}

SYS_WRK sys_wrk{};
INGAME_WRK ingame_wrk{};
PLYR_WRK plyr_wrk{};
ADPCM_MAP adpcm_map{};
MC_CTRL mc_ctrl{};
u_short *key_now[32]{};
Q_WORDDATA packets[8192]{};
Q_WORDDATA *mpbuf = packets;
int nmdpkt, nmdpri, draw_mpri[1024][2];
u_char g_bInterlace;

static bool english_ready, trace, pack_font;
static int lookups, sends, atlas;
struct Draw {
    DISP_SPRT sprite;
    int bank;
    bool translated;
    float scale;
};
static std::vector<Draw> draws;

bool MikuPan_Undub_IsJapaneseEntry(int) { return false; }
int MikuPan_EnglishSubtitlesReady() { return english_ready; }
int64_t GetIngameMSGAddr(u_char type, int id)
{
    assert(type == 53);
    ++lookups;
    static u_char space[] = {0, 0xff};
    static u_char eu[] = {1, 0xf0, 2, 0xf1, 3, 0xfd, 5, 6, 7, 0xf2, 4, 0xfe, 0xf3, 5, 0xff};
    eu[0] = sys_wrk.language + 1;
    return reinterpret_cast<int64_t>(id == 201 || id == 229 ? space : eu);
}

void MikuPan_BeginLate2DOverlayQueue() {}
void MikuPan_EndLate2DOverlayQueue() {}
sceDmaChan *sceDmaGetChan(int) { return nullptr; }
void sceDmaSend(sceDmaChan *, void *) { ++sends; }
int sceDmaSync(sceDmaChan *, int, int) { return 0; }
int sceGsSyncPath(int, u_short) { return 0; }

void MikuPan_SetFontTexture(int bank, bool translated)
{
    atlas = bank;
    pack_font = translated;
    if (trace) std::printf("texture %d %d\n", bank, translated);
}
void MikuPan_Render2DMessage(DISP_SPRT *s, float scale)
{
    draws.push_back({*s, atlas, pack_font, scale});
    if (trace)
        std::printf("draw %a %a %u %u %u %u %u %d %d %d %d %a\n", s->x, s->y,
                    s->z, s->u, s->v, s->w, s->h, s->r, s->g, s->b, s->alpha, scale);
}

static void reset()
{
    draws.clear();
    lookups = sends = nmdpkt = nmdpri = 0;
    InitSubtitlesSys();
}

static void fallback()
{
    for (int language = 0; language < 5; ++language) {
        sys_wrk.language = language;
        reset();
        english_ready = false;
        SetMovieSubtitles(0, 5, false);
        MakeMovMes();
        assert(draws.size() == (language ? 5 : 0) && sends == (language ? 1 : 0));
        english_ready = true;
        SetMovieSubtitles(0, 5, false);
        SetSubtitlesFromSource(2, 0, 116 * 2, 1880);
        SetSubtitlesFromSource(2, 0, 257 * 2, 1880);
        SetSubtitlesFromSource(3, 2039, 0, 2039);
        SetSubtitles(1, 63, 480 * 2);
        assert(lookups >= 5);
        for (const auto &d : draws) assert(!d.translated && d.scale == 1.0f);
    }
}

using JapaneseText::pack;
static MikuPanFonts::Atlases atlases;

static void verify(int id, int y = 354, int color = 255, int alpha = 128)
{
    assert(!lookups);
    const int offset = expected::ChineseSubtitleOffsets[id];
    assert(offset != 0xffff);
    const auto *p = expected::ChineseSubtitleBytes + offset;
    const auto *actual = pack.ChineseSubtitle(id);
    assert(actual && pack.Owns(actual) && *actual == *p);
    size_t index = 0;
    for (;;) {
        int width = 0;
        const auto first = index;
        while (*p != 0xfe && *p != 0xff) {
            assert(p < std::end(expected::ChineseSubtitleBytes));
            int glyph = *p++, bank = 1;
            if (glyph >= 0xf0) {
                assert(glyph <= 0xf4);
                bank = glyph - 0xf0 + 2;
                glyph = *p++;
            }
            const int advance = pack.Width(bank, glyph);
            assert(advance > 0 && advance <= 24);
            const bool han = pack.IsChineseGlyph(bank, glyph);
            int page = bank, top = 0;
            if (han) assert(JapaneseText::ResolveChineseGlyphCell(bank, glyph, page, top));
            const int size = han ? 20 : 24, columns = han ? 25 : 21;
            const auto &d = draws.at(index++);
            const auto &s = d.sprite;
            assert(d.translated && d.bank == page && d.scale == (han ? 0.9f : 1.f));
            assert(s.w == size && s.h == size && s.u == glyph % columns * size);
            assert(s.v == top + glyph / columns * size);
            assert(s.r == color && s.g == color && s.b == color && s.alpha == alpha);
            assert(s.y == y && s.x - width == draws[first].sprite.x);
#ifdef REAL_PACK
            const auto &image = atlases[page];
            assert(s.u + size <= image.width && s.v + size <= image.height);
            bool ink = false;
            for (int dy = 0; dy < size; ++dy)
                for (int dx = 0; dx < size; ++dx) {
                    const auto pixel = ((s.v + dy) * image.width + s.u + dx) * 4;
                    ink |= image.rgba[pixel] && image.rgba[pixel + 3];
                }
            assert(ink || (bank == 1 && glyph == 0));
#endif
            width += advance;
        }
        assert(width <= 640);
        if (index != first) assert(draws[first].sprite.x == 320 - width / 2);
        if (*p++ == 0xff) break;
        y += 24;
    }
    assert(draws.size() == index);
}

int main(int argc, char **argv)
{
    sys_wrk.pal_disp_mode = 1;
    ingame_wrk.mode = 1;
    trace = true;
    fallback();
    trace = false;
    if (argc == 1) return 0; // Emit only the European reference trace.
    std::ifstream file(argv[1], std::ios::binary);
    assert(file.good());
    std::vector<uint8_t> bytes(std::istreambuf_iterator<char>{file}, {});
    assert(bytes.size() == JapaneseText::ChinesePackSize);
    bytes.back() ^= 1;
    assert(!pack.LoadChinese(bytes));
    fallback();
    bytes.back() ^= 1;
    assert(pack.LoadChinese(std::move(bytes)));
    assert(!pack.ChineseSubtitle(1));
    fallback();
#ifdef REAL_PACK
    std::string error;
    assert(MikuPanFonts::Decode(pack.Font(), JapaneseText::FontSize,
                                MikuPanFonts::BankTex0, atlases, error));
#endif
    pack.SetFontsReady(true);
    assert(pack.ActiveChinese());
    assert(!pack.ChineseSubtitle(-1) && !pack.ChineseSubtitle(271));
    // The movie already shows this date in English on the first subtitle line.
    assert(pack.ChineseSubtitle(16)[0] == 0xfe);
    u_short pressed = 1, released = 0;
    key_now[8] = &pressed;
    key_now[9] = key_now[11] = &released;
    english_ready = false;
    for (int language = 0; language < 5; ++language) {
        sys_wrk.language = language;
        reset();
        SetMovieSubtitles(0, 5, false);
        MakeMovMes();
        assert(sends == 1 && !draws.empty());
        verify(1);
        reset(); SetMovieSubtitles(40, 26, true); verify(58);
        // The opening date goes below the English one in the EU movie. The
        // Japanese movie already shows it in characters Chinese players read.
        reset(); SetMovieSubtitles(0, 1340, false); verify(16);
        reset(); SetMovieSubtitles(0, 1340, true); assert(draws.empty());
        reset(); SetSubtitles(0, 18, 995); verify(36);
        reset(); SetSubtitlesFromSource(1, 63, 640 * 2, 1907); verify(179, 342, 80);
        reset(); SetSubtitlesFromSource(2, 0, 0, 1880); verify(199);
        reset(); SetSubtitlesFromSource(2, 0, 78 * 2, 1880); assert(draws.empty());
        reset(); SetSubtitlesFromSource(2, 0, 116 * 2, 1880); verify(200);
        reset(); SetSubtitlesFromSource(2, 0, 257 * 2, 1880); verify(201);
        reset(); SetSubtitlesFromSource(3, 2039, 0, 2039); verify(229, 354, 80, 4);
        reset(); SetSubtitlesFromSource(4, 1861, 0, 1861); verify(237, 32, 80, 4);
        reset(); SetSubtitlesFromSource(5, 1986, 0, 1986); verify(253, 354, 80, 4);
        reset(); SetSubtitles(0, 75, 25); verify(86, 354, 255, 8);
        reset(); SetSubtitles(0, 75, 60); verify(86);
        draws.clear(); SetSubtitles(0, 75, 84); verify(86, 354, 255, 120);
        reset(); DispNowFrame(0, 234);
        assert(draws.size() == 13);
        ContSubtitlesTime(1, 200);
        assert(draws.size() == 24);
        for (const auto &d : draws) assert(!d.translated);
    }

    // Isolate each cue from its neighbours to verify both packet paths, even
    // for line breaks, intentional blanks and IDs outside the timeline.
    SUBTITLES single[] = {{0, 0, 60, 0}, {-1, 0, 0, 0}};
    const auto original = subtitles_mov_list[0];
    subtitles_mov_list[0] = single;
    for (int path : {0, 1}) {
        subtitles_dat[0].path = path;
        for (int id = 0; id <= 270; ++id) {
            single[0].mesno = id;
            reset();
            SetSubtitles(0, 0, 10);
            if (expected::ChineseSubtitleOffsets[id] == 0xffff)
                assert(draws.empty() && !lookups);
            else
                verify(id);
        }
    }
    subtitles_mov_list[0] = original;
    pack.FontFailure();
    assert(!pack.ChineseSubtitle(1));
    fallback();
}
