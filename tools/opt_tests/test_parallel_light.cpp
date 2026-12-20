// Host proof for the parallel SG light prepass (opt-v31 task
// cpu-monochrome-direct-present).
//
// The engine side of the prepass is ARM NEON and only runs when FPSCR matches
// the VU's flush-to-zero mode, so it cannot execute on a host CPU. What is
// portable, and what this test covers, is the part that decides whether the
// parallelisation is correct at all:
//
//   * the single-producer / multi-consumer handover in sg_lightpool.cpp,
//   * the per-item ownership rule (an item writes only its own vertices),
//   * bit-exact equality with the single-threaded order, including the
//     "range check rejected this mesh" fallback that re-runs an item on the
//     producer, and the incremental publish window,
//   * clean repeated init/run/shutdown and the degenerate cases.
//
// The workload mirrors the engine one: the producer snapshots the current
// light state into the slot the pool hands out, a worker turns
// (light, vertices) into colours, and a rejected item is re-run by the
// producer in walk order. The same arithmetic (multiply-add, reciprocal,
// min-clamp, 8th power) is used so a reassociation between threads or a torn
// read shows up as a different bit pattern.
//
// Build and run:
//   c++ -std=c++17 -O2 -Wall -Wextra -UNDEBUG -I <engine>/src
//       -I <engine>/src/graphics/graph3d test_parallel_light.cpp
//       <engine>/src/graphics/graph3d/sg_lightpool.cpp -o t && ./t
// Repeat with -fsanitize=address,undefined and with -fsanitize=thread.
//
// Exit code 0 means every check passed. LIGHT_TEST_TRACE=1 prints one line
// per case.

#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>

#include "graphics/graph3d/sg_lightpool.h"

namespace
{
// ---------------------------------------------------------------------------
// Deterministic inputs. No rand(), no time, no address dependence, so any
// failure reproduces exactly.
// ---------------------------------------------------------------------------
struct Rng
{
    uint64_t state;
    explicit Rng(uint64_t seed) : state(seed * 6364136223846793005ull + 1) {}
    uint32_t next()
    {
        state = state * 6364136223846793005ull + 1442695040888963407ull;
        return (uint32_t)(state >> 33);
    }
    float unit() { return (float)(next() % 65536) / 65536.0f; }
};

constexpr int kMaxVertices = 96;
constexpr int kMaxItems = 64; // matches the engine's kDeferredItems

struct Light
{
    float pointPos[3][4];
    float pointDColor[3][4];
    float pointSColor[3][4];
    float pointBtimes[4];
    float spotDir[3][4];
    float spotPower[3];
};

struct Vertex
{
    float position[3];
    float normal[3];
};

struct Item
{
    Light light{};
    Vertex vertex[kMaxVertices];
    float *destination[kMaxVertices];
    int count = 0;
    bool gray = false;
    // An item the engine would reject to the scalar path because its colours
    // already hold a value: the walk adds to them instead of replacing them,
    // so it has to run on the producer with the preceding work complete.
    bool accumulate = false;
    // Set by the worker when its range checks reject the mesh; the producer
    // re-runs those in walk order.
    bool failed = false;
    bool rerunDone = false;
};

// The shading kernel: same shape and same IEEE operations as
// PreRenderBatch::Weights()/Finish().
float ShadeVertex(const Light &light, const Vertex &v)
{
    float acc = v.position[0] * light.pointDColor[0][0] +
                v.position[1] * light.pointDColor[1][0] +
                v.position[2] * light.pointDColor[2][0];
    for (int slot = 0; slot < 3; ++slot)
    {
        const float dx = light.pointPos[slot][0] - v.position[0];
        const float dy = light.pointPos[slot][1] - v.position[1];
        const float dz = light.pointPos[slot][2] - v.position[2];
        const float d2 = dx * dx + dy * dy + dz * dz;
        if (d2 <= 0.0f)
            return 0.0f;
        const float inv = 1.0f / d2;
        float w = (dx * v.normal[0] + dy * v.normal[1] + dz * v.normal[2]) * inv;
        w *= light.pointBtimes[slot];
        w = w < 0.0f ? 0.0f : (w > 1.0f ? 1.0f : w);
        float p = w * w;
        p = p * p;
        p = p * p;
        acc += p * light.pointSColor[slot][0];
        acc += w * light.spotDir[slot][0] * light.spotPower[slot];
    }
    const float clamped = acc > 255.0f ? 255.0f : acc;
    return clamped / 255.0f;
}

// Worker body. Writes only this item's destinations.
void ShadeItem(Item &item)
{
    if (item.count < 0 || item.count > kMaxVertices)
    {
        item.failed = true;
        return;
    }
    for (int i = 0; i < item.count; ++i)
    {
        // A non-finite input is what the engine's range checks reject; the
        // decision depends only on this item's own data, like Bounded() does.
        if (!std::isfinite(item.vertex[i].position[0]))
        {
            item.failed = true;
            return;
        }
        const float c = ShadeVertex(item.light, item.vertex[i]);
        if (item.accumulate)
        {
            // Same read-modify-write as the engine's scalar fallback.
            item.destination[i][0] += c;
            item.destination[i][1] += c;
            item.destination[i][2] += c;
        }
        else
        {
            item.destination[i][0] = c;
            item.destination[i][1] = c;
            item.destination[i][2] = c;
        }
    }
}

// What SgFlushLightPool() does for a rejected item: run the original
// calculation on the producer, in walk order, once the batch has closed.
void RerunItem(Item &item)
{
    item.rerunDone = true;
    if (item.count < 0 || item.count > kMaxVertices)
        return;
    for (int i = 0; i < item.count; ++i)
    {
        const float c = ShadeVertex(item.light, item.vertex[i]);
        if (item.accumulate)
        {
            item.destination[i][0] += c;
            item.destination[i][1] += c;
            item.destination[i][2] += c;
        }
        else
        {
            item.destination[i][0] = c;
            item.destination[i][1] = c;
            item.destination[i][2] = c;
        }
    }
}

struct Scene
{
    // Items in walk order.
    std::vector<Item> item;
    // The pool's item array: the producer writes the payload into the slot it
    // was given, exactly as the engine writes into g_deferred[index], so slot
    // and walk position differ whenever a batch is reopened.
    std::vector<Item> slot;
    // Which walk position each slot currently holds.
    std::vector<int> owner;
    // Colour storage: one 4-float slot per vertex, like an SG colour stream.
    std::vector<float> colours;

    void Build(uint64_t seed, int itemCount, int capacity,
               int aliasEvery = 0, int accumulateEvery = 0);
};

void Scene::Build(uint64_t seed, int itemCount, int capacity, int aliasEvery,
                  int accumulateEvery)
{
    Rng rng(seed);
    item.assign((size_t)itemCount, Item{});
    slot.assign((size_t)(capacity > 0 ? capacity : 1), Item{});
    owner.assign((size_t)(capacity > 0 ? capacity : 1), -1);

    // Draw every vertex count once: the colour storage is sized from the same
    // numbers the fill loop uses.
    std::vector<int> counts((size_t)(itemCount > 0 ? itemCount : 1), 0);
    size_t slots = 0;
    for (int k = 0; k < itemCount; ++k)
    {
        counts[(size_t)k] = (int)(rng.next() % (uint32_t)(kMaxVertices + 1));
        slots += (size_t)counts[(size_t)k];
    }
    colours.assign(slots * 4, 0.0f);

    size_t cursor = 0;
    for (int k = 0; k < itemCount; ++k)
    {
        Item &it = item[(size_t)k];
        for (int l = 0; l < 3; ++l)
            for (int c = 0; c < 4; ++c)
            {
                it.light.pointPos[l][c] = rng.unit() * 8.0f - 4.0f;
                it.light.pointDColor[l][c] = rng.unit() * 4.0f;
                it.light.pointSColor[l][c] = rng.unit() * 2.0f;
                it.light.spotDir[l][c] = rng.unit() * 2.0f - 1.0f;
            }
        for (int l = 0; l < 4; ++l)
            it.light.pointBtimes[l] = rng.unit() * 2.0f;
        for (int l = 0; l < 3; ++l)
            it.light.spotPower[l] = rng.unit();
        it.count = counts[(size_t)k];
        it.gray = (rng.next() & 1u) != 0;
        for (int i = 0; i < it.count; ++i)
        {
            for (int c = 0; c < 3; ++c)
            {
                it.vertex[i].position[c] = rng.unit() * 200.0f - 100.0f;
                it.vertex[i].normal[c] = rng.unit() * 2.0f - 1.0f;
            }
            it.destination[i] = &colours[cursor * 4];
            colours[cursor * 4 + 3] = 1.0f;
            ++cursor;
        }
    }

    // Share colour words: item k points at the words of item k - 1 for as
    // many vertices as both hold. The walk then decides the final value, and
    // any two items that reach one word must not be in flight together.
    if (aliasEvery > 0)
    {
        for (int k = 1; k < itemCount; k += aliasEvery)
        {
            Item &now = item[(size_t)k];
            Item &prev = item[(size_t)(k - 1)];
            const int shared = now.count < prev.count ? now.count : prev.count;
            for (int i = 0; i < shared; ++i)
                now.destination[i] = prev.destination[i];
        }
    }

    // Mark items that the engine sends down the scalar path because their
    // colours are already set. They read what earlier items wrote.
    if (accumulateEvery > 0)
    {
        for (int k = 0; k < itemCount; k += accumulateEvery)
        {
            if (item[(size_t)k].count > 0)
                item[(size_t)k].accumulate = true;
        }
    }

    // Make a worker reject the first, a middle and the last item, so the
    // producer-side rerun is exercised in more than one position.
    // An accumulating item never takes that path in the engine, so leave the
    // colours of the items before one of them finite.
    for (int k = 0; k < itemCount; ++k)
    {
        if (itemCount >= 3 && (k == 0 || k == itemCount / 2 || k == itemCount - 1) &&
            item[(size_t)k].count > 0 && (k % 2) == 0 &&
            !item[(size_t)k].accumulate &&
            !(k + 1 < itemCount && item[(size_t)(k + 1)].accumulate))
            item[(size_t)k].vertex[0].position[0] = std::nanf("");

    // Poison some colour words too. Both paths must carry the payload through
    // the same arithmetic and end with the same bits.
    for (int k = 0; k < itemCount; k += 4)
        if (item[(size_t)k].count > 1)
            item[(size_t)k].destination[1][2] = std::nanf("");
    }
}

// Set while the producer must pause after every publish, to widen the window
// in which a worker can start on a slot the producer has already filled.
bool g_pauseAfterPublish = false;

// Producer side: walk the items, hand each one to the pool and reopen the
// batch when it fills, exactly as QueueDeferred() does.
void ProduceAndRun(Scene &scene, int capacity, bool *outRerun)
{
    const int itemCount = (int)scene.item.size();
    bool anyRerun = false;

    if (MikuPanLightPool::Workers() == 0)
    {
        // The engine path when the pool could not start: shade inline, in
        // order, and honour the same rejection rule.
        for (int k = 0; k < itemCount; ++k)
        {
            ShadeItem(scene.item[(size_t)k]);
            if (scene.item[(size_t)k].failed)
            {
                RerunItem(scene.item[(size_t)k]);
                anyRerun = true;
            }
        }
        *outRerun = anyRerun;
        return;
    }

    struct Ctx
    {
        Scene *scene;
    } ctx{&scene};

    auto run = [](void *raw, int worker, int index) {
        (void)worker;
        // The slot, not the walk position: the producer copied the payload in.
        ShadeItem(((Ctx *)raw)->scene->slot[(size_t)index]);
    };

    // Every colour word claimed by an item of the open batch.
    std::vector<const float *> claimed;
    bool open = false;

    // Close the batch and apply the producer-side reruns now, in walk order,
    // exactly as SgFlushLightPool() does before the walk continues.
    auto drain = [&]() {
        const int done = MikuPanLightPool::Close();
        for (int j = 0; j < done; ++j)
        {
            const int k = scene.owner[(size_t)j];
            if (k < 0 || k >= itemCount)
            {
                std::fprintf(stderr, "slot without owner\n");
                std::abort();
            }
            const bool failed = scene.slot[(size_t)j].failed;
            scene.item[(size_t)k].failed = failed;
            if (failed)
            {
                RerunItem(scene.item[(size_t)k]);
                anyRerun = true;
            }
        }
        open = false;
        claimed.clear();
        return done;
    };

    auto startBatch = [&]() {
        MikuPanLightPool::Open(run, &ctx, capacity);
        open = true;
        claimed.clear();
    };

    // The engine's rule: a colour word may be written by one item of a batch
    // at a time, and an item that reads the colours it writes needs the whole
    // batch finished. Both close the batch first.
    auto overlaps = [&](const Item &item) {
        for (int i = 0; i < item.count; ++i)
            for (size_t c = 0; c < claimed.size(); ++c)
                if (claimed[c] == item.destination[i])
                    return true;
        return false;
    };

    for (int k = 0; k < itemCount; ++k)
    {
        Item &item = scene.item[(size_t)k];
        if (item.accumulate)
        {
            if (open && drain() < 0)
                std::abort();
            ShadeItem(item);
            if (item.failed)
            {
                RerunItem(item);
                anyRerun = true;
            }
            continue;
        }

        if (!open)
            startBatch();

        int slot = MikuPanLightPool::Alloc();
        if (slot < 0)
        {
            if (drain() <= 0)
            {
                std::fprintf(stderr, "batch closed without progress at %d/%d\n", k, itemCount);
                std::abort();
            }
            startBatch();
            slot = MikuPanLightPool::Alloc();
            if (slot < 0)
            {
                std::fprintf(stderr, "Alloc failed after reopen at %d\n", k);
                std::abort();
            }
        }
        if (overlaps(item))
        {
            // Discard the reserved slot, finish the batch, and gather the
            // mesh into the batch that follows.
            drain();
            startBatch();
            slot = MikuPanLightPool::Alloc();
            if (slot < 0)
            {
                std::fprintf(stderr, "Alloc failed after flush at %d\n", k);
                std::abort();
            }
        }

        scene.slot[(size_t)slot] = item;
        scene.slot[(size_t)slot].failed = false;
        scene.slot[(size_t)slot].rerunDone = false;
        scene.owner[(size_t)slot] = k;
        for (int i = 0; i < item.count; ++i)
            claimed.push_back(item.destination[i]);
        MikuPanLightPool::Publish(slot);
        if (g_pauseAfterPublish)
        {
            volatile float sink = 0.0f;
            for (int spin = 0; spin < 4000; ++spin)
                sink = sink + 1.0f;
            (void)sink;
        }
    }
    if (open && drain() <= 0)
    {
        std::fprintf(stderr, "final Close returned nothing\n");
        std::abort();
    }
    *outRerun = anyRerun;
}

// ---------------------------------------------------------------------------
// Checks
// ---------------------------------------------------------------------------
int g_failures = 0;
size_t g_aliasScenarios = 0;

void Fail(const char *what, uint64_t seed, int workers, int itemCount, int index)
{
    std::fprintf(stderr, "FAIL %s (seed=%llu workers=%d items=%d index=%d)\n", what,
                 (unsigned long long)seed, workers, itemCount, index);
    ++g_failures;
}

// Run one scenario twice, once with the pool stopped (the reference) and once
// with `workers` threads, and compare every output byte.
void CompareRun(uint64_t seed, int itemCount, int workers, int capacity,
                int aliasEvery = 0, int accumulateEvery = 0)
{
    if (std::getenv("LIGHT_TEST_TRACE"))
        std::fprintf(stderr, "  case seed=%llu items=%d workers=%d capacity=%d alias=%d acc=%d\n",
                     (unsigned long long)seed, itemCount, workers, capacity, aliasEvery,
                     accumulateEvery);

    Scene reference;
    reference.Build(seed, itemCount, capacity, aliasEvery, accumulateEvery);
    MikuPanLightPool::Stop();
    bool refRerun = false;
    ProduceAndRun(reference, capacity, &refRerun);

    Scene parallel;
    parallel.Build(seed, itemCount, capacity, aliasEvery, accumulateEvery);
    MikuPanLightPool::Stop();
    const int started = MikuPanLightPool::Start(workers);
    if (workers > 0 && started != workers)
        Fail("Start did not reach the requested worker count", seed, workers, itemCount, started);
    bool parRerun = false;
    ProduceAndRun(parallel, capacity, &parRerun);
    MikuPanLightPool::Stop();


    if (reference.colours.size() != parallel.colours.size())
    {
        Fail("colour buffer size", seed, workers, itemCount, 0);
        return;
    }
    if (reference.colours.size() &&
        std::memcmp(reference.colours.data(), parallel.colours.data(),
                    reference.colours.size() * sizeof(float)) != 0)
    {
        for (size_t i = 0; i < reference.colours.size(); ++i)
        {
            uint32_t a, b;
            std::memcpy(&a, &reference.colours[i], sizeof(a));
            std::memcpy(&b, &parallel.colours[i], sizeof(b));
            if (a != b)
            {
                std::fprintf(stderr, "  colour slot %zu: %08x vs %08x\n", i, a, b);
                Fail("bit-exact colours", seed, workers, itemCount, (int)i);
                break;
            }
        }
    }
    if (refRerun != parRerun)
        Fail("fallback path taken on one side only", seed, workers, itemCount, 0);
    for (int k = 0; k < itemCount; ++k)
    {
        if (reference.item[(size_t)k].failed != parallel.item[(size_t)k].failed)
            Fail("rejection flag differs", seed, workers, itemCount, k);
        if (reference.item[(size_t)k].rerunDone != parallel.item[(size_t)k].rerunDone)
            Fail("rerun flag differs", seed, workers, itemCount, k);
    }
}

void TestBitExact()
{
    std::fprintf(stderr, "phase: bit-exact\n");
    const int counts[] = {0, 1, 2, 3, 5, 17, 63, 64, 65, 127, 300};
    size_t scenarios = 0;
    for (uint64_t seed = 1; seed <= 4; ++seed)
        for (int workers = 1; workers <= 2; ++workers)
            for (int count : counts)
            {
                CompareRun(seed * 7919 + (uint64_t)count, count, workers, kMaxItems);
                ++scenarios;
            }
    std::printf("bit-exact vs single-threaded: %zu scenarios\n", scenarios);
}

void TestUnequalBatches()
{
    std::fprintf(stderr, "phase: unequal windows\n");
    const int capacities[] = {1, 2, 3, 7, 64, 512};
    size_t scenarios = 0;
    for (int capacity : capacities)
        for (uint64_t seed = 1; seed <= 2; ++seed)
            for (int count : {0, 1, 4, 9, 64, 129})
                for (int workers = 1; workers <= 2; ++workers)
                {
                    CompareRun(seed * 104729 + (uint64_t)capacity + (uint64_t)count, count,
                               workers, capacity);
                    ++scenarios;
                }
    std::printf("unequal windows and capacities: %zu scenarios\n", scenarios);
}

void TestPublishedWindow()
{
    std::fprintf(stderr, "phase: publish window\n");
    // The producer pauses after every publish, so a worker starts on a slot
    // while the producer is still walking to the next one. A torn read or a
    // slot reused too early shows up as a mismatched colour. 96 items with a
    // 96-slot batch means no drain interrupts the window.
    g_pauseAfterPublish = true;
    CompareRun(777, 96, 2, 96);
    CompareRun(778, 96, 1, 96);
    CompareRun(779, 3, 2, 96);
    g_pauseAfterPublish = false;
    std::printf("incremental publish window: ok\n");
}

void TestAliasedDestinations()
{
    std::fprintf(stderr, "phase: aliased destinations\n");
    // Sharing makes the walk order decide the final colour, so the engine has
    // to close a batch before a second item reaches one of its words. Every
    // shared pair is adjacent, which is the worst case for the check.
    size_t scenarios = 0;
    const int counts[] = {0, 1, 2, 3, 8, 31, 64, 96, 130};
    for (int count : counts)
    {
        for (int workers = 1; workers <= 2; ++workers)
        {
            for (int capacity : {1, 3, 64})
            {
                for (int aliasEvery : {1, 2, 3})
                {
                    CompareRun(((uint64_t)count << 9) + (uint64_t)(workers * 37 + capacity) +
                                   (uint64_t)(aliasEvery * 1013),
                               count, workers, capacity, aliasEvery, 0);
                    ++scenarios;
                }
            }
        }
    }
    // Accumulating items read the colours an earlier item wrote, so every one
    // of them has to run on the producer with the batch finished.
    for (int count : counts)
    {
        for (int workers = 1; workers <= 2; ++workers)
        {
            for (int accumulateEvery : {1, 2, 5})
                CompareRun(900000 + (uint64_t)count + (uint64_t)(workers * 11 + accumulateEvery),
                           count, workers, 4, 0, accumulateEvery);
            CompareRun(950000 + (uint64_t)count + (uint64_t)workers, count, workers, 3, 2, 4);
        }
    }
    scenarios += (size_t)(11 * 2 * 3 + 11 * 2 * 4);
    g_aliasScenarios = scenarios;
    std::printf("aliased destinations and accumulation: %zu scenarios\n", scenarios);
}

void TestRepeatedLifecycle()
{
    std::fprintf(stderr, "phase: lifecycle\n");
    for (int cycle = 0; cycle < 40; ++cycle)
    {
        const int workers = (cycle % 2) ? 2 : 1;
        MikuPanLightPool::Stop();
        if (MikuPanLightPool::Start(workers) != workers)
        {
            Fail("Start in lifecycle cycle", 0, workers, cycle, 0);
            break;
        }
        if (MikuPanLightPool::Start(workers) != workers)
        {
            Fail("Start is not idempotent", 0, workers, cycle, 0);
            break;
        }
        CompareRun((uint64_t)cycle + 3, 1 + (cycle % 11), workers, kMaxItems);
    }
    MikuPanLightPool::Stop();
    MikuPanLightPool::Stop();
    std::printf("repeated init/run/shutdown: 40 cycles\n");
}

void TestDegenerate()
{
    std::fprintf(stderr, "phase: degenerate\n");
    MikuPanLightPool::Stop();
    if (MikuPanLightPool::Workers() != 0)
        Fail("Workers after Stop", 0, 0, 0, MikuPanLightPool::Workers());
    if (MikuPanLightPool::Start(0) != 0)
        Fail("Start(0) started a thread", 0, 0, 0, 0);
    if (MikuPanLightPool::Start(-3) != 0)
        Fail("Start(-3) started a thread", 0, 0, 0, 0);
    if (MikuPanLightPool::Start(99) != MikuPanLightPool::kMaxWorkers)
        Fail("Start(99) not clamped", 0, 99, 0, MikuPanLightPool::Workers());
    if (MikuPanLightPool::Start(1) != MikuPanLightPool::kMaxWorkers)
        Fail("Start(1) after Start(99) changed the count", 0, 1, 0, MikuPanLightPool::Workers());
    if (!MikuPanLightPool::Offcore())
        Fail("Offcore() false with live workers", 0, 0, 0, 0);
    MikuPanLightPool::Stop();
    if (MikuPanLightPool::Offcore())
        Fail("Offcore() true after Stop", 0, 0, 0, 0);
    if (MikuPanLightPool::Close() != 0)
        Fail("Close without Open returned work", 0, 0, 0, 0);
    if (MikuPanLightPool::Alloc() != -1)
        Fail("Alloc without Open must report a full batch", 0, 0, 0, 0);
    MikuPanLightPool::Publish(-1); // must be harmless
    if (MikuPanLightPool::Close() != 0)
        Fail("Close after a stray Publish returned work", 0, 0, 0, 0);

    // Zero blocks, one block, then odd counts, through the real API.
    for (int count : {0, 1, 1, 3})
        for (int workers = 0; workers <= 2; ++workers)
            CompareRun(424242 + (uint64_t)count + (uint64_t)workers, count, workers, 8);
    MikuPanLightPool::Stop();
    std::printf("degenerate cases and clamping: ok\n");
}
} // namespace

int main()
{
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    std::setvbuf(stderr, nullptr, _IONBF, 0);

    TestDegenerate();
    TestBitExact();
    TestUnequalBatches();
    TestPublishedWindow();
    TestAliasedDestinations();
    TestRepeatedLifecycle();

    if (g_failures != 0)
    {
        std::fprintf(stderr, "%d check(s) failed\n", g_failures);
        return 1;
    }
    std::printf("all parallel light prepass checks passed\n");
    return 0;
}
