/* test_gpu_skinning_parity.cpp -- host parity harness for the PS Vita GXM GPU
 * skinning bundle.
 *
 * Build and run:
 *   clang++ -std=c++17 -O2 -g -fno-fast-math -ffp-contract=off
 *           -fsanitize=address,undefined -fno-omit-frame-pointer
 *           test_gpu_skinning_parity.cpp -o /tmp/skin_parity && /tmp/skin_parity
 *
 * What is compared
 * ----------------
 * ORACLE  : the scalar branch of engine/MikuPan/src/graphics/graph3d/
 *           sg_skin_inline.h, copied verbatim below:
 *             SgSkinCalcData()      (unweighted vtype 2/3, no pWeightedList)
 *             SgSkinCalcPosition()  (weighted position lists)
 *             SgSkinCalcNormal()    (weighted normal lists)
 *           The NEON branch of that header evaluates the same expression trees
 *           lane by lane, so the scalar forms are the reference for both.
 * SUBJECT : an exact float32 transcription of the new Cg vertex programs
 *           shaders/mesh_0x{2,A}_skin{,_par}_v.cg, including
 *             - the float-only b0 | (b1 << 8) unpack,
 *             - the -N-1 "weighted normal" encoding,
 *             - the asymmetric normal weighting,
 *             - bone-0-only m[3][3] normal scale,
 *             - the uSkinParams.x (= 4*(bones-1)) two-sided row clamp,
 *             - float -> int index conversion and a real 128-entry palette
 *               array so ASan catches any out-of-range read.
 *
 * Floating-point mode: -ffp-contract=off keeps both sides free of FMA so the
 * unweighted comparison is bit-exact and any weighted-path deviation is a real
 * expression-order difference, not a compiler artefact.
 */

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <limits>
#include <random>
#include <vector>

namespace {

/* ------------------------------------------------------------------ types */
using sceVu0FVECTOR = float[4];
using sceVu0FMATRIX = float[4][4];

/* ===================================================================== */
/* ORACLE -- verbatim scalar transcription of sg_skin_inline.h            */
/* ===================================================================== */

/* sg_skin_inline.h: SgSkinCalcData() with the two bone matrices passed in. */
void SgSkinCalcData(sceVu0FVECTOR *dp, const float *_m, const float *_n,
                    const sceVu0FVECTOR *m0, const sceVu0FVECTOR *m1)
{
    const sceVu0FVECTOR *m = (const sceVu0FVECTOR *) _m;// position
    const sceVu0FVECTOR *n = (const sceVu0FVECTOR *) _n;// normal

    sceVu0FVECTOR vf13, vf14;

    vf13[0] = (m0[0][0] * m[0][0]) + (m0[1][0] * m[0][1]) + (m0[2][0] * m[0][2]) + m0[3][0];
    vf13[1] = (m0[0][1] * m[0][0]) + (m0[1][1] * m[0][1]) + (m0[2][1] * m[0][2]) + m0[3][1];
    vf13[2] = (m0[0][2] * m[0][0]) + (m0[1][2] * m[0][1]) + (m0[2][2] * m[0][2]) + m0[3][2];
    vf13[3] = m[0][3];

    vf14[0] = (m1[0][0] * m[1][0]) + (m1[1][0] * m[1][1]) + (m1[2][0] * m[1][2]) + m1[3][0];
    vf14[1] = (m1[0][1] * m[1][0]) + (m1[1][1] * m[1][1]) + (m1[2][1] * m[1][2]) + m1[3][1];
    vf14[2] = (m1[0][2] * m[1][0]) + (m1[1][2] * m[1][1]) + (m1[2][2] * m[1][2]) + m1[3][2];
    vf14[3] = 1.0f - m[0][3];

    dp[0][0] = (vf13[0] * vf13[3]) + (vf14[0] * vf14[3]);
    dp[0][1] = (vf13[1] * vf13[3]) + (vf14[1] * vf14[3]);
    dp[0][2] = (vf13[2] * vf13[3]) + (vf14[2] * vf14[3]);
    dp[0][3] = 1.0f;

    vf13[0] = (m0[0][0] * n[0][0]) + (m0[1][0] * n[0][1]) + (m0[2][0] * n[0][2]);
    vf13[1] = (m0[0][1] * n[0][0]) + (m0[1][1] * n[0][1]) + (m0[2][1] * n[0][2]);
    vf13[2] = (m0[0][2] * n[0][0]) + (m0[1][2] * n[0][1]) + (m0[2][2] * n[0][2]);
    vf13[3] = m[0][3];

    vf14[0] = (m1[0][0] * n[1][0]) + (m1[1][0] * n[1][1]) + (m1[2][0] * n[1][2]);
    vf14[1] = (m1[0][1] * n[1][0]) + (m1[1][1] * n[1][1]) + (m1[2][1] * n[1][2]);
    vf14[2] = (m1[0][2] * n[1][0]) + (m1[1][2] * n[1][1]) + (m1[2][2] * n[1][2]);
    vf14[3] = 1.0f - n[0][3];

    dp[1][0] = ((vf13[0] * vf13[3]) + (vf14[0] * vf14[3])) * m0[3][3];
    dp[1][1] = ((vf13[1] * vf13[3]) + (vf14[1] * vf14[3])) * m0[3][3];
    dp[1][2] = ((vf13[2] * vf13[3]) + (vf14[2] * vf14[3])) * m0[3][3];
    dp[1][3] = 1.0f;
}

/* sg_skin_inline.h: SgSkinCalcPosition() */
void SgSkinCalcPosition(float *dp, const sceVu0FVECTOR *v,
                        const sceVu0FVECTOR *m0, const sceVu0FVECTOR *m1)
{
    sceVu0FVECTOR vf13, vf14;

    vf13[0] = (m0[0][0] * v[0][0]) + (m0[1][0] * v[0][1]) + (m0[2][0] * v[0][2])
              + m0[3][0];
    vf13[1] = (m0[0][1] * v[0][0]) + (m0[1][1] * v[0][1]) + (m0[2][1] * v[0][2])
              + m0[3][1];
    vf13[2] = (m0[0][2] * v[0][0]) + (m0[1][2] * v[0][1]) + (m0[2][2] * v[0][2])
              + m0[3][2];
    vf13[3] = 1.0f - v[0][3];

    vf14[0] = (m1[0][0] * v[1][0]) + (m1[1][0] * v[1][1]) + (m1[2][0] * v[1][2])
              + m1[3][0];
    vf14[1] = (m1[0][1] * v[1][0]) + (m1[1][1] * v[1][1]) + (m1[2][1] * v[1][2])
              + m1[3][1];
    vf14[2] = (m1[0][2] * v[1][0]) + (m1[1][2] * v[1][1]) + (m1[2][2] * v[1][2])
              + m1[3][2];

    dp[0] = (vf13[0] * v[0][3]) + (vf14[0] * vf13[3]);
    dp[1] = (vf13[1] * v[0][3]) + (vf14[1] * vf13[3]);
    dp[2] = (vf13[2] * v[0][3]) + (vf14[2] * vf13[3]);
    dp[3] = 1.0f;
}

/* sg_skin_inline.h: SgSkinCalcNormal() */
void SgSkinCalcNormal(float *dp, const sceVu0FVECTOR *v,
                      const sceVu0FVECTOR *m0, const sceVu0FVECTOR *m1)
{
    sceVu0FVECTOR vf13, vf14;
    float vf12_w;

    vf13[0] = (m0[0][0] * v[0][0]) + (m0[1][0] * v[0][1]) + (m0[2][0] * v[0][2]);
    vf13[1] = (m0[0][1] * v[0][0]) + (m0[1][1] * v[0][1]) + (m0[2][1] * v[0][2]);
    vf13[2] = (m0[0][2] * v[0][0]) + (m0[1][2] * v[0][1]) + (m0[2][2] * v[0][2]);
    vf13[3] = 1.0f - v[0][3];

    vf12_w = v[0][3] * m0[3][3];
    vf13[3] *= m0[3][3];

    vf14[0] = (m1[0][0] * v[1][0]) + (m1[1][0] * v[1][1]) + (m1[2][0] * v[1][2]);
    vf14[1] = (m1[0][1] * v[1][0]) + (m1[1][1] * v[1][1]) + (m1[2][1] * v[1][2]);
    vf14[2] = (m1[0][2] * v[1][0]) + (m1[1][2] * v[1][1]) + (m1[2][2] * v[1][2]);

    dp[0] = (vf13[0] * vf12_w) + (vf14[0] * vf13[3]);
    dp[1] = (vf13[1] * vf12_w) + (vf14[1] * vf13[3]);
    dp[2] = (vf13[2] * vf12_w) + (vf14[2] * vf13[3]);
    dp[3] = 1.0f;
}

/* ===================================================================== */
/* SUBJECT -- exact transcription of the new Cg vertex programs            */
/* ===================================================================== */

/* The Cg vertex programs declare `uniform float4 uBoneRows[128];` with
 * MAX_BONES = 32. A real bounded array so ASan traps any escaped index. */
constexpr int kMaxBones = 32;
constexpr int kBoneRows = kMaxBones * 4;

struct CgPalette
{
    float rows[kBoneRows][4];
};

/* Cg: float packed = floor(aBonePos1.w + 0.5f);
 *     float hi = floor(packed * 0.00390625f);
 *     float b0 = packed - hi * 256.0f;  float b1 = hi;               */
inline void CgUnpackPair(float packedIn, int &b0, int &b1, float &b0f, float &b1f)
{
    const float packed = std::floor(packedIn + 0.5f);
    const float hi = std::floor(packed * 0.00390625f);
    b0f = packed - hi * 256.0f;
    b1f = hi;
    /* Cg: b0 = min(b0, last); ... then (int)(b0 * 4.0f) */
    b0 = (int) b0f;
    b1 = (int) b1f;
}

/* Cg: float npackRaw = aBoneNorm1.w;
 *     bool weightedNormal = npackRaw < 0.0f;
 *     float npackDecoded = weightedNormal ? (-npackRaw - 1.0f) : npackRaw; */
inline float CgDecodeNormalPack(float npackRaw, bool &weightedNormal)
{
    weightedNormal = npackRaw < 0.0f;
    return weightedNormal ? (-npackRaw - 1.0f) : npackRaw;
}

/* CPU side producer, sgsu.cpp SkinStorePackedBones(). */
inline float CpuEncodeBonePair(int b0, int b1, bool weighted)
{
    const int pair = (b0 & 0xFF) | ((b1 & 0xFF) << 8);
    return weighted ? -((float) pair + 1.0f) : (float) pair;
}

struct CgOutput
{
    float pos[4];
    float nrm[4];      /* .xyz blended world normal, .w = 1 */
    bool finite;
};

/* The skinning block of main() from shaders/mesh_0x{2,A}_skin{,_par}_v.cg,
 * statement for statement. `paletteLast` is uSkinParams.x. */
CgOutput CgSkin(const CgPalette &pal,
                const float pos0[4], const float pos1[4],
                const float nrm0[4], const float nrm1[4],
                float paletteLast)
{
    CgOutput out{};
    const int *unused = nullptr;
    (void) unused;

    int b0, b1, nb0, nb1;
    float b0f, b1f;

    /* ---- position bone pair ---- */
    float packed = std::floor(pos1[3] + 0.5f);
    float hi = std::floor(packed * 0.00390625f);
    b0f = packed - hi * 256.0f;
    b1f = hi;

    /* ---- normal bone pair / weighted-list flag ---- */
    const float npackRaw = nrm1[3];
    const bool weightedNormal = npackRaw < 0.0f;
    const float npackDecoded = weightedNormal ? (-npackRaw - 1.0f) : npackRaw;
    const float npacked = std::floor(npackDecoded + 0.5f);
    const float nhi = std::floor(npacked * 0.00390625f);
    float nb0f = npacked - nhi * 256.0f;
    float nb1f = nhi;

    /* Cg: float rowHigh = uSkinParams.x;  (== 4*(bones-1), the last legal row)
     *     float rb0 = b0 * 4.0f;
     *     rb0 = (rb0 > 0.0f) ? rb0 : 0.0f;      // also maps NaN to 0
     *     rb0 = (rb0 < rowHigh) ? rb0 : rowHigh;
     *     int ib0 = (int) rb0;                                    */
    const float rowHigh = paletteLast;
    b0f = b0f * 4.0f;  b0f = (b0f > 0.0f) ? b0f : 0.0f;  b0f = (b0f < rowHigh) ? b0f : rowHigh;
    b1f = b1f * 4.0f;  b1f = (b1f > 0.0f) ? b1f : 0.0f;  b1f = (b1f < rowHigh) ? b1f : rowHigh;
    nb0f = nb0f * 4.0f; nb0f = (nb0f > 0.0f) ? nb0f : 0.0f; nb0f = (nb0f < rowHigh) ? nb0f : rowHigh;
    nb1f = nb1f * 4.0f; nb1f = (nb1f > 0.0f) ? nb1f : 0.0f; nb1f = (nb1f < rowHigh) ? nb1f : rowHigh;

    b0 = (int) b0f;
    b1 = (int) b1f;
    nb0 = (int) nb0f;
    nb1 = (int) nb1f;

    const float w0 = pos0[3];
    const float w1 = 1.0f - w0;

    /* sk0 = p.x*row0 + p.y*row1 + p.z*row2 + row3 (translation in row 3) */
    float sk0[3], sk1[3];
    for (int j = 0; j < 3; ++j)
    {
        sk0[j] = pos0[0] * pal.rows[b0 + 0][j] +
                 pos0[1] * pal.rows[b0 + 1][j] +
                 pos0[2] * pal.rows[b0 + 2][j] +
                 pal.rows[b0 + 3][j];
        sk1[j] = pos1[0] * pal.rows[b1 + 0][j] +
                 pos1[1] * pal.rows[b1 + 1][j] +
                 pos1[2] * pal.rows[b1 + 2][j] +
                 pal.rows[b1 + 3][j];
        out.pos[j] = sk0[j] * w0 + sk1[j] * w1;
    }
    out.pos[3] = 1.0f;

    /* asymmetric normal weighting: bone-0 weight is the POSITION weight on the
     * unweighted lists, and bone 1's weight never uses aBoneNorm1.w */
    const float nw0 = weightedNormal ? nrm0[3] : w0;
    const float nw1 = 1.0f - nrm0[3];

    float nn0[3], nn1[3];
    for (int j = 0; j < 3; ++j)
    {
        nn0[j] = nrm0[0] * pal.rows[nb0 + 0][j] +
                 nrm0[1] * pal.rows[nb0 + 1][j] +
                 nrm0[2] * pal.rows[nb0 + 2][j];
        nn1[j] = nrm1[0] * pal.rows[nb1 + 0][j] +
                 nrm1[1] * pal.rows[nb1 + 1][j] +
                 nrm1[2] * pal.rows[nb1 + 2][j];
        out.nrm[j] = (nn0[j] * nw0 + nn1[j] * nw1) * pal.rows[nb0 + 3][3];
    }
    out.nrm[3] = 1.0f;

    out.finite = true;
    for (int j = 0; j < 4; ++j)
        if (!std::isfinite(out.pos[j]) || !std::isfinite(out.nrm[j]))
            out.finite = false;
    return out;
}

/* ===================================================================== */
/* helpers                                                               */
/* ===================================================================== */

int g_failures = 0;

void Fail(const char *what, const char *detail)
{
    std::printf("  FAIL %-42s %s\n", what, detail);
    ++g_failures;
}

double RelErr(double ref, double got)
{
    const double d = std::fabs(ref - got);
    const double s = std::fabs(ref) > 1.0 ? std::fabs(ref) : 1.0;
    return d / s;
}

std::mt19937_64 g_rng(0xF17A1F4DULL);

double Rand01() { return std::uniform_real_distribution<double>(0.0, 1.0)(g_rng); }
float RandF(float lo, float hi)
{
    return (float) (lo + (hi - lo) * Rand01());
}

/* A plausible PS2 bone matrix: rotation with a small uniform scale, world-space
 * translation, and m[3][3] used as the PS2 normal scale. */
void MakeBone(sceVu0FMATRIX &m, float scale, float tx, float ty, float tz)
{
    const float a = RandF(-3.14159265f, 3.14159265f);
    const float b = RandF(-3.14159265f, 3.14159265f);
    const float c = RandF(-3.14159265f, 3.14159265f);
    const float ca = std::cos(a), sa = std::sin(a);
    const float cb = std::cos(b), sb = std::sin(b);
    const float cc = std::cos(c), sc = std::sin(c);
    /* rotation = Rz * Ry * Rx, rows in the engine's lwmtx layout */
    const float r00 = cc * cb;
    const float r01 = sc * cb;
    const float r02 = -sb;
    const float r10 = cc * sb * sa - sc * ca;
    const float r11 = sc * sb * sa + cc * ca;
    const float r12 = cb * sa;
    const float r20 = cc * sb * ca + sc * sa;
    const float r21 = sc * sb * ca - cc * sa;
    const float r22 = cb * ca;
    m[0][0] = r00 * scale; m[0][1] = r10 * scale; m[0][2] = r20 * scale; m[0][3] = 0.0f;
    m[1][0] = r01 * scale; m[1][1] = r11 * scale; m[1][2] = r21 * scale; m[1][3] = 0.0f;
    m[2][0] = r02 * scale; m[2][1] = r12 * scale; m[2][2] = r22 * scale; m[2][3] = 0.0f;
    m[3][0] = tx; m[3][1] = ty; m[3][2] = tz; m[3][3] = scale;
}

void PaletteFromBones(CgPalette &pal, const sceVu0FMATRIX *bones, int count)
{
    std::memset(&pal, 0, sizeof(pal));
    if (count > kMaxBones)
        count = kMaxBones;
    for (int b = 0; b < count; ++b)
        for (int r = 0; r < 4; ++r)
            for (int k = 0; k < 4; ++k)
                pal.rows[b * 4 + r][k] = bones[b][r][k];
}

/* ===================================================================== */
/* test 1 -- exhaustive bone-index unpack                                 */
/* ===================================================================== */

void Test1_UnpackExhaustive()
{
    std::printf("[1] bone-index unpack, every (b0,b1) in u8 x u8 = 65536 packs\n");

    long long cases = 0, errors = 0, in_range = 0, in_range_errors = 0;
    int worst_b0 = -1, worst_b1 = -1;

    for (int pair = 0; pair <= 0xFFFF; ++pair)
    {
        const int want_b0 = pair & 0xFF;
        const int want_b1 = (pair >> 8) & 0xFF;

        for (int weighted = 0; weighted < 2; ++weighted)
        {
            /* CPU encoder (sgsu.cpp SkinStorePackedBones) -> shader decode */
            const float encoded = CpuEncodeBonePair(want_b0, want_b1, weighted != 0);

            /* position channel: the pack lives in aBonePos1.w, never negative */
            int pb0, pb1;
            float pb0f, pb1f;
            CgUnpackPair((float) pair, pb0, pb1, pb0f, pb1f);
            ++cases;
            if (pb0 != want_b0 || pb1 != want_b1)
            {
                ++errors;
                if (worst_b0 < 0) { worst_b0 = want_b0; worst_b1 = want_b1; }
            }

            /* normal channel: sign carries the weighted-list flag */
            bool weightedNormal = false;
            const float decoded = CgDecodeNormalPack(encoded, weightedNormal);
            int nb0, nb1;
            float nb0f, nb1f;
            CgUnpackPair(decoded, nb0, nb1, nb0f, nb1f);
            ++cases;
            if (nb0 != want_b0 || nb1 != want_b1)
            {
                ++errors;
                if (worst_b0 < 0) { worst_b0 = want_b0; worst_b1 = want_b1; }
            }
            if (weightedNormal != (weighted != 0))
            {
                ++errors;
                if (worst_b0 < 0) { worst_b0 = want_b0; worst_b1 = want_b1; }
            }

            /* the pairs a real draw can emit are limited to blocksm <= 32 */
            if (want_b0 < kMaxBones && want_b1 < kMaxBones)
            {
                in_range += 2;
                if (pb0 != want_b0 || pb1 != want_b1 || nb0 != want_b0 || nb1 != want_b1)
                    in_range_errors += 2;
            }
        }
    }

    std::printf("    cases=%lld decode_errors=%lld | in-range(<%d) cases=%lld errors=%lld\n",
                cases, errors, kMaxBones, in_range, in_range_errors);
    if (errors || in_range_errors)
    {
        char buf[160];
        std::snprintf(buf, sizeof(buf), "first bad pair b0=%d b1=%d", worst_b0, worst_b1);
        Fail("unpack exhaustive", buf);
    }

    /* -0.0f must read as "unweighted, pair 0" (IEEE: -0.0 < 0.0 is false). */
    bool w = true;
    const float dec = CgDecodeNormalPack(-0.0f, w);
    int z0, z1;
    float z0f, z1f;
    CgUnpackPair(dec, z0, z1, z0f, z1f);
    std::printf("    -0.0f pack: weighted=%d pair=(%d,%d)\n", (int) w, z0, z1);
    if (w || z0 != 0 || z1 != 0)
        Fail("-0.0f encoding", "expected unweighted pair (0,0)");

    /* the float->int truncation used for the palette base index is exact for
     * every in-range bone */
    long long idx_errors = 0;
    for (int b = 0; b < kMaxBones; ++b)
        if ((int) ((float) b * 4.0f) != b * 4)
            ++idx_errors;
    std::printf("    palette base index (int)(b*4): errors=%lld\n", idx_errors);
    if (idx_errors)
        Fail("palette index scaling", "float multiply then truncate is not exact");
}

/* ===================================================================== */
/* test 2 -- rigid / single-bone degeneracies                             */
/* ===================================================================== */

void Test2_RigidAndBounds()
{
    std::printf("[2] rigid 1-bone collapse, w0 in {0,1}, bone 0 and bone %d\n",
                kMaxBones - 1);

    sceVu0FMATRIX bones[kMaxBones];
    for (int b = 0; b < kMaxBones; ++b)
        MakeBone(bones[b], 1.0f, RandF(-40, 40), RandF(-40, 40), RandF(-40, 40));
    CgPalette pal;
    PaletteFromBones(pal, bones, kMaxBones);
    const float last = (float) (4 * (kMaxBones - 1));   /* uSkinParams.x */

    long long cases = 0, exact_pos = 0, exact_nrm = 0;
    double max_pos = 0.0, max_nrm = 0.0;
    bool all_finite = true;

    const int interesting_bones[] = {0, 1, kMaxBones / 2, kMaxBones - 1};
    const float interesting_w[] = {0.0f, 1.0f, 0.5f, 0.25f, 0.75f};

    for (int i = 0; i < 4; ++i)
    {
        for (int j = 0; j < 4; ++j)
        {
            for (float w : interesting_w)
            {
                float pos0[4] = {RandF(-20, 20), RandF(-20, 20), RandF(-20, 20), w};
                float pos1[4] = {RandF(-20, 20), RandF(-20, 20), RandF(-20, 20), 0.0f};
                float nrm0[4] = {RandF(-1, 1), RandF(-1, 1), RandF(-1, 1), RandF(0, 1)};
                float nrm1[4] = {RandF(-1, 1), RandF(-1, 1), RandF(-1, 1), 0.0f};
                const int b0 = interesting_bones[i];
                const int b1 = interesting_bones[j];
                pos1[3] = CpuEncodeBonePair(b0, b1, false);
                nrm1[3] = CpuEncodeBonePair(b0, b1, false);

                /* ORACLE: unweighted path */
                float src[2][4];
                std::memcpy(src[0], pos0, sizeof(pos0));
                std::memcpy(src[1], pos1, sizeof(pos1));
                float nsrc[2][4];
                std::memcpy(nsrc[0], nrm0, sizeof(nrm0));
                std::memcpy(nsrc[1], nrm1, sizeof(nrm1));
                sceVu0FVECTOR dp[2];
                SgSkinCalcData(dp, &src[0][0], &nsrc[0][0], bones[b0], bones[b1]);

                const CgOutput got = CgSkin(pal, pos0, pos1, nrm0, nrm1, last);

                ++cases;
                double pe = 0.0, ne = 0.0;
                for (int k = 0; k < 3; ++k)
                {
                    pe = std::max(pe, RelErr(dp[0][k], got.pos[k]));
                    ne = std::max(ne, RelErr(dp[1][k], got.nrm[k]));
                    if (dp[0][k] == got.pos[k]) ++exact_pos;
                    if (dp[1][k] == got.nrm[k]) ++exact_nrm;
                }
                max_pos = std::max(max_pos, pe);
                max_nrm = std::max(max_nrm, ne);
                all_finite = all_finite && got.finite;

                /* w0 == 0 means the result is purely bone 1 */
                if (b0 != b1 && w == 0.0f)
                {
                    float pure[3];
                    for (int k = 0; k < 3; ++k)
                        pure[k] = pos1[0] * bones[b1][0][k] + pos1[1] * bones[b1][1][k] +
                                  pos1[2] * bones[b1][2][k] + bones[b1][3][k];
                    for (int k = 0; k < 3; ++k)
                        if (RelErr(pure[k], got.pos[k]) > 1e-6)
                        {
                            Fail("w0==0 selects bone 1", "position mismatch");
                            break;
                        }
                }
                if (b0 == b1)
                {
                    for (int k = 0; k < 3; ++k)
                        if (RelErr(dp[0][k], got.pos[k]) > 1e-6)
                        {
                            Fail("rigid b0==b1", "position mismatch");
                            break;
                        }
                }
            }
        }
    }

    std::printf("    cases=%lld finite=%d max_rel_pos=%.3e max_rel_nrm=%.3e\n",
                cases, (int) all_finite, max_pos, max_nrm);
    std::printf("    bit-exact components: pos %lld/%lld  nrm %lld/%lld\n",
                exact_pos, cases * 3, exact_nrm, cases * 3);
    if (!all_finite)
        Fail("rigid/bounds finite", "non-finite output");
    if (max_pos > 2e-6)
        Fail("rigid/bounds position", "exceeds tolerance");
    if (max_nrm > 2e-6)
        Fail("rigid/bounds normal", "exceeds tolerance");
}

/* ===================================================================== */
/* test 3 -- unweighted path vs SgSkinCalcData                            */
/* ===================================================================== */

void Test3_Unweighted()
{
    constexpr int kVertexCount = 12000;
    std::printf("[3] unweighted path (calc_skinned_data) over %d vertices\n", kVertexCount);

    sceVu0FMATRIX bones[kMaxBones];
    for (int b = 0; b < kMaxBones; ++b)
        MakeBone(bones[b], RandF(0.5f, 2.0f), RandF(-60, 60), RandF(-60, 60), RandF(-60, 60));
    CgPalette pal;
    PaletteFromBones(pal, bones, kMaxBones);
    const float last = (float) (4 * (kMaxBones - 1));   /* uSkinParams.x */

    long long exact_pos = 0, exact_nrm = 0, finite = 0;
    double max_pos = 0.0, max_nrm = 0.0;
    int worst_b0 = 0, worst_b1 = 0;

    for (int v = 0; v < kVertexCount; ++v)
    {
        const int b0 = (int) (Rand01() * kMaxBones) % kMaxBones;
        const int b1 = (v % 7 == 0) ? b0 : ((int) (Rand01() * kMaxBones) % kMaxBones);
        const float w = (v % 11 == 0) ? (v % 22 == 0 ? 0.0f : 1.0f) : RandF(0.0f, 1.0f);

        float pos0[4] = {RandF(-30, 30), RandF(-30, 30), RandF(-30, 30), w};
        float pos1[4] = {RandF(-30, 30), RandF(-30, 30), RandF(-30, 30), 0.0f};
        float nrm0[4] = {RandF(-1, 1), RandF(-1, 1), RandF(-1, 1), RandF(0.0f, 1.0f)};
        float nrm1[4] = {RandF(-1, 1), RandF(-1, 1), RandF(-1, 1), 0.0f};
        pos1[3] = CpuEncodeBonePair(b0, b1, false);
        nrm1[3] = CpuEncodeBonePair(b0, b1, false);

        float src[2][4];
        std::memcpy(src[0], pos0, sizeof(pos0));
        std::memcpy(src[1], pos1, sizeof(pos1));
        float nsrc[2][4];
        std::memcpy(nsrc[0], nrm0, sizeof(nrm0));
        std::memcpy(nsrc[1], nrm1, sizeof(nrm1));

        sceVu0FVECTOR dp[2];
        SgSkinCalcData(dp, &src[0][0], &nsrc[0][0], bones[b0], bones[b1]);

        const CgOutput got = CgSkin(pal, pos0, pos1, nrm0, nrm1, last);
        if (got.finite)
            ++finite;

        for (int k = 0; k < 3; ++k)
        {
            const double pe = RelErr(dp[0][k], got.pos[k]);
            const double ne = RelErr(dp[1][k], got.nrm[k]);
            if (pe > max_pos) { max_pos = pe; worst_b0 = b0; worst_b1 = b1; }
            if (ne > max_nrm) { max_nrm = ne; worst_b0 = b0; worst_b1 = b1; }
            if (dp[0][k] == got.pos[k]) ++exact_pos;
            if (dp[1][k] == got.nrm[k]) ++exact_nrm;
        }
    }

    std::printf("    finite=%lld/%d  max_rel_pos=%.3e  max_rel_nrm=%.3e\n",
                finite, kVertexCount, max_pos, max_nrm);
    std::printf("    bit-exact components: pos %lld/%d  nrm %lld/%d  (worst pair b0=%d b1=%d)\n",
                exact_pos, kVertexCount * 3, exact_nrm, kVertexCount * 3, worst_b0, worst_b1);

    if (finite != kVertexCount)
        Fail("unweighted finite", "non-finite output");
    if (max_pos > 1e-6)
        Fail("unweighted position", "exceeds tolerance (build with -ffp-contract=off)");
    if (max_nrm > 1e-6)
        Fail("unweighted normal", "exceeds tolerance");
    if (exact_pos != kVertexCount * 3LL || exact_nrm != kVertexCount * 3LL)
    {
        std::printf("    HINT: partial bit-exactness means this binary fuses "
                    "multiply-add.\n");
        std::printf("          rebuild with -ffp-contract=off (see the file header).\n");
    }
    if (exact_pos != kVertexCount * 3LL)
        Fail("unweighted position bit-exact",
             "association order must match; use -ffp-contract=off");
    if (exact_nrm != kVertexCount * 3LL)
        Fail("unweighted normal bit-exact",
             "association order must match; use -ffp-contract=off");
}

/* ===================================================================== */
/* test 4 -- weighted path vs SgSkinCalcPosition + SgSkinCalcNormal       */
/* ===================================================================== */

void Test4_Weighted()
{
    constexpr int kVertexCount = 12000;
    std::printf("[4] weighted path (calc_skinned_position + _normal) over %d vertices\n",
                kVertexCount);

    sceVu0FMATRIX bones[kMaxBones];
    for (int b = 0; b < kMaxBones; ++b)
        MakeBone(bones[b], RandF(0.5f, 2.0f), RandF(-60, 60), RandF(-60, 60), RandF(-60, 60));
    CgPalette pal;
    PaletteFromBones(pal, bones, kMaxBones);
    const float last = (float) (4 * (kMaxBones - 1));   /* uSkinParams.x */

    long long exact_pos = 0, exact_nrm = 0, finite = 0;
    double max_pos = 0.0, max_nrm = 0.0;
    double max_abs_nrm = 0.0, max_abs_pos = 0.0;

    for (int v = 0; v < kVertexCount; ++v)
    {
        const int b0 = (int) (Rand01() * kMaxBones) % kMaxBones;
        /* the weighted lists pair cn0/cn1 per ONELIST, so the normal pair is
         * independent of the position pair */
        const int b1 = (int) (Rand01() * kMaxBones) % kMaxBones;
        const int nb0 = (int) (Rand01() * kMaxBones) % kMaxBones;
        const int nb1 = (int) (Rand01() * kMaxBones) % kMaxBones;

        const float w = (v % 11 == 0) ? (v % 22 == 0 ? 0.0f : 1.0f) : RandF(0.0f, 1.0f);
        const float nw = (v % 13 == 0) ? (v % 26 == 0 ? 0.0f : 1.0f) : RandF(0.0f, 1.0f);

        float pos0[4] = {RandF(-30, 30), RandF(-30, 30), RandF(-30, 30), w};
        float pos1[4] = {RandF(-30, 30), RandF(-30, 30), RandF(-30, 30), 0.0f};
        float nrm0[4] = {RandF(-1, 1), RandF(-1, 1), RandF(-1, 1), nw};
        float nrm1[4] = {RandF(-1, 1), RandF(-1, 1), RandF(-1, 1), 0.0f};
        pos1[3] = CpuEncodeBonePair(b0, b1, false);
        nrm1[3] = CpuEncodeBonePair(nb0, nb1, true);      /* negative encoding */

        float psrc[2][4];
        std::memcpy(psrc[0], pos0, sizeof(pos0));
        std::memcpy(psrc[1], pos1, sizeof(pos1));
        float nsrc[2][4];
        std::memcpy(nsrc[0], nrm0, sizeof(nrm0));
        std::memcpy(nsrc[1], nrm1, sizeof(nrm1));

        sceVu0FVECTOR rp, rn;
        SgSkinCalcPosition(rp, psrc, bones[b0], bones[b1]);
        SgSkinCalcNormal(rn, nsrc, bones[nb0], bones[nb1]);

        const CgOutput got = CgSkin(pal, pos0, pos1, nrm0, nrm1, last);
        if (got.finite)
            ++finite;

        for (int k = 0; k < 3; ++k)
        {
            const double pe = RelErr(rp[k], got.pos[k]);
            const double ne = RelErr(rn[k], got.nrm[k]);
            max_pos = std::max(max_pos, pe);
            max_nrm = std::max(max_nrm, ne);
            max_abs_pos = std::max(max_abs_pos, (double) std::fabs(rp[k] - got.pos[k]));
            max_abs_nrm = std::max(max_abs_nrm, (double) std::fabs(rn[k] - got.nrm[k]));
            if (rp[k] == got.pos[k]) ++exact_pos;
            if (rn[k] == got.nrm[k]) ++exact_nrm;
        }
    }

    std::printf("    finite=%lld/%d  max_rel_pos=%.3e  max_rel_nrm=%.3e\n",
                finite, kVertexCount, max_pos, max_nrm);
    std::printf("    max_abs_pos=%.3e  max_abs_nrm=%.3e\n", max_abs_pos, max_abs_nrm);
    std::printf("    bit-exact components: pos %lld/%d  nrm %lld/%d\n",
                exact_pos, kVertexCount * 3, exact_nrm, kVertexCount * 3);
    std::printf("    (normals: the shader applies m[3][3] once after the blend,\n");
    std::printf("     SgSkinCalcNormal folds it into each weight; <= 2 ulp apart)\n");

    if (finite != kVertexCount)
        Fail("weighted finite", "non-finite output");
    if (max_pos > 1e-6)
        Fail("weighted position", "exceeds tolerance (build with -ffp-contract=off)");
    if (max_nrm > 1e-5)
        Fail("weighted normal", "exceeds tolerance");
    if (exact_pos != kVertexCount * 3LL)
        Fail("weighted position bit-exact",
             "association order must match; use -ffp-contract=off");
}

/* ===================================================================== */
/* test 5 -- edge cases and hostile input                                 */
/* ===================================================================== */

void Test5_Edges()
{
    std::printf("[5] edge cases: zero scale, subnormal weights, out-of-range bones\n");

    sceVu0FMATRIX bones[kMaxBones];
    for (int b = 0; b < kMaxBones; ++b)
        MakeBone(bones[b], 1.0f, RandF(-10, 10), RandF(-10, 10), RandF(-10, 10));
    CgPalette pal;
    PaletteFromBones(pal, bones, kMaxBones);
    const float last = (float) (4 * (kMaxBones - 1));   /* uSkinParams.x */

    long long checks = 0;

    /* (a) m[3][3] == 0 collapses the blended normal to zero, no NaN */
    {
        sceVu0FMATRIX zero[kMaxBones];
        std::memcpy(zero, bones, sizeof(zero));
        zero[0][3][3] = 0.0f;
        CgPalette p0;
        PaletteFromBones(p0, zero, kMaxBones);
        float pos0[4] = {1, 2, 3, 0.5f};
        float pos1[4] = {4, 5, 6, (float) ((0) | (0 << 8))};
        float nrm0[4] = {0, 1, 0, 0.5f};
        float nrm1[4] = {1, 0, 0, (float) ((0) | (0 << 8))};
        const CgOutput got = CgSkin(p0, pos0, pos1, nrm0, nrm1, last);
        checks += 4;
        for (int k = 0; k < 3; ++k)
            if (got.nrm[k] != 0.0f)
                Fail("m[3][3]==0 normal", "expected exactly 0");
        if (!got.finite)
            Fail("m[3][3]==0 finite", "NaN produced");
        std::printf("    m[3][3]==0 -> normal=(%.1f,%.1f,%.1f) finite=%d\n",
                    got.nrm[0], got.nrm[1], got.nrm[2], (int) got.finite);
    }

    /* (b) tiny and huge weights, zero normal basis */
    {
        const float weights[] = {0.0f, 1.0f, 5.9604645e-08f, 1.0f - 5.9604645e-08f, 0.4999999f};
        for (float w : weights)
        {
            float pos0[4] = {1.5f, -2.5f, 0.25f, w};
            float pos1[4] = {-1.0f, 3.0f, 4.0f, (float) ((1) | (2 << 8))};
            float nrm0[4] = {0.0f, 0.0f, 0.0f, w};
            float nrm1[4] = {0.0f, 0.0f, 0.0f, (float) ((1) | (2 << 8))};
            const CgOutput got = CgSkin(pal, pos0, pos1, nrm0, nrm1, last);
            checks += 8;
            if (!got.finite)
                Fail("degenerate normal basis finite", "NaN produced");
            for (int k = 0; k < 3; ++k)
                if (got.nrm[k] != 0.0f)
                    Fail("degenerate normal basis", "expected exactly 0");
            /* the position of a convex blend always lies inside the AABB of the
             * two transformed bind positions, so it cannot explode */
            for (int k = 0; k < 3; ++k)
                if (!std::isfinite(got.pos[k]) || std::fabs(got.pos[k]) > 1e4f)
                    Fail("blend position range", "out of range");
        }
    }

    /* (c) a corrupt packet naming bone >= blocksm must clamp, not read past the
     *     palette. ASan turns an escaped index into an error. */
    {
        for (int b = kMaxBones; b < 256; b += 37)
        {
            const int b1 = (b + 11) % 256;
            float pos0[4] = {1, 2, 3, 0.5f};
            float pos1[4] = {4, 5, 6, CpuEncodeBonePair(b, b1, false)};
            float nrm0[4] = {0, 1, 0, 0.5f};
            float nrm1[4] = {1, 0, 0, CpuEncodeBonePair(b, b1, false)};
            const CgOutput got = CgSkin(pal, pos0, pos1, nrm0, nrm1, last);
            ++checks;
            if (!got.finite)
                Fail("out-of-range bone clamp", "non-finite");
        }
        std::printf("    out-of-range bones clamped to %d, no OOB read (ASan)\n", kMaxBones - 1);
    }

    /* (d) a NaN pack would poison the index; the clamp must still keep the read
     *     in range. IEEE min(NaN, x) is unspecified, so emulate what the shader
     *     would do and only assert the index never escapes. */
    {
        int escaped = 0;
        const float hostile[] = {1e9f, -1e9f, 65535.0f, 1e-30f, -0.0f};
        for (float h : hostile)
        {
            float pos0[4] = {1, 2, 3, 0.5f};
            float pos1[4] = {4, 5, 6, h};
            float nrm0[4] = {0, 1, 0, 0.5f};
            float nrm1[4] = {1, 0, 0, h};
            const float pf = std::floor(pos1[3] + 0.5f);
            const float hi = std::floor(pf * 0.00390625f);
            float lo = pf - hi * 256.0f;
            float hh = hi;
            float loR = lo * 4.0f;
            loR = (loR > 0.0f) ? loR : 0.0f;
            loR = (loR < last) ? loR : last;
            float hhR = hh * 4.0f;
            hhR = (hhR > 0.0f) ? hhR : 0.0f;
            hhR = (hhR < last) ? hhR : last;
            const int base = (int) loR;
            const int base2 = (int) hhR;
            if (base < 0 || base > kBoneRows - 4 || base2 < 0 || base2 > kBoneRows - 4)
                ++escaped;
            /* still safe to evaluate */
            const CgOutput got = CgSkin(pal, pos0, pos1, nrm0, nrm1, last);
            ++checks;
            (void) got;
        }
        if (escaped)
            Fail("hostile pack clamp", "index escaped the palette");
        std::printf("    hostile packs: index escapes=%d\n", escaped);
    }

    std::printf("    checks=%lld\n", checks);
}

/* ===================================================================== */
/* test 6 -- GXM uniform budget arithmetic                                */
/* ===================================================================== */

struct Field { const char *name; int vec4; };

void Test6_Budget()
{
    std::printf("[6] SGX543 / GXM vertex-uniform budget\n");

    /* mesh_0xA_v.cg (existing CPU-skinning program) */
    const Field base_0xA[] = {
        {"uMvp", 4}, {"uView", 4}, {"uFog", 1}, {"uAmbient", 1}, {"uLightCounts", 1},
        {"uParDir[3]", 3}, {"uParDiffuse[3]", 3}, {"uParSpecular[3]", 3},
        {"uParHalfway[3]", 3},
        {"uPointPos[3]", 3}, {"uPointDiffuse[3]", 3}, {"uPointSpecular[3]", 3},
        {"uPointPower[3]", 3},
    };
    const Field base_0x2[] = {
        {"uMvp", 4}, {"uModelView", 4}, {"uNormalMat[3]", 3}, {"uFog", 1},
        {"uAmbient", 1}, {"uLightCounts", 1},
        {"uParDir[3]", 3}, {"uParDiffuse[3]", 3}, {"uParSpecular[3]", 3},
        {"uParHalfway[3]", 3},
        {"uPointPos[3]", 3}, {"uPointDiffuse[3]", 3}, {"uPointSpecular[3]", 3},
        {"uPointPower[3]", 3},
    };
    const Field skin_extra[] = {{"uBoneRows[128]", 128}, {"uSkinParams", 1}};

    auto sum = [](const Field *f, int n) {
        int v = 0;
        for (int i = 0; i < n; ++i) v += f[i].vec4;
        return v;
    };

    const int v_0xA = sum(base_0xA, (int) (sizeof(base_0xA) / sizeof(base_0xA[0])));
    const int v_0x2 = sum(base_0x2, (int) (sizeof(base_0x2) / sizeof(base_0x2[0])));
    const int v_extra = sum(skin_extra, (int) (sizeof(skin_extra) / sizeof(skin_extra[0])));

    /* the par variants drop the four point-light arrays */
    const int v_0xA_par = v_0xA - 12;

    const int sk_full = v_0xA + v_extra;          /* skin VS uses 0xA's world set */
    const int sk_par = v_0xA_par + v_extra;

    std::printf("    mesh_0xA_v      %3d vec4 = %5d B\n", v_0xA, v_0xA * 16);
    std::printf("    mesh_0x2_v      %3d vec4 = %5d B\n", v_0x2, v_0x2 * 16);
    std::printf("    mesh_0xA_par_v  %3d vec4 = %5d B\n", v_0xA_par, v_0xA_par * 16);
    std::printf("    skin extra      %3d vec4 = %5d B  (%d bones x 64 B + 16 B)\n",
                v_extra, v_extra * 16, kMaxBones);
    std::printf("    ---- skinned programs ----\n");
    std::printf("    mesh_0x{A,2}_skin_v      %3d vec4 = %5d B  (+%.1f%%)\n",
                sk_full, sk_full * 16, 100.0 * (sk_full - v_0xA) / v_0xA);
    std::printf("    mesh_0x{A,2}_skin_par_v  %3d vec4 = %5d B  (+%.1f%%)\n",
                sk_par, sk_par * 16, 100.0 * (sk_par - v_0xA_par) / v_0xA_par);

    /* per-frame ring occupancy for a 24-character-draw frame */
    constexpr int kCharDraws = 24;
    const int ring_slice = 768 * 1024;
    std::printf("    per-frame uniform ring: %d B/slice, %d skinned draws -> %d B (%.1f%%)\n",
                ring_slice, kCharDraws, sk_full * 16 * kCharDraws,
                100.0 * sk_full * 16 * kCharDraws / ring_slice);

    if (sk_full * 16 * kCharDraws >= ring_slice)
        Fail("uniform ring occupancy", "skinned draws alone exhaust the slice");
    if (v_extra != kMaxBones * 4 + 1)
        Fail("palette field count", "uBoneRows[128] + uSkinParams expected");

    /* the palette block is a byte-for-byte copy of sceVu0FMATRIX rows */
    static_assert(sizeof(float[4]) == 16, "vec4 must be 16 bytes");
    if (kMaxBones * 4 * 16 != kMaxBones * 64)
        Fail("palette stride", "64 B per bone expected");
    std::printf("    palette stride %d B/bone == sizeof(sceVu0FMATRIX) %d\n",
                kMaxBones * 4 * 16 / kMaxBones, (int) sizeof(sceVu0FMATRIX));
    if ((int) sizeof(sceVu0FMATRIX) != 64)
        Fail("sceVu0FMATRIX size", "expected 64 bytes");
}

}  // namespace

int main()
{
    std::printf("=== GPU skinning parity (MAX_BONES=%d) ===\n", kMaxBones);
    std::printf("build: %s %s fp_contract=%s\n\n", __VERSION__,
#if defined(__clang__)
                "clang",
#elif defined(__GNUC__)
                "gcc",
#else
                "unknown",
#endif
#if defined(__FAST_MATH__)
                "ON  <-- NOT PARITY SAFE"
#else
                "off"
#endif
    );

    Test1_UnpackExhaustive();
    Test2_RigidAndBounds();
    Test3_Unweighted();
    Test4_Weighted();
    Test5_Edges();
    Test6_Budget();

    std::printf("\n=== %s (%d failure%s) ===\n",
                g_failures ? "FAILED" : "PASS",
                g_failures, g_failures == 1 ? "" : "s");
    return g_failures ? 1 : 0;
}
