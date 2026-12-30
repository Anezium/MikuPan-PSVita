// Keep simulation near the display refresh in gameplay without imposing a
// two-vblank interval on frames that can be presented sooner.
#pragma once

#include <atomic>
#include <cstdint>

namespace gxm_pacing
{

class Adaptive
{
    // One writer on the render thread, one on the display callback. Store
    // both fields in a single word so a late callback can never add work to
    // the next room or to a resumed game. There is no associated payload.
    static constexpr uint32_t kMask = 3;
    static constexpr uint32_t kLimit = 2;
    std::atomic<uint32_t> pending{0};
    uint32_t generation = 0;
    uint32_t resume = 0;
    int room = 0;
    bool active = false;
    uint32_t last_displayed = 0; // callback only

public:
    // Called at initialization, before the display queue starts.
    void reset()
    {
        pending.store(0, std::memory_order_relaxed);
        generation = resume = last_displayed = 0;
        active = false;
        room = 0;
    }

    // Render thread. Reuse the game's established hidden tick, at most
    // once before a visible tick. Pause, menus and photos are single-tick.
    // When allow_extra is false, stay active and preserve pending debt.
    bool begin(bool eligible, int current_room, uint32_t resume_epoch, bool allow_extra = true)
    {
        if (!eligible)
        {
            active = false;
            return false;
        }
        if (!active || room != current_room || resume != resume_epoch)
        {
            generation += kMask + 1;
            if (generation == 0)
                generation = kMask + 1;
            room = current_room;
            resume = resume_epoch;
            active = true;
            pending.store(generation, std::memory_order_relaxed);
            return false;
        }
        if (!allow_extra || (pending.load(std::memory_order_relaxed) & kMask) == 0)
            return false;
        // Only this thread can decrement or reset the counter.
        pending.fetch_sub(1, std::memory_order_relaxed);
        return true;
    }

    uint32_t ticket() const { return active ? generation : 0; }

    // Display callback. Count elapsed refresh intervals on consecutive
    // gameplay flips. Ignore long stalls instead of fast-forwarding loads.
    void displayed(uint32_t frame_ticket, bool consecutive, uint16_t delta)
    {
        const bool same = frame_ticket && frame_ticket == last_displayed;
        last_displayed = frame_ticket;
        if (!same || !consecutive || delta < 2 || delta > kLimit + 1)
            return;

        uint32_t state = pending.load(std::memory_order_relaxed);
        while ((state & ~kMask) == frame_ticket)
        {
            const uint32_t n = state & kMask;
            if (n >= kLimit)
                return;
            const uint32_t total = n + delta - 1;
            const uint32_t next = frame_ticket | (total < kLimit ? total : kLimit);
            if (pending.compare_exchange_weak(state, next, std::memory_order_relaxed))
                return;
        }
    }
};

} // namespace gxm_pacing

