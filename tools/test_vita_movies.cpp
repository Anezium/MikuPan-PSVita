// SPDX-License-Identifier: AGPL-3.0-only
#include "mikupan/io/mikupan_compact.h"
#include "mikupan/io/mikupan_movie_path.h"
#include "mikupan/av/mikupan_audio_decoder.h"
#ifdef TEST_FFMPEG
#include "mikupan/av/mikupan_video_decoder.h"
#endif
#include <SDL3/SDL.h>
#include <cassert>
#include <cstring>
#include <filesystem>
#include <iostream>
#include <memory>
#include <random>
#include <vector>
#include "test_vita_compact_io.h"

using namespace MikuPanCompact;
namespace fs = std::filesystem;
using Stream = std::unique_ptr<SDL_IOStream, decltype(&SDL_CloseIO)>;

SDL_IOStream* MikuPan_OpenStream(const char* path) { return OpenMovie(path); }

static void decode(const fs::path& src, const fs::path& dst)
{
    MikupanAudioDecoder a(src.c_str()), b(dst.c_str());
#ifdef TEST_FFMPEG
    VideoDecoder first, second;
    assert(first.open(src.c_str(), nullptr) && second.open(dst.c_str(), nullptr));
#endif
    for (unsigned i = 0; i < 12; ++i)
    {
        uint8_t x[8192], y[8192];
        assert(a.pump(sizeof(x)) && b.pump(sizeof(y)));
        assert(a.get_rate() == b.get_rate() && a.get_channels() == b.get_channels());
        assert(a.pop(x, sizeof(x)) == sizeof(x) && b.pop(y, sizeof(y)) == sizeof(y));
        assert(!std::memcmp(x, y, sizeof(x)));
#ifdef TEST_FFMPEG
        double t, u;
        assert(first.decodeOneFrame(t, nullptr) && second.decodeOneFrame(u, nullptr));
        assert(t == u && first.yuvReady && second.yuvReady);
        assert(first.w == second.w && first.h == second.h);
        for (int k = 0; k < 3; ++k)
        {
            const int scale = k ? 2 : 1;
            for (int j = 0; j < first.h / scale; ++j)
                assert(!std::memcmp(first.yuvPlanes[k] + j * first.yuvStrides[k],
                                    second.yuvPlanes[k] + j * second.yuvStrides[k], first.w / scale));
        }
#endif
    }
#ifdef TEST_FFMPEG
    first.close();
    second.close();
#endif
}

static void compare(const fs::path& src, const fs::path& dst, bool real)
{
    assert(HasMovie(dst.c_str()));
    Stream raw(OpenMovie(src.c_str()), SDL_CloseIO);
    Stream video(OpenMovie(dst.c_str()), SDL_CloseIO);
    Stream audio(OpenMovie(dst.c_str()), SDL_CloseIO);
    assert(raw && video && audio);
    const auto size = SDL_GetIOSize(raw.get());
    assert(size == SDL_GetIOSize(video.get()) && size == SDL_GetIOSize(audio.get()));
    std::vector<uint8_t> x(1024 * 1024), y(x.size());
    auto check = [&](SDL_IOStream* io, size_t n) {
        assert(SDL_ReadIO(raw.get(), x.data(), n) == n);
        assert(SDL_ReadIO(io, y.data(), n) == n);
        assert(!std::memcmp(x.data(), y.data(), n));
    };
    for (Sint64 pos = 0; pos < size; pos += x.size())
        check(video.get(), std::min<Sint64>(x.size(), size - pos));
    assert(!SDL_ReadIO(video.get(), x.data(), 1) && SDL_GetIOStatus(video.get()) == SDL_IO_STATUS_EOF);
    assert(SDL_TellIO(audio.get()) == 0);
    std::mt19937 rng(73);
    for (unsigned i = 0; i < 32; ++i)
    {
        auto* io = (i & 1) ? video.get() : audio.get();
        const Sint64 at = i < 3 ? (65535 + i) % size : rng() % size;
        assert(SDL_SeekIO(raw.get(), at, SDL_IO_SEEK_SET) == at);
        assert(SDL_SeekIO(io, at - size, SDL_IO_SEEK_END) == at);
        check(io, std::min<Sint64>(size - at, 32769));
        assert(SDL_SeekIO(io, -1, SDL_IO_SEEK_CUR) == SDL_TellIO(raw.get()) - 1);
        assert(SDL_SeekIO(io, INT64_MAX, SDL_IO_SEEK_CUR) == -1);
        assert(SDL_SeekIO(io, -1, SDL_IO_SEEK_SET) == -1);
    }
    if (real) decode(src, dst);
    else
    {
        Stream reopened(OpenMovie(dst.c_str()), SDL_CloseIO);
        const auto before = opens.load();
        assert(SDL_SeekIO(raw.get(), 0, SDL_IO_SEEK_SET) == 0);
        assert(SDL_ReadIO(raw.get(), x.data(), 65537) == 65537);
        ++epoch;
        retry = true;
        assert(SDL_ReadIO(reopened.get(), y.data(), 65537) == 65537);
        assert(!std::memcmp(x.data(), y.data(), 65537));
        assert(opens >= before + 2);
        ++epoch;
        truncated = true;
        assert(SDL_SeekIO(reopened.get(), 196608, SDL_IO_SEEK_SET) == 196608);
        assert(!SDL_ReadIO(reopened.get(), x.data(), 1));
        assert(SDL_GetIOStatus(reopened.get()) == SDL_IO_STATUS_ERROR);
        truncated = false;
        epoch = 0;
    }
    std::cout << dst.filename() << " verified " << size << " bytes" << std::endl;
}

int main(int argc, char** argv)
{
    assert(argc >= 4);
    const fs::path raw(argv[1]), out(argv[2]);
    if (std::string(argv[3]) == "--fixture")
    {
        const auto name = "MOVIE/SCN0010.PSS";
        assert(!HasMovie(nullptr) && !HasMovie(""));
        assert(!OpenMovie(nullptr) && !OpenMovie(""));
        assert(!CheckMovieOverlay(nullptr) && !CheckMovieOverlay(""));
        const auto windows = out.string() + "\\undub\\MOVIE\\SCN0010.PSS";
        assert(HasMovie(windows.c_str()));
        Stream movie(OpenMovie(windows.c_str()), SDL_CloseIO);
        assert(movie);
        compare(raw / name, out / name, false);
        compare(raw / "undub" / name, out / "undub" / name, false);
        bool fallback;
        assert(MikuPanMovies::ResolveMovie("MOVIE3/SCN0010P.PSS", [&](const char* path) {
            return HasMovie((out / path).c_str());
        }, fallback) && fallback);
        for (const auto& dir : fs::directory_iterator(out / "reject"))
            assert(!OpenMovie((dir.path() / name).c_str()));
        Stream broken(OpenMovie((out / "broken" / name).c_str()), SDL_CloseIO);
        uint8_t byte;
        assert(broken && !SDL_ReadIO(broken.get(), &byte, 1));
        assert(SDL_GetIOStatus(broken.get()) == SDL_IO_STATUS_ERROR);
        assert(!SDL_ReadIO(broken.get(), &byte, 1));
        assert(SDL_GetIOStatus(broken.get()) == SDL_IO_STATUS_ERROR);
        return 0;
    }
#ifdef TEST_FFMPEG
    av_log_set_level(AV_LOG_ERROR);
#endif
    for (int i = 3; i < argc; ++i)
        compare(raw / argv[i], out / argv[i], true);
}
