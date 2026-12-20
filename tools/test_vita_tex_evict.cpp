// Synthetic host tests for unified GXM 3D/2D LRU texture eviction and heap
// headroom maintenance. Run via tools/test_vita_textures.sh.
#include <algorithm>
#include <cassert>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <limits>
#include <vector>

#include "../vita/gpu_gxm/gxm_tex_evict.h"

static void checkProactivePlan()
{
    using gxm_tex_evict::DecideProactive;
    using gxm_tex_evict::Policy;

    // Healthy heaps and slots -> no eviction.
    auto p = DecideProactive(20u << 20, 16u << 20, 20u << 20, 16u << 20, 1000u);
    assert(!p.needed());

    // Low CDRAM with healthy LPDDR and slots -> CDRAM-only trim.
    p = DecideProactive(8u << 20, 8u << 20, 20u << 20, 16u << 20, 1000u);
    assert(p.needed() && p.cdram_only && p.target_bytes == (6u << 20) && p.target_slots == 0);

    // Fragmented CDRAM (largest < 4 MiB even with 12 MiB total free).
    p = DecideProactive(12u << 20, 2u << 20, 20u << 20, 16u << 20, 1000u);
    assert(p.needed() && p.cdram_only && p.target_bytes == Policy::kCdramLargestMin);

    // Low CDRAM AND low LPDDR -> evict from both heaps.
    p = DecideProactive(6u << 20, 3u << 20, 8u << 20, 4u << 20, 1000u);
    assert(p.needed() && !p.cdram_only && p.target_bytes == (8u << 20));

    // Healthy CDRAM, low LPDDR -> evict across heaps (cdram_only=false).
    p = DecideProactive(18u << 20, 12u << 20, 6u << 20, 3u << 20, 1000u);
    assert(p.needed() && !p.cdram_only && p.target_bytes == (10u << 20));

    // Low texture slots alone -> slot eviction without restricting to CDRAM.
    p = DecideProactive(20u << 20, 16u << 20, 20u << 20, 16u << 20, 100u);
    assert(p.needed() && !p.cdram_only && p.target_bytes == 0 && p.target_slots == 284u);

    // Low CDRAM + low slots -> do not restrict to cdram_only so slots can be reclaimed.
    p = DecideProactive(8u << 20, 8u << 20, 20u << 20, 16u << 20, 100u);
    assert(p.needed() && !p.cdram_only && p.target_bytes == (6u << 20) && p.target_slots == 284u);
}

static void checkLruOrderingAndTargets()
{
    using namespace gxm_tex_evict;

    std::vector<Candidate> list = {
        {1, 100u, 256u << 10, 10, CacheKind::kBaked3D, true},
        {2, 500u, 128u << 10, 11, CacheKind::kSlot2D, true},
        {3, 500u, 512u << 10, 12, CacheKind::kBaked3D, true},
        {4, 800u, 256u << 10, 13, CacheKind::kSlot2D, false},
        {5, 300u, 1024u << 10, 14, CacheKind::kBaked3D, true},
    };

    std::vector<uint32_t> order;
    auto res = SelectAndEvict(list, 768u << 10, 0u, [&](const Candidate &c) {
        order.push_back(c.key);
        return true;
    });
    // Expected oldest first, tie-breaking larger bytes first:
    // key 4 (age 800, 256K) -> key 3 (age 500, 512K) => 768K met in 2 evictions!
    assert(order.size() == 2 && order[0] == 4 && order[1] == 3);
    assert(res.freed_bytes == (768u << 10) && res.freed_count == 2 && res.evicted_baked_3d);

    // Slot target can require more evictions than byte target alone.
    order.clear();
    res = SelectAndEvict(list, 128u << 10, 4u, [&](const Candidate &c) {
        order.push_back(c.key);
        return true;
    });
    assert(order.size() == 4 && order[0] == 4 && order[1] == 3 && order[2] == 2 && order[3] == 5);
    assert(res.freed_count == 4 && res.freed_bytes == (1920u << 10));

    // A rejected release does not count toward freed_bytes or freed_count.
    order.clear();
    res = SelectAndEvict(list, 512u << 10, 0u, [&](const Candidate &c) {
        if (c.key == 4) return false;
        order.push_back(c.key);
        return true;
    });
    assert(order.size() == 1 && order[0] == 3 && res.freed_bytes == (512u << 10) && res.freed_count == 1);
}

static void checkWraparoundAndAliasesSimulation()
{
    using namespace gxm_tex_evict;

    struct FakeTex
    {
        bool used = false;
        bool is_cdram = true;
        bool is_rt = false;
        uint32_t last_frame = 0;
        size_t bytes = 0;
    };

    constexpr unsigned kSlots = 256;
    constexpr unsigned kRing = 5;
    std::vector<FakeTex> gpu(kSlots);
    std::vector<std::pair<size_t, bool>> deferred[kRing];
    size_t cdram_used = 0, lpddr_used = 0;
    constexpr size_t kCdramCap = 24u << 20;
    constexpr size_t kLpddrCap = 12u << 20;

    // 3D owners with aliases (each owner i*2 has alias i*2+1).
    constexpr unsigned k3DCount = 120;
    std::vector<uint32_t> owner_of(k3DCount);
    std::vector<unsigned> tex3d(k3DCount, 0);
    for (unsigned i = 0; i < k3DCount; ++i)
        owner_of[i] = i & ~1u;

    // 2D cache.
    constexpr unsigned k2DCount = 60;
    std::vector<unsigned> tex2d(k2DCount, 0);

    // Start near uint32 wraparound to verify frame age arithmetic wraps cleanly.
    uint32_t frame = 0xFFFFFEF0u;
    uint32_t next_proactive = frame;

    auto releaseGpu = [&](unsigned id) {
        assert(id > 0 && id < kSlots && gpu[id].used);
        deferred[frame % kRing].push_back({gpu[id].bytes, gpu[id].is_cdram});
        gpu[id] = FakeTex{};
    };

    auto flushSlot = [&](uint32_t slot) {
        for (auto [b, c] : deferred[slot])
        {
            if (c) { assert(cdram_used >= b); cdram_used -= b; }
            else { assert(lpddr_used >= b); lpddr_used -= b; }
        }
        deferred[slot].clear();
    };

    auto evict = [&](size_t target_bytes, uint32_t min_age, bool cdram_only) -> size_t {
        std::vector<Candidate> cands;
        for (unsigned i = 0; i < k3DCount; ++i)
        {
            if (owner_of[i] == i && tex3d[i] != 0)
            {
                const auto &t = gpu[tex3d[i]];
                const uint32_t age = (uint32_t)(frame - t.last_frame);
                if (!t.is_rt && (!cdram_only || t.is_cdram) && age >= min_age)
                    cands.push_back({i, age, t.bytes, tex3d[i], CacheKind::kBaked3D, t.is_cdram});
            }
        }
        for (unsigned i = 0; i < k2DCount; ++i)
        {
            if (tex2d[i] != 0)
            {
                const auto &t = gpu[tex2d[i]];
                const uint32_t age = (uint32_t)(frame - t.last_frame);
                if (!t.is_rt && (!cdram_only || t.is_cdram) && age >= min_age)
                    cands.push_back({i, age, t.bytes, tex2d[i], CacheKind::kSlot2D, t.is_cdram});
            }
        }
        auto r = SelectAndEvict(cands, target_bytes, 0u, [&](const Candidate &c) {
            if (c.kind == CacheKind::kBaked3D)
            {
                releaseGpu(tex3d[c.key]);
                tex3d[c.key] = 0;
                return true;
            }
            releaseGpu(tex2d[c.key]);
            tex2d[c.key] = 0;
            return true;
        });
        if (r.evicted_baked_3d)
        {
            for (unsigned i = 0; i < k3DCount; ++i)
                if (tex3d[i] != 0 && tex3d[owner_of[i]] == 0)
                    tex3d[i] = 0;
        }
        return r.freed_bytes;
    };

    auto allocTex = [&](size_t bytes, bool is_rt) -> unsigned {
        auto tryAlloc = [&](bool cdram_only) -> std::pair<bool, bool> {
            if (cdram_used + bytes <= kCdramCap) { cdram_used += bytes; return {true, true}; }
            if (!cdram_only && lpddr_used + bytes <= kLpddrCap) { lpddr_used += bytes; return {true, false}; }
            return {false, false};
        };
        auto [ok, in_cdram] = tryAlloc(is_rt);
        if (!ok && is_rt)
        {
            for (unsigned s = 0; s < kRing; ++s) flushSlot(s);
            evict(bytes * 2u, 1u, true);
            for (unsigned s = 0; s < kRing; ++s) flushSlot(s);
            std::tie(ok, in_cdram) = tryAlloc(true);
        }
        if (!ok)
        {
            for (unsigned s = 0; s < kRing; ++s) flushSlot(s);
            evict(std::max(bytes * 4u, size_t(4u << 20)), 1u, false);
            for (unsigned s = 0; s < kRing; ++s) flushSlot(s);
            std::tie(ok, in_cdram) = tryAlloc(false);
        }
        assert(ok);
        for (unsigned id = 1; id < kSlots; ++id)
        {
            if (!gpu[id].used)
            {
                gpu[id] = {true, in_cdram, is_rt, frame, bytes};
                return id;
            }
        }
        assert(false && "ran out of slots");
        return 0;
    };

    // Walk 30 rooms (4 owners each = 120 slots / 60 owners, 512 KiB each = 30 MiB > 24 MiB CDRAM)
    // plus 2D textures (512 KiB each = 30 MiB) = 60 MiB total demand on 36 MiB total heap!
    unsigned mirror_rt = 0;
    for (unsigned room = 0; room < 30; ++room)
    {
        for (unsigned tick = 0; tick < 120; ++tick)
        {
            flushSlot(frame % kRing);
            if ((int32_t)(frame - next_proactive) >= 0)
            {
                const size_t cf = kCdramCap - cdram_used;
                const size_t lf = kLpddrCap - lpddr_used;
                auto plan = DecideProactive(cf, cf, lf, lf, kSlots);
                if (plan.needed())
                {
                    size_t freed = evict(plan.target_bytes, Policy::kProactiveMinAge, plan.cdram_only);
                    next_proactive = frame + (freed ? (kRing + 1u) : Policy::kProactiveCooldown);
                }
            }

            // Touch 2 owners (4 ids including aliases) + 2 2D textures for this room.
            for (unsigned k = 0; k < 4; ++k)
            {
                const unsigned id = (room * 4 + k) % k3DCount;
                const unsigned own = owner_of[id];
                if (tex3d[id] == 0)
                {
                    if (tex3d[own] == 0)
                        tex3d[own] = allocTex(512u << 10, false);
                    tex3d[id] = tex3d[own];
                }
                assert(gpu[tex3d[id]].used);
                gpu[tex3d[id]].last_frame = frame;
            }
            for (unsigned k = 0; k < 2; ++k)
            {
                const unsigned id = (room * 2 + k) % k2DCount;
                if (tex2d[id] == 0)
                    tex2d[id] = allocTex(512u << 10, false);
                assert(gpu[tex2d[id]].used);
                gpu[tex2d[id]].last_frame = frame;
            }

            // Room 26 allocates a 4 MiB mirror render target: MUST land in CDRAM!
            if (room == 26 && tick == 0 && mirror_rt == 0)
            {
                mirror_rt = allocTex(4u << 20, true);
                assert(gpu[mirror_rt].used && gpu[mirror_rt].is_cdram);
            }

            // Verify alias invariant every frame: no alias may point to a dead or mismatched GPU texture.
            for (unsigned i = 0; i < k3DCount; ++i)
            {
                if (tex3d[i] != 0)
                {
                    assert(tex3d[i] == tex3d[owner_of[i]]);
                    assert(gpu[tex3d[i]].used);
                }
            }

            ++frame;
        }
    }
    assert(mirror_rt != 0 && gpu[mirror_rt].used && gpu[mirror_rt].is_cdram);
    assert(cdram_used <= kCdramCap && lpddr_used <= kLpddrCap);
}

int main()
{
    checkProactivePlan();
    checkLruOrderingAndTargets();
    checkWraparoundAndAliasesSimulation();
    std::puts("Vita unified 3D/2D LRU texture eviction and CDRAM headroom passed");
    return 0;
}
