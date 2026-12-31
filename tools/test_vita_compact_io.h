#pragma once

// Run the actual Vita SDL callbacks against positional host descriptors.
// Epoch changes and short physical reads are deterministic in this fixture.
#include <atomic>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#include "../vita/platform/power_cb.h"
#include "../vita/platform/vita_diag.h"

static std::atomic<uint32_t> epoch, opens;
static std::atomic<bool> retry, truncated;
static std::atomic<uint64_t> bytesRead;
extern "C" uint32_t MikuPan_PowerGetResumeEpoch() { return epoch; }
extern "C" void MikuPan_DiagLog(const char*, ...) {}
using SceUID = int;
using SceSize = uint32_t;
using SceOff = int64_t;
using SceIoStat = struct stat;
constexpr int SCE_O_RDONLY = O_RDONLY;
static int sceIoOpen(const char* path, int flags, int)
{
    ++opens;
    return open(path, flags);
}
static int sceIoClose(int fd) { return close(fd); }
static int sceIoGetstatByFd(int fd, SceIoStat* st)
{
    const int rc = fstat(fd, st);
    if (!rc && truncated) --st->st_size;
    return rc;
}
static int sceIoPread(int fd, void* ptr, SceSize n, SceOff pos)
{
    if (retry.exchange(false)) return -1;
    const auto got = pread(fd, ptr, epoch ? std::min(n, 997u) : n, pos);
    if (got > 0) bytesRead += got;
    return got;
}
#define __vita__ 1
#include "../vita/platform/io_stream.cpp"
#undef __vita__
