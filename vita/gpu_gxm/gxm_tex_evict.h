#pragma once

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <vector>

namespace gxm_tex_evict
{

enum class CacheKind : uint8_t
{
    kBaked3D = 0,
    kSlot2D = 1,
};

struct Candidate
{
    uint32_t key;
    uint32_t age;
    size_t bytes;
    unsigned int gpu_id;
    CacheKind kind;
    bool is_cdram;
};

struct Policy
{
    // Proactive zero-stall maintenance keeps fast CDRAM and LPDDR headroom
    // through asynchronous DeferFreeGpuMem so active rooms, render targets and
    // movies stay resident without hitting synchronous GPU finishes or spills.
    static constexpr uint32_t kProactiveMinAge = 300U;
    static constexpr uint32_t kProactiveCooldown = 30U;
    static constexpr size_t kCdramLowWater = 10U * 1024U * 1024U;
    static constexpr size_t kCdramLargestMin = 4U * 1024U * 1024U;
    static constexpr size_t kCdramTargetFree = 14U * 1024U * 1024U;
    static constexpr size_t kLpddrLowWater = 12U * 1024U * 1024U;
    static constexpr size_t kLpddrLargestMin = 4U * 1024U * 1024U;
    static constexpr size_t kLpddrTargetFree = 16U * 1024U * 1024U;
    static constexpr unsigned int kSlotLowWater = 256U;
    static constexpr unsigned int kSlotTargetFree = 384U;
};

struct Plan
{
    size_t target_bytes = 0;
    unsigned int target_slots = 0;
    bool cdram_only = false;

    bool needed() const { return target_bytes > 0 || target_slots > 0; }
};

inline Plan DecideProactive(size_t cdram_free, size_t cdram_largest,
                            size_t lpddr_free, size_t lpddr_largest,
                            unsigned int free_slots)
{
    Plan p{};
    if (free_slots < Policy::kSlotLowWater)
        p.target_slots = Policy::kSlotTargetFree - free_slots;

    if (cdram_free < Policy::kCdramLowWater || cdram_largest < Policy::kCdramLargestMin)
    {
        const size_t want = cdram_free < Policy::kCdramTargetFree
                                ? (Policy::kCdramTargetFree - cdram_free)
                                : Policy::kCdramLargestMin;
        p.target_bytes = want > Policy::kCdramLargestMin ? want : Policy::kCdramLargestMin;
        p.cdram_only = (p.target_slots == 0 && lpddr_free >= Policy::kLpddrLowWater &&
                        lpddr_largest >= Policy::kLpddrLargestMin);
        return p;
    }

    if (lpddr_free < Policy::kLpddrLowWater || lpddr_largest < Policy::kLpddrLargestMin)
    {
        const size_t want = lpddr_free < Policy::kLpddrTargetFree
                                ? (Policy::kLpddrTargetFree - lpddr_free)
                                : Policy::kLpddrLargestMin;
        p.target_bytes = want > Policy::kLpddrLargestMin ? want : Policy::kLpddrLargestMin;
        p.cdram_only = false;
        return p;
    }

    return p;
}

inline void SortOldestFirst(std::vector<Candidate> &candidates)
{
    std::sort(candidates.begin(), candidates.end(),
              [](const Candidate &a, const Candidate &b) {
                  if (a.age != b.age)
                      return a.age > b.age;
                  if (a.bytes != b.bytes)
                      return a.bytes > b.bytes;
                  return a.gpu_id < b.gpu_id;
              });
}

struct Result
{
    size_t freed_bytes = 0;
    unsigned int freed_count = 0;
    bool evicted_baked_3d = false;
};

template <typename ReleaseFn>
inline Result SelectAndEvict(std::vector<Candidate> &candidates,
                             size_t target_bytes,
                             unsigned int target_slots,
                             ReleaseFn release_fn)
{
    SortOldestFirst(candidates);
    Result r{};
    for (const Candidate &c : candidates)
    {
        if (r.freed_bytes >= target_bytes && r.freed_count >= target_slots)
            break;
        if (release_fn(c))
        {
            r.freed_bytes += c.bytes;
            ++r.freed_count;
            if (c.kind == CacheKind::kBaked3D)
                r.evicted_baked_3d = true;
        }
    }
    return r;
}

} // namespace gxm_tex_evict
