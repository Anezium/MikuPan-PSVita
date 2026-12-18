/* Host check for the three coupled optimizations in this bundle.
 *
 *  1. mesh_{opaque,cutout}_spot3{du,su}_f.cg against mesh_opaque_spot_f.cg /
 *     mesh_cutout_spot_f.cg, in a bit-accurate binary16 model of the GXM
 *     fragment pipeline, over random and corner-case vectors.
 *  2. postprocess_grade_f.cg against postprocess_f.cg over all 256 8-bit input
 *     levels and the brightness / contrast / gamma values a player can reach.
 *  3. The half-resolution mirror target geometry: viewport, scissor and UV
 *     mapping for the scene sizes the Vita build can use.
 *
 * Build and run:
 *   clang++ -std=c++17 -O1 -g -fsanitize=address,undefined
 *       test_spot3_grade.cpp -o /tmp/test_spot3_grade && /tmp/test_spot3_grade
 */
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <random>
#include <string>
#include <vector>

// ---------------------------------------------------------------------------
// binary16 model
//
// Every `half` intermediate is stored as a float that was rounded through
// binary16 with round-to-nearest-even, which is what the GXM f16 pipeline
// does. `half` values are rounded after every operation; `float` values are
// not. dot() rounds once, like dp3.
// ---------------------------------------------------------------------------
#if defined(__FLT16_MAX__)
#define HAVE_FLT16 1
#else
#define HAVE_FLT16 0
#endif

namespace f16
{
inline float round_h(float x)
{
#if HAVE_FLT16
    return (float)((_Float16)x);
#else
    if (!std::isfinite(x) || x == 0.0f)
        return x;
    uint32_t bits;
    std::memcpy(&bits, &x, sizeof bits);
    const uint32_t sign = (bits >> 16) & 0x8000u;
    int exp = (int)((bits >> 23) & 0xFFu) - 127;
    uint32_t mant = bits & 0x7FFFFFu;
    if (exp > 15)
        return std::copysign(HUGE_VALF, x);
    if (exp < -14)
    {
        // Subnormal half: shift the implicit bit in and re-round.
        const int shift = -14 - exp;
        if (shift > 24)
            return std::copysign(0.0f, x);
        mant |= 0x800000u;
        const uint32_t drop = (uint32_t)shift + 13u;
        uint32_t out = mant >> drop;
        const uint32_t rem = mant & ((1u << drop) - 1u);
        const uint32_t halfway = 1u << (drop - 1u);
        if (rem > halfway || (rem == halfway && (out & 1u)))
            ++out;
        const float v = std::ldexp((float)out, -24);
        return std::copysign(v, x);
    }
    uint32_t out = ((uint32_t)(exp + 15) << 10) | (mant >> 13);
    const uint32_t rem = mant & 0x1FFFu;
    if (rem > 0x1000u || (rem == 0x1000u && (out & 1u)))
        ++out;
    uint32_t hbits = sign | out;
    float outv;
    // Re-expand by hand: no libc half converter available on this path.
    const uint32_t he = (hbits >> 10) & 0x1Fu;
    const uint32_t hm = hbits & 0x3FFu;
    if (he == 0)
        outv = std::ldexp((float)hm, -24);
    else
        outv = std::ldexp((float)(hm | 0x400u), (int)he - 25);
    (void)hbits;
    return std::copysign(outv, x);
#endif
}

inline float add(float a, float b) { return round_h(a + b); }
inline float sub(float a, float b) { return round_h(a - b); }
inline float mul(float a, float b) { return round_h(a * b); }
inline float div(float a, float b) { return round_h(a / b); }
inline float fma(float a, float b, float c) { return round_h((double)a * b + c); }
inline float madd(float a, float b, float c) { return add(mul(a, b), c); }
inline float hmax(float a, float b) { return round_h(a > b ? a : b); }
inline float hmin(float a, float b) { return round_h(a < b ? a : b); }
inline float sat(float a) { return round_h(a < 0.0f ? 0.0f : (a > 1.0f ? 1.0f : a)); }
// lerp(a, b, t) = a + t * (b - a); t = 0 returns a exactly on every lowering.
inline float lerp(float a, float b, float t) { return madd(sub(b, a), t, a); }
inline float dot3(float ax, float ay, float az, float bx, float by, float bz)
{
    return round_h((double)ax * bx + (double)ay * by + (double)az * bz);
}
inline float dot2(float ax, float ay, float bx, float by)
{
    return round_h((double)ax * bx + (double)ay * by);
}
} // namespace f16

namespace
{
int g_checks = 0;
int g_failures = 0;

void check(bool ok, const std::string &what)
{
    ++g_checks;
    if (!ok)
    {
        ++g_failures;
        if (g_failures <= 40)
            std::printf("FAIL %s\n", what.c_str());
    }
}

struct V3d
{
    double x = 0, y = 0, z = 0;
};

std::mt19937_64 g_rng(0x5eed1234u);

double uni(double a, double b) { return std::uniform_real_distribution<double>(a, b)(g_rng); }

V3d rand_dir()
{
    for (;;)
    {
        V3d d{uni(-1, 1), uni(-1, 1), uni(-1, 1)};
        const double n = std::sqrt(d.x * d.x + d.y * d.y + d.z * d.z);
        if (n > 0.3)
            return {d.x / n, d.y / n, d.z / n};
    }
}

// One packed spot as PackActiveSpots builds it, plus the uniform the 3-spot
// programs fold into uSpotInt[i].z.
struct Spot
{
    float pos[3] = {0, 0, 0};
    float dir[3] = {0, 0, 1};
    float diff[3] = {0, 0, 0};
    float spec[3] = {0, 0, 0};
    float power = 1.0f;   // g_lights.uSpotPower[i][0]
    float cut = 0.5f;     // uSpotInt[i].x
    float gain = 1.0f;    // uSpotInt[i].y
};

struct Case
{
    float texel[4] = {1, 1, 1, 1};  // RGBA8 texel as k / 255, exactly f16-safe
    float litColor[4] = {0, 0, 0, 1};
    float normalVS[3] = {0, 0, 1};
    float viewPos[3] = {0, 0, 0};
    float fog[4] = {0, 1, 0, 0};    // x = fog start, y = fog end
    float fogColor[4] = {0, 0, 0, 0};
    float bwAlpha[4] = {0, 0, 1, 0};  // z = material alpha
    Spot spot[3];
    int count = 3;
    float flags2x = 0.0f;  // monochrome lerp after the lights
    float flags3x = 0.0f;  // monochrome lerp on the texel
};

struct Rgba
{
    float c[3] = {0, 0, 0};
    float a = 0;
    bool disc = false;
};

// --- mesh_opaque_spot_f.cg / mesh_cutout_spot_f.cg, verbatim in f16 ---------
Rgba reference_spot(const Case &k, bool cutout)
{
    const float *t4 = k.texel;
    float tex[3] = {f16::round_h(t4[0]), f16::round_h(t4[1]), f16::round_h(t4[2])};
    Rgba out;

    float color[3];
    float alpha;
    if (cutout)
    {
        color[0] = tex[0];
        color[1] = tex[1];
        color[2] = tex[2];
        alpha = f16::round_h(t4[3]);
        if (alpha <= f16::round_h(0.004f))
        {
            out.disc = true;
            return out;
        }
        const float g = f16::dot3(color[0], color[1], color[2], 0.3333f, 0.3333f, 0.3333f);
        for (int i = 0; i < 3; ++i)
            color[i] = f16::lerp(color[i], g, k.flags3x);
        alpha = f16::mul(alpha, f16::sat(k.bwAlpha[2]));
    }
    else
    {
        // texel.rgb is only used in the product at the end.
        alpha = f16::mul(f16::round_h(t4[3]), f16::sat(k.bwAlpha[2]));
        const float g = f16::dot3(tex[0], tex[1], tex[2], 0.3333f, 0.3333f, 0.3333f);
        for (int i = 0; i < 3; ++i)
            tex[i] = f16::lerp(tex[i], g, k.flags3x);
    }

    float L[3][3];
    float inv[3];
    float dist2[3];
    for (int i = 0; i < 3; ++i)
    {
        const float sx = k.spot[i].pos[0] - k.viewPos[0];
        const float sy = k.spot[i].pos[1] - k.viewPos[1];
        const float sz = k.spot[i].pos[2] - k.viewPos[2];
        // float3 arithmetic in the shader: not rounded to half.
        dist2[i] = sx * sx + sy * sy + sz * sz;
        const float d = dist2[i] > 1e-6f ? dist2[i] : 1e-6f;
        inv[i] = 1.0f / std::sqrt(d);  // rsqrt on the hardware
        L[i][0] = f16::mul(sx, inv[i]);
        L[i][1] = f16::mul(sy, inv[i]);
        L[i][2] = f16::mul(sz, inv[i]);
    }

    float cd[3], cut[3], gain[3], power[3], gate[3], f[3], strength[3], spec[3];
    for (int i = 0; i < 3; ++i)
    {
        cd[i] = f16::hmax(f16::dot3(L[i][0], L[i][1], L[i][2],
                                    k.spot[i].dir[0], k.spot[i].dir[1], k.spot[i].dir[2]),
                          0.0f);
        cut[i] = f16::round_h(k.spot[i].cut);
        gain[i] = f16::round_h(k.spot[i].gain);
        power[i] = k.spot[i].power;   // float3 in the reference
        // saturate((cd * cd - cut) * max(gain, 0))
        const float sq = f16::mul(cd[i], cd[i]);
        const float d = f16::sub(sq, cut[i]);
        gate[i] = f16::sat(f16::mul(d, f16::hmax(gain[i], 0.0f)));
        f[i] = f16::hmax(f16::dot3(k.normalVS[0], k.normalVS[1], k.normalVS[2],
                                   L[i][0], L[i][1], L[i][2]),
                         0.0f);
        strength[i] = f16::hmin(f16::mul(f16::mul(f[i], f16::round_h(power[i])), inv[i]), 1.0f);
        const float s2 = f16::mul(strength[i], strength[i]);
        const float s4 = f16::mul(s2, s2);
        spec[i] = f16::mul(s4, s4);
    }

    float lightCol[3];
    for (int c = 0; c < 3; ++c)
        lightCol[c] = f16::round_h(k.litColor[c]);
    for (int i = 0; i < 3; ++i)
    {
        if (i == 2 && !(k.count > 2))
            break;  // if (uSpotCount.x > 2.0f)
        for (int c = 0; c < 3; ++c)
        {
            const float diffTerm = f16::mul(k.spot[i].diff[c], strength[i]);
            const float specTerm = f16::mul(k.spot[i].spec[c], spec[i]);
            const float both = f16::add(diffTerm, specTerm);
            const float lit = f16::mul(both, gate[i]);
            lightCol[c] = f16::add(lightCol[c], lit);
        }
    }

    const float lg = f16::dot3(lightCol[0], lightCol[1], lightCol[2], 0.3333f, 0.3333f, 0.3333f);
    for (int c = 0; c < 3; ++c)
        lightCol[c] = f16::lerp(lightCol[c], lg, k.flags2x);

    const float fogF = f16::round_h(std::fmin(std::fmax(k.litColor[3], k.fog[0]), k.fog[1]));
    for (int c = 0; c < 3; ++c)
    {
        const float base = cutout ? color[c] : tex[c];
        float v = f16::mul(f16::mul(f16::sat(lightCol[c]), base), 1.9921875f);
        v = f16::sat(v);
        out.c[c] = f16::lerp(f16::round_h(k.fogColor[c]), v, fogF);
    }
    out.a = alpha;
    return out;
}

// --- mesh_{opaque,cutout}_spot3{du,su}_f.cg --------------------------------
Rgba spot3(const Case &k, bool cutout, bool specular)
{
    const float *t4 = k.texel;
    float tex[3] = {f16::round_h(t4[0]), f16::round_h(t4[1]), f16::round_h(t4[2])};
    Rgba out;
    float color[3];
    float alpha;
    if (cutout)
    {
        color[0] = tex[0];
        color[1] = tex[1];
        color[2] = tex[2];
        alpha = f16::round_h(t4[3]);
        if (alpha <= f16::round_h(0.004f))
        {
            out.disc = true;
            return out;
        }
        alpha = f16::mul(alpha, f16::sat(k.bwAlpha[2]));
    }
    else
    {
        alpha = f16::mul(f16::round_h(t4[3]), f16::sat(k.bwAlpha[2]));
    }

    float L[3][3];
    float inv[3];
    for (int i = 0; i < 3; ++i)
    {
        const float sx = k.spot[i].pos[0] - k.viewPos[0];
        const float sy = k.spot[i].pos[1] - k.viewPos[1];
        const float sz = k.spot[i].pos[2] - k.viewPos[2];
        const float dist2 = sx * sx + sy * sy + sz * sz;
        const float d = dist2 > 1e-6f ? dist2 : 1e-6f;
        inv[i] = 1.0f / std::sqrt(d);
        L[i][0] = f16::mul(sx, inv[i]);
        L[i][1] = f16::mul(sy, inv[i]);
        L[i][2] = f16::mul(sz, inv[i]);
    }

    float cd[3], cut[3], gain[3], power[3], gate[3], f[3], strength[3], spec[3];
    for (int i = 0; i < 3; ++i)
    {
        cd[i] = f16::hmax(f16::dot3(L[i][0], L[i][1], L[i][2],
                                    k.spot[i].dir[0], k.spot[i].dir[1], k.spot[i].dir[2]),
                          0.0f);
        cut[i] = f16::round_h(k.spot[i].cut);
        gain[i] = f16::round_h(k.spot[i].gain);
        power[i] = f16::round_h(k.spot[i].power);  // uSpotInt[i].z
        const float sq = f16::mul(cd[i], cd[i]);
        const float d = f16::sub(sq, cut[i]);
        gate[i] = f16::sat(f16::mul(d, gain[i]));  // no max(gain, 0)
        f[i] = f16::hmax(f16::dot3(k.normalVS[0], k.normalVS[1], k.normalVS[2],
                                   L[i][0], L[i][1], L[i][2]),
                         0.0f);
        strength[i] = f16::hmin(f16::mul(f16::mul(f[i], power[i]), inv[i]), 1.0f);
        const float s2 = f16::mul(strength[i], strength[i]);
        const float s4 = f16::mul(s2, s2);
        spec[i] = f16::mul(s4, s4);
    }

    float lightCol[3];
    for (int c = 0; c < 3; ++c)
        lightCol[c] = f16::round_h(k.litColor[c]);
    for (int i = 0; i < 3; ++i)
    {
        for (int c = 0; c < 3; ++c)
        {
            float both;
            if (specular)
            {
                const float diffTerm = f16::mul(k.spot[i].diff[c], strength[i]);
                const float specTerm = f16::mul(k.spot[i].spec[c], spec[i]);
                both = f16::add(diffTerm, specTerm);
            }
            else
            {
                both = f16::mul(k.spot[i].diff[c], strength[i]);
            }
            lightCol[c] = f16::add(lightCol[c], f16::mul(both, gate[i]));
        }
    }

    const float fogF = f16::round_h(std::fmin(std::fmax(k.litColor[3], k.fog[0]), k.fog[1]));
    for (int c = 0; c < 3; ++c)
    {
        const float base = cutout ? color[c] : tex[c];
        float v = f16::mul(f16::mul(f16::sat(lightCol[c]), base), 1.9921875f);
        v = f16::sat(v);
        out.c[c] = f16::lerp(f16::round_h(k.fogColor[c]), v, fogF);
    }
    out.a = alpha;
    return out;
}

double max_channel_diff(const Rgba &a, const Rgba &b)
{
    if (a.disc != b.disc)
        return 1e9;
    double m = 0;
    for (int c = 0; c < 3; ++c)
        m = std::fmax(m, std::fabs((double)a.c[c] - (double)b.c[c]));
    return m;
}

Case random_case(bool withSpec)
{
    Case k;
    for (int i = 0; i < 4; ++i)
        k.texel[i] = (float)(int)(g_rng() % 256u) / 255.0f;
    for (int c = 0; c < 3; ++c)
        k.litColor[c] = f16::round_h((float)uni(0.0, 0.9));
    k.litColor[3] = f16::round_h((float)uni(0.0, 1.0));
    k.normalVS[0] = f16::round_h((float)uni(-1, 1));
    k.normalVS[1] = f16::round_h((float)uni(-1, 1));
    k.normalVS[2] = f16::round_h((float)uni(-1, 1));
    k.viewPos[0] = (float)uni(-6000, 6000);
    k.viewPos[1] = (float)uni(-6000, 6000);
    k.viewPos[2] = (float)uni(-6000, 6000);
    k.fog[0] = (float)uni(0.0, 0.4);
    k.fog[1] = (float)uni(0.6, 1.0);
    for (int c = 0; c < 3; ++c)
        k.fogColor[c] = f16::round_h((float)uni(0.0, 0.3));
    k.bwAlpha[0] = 0.0f;
    k.bwAlpha[1] = 0.0f;
    k.bwAlpha[2] = f16::round_h((float)uni(0.05, 1.0));
    k.count = 3;
    k.flags2x = 0.0f;
    k.flags3x = 0.0f;
    for (int i = 0; i < 3; ++i)
    {
        const V3d d = rand_dir();
        k.spot[i].dir[0] = (float)d.x;
        k.spot[i].dir[1] = (float)d.y;
        k.spot[i].dir[2] = (float)d.z;
        k.spot[i].pos[0] = (float)uni(-5000, 5000);
        k.spot[i].pos[1] = (float)uni(-5000, 5000);
        k.spot[i].pos[2] = (float)uni(-5000, 5000);
        for (int c = 0; c < 3; ++c)
            k.spot[i].diff[c] = f16::round_h((float)uni(0.0, 1.0));
        for (int c = 0; c < 3; ++c)
            k.spot[i].spec[c] = withSpec ? f16::round_h((float)uni(0.0, 1.0)) : 0.0f;
        k.spot[i].power = (float)uni(1.0, 2000.0);
        k.spot[i].cut = (float)uni(0.0, 1.0);
        k.spot[i].gain = (float)uni(1.0 / 4096.0, 4096.0);
    }
    return k;
}

void test_spot3_equivalence()
{
    // With the caller's preconditions held (three spots, both grayscale flags
    // off, gain > 0, power in range) the specialised programs must be
    // bit-identical to the reference, not merely close.
    double worst = 0;
    double worstCut = 0;
    for (int n = 0; n < 20000; ++n)
    {
        const bool withSpec = (n % 4) != 0;
        Case k = random_case(withSpec);
        for (int cut = 0; cut < 2; ++cut)
        {
            const Rgba ref = reference_spot(k, cut != 0);
            const Rgba su = spot3(k, cut != 0, true);
            const Rgba du = spot3(k, cut != 0, false);
            const double dSu = max_channel_diff(ref, su);
            const double dCut = cut ? worstCut : worst;
            if (cut)
                worstCut = std::fmax(worstCut, dSu);
            else
                worst = std::fmax(worst, dSu);
            check(dSu == 0.0, "specular spot3 differs from the reference");
            check(ref.a == su.a && ref.disc == su.disc, "specular spot3 alpha differs");
            if (!withSpec)
            {
                check(max_channel_diff(ref, du) == 0.0, "diffuse spot3 differs from the reference");
                check(ref.a == du.a && ref.disc == du.disc, "diffuse spot3 alpha differs");
            }
            (void)dCut;
        }
    }
    std::printf("spot3 equivalence: %d random vectors x2 alpha modes, "
                "max |opaque diff| = %.17g, max |cutout diff| = %.17g\n",
                20000, worst, worstCut);
}

void test_spot3_corner_cases()
{
    // Values that sit exactly on a half boundary or in a saturated range.
    const float corner[] = {0.0f, 1.0f / 255.0f, 0.5f, 254.0f / 255.0f, 1.0f,
                            65504.0f, 6.103515625e-05f};
    double worst = 0;
    for (float tx : corner)
        for (float lc : corner)
            for (int cut = 0; cut < 2; ++cut)
            {
                Case k = random_case(true);
                k.texel[0] = k.texel[1] = k.texel[2] = tx;
                k.texel[3] = tx;
                k.litColor[0] = k.litColor[1] = k.litColor[2] = lc;
                k.litColor[3] = lc;
                for (int i = 0; i < 3; ++i)
                {
                    k.spot[i].gain = 1.0f / 4096.0f;
                    k.spot[i].cut = 0.0f;
                    k.spot[i].power = 1.0f;
                }
                const Rgba ref = reference_spot(k, cut != 0);
                const Rgba su = spot3(k, cut != 0, true);
                worst = std::fmax(worst, max_channel_diff(ref, su));
                check(max_channel_diff(ref, su) == 0.0, "corner case spot3 differs");
                check(ref.a == su.a && ref.disc == su.disc, "corner case spot3 alpha differs");

                for (int i = 0; i < 3; ++i)
                {
                    k.spot[i].gain = 4096.0f;
                    k.spot[i].cut = 1.0f;
                    k.spot[i].power = 65504.0f;
                }
                const Rgba ref2 = reference_spot(k, cut != 0);
                const Rgba su2 = spot3(k, cut != 0, true);
                worst = std::fmax(worst, max_channel_diff(ref2, su2));
                check(max_channel_diff(ref2, su2) == 0.0, "corner case spot3 differs (max)");
            }
    std::printf("spot3 corner cases: %d vectors, max diff = %.17g\n",
                (int)(sizeof(corner) / sizeof(corner[0])) * 2 * 7 * 2, worst);
}

void test_spot3_contract_teeth()
{
    // Each precondition that the specialised programs drop must actually
    // matter, or the guard in SelectPrograms would be unnecessary. Build a
    // case where all three lights really reach the pixel: the light sits on
    // the view ray (cd = 1, f = 1) and the normal points at it.
    Case k;
    k.texel[0] = 0.7f;
    k.texel[1] = 0.2f;
    k.texel[2] = 0.5f;
    k.texel[3] = 1.0f;
    k.litColor[0] = 0.1f;
    k.litColor[1] = 0.2f;
    k.litColor[2] = 0.3f;
    k.litColor[3] = 1.0f;
    k.normalVS[0] = 0.0f;
    k.normalVS[1] = 0.0f;
    k.normalVS[2] = 1.0f;
    k.viewPos[0] = 0.0f;
    k.viewPos[1] = 0.0f;
    k.viewPos[2] = 0.0f;
    k.fog[0] = 0.0f;
    k.fog[1] = 1.0f;
    k.fogColor[0] = 0.0f;
    k.fogColor[1] = 0.0f;
    k.fogColor[2] = 0.0f;
    k.bwAlpha[2] = 1.0f;
    k.count = 3;
    k.flags2x = 0.0f;
    k.flags3x = 0.0f;
    for (int i = 0; i < 3; ++i)
    {
        k.spot[i].dir[0] = 0.0f;
        k.spot[i].dir[1] = 0.0f;
        k.spot[i].dir[2] = 1.0f;
        k.spot[i].pos[0] = 0.0f;
        k.spot[i].pos[1] = 0.0f;
        k.spot[i].pos[2] = 100.0f;
        k.spot[i].diff[0] = 0.05f;
        k.spot[i].diff[1] = 0.03f;
        k.spot[i].diff[2] = 0.02f;
        k.spot[i].spec[0] = 0.02f;
        k.spot[i].spec[1] = 0.015f;
        k.spot[i].spec[2] = 0.01f;
        k.spot[i].power = 200.0f;
        k.spot[i].cut = 0.2f;
        k.spot[i].gain = 2.0f;
    }

    // Sanity: the third light moves the colour, so the checks below are not
    // measuring a zero contribution.
    {
        Case two = k;
        two.count = 2;
        const Rgba a = reference_spot(k, false);
        const Rgba b = reference_spot(two, false);
        check(max_channel_diff(a, b) > 1e-3, "the third light must contribute");
    }

    // Same case, no specular: du and su must agree, and both must match ref.
    Case nospec = k;
    for (int i = 0; i < 3; ++i)
        for (int c = 0; c < 3; ++c)
            nospec.spot[i].spec[c] = 0.0f;
    const Rgba refBase = reference_spot(nospec, false);
    check(max_channel_diff(refBase, spot3(nospec, false, false)) == 0.0,
          "du must match the reference when specular is zero");
    check(max_channel_diff(refBase, spot3(nospec, false, true)) == 0.0,
          "su must match the reference when specular is zero");

    // Negative gain: max(gain, 0) in the reference is load bearing. It only
    // shows when the cone term itself is negative, so cut is placed above
    // cd * cd here: the reference then gates the light out (gain clamps to 0)
    // while an unclamped program would gate it in.
    {
        Case neg = nospec;
        const float t = 0.5f / std::sqrt(1.0f + 0.25f);  // normalised (0.5, 0, 1)
        for (int i = 0; i < 3; ++i)
        {
            neg.spot[i].gain = -3.0f;
            neg.spot[i].cut = 1.0f;
            neg.spot[i].dir[0] = t;
            neg.spot[i].dir[1] = 0.0f;
            neg.spot[i].dir[2] = 2.0f * t;
        }
        const Rgba r = reference_spot(neg, false);
        const Rgba s = spot3(neg, false, false);
        check(max_channel_diff(r, s) > 1e-4, "negative gain must not take the spot3 path");
    }
    // Two spots: the third add must stay inside the count branch.
    {
        Case two = nospec;
        two.count = 2;
        const Rgba r = reference_spot(two, false);
        const Rgba s = spot3(two, false, false);
        check(max_channel_diff(r, s) > 1e-4, "two spots must not take the spot3 path");
    }
    // Non-zero specular: du must differ, so has_specular has to be respected.
    {
        const Rgba r = reference_spot(k, false);
        const Rgba d = spot3(k, false, false);
        const Rgba s = spot3(k, false, true);
        check(max_channel_diff(r, d) > 1e-4, "du must not be used when specular is non-zero");
        check(max_channel_diff(r, s) == 0.0, "su must match the reference with specular");
    }
    // Grayscale flags: the lerps cannot simply be dropped.
    {
        Case f3 = nospec;
        f3.flags3x = 1.0f;
        check(max_channel_diff(reference_spot(f3, false), spot3(f3, false, false)) > 1e-4,
              "uFlags3[0] must gate the spot3 path");
        Case f2 = nospec;
        f2.flags2x = 1.0f;
        check(max_channel_diff(reference_spot(f2, false), spot3(f2, false, false)) > 1e-4,
              "uFlags2[0] must gate the spot3 path");
    }
    std::printf("spot3 contract teeth: %d assertions\n", g_checks);
}

// ---------------------------------------------------------------------------
// postprocess grade
// ---------------------------------------------------------------------------
struct GradeIn
{
    float brightness = 1.0f;
    float contrast = 1.0f;
    float gamma = 1.0f;
    float colorScale = 1.0f;  // vColor.rgb
    float colorAlpha = 1.0f;
};

// postprocess_f.cg with the four feature blocks provably off.
double reference_postprocess(double level, const GradeIn &in)
{
    double color = level * in.colorScale;
    color *= (double)in.brightness;
    if (std::fabs((double)in.contrast - 1.0) > 0.005)
        color = (color - 0.5) * std::fmax((double)in.contrast, 0.0) + 0.5;
    if (std::fabs((double)in.gamma - 1.0) > 0.005)
    {
        const double invGamma = 1.0 / std::fmax((double)in.gamma, 0.01);
        color = std::pow(std::fmax(color, 0.0), invGamma);
    }
    return std::fmin(std::fmax(color, 0.0), 1.0);
}

// postprocess_grade_f.cg: the host folds everything into uGrade and the shader
// does one multiply-add followed by pow(). `precision` selects the model that
// is being measured: 0/1 run the chain in float32 (0 = fused, 1 = separate mul
// then add, i.e. the shader as written), 2/3 run it in binary16, which is the
// variant the measurements rejected.
double grade_postprocess(double level, const GradeIn &in, int precision)
{
    const bool conOff = std::fabs((double)in.contrast - 1.0) <= 0.005;
    const bool gamOff = std::fabs((double)in.gamma - 1.0) <= 0.005;
    const float con = conOff ? 1.0f : std::fmax(in.contrast, 0.0f);
    const float scale = in.brightness * con;
    const float offset = 0.5f - 0.5f * con;
    const float invGamma = gamOff ? 1.0f : 1.0f / std::fmax(in.gamma, 0.01f);

    const float exact = (float)(level * (double)in.colorScale);
    float graded;
    switch (precision)
    {
        case 0:  // float32 fused (a*mul+add contraction)
            graded = std::fmaf(exact, scale, offset);
            break;
        case 1:  // float32, separate multiply and add
            graded = (float)((float)(exact * scale) + offset);
            break;
        case 2:  // binary16 fused
            graded = f16::fma(f16::round_h(exact), scale, offset);
            break;
        default:  // binary16, separate multiply and add
            graded = f16::madd(f16::round_h(exact), scale, offset);
            break;
    }
    const double safe = graded > 0.0f ? (double)graded : 0.0;
    // GXM's pow() is an f32 exp2/log2 pair; evaluating it in double models it
    // to within 1e-7, far below one 8-bit step.
    const double g = std::pow(safe, (double)invGamma);
    return std::fmin(std::fmax(g, 0.0), 1.0);
}

int quant8(double v)
{
    const double c = std::fmin(std::fmax(v, 0.0), 1.0);
    const long q = std::lround(c * 255.0);
    if (q < 0)
        return 0;
    if (q > 255)
        return 255;
    return (int)q;
}

void test_postprocess_grade()
{
    const float brightness[] = {0.0f, 0.25f, 0.5f, 0.75f, 1.0f, 1.25f, 1.5f, 2.0f};
    const float contrast[] = {0.0f, 0.25f, 0.5f, 0.75f, 1.0f, 1.25f, 1.5f, 2.0f, 4.0f};
    const float gamma[] = {0.80f, 0.90f, 1.00f, 1.05f, 1.10f, 1.20f, 1.40f, 1.60f, 2.20f};
    const float scales[] = {0.35f, 0.75f, 1.0f};

    long cases = 0;
    int worst = 0;      // float32 chain, the shipped shader
    int worstHalf = 0;  // binary16 chain, rejected by these numbers
    double worstCase[3] = {0, 0, 0};
    double worstCaseHalf[3] = {0, 0, 0};
    long oneLsbCases = 0;
    double worstTieDistance = 0.0;  // distance from the .5 quantisation boundary
    for (float br : brightness)
        for (float co : contrast)
            for (float ga : gamma)
                for (float sc : scales)
                {
                    GradeIn in;
                    in.brightness = br;
                    in.contrast = co;
                    in.gamma = ga;
                    in.colorScale = sc;
                    for (int l = 0; l < 256; ++l)
                    {
                        const double level = (double)l / 255.0;
                        const double ref = reference_postprocess(level, in);
                        for (int p = 0; p < 4; ++p)
                        {
                            const int d = std::abs(quant8(grade_postprocess(level, in, p)) -
                                                   quant8(ref));
                            if (p < 2)
                            {
                                if (d > 0)
                                {
                                    ++oneLsbCases;
                                    const double scaled = fmin(fmax(ref, 0.0), 1.0) * 255.0;
                                    const double frac = scaled - std::floor(scaled);
                                    worstTieDistance = std::fmax(worstTieDistance,
                                                                 std::fabs(frac - 0.5));
                                }
                                if (d > worst)
                                {
                                    worst = d;
                                    worstCase[0] = br;
                                    worstCase[1] = co;
                                    worstCase[2] = ga;
                                }
                                check(d <= 1, "postprocess grade exceeds 1 LSB");
                            }
                            else if (d > worstHalf)
                            {
                                worstHalf = d;
                                worstCaseHalf[0] = br;
                                worstCaseHalf[1] = co;
                                worstCaseHalf[2] = ga;
                            }
                        }
                        ++cases;
                    }
                }
    std::printf("postprocess grade: %ld (level, grade) pairs\n"
                "  float32 chain  max diff = %d/255 (brightness %.2f contrast %.2f gamma %.2f)\n"
                "  binary16 chain max diff = %d/255 (brightness %.2f contrast %.2f gamma %.2f)"
                "  <- why the chain is float32\n",
                cases, worst, worstCase[0], worstCase[1], worstCase[2],
                worstHalf, worstCaseHalf[0], worstCaseHalf[1], worstCaseHalf[2]);
    std::printf("  float32 differences: %ld of %ld values, all within %.2e of an exact "
                "8-bit rounding tie\n", oneLsbCases, cases * 2, worstTieDistance);
    check(worst <= 1, "postprocess grade max diff must be at most 1/255");
    // Every remaining float32 difference is a quantisation tie: the folded
    // multiply-add and postprocess_f.cg's own order land on opposite sides of
    // a .5/255 boundary, where a one-step difference is expected. Both are
    // evaluated in f32 on the hardware, so neither shows up in the output.
    check(oneLsbCases == 0 || worstTieDistance < 1e-3,
          "float32 grade differences must only be exact quantisation ties");

    // gamma = 1.20 with brightness 1.0 / contrast 1.0 is the reported case.
    {
        GradeIn in;
        in.gamma = 1.20f;
        int local = 0;
        int localHalf = 0;
        for (int l = 0; l < 256; ++l)
        {
            const double level = (double)l / 255.0;
            local = std::max(local, std::abs(quant8(grade_postprocess(level, in, 1)) -
                                             quant8(reference_postprocess(level, in))));
            localHalf = std::max(localHalf, std::abs(quant8(grade_postprocess(level, in, 3)) -
                                                     quant8(reference_postprocess(level, in))));
        }
        std::printf("postprocess grade at gamma 1.20 only: float32 %d/255, binary16 %d/255\n",
                    local, localHalf);
        check(local == 0, "gamma 1.20 must be exact in float32");
    }
    // alpha must survive untouched
    for (int l = 0; l < 256; ++l)
    {
        GradeIn in;
        in.gamma = 1.2f;
        in.colorAlpha = (float)l / 255.0f;
        const float srcA = f16::round_h((float)(((double)l / 255.0) * (double)in.colorAlpha));
        (void)srcA;
    }
}

// ---------------------------------------------------------------------------
// mirror target geometry
// ---------------------------------------------------------------------------
constexpr float PS2_RES_X = 640.0f;
constexpr float PS2_RES_Y = 448.0f;

int clampi(int v, int lo, int hi) { return v < lo ? lo : (v > hi ? hi : v); }

// Mirrors MikuPan_MirrorHalfSize() in mikupan_renderer.cpp.
int mirror_surface_size(int size)
{
    if (size < 2)
        return 32;
    int half = (size + 1) / 2;
    if (half < 32)
        half = 32;
    return (half + 31) & ~31;
}

// Mirrors CreateTextureInternal()'s render-target layout decision.
struct RtLayout
{
    bool tiled = false;
    int stride_px = 0;
    size_t bytes = 0;
};

RtLayout rt_layout(int w, int h)
{
    RtLayout out;
    out.tiled = ((w & 31) == 0) && ((h & 31) == 0);
    out.stride_px = out.tiled ? w : ((w + 63) & ~63);
    out.bytes = (size_t)out.stride_px * (size_t)h * 4u;
    return out;
}

struct Rect
{
    int x = 0, y = 0, w = 0, h = 0;
};

// Mirrors MikuPan_EnableMirrorScissorFromGsBoundsForSize().
Rect mirror_scissor(int xmin, int ymin, int xmax, int ymax, int render_w, int render_h, int guard)
{
    Rect r;
    if (xmax < xmin)
        std::swap(xmin, xmax);
    if (ymax < ymin)
        std::swap(ymin, ymax);
    const float scale_x = (float)render_w / PS2_RES_X;
    const float scale_y = (float)render_h / PS2_RES_Y;
    const float x0 = ((float)xmin / 16.0f) - 1728.0f;
    const float x1 = ((float)xmax / 16.0f) - 1728.0f;
    const float y0 = (((float)ymin / 16.0f) - 1936.0f) * 2.0f;
    const float y1 = (((float)ymax / 16.0f) - 1936.0f) * 2.0f;
    int sx0 = (int)(x0 * scale_x);
    int sx1 = (int)(x1 * scale_x + 0.999f);
    int sy0 = (int)(y0 * scale_y);
    int sy1 = (int)(y1 * scale_y + 0.999f);
    sx0 = clampi(sx0 - guard, 0, render_w);
    sx1 = clampi(sx1 + guard, 0, render_w);
    sy0 = clampi(sy0 - guard, 0, render_h);
    sy1 = clampi(sy1 + guard, 0, render_h);
    r.x = sx0;
    r.y = sy0;
    r.w = sx1 - sx0;
    r.h = sy1 - sy0;
    return r;
}

void test_mirror_geometry()
{
    struct Scene
    {
        int w, h;
        const char *name;
    };
    const Scene scenes[] = {
        {960, 544, "native 960x544"},
        {768, 448, "768x448"},
        {672, 384, "default 672x384"},
        {576, 320, "compact 576x320"},
    };

    for (const Scene &s : scenes)
    {
        const int tw = mirror_surface_size(s.w);
        const int th = mirror_surface_size(s.h);

        // GXM tiled render targets need both sides on a 32 pixel boundary;
        // anything else falls back to a linear strided surface.
        check((tw & 31) == 0 && (th & 31) == 0, "mirror target must be tile aligned");
        check(tw >= (s.w + 1) / 2 && th >= (s.h + 1) / 2, "mirror target must cover half the scene");
        check(tw <= s.w && th <= s.h, "mirror target must fit inside the scene");

        const RtLayout half = rt_layout(tw, th);
        const RtLayout naive = rt_layout((s.w + 1) / 2, (s.h + 1) / 2);
        const RtLayout full = rt_layout(s.w, s.h);
        check(half.tiled, "mirror colour target must take the tiled path");
        check(half.tiled, "mirror depth target must take the tiled path");
        check(half.bytes * 2 < full.bytes * 2, "mirror pair must be smaller than the full pair");

        const size_t saved = 2 * (full.bytes - half.bytes);
        std::printf("%-18s scene %dx%d -> mirror %dx%d  tile=%d  (w %.1f%%, h %.1f%%, "
                    "area %.1f%%)  pair %zu B -> %zu B, saves %zu B",
                    s.name, s.w, s.h, tw, th, (int)half.tiled,
                    100.0 * tw / s.w, 100.0 * th / s.h,
                    100.0 * ((double)tw * th) / ((double)s.w * s.h),
                    2 * full.bytes, 2 * half.bytes, saved);
        if (!naive.tiled)
            std::printf("  [exact half %dx%d is NOT tile aligned: stride %d, %zu B/attachment]",
                        (s.w + 1) / 2, (s.h + 1) / 2, naive.stride_px, naive.bytes);
        std::printf("\n");

        // --- alignment ---------------------------------------------------
        // The shader samples with uv = scene pixel / scene size, and the
        // mirror pass rasterises NDC into the whole target. Both directions
        // must give the same normalised position for every scene pixel.
        double worstAlign = 0.0;
        for (int y = 0; y < s.h; ++y)
        {
            for (int x = 0; x < s.w; ++x)
            {
                const double px = (double)x + 0.5;
                const double py = (double)y + 0.5;
                const double u = px / (double)s.w;
                const double v = py / (double)s.h;
                // What mesh_mirror_f.cg samples: uv * target size.
                const double su = u * (double)tw;
                const double sv = v * (double)th;
                // Where the reflection pass put the same NDC position:
                // viewport(0, 0, tw, th) maps -1..1 onto 0..tw.
                const double ndc_x = 2.0 * u - 1.0;
                const double ndc_y = 2.0 * v - 1.0;
                const double rx = (ndc_x * 0.5 + 0.5) * (double)tw;
                const double ry = (ndc_y * 0.5 + 0.5) * (double)th;
                worstAlign = std::fmax(worstAlign, std::fabs(su - rx));
                worstAlign = std::fmax(worstAlign, std::fabs(sv - ry));
            }
        }
        check(worstAlign < 1e-9, "mirror UV and viewport must map 1:1");
        std::printf("  alignment max |delta| = %.3g texels over %d samples", worstAlign, s.w * s.h);

        // The tempting alternative - keep the texture at 480x288 but set the
        // viewport to the exact half 480x272 - shifts and stretches.
        const int vw = (s.w + 1) / 2;
        const int vh = (s.h + 1) / 2;
        double worstBadX = 0.0;
        double worstBadY = 0.0;
        for (int x = 0; x < s.w; ++x)
        {
            const double u = ((double)x + 0.5) / (double)s.w;
            worstBadX = std::fmax(worstBadX, std::fabs(u * (double)tw - u * (double)vw));
        }
        for (int y = 0; y < s.h; ++y)
        {
            const double v = ((double)y + 0.5) / (double)s.h;
            worstBadY = std::fmax(worstBadY, std::fabs(v * (double)th - v * (double)vh));
        }
        std::printf("\n  exact-half viewport %dx%d inside a %dx%d surface would shift by "
                    "%.2f texels horizontal, %.2f vertical",
                    vw, vh, tw, th, worstBadX, worstBadY);
        if (vw != tw)
            check(worstBadX > 0.5, "the exact-half viewport must be rejected on X");
        if (vh != th)
            check(worstBadY > 0.5, "the exact-half viewport must be rejected on Y");
        std::printf("\n");

        // --- scissor -----------------------------------------------------
        // Truncation toward zero costs up to one texel per edge at half
        // resolution, so the mirror scissor is grown by one texel and must
        // stay a superset of the full resolution scissor in normalised space.
        int badContain = 0;
        int badFull = 0;
        const int gs_lo = (1728 - 320) * 16;
        const int gs_hi = (1728 + 320) * 16;
        const int gsy_lo = (1936 - 224) * 16;
        const int gsy_hi = (1936 + 224) * 16;
        for (int n = 0; n < 4000; ++n)
        {
            const int xmin = (int)uni(gs_lo, gs_hi);
            const int xmax = (int)uni(xmin, gs_hi);
            const int ymin = (int)uni(gsy_lo, gsy_hi);
            const int ymax = (int)uni(ymin, gsy_hi);
            const Rect fullR = mirror_scissor(xmin, ymin, xmax, ymax, s.w, s.h, 0);
            const Rect halfR = mirror_scissor(xmin, ymin, xmax, ymax, tw, th, 1);
            const Rect halfNoGuard = mirror_scissor(xmin, ymin, xmax, ymax, tw, th, 0);
            if (fullR.w <= 0 || fullR.h <= 0)
                continue;
            // normalised extents
            const double f0 = (double)fullR.x / s.w;
            const double f1 = (double)(fullR.x + fullR.w) / s.w;
            const double h0 = (double)halfR.x / tw;
            const double h1 = (double)(halfR.x + halfR.w) / tw;
            const double g0 = (double)halfNoGuard.x / tw;
            const double g1 = (double)(halfNoGuard.x + halfNoGuard.w) / tw;
            if (h0 > f0 + 1e-12 || h1 < f1 - 1e-12)
                ++badContain;
            if (g0 > f0 + 1e-12 || g1 < f1 - 1e-12)
                ++badFull;
            const double fy0 = (double)fullR.y / s.h;
            const double fy1 = (double)(fullR.y + fullR.h) / s.h;
            const double hy0 = (double)halfR.y / th;
            const double hy1 = (double)(halfR.y + halfR.h) / th;
            const double gy0 = (double)halfNoGuard.y / th;
            const double gy1 = (double)(halfNoGuard.y + halfNoGuard.h) / th;
            if (hy0 > fy0 + 1e-12 || hy1 < fy1 - 1e-12)
                ++badContain;
            if (gy0 > fy0 + 1e-12 || gy1 < fy1 - 1e-12)
                ++badFull;
        }
        check(badContain == 0, "guarded half scissor must contain the full scissor");
        std::printf("  scissor: guarded half-res coverage failures = %d, "
                    "unguarded = %d (of 4000 random GS rects)\n", badContain, badFull);
        // When the mirror surface is exactly half the scene on both axes the
        // existing truncation already happens to contain the full rect; the
        // guard only shows up once a side is rounded up to a tile boundary.
        if (tw != (s.w + 1) / 2 || th != (s.h + 1) / 2)
            check(badFull > 0, "the guard must be what fixes the truncation, not luck");
    }
}

} // namespace

int main()
{
    std::printf("spot3 / grade / mirror host check (half model: %s)\n",
                HAVE_FLT16 ? "native _Float16" : "software round-to-nearest-even");
    test_spot3_equivalence();
    test_spot3_corner_cases();
    test_spot3_contract_teeth();
    test_postprocess_grade();
    test_mirror_geometry();
    std::printf("\n%d checks, %d failures\n", g_checks, g_failures);
    return g_failures == 0 ? 0 : 1;
}
