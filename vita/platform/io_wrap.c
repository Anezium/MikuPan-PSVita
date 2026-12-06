#include <stddef.h>
#include <stdint.h>
#include <string.h>

#ifdef __vita__
#include <psp2/io/fcntl.h>
#include <psp2/types.h>
#include "vita_diag.h"

/* Read-only safety net for newlib/libstdc++ file descriptors across PS-button suspend.
 * Writable descriptors are NEVER silently reopened. */

#define FFV_IO_SLOTS 128
#define FFV_VITA_ENODEV ((int)0x80010013)

typedef struct {
    int in_use;
    SceUID logical_fd;
    SceUID active_fd;
    int flags;
    SceOff pos;
    char path[512];
} FfvFdSlot;

static FfvFdSlot g_slots[FFV_IO_SLOTS];
static uint32_t g_wrap_reopens = 0;

extern SceUID __real_sceIoOpen(const char *file, int flags, SceMode mode);
extern int __real_sceIoClose(SceUID fd);
extern int __real_sceIoRead(SceUID fd, void *data, SceSize size);
extern int __real_sceIoPread(SceUID fd, void *data, SceSize size, SceOff offset);
extern SceOff __real_sceIoLseek(SceUID fd, SceOff offset, int whence);
extern int __real_sceIoLseek32(SceUID fd, int offset, int whence);

static int IsReadOnlyFlags(int flags)
{
    int acc = flags & (SCE_O_RDONLY | SCE_O_WRONLY | SCE_O_RDWR);
    return (acc == SCE_O_RDONLY) && !(flags & (SCE_O_WRONLY | SCE_O_RDWR | SCE_O_CREAT | SCE_O_TRUNC));
}

static FfvFdSlot *FindSlot(SceUID fd)
{
    if (fd < 0) return NULL;
    for (int i = 0; i < FFV_IO_SLOTS; ++i)
    {
        if (g_slots[i].in_use && g_slots[i].logical_fd == fd)
            return &g_slots[i];
    }
    return NULL;
}

static int ReopenReadOnly(FfvFdSlot *slot)
{
    if (!slot || !IsReadOnlyFlags(slot->flags))
        return 0;
    if (slot->active_fd >= 0)
        __real_sceIoClose(slot->active_fd);
    int safe_flags = slot->flags & ~(SCE_O_CREAT | SCE_O_TRUNC | SCE_O_WRONLY | SCE_O_RDWR);
    SceUID nfd = __real_sceIoOpen(slot->path, safe_flags, 0);
    if (nfd < 0)
    {
        slot->active_fd = -1;
        return 0;
    }
    slot->active_fd = nfd;
    if (slot->pos > 0)
        __real_sceIoLseek(nfd, slot->pos, SCE_SEEK_SET);
    ++g_wrap_reopens;
    return 1;
}

SceUID __wrap_sceIoOpen(const char *file, int flags, SceMode mode)
{
    SceUID fd = __real_sceIoOpen(file, flags, mode);
    if (fd >= 0 && file && IsReadOnlyFlags(flags))
    {
        for (int i = 0; i < FFV_IO_SLOTS; ++i)
        {
            if (!g_slots[i].in_use)
            {
                g_slots[i].in_use = 1;
                g_slots[i].logical_fd = fd;
                g_slots[i].active_fd = fd;
                g_slots[i].flags = flags;
                g_slots[i].pos = 0;
                strncpy(g_slots[i].path, file, sizeof(g_slots[i].path) - 1);
                g_slots[i].path[sizeof(g_slots[i].path) - 1] = '\0';
                break;
            }
        }
    }
    return fd;
}

int __wrap_sceIoClose(SceUID fd)
{
    FfvFdSlot *slot = FindSlot(fd);
    if (slot)
    {
        SceUID real_fd = slot->active_fd;
        slot->in_use = 0;
        return (real_fd >= 0) ? __real_sceIoClose(real_fd) : 0;
    }
    return __real_sceIoClose(fd);
}

int __wrap_sceIoRead(SceUID fd, void *data, SceSize size)
{
    FfvFdSlot *slot = FindSlot(fd);
    SceUID target = slot ? slot->active_fd : fd;
    int rc = __real_sceIoRead(target, data, size);
    if (rc == FFV_VITA_ENODEV && slot && ReopenReadOnly(slot))
        rc = __real_sceIoRead(slot->active_fd, data, size);
    if (rc > 0 && slot)
        slot->pos += (SceOff)rc;
    return rc;
}

int __wrap_sceIoPread(SceUID fd, void *data, SceSize size, SceOff offset)
{
    FfvFdSlot *slot = FindSlot(fd);
    SceUID target = slot ? slot->active_fd : fd;
    int rc = __real_sceIoPread(target, data, size, offset);
    if (rc == FFV_VITA_ENODEV && slot && ReopenReadOnly(slot))
        rc = __real_sceIoPread(slot->active_fd, data, size, offset);
    return rc;
}

SceOff __wrap_sceIoLseek(SceUID fd, SceOff offset, int whence)
{
    FfvFdSlot *slot = FindSlot(fd);
    SceUID target = slot ? slot->active_fd : fd;
    SceOff rc = __real_sceIoLseek(target, offset, whence);
    if (rc == (SceOff)FFV_VITA_ENODEV && slot && ReopenReadOnly(slot))
        rc = __real_sceIoLseek(slot->active_fd, offset, whence);
    if (rc >= 0 && slot)
        slot->pos = rc;
    return rc;
}

int __wrap_sceIoLseek32(SceUID fd, int offset, int whence)
{
    FfvFdSlot *slot = FindSlot(fd);
    SceUID target = slot ? slot->active_fd : fd;
    int rc = __real_sceIoLseek32(target, offset, whence);
    if (rc == FFV_VITA_ENODEV && slot && ReopenReadOnly(slot))
        rc = __real_sceIoLseek32(slot->active_fd, offset, whence);
    if (rc >= 0 && slot)
        slot->pos = (SceOff)rc;
    return rc;
}

uint32_t MikuPan_IoWrapGetReopenCount(void)
{
    return g_wrap_reopens;
}

/* Strip C++ demangler (~35 KiB RX win, per PT RX-HEADROOM precedent). */
char *__wrap___cxa_demangle(const char *mangled_name, char *output_buffer,
                            size_t *length, int *status)
{
    (void)mangled_name;
    (void)output_buffer;
    (void)length;
    if (status)
        *status = -2;
    return NULL;
}

/* newlib on Vita lacks POSIX flockfile/funlockfile symbols expected by fmt v12. */
void flockfile(void *f) { (void)f; }
void funlockfile(void *f) { (void)f; }
#else
uint32_t MikuPan_IoWrapGetReopenCount(void) { return 0; }
#endif
