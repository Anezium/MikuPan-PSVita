// Optional argument: the JapaneseText.bin produced from the player's own disc.
#include "mikupan/mikupan_japanese_text.h"
#include "mikupan/rendering/mikupan_font_identity.h"
#include <cassert>
#include <climits>
#include <cstring>
#include <fstream>
#include <iostream>
#include <iterator>

using namespace JapaneseText;

int main(int argc, char **argv)
{
    Pack candidate;
    assert(!candidate.Load({}) && !candidate.Installed());
    candidate.SetFontsReady(true);
    assert(!candidate.Active() && !candidate.Ingame(18, 0).data && !candidate.Event(0, 0).data);
    assert(!candidate.Load(std::vector<uint8_t>(PackSize)));
    uint8_t sample[] = {1, 0xff, 2, 0xff};
    Message pages{sample, sizeof(sample)};
    assert(pages.Pages() == 2 && pages.Page(1) == sample && pages.Page(2) == sample + 2);
    assert(!pages.Page(0) && !pages.Page(3) && !Message{}.Page(1));
    if (argc == 1) return 0;

    std::ifstream input(argv[1], std::ios::binary);
    assert(input);
    std::vector<uint8_t> bytes(std::istreambuf_iterator<char>(input), {});
    assert(bytes.size() == PackSize);
    bytes.back() ^= 1;
    assert(!candidate.Load(bytes));
    bytes.back() ^= 1;
    assert(candidate.Load(bytes) && candidate.Installed());
    assert(!candidate.Load(bytes)); // Never invalidate a pointer held by a dialogue.
    assert(!candidate.Active() && !candidate.Ingame(0, 0).data);
    assert(!candidate.Caption(0));
    MikuPanFonts::Atlases atlases;
    std::string error;
    assert(MikuPanFonts::Decode(candidate.Font(), FontSize, MikuPanFonts::BankTex0, atlases, error));
    for (size_t i = 1; i < atlases.size(); ++i)
        assert(atlases[i].width == 512 && atlases[i].height == 256);
    candidate.SetFontsReady(true);
    assert(candidate.Active() && !candidate.Owns(sample) && !candidate.Owns(candidate.Font()));
    // Simulate each EU language file. Headers and other sheets must survive.
    auto word = [&](size_t p) {
        return uint32_t(bytes[p]) | uint32_t(bytes[p+1]) << 8 |
               uint32_t(bytes[p+2]) << 16 | uint32_t(bytes[p+3]) << 24;
    };
    size_t records = 0;
    for (size_t pos = 442310; pos < bytes.size(); ++records)
    {
        const int file = int(word(pos));
        const size_t offset = word(pos + 4), length = word(pos + 8);
        pos += 12;
        assert(length > 48 && pos + length <= bytes.size());
        std::vector<uint8_t> untouched(offset + length + 8, 0x7e);
        std::memcpy(untouched.data() + offset, bytes.data() + pos, 32);
        auto actual = untouched;
        candidate.ApplyMenuLabels(file, actual.data(), offset + length - 1);
        candidate.ApplyMenuLabels(file + 5, actual.data(), actual.size());
        assert(actual == untouched);
        actual[offset + 24] ^= 1;
        candidate.ApplyMenuLabels(file, actual.data(), actual.size());
        actual[offset + 24] ^= 1;
        assert(actual == untouched);
        auto expected = untouched;
        std::memcpy(expected.data() + offset + 48, bytes.data() + pos + 48, length - 48);
        assert(expected != untouched);
        for (int language = 0; language < 5; ++language)
        {
            actual = untouched;
            candidate.ApplyMenuLabels(file + language, actual.data(), actual.size());
            assert(actual == expected);
        }
        pos += length;
    }
    assert(records == 8);
    assert(!candidate.Caption(-1) && !candidate.Caption(12));
    const int widths[] = {91, 48, 48, 48, 48, 48, 48, 67, 48, 48, 48, 72};
    for (int i = 0; i < 12; ++i)
    {
        auto *text = candidate.Caption(i);
        assert(text && candidate.Owns(text));
        int width = 0;
        int offset = 0;
        while (offset < 7 && text[offset] != 0xff)
        {
            int bank = 1;
            if (text[offset] >= 0xf0) bank = text[offset++] - 0xf0 + 2;
            assert(offset < 7 && bank <= 5 && text[offset] < Glyphs);
            width += candidate.Width(bank, text[offset++]);
        }
        assert(offset < 7 && width == widths[i]);
    }
    assert(candidate.Width(1, 0) == 24 && candidate.Width(1, 63) == 12);
    assert(candidate.Width(2, 39) == 8 && candidate.Width(5, 209) == 24);
    assert(!candidate.Width(0, 0) && !candidate.Width(6, 0) && !candidate.Width(2, 210));
    assert(!candidate.Ingame(-1, 1).data && !candidate.Ingame(53, 1).data);
    assert(!candidate.Ingame(0, -1).data && !candidate.Ingame(0, INT_MAX).data);
    assert(!candidate.Event(-1, 1).data && !candidate.Event(5, 0).data);
    assert(!candidate.Event(1, 0).data && !candidate.Event(2, 32).data);
    assert(!candidate.Ingame(7, 44).data && !candidate.Ingame(20, 40).data);
    assert(!candidate.Ingame(31, 0).data && !candidate.Ingame(32, 0).data);
    auto diary = candidate.Ingame(18, 0);
    assert(diary.Pages() == 2 && candidate.Owns(diary.Page(2)) && !diary.Page(3));
    assert(diary.data + diary.size == candidate.Ingame(18, 1).data);
    assert(candidate.Ingame(20, 39).Pages() > 0);
    auto event = candidate.Event(0, 0);
    auto mask = candidate.Ingame(7, 72);
    assert(event.size > 6 && mask.size > 6 && !std::memcmp(mask.data, event.data, 6));
    assert(candidate.Owns(event.data + 6));

    int ingame = 0, events = 0, documentPages = 0;
    for (int id = 0; id < 512; ++id)
    {
        for (int bank = 0; bank < IngameBanks; ++bank)
        {
            auto msg = candidate.Ingame(bank, id);
            if (!msg.data) continue;
            ++ingame;
            assert(candidate.Owns(msg.data) && candidate.Owns(msg.data + msg.size - 1));
            if (bank >= 18 && bank <= 20)
            {
                documentPages += msg.Pages();
                for (int n = 1; n <= msg.Pages(); ++n) assert(candidate.Owns(msg.Page(n)));
                assert(!msg.Page(msg.Pages() + 1));
            }
        }
        for (int map = 0; map < MapCount; ++map)
        {
            auto msg = candidate.Event(map, id);
            if (!msg.data) continue;
            ++events;
            assert(msg.size > 6 && candidate.Owns(msg.data + 6));
        }
    }
    assert(ingame == 2127 && events == 226 && documentPages == 235);
    std::cout << ingame << " in-game entries, " << events << " event entries, "
              << documentPages << " file pages\n";
    candidate.FontFailure();
    assert(!candidate.Caption(0));
    assert(!candidate.Owns(diary.data) && !candidate.Ingame(18, 0).data);
    assert(candidate.FontFailed() && !candidate.Event(0, 0).data);
    candidate.SetFontsReady(true);
    assert(!candidate.FontFailed() && candidate.Event(0, 0).data == event.data);
}
