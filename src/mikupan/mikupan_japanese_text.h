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
constexpr size_t FontSize = 346432;
constexpr int Glyphs = 210;
constexpr int IngameBanks = 53; // EU 53 is the timed subtitle track and has no JP counterpart.
constexpr int MapCount = 5;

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
    bool Load(std::vector<uint8_t> bytes);
    bool Installed() const { return !storage.empty(); }
    const uint8_t *Font() const;
    void SetFontsReady(bool ready)
    {
        active = ready && Installed();
        if (active) fontFailed = false;
    }
    void FontFailure() { active = false; fontFailed = true; }
    bool FontFailed() const { return fontFailed; }
    bool Active() const { return active; }
    bool Owns(const uint8_t *p) const;
    int Width(int bank, int glyph) const;
    Message Ingame(int category, int number);
    Message Event(int map, int number);
    uint8_t *Caption(int index) const;
    void ApplyMenuLabels(int file, uint8_t *bytes, size_t size) const;

private:
    Message Lookup(int bank, int number);
    std::vector<uint8_t> storage;
    bool active = false;
    bool fontFailed = false;
};

extern Pack pack;
}

MIKUPAN_NAMESPACE_END
