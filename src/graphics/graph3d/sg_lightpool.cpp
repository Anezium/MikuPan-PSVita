#include "sg_lightpool.h"

#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include <atomic>

#if defined(__vita__)
#include <psp2/kernel/threadmgr.h>
#else
#include <condition_variable>
#include <mutex>
#include <thread>
#endif

namespace MikuPanLightPool
{
namespace
{
/// Bounded spin before a waiter parks. A palette flip publishes items for
/// 20 ms or more, so the normal case never reaches the blocking path.
constexpr int kSpinLimit = 200000;

inline void Relax()
{
#if defined(__arm__) || defined(__aarch64__)
    __asm__ volatile("yield" ::: "memory");
#elif defined(__i386__) || defined(__x86_64__)
    __asm__ volatile("pause" ::: "memory");
#endif
}

/// The four-vertex shading path is only taken when the FPSCR rounding mode is
/// nearest and the flush-to-zero and default-NaN bits are set. A new thread
/// starts with those bits clear, so a worker would fall back to the scalar
/// path and could round differently from the thread that queued the mesh.
/// Start() records the arithmetic mode of its caller and every worker
/// installs it before it touches an item, which keeps the path choice and the
/// rounding identical on all cores. Only the arithmetic control fields are
/// copied, so a worker never inherits the caller's status flags or exception
/// enables.
constexpr unsigned kFpscrArithmetic = 0x07ff0000U;

#if defined(__arm__)
inline unsigned ReadFpscr()
{
    unsigned v;
    __asm__ volatile("vmrs %0, fpscr" : "=r"(v));
    return v;
}
inline void WriteFpscr(unsigned v)
{
    __asm__ volatile("vmsr fpscr, %0" : : "r"(v) : "cc");
}
#elif defined(__aarch64__)
inline unsigned ReadFpscr()
{
    unsigned long long v;
    __asm__ volatile("mrs %0, fpcr" : "=r"(v));
    return (unsigned)v;
}
inline void WriteFpscr(unsigned v)
{
    __asm__ volatile("msr fpcr, %0" : : "r"((unsigned long long)v) : "cc");
}
#else
inline unsigned ReadFpscr() { return 0; }
inline void WriteFpscr(unsigned) {}
#endif

unsigned g_fpscr = 0;

/// Binary wake-up counter. One instance per direction per worker, so a
/// signal can never be consumed by the wrong thread: the pool posts exactly
/// one token to a worker when a batch opens and the worker posts exactly one
/// when it finishes that batch. Nothing is shared between workers.
struct Event
{
#if defined(__vita__)
    SceUID sema = -1;

    bool Create(const char *name)
    {
        sema = sceKernelCreateSema(name, 0, 0, 1, nullptr);
        return sema >= 0;
    }

    void Destroy()
    {
        if (sema >= 0)
            sceKernelDeleteSema(sema);
        sema = -1;
    }

    void Signal() { sceKernelSignalSema(sema, 1); }

    void Wait() { sceKernelWaitSema(sema, 1, nullptr); }

    /// Discard a pending token so the next wait cannot return early.
    void Drain()
    {
        uint32_t zero = 0;
        while (sceKernelWaitSema(sema, 1, &zero) >= 0)
        {
        }
    }
#else
    std::mutex mutex;
    std::condition_variable cv;
    int count = 0;

    bool Create(const char *name)
    {
        (void)name;
        std::lock_guard<std::mutex> lock(mutex);
        count = 0;
        return true;
    }

    void Destroy()
    {
        std::lock_guard<std::mutex> lock(mutex);
        count = 0;
    }

    void Signal()
    {
        {
            std::lock_guard<std::mutex> lock(mutex);
            count = 1;
        }
        cv.notify_one();
    }

    void Wait()
    {
        std::unique_lock<std::mutex> lock(mutex);
        cv.wait(lock, [this] { return count > 0; });
        --count;
    }

    void Drain()
    {
        std::lock_guard<std::mutex> lock(mutex);
        count = 0;
    }
#endif
};

std::atomic<int> g_workers{0};
std::atomic<bool> g_shutdown{false};
std::atomic<int> g_published{0};
std::atomic<int> g_next_item{0};
std::atomic<int> g_final{-1};
std::atomic<int> g_expected{0};
std::atomic<int> g_capacity{0};
std::atomic<RunFn> g_run{nullptr};
std::atomic<void *> g_ctx{nullptr};

Event g_wake[kMaxWorkers]; // producer -> worker
Event g_done[kMaxWorkers]; // worker -> producer

/// Claim and execute the next published item via atomic work-stealing.
/// Returns true if an item was claimed and run.
bool TryStealItem(int worker)
{
    int cur = g_next_item.load(std::memory_order_relaxed);
    for (;;)
    {
        const int published = g_published.load(std::memory_order_acquire);
        if (cur >= published)
            return false;
        if (g_next_item.compare_exchange_weak(cur, cur + 1,
                                              std::memory_order_acq_rel,
                                              std::memory_order_relaxed))
        {
            g_run.load(std::memory_order_acquire)(g_ctx.load(std::memory_order_acquire), worker, cur);
            return true;
        }
    }
}

/// One batch body. Runs on the worker that owns `index`.
void RunBatch(int index)
{
    const int stride = g_expected.load(std::memory_order_acquire);
    if (stride <= 0)
        return;

    int spin = 0;
    for (;;)
    {
        if (g_shutdown.load(std::memory_order_acquire))
            return;
        if (TryStealItem(index))
        {
            spin = 0;
            continue;
        }
        const int final_count = g_final.load(std::memory_order_acquire);
        if (final_count >= 0 && g_next_item.load(std::memory_order_acquire) >= final_count)
            return;
        if (++spin > kSpinLimit)
        {
#if defined(__vita__)
            sceKernelDelayThread(100);
#else
            std::this_thread::yield();
#endif
            spin = 0;
        }
        else
        {
            Relax();
        }
    }
}

#if defined(__vita__)
SceUID g_threads[kMaxWorkers] = {-1, -1};

int WorkerEntry(unsigned int argc, void *arg)
{
    // sceKernelStartThread copies the argument bytes into the new thread's
    // stack, so `arg` points at the worker index that CreateWorker passed.
    const int index = (argc >= sizeof(int) && arg != nullptr) ? *(const int *)arg : 0;
    WriteFpscr((ReadFpscr() & ~kFpscrArithmetic) | g_fpscr);
    for (;;)
    {
        g_wake[index].Wait();
        if (g_shutdown.load(std::memory_order_acquire))
            break;
        RunBatch(index);
        g_done[index].Signal();
    }
    return 0;
}
#else
std::thread g_threads[kMaxWorkers];

void WorkerEntry(int index)
{
    WriteFpscr((ReadFpscr() & ~kFpscrArithmetic) | g_fpscr);
    for (;;)
    {
        g_wake[index].Wait();
        if (g_shutdown.load(std::memory_order_acquire))
            break;
        RunBatch(index);
        g_done[index].Signal();
    }
}
#endif

bool CreateWorker(int slot, const char *name)
{
#if defined(__vita__)
    // 64 KiB matches every other worker in the port. One item's shading
    // scratch is about 4 KiB and the helpers add no large frames.
    constexpr int kStack = 64 * 1024;
    const int affinity = (slot == 0) ? SCE_KERNEL_CPU_MASK_USER_1 : SCE_KERNEL_CPU_MASK_USER_2;
    SceUID uid = sceKernelCreateThread(name, WorkerEntry, 0x10000100, kStack, 0, affinity, nullptr);
    if (uid < 0)
        uid = sceKernelCreateThread(name, WorkerEntry, 0x10000100, kStack, 0, 0, nullptr);
    if (uid < 0)
        uid = sceKernelCreateThread(name, WorkerEntry, 0x10000110, kStack, 0, 0, nullptr);
    if (uid < 0)
        return false;
    // The worker index travels in the thread argument, not the argc value.
    if (sceKernelStartThread(uid, sizeof(int), &slot) < 0)
    {
        sceKernelDeleteThread(uid);
        return false;
    }
    g_threads[slot] = uid;
    return true;
#else
    (void)name;
    try
    {
        g_threads[slot] = std::thread(WorkerEntry, slot);
    }
    catch (...)
    {
        return false;
    }
    return true;
#endif
}

void DestroyWorkers(int count)
{
    g_shutdown.store(true, std::memory_order_release);
    for (int i = 0; i < count; ++i)
        g_wake[i].Signal();

#if defined(__vita__)
    for (int i = 0; i < count; ++i)
    {
        if (g_threads[i] >= 0)
        {
            sceKernelWaitThreadEnd(g_threads[i], nullptr, nullptr);
            sceKernelDeleteThread(g_threads[i]);
            g_threads[i] = -1;
        }
    }
#else
    for (int i = 0; i < count; ++i)
    {
        if (g_threads[i].joinable())
            g_threads[i].join();
    }
#endif
}

/// Serial body of Close(): every published slot runs in order on the caller.
void RunSerial(int count)
{
    RunFn fn = g_run.load(std::memory_order_relaxed);
    void *ctx = g_ctx.load(std::memory_order_relaxed);
    for (int i = 0; i < count; ++i)
        fn(ctx, 0, i);
}
} // namespace

int Start(int workers)
{
    const int live = g_workers.load(std::memory_order_acquire);
    if (live > 0)
        return live;
    if (workers <= 0)
        return 0;
    if (workers > kMaxWorkers)
        workers = kMaxWorkers;

    for (int i = 0; i < workers; ++i)
    {
        char name[16];
        name[0] = 'f';
        name[1] = 'f';
        name[2] = 'v';
        name[3] = '_';
        name[4] = 'l';
        name[5] = 'p';
        name[6] = (char)('0' + i);
        name[7] = '\0';
        if (!g_wake[i].Create(name) || !g_done[i].Create(name))
        {
            for (int j = 0; j <= i; ++j)
            {
                g_wake[j].Destroy();
                g_done[j].Destroy();
            }
            return 0;
        }
    }

    g_shutdown.store(false, std::memory_order_release);
    // The workers inherit the arithmetic mode of the thread that starts them.
    g_fpscr = ReadFpscr() & kFpscrArithmetic;
    static const char *const kNames[kMaxWorkers] = {"ffv_lp0", "ffv_lp1"};
    int started = 0;
    for (int i = 0; i < workers; ++i)
    {
        if (!CreateWorker(i, kNames[i]))
            break;
        ++started;
    }

    for (int i = started; i < workers; ++i)
    {
        g_wake[i].Destroy();
        g_done[i].Destroy();
    }
    if (started == 0)
        return 0;

    g_workers.store(started, std::memory_order_release);
    return started;
}

void Stop()
{
    const int live = g_workers.load(std::memory_order_acquire);
    if (live == 0)
        return;

    DestroyWorkers(live);
    g_workers.store(0, std::memory_order_release);

    for (int i = 0; i < live; ++i)
    {
        g_wake[i].Destroy();
        g_done[i].Destroy();
    }

    g_published.store(0, std::memory_order_relaxed);
    g_final.store(-1, std::memory_order_relaxed);
    g_expected.store(0, std::memory_order_relaxed);
}

int Workers()
{
    return g_workers.load(std::memory_order_acquire);
}

bool Offcore()
{
    return g_workers.load(std::memory_order_acquire) > 0;
}

void Open(RunFn fn, void *ctx, int capacity)
{
    g_run.store(fn, std::memory_order_relaxed);
    g_ctx.store(ctx, std::memory_order_relaxed);
    g_capacity.store(capacity > 0 ? capacity : 0, std::memory_order_relaxed);
    g_published.store(0, std::memory_order_relaxed);
    g_next_item.store(0, std::memory_order_relaxed);
    g_final.store(-1, std::memory_order_release);

    const int live = g_workers.load(std::memory_order_acquire);
    if (live == 0)
        return;

    g_expected.store(live, std::memory_order_release);
    for (int i = 0; i < live; ++i)
    {
        // A completion token left over from a batch that Close() did not have
        // to wait for must not count as this batch's completion.
        g_done[i].Drain();
        g_wake[i].Signal();
    }
}

int Alloc()
{
    const int published = g_published.load(std::memory_order_relaxed);
    if (published >= g_capacity.load(std::memory_order_relaxed))
        return -1;
    return published;
}

void Publish(int index)
{
    if (index < 0)
        return;
    g_published.store(index + 1, std::memory_order_release);
}

int Close()
{
    const int count = g_published.load(std::memory_order_acquire);
    const int live = g_workers.load(std::memory_order_acquire);

    if (live == 0)
    {
        RunSerial(count);
        return count;
    }

    g_final.store(count, std::memory_order_release);
    /* Core 0 (main thread) helps drain remaining items using its dedicated
     * inline scratch (worker index == kMaxWorkers) before waiting on workers. */
    while (TryStealItem(kMaxWorkers))
    {
    }
    for (int i = 0; i < live; ++i)
        g_done[i].Wait();
    return count;
}
} // namespace MikuPanLightPool
