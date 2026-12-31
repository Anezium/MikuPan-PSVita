#include "power_cb.h"
#include "vita_diag.h"

#include <SDL3/SDL_iostream.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef __vita__
#include <psp2/io/fcntl.h>
#include <psp2/io/stat.h>

static constexpr int kVitaEnodev = (int)0x80010013; /* SCE_ERROR_ERRNO_ENODEV */

struct VitaReadStream {
    char path[512];
    SceUID fd;
    SceOff size;
    SceOff pos;
    uint32_t epoch;
    uint32_t reopen_count;
};

static bool ReopenStream(VitaReadStream *s)
{
    if (s->fd >= 0)
    {
        sceIoClose(s->fd);
        s->fd = -1;
    }
    SceUID nfd = sceIoOpen(s->path, SCE_O_RDONLY, 0);
    if (nfd < 0)
        return false;
    SceIoStat st;
    memset(&st, 0, sizeof(st));
    // A compact index describes the exact file opened before suspend.
    // Reject a replaced or shortened file instead of reusing stale offsets.
    if (sceIoGetstatByFd(nfd, &st) < 0 || st.st_size != s->size)
    {
        sceIoClose(nfd);
        return false;
    }
    s->fd = nfd;
    s->epoch = MikuPan_PowerGetResumeEpoch();
    ++s->reopen_count;
    MikuPan_DiagLog("io_stream reopened %s (count=%u, size=%lld)",
                    s->path, (unsigned)s->reopen_count, (long long)s->size);
    return true;
}

static Sint64 SDLCALL VitaStreamSize(void *userdata)
{
    auto *s = static_cast<VitaReadStream *>(userdata);
    return (Sint64)s->size;
}

static Sint64 SDLCALL VitaStreamSeek(void *userdata, Sint64 offset, SDL_IOWhence whence)
{
    auto *s = static_cast<VitaReadStream *>(userdata);
    SceOff start = 0;
    switch (whence)
    {
        case SDL_IO_SEEK_SET: break;
        case SDL_IO_SEEK_CUR: start = s->pos; break;
        case SDL_IO_SEEK_END: start = s->size; break;
        default: return -1;
    }
    if (offset < -start || offset > INT64_MAX - start)
        return -1;
    s->pos = start + offset;
    return (Sint64)s->pos;
}

static size_t SDLCALL VitaStreamRead(void *userdata, void *ptr, size_t size, SDL_IOStatus *status)
{
    auto *s = static_cast<VitaReadStream *>(userdata);
    if (size == 0)
        return 0;
    if (s->pos >= s->size)
    {
        if (status) *status = SDL_IO_STATUS_EOF;
        return 0;
    }

    uint32_t cur_epoch = MikuPan_PowerGetResumeEpoch();
    if ((s->fd < 0 || s->epoch != cur_epoch) && !ReopenStream(s))
    {
        if (status) *status = SDL_IO_STATUS_ERROR;
        return 0;
    }

    size_t want = size;
    if ((uint64_t)s->pos + want > (uint64_t)s->size)
        want = (size_t)(s->size - s->pos);

    int rc = sceIoPread(s->fd, ptr, (SceSize)want, s->pos);
    if (rc == kVitaEnodev || rc < 0)
    {
        if (ReopenStream(s))
            rc = sceIoPread(s->fd, ptr, (SceSize)want, s->pos);
    }
    if (rc < 0)
    {
        if (status) *status = SDL_IO_STATUS_ERROR;
        return 0;
    }
    if (rc == 0)
    {
        if (status) *status = SDL_IO_STATUS_EOF;
        return 0;
    }
    s->pos += (SceOff)rc;
    return (size_t)rc;
}

static bool SDLCALL VitaStreamClose(void *userdata)
{
    auto *s = static_cast<VitaReadStream *>(userdata);
    if (s)
    {
        if (s->fd >= 0)
            sceIoClose(s->fd);
        free(s);
    }
    return true;
}

extern "C" SDL_IOStream *__real_SDL_IOFromFile(const char *file, const char *mode);

extern "C" SDL_IOStream *__wrap_SDL_IOFromFile(const char *file, const char *mode)
{
    /* Route read-only opens through 64-bit positional sceIoPread stream. */
    if (file && mode && mode[0] == 'r' && strchr(mode, '+') == NULL)
    {
        SceUID fd = sceIoOpen(file, SCE_O_RDONLY, 0);
        if (fd < 0)
            return NULL;
        SceIoStat st;
        memset(&st, 0, sizeof(st));
        if (sceIoGetstatByFd(fd, &st) < 0)
        {
            sceIoClose(fd);
            return NULL;
        }
        auto *s = static_cast<VitaReadStream *>(calloc(1, sizeof(VitaReadStream)));
        if (!s)
        {
            sceIoClose(fd);
            return NULL;
        }
        snprintf(s->path, sizeof(s->path), "%s", file);
        s->fd = fd;
        s->size = st.st_size;
        s->pos = 0;
        s->epoch = MikuPan_PowerGetResumeEpoch();

        SDL_IOStreamInterface iface;
        SDL_INIT_INTERFACE(&iface);
        iface.size = VitaStreamSize;
        iface.seek = VitaStreamSeek;
        iface.read = VitaStreamRead;
        iface.close = VitaStreamClose;

        SDL_IOStream *io = SDL_OpenIO(&iface, s);
        if (!io)
        {
            sceIoClose(fd);
            free(s);
            return NULL;
        }
        return io;
    }
    return __real_SDL_IOFromFile(file, mode);
}
#endif
