/* test_cpu_hotpaths.cpp
 *
 * Standalone C++17 host unit test for the CPU/GXM-submission hotpath
 * optimizations delivered in glm-cpu-hotpaths (port.patch + engine.patch).
 *
 * Build and run (the flag set this repo's own host fixtures use, so the host
 * reproduces the Vita's non-fused multiply/add rounding):
 *
 *   clang++ -std=c++17 -O2 -ffp-contract=off -fsanitize=address,undefined
 *       test_cpu_hotpaths.cpp -o test_cpu_hotpaths && ./test_cpu_hotpaths
 *
 * Covered optimizations
 * --------------------
 *  A1 (engine.patch, sgcam.cpp): ClipBoxValueNeon — the NEON clip_value box
 *     test used by CheckBoundingBox / CheckModelBoundingBox during the mirror
 *     reflection, replacing the scalar 8-corner BoundClipQ loop.
 *  A2 (engine.patch, sgcam.cpp): the pass-constant (m0 x m1) product cache in
 *     asm_1__CheckBoundingBox.
 *  A3 (port.patch): DrawClearQuad resolves uClearZ/uClearColor once at shader
 *     load instead of sceGxmProgramFindParameterByName per clear.
 *  A4 (port.patch): MikuPan_GPUSetVec2 first/second-character dispatch.
 *
 * Equivalence method
 * -----------------
 * The Vita CPU is a Cortex-A9: its NEON VMLA.F32 and the VFP mul/add the
 * scalar path uses both round multiply and add separately (that core has no
 * fused operations). The test therefore compiles with -ffp-contract=off and,
 * on NEON hosts, runs the real NEON loads, stores and plane tests while
 * computing the transform with vmulq_lane + vaddq — the exact rounding
 * vmlaq_lane has on the A9. On other hosts the identical operation order is
 * emulated in scalar code. Both sides then execute identical operation
 * sequences over identical inputs, and the test asserts identical cull
 * decisions and identical output bytes, including NaN, infinities, signed
 * zeros, denormals and w = 0 inputs, with one documented allowance: when
 * both sides produce NaN, the payload may differ (see vec_bytes_equal).
 * NaN payloads are a compiler operand-order artifact, and every engine
 * consumer of the compared scratch vectors compares them (false for NaN) or
 * rewrites them first, so a payload difference cannot change any decision.
 */

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>

#if defined(__ARM_NEON) || defined(__ARM_NEON__)
#include <arm_neon.h>
#define TEST_HAS_NEON 1
#endif

namespace {

/* ------------------------------------------------------------------ */
/* Deterministic random + adversarial value pools                      */
/* ------------------------------------------------------------------ */

uint64_t g_rng_state = 0x9E3779B97F4A7C15ull;
uint64_t xorshift64()
{
    uint64_t x = g_rng_state;
    x ^= x << 13;
    x ^= x >> 7;
    x ^= x << 17;
    g_rng_state = x;
    return x;
}

uint32_t rand_bits() { return (uint32_t)(xorshift64() >> 32); }

/* A pool of adversarial bit patterns every test draws from. */
const uint32_t kSpecialBits[] = {
    0x00000000u, /* +0 */
    0x80000000u, /* -0 */
    0x3F800000u, /* 1.0f */
    0xBF800000u, /* -1.0f */
    0x00000001u, /* smallest denormal */
    0x007FFFFFu, /* largest denormal */
    0x00800000u, /* smallest normal */
    0x7F7FFFFFu, /* FLT_MAX */
    0x7F800000u, /* +inf */
    0xFF800000u, /* -inf */
    0x7FC00000u, /* quiet NaN */
    0xFFC00000u, /* -quiet NaN */
    0x7F800001u, /* signaling NaN payload */
    0x40490FDBu, /* pi */
    0x3A83126Fu, /* ~1e-3 */
    0x4C000000u, /* 2^24 */
    0x4E6E6B28u, /* ~1e9 */
    0x33800000u, /* 2^-24 */
};

float special_or_random()
{
    if ((rand_bits() & 7) == 0)
    {
        const uint32_t b =
            kSpecialBits[rand_bits() % (sizeof(kSpecialBits) / sizeof(kSpecialBits[0]))];
        float f;
        memcpy(&f, &b, 4);
        return f;
    }
    uint32_t b = rand_bits();
    float f;
    memcpy(&f, &b, 4);
    return f;
}

/* Camera-like magnitude: full 32-bit patterns scaled into a sane range. */
float camera_like_float()
{
    if ((rand_bits() & 63) == 0)
        return special_or_random();
    const int32_t bits = (int32_t)rand_bits();
    return (float)bits * (1.0f / 65536.0f);
}

/* ------------------------------------------------------------------ */
/* Small helpers                                                       */
/* ------------------------------------------------------------------ */

int g_checks = 0;
int g_failures = 0;
int g_nan_payload_only_diffs = 0;

void expect(bool cond, const char *what, int case_index)
{
    ++g_checks;
    if (!cond)
    {
        ++g_failures;
        std::printf("FAIL case %d: %s\n", case_index, what);
    }
}

/* Byte comparison with one allowance: when both values are NaN, the
 * payload may differ. FMUL/FADD propagate the first NaN operand's
 * payload, and the operand order is a compiler choice — v0[0] * r and
 * r * v0[0] are the same IR instruction, so even two builds of the
 * same expression can swap which payload survives. On the Vita the
 * patched and original paths run the same NEON op sequence for the
 * transform (VMLA on the A9 rounds as mul-then-add), and the div
 * multiply can still commute its operands. Every engine consumer of
 * ed[] and div[] is a comparison (false for any NaN) or a rewrite, so
 * payload-only differences cannot reach a decision; when exactly one
 * side is NaN this still fails, as it must. */
bool vec_bytes_equal(const float *a, const float *b, int n)
{
    for (int i = 0; i < n; ++i)
    {
        uint32_t ba, bb;
        memcpy(&ba, &a[i], 4);
        memcpy(&bb, &b[i], 4);
        if (ba != bb && !(std::isnan(a[i]) && std::isnan(b[i])))
            return false;
        if (ba != bb)
            ++g_nan_payload_only_diffs;
    }
    return true;
}

/* ------------------------------------------------------------------ */
/* Types mirroring the engine                                          */
/* ------------------------------------------------------------------ */

typedef float V4[4];    /* sceVu0FVECTOR */
typedef float M4[4][4]; /* sceVu0FMATRIX */

M4 g_work0_ref, g_work1_ref; /* the work_matrix_0/1 rows the clip code uses */

enum
{
    CLIP_X_POS = 1 << 0,
    CLIP_X_NEG = 1 << 1,
    CLIP_Y_POS = 1 << 2,
    CLIP_Y_NEG = 1 << 3,
    CLIP_Z_POS = 1 << 4,
    CLIP_Z_NEG = 1 << 5,
};

/* ------------------------------------------------------------------ */
/* BEFORE: the exact scalar code of BoundClipQ (sgcam.cpp), with       */
/* glm_mat4_mulv's portable operation order (cglm mat4.h: res[j] =      */
/* m[0][j]*v[0] + m[1][j]*v[1] + m[2][j]*v[2] + m[3][j]*v[3],          */
/* left to right; -ffp-contract=off keeps it unfused exactly as the     */
/* Cortex-A9 VFP rounds it).                                           */
/* ------------------------------------------------------------------ */

void scalar_mat4_mulv(const M4 m, const V4 v, V4 dest)
{
    V4 res;
    res[0] = m[0][0] * v[0] + m[1][0] * v[1] + m[2][0] * v[2] + m[3][0] * v[3];
    res[1] = m[0][1] * v[0] + m[1][1] * v[1] + m[2][1] * v[2] + m[3][1] * v[3];
    res[2] = m[0][2] * v[0] + m[1][2] * v[1] + m[2][2] * v[2] + m[3][2] * v[3];
    res[3] = m[0][3] * v[0] + m[1][3] * v[1] + m[2][3] * v[2] + m[3][3] * v[3];
    memcpy(dest, res, sizeof(res));
}

int scalar_bound_clip_q(V4 ed, V4 v0, const V4 v1)
{
    int ret = 0;
    scalar_mat4_mulv(g_work0_ref, v1, v0);
    scalar_mat4_mulv(g_work1_ref, v1, ed);

    if (v0[0] > +fabsf(v0[3]))
        ret |= CLIP_X_POS;
    if (v0[0] < -fabsf(v0[3]))
        ret |= CLIP_X_NEG;
    if (v0[1] > +fabsf(v0[3]))
        ret |= CLIP_Y_POS;
    if (v0[1] < -fabsf(v0[3]))
        ret |= CLIP_Y_NEG;
    if (v0[2] > +fabsf(v0[3]))
        ret |= CLIP_Z_POS;
    if (v0[2] < -fabsf(v0[3]))
        ret |= CLIP_Z_NEG;

    v0[0] = v0[0] * (1.0f / v0[3]);
    v0[1] = v0[1] * (1.0f / v0[3]);
    v0[2] = v0[2] * (1.0f / v0[3]);

    return ret;
}

/* The scalar clip_value loop exactly as CheckBoundingBox/CheckModelBoundingBox
 * run it today (BEFORE). Returns the clip1 != 0 decision. */
bool scalar_clip_value_loop(V4 ed[8], V4 div[8], const V4 corners[8])
{
    int clip1 = 0x3f;
    for (int i = 0; i < 8; i++)
        clip1 &= scalar_bound_clip_q(ed[i], div[i], corners[i]);
    return clip1 != 0;
}

/* The min/max window flags loop that follows in both call sites. */
bool window_reject(const V4 div[8], const float clip_value[4])
{
    int xmax_flg = 1, xmin_flg = 1, ymin_flg = 1, ymax_flg = 1;
    for (int i = 0; i < 8; i++)
    {
        if (clip_value[0] < div[i][0])
            xmin_flg = 0;
        if (div[i][0] < clip_value[1])
            xmax_flg = 0;
        if (clip_value[2] < div[i][1])
            ymin_flg = 0;
        if (div[i][1] < clip_value[3])
            ymax_flg = 0;
    }
    return (xmin_flg | xmax_flg | ymin_flg | ymax_flg) != 0;
}

/* ------------------------------------------------------------------ */
/* AFTER: ClipBoxValueNeon's operation sequence. On NEON hosts this     */
/* runs the real intrinsics for the loads, plane test and stores;      */
/* vmlaq_lane on Cortex-A9 rounds as vmulq_lane + vaddq, which is what  */
/* is used here so fused-FMA hosts (aarch64) reproduce the A9 rounding. */
/* Elsewhere the identical sequence is emulated in scalar code.         */
/* ------------------------------------------------------------------ */

#if TEST_HAS_NEON
float32x4_t transform_a9(const float32x4x4_t &m, float32x4_t v)
{
    const float32x2_t xy = vget_low_f32(v);
    const float32x2_t zw = vget_high_f32(v);
    float32x4_t result = vmulq_lane_f32(m.val[0], xy, 0);
    result = vaddq_f32(result, vmulq_lane_f32(m.val[1], xy, 1));
    result = vaddq_f32(result, vmulq_lane_f32(m.val[2], zw, 0));
    return vaddq_f32(result, vmulq_lane_f32(m.val[3], zw, 1));
}
#endif

/* Scalar emulation of the identical op order, m in flat memory order:
 * out[j] = m[0*4+j]*x + m[1*4+j]*y + m[2*4+j]*z + m[3*4+j]*w, each
 * multiply and add rounded separately. */
void transform_a9_scalar(const float m[16], const V4 v, V4 out)
{
    out[0] = m[0] * v[0];
    out[0] = out[0] + m[4] * v[1];
    out[0] = out[0] + m[8] * v[2];
    out[0] = out[0] + m[12] * v[3];

    out[1] = m[1] * v[0];
    out[1] = out[1] + m[5] * v[1];
    out[1] = out[1] + m[9] * v[2];
    out[1] = out[1] + m[13] * v[3];

    out[2] = m[2] * v[0];
    out[2] = out[2] + m[6] * v[1];
    out[2] = out[2] + m[10] * v[2];
    out[2] = out[2] + m[14] * v[3];

    out[3] = m[3] * v[0];
    out[3] = out[3] + m[7] * v[1];
    out[3] = out[3] + m[11] * v[2];
    out[3] = out[3] + m[15] * v[3];
}

/* Returns the "every corner failed the same plane" decision and fills
 * ed[8] (edge-space corners) and div[8] (x*(1/w), y*(1/w), z*(1/w), w). */
bool model_clip_box_value(V4 ed[8], const V4 corners[8], V4 div[8])
{
#if TEST_HAS_NEON
    const float32x4x4_t model = vld1q_f32_x4(g_work0_ref[0]);
    const float32x4x4_t edge = vld1q_f32_x4(g_work1_ref[0]);
    uint32x4_t all_pos = vdupq_n_u32(~0u);
    uint32x4_t all_neg = vdupq_n_u32(~0u);
    for (int i = 0; i < 8; ++i)
    {
        const float32x4_t v = vld1q_f32(corners[i]);
        const float32x4_t p = transform_a9(model, v);
        vst1q_f32(ed[i], transform_a9(edge, v));
        const float32x4_t w = vdupq_lane_f32(vget_high_f32(p), 1);
        const uint32x4_t failed = vcagtq_f32(p, w);
        const uint32x4_t bits = vreinterpretq_u32_f32(p);
        all_pos = vandq_u32(all_pos, vbicq_u32(failed, bits));
        all_neg = vandq_u32(all_neg, vandq_u32(failed, bits));
        const float px = vgetq_lane_f32(p, 0);
        const float py = vgetq_lane_f32(p, 1);
        const float pz = vgetq_lane_f32(p, 2);
        const float pw = vgetq_lane_f32(p, 3);
        const float r = 1.0f / pw;
        div[i][0] = px * r;
        div[i][1] = py * r;
        div[i][2] = pz * r;
        div[i][3] = pw;
    }
    const uint32x4_t outside = vorrq_u32(all_pos, all_neg);
    const uint32x2_t o = vorr_u32(vget_low_u32(outside), vget_high_u32(outside));
    return (vget_lane_u32(vpmax_u32(o, o), 0) >> 31) != 0;
#else
    /* Scalar emulation of the identical operation sequence. The NEON code
     * accumulates, per component lane, "outside and positive" and "outside
     * and negative" across the eight corners; a component is outside when
     * |p| > |w| (VACGT semantics: unordered compares fail). */
    bool lane_pos[4] = {true, true, true, true};
    bool lane_neg[4] = {true, true, true, true};
    for (int i = 0; i < 8; ++i)
    {
        V4 p, e;
        transform_a9_scalar(&g_work0_ref[0][0], corners[i], p);
        transform_a9_scalar(&g_work1_ref[0][0], corners[i], e);
        memcpy(ed[i], e, sizeof(V4));
        const float fa[4] = {fabsf(p[0]), fabsf(p[1]), fabsf(p[2]), fabsf(p[3])};
        for (int lane = 0; lane < 4; ++lane)
        {
            const bool failed = fa[lane] > fa[3];
            uint32_t bits;
            memcpy(&bits, &p[lane], 4);
            const bool pos = failed && (bits & 0x80000000u) == 0u;
            const bool neg = failed && (bits & 0x80000000u) != 0u;
            lane_pos[lane] = lane_pos[lane] && pos;
            lane_neg[lane] = lane_neg[lane] && neg;
        }
        const float r = 1.0f / p[3];
        div[i][0] = p[0] * r;
        div[i][1] = p[1] * r;
        div[i][2] = p[2] * r;
        div[i][3] = p[3];
    }
    bool any_outside = false;
    for (int lane = 0; lane < 4; ++lane)
        any_outside = any_outside || lane_pos[lane] || lane_neg[lane];
    return any_outside;
#endif
}

/* ------------------------------------------------------------------ */
/* A2: the (m0 x m1) product cache of asm_1__CheckBoundingBox           */
/* ------------------------------------------------------------------ */

/* cglm glm_mat4_mul portable order: dest[i][k] = m1[0][k]*m2[i][0] +
 * m1[1][k]*m2[i][1] + m1[2][k]*m2[i][2] + m1[3][k]*m2[i][3], left to
 * right. Both the reference and the cached path below call it. */
void mat_mul_ref(const M4 a, const M4 b, M4 out)
{
    for (int i = 0; i < 4; ++i)
        for (int k = 0; k < 4; ++k)
            out[i][k] = a[0][k] * b[i][0] + a[1][k] * b[i][1] +
                        a[2][k] * b[i][2] + a[3][k] * b[i][3];
}

struct Ctx
{
    M4 work0, work1;
    M4 cached_m0, cached_m1, cached_out;
    int cached_valid;
};

/* BEFORE: unconditional recompute of both products. */
void asm1_reference(Ctx &c, const M4 m0, const M4 m1, const M4 lw)
{
    mat_mul_ref(m0, lw, c.work0);
    mat_mul_ref(m0, m1, c.work1);
}

/* AFTER: the patched function (cache of the shared product). */
void asm1_cached(Ctx &c, const M4 m0, const M4 m1, const M4 lw)
{
    const int shared_same = c.cached_valid &&
        memcmp(c.cached_m0, m0, sizeof(M4)) == 0 &&
        memcmp(c.cached_m1, m1, sizeof(M4)) == 0;
    mat_mul_ref(m0, lw, c.work0);
    if (shared_same)
    {
        memcpy(c.work1, c.cached_out, sizeof(M4));
        return;
    }
    mat_mul_ref(m0, m1, c.work1);
    memcpy(c.cached_m0, m0, sizeof(M4));
    memcpy(c.cached_m1, m1, sizeof(M4));
    memcpy(c.cached_out, c.work1, sizeof(M4));
    c.cached_valid = 1;
}

/* ------------------------------------------------------------------ */
/* A3: clear-quad uniform parameter resolution                          */
/* ------------------------------------------------------------------ */

struct MockParam
{
    const char *name;
    int resource_index;
};
struct MockProgram
{
    const MockParam *params;
    int count;
};

/* Stand-in for sceGxmProgramFindParameterByName: linear scan, strcmp. */
const MockParam *mock_find_by_name(const MockProgram &prog, const char *name)
{
    for (int i = 0; i < prog.count; ++i)
        if (strcmp(prog.params[i].name, name) == 0)
            return &prog.params[i];
    return nullptr;
}

/* The patched DrawClearQuad holds this pointer, resolved once at load. */
const MockParam *resolve_once(const MockProgram &prog, const char *name)
{
    return mock_find_by_name(prog, name); /* same lookup, run a single time */
}

/* ------------------------------------------------------------------ */
/* A4: MikuPan_GPUSetVec2 old chain vs new dispatch                    */
/* ------------------------------------------------------------------ */

struct MockUniforms
{
    float uShadowSize[4];
    float uTextureSize[4];
    float uOutputSize[4];
    float uRenderSize[4];
    float uFramebufferUvOffset[4];
    float uFramebufferUvScale[4];
    float uFramebufferContentUvMax[4];
};

void set_vec2_old(MockUniforms &u, const char *name, float x, float y)
{
    if (!name) return;
    if (strcmp(name, "uShadowSize") == 0) { u.uShadowSize[0] = x; u.uShadowSize[1] = y; }
    else if (strcmp(name, "uTextureSize") == 0) { u.uTextureSize[0] = x; u.uTextureSize[1] = y; }
    else if (strcmp(name, "uOutputSize") == 0) { u.uOutputSize[0] = x; u.uOutputSize[1] = y; }
    else if (strcmp(name, "uFramebufferUvOffset") == 0) { u.uFramebufferUvOffset[0] = x; u.uFramebufferUvOffset[1] = y; }
    else if (strcmp(name, "uFramebufferUvScale") == 0) { u.uFramebufferUvScale[0] = x; u.uFramebufferUvScale[1] = y; }
    else if (strcmp(name, "uFramebufferContentUvMax") == 0) { u.uFramebufferContentUvMax[0] = x; u.uFramebufferContentUvMax[1] = y; }
    else if (strcmp(name, "uRenderSize") == 0) { u.uRenderSize[0] = x; u.uRenderSize[1] = y; }
}

void set_vec2_new(MockUniforms &u, const char *name, float x, float y)
{
    if (!name) return;
    if (name[0] != 'u')
        return;
    switch (name[1])
    {
        case 'S':
            if (strcmp(name, "uShadowSize") == 0) { u.uShadowSize[0] = x; u.uShadowSize[1] = y; }
            return;
        case 'T':
            if (strcmp(name, "uTextureSize") == 0) { u.uTextureSize[0] = x; u.uTextureSize[1] = y; }
            return;
        case 'O':
            if (strcmp(name, "uOutputSize") == 0) { u.uOutputSize[0] = x; u.uOutputSize[1] = y; }
            return;
        case 'R':
            if (strcmp(name, "uRenderSize") == 0) { u.uRenderSize[0] = x; u.uRenderSize[1] = y; }
            return;
        case 'F':
            if (strcmp(name, "uFramebufferUvOffset") == 0) { u.uFramebufferUvOffset[0] = x; u.uFramebufferUvOffset[1] = y; }
            else if (strcmp(name, "uFramebufferUvScale") == 0) { u.uFramebufferUvScale[0] = x; u.uFramebufferUvScale[1] = y; }
            else if (strcmp(name, "uFramebufferContentUvMax") == 0) { u.uFramebufferContentUvMax[0] = x; u.uFramebufferContentUvMax[1] = y; }
            return;
        default:
            return;
    }
}

/* ------------------------------------------------------------------ */
/* Input generators                                                    */
/* ------------------------------------------------------------------ */

void random_matrix(M4 m)
{
    for (int i = 0; i < 4; ++i)
        for (int k = 0; k < 4; ++k)
            m[i][k] = special_or_random();
}

void random_camera_like(M4 m)
{
    for (int i = 0; i < 4; ++i)
        for (int k = 0; k < 4; ++k)
            m[i][k] = camera_like_float();
}

void random_corners(V4 corners[8])
{
    for (int i = 0; i < 8; ++i)
        for (int k = 0; k < 4; ++k)
            corners[i][k] = camera_like_float();
}

/* ------------------------------------------------------------------ */
/* Test A1: clip_value NEON hybrid vs the scalar BoundClipQ loop        */
/* ------------------------------------------------------------------ */

void test_clip_value_equivalence()
{
    const int kCases = 4000;
    int outside_agree = 0, window_agree = 0, outside_true = 0, window_true = 0;
    for (int t = 0; t < kCases; ++t)
    {
        M4 m0, m1;
        if (t % 3 == 0)
        {
            random_matrix(m0);
            random_matrix(m1);
        }
        else
        {
            random_camera_like(m0);
            random_camera_like(m1);
        }
        memcpy(g_work0_ref, m0, sizeof(M4));
        memcpy(g_work1_ref, m1, sizeof(M4));

        V4 corners[8];
        if (t % 5 == 0)
        {
            for (int i = 0; i < 8; ++i)
                for (int k = 0; k < 4; ++k)
                    corners[i][k] = special_or_random();
        }
        else
        {
            random_corners(corners);
        }

        V4 ed_s[8], div_s[8], ed_n[8], div_n[8];
        memset(ed_s, 0xA5, sizeof(ed_s));
        memset(div_s, 0x5A, sizeof(div_s));
        memset(ed_n, 0x37, sizeof(ed_n));
        memset(div_n, 0x73, sizeof(div_n));

        const bool outside_s = scalar_clip_value_loop(ed_s, div_s, corners);
        const bool outside_n = model_clip_box_value(ed_n, corners, div_n);

        expect(vec_bytes_equal(&ed_s[0][0], &ed_n[0][0], 32), "A1 ed[] bytes differ", t);
        expect(vec_bytes_equal(&div_s[0][0], &div_n[0][0], 32), "A1 div[] bytes differ", t);
        expect(outside_s == outside_n, "A1 outside decision differs", t);
        if (outside_s == outside_n)
            ++outside_agree;
        if (outside_s)
            ++outside_true;

        /* The min/max window test that follows in CheckBoundingBox must
         * also agree, on several windows including the mirror's. */
        const float windows[3][4] = {
            {-1.0f, 1.0f, -1.0f, 1.0f},
            {-0.35f, 0.42f, -0.28f, 0.51f},
            {-2.0f, -0.5f, 1.25f, 3.5f},
        };
        for (int w = 0; w < 3; ++w)
        {
            const bool rs = window_reject(div_s, windows[w]);
            const bool rn = window_reject(div_n, windows[w]);
            expect(rs == rn, "A1 window decision differs", t);
            if (rs == rn)
                ++window_agree;
            if (rs)
                ++window_true;
        }
    }
    std::printf("A1 clip_value hybrid: %d/%d box decisions, %d/%d window decisions agree "
                "(cull-true exercised: %d boxes, %d windows)\n",
                outside_agree, kCases, window_agree, kCases * 3,
                outside_true, window_true);
}

/* Per-plane mask equivalence over fully adversarial values. */
void test_plane_mask_equivalence()
{
    const int kCases = 2000;
    int true_count = 0;
    for (int t = 0; t < kCases; ++t)
    {
        random_camera_like(g_work0_ref);
        random_camera_like(g_work1_ref);
        V4 corners[8];
        for (int i = 0; i < 8; ++i)
            for (int k = 0; k < 4; ++k)
                corners[i][k] = special_or_random();

        int clip1 = 0x3f;
        V4 ed_s[8], div_s[8];
        for (int i = 0; i < 8; ++i)
            clip1 &= scalar_bound_clip_q(ed_s[i], div_s[i], corners[i]);

        V4 ed_n[8], div_n[8];
        const bool outside_n = model_clip_box_value(ed_n, corners, div_n);

        expect((clip1 != 0) == outside_n, "A1 plane mask decision differs", t);
        expect(vec_bytes_equal(&div_s[0][0], &div_n[0][0], 32),
               "A1 div bytes differ (mask test)", t);
        expect(vec_bytes_equal(&ed_s[0][0], &ed_n[0][0], 32),
               "A1 ed bytes differ (mask test)", t);
        if (clip1 != 0)
            ++true_count;
    }

    /* Engineered boxes: with an identity clip matrix every corner fails
     * the same single side plane, one full sweep per side, plus the
     * -0/+0, NaN and infinity corner pairs that stress the VACGT /
     * fabsf comparison pair. */
    {
        M4 id = {};
        id[0][0] = id[1][1] = id[2][2] = id[3][3] = 1.0f;
        const uint32_t corner_bits[8][4] = {
            {0x40000000u, 0x00000000u, 0x00000000u, 0x3F800000u}, /* (+2,0,0,1) all X_POS */
            {0xC0000000u, 0x00000000u, 0x00000000u, 0x3F800000u}, /* (-2,0,0,1) all X_NEG */
            {0x00000000u, 0x40000000u, 0x00000000u, 0x3F800000u}, /* all Y_POS */
            {0x00000000u, 0xC0000000u, 0x00000000u, 0x3F800000u}, /* all Y_NEG */
            {0x00000000u, 0x00000000u, 0x40000000u, 0x3F800000u}, /* all Z_POS */
            {0x00000000u, 0x00000000u, 0xC0000000u, 0x3F800000u}, /* all Z_NEG */
            {0x80000000u, 0x00000000u, 0x00000000u, 0x00000001u}, /* (-0 w/ denormal w) */
            {0x7F800001u, 0xFF800001u, 0x7FC00001u, 0x7F800001u}, /* NaN payload mix */
        };
        for (int e = 0; e < 8; ++e)
        {
            memcpy(g_work0_ref, id, sizeof(M4));
            memcpy(g_work1_ref, id, sizeof(M4));
            V4 corners[8];
            for (int i = 0; i < 8; ++i)
                for (int k = 0; k < 4; ++k)
                {
                    uint32_t b = corner_bits[e][k];
                    memcpy(&corners[i][k], &b, 4);
                }

            int clip1 = 0x3f;
            V4 ed_s[8], div_s[8];
            for (int i = 0; i < 8; ++i)
                clip1 &= scalar_bound_clip_q(ed_s[i], div_s[i], corners[i]);

            V4 ed_n[8], div_n[8];
            const bool outside_n = model_clip_box_value(ed_n, corners, div_n);

            expect((clip1 != 0) == outside_n, "A1 engineered decision differs", e);
            expect(vec_bytes_equal(&div_s[0][0], &div_n[0][0], 32),
                   "A1 engineered div bytes differ", e);
            expect(vec_bytes_equal(&ed_s[0][0], &ed_n[0][0], 32),
                   "A1 engineered ed bytes differ", e);
            if (clip1 != 0)
                ++true_count;
        }
    }
    std::printf("A1 plane masks: %d cases (all-corners-fail-true: %d)\n",
                kCases, true_count);
}

/* ------------------------------------------------------------------ */
/* Test A2: pass-constant product cache                                */
/* ------------------------------------------------------------------ */

void expect_ctx_equal(Ctx &cached, Ctx &reference, const char *what, int t)
{
    expect(memcmp(cached.work0, reference.work0, sizeof(M4)) == 0, what, t);
    expect(memcmp(cached.work1, reference.work1, sizeof(M4)) == 0, what, t);
}

void test_product_cache()
{
    Ctx cached = {}, reference = {};
    M4 cam_a, cam_b, clip_mtx, sgm1, sgm2, lw;
    random_camera_like(cam_a);
    random_camera_like(cam_b);
    random_camera_like(clip_mtx);
    random_camera_like(sgm1);
    random_camera_like(sgm2);

    /* Simulate one camera pass: many nodes, same camera matrices. */
    for (int node = 0; node < 64; ++node)
    {
        random_camera_like(lw);
        asm1_reference(reference, cam_a, clip_mtx, lw);
        asm1_cached(cached, cam_a, clip_mtx, lw);
        expect_ctx_equal(cached, reference, "A2 camera pass mismatch", node);
    }

    /* A different camera (per-frame update): one miss, then hits again. */
    for (int node = 0; node < 8; ++node)
    {
        random_camera_like(lw);
        asm1_reference(reference, cam_b, clip_mtx, lw);
        asm1_cached(cached, cam_b, clip_mtx, lw);
        expect_ctx_equal(cached, reference, "A2 camera change mismatch", node);
    }

    /* SgCMtx changes (the mirror pass sets a new clip matrix). */
    for (int node = 0; node < 8; ++node)
    {
        random_camera_like(lw);
        asm1_reference(reference, cam_b, sgm1, lw);
        asm1_cached(cached, cam_b, sgm1, lw);
        expect_ctx_equal(cached, reference, "A2 clip matrix change mismatch", node);
    }

    /* Other writers touch work_matrix_1 between checks (the shadow bone
     * pair and the mirror perspective matrix do this today); the next
     * call must still restore the exact product bytes. */
    for (int node = 0; node < 16; ++node)
    {
        M4 foreign;
        random_matrix(foreign);
        memcpy(cached.work1, foreign, sizeof(M4));
        memcpy(reference.work1, foreign, sizeof(M4));
        random_camera_like(lw);
        asm1_reference(reference, cam_b, sgm1, lw);
        asm1_cached(cached, cam_b, sgm1, lw);
        expect_ctx_equal(cached, reference, "A2 external writer mismatch", node);
    }

    /* The effect path passes a different m0 (SgWSMtx) every other call:
     * alternating inputs, never a stale hit. */
    for (int node = 0; node < 16; ++node)
    {
        random_camera_like(lw);
        const M4 &m0 = (node & 1) ? cam_a : cam_b;
        const M4 &m1 = (node & 1) ? sgm2 : sgm1;
        asm1_reference(reference, m0, m1, lw);
        asm1_cached(cached, m0, m1, lw);
        expect_ctx_equal(cached, reference, "A2 alternating inputs mismatch", node);
    }

    /* NaN matrices: the key compares bit patterns, so a repeat of the
     * exact same NaN payload stays a hit and reproduces the same bytes. */
    M4 nan_cam, nan_clip;
    random_matrix(nan_cam);
    random_matrix(nan_clip);
    nan_cam[1][2] = std::nanf("");
    nan_clip[3][0] = std::nanf("");
    for (int node = 0; node < 4; ++node)
    {
        random_camera_like(lw);
        asm1_reference(reference, nan_cam, nan_clip, lw);
        asm1_cached(cached, nan_cam, nan_clip, lw);
        expect_ctx_equal(cached, reference, "A2 NaN inputs mismatch", node);
    }

    /* First-call state: a fresh context must not treat zero-initialised
     * cache slots as valid. */
    Ctx fresh_cached = {}, fresh_ref = {};
    random_camera_like(lw);
    asm1_reference(fresh_ref, cam_a, clip_mtx, lw);
    asm1_cached(fresh_cached, cam_a, clip_mtx, lw);
    expect_ctx_equal(fresh_cached, fresh_ref, "A2 first call mismatch", 0);

    std::printf("A2 product cache: invariant holds across all sequences\n");
}

/* ------------------------------------------------------------------ */
/* Test A3: clear-quad parameter resolution                            */
/* ------------------------------------------------------------------ */

void test_clear_quad_params()
{
    const MockParam params_present[] = {
        {"aPos", 0}, {"uClearZ", 1}, {"unused", 2},
    };
    const MockParam params_missing_z[] = {
        {"aPos", 0}, {"uClearZ2", 1}, {"uClear", 2},
    };
    const MockParam params_empty[] = {};

    const MockProgram prog_present = {params_present, 3};
    const MockProgram prog_missing = {params_missing_z, 3};
    const MockProgram prog_empty = {params_empty, 0};

    /* The patched code resolves the parameter once at load and compares it
     * against null before every write, exactly like the old lookup did. */
    const MockParam *z_present = resolve_once(prog_present, "uClearZ");
    const MockParam *z_missing = resolve_once(prog_missing, "uClearZ");
    const MockParam *z_empty = resolve_once(prog_empty, "uClearZ");
    const MockParam *c_wrong_table = resolve_once(prog_present, "uClearColor");

    expect(z_present == mock_find_by_name(prog_present, "uClearZ"),
           "A3 resolved uClearZ differs from per-call lookup", 0);
    expect(z_present != nullptr, "A3 uClearZ missing on present table", 0);
    expect(z_missing == nullptr, "A3 uClearZ false positive (uClearZ2/uClear)", 0);
    expect(z_empty == nullptr, "A3 uClearZ false positive on empty program", 0);
    expect(c_wrong_table == nullptr, "A3 uClearColor must be absent from clear_v", 0);

    /* Same behaviour for the fragment side (uClearColor on clear_f). */
    const MockParam fparams[] = {
        {"uClearColor", 3}, {"uFog", 4},
    };
    const MockProgram prog_fs = {fparams, 2};
    const MockParam *fs_color = resolve_once(prog_fs, "uClearColor");
    expect(fs_color == mock_find_by_name(prog_fs, "uClearColor"),
           "A3 resolved uClearColor differs from per-call lookup", 0);
    expect(fs_color != nullptr, "A3 uClearColor missing on fragment table", 0);

    /* Determinism: resolving twice returns the same parameter. */
    expect(resolve_once(prog_present, "uClearZ") == z_present,
           "A3 lookup not deterministic", 0);

    std::printf("A3 clear-quad parameters: resolution matches per-call lookup\n");
}

/* ------------------------------------------------------------------ */
/* Test A4: SetVec2 dispatch                                            */
/* ------------------------------------------------------------------ */

void test_set_vec2()
{
    const char *valid[] = {
        "uShadowSize", "uTextureSize", "uOutputSize", "uRenderSize",
        "uFramebufferUvOffset", "uFramebufferUvScale", "uFramebufferContentUvMax",
    };
    const char *lookalikes[] = {
        "uShadowSize2", "uShadowSiz", "uTextureSiz", "uTextureSizeX",
        "uOutputsize", "uOutput", "uRenderSzze", "uRenderS", "uFramebuffer",
        "uFramebufferUv", "uFramebufferUvOffsetX", "uFramebufferContentUvMa",
        "uFrameBufferUvScale", "u", "uS", "uT", "uO", "uR", "uF", "uX",
        "xTextureSize", "ditherSoftMode", "UTextureSize", "", "uuShadowSize",
        "uContentUvMax", "uTexture", "uDitherSoftMode",
    };

    for (int i = 0; i < (int)(sizeof(valid) / sizeof(valid[0])); ++i)
    {
        MockUniforms a = {}, b = {};
        set_vec2_old(a, valid[i], 3.0f, 7.0f);
        set_vec2_new(b, valid[i], 3.0f, 7.0f);
        expect(memcmp(&a, &b, sizeof(a)) == 0, "A4 valid name routing differs", i);
        /* Exactly one slot must have been written. */
        const float *slots_a[] = {
            a.uShadowSize, a.uTextureSize, a.uOutputSize, a.uRenderSize,
            a.uFramebufferUvOffset, a.uFramebufferUvScale, a.uFramebufferContentUvMax,
        };
        int written = 0;
        for (int s = 0; s < 7; ++s)
            if (slots_a[s][0] != 0.0f || slots_a[s][1] != 0.0f)
                ++written;
        expect(written == 1, "A4 expected exactly one slot written", i);
    }

    for (int i = 0; i < (int)(sizeof(lookalikes) / sizeof(lookalikes[0])); ++i)
    {
        MockUniforms a = {}, b = {};
        set_vec2_old(a, lookalikes[i], 3.0f, 7.0f);
        set_vec2_new(b, lookalikes[i], 3.0f, 7.0f);
        expect(memcmp(&a, &b, sizeof(a)) == 0, "A4 lookalike routing differs", i);
        /* Unknown names must leave every slot untouched in both. */
        const float *slots_a[] = {
            a.uShadowSize, a.uTextureSize, a.uOutputSize, a.uRenderSize,
            a.uFramebufferUvOffset, a.uFramebufferUvScale, a.uFramebufferContentUvMax,
        };
        bool any_written = false;
        for (int s = 0; s < 7; ++s)
            if (slots_a[s][0] != 0.0f || slots_a[s][1] != 0.0f)
                any_written = true;
        expect(!any_written, "A4 unknown name wrote a slot", i);
    }

    /* Overwrites of a previously used slot must be identical. */
    {
        MockUniforms a = {}, b = {};
        set_vec2_old(a, "uTextureSize", 1.0f, 2.0f);
        set_vec2_new(b, "uTextureSize", 1.0f, 2.0f);
        set_vec2_old(a, "uTextureSize", 5.0f, -3.0f);
        set_vec2_new(b, "uTextureSize", 5.0f, -3.0f);
        set_vec2_old(a, "uShadowSize", -0.0f, 8.0f);
        set_vec2_new(b, "uShadowSize", -0.0f, 8.0f);
        expect(memcmp(&a, &b, sizeof(a)) == 0, "A4 overwrite sequence differs", 0);
    }

    /* nullptr names are rejected by both before any indexing. */
    {
        MockUniforms a = {}, b = {};
        set_vec2_old(a, nullptr, 1.0f, 2.0f);
        set_vec2_new(b, nullptr, 1.0f, 2.0f);
        expect(memcmp(&a, &b, sizeof(a)) == 0, "A4 nullptr handling differs", 0);
    }

    std::printf("A4 SetVec2 dispatch: routing identical on all names\n");
}

/* ------------------------------------------------------------------ */
/* Behavioural parity: a simulated mirror-reflection walk              */
/* ------------------------------------------------------------------ */

void test_mirror_walk_parity()
{
    /* Reproduces, per node, the sequence the reflection runs today:
     * asm_1__CheckBoundingBox (camera matrices, then the node's lw), the
     * clip_value box test, then the window test. The BEFORE model (scalar
     * loop, recompute both products) and the AFTER model (NEON hybrid +
     * cached shared product) must accept and reject exactly the same
     * nodes. */
    const float kMirrorWindow[4] = {-0.35f, 0.42f, -0.28f, 0.51f};
    const int kNodes = 3000;
    int accepted = 0;
    M4 cam, clip;
    random_camera_like(cam);
    random_camera_like(clip);

    Ctx cached = {}, reference = {};
    for (int n = 0; n < kNodes; ++n)
    {
        M4 lw;
        random_camera_like(lw);
        V4 corners[8];
        random_corners(corners);

        /* BEFORE: recompute both products, scalar box loop. */
        asm1_reference(reference, cam, clip, lw);
        memcpy(g_work0_ref, reference.work0, sizeof(M4));
        memcpy(g_work1_ref, reference.work1, sizeof(M4));
        V4 ed_s[8], div_s[8];
        bool reject_s = scalar_clip_value_loop(ed_s, div_s, corners);
        if (!reject_s)
            reject_s = window_reject(div_s, kMirrorWindow);

        /* AFTER: cached shared product, NEON hybrid. */
        asm1_cached(cached, cam, clip, lw);
        memcpy(g_work0_ref, cached.work0, sizeof(M4));
        memcpy(g_work1_ref, cached.work1, sizeof(M4));
        V4 ed_n[8], div_n[8];
        bool reject_n = model_clip_box_value(ed_n, corners, div_n);
        if (!reject_n)
            reject_n = window_reject(div_n, kMirrorWindow);

        expect(reject_s == reject_n, "mirror walk decision differs", n);
        if (!reject_s)
            ++accepted;
    }
    std::printf("Mirror-walk parity: %d/%d nodes accepted identically\n", accepted, kNodes);
}

} // namespace

int main()
{
    std::printf("== glm-cpu-hotpaths host test ==\n");
#if TEST_HAS_NEON
    std::printf("host: real NEON intrinsics (A9 unfused rounding via vmulq+vaddq)\n");
#else
    std::printf("host: scalar emulation of the NEON op order\n");
#endif
    test_clip_value_equivalence();
    test_plane_mask_equivalence();
    test_product_cache();
    test_clear_quad_params();
    test_set_vec2();
    test_mirror_walk_parity();
    std::printf("Checks: %d, failures: %d\n", g_checks, g_failures);
    std::printf("NaN-payload-only byte differences tolerated: %d "
                "(decisions compared strictly)\n", g_nan_payload_only_diffs);
    if (g_failures == 0)
    {
        std::printf("ALL PASS\n");
        return 0;
    }
    return 1;
}
