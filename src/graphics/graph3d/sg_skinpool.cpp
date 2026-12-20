#include "sg_skinpool.h"

#include <stdint.h>

#include <atomic>

#if defined(__vita__)
#include <psp2/kernel/threadmgr.h>
#else
#include <condition_variable>
#include <mutex>
#include <thread>
#endif

namespace MikuPanSkinPool
{
namespace
{
constexpr int kSpinLimit = 500;
constexpr int kIdleYieldSpin = 10000;
constexpr unsigned kFpscrArithmetic = 0x07ff0000U;

inline void Relax()
{
#if defined(__arm__) || defined(__aarch64__)
    __asm__ volatile("yield" ::: "memory");
#elif defined(__i386__) || defined(__x86_64__)
    __asm__ volatile("pause" ::: "memory");
#endif
}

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
    bool signaled = false;

    bool Create(const char *name)
    {
        (void)name;
        std::lock_guard<std::mutex> lock(mutex);
        signaled = false;
        return true;
    }

    void Destroy()
    {
        std::lock_guard<std::mutex> lock(mutex);
        signaled = false;
    }

    void Signal()
    {
        {
            std::lock_guard<std::mutex> lock(mutex);
            signaled = true;
        }
        cv.notify_one();
    }

    void Wait()
    {
        std::unique_lock<std::mutex> lock(mutex);
        cv.wait(lock, [this] { return signaled; });
        signaled = false;
    }

    void Drain()
    {
        std::lock_guard<std::mutex> lock(mutex);
        signaled = false;
    }
#endif
};

constexpr uint32_t kIdle = 0;
constexpr uint32_t kBusy = 1;

std::atomic<bool> g_active{false};
std::atomic<bool> g_shutdown{false};
std::atomic<uint32_t> g_state{kIdle};
std::atomic<uint64_t> g_submitted{0};
std::atomic<uint64_t> g_completed{0};
unsigned g_fpscr = 0;
TaskFn g_task_fn = nullptr;
void *g_task_ctx = nullptr;
Event g_wake;
Event g_done;

bool Complete()
{
    const uint64_t submitted = g_submitted.load(std::memory_order_acquire);
    return g_completed.load(std::memory_order_acquire) == submitted;
}

void WorkerBody()
{
    WriteFpscr((ReadFpscr() & ~kFpscrArithmetic) | g_fpscr);
    for (;;)
    {
        g_wake.Wait();
        if (g_shutdown.load(std::memory_order_acquire))
            break;

        const uint64_t ticket = g_submitted.load(std::memory_order_acquire);
        if (ticket == g_completed.load(std::memory_order_acquire))
            continue;

        TaskFn fn = g_task_fn;
        void *ctx = g_task_ctx;
        fn(ctx);

        g_completed.store(ticket, std::memory_order_release);
        g_done.Signal();
        g_state.store(kIdle, std::memory_order_release);
    }
}

#if defined(__vita__)
SceUID g_thread = -1;

int WorkerEntry(unsigned int argc, void *arg)
{
    (void)argc;
    (void)arg;
    WorkerBody();
    return 0;
}
#else
std::thread g_thread;

void WorkerEntry()
{
    WorkerBody();
}
#endif

bool CreateWorker()
{
#if defined(__vita__)
    constexpr int kStack = 64 * 1024;
    const int affinity = SCE_KERNEL_CPU_MASK_USER_1 | SCE_KERNEL_CPU_MASK_USER_2;
    SceUID uid = sceKernelCreateThread("MikuPanSkinWorker", WorkerEntry, 0x10000100,
                                       kStack, 0, affinity, nullptr);
    if (uid < 0)
        uid = sceKernelCreateThread("MikuPanSkinWorker", WorkerEntry, 0x10000100,
                                    kStack, 0, 0, nullptr);
    if (uid < 0)
        uid = sceKernelCreateThread("MikuPanSkinWorker", WorkerEntry, 0x10000110,
                                    kStack, 0, 0, nullptr);
    if (uid < 0)
        return false;
    if (sceKernelStartThread(uid, 0, nullptr) < 0)
    {
        sceKernelDeleteThread(uid);
        return false;
    }
    g_thread = uid;
    return true;
#else
    try
    {
        g_thread = std::thread(WorkerEntry);
    }
    catch (...)
    {
        return false;
    }
    return true;
#endif
}

void DestroyWorker()
{
    g_shutdown.store(true, std::memory_order_release);
    g_wake.Signal();

#if defined(__vita__)
    if (g_thread >= 0)
    {
        sceKernelWaitThreadEnd(g_thread, nullptr, nullptr);
        sceKernelDeleteThread(g_thread);
        g_thread = -1;
    }
#else
    if (g_thread.joinable())
        g_thread.join();
#endif
}
} // namespace

bool Start()
{
    if (g_active.load(std::memory_order_acquire))
        return true;

    if (!g_wake.Create("MikuPanSkinWake"))
    {
        return false;
    }
    if (!g_done.Create("MikuPanSkinDone"))
    {
        g_wake.Destroy();
        return false;
    }

    g_shutdown.store(false, std::memory_order_release);
    g_state.store(kIdle, std::memory_order_release);
    g_submitted.store(0, std::memory_order_release);
    g_completed.store(0, std::memory_order_release);
    g_task_fn = nullptr;
    g_task_ctx = nullptr;
    g_fpscr = ReadFpscr() & kFpscrArithmetic;

    if (!CreateWorker())
    {
        g_wake.Destroy();
        g_done.Destroy();
        return false;
    }

    g_active.store(true, std::memory_order_release);
    return true;
}

bool IsActive()
{
    return g_active.load(std::memory_order_acquire);
}

bool Submit(TaskFn fn, void *ctx)
{
    if (fn == nullptr || !IsActive())
        return false;

    uint32_t expected = kIdle;
    if (!g_state.compare_exchange_strong(expected, kBusy,
                                         std::memory_order_acq_rel,
                                         std::memory_order_acquire))
        return false;

    g_done.Drain();
    g_task_fn = fn;
    g_task_ctx = ctx;
    g_submitted.fetch_add(1, std::memory_order_release);
    g_wake.Signal();
    return true;
}

void Wait()
{
    if (!IsActive())
        return;

    int spin = 0;
    while (!Complete())
    {
        if (++spin <= kSpinLimit)
        {
            Relax();
        }
        else
        {
            g_done.Wait();
            spin = 0;
        }
    }

    spin = 0;
    while (g_state.load(std::memory_order_acquire) != kIdle)
    {
        if (++spin > kIdleYieldSpin)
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

void Shutdown()
{
    if (!IsActive())
        return;

    Wait();
    DestroyWorker();
    g_active.store(false, std::memory_order_release);

    g_wake.Destroy();
    g_done.Destroy();
    g_shutdown.store(false, std::memory_order_release);
    g_state.store(kIdle, std::memory_order_release);
    g_submitted.store(0, std::memory_order_release);
    g_completed.store(0, std::memory_order_release);
    g_task_fn = nullptr;
    g_task_ctx = nullptr;
}
} // namespace MikuPanSkinPool
