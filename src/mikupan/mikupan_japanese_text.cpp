#include "mikupan_japanese_text.h"
#include "mikupan/rendering/mikupan_font_identity.h"
#include <algorithm>
#include <cstring>
#include <utility>

MIKUPAN_NAMESPACE_BEGIN
namespace JapaneseText
{
Pack pack;

namespace
{
// tools/make_japanese_text.py emits a deterministic pack for SLPS-25074.
// Only that exact pack has been verified against the EU bytecode interpreter.
constexpr char Digest[] = "7a1b5019506622da4406a068dc920dc69a9e304d3b843d490149dd5921fa10ad";
constexpr size_t TextEnd = 442310; // The remaining records are menu pictures.
constexpr size_t Widths = 8;
constexpr size_t FontOffset = Widths + 5 * Glyphs;
constexpr size_t Directory = FontOffset + FontSize;

// The EU control strip has no equivalent texture on the Japanese disc.
// Short translations in the disc font's glyph order, starting at MNU_GRB_CAP_MENU.
uint8_t captions[][7] = {
    {152, 140, 180, 0xf0, 26, 0xff}, // メニュー
    {0xf2, 98, 0xf0, 80, 0xff},      // 移動
    {0xf1, 166, 113, 0xff},          // 戻る
    {0xf1, 48, 0xf0, 125, 0xff},     // 使用
    {0xf1, 168, 200, 0xff},          // 選ぶ
    {0xf1, 149, 105, 0xff},          // 進む
    {0xf1, 73, 0xf1, 3, 0xff},       // 拡大
    {161, 182, 126, 0xff},           // ロック
    // PL_SMAP uses a different texture layout in Japan. The four labels
    // below follow the Japanese map, in the order of the EU MAP_FNT sprites.
    {0xf1, 73, 0xf2, 147, 0xff},            // 拡縮
    {0xf2, 98, 0xf0, 80, 0xff},             // 移動
    {0xf1, 111, 0xf1, 112, 0xff},           // 切替
    {0xf1, 57, 0xf1, 115, 0xf0, 183, 0xff}, // 現在地
};

uint32_t Word(const uint8_t *p)
{
    return uint32_t(p[0]) | uint32_t(p[1]) << 8 | uint32_t(p[2]) << 16 | uint32_t(p[3]) << 24;
}
}

bool Pack::Load(std::vector<uint8_t> bytes)
{
    if (Installed() || bytes.size() != PackSize || std::memcmp(bytes.data(), "PZJPTX02", 8) ||
        MikuPanFonts::HashBytes(bytes.data(), bytes.size()) != Digest)
        return false;
    storage = std::move(bytes);
    return true;
}

const uint8_t *Pack::Font() const
{
    return Installed() ? storage.data() + FontOffset : nullptr;
}

bool Pack::Owns(const uint8_t *p) const
{
    if (!active) return false;
    if (reinterpret_cast<uintptr_t>(p) - reinterpret_cast<uintptr_t>(captions) < sizeof(captions))
        return true;
    const auto offset = reinterpret_cast<uintptr_t>(p) - reinterpret_cast<uintptr_t>(storage.data());
    return offset >= Word(storage.data() + Directory + 4 * (IngameBanks + MapCount)) &&
           offset < TextEnd;
}

uint8_t *Pack::Caption(int index) const
{
    if (!active || index < 0 || size_t(index) >= sizeof(captions) / sizeof(captions[0])) return nullptr;
    return captions[index];
}

void Pack::ApplyMenuLabels(int file, uint8_t *bytes, size_t size) const
{
    if (!active || !bytes || file < 178 || file > 234) return;
    // Work on the in-memory file before the texture baker's stamps are
    // applied. Only copy texels and palette. EU offsets, header, texture ID
    // and the caption sheet that only exists in Europe all stay intact.
    constexpr size_t HeaderSize = 48;
    size_t pos = TextEnd;
    while (storage.size() - pos >= 12)
    {
        const auto *record = storage.data() + pos;
        const uint32_t first = Word(record);
        const size_t offset = Word(record + 4), length = Word(record + 8);
        pos += 12;
        if (length <= HeaderSize || length > storage.size() - pos) return;
        const auto *picture = storage.data() + pos;
        if (uint32_t(file) - first < 5 && offset <= size && length <= size - offset &&
            std::memcmp(bytes + offset, picture, 32) == 0)
        {
            std::memcpy(bytes + offset + HeaderSize, picture + HeaderSize, length - HeaderSize);
        }
        pos += length;
    }
}

int Pack::Width(int bank, int glyph) const
{
    if (!active || bank < 1 || bank > 5 || glyph < 0 || glyph >= Glyphs) return 0;
    return storage[Widths + (bank - 1) * Glyphs + glyph];
}

Message Pack::Lookup(int bank, int number)
{
    if (!active || number < 0) return {};
    const auto *dir = storage.data() + Directory + bank * 4;
    const uint32_t begin = Word(dir), end = Word(dir + 4);
    if (end > storage.size() || begin + 4 > end || uint32_t(number) >= (end - begin - 4) / 4)
        return {};
    const auto *index = storage.data() + begin + number * 4;
    const uint32_t start = Word(index), stop = Word(index + 4);
    if (start >= stop || stop > TextEnd || storage[stop - 1] != 0xff) return {};
    return {storage.data() + start, stop - start};
}

Message Pack::Ingame(int category, int number)
{
    if (category < 0 || category >= IngameBanks) return {};
    return Lookup(category, number);
}

Message Pack::Event(int map, int number)
{
    if (map < 0 || map >= MapCount) return {};
    return Lookup(IngameBanks + map, number);
}

int Message::Pages() const
{
    return data ? int(std::count(data, data + size, uint8_t(0xff))) : 0;
}

uint8_t *Message::Page(int number) const
{
    if (!data || number < 1) return nullptr;
    auto *start = data;
    auto *end = data + size;
    while (--number)
    {
        auto *separator = std::find(start, end, uint8_t(0xff));
        if (separator == end || separator + 1 == end) return nullptr;
        start = separator + 1;
    }
    return start;
}
}
MIKUPAN_NAMESPACE_END
