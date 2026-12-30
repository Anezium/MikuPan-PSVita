// Compile as a host test. The fake display thread reports only observed flips.
#include "gxm_adaptive.h"
#include <algorithm>
#include <atomic>
#include <cassert>
#include <cstdint>
#include <cstdio>
#include <deque>
#include <thread>

using gxm_pacing::Adaptive;

static void boundaries()
{
    Adaptive s;
    assert(!s.begin(false, 0, 0) && !s.ticket());
    for (unsigned delta = 0; delta < 65536; ++delta)
    {
        s.reset();
        assert(!s.begin(true, 3, 5));
        auto t = s.ticket();
        assert(t);
        s.displayed(t, true, uint16_t(delta)); // first after activation
        assert(!s.begin(true, 3, 5));
        s.displayed(t, false, uint16_t(delta));
        assert(!s.begin(true, 3, 5));
        s.displayed(t, true, uint16_t(delta));
        assert(s.begin(true, 3, 5) == (delta == 2 || delta == 3));
        assert(s.begin(true, 3, 5) == (delta == 3));
        assert(!s.begin(true, 3, 5));
    }
    for (int reason = 0; reason < 3; ++reason)
    {
        s.reset();
        assert(!s.begin(true, 1, 0));
        auto t = s.ticket();
        s.displayed(t, true, 1);
        s.displayed(t, true, 3);
        if (!reason)
            assert(!s.begin(false, 1, 0) && s.ticket() == 0);
        const int room = reason == 1 ? 2 : 1;
        const auto resume = uint32_t(reason == 2);
        assert(!s.begin(true, room, resume));
        assert(t != s.ticket());
        s.displayed(t, true, 2);
        s.displayed(t, true, 2);
        s.displayed(s.ticket(), true, 3);
        assert(!s.begin(true, room, resume));
        // A series of late callbacks can request at most two catch-up ticks.
        for (int i = 0; i != 10; ++i)
            s.displayed(s.ticket(), true, 3);
        for (int i = 0; i != 10; ++i)
            assert(s.begin(true, room, resume) == (i < 2));
        s.displayed(0, true, 1);
        s.displayed(s.ticket(), true, 2);
        assert(!s.begin(true, room, resume));
    }
    // Holding back an extra tick keeps the session active and preserves debt.
    s.reset();
    assert(!s.begin(true, 4, 0));
    const auto held = s.ticket();
    s.displayed(held, true, 1);
    s.displayed(held, true, 2);
    assert(!s.begin(true, 4, 0, false) && s.ticket() == held);
    assert(s.begin(true, 4, 0, true));
    assert(!s.begin(true, 4, 0, true));
}

// Random order of flips and game ticks. Keep a separate backlog per run of
// eligible gameplay. Include callbacks delivered after a change of state.
static void replay()
{
    struct Task { uint32_t id; int epoch; };
    Adaptive s;
    unsigned seed = 37501554u;
    auto random = [&] { seed = seed * 1664525u + 1013904223u; return seed >> 10; };
    std::deque<Task> jobs;
    int epoch = 0, last = -1, room = 0, debt = 0;
    uint32_t resume = 0;
    bool active = false;
    int pairs = 0, changes = 0;
    for (unsigned i = 0; i < 2000000; ++i)
    {
        if (!jobs.empty() && (jobs.size() >= 4 || (random() & 1)))
        {
            auto f = jobs.front();
            jobs.pop_front();
            const auto v = random() % 100;
            const uint16_t delta = v < 53 ? 1 : v < 85 ? 2 : v < 95 ? 3 : uint16_t(random());
            bool ok = random() % 100;
            s.displayed(f.id, ok, delta);
            if (f.epoch == last && last == epoch && active && ok && delta < 4 && delta > 1)
                debt = std::min(2, debt + delta - 1);
            last = f.epoch;
        }
        else
        {
            bool eligible = random() % 20;
            bool move = !(random() % 201), wake = !(random() % 247);
            if (move) ++room;
            if (wake) ++resume;
            if (!eligible || !active || move || wake)
            {
                ++epoch;
                ++changes;
                debt = 0;
            }
            active = eligible;
            bool actual = s.begin(eligible, room, resume);
            assert(actual == (debt != 0));
            assert(bool(s.ticket()) == eligible);
            if (actual) { --debt; ++pairs; }
            jobs.push_back({s.ticket(), active ? epoch : -1});
        }
    }
    assert(pairs > 100000 && changes > 20000);
    std::printf("adaptive pacing 2M events, %d paired ticks, %d resets\n", pairs, changes);
}

// A missed callback can race the consumer or a room change. A callback
// for an old ticket must never request a tick in the new room.
static void concurrent()
{
    constexpr unsigned count = 50000;
    Adaptive s;
    std::atomic<uint32_t> queued{0};
    std::atomic<unsigned> ready{0};
    std::thread display([&]{
        for (unsigned i = 1; i <= count; ++i)
        {
            uint32_t t;
            while (!(t = queued.exchange(0))) std::this_thread::yield();
            s.displayed(t, true, 1);
            s.displayed(t, true, 2);
            ready.store(i);
        }
    });
    for (unsigned i = 1; i <= count; ++i)
    {
        int room = int(i * 2);
        assert(!s.begin(true, room, 1));
        queued.store(s.ticket());
        if (i & 1) ++room;
        int taken = int(s.begin(true, room, 1));
        while (ready.load() != i) std::this_thread::yield();
        taken += int(s.begin(true, room, 1));
        assert(taken == int(!(i & 1)));
        assert(!s.begin(true, room, 1));
    }
    display.join();
    std::puts("adaptive pacing 50k concurrent deliveries OK");
}

int main()
{
    boundaries();
    replay();
    concurrent();
}

