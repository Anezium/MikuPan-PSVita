#pragma once

namespace Temporal
{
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
