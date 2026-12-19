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
constexpr char Digest[] = "c0332fc5080ebfcf9a8e94e955b69a89debc13e25b2a2a5c293ce28298d582a1";
constexpr size_t Widths = 8;
constexpr size_t FontOffset = Widths + 5 * Glyphs;
constexpr size_t Directory = FontOffset + FontSize;

uint32_t Word(const uint8_t *p)
{
    return uint32_t(p[0]) | uint32_t(p[1]) << 8 | uint32_t(p[2]) << 16 | uint32_t(p[3]) << 24;
}
}

bool Pack::Load(std::vector<uint8_t> bytes)
{
    if (Installed() || bytes.size() != PackSize || std::memcmp(bytes.data(), "PZJPTX01", 8) ||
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
    const auto offset = reinterpret_cast<uintptr_t>(p) - reinterpret_cast<uintptr_t>(storage.data());
    return offset >= Word(storage.data() + Directory + 4 * (IngameBanks + MapCount)) &&
           offset < storage.size();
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
    if (start >= stop || stop > storage.size() || storage[stop - 1] != 0xff) return {};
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
