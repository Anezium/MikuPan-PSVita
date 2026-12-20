// Compare the Vita cache with a fresh reconstruction of every local pose.
// The public interpolation routine takes matrices and a rate, never a cache.
#include <cassert>
#include <cstdio>
#include <cstring>
#include <initializer_list>
#include "graphics/graph3d/sglib.h"

static unsigned angles, sines;
static float countAngle(float x) { ++angles; return SgACosf(x); }
static float countSine(float x) { ++sines; return SgSinf(x); }

// Include host types first. Enable the cache only in the motion translation unit.
#define __vita__ 1
#define SgACosf countAngle
#define SgSinf countSine
#include "graphics/motion/motion.cpp"
#undef SgSinf
#undef SgACosf
#undef __vita__

static SgCOORDUNIT banks[2][65], expected[2][65];
static ANI_CTRL owners[5];
static HeaderSection model;
static RST_DATA from[62], to[62];
static unsigned calls;

int64_t MikuPan_GetHostAddress(int addr)
{
    assert(addr == 1 || addr == 2);
    return reinterpret_cast<int64_t>(&banks[addr - 1][1]);
}

static void reference(SgCOORDUNIT *out, unsigned n, float rate)
{
    for (unsigned i = 0; i <= n; ++i)
    {
        out[i].flg = 0;
        sceVu0UnitMatrix(out[i].matrix);
        if (!i) continue;
        auto &a = from[i - 1], &b = to[i - 1];
        sceVu0FMATRIX start, end, interp;
        sceVu0UnitMatrix(start);
        sceVu0UnitMatrix(end);
        sceRotMatrixXYZ(start, start, a.rot);
        sceRotMatrixXYZ(end, end, b.rot);
        for (int j = 0; j < 3; ++j)
        {
            sceVu0Normalize(start[j], start[j]);
            sceVu0Normalize(end[j], end[j]);
        }
        sceVu0UnitMatrix(interp);
        motInterpMatrix(interp, start, end, rate);
        sceVu0FVECTOR scale, trans;
        sceVu0InterVector(scale, b.scale, a.scale, rate);
        sceVu0InterVector(trans, b.trans, a.trans, rate);
        for (int j = 0; j < 3; ++j) out[i].matrix[j][j] = scale[j];
        sceVu0MulMatrix(out[i].matrix, out[i].matrix, interp);
        sceVu0TransMatrix(out[i].matrix, out[i].matrix, trans);
    }
}

enum Path { Rebuild, ReuseArc, ReusePose };

static void check(unsigned owner, unsigned n, int tick, int period, Path path)
{
    // Relocate the output and destroy both banks, as if a caller had edited
    // the local pose. Compare sentinels, flags and every untouched field too.
    unsigned bank = ++calls % 2;
    std::memset(banks, 0x55 + bank, sizeof(banks));
    std::memcpy(expected, banks, sizeof(banks));
    model.blocks = n + 2;
    model.coordp = bank + 1;
    auto &ac = owners[owner];
    ac.base_p = reinterpret_cast<u_int *>(&model);
    ac.mot.rst0 = from;
    ac.mot.rst1 = to;
    ac.mot.inp_cnt = tick;
    ac.mot.inp_allcnt = period;
    reference(&expected[bank][1], n, period ? float(tick) / period : 1.0f);
    angles = sines = 0;
    motApplyPose(&ac);
    assert(!std::memcmp(expected, banks, sizeof(banks)));
    assert(angles == (path == Rebuild ? n * 2 : 0));
    assert(sines == (path == ReusePose ? 0 : n * 2));
}

int main()
{
    for (unsigned i = 0; i < 62; ++i)
    {
        from[i].rot[0] = 0.02f * (i + 1);
        to[i].rot[1] = -0.035f * (i + 1);
        for (int k = 0; k < 3; ++k)
        {
            from[i].scale[k] = to[i].scale[k] = 1.0f + 0.1f * k;
            from[i].trans[k] = float(i + k);
            to[i].trans[k] = -float(i + k);
        }
    }
    for (unsigned n : {1u, 23u, 27u, 60u})
    {
        check(0, n, 0, 4, Rebuild);
        check(0, n, 1, 4, ReuseArc);
        check(0, n, 2, 8, ReusePose);
        to[n - 1].trans[0] += 5.0f;
        check(0, n, 1, 4, Rebuild);
        from[n - 1].scale[1] *= 0.5f;
        check(0, n, 1, 4, Rebuild);
        std::memcpy(from, to, n * sizeof(RST_DATA));
        to[n - 1].rot[2] += 0.75f;
        check(0, n, 1, 4, Rebuild);
        check(0, n, 1, 4, ReusePose);
        for (int k = 1; k <= 4; ++k) check(k, n, 1, 4, Rebuild);
        check(0, n, 1, 4, Rebuild); // Four other owners evict this one.
    }
    check(0, 61, 0, 0, Rebuild);
    check(0, 61, 0, 0, Rebuild); // Above cache capacity.
    check(0, 0, 0, 0, Rebuild);
    std::printf("Vita motion cache, %u pose and eviction checks passed\n", calls);
}

