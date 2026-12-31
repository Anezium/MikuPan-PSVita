#include "mikupan/io/mikupan_compact.h"
#include "mikupan/bake/mikupan_bake_format.h"
#include <SDL3/SDL.h>
#include <cassert>
#include <cstring>
#include <filesystem>
#include <iostream>
#include <memory>
#include <random>
#include <vector>
#include <thread>
#include "test_vita_compact_io.h"

using namespace MikuPanCompact;
using Stream = std::unique_ptr<SDL_IOStream, decltype(&SDL_CloseIO)>;
using Bytes = std::vector<uint8_t>;
namespace fs = std::filesystem;

static void compare(const fs::path& src, const fs::path& dst, const char* name)
{
    const bool pack = std::strstr(name, "TEX");
    auto open = [&](const fs::path& dir, const fs::path& base) {
        const auto path = dir / name;
        return Stream(pack ? OpenTexture(path.c_str(), (base / "IMG_TEX_EU.BIN").c_str())
                           : OpenArchive(path.c_str()), SDL_CloseIO);
    };
    auto raw = open(src, src);
    auto compact = open(dst, dst);
    assert(raw && compact);
    const auto size = SDL_GetIOSize(raw.get());
    assert(size == SDL_GetIOSize(compact.get()));
    Bytes a(1024 * 1024), b(a.size());
    auto check = [&](size_t n) {
        assert(SDL_ReadIO(raw.get(), a.data(), n) == n);
        assert(SDL_ReadIO(compact.get(), b.data(), n) == n);
        assert(std::memcmp(a.data(), b.data(), n) == 0);
    };
    for (Sint64 pos = 0; pos < size; pos += a.size())
        check(std::min<size_t>(a.size(), size - pos));
    assert(!SDL_ReadIO(compact.get(), b.data(), 1));
    assert(SDL_GetIOStatus(compact.get()) == SDL_IO_STATUS_EOF);
    assert(SDL_SeekIO(compact.get(), -3, SDL_IO_SEEK_END) == size - 3);
    assert(SDL_ReadIO(compact.get(), b.data(), 5) == 3);
    assert(SDL_SeekIO(compact.get(), -1, SDL_IO_SEEK_SET) == -1);
    // Reopen with a cold cache, using a legacy base for the JP overlay.
    compact = open(dst, src);
    assert(compact);
    std::mt19937 rng(42);
    for (int i = 0; i < 300; ++i)
    {
        const Sint64 pos = rng() % size;
        for (auto* io : {raw.get(), compact.get()})
            assert(SDL_SeekIO(io, pos, SDL_IO_SEEK_SET) == pos);
        check(std::min<Sint64>(size - pos, rng() % 160000 + 1));
    }
    std::cout << name << " verified " << size << " logical bytes" << std::endl;
}

static void failures(const fs::path& dir)
{
    for (const auto& file : fs::directory_iterator(dir / "reject"))
    {
        const auto path = file.path();
        Stream stream(path.extension() == ".tex" ? OpenTexture(path.c_str())
                                                  : OpenArchive(path.c_str()), SDL_CloseIO);
        assert(!stream);
    }
    for (const auto& file : fs::directory_iterator(dir / "invalid-index"))
    {
        const auto path = file.path();
        const bool texture = path.extension() == ".tex";
        bytesRead = 0;
        Stream io(texture ? OpenTexture(path.c_str()) : OpenArchive(path.c_str()), SDL_CloseIO);
        assert(io && SDL_GetIOSize(io.get()) > 0);
        assert(SDL_SeekIO(io.get(), 0, SDL_IO_SEEK_SET) == 0);
        assert(bytesRead == (texture ? 128 + 48 : 48));
        uint8_t byte;
        assert(!SDL_ReadIO(io.get(), &byte, 1));
        assert(SDL_GetIOStatus(io.get()) == SDL_IO_STATUS_ERROR);
        const auto count = bytesRead.load();
        assert(count > 176 && SDL_SeekIO(io.get(), 0, SDL_IO_SEEK_SET) == 0);
        assert(!SDL_ReadIO(io.get(), &byte, 1) && bytesRead == count);
        assert(SDL_GetIOStatus(io.get()) == SDL_IO_STATUS_ERROR);
    }
    const auto overlay = dir / "IMG_TEX_EU_UNDUB.BIN";
    bytesRead = 0;
    Stream probe(OpenTexture(overlay.c_str(), (dir / "IMG_TEX_EU.BIN").c_str()), SDL_CloseIO);
    assert(probe && SDL_GetIOSize(probe.get()) > 0 && bytesRead == 2 * (128 + 48));
    assert(!OpenTexture(overlay.c_str()));
    assert(!OpenTexture(overlay.c_str(), overlay.c_str()));
    assert(!OpenTexture(overlay.c_str(), (dir / "wrong-base").c_str()));
    for (const auto& file : fs::directory_iterator(dir / "broken"))
    {
        const auto path = file.path();
        Stream stream(path.extension() == ".tex" ? OpenTexture(path.c_str())
                                                  : OpenArchive(path.c_str()), SDL_CloseIO);
        assert(stream);
        Bytes dst(SDL_GetIOSize(stream.get()));
        assert(SDL_ReadIO(stream.get(), dst.data(), dst.size()) < dst.size());
        assert(SDL_GetIOStatus(stream.get()) == SDL_IO_STATUS_ERROR);
        assert(!SDL_ReadIO(stream.get(), dst.data(), 1));
        assert(SDL_GetIOStatus(stream.get()) == SDL_IO_STATUS_ERROR);
    }
}

static void resume(const fs::path& dir)
{
    const auto path = dir / "IMG_BD.BIN";
    Stream io(OpenArchive(path.c_str()), SDL_CloseIO);
    assert(io);
    // Fail the reopen during the first index read, then recover in place.
    ++epoch;
    truncated = true;
    uint8_t byte;
    for (int i = 0; i < 2; ++i)
    {
        assert(!SDL_ReadIO(io.get(), &byte, 1));
        assert(SDL_GetIOStatus(io.get()) == SDL_IO_STATUS_ERROR);
        assert(SDL_TellIO(io.get()) == 0);
    }
    truncated = false;
    const auto count = opens.load();
    ++epoch;
    retry = true;
    Bytes dst(65536);
    assert(SDL_ReadIO(io.get(), dst.data(), dst.size()) == dst.size());
    assert(opens == count + 2);
    assert(SDL_SeekIO(io.get(), 0, SDL_IO_SEEK_SET) == 0);
    retry = true;
    assert(SDL_ReadIO(io.get(), dst.data(), dst.size()) == dst.size());
    assert(retry.exchange(false)); // cache hit
    ++epoch;
    truncated = true;
    assert(SDL_ReadIO(io.get(), dst.data(), dst.size()) == 0);
    assert(SDL_GetIOStatus(io.get()) == SDL_IO_STATUS_ERROR);
}

int main(int argc, char** argv)
{
    assert(argc == 3 || argc == 4);
    for (auto name : {"IMG_TEX_EU.BIN", "IMG_TEX_EU_UNDUB.BIN", "IMG_BD.BIN", "undub/IMG_BD.BIN"})
        compare(argv[1], argv[2], name);
    if (argc == 4 && std::strcmp(argv[3], "--fixture") == 0)
    {
        failures(argv[2]);
        std::thread audio(compare, argv[1], argv[2], "IMG_BD.BIN");
        compare(argv[1], argv[2], "IMG_TEX_EU_UNDUB.BIN");
        audio.join();
        resume(argv[2]);
    }
}
