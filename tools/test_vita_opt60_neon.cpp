// Execute the exact production NEON matrix helper text through a scalar
// lane model, then compare it bit-for-bit with the scalar matrix expression.
#include <cassert>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <limits>
#include <random>
#include <cstdio>
#include <arm_neon.h>

namespace parts {
using sceVu0FVECTOR = float[4];
using sceVu0FMATRIX = float[4][4];

/* Scalar transcription of graph3d/sglib.cpp:SgSinf. The production helper's
 * rare out-of-range fallback resolves to this same scalar lane model here. */
static float SgSinf(float rad)
{
    const float pi = 3.1415925f;
    const float trad1 = 1 / (pi * 2);
    const float trad2 = -2 * pi;

    rad = rad + std::truncf(trad1 * rad) * trad2;
    if (rad < 0.0f)
        rad += pi * 2;
    if (((pi * 3) / 2) < rad)
        rad -= pi * 2;
    else if ((pi / 2) < rad)
        rad = pi - rad;

    float t = rad;
    const float z = rad * rad;
    float ret = t;
    t *= z;
    ret += t * (-1.0f / 6.0f);
    t *= z;
    ret += t * (1.0f / 120.0f);
    t *= z;
    ret += t * (-1.0f / 5040.0f);
    t *= z;
    ret += t * (1.0f / 362880.0f);
    if (ret > 1.0f)
        ret = 1.0f;
    if (ret < -1.0f)
        ret = -1.0f;
    return ret;
}

#include "parts_mat4_neon.inc"
}

namespace distortion {
using sceVu0FVECTOR = float[4];
using sceVu0FMATRIX = float[4][4];
#include "effect_mat4_neon.inc"
}

namespace particle_sim {
using sceVu0FVECTOR = float[4];
typedef struct {
    sceVu0FVECTOR position;
    sceVu0FVECTOR color;
    sceVu0FVECTOR velocity;
    float alp_step;
    int lifetime;
    int dummy[2];
} PARTICLE;
typedef struct {
    PARTICLE particles[200];
    int head;
    int cnt;
    short int flag;
    short int max;
    short int disp;
    short int blife;
} HEAT_HAZE;
#define EFFECT_OTH_NEON 1
#include "effect_particles_neon.inc"
#undef EFFECT_OTH_NEON
}

struct EFFECT_CONT { struct { unsigned char uc8[8]; } dat; };
static EFFECT_CONT efcntm[48], efcntm_cnt[48];
static int change_efbank;
enum { EF_PDEFORM = 1, EF_ENEIN = 2, EF_ENEFIRE = 3, EF_ENEOUT = 4 };
#include "g2d_share.inc"

static void test_share_count()
{
    auto clear = [] {
        for (int i = 0; i < 48; ++i) efcntm[i] = efcntm_cnt[i] = {};
    };
    clear();
    change_efbank = 1;
    assert(!gra2dNeedsSharedIg2ScreenCopy());
    efcntm[0].dat.uc8[0] = EF_PDEFORM;
    assert(!gra2dNeedsSharedIg2ScreenCopy());
    efcntm[1].dat.uc8[0] = EF_ENEIN;
    assert(gra2dNeedsSharedIg2ScreenCopy());
    clear();
    efcntm[0].dat.uc8[0] = EF_PDEFORM;
    efcntm[3].dat.uc8[0] = EF_ENEOUT;
    assert(gra2dNeedsSharedIg2ScreenCopy());
    clear();
    efcntm[0].dat.uc8[0] = EF_ENEFIRE;
    assert(!gra2dNeedsSharedIg2ScreenCopy());
    clear();
    change_efbank = 0;
    efcntm_cnt[2].dat.uc8[0] = EF_ENEIN;
    efcntm_cnt[4].dat.uc8[0] = EF_ENEFIRE;
    assert(gra2dNeedsSharedIg2ScreenCopy());
    efcntm[2].dat.uc8[0] = 0;
    efcntm[4].dat.uc8[0] = 0;
    assert(gra2dNeedsSharedIg2ScreenCopy()); // inactive bank is ignored
}

static uint32_t bits(float f)
{
    uint32_t out;
    std::memcpy(&out, &f, sizeof(out));
    return out;
}

static void scalar_mul(const float m[4][4], const float in[4], float out[4])
{
    out[0] = (m[0][0] * in[0]) + (m[1][0] * in[1]) + (m[2][0] * in[2]) + (m[3][0] * in[3]);
    out[1] = (m[0][1] * in[0]) + (m[1][1] * in[1]) + (m[2][1] * in[2]) + (m[3][1] * in[3]);
    out[2] = (m[0][2] * in[0]) + (m[1][2] * in[1]) + (m[2][2] * in[2]) + (m[3][2] * in[3]);
    out[3] = (m[0][3] * in[0]) + (m[1][3] * in[1]) + (m[2][3] * in[2]) + (m[3][3] * in[3]);
}

static void reference_update_particles(particle_sim::PARTICLE *prt)
{
    for (int i = 0; i < 200; ++i, ++prt) {
        if (prt->lifetime) {
            prt->position[0] += prt->velocity[0];
            prt->position[1] += prt->velocity[1];
            prt->position[2] += prt->velocity[2];
            prt->color[3] += prt->alp_step;
            prt->velocity[2] += 0.0f;
            prt->lifetime--;
        } else {
            prt->color[3] = 0.0f;
        }
    }
}

static void reference_update_particles2(particle_sim::HEAT_HAZE *hh, float lng, float arate)
{
    const float center = 0.9f;
    const float f2 = 1.0f - center;
    const float a = lng > 800.0f ? arate : (lng < 500.0f ? 0.0f : ((lng - 500.0f) / 300.0f) * arate);
    for (int i = 0; i < 200; ++i) {
        particle_sim::PARTICLE *p = &hh->particles[i];
        if (p->lifetime != 0) {
            p->position[0] += p->velocity[0];
            p->position[1] += p->velocity[1];
            p->position[2] += p->velocity[2];
            const float f = (hh->blife - p->lifetime) / (float)hh->blife;
            if (f <= center)
                p->color[3] = ((p->alp_step * f) / center) * a;
            else
                p->color[3] = ((p->alp_step * (1.0f - f)) / f2) * a;
            p->lifetime--;
        } else {
            p->color[3] = 0.0f;
        }
    }
}

static void fill_particles(particle_sim::PARTICLE *particles, std::mt19937 &gen, int blife)
{
    std::uniform_real_distribution<float> finite(-256.0f, 256.0f);
    const float nan = std::numeric_limits<float>::quiet_NaN();
    for (int i = 0; i < 200; ++i) {
        particle_sim::PARTICLE *p = &particles[i];
        for (int c = 0; c < 3; ++c) {
            p->position[c] = finite(gen);
            p->color[c] = finite(gen);
            p->velocity[c] = finite(gen) * 0.01f;
        }
        p->position[3] = (i & 1) ? nan : -12345.25f;
        p->color[3] = finite(gen);
        p->velocity[3] = (i & 1) ? 98765.5f : -nan;
        p->alp_step = finite(gen) * 0.02f;
        switch (i % 9) {
        case 0: p->lifetime = 0; break;
        case 1: p->lifetime = 1; break;
        case 2: p->lifetime = blife; break;
        case 3: p->lifetime = blife + 2; break;
        case 4: p->lifetime = -1; break;
        default: p->lifetime = 1 + (i * 37) % (blife > 1 ? blife : 2); break;
        }
    }
}

static void test_particle_neon_lane3(std::mt19937 &gen)
{
    for (int scenario = 0; scenario < 12; ++scenario) {
        particle_sim::PARTICLE got[200] = {}, expect[200] = {};
        fill_particles(got, gen, 200);
        std::memcpy(expect, got, sizeof(got));
        particle_sim::update_particles(got);
        reference_update_particles(expect);
        assert(std::memcmp(got, expect, sizeof(got)) == 0);
    }

    const short blives[] = {1, 2, 7, 100, 200, 300, 511, 513};
    const float lngs[] = {0.0f, 499.0f, 500.0f, 650.0f, 800.0f, 801.0f,
                          std::numeric_limits<float>::infinity(), std::numeric_limits<float>::quiet_NaN()};
    const float arates[] = {-1.0f, 0.0f, 0.5f, 128.0f};
    for (int scenario = 0; scenario < 32; ++scenario) {
        particle_sim::HEAT_HAZE got = {}, expect = {};
        got.blife = blives[scenario % 8];
        fill_particles(got.particles, gen, got.blife);
        std::memcpy(&expect, &got, sizeof(got));
        const float lng = lngs[scenario % 8];
        const float arate = arates[scenario % 4];
        particle_sim::update_particles2(&got, lng, arate);
        reference_update_particles2(&expect, lng, arate);
        assert(std::memcmp(&got, &expect, sizeof(got)) == 0);
    }
}

int main()
{
    std::mt19937 gen(0x600f60);
    std::uniform_real_distribution<float> finite(-4096.0f, 4096.0f);
    const float special[] = {0.0f, -0.0f, 1.0f, -1.0f, 0x1.fffffep+127f, -0x1.fffffep+127f,
                             0x1p-149f, -0x1p-149f, 0.00001f, 4096.0f, -4096.0f};
    for (int test = 0; test < 20000; ++test) {
        float m[4][4], in[4], expect[4], got[4];
        for (int c = 0; c < 4; ++c)
            for (int r = 0; r < 4; ++r)
                m[c][r] = (test & 7) == 0 ? special[(test + c * 4 + r) % 11] : finite(gen);
        for (int i = 0; i < 4; ++i)
            in[i] = (test & 3) == 0 ? special[(test + i) % 11] : finite(gen);
        scalar_mul(m, in, expect);

        parts::PartsMat4Neon pn;
        parts::PartsMat4NeonLoad(&pn, m);
        parts::PartsMat4NeonMulV(&pn, in, got);
        for (int i = 0; i < 4; ++i)
            assert(bits(got[i]) == bits(expect[i]));

        distortion::EffectMat4Neon dn;
        distortion::EffectMat4NeonLoad(&dn, &m);
        distortion::EffectMat4NeonMulV(&dn, in, got);
        for (int i = 0; i < 4; ++i)
            assert(bits(got[i]) == bits(expect[i]));
    }

    std::uniform_real_distribution<float> angle(-32.0f, 32.0f);
    const float angle_special[] = {
        0.0f, -0.0f, 1.5707963f, -1.5707963f, 3.1415925f, -3.1415925f,
        4.7123888f, -4.7123888f, 6.2831850f, -6.2831850f,
        0x1p-149f, -0x1p-149f, 20.0f, -20.0f, 1023.999f, -1023.999f
    };
    for (int test = 0; test < 50000; ++test) {
        float in[4], got[4];
        for (int lane = 0; lane < 4; ++lane)
            in[lane] = (test & 7) == 0 ? angle_special[(test + lane) % 16] : angle(gen);
        parts::PartsSinRad4Neon(in, got);
        for (int lane = 0; lane < 4; ++lane)
            assert(bits(got[lane]) == bits(parts::SgSinf(in[lane])));
    }

    for (int n : {33, 66, 825}) {
        float angles[826], expected[826];
        for (int i = 0; i < n; ++i) {
            angles[i] = angle(gen);
            expected[i] = parts::SgSinf(angles[i]);
        }
        angles[n] = expected[n] = 77.0f;
        parts::MikuPan_EffectSinGrid(angles, n);
        assert(!std::memcmp(angles, expected, sizeof(float) * (n + 1)));
    }
    for (int j = 0; j < 1000; ++j) {
        parts::DEFWORK row[33] = {};
        float wave[66];
        const float phase = angle(gen);
        for (auto &point : row) {
            point.rrr = angle(gen);
            point.mm1 = angle(gen);
        }
        parts::EffectScrWaveRow(row, phase, wave);
        for (int i = 0; i < 33; ++i) {
            assert(bits(wave[2*i]) == bits(parts::SgSinf(row[i].mm1 - phase)));
            assert(bits(wave[2*i+1]) == bits(parts::SgSinf((phase + row[i].rrr) * 18.0f)));
        }
    }
    test_particle_neon_lane3(gen);
    test_share_count();
    std::puts("NEON matrix lane order: 20000 bit-exact cases x2 helpers; sine4 200k lanes; particle lane3 exact; IG2 share counts ok");
    return 0;
}
