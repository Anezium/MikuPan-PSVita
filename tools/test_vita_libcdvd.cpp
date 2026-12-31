// SPDX-License-Identifier: AGPL-3.0-only
// Exercise the emulated CD through the production file layer and undub.
#include "sce/libcdvd.h"
#include "mikupan/io/mikupan_file.h"
#include "mikupan/io/mikupan_undub.h"
#include "mikupan/mikupan_config.h"
#include <SDL3/SDL.h>
#include <algorithm>
#include <array>
#include <atomic>
#include <cassert>
#include <cstdlib>
#include <cstring>
#include <thread>

MikuPan_Config mikupan_configuration{};
int MikuPan_SaveConfiguration(const char*) { std::abort(); }
int GetFileNameCount() { return 2169; }

static std::atomic<unsigned> opens;
extern "C" SDL_IOStream* __real_SDL_IOFromFile(const char*, const char*);
extern "C" SDL_IOStream* __wrap_SDL_IOFromFile(const char* path, const char* mode)
{
    if (std::strstr(path, "IMG_BD.BIN")) ++opens;
    return __real_SDL_IOFromFile(path, mode);
}

constexpr unsigned Sector = 2048;
constexpr unsigned Japanese = 1u << 20;
constexpr auto Archive = "\\IMG_BD.BIN;1";

static void check(unsigned first, bool sectors)
{
    std::array<unsigned char, Sector> data;
    for (unsigned i = 0; i < 128; ++i)
    {
        const unsigned n = (i * 73 + 17) % 1800;
        const unsigned lsn = first + n;
        if (sectors)
            assert(sceCdRead(lsn, 1, data.data(), nullptr));
        else
            assert(sceCdReadFile(Archive, lsn * Sector, data.data(), data.size()));
        for (size_t j = 0; j < data.size(); j += 4)
        {
            assert(!std::memcmp(data.data() + j, first ? "JP" : "EU", 2));
            assert(data[j + 2] == (n & 255) && data[j + 3] == n >> 8);
        }
    }
}

int main()
{
    std::strcpy(mikupan_configuration.data_folder, "data");
    assert(sceCdInit(SCECdINIT));
    assert(MikuPan_GetDataFileSize("IMG_BD.BIN") == 2169 * Sector);
    check(0, true);
    const auto warm = opens.load();
    assert(warm);
    std::thread audio(check, 0, false);
    check(0, true);
    audio.join();
    assert(opens == warm && !sceCdGetError());

    // A partial read must clear the entire caller buffer, including the prefix.
    std::array<unsigned char, 64> data;
    data.fill(0xff);
    assert(!sceCdReadFile(Archive, 2169 * Sector - 16, data.data(), data.size()));
    assert(sceCdGetError() && std::all_of(data.begin(), data.end(), [](auto c) { return !c; }));
    assert(sceCdReadFile(Archive, 7 * Sector + 1, data.data(), data.size()));
    assert(!sceCdGetError() && !std::memcmp(data.data(), "U\7\0EU", 5));
    assert(opens == warm);

    // Switch with a hot EU cursor. A stale stream cannot reach the JP sectors.
    mikupan_configuration.undub_enabled = 1;
    std::strcpy(mikupan_configuration.undub_disc_path, "data/undub/IMG_HD.BIN");
    MikuPan_Undub_Activate();
    assert(MikuPan_Undub_IsActive());
    check(Japanese, true);
    check(0, false);
    const auto mounted = opens.load();
    check(Japanese, false);
    assert(opens == mounted);
    assert(sceCdInit(SCECdINIT));
    check(Japanese, true);
    assert(opens > mounted);
    assert(sceCdInit(SCECdEXIT));
}
