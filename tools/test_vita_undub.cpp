// SPDX-License-Identifier: AGPL-3.0-only
// Exercise the Vita folder picker and stream code on a host with SDL3.
// test_vita_undub.py supplies small, distinct sectors for each disc and
// starts a new process for each launch. Only the settings store, logs,
// EU base path and number of entries are stand-ins.
#include <SDL3/SDL.h>
#include <array>
#include <cassert>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <set>
#include <string>
#include <vector>

#ifdef MIKUPAN_COMPACT_DATA
#include "mikupan/io/mikupan_compact.h"
#include "mikupan/bake/mikupan_bake_format.h"
#endif
#include "mikupan/io/mikupan_undub.h"
#include "mikupan/io/mikupan_undub_data.h"

struct Selection {
    int undub_enabled;
    char undub_disc_path[512];
} mikupan_configuration{};

int GetFileNameCount() { return 2169; }
std::string MikuPan_GetGameDataPath(const char *file)
{
#ifdef MIKUPAN_COMPACT_DATA
    return MikuPanCompact::DataPath("ux0:data/MikuPan", file);
#else
    return std::string("ux0:data/MikuPan/") + file;
#endif
}

SDL_IOStream *MikuPan_OpenStream(const char *path)
{
#ifdef MIKUPAN_COMPACT_DATA
    if (MikuPanCompact::IsMovie(path))
        return MikuPanCompact::OpenMovie(path);
    if (MikuPanCompact::IsArchive(path))
        return MikuPanCompact::OpenArchive(path);
#endif
    return SDL_IOFromFile(path, "rb");
}

bool MikuPan_SaveConfiguration(void *)
{
    std::ofstream out("selection", std::ios::binary);
    out.write(reinterpret_cast<const char *>(&mikupan_configuration), sizeof(Selection));
    out.close();
    return out.good();
}

// Select the Vita picker only after including the host SDL headers.
#define __vita__ 1
#include "mikupan/io/mikupan_undub.cpp"
#include "movies.inc"

using Bytes = std::vector<uint8_t>;

static Bytes readRange(SDL_IOStream *io, uint64_t at, size_t count)
{
    assert(io && SDL_SeekIO(io, at, SDL_IO_SEEK_SET) == static_cast<Sint64>(at));
    Bytes data(count);
    assert(SDL_ReadIO(io, data.data(), count) == count);
    return data;
}

static void checkArchive()
{
    auto *hd = MikuPan_Undub_OpenStream(MikuPan_Undub_GetDataPath("IMG_HD.BIN"));
    auto *bd = MikuPan_Undub_OpenStream(MikuPan_Undub_GetDataPath("IMG_BD.BIN"));
    auto *eu = MikuPan_OpenStream(MikuPan_GetGameDataPath("IMG_BD.BIN").c_str());
    auto *jp = MikuPan_OpenStream("ux0:data/MikuPan/undub/IMG_BD.BIN");
    assert(hd && bd && eu && jp);
    constexpr uint64_t offset = 1ull << 31;
    assert(SDL_GetIOSize(hd) == 8 * GetFileNameCount());
    assert(SDL_GetIOSize(bd) == static_cast<Sint64>(offset) + SDL_GetIOSize(jp));

    std::vector<int> replacements(GetFileNameCount(), -1);
    std::array<int, MIKUPAN_UNDUB_KIND_COUNT> counts{};
    for (auto entry : mikupan_undub_files)
    {
        assert(replacements.at(entry.file_no) == -1);
        replacements.at(entry.file_no) = entry.jp_file_no;
        counts.at(entry.kind)++;
    }
    assert(counts.at(MIKUPAN_UNDUB_VOICE) == 122);
    assert(counts.at(MIKUPAN_UNDUB_SOUND_BANK) == 20);
    assert(counts.at(MIKUPAN_UNDUB_MODEL) == 15);

    for (int i = 0; i < GetFileNameCount(); ++i)
    {
        const bool japanese = replacements[i] != -1;
        const int sector = japanese ? replacements[i] : i;
        const auto header = readRange(hd, 8u * i, 8);
        uint32_t entry[2];
        std::memcpy(entry, header.data(), sizeof(entry));
        assert(entry[1] == 2048);
        assert(entry[0] * 2048ull == (japanese ? offset : 0) + sector * 2048ull);
        assert(MikuPan_Undub_IsJapaneseEntry(i) == japanese);
        assert(readRange(bd, entry[0] * 2048ull, 2048) ==
               readRange(japanese ? jp : eu, sector * 2048ull, 2048));
    }
    assert(!MikuPan_Undub_IsJapaneseEntry(-1));
    assert(!MikuPan_Undub_IsJapaneseEntry(GetFileNameCount()));

    // Reads can span either edge of the zero-filled gap before the JP sectors.
    auto end = readRange(eu, SDL_GetIOSize(eu) - 96, 96);
    end.resize(192);
    assert(readRange(bd, SDL_GetIOSize(eu) - 96, 192) == end);
    Bytes start(96);
    const auto first = readRange(jp, 0, 96);
    start.insert(start.end(), first.begin(), first.end());
    assert(readRange(bd, offset - 96, 192) == start);
    for (auto *io : {hd, bd, eu, jp})
        assert(SDL_CloseIO(io));
}

static void checkMovies()
{
    std::set<std::string> selected;
    unsigned eu = 0, jp = 0;
    for (const auto &row : movies)
    {
        const size_t index = &row - movies;
        const bool pal = index < 40 || (index >= 80 && index < 85);
        const std::string cd = "cdrom0:/" + std::string(row.request) + ";1";
        bool fallback;
        int calls = 0;
        assert(MikuPanMovies::ResolveMovie(cd.c_str(), [&](const char* path) {
            ++calls;
            return cd == path;
        }, fallback));
        assert(!fallback && calls == 1);
        assert(MikuPanMovies::ResolveMovie(cd.c_str(), [&](const char* path) {
            return pal && std::string(path) == movies[index + (index < 40 ? 40 : 5)].request;
        }, fallback) == pal);
        assert(fallback == pal);
        assert(!MikuPanMovies::ResolveMovie(cd.c_str(), [](const char*) { return false; }, fallback));
        const auto path = MikuPan_Undub_GetDataPath(row.request);
        if (!*row.expected)
        {
            assert(path.empty());
            ++eu;
            continue;
        }
        assert(path == "undub://" + std::string(row.expected));
        auto lower = std::string("./") + row.request;
        for (auto &ch : lower)
            ch = ch == '/' ? '\\' : std::tolower(static_cast<unsigned char>(ch));
        assert(MikuPan_Undub_GetDataPath(lower) == path);
        auto *stream = MikuPan_Undub_OpenStream(path);
        assert(stream);
        const std::string marker(row.expected);
        assert(readRange(stream, 0, marker.size()) == Bytes(marker.begin(), marker.end()));
        assert(SDL_CloseIO(stream));
        selected.insert(path);
        ++jp;
    }
    assert(selected.size() == 40 && jp == 80 && eu == 10);
}

#ifdef MIKUPAN_COMPACT_DATA
#include "test_vita_pack_probes.h"
#endif

int main(int argc, char **argv)
{
    assert(argc == 2);
    const std::string mode(argv[1]);
    if (std::filesystem::exists("selection"))
    {
        std::ifstream in("selection", std::ios::binary);
        assert(in.read(reinterpret_cast<char *>(&mikupan_configuration), sizeof(Selection)));
    }
#ifdef MIKUPAN_COMPACT_DATA
    if (mode == "mixed" || mode == "invalid-boot")
    {
        mikupan_configuration.undub_enabled = 1;
        MikuPan_Undub_Activate();
        assert(MikuPan_Undub_IsActive() == (mode == "mixed"));
        if (mode == "mixed") checkArchive();
        return 0;
    }
    if (mode == "probe-jp" || mode == "probe-eu")
    {
        mikupan_configuration.undub_enabled = mode == "probe-jp";
        MikuPan_Undub_Activate();
        assert(MikuPan_Undub_IsActive() == (mode == "probe-jp"));
        checkProbes();
        return 0;
    }
#endif
    MikuPan_Undub_Activate();
    if (mode == "missing")
    {
        assert(MikuPan_Undub_IsActive());
        for (const auto *name : {"MOVIE/SCN0010.PSS", "MOVIE3/SCN0010P.PSS",
                                 "MOVIE3/SCN0010.PSS", "MOVIE/DIR/SCN0010.PSS",
                                 "MOVIE/SCN0010.BIN"})
            assert(MikuPan_Undub_GetDataPath(name).empty());
        assert(!MikuPan_Undub_GetDataPath("MOVIE/SCN2050.PSS").empty());
        return 0;
    }
    if (mode == "active")
    {
#ifdef MIKUPAN_COMPACT_DATA
        if (std::filesystem::exists("ux0:data/MikuPan/undub/MOVIES.MPV"))
            assert(MikuPanCompact::CheckMovieOverlay("ux0:data\\MikuPan\\undub\\"));
#endif
        assert(MikuPan_Undub_IsActive() && !MikuPan_Undub_IsRestartPending());
        assert(MikuPan_Undub_GetStatus().find("Playing the Japanese") == 0);
        checkArchive();
        checkMovies();
        mikupan_configuration.undub_enabled = 0;
        assert(MikuPan_Undub_IsRestartPending() && MikuPan_Undub_IsActive());
        assert(MikuPan_SaveConfiguration(nullptr));
        return 0;
    }
    assert(!MikuPan_Undub_IsActive());
    for (const auto &movie : movies)
        assert(MikuPan_Undub_GetDataPath(movie.request).empty());
    if (mode == "off")
    {
        assert(!MikuPan_Undub_IsRestartPending());
        return 0;
    }
    MikuPan_Undub_BrowseForDisc();
    MikuPan_Undub_ServiceBrowser();
    if (mode == "absent" || mode == "invalid")
    {
        assert(!mikupan_configuration.undub_enabled && !MikuPan_Undub_GetStatus().empty());
        assert(!std::filesystem::exists("selection"));
    }
    else
    {
        assert(mode == "search" && mikupan_configuration.undub_enabled == 1);
        assert(std::string(mikupan_configuration.undub_disc_path) ==
               "ux0:data/MikuPan/undub/IMG_HD.BIN");
        assert(MikuPan_Undub_IsRestartPending() && !MikuPan_Undub_IsActive());
        assert(MikuPan_Undub_GetStatus().find("Restart") == 0);
    }
    return 0;
}
