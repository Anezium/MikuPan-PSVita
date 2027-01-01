#pragma once
#include "mikupan/mikupan_region.h"
#include <cstddef>
#include <cstdint>
#include <vector>

MIKUPAN_NAMESPACE_BEGIN

namespace JapaneseText
{
constexpr char Filename[] = "JapaneseText.bin";
constexpr size_t PackSize = 662118;
constexpr char ChineseFilename[] = "ChineseText.bin";
constexpr size_t ChinesePackSize = 642943;
constexpr size_t FontSize = 346432;
constexpr int Glyphs = 210;
constexpr int ChineseCellSize = 20;
constexpr int ChineseColumns = 25;
constexpr int ChineseLatinRows = 4;
constexpr int ChineseLatinCellSize = 24;
constexpr int ChineseLatinColumns = 21;
constexpr int ChineseLatinGlyphs = ChineseLatinRows * ChineseLatinColumns;
constexpr int ChineseDrawSize = 18;
constexpr int IngameBanks = 53; // EU 53 is the timed subtitle track and has no JP/CN counterpart.
constexpr int MapCount = 5;

inline bool ResolveChineseGlyphCell(int bank, int &glyph, int &atlas_bank, int &atlas_y)
{
    constexpr int first_page_han = 8 * ChineseColumns;
    constexpr int page_han = 12 * ChineseColumns;
    const int number = bank == 1 ? glyph : 0xf0 + (bank - 2) * 256 + glyph;
    glyph = number - ChineseLatinGlyphs;
    atlas_bank = 1;
    atlas_y = ChineseLatinRows * ChineseLatinCellSize;
    if (glyph >= first_page_han)
    {
        glyph -= first_page_han;
        atlas_bank = 2 + glyph / page_han;
        glyph %= page_han;
        atlas_y = 0;
    }
    return glyph >= 0 && atlas_bank < 6;
}

struct Message
{
    uint8_t *data = nullptr;
    size_t size = 0;
    int Pages() const;
    uint8_t *Page(int number) const;
};

// Load once. The engine retains pointers into messages between frames and
// through button waits. A setting change takes effect on the next launch.
class Pack
{
public:
    static bool IsValidJapanese(const uint8_t *data, size_t size);
    static bool IsValidChinese(const uint8_t *data, size_t size);

    bool Load(std::vector<uint8_t> bytes);
    bool LoadChinese(std::vector<uint8_t> bytes);
    bool Installed() const { return !storage.empty(); }
    void SetAvailable(bool japanese, bool chinese)
    {
        japaneseAvailable = japanese;
        chineseAvailable = chinese;
    }
    bool JapaneseAvailable() const { return japaneseAvailable || (Installed() && !chinese); }
    bool ChineseAvailable() const { return chineseAvailable || (Installed() && chinese); }
    const uint8_t *Font() const;
    void SetFontsReady(bool ready)
    {
        active = ready && Installed();
        if (active) fontFailed = false;
    }
    void FontFailure() { active = false; fontFailed = true; }
    bool FontFailed() const { return fontFailed; }
    bool Active() const { return active; }
    bool ActiveJapanese() const { return active && !chinese; }
    bool ActiveChinese() const { return active && chinese; }
    bool IsChinese() const { return active && chinese; }
    bool IsChineseGlyph(int bank, int glyph) const;
    bool Owns(const uint8_t *p) const;
    int Width(int bank, int glyph) const;
    Message Ingame(int category, int number);
    Message Event(int map, int number);
#ifdef BUILD_EU_VERSION
    const uint8_t *ChineseSubtitle(int id) const;
#endif
    uint8_t *Caption(int index) const;
    uint8_t *MechanismActivated() const;
    uint8_t *CopyScratch(const uint8_t *src, size_t len);
    void ApplyMenuLabels(int file, uint8_t *bytes, size_t size) const;

private:
    Message Lookup(int bank, int number);
    std::vector<uint8_t> storage;
    size_t textEnd = 0;
    bool chinese = false;
    bool japaneseAvailable = false;
    bool chineseAvailable = false;
    bool active = false;
    bool fontFailed = false;
};

extern Pack pack;
}

MIKUPAN_NAMESPACE_END
