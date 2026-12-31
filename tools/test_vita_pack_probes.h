#pragma once

// Host adapters for OpenPack. The JP archive is the real virtual stream
// assembled by mikupan_undub.cpp, including its 2 GiB sector bias.
namespace PackTest
{
using namespace MikuPanBake;
namespace fs = std::filesystem;
constexpr uint64_t kSectorSize = 2048;
bool damageEu, damageJp, flipped;

bool MikuPan_ResolveUserPath(const char* name, char* dst, size_t size)
{
    const auto path = MikuPan_GetGameDataPath(name);
    if (path.size() >= size) return false;
    std::memcpy(dst, path.c_str(), path.size() + 1);
    return true;
}

SDL_IOStream* MikuPan_OpenDataFile(const char* name)
{
    if (MikuPan_Undub_IsActive())
        return MikuPan_Undub_OpenStream(MikuPan_Undub_GetDataPath(name));
    return MikuPan_OpenStream(MikuPan_GetGameDataPath(name).c_str());
}

void MikuPan_CloseDataFile(void* io)
{
    if (io) SDL_CloseIO(static_cast<SDL_IOStream*>(io));
}

unsigned MikuPan_GetDataFileSize(const char* name)
{
    return StreamSize(MikuPan_OpenDataFile(name));
}

bool MikuPan_ReadOpenDataFile(void* io, int64_t offset, void* dst, size_t n)
{
    if (!io || ::ReadAt(static_cast<SDL_IOStream*>(io), offset, dst, n) != n) return false;
    if (!flipped && n == 16 && (offset >= (1ll << 31) ? damageJp : damageEu))
    {
        static_cast<uint8_t*>(dst)[0] ^= 1;
        flipped = true;
    }
    return true;
}

bool MikuPan_ReadDataFileRange(const char* name, int64_t offset, void* dst, size_t n)
{
    auto* io = MikuPan_OpenDataFile(name);
    const bool ok = MikuPan_ReadOpenDataFile(io, offset, dst, n);
    MikuPan_CloseDataFile(io);
    return ok;
}

#include "pack_loader.inc"
}

static void checkProbes()
{
    using namespace PackTest;
    std::string reason;
    auto loaded = OpenPack(&reason);
    if (!loaded) std::cerr << reason << std::endl;
    assert(loaded);
    for (int pass = 0; pass <= int(MikuPan_Undub_IsActive()); ++pass)
    {
        flipped = false;
        damageEu = pass == 0;
        damageJp = pass == 1;
        assert(!OpenPack(&reason) && flipped);
        assert(reason.find("another IMG_BD") != std::string::npos);
    }
}
