// Capture the real SDL callbacks and model a seekable Vita file across suspend.
#include <algorithm>
#include <cassert>
#include <climits>
#include <cstdint>
#include <cstring>

using SceUID = int;
using SceSize = uint32_t;
using SceOff = int64_t;
using SceKernelThreadEntry = int (*)(SceSize, void *);
struct SceIoStat { SceOff st_size; };
constexpr int SCE_O_RDONLY = 1;
using Sint64 = int64_t;
enum SDL_IOWhence { SDL_IO_SEEK_SET, SDL_IO_SEEK_CUR, SDL_IO_SEEK_END };
enum SDL_IOStatus { SDL_IO_STATUS_READY, SDL_IO_STATUS_EOF, SDL_IO_STATUS_ERROR };
#define SDLCALL
#define SDL_INIT_INTERFACE(p) (*(p) = {})
struct SDL_IOStreamInterface {
    Sint64 (*size)(void *);
    Sint64 (*seek)(void *, Sint64, SDL_IOWhence);
    size_t (*read)(void *, void *, size_t, SDL_IOStatus *);
    bool (*close)(void *);
};
struct SDL_IOStream { SDL_IOStreamInterface ops; void *data; };

static SDL_IOStream stream, fallback;
static constexpr char path[] = "ux0:data/MikuPan/IMG_BD.BIN";
static constexpr SceOff large = (SceOff{1} << 32) + 32;
static SceOff length = large, readOffset, shrinkTo;
static SceSize request;
static int fd = -1, opens, closes, reads, failures;
static bool failOpen, failStat, failSDL;
static uint32_t epoch;

static SceUID sceIoOpen(const char *file, int flags, int)
{
    assert(!strcmp(file, path) && flags == SCE_O_RDONLY && fd == -1);
    ++opens;
    return fd = failOpen ? -1 : opens;
}

static int sceIoClose(SceUID id)
{
    assert(id >= 0 && id == fd);
    ++closes;
    fd = -1;
    return 0;
}

static int sceIoGetstatByFd(SceUID id, SceIoStat *st)
{
    assert(id >= 0 && id == fd);
    st->st_size = length;
    return failStat ? -1 : 0;
}

static int sceIoPread(SceUID id, void *dst, SceSize size, SceOff offset)
{
    assert(id >= 0 && id == fd && offset >= 0);
    ++reads;
    readOffset = offset;
    request = size;
    if (failures) {
        if (shrinkTo) length = shrinkTo;
        --failures;
        return (int)0x80010013; // ENODEV
    }
    assert(offset < length && size <= length - offset && size <= INT_MAX);
    const int count = std::min(size, 4u); // Short read even if more was requested.
    for (int i = 0; i < count; ++i)
        static_cast<unsigned char *>(dst)[i] = (offset + i) & 255;
    return count;
}

static SDL_IOStream *SDL_OpenIO(const SDL_IOStreamInterface *ops, void *data)
{
    if (failSDL) return nullptr;
    stream = {*ops, data};
    return &stream;
}

#include "io_stream.cpp"

uint32_t MikuPan_PowerGetResumeEpoch() { return epoch; }
void MikuPan_DiagLog(const char *, ...) {}
extern "C" SDL_IOStream *__real_SDL_IOFromFile(const char *, const char *) { return &fallback; }

static void openFailures()
{
    assert(__wrap_SDL_IOFromFile(path, "r+b") == &fallback);
    assert(__wrap_SDL_IOFromFile(path, "wb") == &fallback && !opens);
    failOpen = true;
    assert(!__wrap_SDL_IOFromFile(path, "rb"));
    failOpen = false;
    failStat = true;
    assert(!__wrap_SDL_IOFromFile(path, "rb") && closes == 1);
    failStat = false;
    failSDL = true;
    assert(!__wrap_SDL_IOFromFile(path, "rb") && closes == 2);
    failSDL = false;
}

static void seekAndRead()
{
    assert(__wrap_SDL_IOFromFile(path, "rb") == &stream);
    auto &io = stream.ops;
    void *s = stream.data;
    unsigned char buf[10] = {};
    SDL_IOStatus status = SDL_IO_STATUS_READY;
    assert(io.size(s) == large);
    assert(io.seek(s, -1, SDL_IO_SEEK_SET) == -1);
    assert(io.seek(s, -8, SDL_IO_SEEK_END) == large - 8);
    assert(io.seek(s, -large, SDL_IO_SEEK_CUR) == -1);
    assert(io.read(s, buf, 0, &status) == 0 && !reads && status == SDL_IO_STATUS_READY);
    assert(io.read(s, buf, sizeof(buf), &status) == 4 && request == 8);
    assert(readOffset == large - 8 && buf[0] == 24 && buf[3] == 27 && !buf[4]);
    assert(io.seek(s, 1, SDL_IO_SEEK_CUR) == large - 3);
    assert(io.read(s, buf, sizeof(buf), nullptr) == 3 && request == 3);
    assert(io.read(s, buf, 1, &status) == 0 && status == SDL_IO_STATUS_EOF && reads == 2);
    assert(io.seek(s, 1, SDL_IO_SEEK_END) == large + 1);
    assert(io.read(s, buf, 1, nullptr) == 0 && reads == 2);
    assert(io.seek(s, INT64_MAX, SDL_IO_SEEK_CUR) == -1);
    assert(io.seek(s, INT64_MAX, SDL_IO_SEEK_END) == -1);
    assert(io.seek(s, 0, SDL_IO_SEEK_CUR) == large + 1);
    assert(io.seek(s, 2, SDL_IO_SEEK_SET) == 2);
    assert(io.read(s, buf, SIZE_MAX, nullptr) == 4 && request == INT_MAX);
}

static void resumeAndRetry()
{
    auto &io = stream.ops;
    void *s = stream.data;
    unsigned char buf[16] = {};
    SDL_IOStatus status = SDL_IO_STATUS_READY;
    int old = fd;
    assert(io.seek(s, 10, SDL_IO_SEEK_SET) == 10);
    ++epoch;
    assert(io.read(s, buf, sizeof(buf), &status) == 4);
    assert(fd != old && io.size(s) == large && readOffset == 10 && request == sizeof(buf));
    old = fd;
    int before = reads;
    failures = 1;
    assert(io.read(s, buf, sizeof(buf), &status) == 4);
    assert(fd != old && reads == before + 2 && readOffset == 14 && request == sizeof(buf));

    // A compact index is bound to the original length, including after a retry.
    failures = 1;
    shrinkTo = 20;
    before = reads;
    assert(!io.read(s, buf, sizeof(buf), &status) && status == SDL_IO_STATUS_ERROR);
    assert(fd == -1 && reads == before + 1 && io.size(s) == large);
    assert(io.seek(s, 0, SDL_IO_SEEK_CUR) == 18);
    shrinkTo = 0;
    for (SceOff changed : {large + 1, SceOff{8}}) {
        length = changed;
        ++epoch;
        assert(!io.read(s, buf, 4, &status) && status == SDL_IO_STATUS_ERROR && fd == -1);
        assert(io.size(s) == large && reads == before + 1);
    }
    length = large;
    assert(io.read(s, buf, 4, nullptr) == 4 && readOffset == 18);
    before = reads;
    assert(io.seek(s, 1, SDL_IO_SEEK_SET) == 1);
    failures = 2;
    assert(!io.read(s, buf, 4, &status) && status == SDL_IO_STATUS_ERROR);
    assert(reads == before + 2 && io.seek(s, 0, SDL_IO_SEEK_CUR) == 1);
    assert(io.read(s, buf, 4, nullptr) == 4 && readOffset == 1);
    ++epoch;
    failOpen = true;
    status = SDL_IO_STATUS_READY;
    assert(!io.read(s, buf, 4, &status) && status == SDL_IO_STATUS_ERROR && fd == -1);
    failOpen = false;
    failStat = true;
    assert(!io.read(s, buf, 4, &status) && status == SDL_IO_STATUS_ERROR && fd == -1);
    failStat = false;
    assert(io.read(s, buf, 4, nullptr) == 4 && readOffset == 5);
    assert(io.close(s) && fd == -1 && opens == closes + 2); // Two failed opens.
}

int main()
{
    openFailures();
    seekAndRead();
    resumeAndRetry();
}
