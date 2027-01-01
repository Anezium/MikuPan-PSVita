#pragma once
#include "vita_diag.h"

namespace VitaClocks
{
struct Port
{
    int (*get)();
    int (*set)(int);
};

struct Frequencies
{
    int arm, bus, gpu, xbar;
};

struct Ports
{
    Port arm, bus, gpu, xbar;
    int (*delay)(unsigned);

    Frequencies Raise() const
    {
        const Frequencies before{arm.get(), bus.get(), gpu.get(), xbar.get()};
        MikuPan_DiagLog("clocks before arm=%d bus=%d gpu=%d xbar=%d MHz",
                        before.arm, before.bus, before.gpu, before.xbar);

        Request(arm, "arm", "step", 333);
        Request(arm, "arm", "target", 444);
        // The bus can acknowledge a lower step while staying at 222.
        Request(bus, "bus", "target", 222);

        // An inherited 222 reading can mask a slow GPU. Claim the target first
        // or the service may silently ignore the transition down to 111.
        if (before.gpu == 222)
            Request(gpu, "gpu", "inherited", 222);
        Request(gpu, "gpu", "step", 111);
        Request(gpu, "gpu", "target", 222);
        Request(xbar, "xbar", "step", 111);
        Request(xbar, "xbar", "target", 166);

        // Keep lower settings, but don't pass inherited maxima to the next title.
        return {Previous(before.arm, 444, 333), Previous(before.bus, 222, 222),
                Previous(before.gpu, 222, 111), Previous(before.xbar, 166, 111)};
    }

    void Restore(const Frequencies &previous) const
    {
        Request(arm, "arm", "restore", previous.arm);
        Request(bus, "bus", "restore", previous.bus);
        Request(gpu, "gpu", "restore", previous.gpu);
        Request(xbar, "xbar", "restore", previous.xbar);
    }

private:
    static int Previous(int before, int target, int normal)
    {
        return before > 0 && before < target ? before : normal;
    }

    void Request(const Port &port, const char *name, const char *phase, int mhz) const
    {
        const int rc = port.set(mhz);
        int actual = port.get();
        if (&port == &gpu && rc == 0 && actual != mhz)
        {
            // GPU readback can lag by a frame. Poll without issuing another set.
            constexpr unsigned waits[] = {1000, 16000, 16000};
            for (unsigned us : waits)
            {
                delay(us);
                actual = port.get();
                if (actual == mhz)
                    break;
            }
        }
        // Always try the target after a failed step. A refused target leaves
        // the last accepted frequency in place and the other domains proceed.
        const bool refused = rc < 0 || actual != mhz;
        MikuPan_DiagLog("clock %s %s %d MHz%s rc=%d actual=%d", name, phase, mhz,
                        refused ? " refused" : "", rc, actual);
    }
};
} // namespace VitaClocks
