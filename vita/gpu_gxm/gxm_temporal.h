#pragma once

#include <cstdint>

namespace Temporal
{
struct Surface
{
    unsigned id = 0;
    uintptr_t address = 0, bytes = 0;
    uint32_t serial = 0;

    bool valid() const { return id && address && bytes && address <= UINTPTR_MAX-bytes; }
    bool separate(const Surface &b) const
    {
        return valid() && b.valid() && id!=b.id &&
               (address+bytes<=b.address || b.address+b.bytes<=address);
    }
    bool same(const Surface &b) const
    {
        return id==b.id && address==b.address && bytes==b.bytes && serial==b.serial;
    }
};

struct Intent
{
    uint32_t frame = 0;
    Surface main, slot, previous, depth, mirror;
    const void *camera = nullptr;
    int type = 0, number = 0;
    bool entered = false, armed = false;
    bool matches(uint32_t tick, unsigned current, unsigned prev, const void *cam, int t, int n) const
    {
        return tick==frame && current && slot.id==current && previous.id==prev &&
               cam && camera==cam && type==t && number==n;
    }
    bool distinct(const Surface &s) const
    {
        return s.separate(main) && s.separate(slot) && s.separate(previous) && s.separate(depth);
    }
};

struct Grid
{
    Surface scene, spare, scratch;
    unsigned mode=0, indices=0;
    bool drawn=false;

    bool ready(const Intent &i, uint32_t tick, Surface live, Surface other,
               Surface d, Surface prev, Surface z, uint32_t serial) const
    {
        return mode && drawn && tick==i.frame && scene.same(live) && spare.same(other) &&
               scratch.same(d) && i.previous.same(prev) && i.depth.same(z) &&
               serial==scene.serial && serial && serial!=UINT32_MAX &&
               scratch.serial && scratch.serial==serial-1;
    }
};

struct Pair
{
    Surface current, previous;
    uint32_t frame = 0;
    bool copied = false;
    bool accepts(uint32_t tick, bool copy, Surface a, Surface b) const
    {
        return frame==tick && copied==copy && current.same(a) && previous.same(b) &&
               a.serial && b.serial && a.separate(b);
    }
};

inline bool eligible(bool previous, bool same_camera, bool finder, bool paused,
                     bool photo, bool mirror, bool skipped)
{
    return previous && same_camera && !finder && !paused && !photo && !mirror && !skipped;
}

inline bool reopen(bool read_only, bool writes, bool skipped)
{
    return read_only && writes && !skipped;
}

// Main always owns the most recent image. Borrow the invalid history slot
// before clear, then exchange back only when committing a pre-blur capture.
// A cancelled prediction needs no copy or remapping at present/readback.
struct State
{
    unsigned borrowed = 0;
    bool resume = false;

    template<class Exchange>
    void begin(unsigned slot, bool predict, Exchange exchange)
    {
        resume=false;
        borrowed=predict ? slot : 0;
        if (borrowed) exchange();
    }

    void cancel() { borrowed=0; resume=false; }

    bool readOnly(bool main, bool clear, bool writes) const
    {
        return resume && main && !clear && !writes;
    }

    template<class Exchange, class Draw>
    bool capture(unsigned slot, Exchange exchange, Draw draw)
    {
        if (!slot || borrowed!=slot) { cancel(); return false; }
        borrowed=0;
        exchange();
        resume=true;
        if (draw()) return true;
        resume=false;
        exchange();
        return false;
    }
};
}
