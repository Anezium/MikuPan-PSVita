// Run tools/test_vita_heap.sh with a host C++17 compiler. No Vita SDK needed.
#include <algorithm>
#include <cassert>
#include <cstdio>
#include <map>
#include <random>
#include <vector>

#define __vita__ 1
#include "../vita/gpu_gxm/gxm_alloc.h"
#undef __vita__

struct Entry
{
    void *ptr;
    bool cdram;
};

// The oracle knows only live ranges. Find the first aligned gap by walking
// them from zero each time, independently of the heap's block list and hints.
struct Pool
{
    GxmLinearHeap heap;
    std::map<size_t, size_t> live;
    size_t used = 0, peak = 0;
    bool cdram;

    explicit Pool(bool c) : cdram(c)
    {
        const auto type = c ? SCE_KERNEL_MEMBLOCK_TYPE_USER_CDRAM_RW
                            : SCE_KERNEL_MEMBLOCK_TYPE_USER_RW_UNCACHE;
        assert(heap.Init("test", type, 256 * 1024, 0));
    }

    ~Pool() { heap.Shutdown(); }

    void check() const
    {
        size_t index = 0, pos = 0, largest = 0, holes = 0;
        auto span = [&](size_t bytes, bool available) {
            if (!bytes) return;
            assert(index < heap.blocks.size());
            const auto &b = heap.blocks[index++];
            assert(b.offset == pos && b.size == bytes && b.free == available);
            if (available)
            {
                ++holes;
                largest = std::max(largest, bytes);
            }
            pos += bytes;
        };
        for (auto [offset, bytes] : live)
        {
            span(offset - pos, true);
            span(bytes, false);
        }
        span(heap.capacity - pos, true);
        assert(index == heap.blocks.size());
        assert(used == heap.used && peak == heap.peak);
        size_t actualLargest, actualHoles;
        heap.Stats(&actualLargest, &actualHoles);
        assert(largest == actualLargest && holes == actualHoles);
    }

    void *alloc(size_t bytes, size_t align)
    {
        void *actual = heap.Alloc(bytes, align);
        align = std::max<size_t>(16, align);
        auto roundUp = [align](size_t n) { return (n + align - 1) / align * align; };
        size_t offset = 0, size = roundUp(bytes);
        for (auto [start, length] : live)
        {
            if (offset + size <= start) break;
            offset = roundUp(start + length);
        }
        if (size && offset + size <= heap.capacity)
        {
            assert(actual == heap.base + offset);
            live.emplace(offset, size);
            used += size;
            peak = std::max(peak, used);
        }
        else
            assert(!actual);
        check();
        return actual;
    }

    void forget(void *p)
    {
        auto it = live.find(uintptr_t(p) - uintptr_t(heap.base));
        if (it == live.end()) return;
        used -= it->second;
        live.erase(it);
    }

    void release(void *p)
    {
        forget(p);
        heap.Free(p);
        check();
    }

    void releaseBatch(const std::vector<Entry> &list)
    {
        const auto *storage = heap.blocks.data();
        for (const auto &e : list)
            if (e.cdram == cdram) forget(e.ptr);
        heap.FreeBatch(list, [&](const Entry &e) { return e.cdram == cdram ? e.ptr : nullptr; });
        assert(storage == heap.blocks.data());
        check();
    }
};

static void checkHoles()
{
    Pool p(false);
    p.alloc(0, 0);
    auto a = p.alloc(1, 1);
    auto b = p.alloc(1, 64); // Leaves 48 bytes between a and b.
    auto c = p.alloc(48, 16); // Exact fit must revisit the padding.
    p.alloc(4096, 4096);
    p.release(a);
    p.release(b);
    p.release(c); // Coalesce on both sides.
    p.release(c);
    p.alloc(4096, 4096);
    auto middle = p.alloc(64, 64);
    p.alloc(p.heap.capacity - p.used, 16);
    p.alloc(16, 16); // Failed search caches the entire heap.
    p.releaseBatch({{middle, false}}); // Isolated hole, no compaction needed.
    assert(p.alloc(64, 16) == middle);
}

static void checkBatches()
{
    Pool cdram(true), lpddr(false);
    std::vector<Entry> pending;
    for (unsigned i = 0; i < 2200; ++i)
    {
        Pool &p = i % 2 ? cdram : lpddr;
        auto *ptr = static_cast<uint8_t *>(p.alloc(1 + i % 100, i % 3 ? 64 : 16));
        assert(ptr);
        if (i % 5 == 0)
        {
            // A wrong heap tag alone must leave this allocation intact.
            pending.push_back({ptr, !p.cdram});
            continue;
        }
        pending.push_back({ptr, p.cdram});
        if (i % 11 == 0)
        {
            pending.push_back({ptr, p.cdram});
            pending.push_back({ptr + 1, p.cdram});
            pending.push_back({ptr, !p.cdram});
        }
    }
    pending.push_back({nullptr, true});
    pending.push_back({lpddr.heap.base + lpddr.heap.capacity, false});
    std::shuffle(pending.begin(), pending.end(), std::mt19937(574));
    for (Pool *p : {&cdram, &lpddr})
    {
        p->releaseBatch({});
        p->releaseBatch(pending);
        p->releaseBatch(pending); // Replaying the same batch is a no-op.
        for (size_t n = 1; n <= 200; ++n)
            p->alloc(n, n % 2 ? 16 : 64);
    }
}

static void checkChurn()
{
    Pool p(true);
    std::vector<Entry> active, pending;
    std::mt19937 rng(193);
    for (int i = 0; i < 5000; ++i)
    {
        if (active.empty() || rng() % 3 != 0)
        {
            const size_t bytes = 1 + rng() % 8192;
            if (auto *ptr = p.alloc(bytes, 16u << (rng() % 9)))
                active.push_back({ptr, true});
        }
        else
        {
            auto &e = active[rng() % active.size()];
            if (i % 2) pending.push_back(e);
            else p.release(e.ptr);
            e = active.back();
            active.pop_back();
        }
        if (i % 97 == 0)
        {
            p.releaseBatch(pending);
            pending.clear();
        }
    }
    p.releaseBatch(pending);
    p.releaseBatch(active);
    assert(p.heap.used == 0 && p.heap.blocks.size() == 1);
    assert(p.alloc(p.heap.capacity, 4096) == p.heap.base);
}

int main()
{
    checkHoles();
    checkBatches();
    checkChurn();
    std::puts("Vita heap first-fit, accounting and deferred free batches passed");
}
