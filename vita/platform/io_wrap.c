#include <stddef.h>
#include <stdint.h>
#include <string.h>

#ifdef __vita__
#include <psp2/io/fcntl.h>
#include <psp2/kernel/threadmgr.h>
#include <psp2/types.h>
#include "vita_diag.h"

/* Read-only safety net for newlib/libstdc++ file descriptors across PS-button suspend.
 * Writable descriptors are NEVER silently reopened.
 *
 * The FFmpeg decode threads, the audio thread and the main thread all do file
 * I/O, so the slot table is guarded by a lightweight mutex. The lock covers
 * table lookups and updates only; the blocking sceIo* calls run unlocked,
 * except the rare reopen after a suspend. */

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

enum { FFV_LOCK_NONE = 0, FFV_LOCK_CREATING, FFV_LOCK_READY, FFV_LOCK_FAILED };
static SceKernelLwMutexWork g_slots_lock;
static int g_slots_lock_state = FFV_LOCK_NONE;

extern SceUID __real_sceIoOpen(const char *file, int flags, SceMode mode);
extern int __real_sceIoClose(SceUID fd);
extern int __real_sceIoRead(SceUID fd, void *data, SceSize size);
extern int __real_sceIoPread(SceUID fd, void *data, SceSize size, SceOff offset);
extern SceOff __real_sceIoLseek(SceUID fd, SceOff offset, int whence);
extern int __real_sceIoLseek32(SceUID fd, int offset, int whence);

/* The first sceIoOpen can come from a static constructor, before main(), so
 * the mutex is created lazily by whichever thread gets there first. */
static void SlotsLock(void)
{
    int st = __atomic_load_n(&g_slots_lock_state, __ATOMIC_ACQUIRE);
    if (st != FFV_LOCK_READY)
    {
        int expected = FFV_LOCK_NONE;
        if (__atomic_compare_exchange_n(&g_slots_lock_state, &expected, FFV_LOCK_CREATING,
                                        0, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE))
        {
            const int rc = sceKernelCreateLwMutex(&g_slots_lock, "ffv_io_slots", 0, 0, NULL);
            __atomic_store_n(&g_slots_lock_state, rc >= 0 ? FFV_LOCK_READY : FFV_LOCK_FAILED,
                             __ATOMIC_RELEASE);
        }
        while ((st = __atomic_load_n(&g_slots_lock_state, __ATOMIC_ACQUIRE)) == FFV_LOCK_CREATING)
            sceKernelDelayThread(100);
        if (st != FFV_LOCK_READY)
            return;
    }
    sceKernelLockLwMutex(&g_slots_lock, 1, NULL);
}

static void SlotsUnlock(void)
{
    if (__atomic_load_n(&g_slots_lock_state, __ATOMIC_ACQUIRE) == FFV_LOCK_READY)
        sceKernelUnlockLwMutex(&g_slots_lock, 1);
}

/* SCE_O_RDWR is SCE_O_RDONLY | SCE_O_WRONLY, so the access mode has to be
 * compared as a whole: testing the RDWR bits alone also matches RDONLY. */
static int IsReadOnlyFlags(int flags)
{
    int acc = flags & SCE_O_RDWR;
    return acc == SCE_O_RDONLY && !(flags & (SCE_O_CREAT | SCE_O_TRUNC | SCE_O_APPEND));
}

/* Caller holds the slot lock. */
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

/* Real descriptor behind fd and whether fd is tracked. */
static SceUID ResolveFd(SceUID fd, int *tracked)
{
    SlotsLock();
    FfvFdSlot *slot = FindSlot(fd);
    SceUID target = slot ? slot->active_fd : fd;
    SlotsUnlock();
    *tracked = slot != NULL;
    return target;
}

/* Called after failed_fd returned ENODEV (descriptor invalidated by suspend).
 * Reopens the file at its tracked position and returns the new descriptor,
 * or -1. If another thread already reopened it, returns that descriptor. */
static SceUID ReopenReadOnly(SceUID fd, SceUID failed_fd)
{
    SceUID result = -1;
    SlotsLock();
    FfvFdSlot *slot = FindSlot(fd);
    if (slot && IsReadOnlyFlags(slot->flags))
    {
        if (slot->active_fd >= 0 && slot->active_fd != failed_fd)
        {
            result = slot->active_fd;
        }
        else
        {
            /* Keep logical_fd allocated until __wrap_sceIoClose so the kernel
             * cannot recycle its SceUID onto another open while this slot is
             * still keyed by logical_fd. */
            if (slot->active_fd >= 0 && slot->active_fd != slot->logical_fd)
                __real_sceIoClose(slot->active_fd);
            SceUID nfd = __real_sceIoOpen(slot->path, slot->flags, 0);
            if (nfd >= 0 && slot->pos > 0)
            {
                SceOff s_rc = __real_sceIoLseek(nfd, slot->pos, SCE_SEEK_SET);
                if (s_rc < 0 || (int)s_rc == FFV_VITA_ENODEV)
                {
                    __real_sceIoClose(nfd);
                    nfd = -1;
                }
            }
            slot->active_fd = (nfd >= 0) ? nfd : -1;
            if (nfd >= 0)
            {
                ++g_wrap_reopens;
                result = nfd;
            }
        }
    }
    SlotsUnlock();
    return result;
}

static void SetSlotPos(SceUID fd, SceOff pos, int relative)
{
    SlotsLock();
    FfvFdSlot *slot = FindSlot(fd);
    if (slot)
        slot->pos = relative ? slot->pos + pos : pos;
    SlotsUnlock();
}

SceUID __wrap_sceIoOpen(const char *file, int flags, SceMode mode)
{
    SceUID fd = __real_sceIoOpen(file, flags, mode);
    if (fd >= 0 && file && IsReadOnlyFlags(flags))
    {
        SlotsLock();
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
        SlotsUnlock();
    }
    return fd;
}

int __wrap_sceIoClose(SceUID fd)
{
    SlotsLock();
    FfvFdSlot *slot = FindSlot(fd);
    SceUID real_fd = fd;
    SceUID stale_fd = -1;
    if (slot)
    {
        real_fd = slot->active_fd;
        if (real_fd != slot->logical_fd)
            stale_fd = slot->logical_fd;
        slot->in_use = 0;
    }
    SlotsUnlock();
    if (slot)
    {
        int rc = (real_fd >= 0) ? __real_sceIoClose(real_fd) : 0;
        if (stale_fd >= 0)
            __real_sceIoClose(stale_fd);
        return rc;
    }
    return __real_sceIoClose(fd);
}

int __wrap_sceIoRead(SceUID fd, void *data, SceSize size)
{
    int tracked = 0;
    SceUID target = ResolveFd(fd, &tracked);
    if (tracked && target < 0)
        target = ReopenReadOnly(fd, target);
    int rc = __real_sceIoRead(target, data, size);
    if (rc == FFV_VITA_ENODEV && tracked && (target = ReopenReadOnly(fd, target)) >= 0)
        rc = __real_sceIoRead(target, data, size);
    if (rc > 0 && tracked)
        SetSlotPos(fd, (SceOff)rc, 1);
    return rc;
}

int __wrap_sceIoPread(SceUID fd, void *data, SceSize size, SceOff offset)
{
    int tracked = 0;
    SceUID target = ResolveFd(fd, &tracked);
    if (tracked && target < 0)
        target = ReopenReadOnly(fd, target);
    int rc = __real_sceIoPread(target, data, size, offset);
    if (rc == FFV_VITA_ENODEV && tracked && (target = ReopenReadOnly(fd, target)) >= 0)
        rc = __real_sceIoPread(target, data, size, offset);
    return rc;
}

SceOff __wrap_sceIoLseek(SceUID fd, SceOff offset, int whence)
{
    int tracked = 0;
    SceUID target = ResolveFd(fd, &tracked);
    if (tracked && target < 0)
        target = ReopenReadOnly(fd, target);
    SceOff rc = __real_sceIoLseek(target, offset, whence);
    if ((rc == (SceOff)FFV_VITA_ENODEV || (int)rc == FFV_VITA_ENODEV) &&
        tracked && (target = ReopenReadOnly(fd, target)) >= 0)
        rc = __real_sceIoLseek(target, offset, whence);
    if (rc >= 0 && (uint64_t)rc != (uint32_t)FFV_VITA_ENODEV && tracked)
        SetSlotPos(fd, rc, 0);
    return rc;
}

int __wrap_sceIoLseek32(SceUID fd, int offset, int whence)
{
    int tracked = 0;
    SceUID target = ResolveFd(fd, &tracked);
    if (tracked && target < 0)
        target = ReopenReadOnly(fd, target);
    int rc = __real_sceIoLseek32(target, offset, whence);
    if (rc == FFV_VITA_ENODEV && tracked && (target = ReopenReadOnly(fd, target)) >= 0)
        rc = __real_sceIoLseek32(target, offset, whence);
    if (rc >= 0 && tracked)
        SetSlotPos(fd, (SceOff)rc, 0);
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
