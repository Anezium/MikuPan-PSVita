#include "vita_clocks.h"
#include <cassert>
#include <cstdarg>
#include <cstdio>
#include <string>
#include <vector>

namespace
{
struct Domain
{
    char name;
    int mhz;
    int reject = 0;
    int ignore = 0;
};

Domain arm{'A', 333}, bus{'B', 222}, gpu{'G', 111}, xbar{'X', 111};
std::vector<std::string> requests;
std::string logText;
bool inherited, gpuChanged;
unsigned elapsed, settleAt;

void Start(int gpuMHz)
{
    arm = {'A', 333};
    bus = {'B', 222};
    gpu = {'G', gpuMHz};
    xbar = {'X', 111};
    inherited = gpuMHz == 222;
    gpuChanged = false;
    elapsed = settleAt = 0;
    requests.clear();
    logText.clear();
}

template<Domain &d> int Get() { return d.mhz; }

template<Domain &d> int Set(int mhz)
{
    requests.push_back(d.name + std::to_string(mhz));
    if (mhz == d.reject)
        return -42;
    if (mhz == d.ignore)
        return 0;
    if (&d == &gpu)
    {
        // Until this process requests 222, the service acknowledges 111 without changing it.
        if (inherited && mhz == 111)
            return 0;
        if (mhz == 222)
            inherited = false;
        if (mhz != d.mhz)
            gpuChanged = true;
    }
    d.mhz = mhz;
    return 0;
}

int Delay(unsigned us)
{
    elapsed += us;
    if (settleAt && elapsed >= settleAt)
    {
        gpu.mhz = 111;
        gpuChanged = true;
        settleAt = 0;
    }
    return 0;
}

const VitaClocks::Ports clocks{{Get<arm>, Set<arm>}, {Get<bus>, Set<bus>},
                              {Get<gpu>, Set<gpu>}, {Get<xbar>, Set<xbar>}, Delay};

void CheckRaised()
{
    assert(arm.mhz == 444 && bus.mhz == 222 && gpu.mhz == 222 && xbar.mhz == 166);
    assert(gpuChanged && "GPU reads 222 MHz without a real transition");
    assert(logText.find("refused") == std::string::npos);
}
}

extern "C" void MikuPan_DiagLog(const char *fmt, ...)
{
    char line[256];
    va_list args;
    va_start(args, fmt);
    std::vsnprintf(line, sizeof(line), fmt, args);
    va_end(args);
    logText += line;
    logText += '\n';
}

int main()
{
    Start(222);
    arm.mhz = 444;
    xbar.mhz = 166;
    const auto inheritedStart = clocks.Raise();
    CheckRaised();
    assert((requests == std::vector<std::string>{"A333", "A444", "B222", "G222", "G111",
                                                  "G222", "X111", "X166"}));
    assert(elapsed == 0);
    clocks.Restore(inheritedStart);
    assert(arm.mhz == 333 && bus.mhz == 222 && gpu.mhz == 111 && xbar.mhz == 111);

    Start(111);
    const auto cold = clocks.Raise();
    CheckRaised();
    assert((requests == std::vector<std::string>{"A333", "A444", "B222", "G111",
                                                  "G222", "X111", "X166"}));
    gpuChanged = false;
    clocks.Raise();
    CheckRaised();
    clocks.Restore(cold);
    assert(gpu.mhz == 111);

    Start(222);
    gpu.ignore = 111;
    settleAt = 17000;
    clocks.Raise();
    CheckRaised();
    assert(elapsed == 17000);

    Start(222);
    gpu.ignore = 111;
    clocks.Raise();
    assert(elapsed == 33000 && !gpuChanged && gpu.mhz == 222);
    assert(logText.find("gpu step 111 MHz refused rc=0 actual=222") != std::string::npos);

    Start(111);
    gpu.reject = 222;
    clocks.Raise();
    assert(elapsed == 0 && gpu.mhz == 111 && xbar.mhz == 166);
    assert(logText.find("gpu target 222 MHz refused rc=-42 actual=111") != std::string::npos);

    Start(166);
    xbar.mhz = 83;
    arm.reject = 333;
    const auto intermediate = clocks.Raise();
    assert(arm.mhz == 444 && gpu.mhz == 222 && xbar.mhz == 166);
    assert(logText.find("arm step 333 MHz refused rc=-42 actual=333") != std::string::npos);
    clocks.Restore(intermediate);
    assert(gpu.mhz == 166 && xbar.mhz == 83);
}
