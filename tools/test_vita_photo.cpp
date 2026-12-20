// Synthetic album tests. Link only live sections of the photo controller.
#include <cassert>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <SDL3/SDL_thread.h>

static bool fail_create;
static SDL_Thread *createJob(SDL_ThreadFunction fn, const char *name, void *arg)
{
    if (fail_create) return nullptr;
    auto *thread = SDL_CreateThread(fn, name, arg);
    assert(thread);
    return thread;
}

#undef SDL_CreateThread
#define SDL_CreateThread createJob
#ifndef MIKUPAN_USE_GXM_BACKEND
#define MIKUPAN_USE_GXM_BACKEND 1
#endif
#include "ingame/photo/pht_make.cpp"
#undef SDL_CreateThread

PHOTO_WRK photo_wrk;
static void checkSubjects()
{
    for (int i = 0; i < 4; ++i)
    {
        photo_wrk = {};
        PICTURE_WRK pic = {};
        photo_wrk.spcl_pht_score[i] = 300;
        photo_wrk.spcl_pht_no[i][0] = 6;
        photo_wrk.spcl_pht_no[i][1] = 150 + i;
        photo_wrk.furn[4].score = 200;
        photo_wrk.furn[4].no = 77;
        photo_wrk.ene[3].score = 100;
        photo_wrk.ene[3].no = 18;
        GetRecordSubject(&pic);
        assert(pic.subject[0][0] == 6 && pic.subject[0][1] == 150 + i);
        assert(pic.subject[1][0] == 4 && pic.subject[1][1] == 77);
        assert(pic.subject[2][0] == 1 && pic.subject[2][1] == 18);
    }
}

constexpr unsigned inputSize = PHT_MAKE_BUFFER_SIZE;
constexpr int album = EVENT_ADDRESS + 3 * inputSize;
alignas(16) static unsigned char memory[inputSize * 5];

int64_t MikuPan_GetHostAddress(int address)
{
    assert(address >= EVENT_ADDRESS && address - EVENT_ADDRESS < sizeof(memory));
    return (int64_t)(memory + (address - EVENT_ADDRESS));
}
alignas(16) static unsigned char packedRef[2 * inputSize + 16];
alignas(16) static unsigned char pixels[inputSize];
static unsigned seed = 41;
static unsigned bits()
{
    seed ^= seed << 13;
    seed ^= seed >> 17;
    seed ^= seed << 5;
    return seed >> 8;
}

static void makeInput(unsigned levels)
{
    for (auto &x : pixels) x = (unsigned char)bits();
    *(unsigned *)pixels = inputSize - 16;
    auto *dst = (u_short *)(pixels + 16);
    for (size_t i = 0; i < (inputSize - 16) / 2; ++i)
    {
        const unsigned r = bits() % levels;
        const unsigned g = bits() % levels;
        const unsigned b = bits() % levels;
        if (levels > 32)
        {
            // Independent, near-binary channels exercise the case where
            // all four DCT passes exceed the space in an album slot.
            unsigned rgb = 0x8000;
            for (int j = 0; j < 3; ++j)
            {
                const unsigned v = bits() % 3;
                rgb |= (bits() & 1 ? 31 - v : v) << (j * 5);
            }
            dst[i] = rgb;
        }
        else
            dst[i] = 0x8000 | r | (g << 5) | (b << 10);
    }
}

// Use the original threshold tests and a buffer big enough to hold even a
// fully literal LZSS stream. Compare all of the scratch area, including
// unchanged bytes after the compressed data.
static unsigned reference(u_char *raw, u_char *packed)
{
    if (SlideEncode(raw, packed, inputSize) <= 0.549f) return 0;
    for (int q = 1; q <= 4; ++q)
    {
        memset(packed, 0xff, inputSize);
        if (CompressFile((u_short *)raw, (char *)packed, inputSize, q) < 0.549f) return q;
    }
    ((unsigned *)packed)[1] = 2;
    return 5;
}

static void checkJob(unsigned levels, int mode, int pad, unsigned &methods, FILE *capture)
{
    makeInput(levels);
    unsigned char *raw = memory + pad;
    unsigned char *slot = memory + (album - EVENT_ADDRESS) + kAlbumSlotBytes;
    auto *expected = packedRef + pad;
    for (auto &x : memory) x = (unsigned char)bits();
    memcpy(raw, pixels, inputSize);
    if (mode == 3) raw[11] ^= 0x20;
    if (mode == 4) raw[inputSize - 1] ^= 0x3f;
    const auto left = slot[-1], right = slot[kAlbumSlotBytes];
    memcpy(expected, raw + inputSize, inputSize);
    methods |= 1u << reference(raw, expected);

    auto *src = (u_short *)(pixels + 16);
    fail_create = mode == 1;
    const auto commitByte = raw[11];
    raw[11] = pixels[11]; // original header at the time of the capture
    if (mode != 2)
        MikuPan_PreparePhotoCompression(src, inputSize - 16);
    raw[11] = commitByte;
    if (mode == 5) MikuPan_PreparePhotoCompression(src, inputSize - 16);
    if (mode == 6) MikuPan_FinishPhotoCompression();
    if (mode == 7) MikuPan_PreparePhotoCompression(nullptr, 0);

    if (mode == 0 && !pad)
    {
        assert(UsePreparedPhoto(raw, raw + inputSize));
        memcpy(slot, raw + inputSize, kAlbumSlotBytes);
    }
    else
    {
        if (mode != 5)
            assert(!UsePreparedPhoto(raw, raw + inputSize));
        CompressData(EVENT_ADDRESS + pad, album, 1);
    }
    assert(!photo_job.thread);
    assert(left == slot[-1] && right == slot[kAlbumSlotBytes]);
    assert(!memcmp(expected, raw + inputSize, inputSize));
    assert(!memcmp(expected, slot, kAlbumSlotBytes));
    if (capture) assert(std::fwrite(raw + inputSize, 1, inputSize, capture) == inputSize);
}

// The decoder processes the planes in steps. Interleaving a speculative
// encode must leave a different photo's decoder at exactly the same state.
static void checkInterleaved()
{
    alignas(16) static unsigned char encoded[2 * inputSize], expected[inputSize], result[inputSize];
    makeInput(17);
    memset(encoded, 0xff, sizeof(encoded));
    CompressFile((u_short *)pixels, (char *)encoded, inputSize, 4);
    ReqPhotoExpand();
    for (int i = 0; i < 24 && !CheckPhotoExpandEnd(); ++i)
        ExpandFile((char *)encoded, (u_short *)expected);
    assert(CheckPhotoExpandEnd());
    ReqPhotoExpand();
    for (int i = 0; i < 24 && !CheckPhotoExpandEnd(); ++i)
    {
        makeInput(21);
        MikuPan_PreparePhotoCompression((u_short *)(pixels + 16), inputSize - 16);
        assert(photo_job.thread);
        ExpandFile((char *)encoded, (u_short *)result);
        MikuPan_FinishPhotoCompression();
    }
    assert(CheckPhotoExpandEnd());
    assert(!memcmp(expected, result, inputSize));
}

int main(int argc, char **argv)
{
    checkSubjects();
    static_assert(kSlideBytes == 53977);
    FILE *capture = argc > 1 ? std::fopen(argv[1], "wb") : nullptr;
    assert(argc == 1 || capture);
    unsigned methods = 0;
    for (unsigned levels : {1u, 3u, 6u, 8u, 13u, 18u, 24u, 32u, 33u, 9u, 11u,
                            14u, 16u, 20u, 22u, 27u, 30u})
    {
        for (int mode = 0; mode < 8; ++mode) checkJob(levels, mode, 0, methods, capture);
        for (int offset = 4; offset <= 12; offset += 4) checkJob(levels, 0, offset, methods, capture);
    }
    if (capture) assert(std::fclose(capture) == 0);
    // LZSS, all four DCT qualities and the failure marker.
    assert(methods == 0x3f);
    checkInterleaved();
    std::printf("Photo scratch, album, replacement, decoder and worker fallback passed (mask %#x)\n", methods);
}

