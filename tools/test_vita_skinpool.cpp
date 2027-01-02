#include "graphics/graph3d/sg_skinpool.h"

#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <thread>

namespace
{
#define CHECK(expr)                                                                            \
    do                                                                                         \
    {                                                                                          \
        if (!(expr))                                                                           \
        {                                                                                      \
            std::fprintf(stderr, "CHECK failed at %d: %s\n", __LINE__, #expr);                 \
            std::exit(1);                                                                      \
        }                                                                                      \
    } while (0)

struct Counter
{
    std::atomic<unsigned long> count{0};
};

void CountTask(void *opaque)
{
    static_cast<Counter *>(opaque)->count.fetch_add(1, std::memory_order_relaxed);
}

struct Transfer
{
    int input = 0;
    int output = 0;
};

void TransferTask(void *opaque)
{
    Transfer *transfer = static_cast<Transfer *>(opaque);
    transfer->output = transfer->input * 3 + 7;
}

struct FrameCycle
{
    int skin_input = 0;
    int skin_output = 0;
    int enemy_input = 0;
    int enemy_output = 0;
    int core0_output = 0;
};

void MikuSkinTask(void *opaque)
{
    FrameCycle *cycle = static_cast<FrameCycle *>(opaque);
    cycle->skin_output = cycle->skin_input * 2 + 1;
}

void EnemyPrepTask(void *opaque)
{
    FrameCycle *cycle = static_cast<FrameCycle *>(opaque);
    /* The real attached-enemy path may read the finished player pose while
     * Core 0 is rendering independent player/accessory state. */
    cycle->enemy_output = cycle->enemy_input + cycle->skin_output;
}

struct AsyncSkinFrame
{
    static constexpr int kVertices = 256;

    int input[kVertices] = {};
    int staged_pos[kVertices] = {};
    int staged_nrm[kVertices] = {};
    int core0_independent[kVertices] = {};
    std::atomic<unsigned> ready{0};
    unsigned frame = 0;
};

void AsyncSkinTask(void *opaque)
{
    AsyncSkinFrame *job = static_cast<AsyncSkinFrame *>(opaque);

    /* Mirror the enemy pre-skinning contract: the worker writes only its
     * private staging arrays, then publishes one release marker. Core 0 keeps
     * writing disjoint render state until Wait() establishes the edge. */
    for (int i = 0; i < AsyncSkinFrame::kVertices; ++i)
    {
        job->staged_pos[i] = job->input[i] * 5 + 11;
        job->staged_nrm[i] = job->input[i] * 7 + 13;
    }
    job->ready.store(job->frame, std::memory_order_release);
}

struct Gate
{
    std::atomic<bool> entered{false};
    std::atomic<bool> release{false};
};

void GatedTask(void *opaque)
{
    Gate *gate = static_cast<Gate *>(opaque);
    gate->entered.store(true, std::memory_order_release);
    while (!gate->release.load(std::memory_order_acquire))
        std::this_thread::yield();
}

void SlowTask(void *opaque)
{
    std::this_thread::sleep_for(std::chrono::milliseconds(25));
    CountTask(opaque);
}

void SpinUntil(const std::atomic<bool> &flag)
{
    while (!flag.load(std::memory_order_acquire))
        std::this_thread::yield();
}
} // namespace

int main()
{
    using namespace MikuPanSkinPool;

    CHECK(!IsActive());
    CHECK(!Submit(CountTask, nullptr));
    Wait();
    Shutdown();

    CHECK(Start());
    CHECK(IsActive());
    CHECK(Start());
    CHECK(IsActive());

    Counter counter;
    CHECK(Submit(CountTask, &counter));
    Wait();
    CHECK(counter.count.load(std::memory_order_relaxed) == 1);
    Wait();

    Transfer transfer;
    transfer.input = 123;
    CHECK(Submit(TransferTask, &transfer));
    Wait();
    CHECK(transfer.output == 376);

    Gate gate;
    CHECK(Submit(GatedTask, &gate));
    SpinUntil(gate.entered);
    CHECK(!Submit(CountTask, &counter));
    gate.release.store(true, std::memory_order_release);
    Wait();
    CHECK(Submit(CountTask, &counter));
    Wait();
    CHECK(counter.count.load(std::memory_order_relaxed) == 2);

    const auto slow_begin = std::chrono::steady_clock::now();
    CHECK(Submit(SlowTask, &counter));
    Wait();
    const auto slow_end = std::chrono::steady_clock::now();
    CHECK(counter.count.load(std::memory_order_relaxed) == 3);
    CHECK(slow_end - slow_begin >= std::chrono::milliseconds(20));

    CHECK(Submit(CountTask, &counter));
    std::this_thread::sleep_for(std::chrono::milliseconds(3));
    Wait();
    const auto fast_begin = std::chrono::steady_clock::now();
    Wait();
    Wait();
    const auto fast_end = std::chrono::steady_clock::now();
    CHECK(counter.count.load(std::memory_order_relaxed) == 4);
    CHECK(fast_end - fast_begin < std::chrono::milliseconds(5));

    constexpr unsigned long stress_count = 12000;
    for (unsigned long i = 0; i < stress_count; ++i)
    {
        CHECK(Submit(CountTask, &counter));
        if ((i & 7) == 0)
        {
            while (counter.count.load(std::memory_order_acquire) < 4 + i + 1)
                std::this_thread::yield();
        }
        Wait();
    }
    CHECK(counter.count.load(std::memory_order_relaxed) == 4 + stress_count);

    for (int frame = 0; frame < 64; ++frame)
    {
        FrameCycle cycle;
        cycle.skin_input = 1000 + frame;
        CHECK(Submit(MikuSkinTask, &cycle));
        Wait();
        CHECK(cycle.skin_output == (1000 + frame) * 2 + 1);

        struct Grain { unsigned key, result; } grain{unsigned(frame), 0};
        CHECK(Submit([](void *p) {
            auto &job = *static_cast<Grain *>(p);
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
            job.result = job.key + 9;
        }, &grain));
        Wait();
        CHECK(grain.result == unsigned(frame) + 9);
        cycle.enemy_input = 2000 + frame;
        CHECK(Submit(EnemyPrepTask, &cycle));
        cycle.core0_output = 3000 + frame;
        Wait();
        CHECK(cycle.enemy_output == (2000 + frame) + (1000 + frame) * 2 + 1);
        CHECK(cycle.core0_output == 3000 + frame);
    }

    for (unsigned frame = 0; frame < 32; ++frame)
    {
        AsyncSkinFrame job;
        job.frame = frame + 1;
        for (int i = 0; i < AsyncSkinFrame::kVertices; ++i)
            job.input[i] = (int)frame * 17 + i;

        CHECK(Submit(AsyncSkinTask, &job));
        for (int i = 0; i < AsyncSkinFrame::kVertices; ++i)
            job.core0_independent[i] = (int)frame * 29 + i * 3;
        Wait();

        CHECK(job.ready.load(std::memory_order_acquire) == job.frame);
        for (int i = 0; i < AsyncSkinFrame::kVertices; ++i)
        {
            CHECK(job.staged_pos[i] == job.input[i] * 5 + 11);
            CHECK(job.staged_nrm[i] == job.input[i] * 7 + 13);
            CHECK(job.core0_independent[i] == (int)frame * 29 + i * 3);
        }
    }

    // A band descriptor lives on the producer stack only until Wait.
    struct Band { unsigned output[128]{}; } band;
    CHECK(Submit([](void *ptr){
        auto &b=*static_cast<Band *>(ptr);
        std::this_thread::sleep_for(std::chrono::milliseconds(8));
        for (unsigned i=64;i<128;++i) b.output[i]=i+1;
    }, &band));
    for (unsigned i=0;i<64;++i) band.output[i]=i+1;
    Wait();
    for (unsigned i=0;i<128;++i) CHECK(band.output[i]==i+1);
    CHECK(Submit(SlowTask, &counter));
    Shutdown();
    CHECK(counter.count.load(std::memory_order_relaxed) == 5 + stress_count);
    CHECK(!IsActive());
    Shutdown();
    CHECK(!Submit(CountTask, &counter));

    for (int cycle = 0; cycle < 2; ++cycle)
    {
        CHECK(Start());
        CHECK(Submit(TransferTask, &transfer));
        Wait();
        Shutdown();
    }
    CHECK(transfer.output == 376);

    std::puts("Skinpool stress, async staging publication, fast-path, parked wait, busy submit and restart checks passed");
    return 0;
}
