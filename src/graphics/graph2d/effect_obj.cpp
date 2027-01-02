#include "mikupan/mikupan_region.h"
#include "mikupan/mikupan_vita_finder_diag.h"
#include "common.h"
#include "typedefs.h"
#include "effect_obj.h"

#include "ee/eestruct.h"
#include "ee/kernel.h"
#include "enums.h"
#include "sce/libgraph.h"
#include "sce/libvu0.h"

#include "graphics/graph2d/effect.h"
#include "graphics/graph2d/effect_oth.h"
#include "graphics/graph2d/effect_sub.h"
#include "graphics/graph2d/tim2.h"
#include "graphics/graph2d/tim2_new.h"
#include "graphics/graph3d/libsg.h"
#include "graphics/graph3d/sgcam.h"
#include "graphics/graph3d/sgdma.h"
#include "graphics/graph3d/sglib.h"
#include "main/glob.h"
#include "mikupan/debug/mikupan_logging_c.h"
#include "mikupan/mikupan_utils.h"
#include "mikupan/rendering/mikupan_renderer.h"
#include "mikupan/rendering/mikupan_shader.h"
#include "mikupan/ui/mikupan_ui_debug.h"

#include <math.h>
#include <cmath>
#include "mikupan/gameplay/mikupan_point_depth.h"
#include <string.h>
#ifdef __vita__
#include "cglm/call/mat4.h"
#if defined(__ARM_NEON__) || defined(__ARM_NEON)
#include <arm_neon.h>
#define PARTS_GRID_NEON 1
#endif
#endif

/*
 * VU0 register emulation for SubPartsDeform1 / MakePartsDeformPacket.
 *
 * On PS2:
 *   dummy1(slm)      loaded slm into VF registers vf4-vf7
 *   dummy2(stqparam) loaded stqparam[3] into VF registers vf8-vf10
 *   Vu0Func0000()    used those registers inline
 *
 * On PC we store the data in static globals that the C implementation uses.
 */

MIKUPAN_NAMESPACE_BEGIN

static sceVu0FMATRIX   g_vu0_stq_matrix;   /* vf4-vf7  = slm = SgWSMtx * wlm */
static sceVu0FVECTOR   g_vu0_stq_params[3]; /* vf8-vf10 = stqparam             */

static inline void Vu0Func0000(sceVu0FVECTOR v0, sceVu0FVECTOR v1)
{
    /*
     * VU0 decoded:
     *   1. Scale v1.xy by stqparam[0][2] (trate, stored in vf8.z)
     *   2. Multiply by slm (SgWSMtx*wlm, vf4-vf7) → GS coordinate space
     *   3. Perspective divide (Q = 1/w)
     *   4. Subtract (stqparam[0][0], stqparam[0][1]) = GS screen origin
     *      → pixel coords in [0,639] x [0,223]
     *   5. Clamp with stqparam[1] = {minX, maxX, minY, maxY}
     *   6. Compute STQ packed as:
     *        S = screen_x * (1/1024) * Q * (1/16)
     *        T = screen_y * (1/256)  * Q * (1/16)
     *        Q = 1 * Q * (1/16)
     *      where stqparam[2] = {1/1024, 1/256, 1.0, 1/16}
     *      Actual UV = S/Q, T/Q = screen_x/1024, screen_y/256
     */
    float trate = g_vu0_stq_params[0][2];

    /* Step 1: scale xy by trate */
    sceVu0FVECTOR vt_scaled;
    vt_scaled[0] = v1[0] * trate;
    vt_scaled[1] = v1[1] * trate;
    vt_scaled[2] = v1[2];
    vt_scaled[3] = v1[3];

    /* Step 2: project through slm = SgWSMtx * wlm */
    sceVu0FVECTOR projected;
    sceVu0ApplyMatrix(projected, g_vu0_stq_matrix, vt_scaled);

    if (projected[3] == 0.0f)
    {
        v0[0] = v0[1] = v0[2] = v0[3] = 0.0f;
        return;
    }

    /* Step 3: perspective divide → GS pixel coordinates */
    float inv_w = 1.0f / projected[3];
    float gs_x  = projected[0] * inv_w;
    float gs_y  = projected[1] * inv_w;

    /* Step 4: subtract GS screen origin → screen pixel coords [0..640] x [0..224] */
    float screen_x = gs_x - g_vu0_stq_params[0][0]; /* gs_x - 1726.5              */
    float screen_y = gs_y - g_vu0_stq_params[0][1]; /* gs_y - (1936 - GetYOff)    */

    /* Step 5: clamp */
    float min_x = g_vu0_stq_params[1][0];
    float max_x = g_vu0_stq_params[1][1];
    float min_y = g_vu0_stq_params[1][2];
    float max_y = g_vu0_stq_params[1][3];
    screen_x = screen_x < min_x ? min_x : (screen_x > max_x ? max_x : screen_x);
    screen_y = screen_y < min_y ? min_y : (screen_y > max_y ? max_y : screen_y);

    /* Step 6: pack as STQ so that U = S/Q = screen_x/1024, V = T/Q = screen_y/256 */
    float inv_tex_x  = g_vu0_stq_params[2][0]; /* 1/1024 */
    float inv_tex_y  = g_vu0_stq_params[2][1]; /* 1/256  */
    float q_base     = g_vu0_stq_params[2][2]; /* 1.0    */
    float pack_scale = g_vu0_stq_params[2][3]; /* 1/16   */

    v0[0] = screen_x * inv_tex_x * inv_w * pack_scale;
    v0[1] = screen_y * inv_tex_y * inv_w * pack_scale;
    v0[2] = q_base   *             inv_w * pack_scale;
    v0[3] = 1.0f;
}

/*
 * STQ for the deform grid loops. The GS packet is not built on Vita, so the
 * only consumer there is the GL path's validity test on stq[i][2] (Q): compute
 * only the w row of the projection (same operand order as glm_mat4_mulv, so
 * the same bits) and the Q lane, and leave S and T zero.
 */
static inline void PartsDeformGridSTQ(sceVu0FVECTOR v0, sceVu0FVECTOR v1)
{
#ifdef __vita__
    const float trate = g_vu0_stq_params[0][2];
    const float w = g_vu0_stq_matrix[0][3] * (v1[0] * trate) +
                    g_vu0_stq_matrix[1][3] * (v1[1] * trate) +
                    g_vu0_stq_matrix[2][3] * v1[2] +
                    g_vu0_stq_matrix[3][3] * v1[3];

    v0[0] = v0[1] = 0.0f;
    if (w == 0.0f)
    {
        v0[2] = v0[3] = 0.0f;
        return;
    }

    v0[2] = g_vu0_stq_params[2][2] * (1.0f / w) * g_vu0_stq_params[2][3];
    v0[3] = 1.0f;
#else
    Vu0Func0000(v0, v1);
#endif
}

static inline void dummy1(sceVu0FMATRIX m0)
{
    /* PS2: loaded m0 into VF registers vf4-vf7 (used by Vu0Func0000 as the
     * projection matrix).  On PC we save it in the global so Vu0Func0000
     * can read it. */
    sceVu0CopyMatrix(g_vu0_stq_matrix, m0);
}

static inline void dummy2(sceVu0FVECTOR *v0)
{
    /* PS2: loaded v0[0..2] into VF registers vf8-vf10 (STQ params).
     * On PC we save them in the global so Vu0Func0000 can read them. */
    Vu0CopyVector(g_vu0_stq_params[0], v0[0]);
    Vu0CopyVector(g_vu0_stq_params[1], v0[1]);
    Vu0CopyVector(g_vu0_stq_params[2], v0[2]);
}

static inline void PartsDeformCopyLtoLDraw(int addr1, int addr2)
{
#ifdef __vita__
    /* LocalCopyLtoLDraw's only live side effect on Vita is this cache
     * invalidation. Its GIF packet is never sent (sceDmaSend is empty) and
     * no Vita renderer reads pbuf, so don't build the full-screen packet. */
    (void)addr1;
    EffectSubForgetLiveFramebufferCopy(addr2);
#else
    LocalCopyLtoLDraw(addr1, addr2);
#endif
}

/* Inline finite test: the out-of-line MikuPan_IsFiniteFloat was called up to
 * six times per grid vertex per pass. */
static inline int PartsDeformIsFinite(float value)
{
    return isfinite(value);
}

#if PARTS_GRID_NEON
// Positive binary32 values are ordered by their unsigned bits.
// A finite maximum below infinity rejects NaN in any component too.
static inline uint32_t PartsBits(float f)
{
    uint32_t bits;
    memcpy(&bits, &f, sizeof(bits));
    return bits;
}

static inline uint32_t PartsMaxAbs(const sceVu0FVECTOR clip)
{
    const uint32x4_t abs_bits = vandq_u32(vreinterpretq_u32_f32(vld1q_f32(clip)),
                                         vdupq_n_u32(0x7fffffffu));
    const uint32x2_t pairs = vmax_u32(vget_low_u32(abs_bits), vget_high_u32(abs_bits));
    return vget_lane_u32(vpmax_u32(pairs, pairs), 0);
}

typedef struct PartsMat4Neon
{
    float32x4_t column[4];
} PartsMat4Neon;

static inline void PartsMat4NeonLoad(PartsMat4Neon *out, const sceVu0FMATRIX m)
{
    out->column[0] = vld1q_f32(m[0]);
    out->column[1] = vld1q_f32(m[1]);
    out->column[2] = vld1q_f32(m[2]);
    out->column[3] = vld1q_f32(m[3]);
}

static inline void PartsMat4NeonMulV(const PartsMat4Neon *m,
                                     const sceVu0FVECTOR in,
                                     sceVu0FVECTOR out)
{
    float32x4_t r = vmulq_n_f32(m->column[0], in[0]);

    r = vaddq_f32(r, vmulq_n_f32(m->column[1], in[1]));
    r = vaddq_f32(r, vmulq_n_f32(m->column[2], in[2]));
    r = vaddq_f32(r, vmulq_n_f32(m->column[3], in[3]));
    vst1q_f32(out, r);
}

/* Four lane-for-lane copies of SgSinf's range reduction and polynomial.
 * Cortex-A9 NEON has no scalar/vector divide inside this helper: the degree
 * to radian conversion stays scalar at the call site, while the much larger
 * reduction/polynomial tail runs four lanes at a time. Inputs outside the
 * integer trunc range (including NaN and infinities) use the scalar function
 * bit-for-bit. */
static inline void PartsSinRad4Neon(const float in[4], float out[4])
{
    const float sg_pi = 3.1415925f;
    const float sg_pi2 = sg_pi * 2.0f;
    int lane;

    // One unsigned maximum rejects out-of-range values and all nonfinite
    // lanes before the conversion, without eight scalar VFP branches.
#if PARTS_GRID_NEON
    if (PartsMaxAbs(in) >= 0x44800000u) // 1024.0f
#else
    if (!(fabsf(in[0]) < 1024.0f && fabsf(in[1]) < 1024.0f &&
          fabsf(in[2]) < 1024.0f && fabsf(in[3]) < 1024.0f))
#endif
    {
        for (lane = 0; lane < 4; ++lane)
        {
            out[lane] = SgSinf(in[lane]);
        }
        return;
    }

    const float32x4_t pi2 = vdupq_n_f32(sg_pi2);
    float32x4_t rad = vld1q_f32(in);
    const int32x4_t trunc_i = vcvtq_s32_f32(
        vmulq_f32(rad, vdupq_n_f32(1.0f / (sg_pi * 2.0f))));
    const float32x4_t trunc_f = vcvtq_f32_s32(trunc_i);

    rad = vaddq_f32(rad, vmulq_f32(trunc_f, vdupq_n_f32(-2.0f * sg_pi)));

    const uint32x4_t negative = vcltq_f32(rad, vdupq_n_f32(0.0f));
    rad = vbslq_f32(negative, vaddq_f32(rad, pi2), rad);

    const uint32x4_t high = vcltq_f32(vdupq_n_f32((sg_pi * 3.0f) / 2.0f), rad);
    const uint32x4_t mirror = vcltq_f32(vdupq_n_f32(sg_pi / 2.0f), rad);
    const float32x4_t high_rad = vsubq_f32(rad, pi2);
    const float32x4_t mirror_rad = vsubq_f32(vdupq_n_f32(sg_pi), rad);
    rad = vbslq_f32(high, high_rad, vbslq_f32(mirror, mirror_rad, rad));

    const float32x4_t z = vmulq_f32(rad, rad);
    float32x4_t t = rad;
    float32x4_t ret = t;

    t = vmulq_f32(t, z);
    ret = vaddq_f32(ret, vmulq_f32(t, vdupq_n_f32(-1.0f / 6.0f)));
    t = vmulq_f32(t, z);
    ret = vaddq_f32(ret, vmulq_f32(t, vdupq_n_f32(1.0f / 120.0f)));
    t = vmulq_f32(t, z);
    ret = vaddq_f32(ret, vmulq_f32(t, vdupq_n_f32(-1.0f / 5040.0f)));
    t = vmulq_f32(t, z);
    ret = vaddq_f32(ret, vmulq_f32(t, vdupq_n_f32(1.0f / 362880.0f)));

    const float32x4_t one = vdupq_n_f32(1.0f);
    const float32x4_t minus_one = vdupq_n_f32(-1.0f);
    ret = vbslq_f32(vcltq_f32(one, ret), one, ret);
    ret = vbslq_f32(vcltq_f32(ret, minus_one), minus_one, ret);

    vst1q_f32(out, ret);
}

// Also used by the fullscreen radial warps. Keep the range reduction
// and polynomial identical to the localized effects.
void MikuPan_EffectSinGrid(float *angles, int count)
{
    int i = 0;
    for (; i + 4 <= count; i += 4)
        PartsSinRad4Neon(angles + i, angles + i);
    for (; i < count; ++i)
        angles[i] = SgSinf(angles[i]);
}
#endif

static int PartsDeformClipHasUsableW(const sceVu0FVECTOR clip)
{
    const float min_w = 0.00001f;

#if PARTS_GRID_NEON
    return PartsMaxAbs(clip) < 0x7f800000u && clip[3] > min_w;
#else
    return PartsDeformIsFinite(clip[0]) &&
           PartsDeformIsFinite(clip[1]) &&
           PartsDeformIsFinite(clip[2]) &&
           PartsDeformIsFinite(clip[3]) &&
           clip[3] > min_w;
#endif
}

static int PartsDeformClipToNDC(float *ndc, const sceVu0FVECTOR clip)
{
    float inv_w;

#if PARTS_GRID_NEON
    // Include w in the maximum. All coordinates must be finite and
    // abs(x/y/z) <= w, so a valid positive w attains it exactly.
    const uint32_t w = PartsBits(clip[3]);
    if (w <= PartsBits(0.00001f) || w >= 0x7f800000u || PartsMaxAbs(clip) != w)
        return 0;
#else
    if (!PartsDeformClipHasUsableW(clip))
    {
        return 0;
    }

    if (clip[0] < -clip[3] || clip[0] > clip[3] ||
        clip[1] < -clip[3] || clip[1] > clip[3] ||
        clip[2] < -clip[3] || clip[2] > clip[3])
    {
        return 0;
    }

#endif
    inv_w = 1.0f / clip[3];
    ndc[0] = clip[0] * inv_w;
    ndc[1] = clip[1] * inv_w;
    ndc[2] = clip[2] * inv_w;

#if PARTS_GRID_NEON
    // With w > 1e-5 and abs(x/y/z) <= w, no component can overflow.
    return 1;
#else
    return PartsDeformIsFinite(ndc[0]) &&
           PartsDeformIsFinite(ndc[1]) &&
           PartsDeformIsFinite(ndc[2]);
#endif
}

#ifdef __vita__
// Consecutive ghost effects often sample the same undeformed grid.
// Match all projection inputs byte-for-byte, including the GS Q row.
// Only vertex data is shared. Each layer still copies the current scene.
struct PartsGridSource
{
    sceVu0FMATRIX fslm;
    sceVu0FMATRIX gs;
    float scale[4];
    sceVu0FVECTOR vt[289];
    sceVu0FVECTOR stq[289];
    float uv[289][2];
    sceVu0FVECTOR clip[289];
    float step[2];
    bool initialized, valid, all_q_valid;
};
static PartsGridSource s_parts_source;

// Both parts effects start from this same lattice, including the repeated
// adds (multiplying by the column index changes the low bits).
static void PartsGridBase(sceVu0FVECTOR *vt, float dx, float dy)
{
    auto &cache = s_parts_source;
    const float step[] = {dx, dy};
    if (!cache.initialized || memcmp(cache.step, step, sizeof(step)))
    {
        cache.valid = false;
        cache.initialized = true;
        memcpy(cache.step, step, sizeof(step));
        float y = -8.0f * dy;
        for (int j = 0; j < 17; ++j, y += dy)
        {
            float x = -8.0f * dx;
            for (int i = 0; i < 17; ++i, x += dx)
            {
                auto &v = cache.vt[j * 17 + i];
                v[0] = x;
                v[1] = y;
                v[2] = 0.0f;
                v[3] = 1.0f;
            }
        }
    }
    memcpy(vt, cache.vt, sizeof(cache.vt));
}

#if PARTS_GRID_NEON
// Bound each clip component in the same multiply/add order as the vertex
// shader input. Only reject when every possible point fails the CPU clip.
static bool PartsGridOutside(const sceVu0FVECTOR *vt, const sceVu0FMATRIX matrix)
{
    PartsMat4Neon m;
    PartsMat4NeonLoad(&m, matrix);
    sceVu0FVECTOR center;
    PartsMat4NeonMulV(&m, vt[144], center);
    if (center[3] > 0.00001f && PartsMaxAbs(center) == PartsBits(center[3]))
        return false;

    float32x4_t lo = vld1q_f32(vt[0]), hi = lo;
    for (int i = 1; i < 289; ++i)
    {
        const auto v = vld1q_f32(vt[i]);
        lo = vminq_f32(lo, v);
        hi = vmaxq_f32(hi, v);
    }
    sceVu0FVECTOR low, high;
    vst1q_f32(low, lo);
    vst1q_f32(high, hi);
    for (int axis = 0; axis < 4; ++axis)
    {
        const auto a = vmulq_n_f32(m.column[axis], low[axis]);
        const auto b = vmulq_n_f32(m.column[axis], high[axis]);
        const auto mn = vminq_f32(a, b), mx = vmaxq_f32(a, b);
        lo = axis ? vaddq_f32(lo, mn) : mn;
        hi = axis ? vaddq_f32(hi, mx) : mx;
    }
    vst1q_f32(low, lo);
    vst1q_f32(high, hi);
    const float w = high[3];
    return w <= 0.00001f || low[0] > w || high[0] < -w ||
           low[1] > w || high[1] < -w || low[2] > w || high[2] < -w;
}

// Only PartsGridBase's undeformed 17x17 lattice has this property. Each
// component of clip and GS W is monotone in x and y separately, including
// the rounded adds. If Q is finite and positive at all four corners, GS W
// cannot cross zero and the smallest Q is also at a corner. The packet
// builder needs only that predicate, never the numerical Q.
static bool PartsGridProjectSource(PartsGridSource &cache, const PartsMat4Neon &m, float rate)
{
    const int corners[] = {0, 16, 272, 288};
    for (int index : corners)
    {
        sceVu0FVECTOR q, src, clip;
        auto &v = cache.vt[index];
        PartsDeformGridSTQ(q, v);
        if (!PartsDeformIsFinite(q[2]) || q[2] <= 0.00000001f)
            return false;
        memcpy(src, v, sizeof(src));
        src[0] *= rate;
        src[1] *= rate;
        PartsMat4NeonMulV(&m, src, clip);
        // Bound |clip| / W below FLT_MAX even for the smallest usable W.
        if (PartsMaxAbs(clip) > PartsBits(1.0e30f) || clip[3] <= 0.00001f)
            return false;
    }

    // Keep x + y + z + w in the original order, including the signed zero
    // from z. Reuse 17 products on each axis instead of doing 289 of each.
    float32x4_t x[17];
    for (int col = 0; col < 17; ++col)
        x[col] = vmulq_n_f32(m.column[0], cache.vt[col][0] * rate);
    const auto z = vmulq_n_f32(m.column[2], 0.0f);
    for (int row = 0; row < 289; row += 17)
    {
        const auto y = vmulq_n_f32(m.column[1], cache.vt[row][1] * rate);
        for (int col = 0; col < 17; ++col)
        {
            const int i = row + col;
            auto &clip = cache.clip[i];
            const auto xy = vaddq_f32(x[col], y);
            vst1q_f32(clip, vaddq_f32(vaddq_f32(xy, z), m.column[3]));
            const float inv_w = 1.0f / clip[3];
            cache.uv[i][0] = clip[0] * inv_w * 0.5f + 0.5f;
            cache.uv[i][1] = 0.5f - clip[1] * inv_w * 0.5f;
        }
    }
    return true;
}
#endif
#endif

static void CalcPartsDeformSourceUV(float (*src_uv)[2], sceVu0FVECTOR *stq, int total,
                                    sceVu0FVECTOR *vt, sceVu0FMATRIX fslm, float trate)
{
    int i = 0;
#ifdef __vita__
    PartsGridSource &cache = s_parts_source;
    const float scale[] = {trate, g_vu0_stq_params[0][2], g_vu0_stq_params[2][2],
                           g_vu0_stq_params[2][3]};
    const bool reusable = total == 289 && stq == cache.stq && src_uv == cache.uv;
    if (reusable && cache.valid &&
        memcmp(cache.fslm, fslm, sizeof(cache.fslm)) == 0 &&
        memcmp(cache.gs, g_vu0_stq_matrix, sizeof(cache.gs)) == 0 &&
        memcmp(cache.scale, scale, sizeof(scale)) == 0 && vt == cache.vt)
    {
        return;
    }
    cache.valid = false;
    cache.all_q_valid = false;
#endif
#if PARTS_GRID_NEON
    PartsMat4Neon neon_fslm;
    PartsMat4NeonLoad(&neon_fslm, fslm);
    if (reusable && vt == cache.vt && cache.initialized &&
        PartsGridProjectSource(cache, neon_fslm, trate))
    {
        cache.all_q_valid = true;
        i = total;
    }
#endif

    for (; i < total; i++)
    {
        sceVu0FVECTOR src;
        sceVu0FVECTOR clip;

        PartsDeformGridSTQ(stq[i], vt[i]);
        memcpy(src, vt[i], sizeof(src));
        src[0] *= trate;
        src[1] *= trate;

#ifdef __vita__
#if PARTS_GRID_NEON
        PartsMat4NeonMulV(&neon_fslm, src, clip);
#else
        glm_mat4_mulv(fslm, src, clip);
#endif
        if (reusable)
            memcpy(cache.clip[i], clip, sizeof(clip));
#else
        sceVu0ApplyMatrix(clip, fslm, src);
#endif

        if (PartsDeformClipHasUsableW(clip))
        {
            float inv_w = 1.0f / clip[3];
            src_uv[i][0] = clip[0] * inv_w * 0.5f + 0.5f;
            src_uv[i][1] = 0.5f - clip[1] * inv_w * 0.5f;

            if (!PartsDeformIsFinite(src_uv[i][0]) ||
                !PartsDeformIsFinite(src_uv[i][1]))
            {
                src_uv[i][0] = 0.0f;
                src_uv[i][1] = 0.0f;
            }
        }
        else
        {
            src_uv[i][0] = 0.0f;
            src_uv[i][1] = 0.0f;
        }
    }
#ifdef __vita__
    if (reusable)
    {
        memcpy(cache.fslm, fslm, sizeof(cache.fslm));
        memcpy(cache.gs, g_vu0_stq_matrix, sizeof(cache.gs));
        memcpy(cache.scale, scale, sizeof(scale));
        cache.valid = vt == cache.vt;
    }
#endif
}

typedef struct {
    u_int type;
    u_char rgba[4];
    float lscl;
    float tscl;
} EFRENZ;

typedef struct {
    int on[4];
    int flg[4];
    u_int flow;
    u_int cnt;
    u_int in;
    u_int keep;
    u_int out;
    u_int max;
    float *vol;
} EFF_PARTSBLUR;

#define PI 3.1415927f
#define PI2 6.2831855f

#define DISP_WIDTH 640
#define DISP_HEIGHT 448

static int p_dbg_flg = 0;
static float pdyoff0 = 1.0f;
static float pdyoff1 = 0.0f;
static float pdxoff = 0.0f;

static int init_pdef2;

static EFF_PARTSBLUR eff_partsblur;

void SetVURand(float x)
{
    g_vu0_r = 0x3f800000 | (*(u32*)&x & 0x7fffff);
}

void InitEffectObj()
{
    int i;

    for (i = 0; i < 8; i++)
    {
        efi[i].use = 0;
        efi[i].pass = 0;
    }

    for (i = 0; i < 4; i++)
    {
        eff_partsblur.on[i] = 0;
        eff_partsblur.flg[i] = 0;
    }

    eff_partsblur.flow = 3;
    eff_partsblur.cnt = 0;
    eff_partsblur.in = 0;
    eff_partsblur.keep = 0;
    eff_partsblur.out = 0;
    eff_partsblur.max = 0;
    eff_partsblur.vol = NULL;

    init_pdef2 = 1;
}

void InitEffectObjEF()
{
    int i;

    for (i = 0; i < 8; i++)
    {
        if (efi[i].use == 1 && efi[i].pass == 0)
        {
            efi[i].use = 0;
        }

        efi[i].pass = 0;
    }
}

void SetPartsBlurSW(int sw)
{
    return;
}

void SetPartsBlur1Sub(u_char alp)
{
    return;
}

void SetPartsBlur1(u_char alp)
{
    return;
}

void SetPartsBlur2()
{
    return;
}

void RunPartsBlur()
{
    return;
}

void CallPartsBlur2(int no, int in, int keep, int out, u_char alp)
{
    return;
}

void CallPartsBlur4(int no, float *vol)
{
    return;
}

void ResetPartsBlur()
{
    return;
}

void* CallPartsDeform2(int type, float scale, void *pos, u_int in, u_int keep, u_int out)
{
    return SetPartsDeformEffect(4, type, 100, scale, scale, pos, in, keep, out, nullptr, nullptr, nullptr, nullptr);
}

void* CallPartsDeform3(int type, float scale, void *pos, u_int in, u_int keep, u_int out, int alp)
{
    return SetPartsDeformEffect(4, type, alp, scale, scale, pos, in, keep, out, nullptr, nullptr, nullptr, nullptr);
}

void* CallPartsDeform3_2(int type, float sclx, float scly, void *pos, u_int in, u_int keep, u_int out, int alp)
{
    return SetPartsDeformEffect(4, type, alp, sclx, scly, pos, in, keep, out, nullptr, nullptr, nullptr, nullptr);
}

void* CallPartsDeform4(int type, float scale, void *pos, float *vol)
{
    return SetPartsDeformEffect(2, type, 0x80, scale, scale, pos, 0, 0, 0, vol, nullptr, nullptr, nullptr);
}

void* CallPartsDeform5(int type, float sclx, float scly, void *pos, float *vol)
{
    return SetPartsDeformEffect(2, type, 0x80, sclx, scly, pos, 0, 0, 0, vol, nullptr, nullptr, nullptr);
}

// Both grid emitters return here before a screen copy, UV lookup or draw.
// Preserve the unsigned upper bounds (negative projected integers reject).
static bool PartsDeformRejected(sceVu0FMATRIX wlm, sceVu0FMATRIX slm, sceVu0FVECTOR vpos, float rot_y)
{
    sceVu0FVECTOR origin = {0, 0, 0, 1};
    sceVu0IVECTOR p;
    sceVu0UnitMatrix(wlm);
    wlm[0][0] = wlm[1][1] = wlm[2][2] = 25.0f;
    sceVu0RotMatrixY(wlm, wlm, rot_y);
    sceVu0TransMatrix(wlm, wlm, vpos);
    sceVu0MulMatrix(slm, SgWSMtx, wlm);
    sceVu0RotTransPers(p, slm, origin, 0);
    return unsigned(p[0]) < 0x300u || unsigned(p[0]) > 0xfd00u ||
           unsigned(p[1]) < 0x300u || unsigned(p[1]) > 0xfd00u ||
           !p[2] || unsigned(p[2]) > 0x0fffffffu;
}

#ifdef MIKUPAN_USE_GXM_BACKEND
bool FinderRejectsEntireDeform(const EFFECT_CONT &ec)
{
    // DrawRareEne can rewrite the shared type 21 position before EffectZSort.
    if (!ec.pnt[0] || ec.dat.uc8[2] == 21) return false;
    sceVu0FVECTOR pos;
    Vu0CopyVector(pos, static_cast<float *>(ec.pnt[0]));
    for (float v : pos) if (!std::isfinite(v)) return false;
    float pitch, yaw;
    Get2PosRot(camera.p, camera.i, &pitch, &yaw);
    if (!std::isfinite(yaw) || !std::isfinite(pitch)) return false;
    sceVu0FMATRIX world, screen;
    if (!PartsDeformRejected(world, screen, pos, yaw)) return false;
    // A non-finite intermediate or a singular projection is never evidence
    // of invisibility. An accepted centre vetoes even if outside the HUD.
    for (const auto &row : screen)
        for (float v : row) if (!std::isfinite(v)) return false;
    const float w=screen[3][3];
    if (w==0 || !std::isfinite(1.f/w)) return false;
    for (int i=0;i<3;++i)
        if (!std::isfinite(screen[3][i]*(1.f/w))) return false;
    return true;
}
#endif

void SetPartsDeform(EFFECT_CONT *ec)
{
#ifdef __vita__
    // Type 21 is the rare ghost's distortion overlay.
    if (ec->dat.uc8[2] == 21 && MikuPan_VitaFinderDiagSkip(MIKUPAN_FINDER_SKIP_GHOST))
        return;
#endif
    if (MikuPan_DisablePartsDeformEnabled())
    {
        ResetEffects(ec);
        return;
    }

    if (MikuPan_ScreenCopyConsoleLogEnabled())
    {
        info_log("[PARTS DEFORM] frame=%u type=%u fl=%u max=%u scale=(%.3f %.3f) flow=%u cnt=%u",
                 sys_wrk.count, ec->dat.uc8[2], ec->dat.uc8[1], ec->max,
                 (double)ec->dat.fl32[2], (double)ec->dat.fl32[3],
                 ec->flow, ec->cnt);
    }

    int ef;
    int n0;
    int sbj;
    int page;
    float sp;
    float rt;
    float vol;
    float tr;

    n0 = (u_int)ec->dat.uc8[2];

    sbj = n0 % 10;
    page = n0 / 10;

    ef = 0;

    if (n0 == 24)
    {
        // ??
    }
    else if (n0 == 25)
    {
        // ??
    }
    else
    {
        if (ec->dat.uc8[1] & 4)
        {
            switch (ec->flow)
            {
            case 0:
                if (stop_effects == 0)
                {
                    ec->cnt = ec->cnt + 1;
                }

                if (ec->in)
                {
                    ef = (int)((ec->cnt * ec->max) / (float)ec->in);
                }

                if (ec->in <= ec->cnt)
                {
                    ec->flow = ec->keep == 0 ? (ec->out != 0 ? 2 : 3) : 1;
                    ec->cnt = 0;
                }
            break;
            case 1:
                if (stop_effects == 0)
                {
                    ec->cnt++;
                }
                ef = ec->max;

                if (ec->cnt >= ec->keep)
                {
                    ec->cnt = 0;
                    ec->flow = ec->out != 0 ? 2 : 3;
                }
            break;
            case 2:
                if (stop_effects == 0)
                {
                    ec->cnt++;
                }

                if (ec->out != 0)
                {
                    ef = ec->max - (int)((ec->cnt * ec->max) / (float)ec->out);
                }
                if (ec->out <= ec->cnt)
                {
                    ec->cnt = 0;
                    ec->flow = 3;
                }
            break;
            case 3:
                ec->flow = 4;
                ResetEffects(ec);
            return;
            }
        }
        else
        {
            if (ec->pnt[1] != NULL)
            {
                ef = *(float *)ec->pnt[1];
            }
            else
            {
                ef = ec->max;
            }
        }
    }

    sp = 1.0f;

    if (ec->pnt[2] != NULL)
    {
        sp = *(float *)ec->pnt[2];
    }

    rt = 1.0f;

    if (ec->pnt[4] != NULL)
    {
        rt = *(float *)ec->pnt[4];
    }

    if (ec->pnt[5] != NULL)
    {
        tr = 2.0f - *(float *)ec->pnt[5];
    }
    else
    {
        tr = 1.0f;
    }

    vol = (float)ef / 100.0f;

    if (page == 2)
    {
        if (sbj == 5)
        {
            ResetEffects(ec);
        }
        else if (sbj == 4)
        {
            ResetEffects(ec);
        }
        else
        {
            ec->dat.uc8[4] = SubPartsDeform2(ec, ec->dat.uc8[4], page, sbj, ec->dat.fl32[2], ec->dat.fl32[3], vol, 1, sp, rt, tr);
        }
    }
    else
    {
        ec->dat.uc8[4] = SubPartsDeform1(ec, ec->dat.uc8[4], page, sbj, ec->dat.fl32[2], ec->dat.fl32[3], vol, 1, sp, rt, tr);
    }

    if (ec->dat.uc8[1] & 1)
    {
        ResetEffects(ec);
    }
}

int CalcPartsDeformXYZ(sceVu0IVECTOR vi, sceVu0FVECTOR vf)
{
    int ret = 0;

    //asm __volatile__(
    //    "lqc2       $vf12, 0x0(%0)\n"
    //    "vmulax.xyzw ACC, $vf4, $vf12x\n"
    //    "vmadday.xyzw ACC, $vf5, $vf12y\n"
    //    "vmaddaz.xyzw ACC, $vf6, $vf12z\n"
    //    "vmaddw.xyzw $vf13, $vf7, $vf0w\n"
    //    "vmulax.xyzw ACC, $vf8, $vf12x\n"
    //    "vmadday.xyzw ACC, $vf9, $vf12y\n"
    //    "vmaddaz.xyzw ACC, $vf10, $vf12z\n"
    //    "vmaddw.xyzw $vf14, $vf11, $vf0w\n"
    //    "vdiv       Q, $vf0w, $vf13w\n"
    //    "vnop\n"
    //    "vnop\n"
    //    "vclipw.xyz $vf14, $vf14w\n"
    //    "vnop\n"
    //    "vnop\n"
    //    "vnop\n"
    //    "vwaitq\n"
    //    "vmulq.xyz  $vf13, $vf13, Q\n"
    //    "vnop\n"
    //    "vftoi4.xy  $vf13, $vf13\n"
    //    "vnop\n"
    //    "vftoi0.z   $vf13, $vf13\n"
    //    "vnop\n"
    //    "sqc2       $vf13, 0x0(%1)\n"
    //    "cfc2       $2, $vi18\n"
    //    : :"r"(vf),"r"(vi):"memory"
    //);

    return ret;
}

#ifdef __vita__
// First-use numbering of the uncut 17x17 grid. The first strip alternates
// the first two rows, then each new strip only introduces its bottom row.
struct PartsGridIndices
{
    uint16_t indices[16 * 16 * 6];

    static constexpr int slot(int i)
    {
        return i < 17 ? i * 2 : i < 34 ? (i - 17) * 2 + 1 : i;
    }

    constexpr PartsGridIndices() : indices{}
    {
        int n = 0;
        for (int y = 0; y < 16; ++y)
            for (int x = 0; x < 16; ++x)
            {
                const int i = y * 17 + x;
                indices[n++] = slot(i);
                indices[n++] = slot(i + 17);
                indices[n++] = slot(i + 1);
                indices[n++] = slot(i + 17);
                indices[n++] = slot(i + 1);
                indices[n++] = slot(i + 18);
            }
    }
};
#endif

static inline void WritePartsVertex(float *v, const float *uv, const float *ndc, float alpha)
{
    v[0] = uv[0];
    v[1] = uv[1];
    v[2] = v[3] = 0.0f;
    v[4] = v[5] = v[6] = 1.0f;
    v[7] = alpha;
    v[8] = ndc[0];
    v[9] = ndc[1];
    v[10] = ndc[2];
    v[11] = 1.0f;
}

static inline bool PartsDeformNeedsProjection(float aprate)
{
#ifdef __vita__
    // A hidden draw has no consumer. A fully transparent grid blends
    // normally without writing depth, so it leaves the target unchanged.
    return !mikupan_hidden_game_tick && aprate != 0.0f;
#else
    (void)aprate;
    return true;
#endif
}

#if defined(__vita__) && defined(MIKUPAN_VITA_QA)
void Ig2NotePartsGrid();
#endif

static void PrepareGhostGrid(int stride, int count, float (*uv)[2], float (*ndc)[3],
                             const int *clipped)
{
    // The enemy scripts use unit texture scale. Keep the projected sheet
    // intact and invert its displacement, bounded by half a grid cell.
    const int center = count / 2;
    // Clipped UVs are placeholders and cannot measure a projected cell.
    const float du = center + 1 < count && !clipped[center] && !clipped[center + 1]
        ? fabsf(uv[center + 1][0] - uv[center][0]) : 0.0f;
    const float dv = center + stride < count && !clipped[center] && !clipped[center + stride]
        ? fabsf(uv[center + stride][1] - uv[center][1]) : 0.0f;
    for (int i = 0; i < count; ++i)
    {
        if (clipped[i]) continue;
        const float x = 2.0f * uv[i][0] - 1.0f;
        const float y = 1.0f - 2.0f * uv[i][1];
        const float dx = x - ndc[i][0];
        const float dy = ndc[i][1] - y;
        uv[i][0] += 0.5f * dx * du / fmaxf(du + fabsf(dx), 1e-6f);
        uv[i][1] += 0.5f * dy * dv / fmaxf(dv + fabsf(dy), 1e-6f);
        ndc[i][0] = x;
        ndc[i][1] = y;
    }
}

// Binomial spread, separable with zero outside the sheet. The fire has equal R and G.
static void FilterGhostLight(int stride, int count, const float (*light)[3], float (*soft)[2])
{
    constexpr float kernel[] = {1, 4, 6, 4, 1};
    float row[289][2];
    for (int start = 0; start < count; start += stride)
    {
        const int end = start + stride < count ? start + stride : count;
        for (int i = start; i < end;)
        {
#if PARTS_GRID_NEON
            // Each lane owns one output and sees the five taps left to right.
            if (i >= start + 2 && i + 5 < end)
            {
                float32x4x2_t sums = {};
                for (int dx = -2; dx <= 2; ++dx)
                {
                    const auto rgb = vld3q_f32(light[i + dx]);
                    const float w = kernel[dx + 2];
                    sums.val[0] = vaddq_f32(sums.val[0], vmulq_n_f32(rgb.val[0], w));
                    sums.val[1] = vaddq_f32(sums.val[1], vmulq_n_f32(rgb.val[2], w));
                }
                vst2q_f32(row[i], sums);
                i += 4;
                continue;
            }
#endif
            float red = 0, blue = 0;
            for (int dx = -2; dx <= 2; ++dx)
            {
                if (i + dx < start || i + dx >= end) continue;
                red += kernel[dx + 2] * light[i + dx][0];
                blue += kernel[dx + 2] * light[i + dx][2];
            }
            row[i][0] = red;
            row[i][1] = blue;
            ++i;
        }
    }

    for (int i = 0; i < count;)
    {
#if PARTS_GRID_NEON
        // Vertical neighbours remain a fixed stride apart across row
        // boundaries. Leave the top, bottom and final lanes to scalar code.
        if (i >= 2 * stride && i + 3 + 2 * stride < count)
        {
            auto sums = vld2q_f32(soft[i]);
            for (int dy = -2; dy <= 2; ++dy)
            {
                const auto pair = vld2q_f32(row[i + dy * stride]);
                const float w = kernel[dy + 2] / 256.0f;
                sums.val[0] = vaddq_f32(sums.val[0], vmulq_n_f32(pair.val[0], w));
                sums.val[1] = vaddq_f32(sums.val[1], vmulq_n_f32(pair.val[1], w));
            }
            vst2q_f32(soft[i], sums);
            i += 4;
            continue;
        }
#endif
        for (int dy = -2; dy <= 2; ++dy)
        {
            const int j = i + dy * stride;
            if (j < 0 || j >= count) continue;
            const float w = kernel[dy + 2] / 256.0f;
            soft[i][0] += w * row[j][0];
            soft[i][1] += w * row[j][1];
        }
        ++i;
    }
}

void MakePartsDeformPacket(int pnumw, int pnumh, sceVu0FVECTOR *vt, sceVu0FMATRIX wlm, sceVu0FVECTOR *stq, float (*src_uv)[2], u_char *use_alpha, float aprate, u_long tex0, const EFFECT_CONT *deform)
{
    int i;
    int j;
    int k;
    int l;
    int m;
    int bak;
    u_long *plong;
    u_int *pint;
    Q_WORDDATA *ppbuf;
    int clip[289];
    sceVu0IVECTOR vtiw[289];
    sceVu0IVECTOR colvec;
    sceVu0FMATRIX slm;

    /* Also fills the shared work_matrix_0/1, so it stays on every target. */
    _SetMulMatrixBB(SgWSMtx, SgCMtx, wlm);

    if (!PartsDeformNeedsProjection(aprate))
    {
        return;
    }

    m = pnumh * (pnumw + 1);

#ifndef __vita__
    for (i = 0; i <  (pnumw + 1) * (pnumh + 1); i++)
    {
        clip[i] = CalcPartsDeformXYZ(vtiw[i], vt[i]) & 0x3f;
    }

    bak = ndpkt;

    ppbuf = Get2DPacketBufferAddress();

    ppbuf[0].ul128 = u_long128_from_u64(0);

    ppbuf[1].ul64[0] = SCE_GIF_SET_TAG(7, SCE_GS_TRUE, SCE_GS_FALSE, 0, SCE_GIF_PACKED, 1);
    ppbuf[1].ul64[1] = SCE_GIF_PACKED_AD;

    ppbuf[2].ul64[0] = 0;
    ppbuf[2].ul64[1] = SCE_GS_TEXFLUSH;

    ppbuf[3].ul64[0] = tex0;
    ppbuf[3].ul64[1] = SCE_GS_TEX0_1;

    ppbuf[4].ul64[0] = SCE_GS_SET_TEX1_1(1, 0, SCE_GS_LINEAR, SCE_GS_LINEAR_MIPMAP_LINEAR, 0, 0, 0);
    ppbuf[4].ul64[1] = SCE_GS_TEX1_1;

    ppbuf[5].ul64[0] = SCE_GS_SET_ZBUF_1(0x8c, SCE_GS_PSMCT24, 1);
    ppbuf[5].ul64[1] = SCE_GS_ZBUF_1;

    ppbuf[6].ul64[0] = SCE_GS_SET_ALPHA_1(SCE_GS_ALPHA_CS, SCE_GS_ALPHA_CD, SCE_GS_ALPHA_AS, SCE_GS_ALPHA_CD, 0);
    ppbuf[6].ul64[1] = SCE_GS_ALPHA_1;

    ppbuf[7].ul64[0] = SCE_GS_SET_TEST_1(1, SCE_GS_ALPHA_GREATER, 0, SCE_GS_AFAIL_KEEP, 0, 0, 1, SCE_GS_DEPTH_GEQUAL);
    ppbuf[7].ul64[1] = SCE_GS_TEST_1;

    ppbuf[8].ul64[0] = SCE_GS_SET_CLAMP_1(SCE_GS_CLAMP, SCE_GS_CLAMP, 0, 0, 0, 0);
    ppbuf[8].ul64[1] = SCE_GS_CLAMP_1;

    ppbuf[9].ul64[0] = SCE_GIF_SET_TAG(1, SCE_GS_TRUE, SCE_GS_TRUE, 0, SCE_GIF_REGLIST, 2);
    ppbuf[9].ul64[1] = 0 \
        | SCE_GS_PRIM << (4 * 0)
        | 0x0F        << (4 * 1);

    ppbuf[10].ul64[0] = SCE_GS_SET_PRIM(SCE_GS_PRIM_TRISTRIP, 1, 1, 0, 1, 0, 0, 0, 0);
    ppbuf[10].ul64[1] = 0;

    ppbuf += 11;

    for (i = 0; i < m; i++)
    {
        j = i + pnumw + 1;

        if (i % (pnumw + 1) == 0)
        {
            ppbuf[0].ul64[1] = 0 \
                | SCE_GS_ST    << (4 * 0)
                | SCE_GS_RGBAQ << (4 * 1)
                | SCE_GS_XYZF3 << (4 * 2)
                | SCE_GS_ST    << (4 * 3)
                | SCE_GS_RGBAQ << (4 * 4)
                | SCE_GS_XYZF3 << (4 * 5);
        }
        else
        {
            k = clip[i - 1] + clip[i + pnumw] + clip[i];
            l = clip[i + pnumw] + clip[i] + clip[j];

            if (k + l == 0) // k == 0 && l == 0
            {
                ppbuf[0].ul64[1] = 0 \
                    | SCE_GS_ST    << (4 * 0)
                    | SCE_GS_RGBAQ << (4 * 1)
                    | SCE_GS_XYZF2 << (4 * 2)
                    | SCE_GS_ST    << (4 * 3)
                    | SCE_GS_RGBAQ << (4 * 4)
                    | SCE_GS_XYZF2 << (4 * 5);
            }
            else if (k != 0 && l != 0)
            {
                ppbuf[0].ul64[1] = 0 \
                    | SCE_GS_ST    << (4 * 0)
                    | SCE_GS_RGBAQ << (4 * 1)
                    | SCE_GS_XYZF3 << (4 * 2)
                    | SCE_GS_ST    << (4 * 3)
                    | SCE_GS_RGBAQ << (4 * 4)
                    | SCE_GS_XYZF3 << (4 * 5);
            }
            else if (k != 0 && l == 0)
            {
                ppbuf[0].ul64[1] = 0 \
                    | SCE_GS_ST    << (4 * 0)
                    | SCE_GS_RGBAQ << (4 * 1)
                    | SCE_GS_XYZF3 << (4 * 2)
                    | SCE_GS_ST    << (4 * 3)
                    | SCE_GS_RGBAQ << (4 * 4)
                    | SCE_GS_XYZF2 << (4 * 5);
            }
            else if (k == 0 && l != 0)
            {
                ppbuf[0].ul64[1] = 0 \
                    | SCE_GS_ST    << (4 * 0)
                    | SCE_GS_RGBAQ << (4 * 1)
                    | SCE_GS_XYZF2 << (4 * 2)
                    | SCE_GS_ST    << (4 * 3)
                    | SCE_GS_RGBAQ << (4 * 4)
                    | SCE_GS_XYZF3 << (4 * 5);
            }
            else
            {
                continue;
            }
        }

        ppbuf[0].ul64[0] = SCE_GIF_SET_TAG(1, SCE_GS_TRUE, SCE_GS_TRUE, 0, SCE_GIF_REGLIST, 6);

        plong = ppbuf[1].ul64;
        pint = ppbuf[1].ui32;

        pint[0] = ((u_int *)stq[i])[0];
        pint[1] = ((u_int *)stq[i])[1];

        plong[1] = SCE_GS_SET_RGBAQ(0x80, 0x80, 0x80, (u_char)(use_alpha[i] * aprate), ((u_int *)stq[i])[2]);
        plong[2] = SCE_GS_SET_XYZF(vtiw[i][0], vtiw[i][1], vtiw[i][2], 0);

        pint[6] = ((u_int *)stq[j])[0];
        pint[7] = ((u_int *)stq[j])[1];

        plong[4] = SCE_GS_SET_RGBAQ(0x80, 0x80, 0x80, (u_char)(use_alpha[j] * aprate), ((u_int *)stq[j])[2]);
        plong[5] = SCE_GS_SET_XYZF(vtiw[j][0], vtiw[j][1], vtiw[j][2], 0);

        ppbuf += 4;
    }

    Set2DPacketBufferAddress(ppbuf);

    pbuf[bak].ui32[0] = ndpkt + DMAend - bak - 1;
#else
    /* The GS packet above is never sent on Vita (sceDmaSend is a no-op) and
     * CalcPartsDeformXYZ is a stub, so skip building it. Only the GL path
     * below draws. */
    (void)bak; (void)plong; (void)pint; (void)ppbuf; (void)clip; (void)vtiw;
#endif

    /* -------------------------------------------------------------------
     * GL rendering path
     *
     * The PS2 tristrip iterates m = pnumh*(pnumw+1) pairs.  Each pair
     * (i, j=i+17) represents a vertex from row r and row r+1 at the same
     * column c.  When i%17==0 the strip restarts (no triangle emitted).
     * Otherwise two triangles share the four corners of a grid cell:
     *
     *   TL = vt[i-1]     (row r,   col c-1)
     *   BL = vt[i+pnumw] (row r+1, col c-1)   (== vt[j-1])
     *   TR = vt[i]       (row r,   col c)
     *   BR = vt[j]       (row r+1, col c)
     *
     * Triangle k : TL, BL, TR   (upper-left half)
     * Triangle l : BL, TR, BR   (lower-right half)
     *
     * Screen-copy deformation path. The source UVs were generated from the
     * undeformed grid using the GL camera, while the XYZ position is generated
     * from the deformed grid. Keeping both in GL screen space avoids mixing
     * PS2 GS coordinates with widescreen GL projection.
     *
     * Ghosts use UV.zw for filtered fan weights and RGB for local weights.
     * ------------------------------------------------------------------- */
    {
        /* Max grid: 17×17 = 289 vertices; max triangles: 16×16×2 = 512. */
        #define PARTS_DEFORM_MAX_TRI_VERTS (16 * 16 * 2 * 3)
        /* Indexed: each grid vertex the triangles use is written once (at
         * most 289), and the triangle list indexes it. Grid vertices carry
         * one UV, alpha and position whichever cell uses them, so this
         * draws the same triangles, in the same order and with the same
         * corner order, as the expanded list. Unused vertices stay out of
         * the buffer, so the screen-copy box and alpha tests see the same
         * vertex values as before. */
        static float render_buffer[289][12];
        static uint16_t render_indices[PARTS_DEFORM_MAX_TRI_VERTS];
        static int vert_slot[289];
        int out = 0;
        int out_verts = 0;

        /* aprate is 0 when the camera is within 100 units of the effect: every
         * vertex alpha is then 0 and the draw (no depth write, normal blend)
         * leaves the target unchanged, so skip it and its screen copy. */
        if (aprate == 0.0f)
        {
            return;
        }

        sceVu0FMATRIX fslm;
        sceVu0MulMatrix(fslm, *(sceVu0FMATRIX*)MikuPan_GetWorldClipView(), wlm);

        int total = (pnumw + 1) * (pnumh + 1);
        static float gl_ndc[289][3];   /* NDC (x,y,z) after perspective div */
        static int gl_clip[289];
#ifdef __vita__
        // The two internal callers have already simulated the displacement.
        // Defer all source UV/Q work until the final grid might be visible.
        auto &cache = s_parts_source;
        const bool source_grid = total == 289 && stq == cache.stq && src_uv == cache.uv;
        if (source_grid)
        {
#if PARTS_GRID_NEON
            if (PartsGridOutside(vt, fslm))
                return;
#endif
            CalcPartsDeformSourceUV(src_uv, stq, total, cache.vt, fslm, g_vu0_stq_params[0][2]);
        }

        // A unit-scaled, undisplaced grid can reuse its source clip vectors.
        const bool same_grid = total == 289 && cache.valid && cache.scale[0] == 1.0f &&
            memcmp(cache.fslm, fslm, sizeof(fslm)) == 0 &&
            memcmp(cache.vt, vt, sizeof(cache.vt)) == 0;
        bool full = pnumw == 16 && pnumh == 16;
        const bool all_q_valid = source_grid && cache.all_q_valid;
#else
        constexpr bool all_q_valid = false;
#endif
#if PARTS_GRID_NEON
        PartsMat4Neon neon_fslm;
        if (!same_grid)
            PartsMat4NeonLoad(&neon_fslm, fslm);
#endif

        for (i = 0; i < total; i++)
        {
            sceVu0FVECTOR clip;
#ifdef __vita__
            if (same_grid)
                memcpy(clip, cache.clip[i], sizeof(clip));
#if PARTS_GRID_NEON
            else
                PartsMat4NeonMulV(&neon_fslm, vt[i], clip);
#else
            else
                glm_mat4_mulv(fslm, vt[i], clip);
#endif
#else
            sceVu0ApplyMatrix(clip, fslm, vt[i]);
#endif

            gl_clip[i] = 0;

            if (PartsDeformClipToNDC(gl_ndc[i], clip) &&
                (all_q_valid || (PartsDeformIsFinite(stq[i][2]) && stq[i][2] > 0.00000001f)))
            {
                continue;
            }

            gl_clip[i] = 1;
#ifdef __vita__
            full = false;
#endif
            gl_ndc[i][0] = gl_ndc[i][1] = gl_ndc[i][2] = 0.0f;
        }

        // Never warp cache.uv in place. Consecutive sheets can share its projection.
        static float warped[289][2], light[289][3], soft[289][2];
        bool ghost = false;
#ifdef __vita__
        bool use_light = (MikuPan_VitaFinderSkipMask & MIKUPAN_SKIP_ACTOR_GRID) != 0;
#else
        bool use_light = true;
#endif
        for (const auto& enemy : ene_wrk)
        {
            const bool primary = deform->pnt[1] == &enemy.d_pd;
            if (!primary && deform->pnt[1] != &enemy.d_pd2)
                continue;

            // BJob00C typically selects type 23 (live), BJob014 type 19
            // (history). Wait for a matching field before drawing a trail.
            ghost = true;
            memcpy(warped, src_uv, total * sizeof(warped[0]));
            src_uv = warped;
            PrepareGhostGrid(pnumw + 1, total, src_uv, gl_ndc, gl_clip);
            const auto *fire = static_cast<const EFFECT_CONT *>(enemy.nee);
            const bool lit = primary && fire && fire->dat.uc8[0] == EF_ENEFIRE &&
                fire->pnt[1] == &enemy.nee_col && enemy.nee_rate > 0.0f &&
                !efcnt[EF_NEGA].dat.uc8[0];
            use_light |= lit;
            if (use_light)
            {
                memset(light, 0, total * sizeof(light[0]));
                memset(soft, 0, total * sizeof(soft[0]));
            }
            if (lit)
            {
                SampleEnemyFire(fire, src_uv, light, total);
                FilterGhostLight(pnumw + 1, total, light, soft);
            }
            break;
        }

        const auto write_vertex = [&](float *v, int idx) {
            const float alpha = use_alpha[idx] * aprate;
            WritePartsVertex(v, src_uv[idx], gl_ndc[idx], alpha / 128.0f);
            if (!ghost) return;
            if (use_light)
            {
                v[2] = soft[idx][0];
                v[3] = soft[idx][1];
                v[4] = light[idx][0];
                v[5] = light[idx][1];
                v[6] = light[idx][2];
            }
            else
                v[4] = v[5] = v[6] = 0.0f; // WritePartsVertex already zeroed 2 and 3.
            v[7] = (u_char)alpha / 128.0f;
        };

#ifdef __vita__
        if (full)
        {
            static constexpr PartsGridIndices grid;
            for (i = 0; i < 289; ++i)
                write_vertex(render_buffer[PartsGridIndices::slot(i)], i);
#if defined(__vita__) && defined(MIKUPAN_VITA_QA)
            Ig2NotePartsGrid();
#endif
            MikuPan_RenderScreenCopyTriangles3DSTQIndexed(
                (sceGsTex0 *)&tex0, &render_buffer[0][0], 289, grid.indices,
                16 * 16 * 6, MIKUPAN_DEPTH_LEQUAL,
                MIKUPAN_SCREEN_COPY_REASON_PARTS_DEFORM, ghost);
            return;
        }
#endif

        for (i = 0; i < total; i++)
        {
            vert_slot[i] = -1;
        }

/* Append grid vertex idx to the triangle list, writing it into the
 * render_buffer (UV4_COLOUR4_POSITION4) the first time it is used. */
#define WRITE_VERT(idx)                                                   \
    do {                                                                  \
        int _s = vert_slot[(idx)];                                        \
        if (_s >= 0)                                                      \
        {                                                                 \
            render_indices[out++] = (uint16_t)_s;                         \
            break;                                                        \
        }                                                                 \
        _s = out_verts++;                                                 \
        vert_slot[(idx)] = _s;                                            \
        render_indices[out++] = (uint16_t)_s;                             \
        write_vertex(render_buffer[_s], (idx));                            \
    } while(0)

        // Start at column one of each strip. Width is a runtime parameter
        // here, so testing i % (pnumw + 1) used a division helper per pair.
        for (int row = 0; row < m && out + 6 <= PARTS_DEFORM_MAX_TRI_VERTS; row += pnumw + 1)
        {
            for (i = row + 1; i <= row + pnumw && out + 6 <= PARTS_DEFORM_MAX_TRI_VERTS; ++i)
            {
                j = i + pnumw + 1;
                k = gl_clip[i - 1] + gl_clip[i + pnumw] + gl_clip[i]; /* TL + BL + TR */
                l = gl_clip[i + pnumw] + gl_clip[i] + gl_clip[j];     /* BL + TR + BR */

                /* Triangle k: TL (i-1), BL (i+pnumw), TR (i) */
                if (k == 0)
                {
                    WRITE_VERT(i - 1);
                    WRITE_VERT(i + pnumw);
                    WRITE_VERT(i);
                }

                /* Triangle l: BL (i+pnumw), TR (i), BR (j) */
                if (l == 0)
                {
                    WRITE_VERT(i + pnumw);
                    WRITE_VERT(i);
                    WRITE_VERT(j);
                }
            }
        }

#undef WRITE_VERT

        if (out > 0)
        {
#if defined(__vita__) && defined(MIKUPAN_VITA_QA)
            Ig2NotePartsGrid();
#endif
            MikuPan_RenderScreenCopyTriangles3DSTQIndexed(
                (sceGsTex0 *)&tex0,
                &render_buffer[0][0],
                out_verts,
                render_indices,
                out,
                MIKUPAN_DEPTH_LEQUAL,
                MIKUPAN_SCREEN_COPY_REASON_PARTS_DEFORM, ghost);
        }
        #undef PARTS_DEFORM_MAX_TRI_VERTS
    }
}

u_char SubPartsDeform1(EFFECT_CONT *ec, u_char num, int page, int sbj, float sclx, float scly, float vol, int fl, float spd, float rate, float trate)
{
    #include "data/alpha1.h" // u_char alpha1[289];
    #include "data/alpha2.h" // u_char alpha2[289];
    EFFINFO2 *pefi;
    u_char ret_num;
    int i;
    int j;
    int k;
    int n;
    int vnumw;
    int vnumh;
    int pnumw;
    int pnumh;
    int wix;
    int wiy;
    float l;
    float lw;
    float fw;
    float cntw;
    float cnth;
    float rad;
    float ss;
    float cc;
    float fx;
    float fy;
    float fz;
    float rot_x;
    float rot_y;
    float f1;
    float f2;
    float f3;
    float f4;
    float xx;
    float yy;
    sceVu0FVECTOR stqparam[3];
    u_long tex0;
    sceVu0FVECTOR vt[289];
#ifdef __vita__
    // Used synchronously up to MakePartsDeformPacket. Keep projection
    // output in the cache rather than copying 6,936 bytes on each draw.
    auto &stq = s_parts_source.stq;
    auto &src_uv = s_parts_source.uv;
#else
    sceVu0FVECTOR stq[289];
    float src_uv[289][2];
#endif
    sceVu0FVECTOR vpos;
    sceVu0FVECTOR pos = { 25000.0f, -800.0f, 6500.0f, 1.0f };
    sceVu0FMATRIX slm;
    sceVu0FMATRIX wlm;
    float add;
    float wfw;
    float wfh;
    float ml;
    float aprate;
    float r;
    static float r2 = 0.0f;
    static float renz = 1.0f;
    static int passflg[10] = {0};
    static float passcnt[10] = {0};
    float sclx2;
    float scly2;

    sclx2 = sclx * 2;
    scly2 = scly * 2;

    vnumw = 17;
    vnumh = 17;
    pnumw = 16;
    pnumh = 16;

    ml = 0.0f;
    add = 6.0f;

    cntw = ((pnumw / 2) % vnumw) * sclx2;
    cnth = ((pnumh / 2) % vnumw) * scly2;

    if (num == 0xff)
    {
        num = 0;

        i = 0;
        j = 0;
        ret_num = 0xff;

        while (i < 8 && j == 0)
        {

            if (efi[i].use == 0)
            {
                efi[i].use = 1;
                pefi = &efi[i];
                ret_num = i;
                j = 1;
            }

            i++;
        }

        if (ret_num == 0xff)
        {
            return 0xff;
        }

        r2 = 0;

        switch (sbj)
        {
        case 0:
        break;
        case 4:
        case 5:
            for (wiy = 0, i = 0; wiy < vnumh; wiy++)
            {
                for (wix = 0; wix < vnumw; wix++, i++)
                {

                    wfw = (float)wix * sclx2 - cntw;
                    wfh = (float)wiy * scly2 - cnth;

                    lw = SgSqrtf(wfw * wfw + wfh * wfh);

                    if (i == 0)
                    {
                        ml = lw;
                    }

                    l = (ml - lw);

                    pefi->ep[i].lng = (l * l) * 0.006f * rate;

                }
            }
        break;
        }
    }
    else
    {
        pefi = &efi[num];
        ret_num = num;
    }

    pefi->pass = 1;

    Get2PosRot(camera.p, camera.i, &rot_x, &rot_y);

    Vu0CopyVector(vpos, ec->pnt[0]);

    fx = (vpos[0] - camera.p[0]) * (vpos[0] - camera.p[0]);
    fy = (vpos[1] - camera.p[1]) * (vpos[1] - camera.p[1]);
    fz = (vpos[2] - camera.p[2]) * (vpos[2] - camera.p[2]);

    l = SgSqrtf(fx + fy + fz);

    if (l > 200.0f)
    {
        aprate = vol;
    }
    else
    {
        if (l < 100.0f) aprate = 0.0f;
        else aprate = ((l - 100.0f) * vol) / 100.0f;
    }

    if (PartsDeformRejected(wlm, slm, vpos, rot_y))
    {
        return (u_char)ret_num;
    }

    if (page == 0)
    {
        PartsDeformCopyLtoLDraw((sys_wrk.count & 1) * 0x8c0, 0x1a40);
        tex0 = SCE_GS_SET_TEX0_1(0x1a40, 10, SCE_GS_PSMCT32, 10, 8, 0, SCE_GS_MODULATE, 0, SCE_GS_PSMCT32, 0, 0, 1);
    }
    else
    {
        if (eff_blur_off == 0)
        {
            tex0 = SCE_GS_SET_TEX0_1((sys_wrk.count + 1 & 1) * 0x8c0, 10, SCE_GS_PSMCT32, 10, 8, 0, SCE_GS_MODULATE, 0, SCE_GS_PSMCT32, 0, 0, 1);
        }
        else
        {
            PartsDeformCopyLtoLDraw((sys_wrk.count & 1) * 0x8c0, 0x1a40);
            tex0 = SCE_GS_SET_TEX0_1(0x1a40, 10, SCE_GS_PSMCT32, 10, 8, 0, SCE_GS_MODULATE, 0, SCE_GS_PSMCT32, 0, 0, 1);
        }
    }

    f3 = sclx2 * 8.0f;
    f4 = scly2 * 8.0f;

    stqparam[0][0] = 1726.5f;
    stqparam[0][1] = 1936.0f - GetYOffsetf();
    stqparam[0][2] = trate;

    stqparam[1][0] = 0;
    stqparam[1][1] = 639.0f;
    stqparam[1][2] = 0;
    stqparam[1][3] = 223.0f;

    stqparam[2][0] = 1.0f / 1024.0f;
    stqparam[2][1] = 1.0f / 256.0f;
    stqparam[2][2] = 1.0;
    stqparam[2][3] = 1.0f / 16.0f;

    dummy1(slm);
    dummy2(stqparam);

    // Type 1 only uses the grid for drawing. Keep the one-time setup
    // above, phase/renz updates below and the shared VU matrices on both ticks.
    const int grid_rows = PartsDeformNeedsProjection(aprate) ? vnumh : 0;
    const int grid_vertices = vnumw * grid_rows;
    k = 0;

#ifdef __vita__
    if (grid_vertices > 0)
        PartsGridBase(vt, sclx2, scly2);
#else
    yy = -f4;

    for (j = 0; j < grid_rows; j++)
    {
        xx = -f3;

        for (i = 0; i < vnumw; i++)
        {
            vt[k][0] = xx;
            vt[k][1] = yy;
            vt[k][2] = 0.0f;
            vt[k][3] = 1.0f;

            xx += sclx2;
            k++;
        }
        yy += scly2;
    }

    if (grid_vertices > 0)
    {
        sceVu0FMATRIX fslm;
        sceVu0MulMatrix(fslm, *(sceVu0FMATRIX*)MikuPan_GetWorldClipView(), wlm);
        CalcPartsDeformSourceUV(src_uv, stq, grid_vertices, vt, fslm, trate);
    }
#endif

    if (ec->dat.uc8[1] & 1)
    {
        n = passflg[sbj] != sys_wrk.count;
        r = passcnt[sbj];
    }
    else
    {
        n = 1;
        r = ec->fw[0];
    }

    switch(sbj)
    {
    case 0:
    return ret_num;
    case 1: {
        float vtrate = rate * 0.8f;

        add = spd * 2;

        for (j = 0; j < grid_rows; ++j)
        {
            const float dy = SgSinfd(r + (float)(j * 30)) * vtrate;
            for (i = 0; i < vnumw; ++i)
                vt[j * vnumw + i][1] += dy;
        }

        if (stop_effects == 0 && n != 0)
        {
            r += add;
            r = 360.0f < r ? r - 360.0f : r;
        }
    } break;
    case 2: {
        float vtrate;

        add = spd * 4.0f;
        vtrate = rate * 3.0f;

        for (wiy = 0, i = 0; wiy < grid_rows; wiy++)
        {
            for (wix = 0; wix < vnumw; wix++, i++)
            {

                wfw = (float)wix * sclx2 - cntw;
                wfh = (float)wiy * scly2 - cnth;

                lw = SgSqrtf(wfw * wfw + wfh * wfh);

                if (i == 0)
                {
                    ml = lw;
                }

                l = (lw * 30.0f);

                vt[i][2] = SgSinfd(r + l) * (1.0f - lw / ml) * vtrate;

            }
        }

        if (stop_effects == 0 && n != 0)
        {
            r = r - add;
            r = r < -360.0f ? r + 360.0f : r;
        }
    } break;
    case 3: {
        float rr = SgSinfd(r) * 60.0f;

        add = spd * 0.2f;

        for (wiy = 0, i = 0; wiy < grid_rows; wiy++)
        {
            for (wix = 0; wix < vnumw; wix++, i++)
            {

                wfw = (float)wix * sclx2 - cntw;
                wfh = (float)wiy * scly2 - cnth;

                lw = SgSqrtf(wfw * wfw + wfh * wfh);

                if (i == 0)
                {
                    ml = lw;
                }

                l = (lw * 10.0f);

                ss = SgSinfd(rr * l) * (1.0f - lw / ml) * rate;

                vt[i][2] = ss;

            }
        }

        if (stop_effects == 0 && n != 0)
        {
            r += add;
            r = 360.0f < r ? r - 360.0f : r;
        }
    } break;
    case 4:
    case 5: {
        float rr = SgSinfd(r) * 60.0f;

        add = spd * 2.0f;

        f1 = sclx2 * 8.0f;
        f2 = scly2 * 8.0f;
#if PARTS_GRID_NEON
        // Only the interior twists. SgCosf uses sglib's pi constant,
        // which differs from the one used here to convert the angle.
        alignas(16) float waves[15 * 15 * 2];
        int wave = 0;
        for (int y = 1; y + 1 < grid_rows; ++y)
            for (int x = 1; x < 16; ++x)
            {
                const float a = ((rr * pefi->ep[y * 17 + x].lng) * PI) / 180.0f;
                waves[wave++] = a;
                waves[wave++] = a + 3.1415925f / 2.0f;
            }
        MikuPan_EffectSinGrid(waves, wave);
        wave = 0;
#endif

        for (wiy = 0, i = 0; wiy < grid_rows; wiy++)
        {
            for (wix = 0; wix < vnumw; wix++, i++)
            {

                f3 = (float)wix * sclx2;
                f4 = (float)wiy * scly2;

                wfw = f3 - cntw;
                wfh = f4 - cnth;

                l = pefi->ep[i].lng;

                if (wix != 0 && wix != pnumw && wiy != 0 && wiy != pnumh)
                {
#if PARTS_GRID_NEON
                    ss = waves[wave++];
                    cc = waves[wave++];
#else
                    rad = ((rr * l) * PI) / 180.0f;

                    ss = SgSinf(rad);
                    cc = SgCosf(rad);
#endif

                    vt[i][0] = (wfw * cc - wfh * ss + cntw) - f1;
                    vt[i][1] = (wfw * ss + wfh * cc + cnth) - f2;
                }
                else
                {
                    vt[i][0] = f3 - f1;
                    vt[i][1] = f4 - f2;
                }

            }
        }

        if (stop_effects == 0 && n != 0)
        {
            r += add;
            r = 180.0f < r ? r - 360.0f: r;
        }
    } break;
    case 6:
        fw = SgCosfd(r) * renz;
        for (wiy = 0, i = 0; wiy < grid_rows; wiy++)
        {
            for (wix = 0; wix < vnumw; wix++, i++)
            {

                f1 = (float)wix * sclx2;
                f4 = (float)wiy * scly2;

                wfw = f1 - cntw;
                wfh = f4 - cnth;

                lw = SgSqrtf((wfw * wfw) + (wfh * wfh));

                if (i == 0)
                {
                    ml = lw;
                }

                vt[i][0] = ((((1.0f - (lw / ml)) * fw) * wfw) + f1) - (sclx2 * 8.0f);
                vt[i][1] = ((((1.0f - (lw / ml)) * fw) * wfh) + f4) - (scly2 * 8.0f);

            }
        }

        fw = SgCosf((r * PI) / 180.0f) * renz;

        if (stop_effects == 0 && n != 0)
        {
            r += add;
            r = 360.0f < r ? r - 360.0f : r;
        }



        if (SgCosfd(r) * fw < 0.0f)
        {
            if (renz <= 0.02f)
            {
                renz = 0.0f;
            }
            else
            {
                renz *= 0.8f;
            }
        }
    break;
    case 7:
        for (wiy = 0, i = 0; wiy < grid_rows; wiy++)
        {
            for (wix = 0; wix < vnumw; wix++, i++)
            {

                wfw = (wix * sclx2) - cntw;
                wfh = (wiy * scly2) - cnth;

                lw = SgSqrtf(wfw * wfw + wfh * wfh);

                if (i == 0)
                {
                    ml = lw;
                }

                vt[i][0] = ((((1.0f - (lw / ml)) * wfw) * renz) + cntw) - (sclx2 * 8.0f);
                vt[i][1] = ((((1.0f - (lw / ml)) * wfh) * renz) + cnth) - (scly2 * 8.0f);

            }
        }
    break;
    case 8:
        for (wiy = 0, i = 0; wiy < grid_rows; wiy++)
        {
            for (wix = 0; wix < vnumw; wix++, i++)
            {

                wfw = (wix * sclx2) - cntw;
                wfh = (wiy * scly2) - cnth;

                lw = SgSqrtf(wfw * wfw + wfh * wfh);

                if (i == 0)
                {
                    ml = lw;
                }

                vt[i][0] = (((1.0f - ((lw / ml) * renz)) * wfw) + cntw) - (sclx2 * 8.0f);
                vt[i][1] = (((1.0f - ((lw / ml) * renz)) * wfh) + cnth) - (scly2 * 8.0f);

            }
        }
    break;
    }

    passflg[sbj] = (u_int)sys_wrk.count;

    if (ec->dat.uc8[1] & 1)
    {
        passcnt[sbj] = r;
    }
    else
    {
        ec->fw[0] = r;
    }

    /* Vita renders the grid directly; no DMA consumer exists for this
     * priority reservation or the packet it used to describe. */
#ifndef __vita__
    Reserve2DPacket(0x1000);
#endif

    MakePartsDeformPacket(pnumw, pnumh, vt, wlm, stq, src_uv,
                          page != 0 ? alpha2 : alpha1, aprate, tex0, ec);

    return ret_num;
}

u_char SubPartsDeform2(EFFECT_CONT *ec, u_char num, int page, int sbj, float sclx, float scly, float vol, int fl, float spd, float rate, float trate)
{
    #include "data/alpha.h" // u_char alpha[289];
    EFFPOS *pefp;
    EFFINFO2 *pefi;
    static EFFINFO2 pefi_once[3];
    u_char retnum = 0;
    int i;
    int j;
    int k;
    int vnumw;
    int vnumh;
    int pnumw;
    int pnumh;
    int wix;
    int wiy;
    float l;
    float lw;
    float cntw;
    float cnth;
    float fx;
    float fy;
    float fz;
    float rot_x;
    float rot_y;
    float pr11;
    float pr12;
    float pr21;
    float pr22;
    float comp;
    float wfw;
    float wfh;
    float add;
    float ml;
    float aprate;
    float xx;
    float yy;
    sceVu0FVECTOR stqparam[3];
    sceVu0FVECTOR vt[289];
#ifdef __vita__
    // Used synchronously up to MakePartsDeformPacket. Keep projection
    // output in the cache rather than copying 6,936 bytes on each draw.
    auto &stq = s_parts_source.stq;
    auto &src_uv = s_parts_source.uv;
#else
    sceVu0FVECTOR stq[289];
    float src_uv[289][2];
#endif
    sceVu0FVECTOR vpos;
    sceVu0FVECTOR pos = { 25000.0f, -800.0f, 6500.0f, 1.0f };
    sceVu0FMATRIX slm;
    sceVu0FMATRIX wlm;
    float sclx2;
    float scly2;
    u_long tex0;

    tex0 = SCE_GS_SET_TEX0_1(0x1a40, 10, SCE_GS_PSMCT32, 10, 8, 0, SCE_GS_MODULATE, 0, SCE_GS_PSMCT32, 0, 0, 1);

    sclx2 = sclx * 2;
    scly2 = scly * 2;

    vnumw = 17;
    vnumh = 17;
    pnumw = 16;
    pnumh = 16;

    ml = 0;

    pr11 = 1.0f;
    pr12 = -0.3f;
    pr21 = 0.4f;
    pr22 = 0.2f;

    cntw = ((pnumw / 2) % vnumw) * sclx2;
    cnth = ((pnumh / 2) % vnumw) * scly2;

    if (init_pdef2 != 0)
    {
        for (j = 0; j < 3; j++)
        {
            pefi = &pefi_once[j];

            pefi->r = 0.0f;

            switch (j)
            {
            case 0:
                for (i = 0; i < vnumw*vnumh; i++)
                {
                    pefi->ep[i].r = vu0Rand() * 360.0f;
                    pefi->ep[i].h = vu0Rand() * 0.4f;
                    pefi->ep[i].add = vu0Rand() * 1.5f;
                }
            break;
            case 1:
                for (wiy = 0, i = 0; wiy < vnumh; wiy++)
                {
                    for (wix = 0; wix < vnumw; wix++, i++)
                    {

                        wfw = wix * sclx2 - cntw;
                        wfh = wiy * scly2 - cnth;

                        lw = SgSqrtf(wfw * wfw + wfh * wfh);

                        if (i == 0)
                        {
                            ml = lw;
                        }

                        pefi->ep[i].lng = lw * 150.0f;
                        pefi->ep[i].r = vu0Rand() * 360.0f;
                        pefi->ep[i].h = vu0Rand() * 4.0f;
                        pefi->ep[i].add = vu0Rand() * 3.0f;

                    }
                }
            break;
            case 2:
                for (wiy = 0, i = 0; wiy < vnumh; wiy++)
                {
                    for (wix = 0; wix < vnumw; wix++, i++)
                    {

                        if (wix == 0)
                        {
                            pefi->ep[i].h = pr11 * vu0Rand() + pr12;
                        }
                        else
                        {
                            pefi->ep[i].h = (pefi->ep[i-1].h + pr21 * vu0Rand()) - pr22;
                        }

                        if (wiy == 0)
                        {
                            pefi->ep[i].r = pr11 * vu0Rand() + pr12;
                        }
                        else
                        {
                            pefi->ep[i].r = (pefi->ep[i-vnumh].r + pr21 * vu0Rand()) - pr22;
                        }

                    }
                }
            break;
            }
        }

        init_pdef2 = 0;
    }

    if (ec->dat.uc8[1] & 1)
    {
        pefi = &pefi_once[sbj-1];
    }
    else
    {
        if (num == 0xff)
        {
            i = 0;
            j = 0;

            retnum = 0xff;

            while (i < 8 && j== 0)
            {
                if (efi[i].use == 0)
                {
                    efi[i].use = 1;
                    pefi = &efi[i];
                    retnum = i;
                    j = 1;
                }

                i++;
            }

            if (retnum == 0xff)
            {
                return 0xff;
            }

            pefi->r = 0.0f;

            switch (sbj)
            {
            case 0:
            break;
            case 1:
                for (i = 0; i < vnumw*vnumh; i++)
                {
                    pefi->ep[i].r = vu0Rand() * 360.0f;
                    pefi->ep[i].h = vu0Rand() * 0.4f + 0.1f;
                    pefi->ep[i].add = vu0Rand() * 1.5f * spd + spd;
                }
            break;
            case 2:
                for (wiy = 0, i = 0; wiy < vnumh; wiy++)
                {
                    for (wix = 0; wix < vnumw; wix++, i++)
                    {

                        wfw = wix * sclx2 - cntw;
                        wfh = wiy * scly2 - cnth;

                        lw = SgSqrtf(wfw * wfw + wfh * wfh);

                        if (i == 0)
                        {
                            ml = lw;
                        }

                        pefi->ep[i].lng = lw * 150.0f;
                        pefi->ep[i].r = vu0Rand() * 360.0f;
                        pefi->ep[i].h = vu0Rand() * 4.0f + 1.0f;
                        pefi->ep[i].add = (vu0Rand() * 3.0f + 2.0f) * spd;

                    }
                }
            break;
            case 3:
                for (wiy = 0, i = 0; wiy < vnumh; wiy++)
                {
                    for (wix = 0; wix < vnumw; wix++, i++)
                    {

                        if (wix == 0)
                        {
                            pefi->ep[i].h = pr11 * vu0Rand() + pr12;
                        }
                        else
                        {
                            pefi->ep[i].h = (pefi->ep[i-1].h + pr21 * vu0Rand()) - pr22;
                        }

                        if (wiy == 0)
                        {
                            pefi->ep[i].r = pr11 * vu0Rand() + pr12;
                        }
                        else
                        {
                            pefi->ep[i].r = (pefi->ep[i-vnumw].r + pr21 * vu0Rand()) - pr22;
                        }

                    }
                }
            break;
            }
        }
        else
        {
            pefi = &efi[num];
            retnum = num;
        }

        pefi->pass = 1;
    }

    Get2PosRot(camera.p, camera.i, &rot_x, &rot_y);
    Vu0CopyVector(vpos, ec->pnt[0]);

    fx = (vpos[0] - camera.p[0]) * (vpos[0] - camera.p[0]);
    fy = (vpos[1] - camera.p[1]) * (vpos[1] - camera.p[1]);
    fz = (vpos[2] - camera.p[2]) * (vpos[2] - camera.p[2]);

    l = SgSqrtf(fx + fy + fz);

    if (750.0f < l)
    {
        comp = l / 1300.0f;
    }
    else
    {
        comp = 0.57692307f;
    }

    aprate = l > 200.0f ? vol : (l < 100.0f ? 0 : ((l - 100.0f) * vol) / 100.0f);

    if (PartsDeformRejected(wlm, slm, vpos, rot_y))
    {
        return retnum;
    }

    PartsDeformCopyLtoLDraw((sys_wrk.count & 1) * 0x8c0, 0x1a40);

    stqparam[0][0] = 1726.5f;
    stqparam[0][1] = 1936.0f - GetYOffsetf();
    stqparam[0][2] = 1.0f;

    stqparam[1][0] = 0;
    stqparam[1][1] = 639.0f;
    stqparam[1][2] = 0;
    stqparam[1][3] = 223.0f;

    stqparam[2][0] = 1.0f / 1024.0f;
    stqparam[2][1] = 1.0f / 256.0f;
    stqparam[2][2] = 1.0f;
    stqparam[2][3] = 1.0f / 16.0f;

    dummy1(slm);
    dummy2(stqparam);

    k = 0;

    // Type 2 uses vertex crossings to advance particles and consume RNG.
    // Always simulate them, even when neither Q nor source UVs will be read.
    const bool project = PartsDeformNeedsProjection(aprate);
#ifdef __vita__
    if (project)
        PartsGridBase(vt, sclx2, scly2);
    else if (sbj == 1)
    {
        // Only case 1 reads a base coordinate to detect a crossing.
        float x = -8.0f * sclx2;
        for (i = 0; i < 17; ++i, x += sclx2)
            for (j = 0; j < 17; ++j)
                vt[j * 17 + i][0] = x;
    }
#else
    yy = scly2 * -8.0f;
    for (j = 0; j < vnumh; j++)
    {
        xx = sclx2 * -8.0f;
        for (i = 0; i < vnumw; i++)
        {
            vt[k][0] = xx;
            vt[k][1] = yy;
            vt[k][2] = 0.0f;
            vt[k][3] = 1.0f;

            xx += sclx2;
            k++;
        }
        yy += scly2;
    }

    sceVu0FMATRIX fslm;
    sceVu0MulMatrix(fslm, *(sceVu0FMATRIX*)MikuPan_GetWorldClipView(), wlm);
    CalcPartsDeformSourceUV(src_uv, stq, vnumh * vnumw, vt, fslm, stqparam[0][2]);
#endif

    switch (sbj)
    {
    case 0:
        return retnum;
    break;
    case 1: {
        int wave_count = 0;
#if PARTS_GRID_NEON
        const int batch_sines = vnumw == 17 && vnumh == 17;
        float wave_y[225];
        float wave_x[225];

        if (batch_sines)
        {
            float angle_y[225];
            float angle_x[225];

            for (wiy = 1; wiy < 16; ++wiy)
            {
                for (wix = 1; wix < 16; ++wix, ++wave_count)
                {
                    const float wr = pefi->ep[wiy * vnumw + wix].r;
                    angle_y[wave_count] = ((wr + wiy * 50.0f) * PI) / 180.0f;
                    if (project)
                        angle_x[wave_count] = ((wr + wix * 50.0f) * PI) / 180.0f;
                }
            }

            int base = 0;
            for (; base + 4 <= wave_count; base += 4)
            {
                PartsSinRad4Neon(angle_y + base, wave_y + base);
                if (project)
                    PartsSinRad4Neon(angle_x + base, wave_x + base);
            }
            if (base < wave_count)
            {
                float in_y[4] = {0.0f, 0.0f, 0.0f, 0.0f};
                float in_x[4] = {0.0f, 0.0f, 0.0f, 0.0f};
                float out_y[4];
                float out_x[4];
                const int lanes = wave_count - base;
                for (int lane = 0; lane < lanes; ++lane)
                {
                    in_y[lane] = angle_y[base + lane];
                    if (project)
                        in_x[lane] = angle_x[base + lane];
                }
                PartsSinRad4Neon(in_y, out_y);
                if (project)
                    PartsSinRad4Neon(in_x, out_x);
                for (int lane = 0; lane < lanes; ++lane)
                {
                    wave_y[base + lane] = out_y[lane];
                    if (project)
                        wave_x[base + lane] = out_x[lane];
                }
            }
        }
#endif
        wave_count = 0;

        for (wiy = 0, i = 0; wiy < vnumh; wiy++)
        {
            for (wix = 0; wix < vnumw; wix++, i++)
            {
                pefp = &pefi->ep[i];


                // if (wix != 0 && wix != pnumw && wiy != 0 && wiy != pnumh)
                // if (wix != 0 && wix != 0x10 && wiy != 0 && wiy != 0x10)
                if (wix != 0 && wix != vnumw-1 && wiy != 0 && wiy != vnumw-1)
                {
#if PARTS_GRID_NEON
                    if (batch_sines)
                    {
                        l = wave_y[wave_count];
                        l = l * pefp->h * comp * rate;
                        vt[i][0] += l;

                        if (project)
                        {
                            l = wave_x[wave_count];
                            l = l * pefp->h * comp * rate;
                            vt[i][1] += l;
                        }
                        ++wave_count;
                    }
                    else
#endif
                    {
                        l = SgSinf(((pefp->r + wiy * 50.0f) * PI) / 180.0f);
                        l = l * pefp->h * comp * rate;
                        vt[i][0] += l;

                        if (project)
                        {
                            l = SgSinf(((pefp->r + wix * 50.0f) * PI) / 180.0f);
                            l = l * pefp->h * comp * rate;
                            vt[i][1] += l;
                        }
                    }

                    if (stop_effects == 0)
                    {
                        if (vt[i][0] >= 0.0f && pefp->ox < 0.0f)
                        {
                            pefp->h = vu0Rand() * 0.4f + 0.1f;
                            pefp->add = vu0Rand() * 1.5f * spd + spd;
                        }
                    }
                }

                if (stop_effects == 0)
                {
                    pefp->r = pefp->r - pefp->add < -360.0f ? (pefp->r + 360.0f) - pefp->add : pefp->r - pefp->add;
                    pefp->ox = vt[i][0];
                }

            }
        }
    } break;
    case 2: {
        int wave_count = 0;
#if PARTS_GRID_NEON
        const int batch_sines = vnumw == 17 && vnumh == 17;
        float wave_z[225];

        if (batch_sines)
        {
            float angle_z[225];

            for (wiy = 1; wiy < 16; ++wiy)
            {
                for (wix = 1; wix < 16; ++wix, ++wave_count)
                {
                    const int wi = wiy * vnumw + wix;
                    angle_z[wave_count] = ((pefi->ep[wi].r + pefi->ep[wi].lng) * PI) / 180.0f;
                }
            }

            int base = 0;
            for (; base + 4 <= wave_count; base += 4)
            {
                PartsSinRad4Neon(angle_z + base, wave_z + base);
            }
            if (base < wave_count)
            {
                float in_z[4] = {0.0f, 0.0f, 0.0f, 0.0f};
                float out_z[4];
                const int lanes = wave_count - base;
                for (int lane = 0; lane < lanes; ++lane)
                {
                    in_z[lane] = angle_z[base + lane];
                }
                PartsSinRad4Neon(in_z, out_z);
                for (int lane = 0; lane < lanes; ++lane)
                {
                    wave_z[base + lane] = out_z[lane];
                }
            }
        }
#endif
        wave_count = 0;

        for (wiy = 0, i = 0; wiy < vnumh; wiy++)
        {
            for (wix = 0; wix < vnumw; wix++, i++)
            {

                pefp = &pefi->ep[i];

                l = pefi->ep[i].lng;

                if (i == 0)
                {
                    ml = l;
                }

                float vertex_z = 0.0f;

                // if (wix != 0 && wix != pnumw && wiy != 0 && wiy != pnumh)
                // if (wix != 0 && wix != 0x10 && wiy != 0 && wiy != 0x10)
                if (wix != 0 && wix != vnumw-1 && wiy != 0 && wiy != vnumw-1)
                {
#if PARTS_GRID_NEON
                    if (batch_sines)
                    {
                        vertex_z = wave_z[wave_count] * (1.0f - l / ml) * pefp->h * comp * rate;
                        ++wave_count;
                    }
                    else
#endif
                    {
                        vertex_z = SgSinf(((pefp->r + l) * PI) / 180.0f) * (1.0f - l / ml) * pefp->h * comp * rate;
                    }

                    if (project)
                        vt[i][2] = vertex_z;

                    if (stop_effects == 0)
                    {
                        if (vertex_z >= 0.0f && pefp->ox < 0.0f)
                        {
                            pefp->h = vu0Rand() * 4.0f + 1.0f;
                            pefp->add = (vu0Rand() * 3.0f + 2.0f) * spd;
                        }
                    }
                }

                if (stop_effects == 0)
                {
                    pefp->r = pefp->r - pefp->add < -360.0f ? (pefp->r + 360.0f) - pefp->add : pefp->r - pefp->add;
                    pefp->ox = vertex_z;
                }

            }
        }
    } break;
    case 3:
        add = spd * 2.0f;
        if (stop_effects == 0)
        {
            float vtrate = comp * rate;

            // Both axes use the same phase. Evaluate each row/column angle
            // once, keeping the original per-particle multiplies and RNG order.
            float wave[17];
            for (i = 0; i < vnumw; ++i)
                wave[i] = SgSinfd(pefi->r + i * 32.0f);

            for (wiy = 0, i = 0; wiy < vnumh; wiy++)
            {
                for (wix = 0; wix < vnumw; wix++, i++)
                {

                    pefp = &pefi->ep[i];

                    pefp->x = wave[wiy] * pefp->r * vtrate;
                    pefp->y = wave[wix] * pefp->h * vtrate;

                    if (pefp->y >= 0 && pefp->oy < 0.0f)
                    {
                        if (wix != 0)
                        {
                            pefp->h = (pefi->ep[i-1].h + pr21 * vu0Rand()) - pr22;
                        }
                        else
                        {
                            pefp->h = pr11 * vu0Rand() + pr12;
                        }
                    }

                    if (pefp->x >= 0 && pefp->ox < 0.0f)
                    {
                        if (wiy != 0)
                        {
                            pefp->r = (pefi->ep[i-vnumh].r + pr21 * vu0Rand()) - pr22;
                        }
                        else
                        {
                            pefp->r = pr11 * vu0Rand() + pr12;
                        }
                    }

                    pefp->ox = pefp->x;
                    pefp->oy = pefp->y;

                    if (project)
                    {
                        vt[i][0] += pefp->x;
                        vt[i][1] += pefp->y;
                    }

                }
            }

            pefi->r += add;
            if (360.0f < pefi->r)
            {
                pefi->r = pefi->r - 360.0f;
            }
        }
        else if (project)
        {
            for (i = 0; i < vnumw*vnumh; i++)
            {
                pefp = &pefi->ep[i];
                vt[i][0] += pefp->x;
                vt[i][1] += pefp->y;
            }
        }
    break;
    }

#ifndef __vita__
    Reserve2DPacket(0x1000);
#endif
    MakePartsDeformPacket(pnumw, pnumh, vt, wlm, stq, src_uv, alpha, aprate, tex0, ec);

    return retnum;
}

int GetCornHitCheck(float *bpos, float power)
{
    float rrate;
    float lrate;

    return GetCornHitCheck2(bpos, power, &rrate, &lrate);
}

int GetCornHitCheck2(float *bpos, float power, float *rrate, float *lrate)
{
    sceVu0FMATRIX wlm1;
    sceVu0FMATRIX wlm2;
    sceVu0FVECTOR wpos;
    float rot_x;
    float rot_y;
    float lp;
    float lc;
    float ang;

    ang = 40.0f;

    rot_x = plyr_wrk.spot_rot[0] + plyr_wrk.move_box.rot[0];
    rot_y = plyr_wrk.spot_rot[1] + plyr_wrk.move_box.rot[1];

    while (rot_x < -PI) rot_x += PI2;
    while (PI <= rot_x) rot_x -= PI2;

    while (rot_y < -PI) rot_y += PI2;
    while (PI <= rot_y) rot_y -= PI2;

    sceVu0UnitMatrix(wlm1);
    sceVu0RotMatrixX(wlm1, wlm1, rot_x);
    sceVu0RotMatrixY(wlm1, wlm1, rot_y);
    sceVu0TransMatrix(wlm1, wlm1, plyr_wrk.spot_pos);
    sceVu0InversMatrix(wlm2, wlm1);
    sceVu0ApplyMatrix(wpos, wlm2, bpos);

    lc = wpos[2] * tanf((PI * ang) / 180.0f);
    lp = SgSqrtf(wpos[0] * wpos[0] + wpos[1] * wpos[1]);

    *rrate = lp / lc;
    *lrate = wpos[2] / power;

    if (wpos[2] > 0.0f && wpos[2] < power && lp < lc)
    {
        return 1;
    }

    return 0;
}

static void DrawStarRay(const float *center, float strength, int ray_count, float angle)
{
    constexpr float ray_vertices[4][3] = {
        {0.0f, 4.0f, 0.0f},
        {0.0f, 0.0f, 28.0f},
        {-100.0f, 0.0f, 0.0f},
        {0.0f, -4.0f, 0.0f},
    };
    constexpr int triangle_indices[] = {0, 1, 2, 2, 1, 3};
    const float red = MikuPan_ConvertColorFloat(monochrome_mode ? 0xda : 0xff);
    const float green = MikuPan_ConvertColorFloat(monochrome_mode ? 0xda : 0xc0);
    const float blue = MikuPan_ConvertColorFloat(monochrome_mode ? 0xda : 0xd0);
    const float window_width = static_cast<float>(MikuPan_GetWindowWidth());
    const float window_height = static_cast<float>(MikuPan_GetWindowHeight());
    const float angle_step = 360.0f / static_cast<float>(ray_count);
    const float peak_alpha = static_cast<u_char>(ray_vertices[1][2] * strength) / 128.0f;
    if (peak_alpha == 0.0f)
        return;

    constexpr int batch = 16;
    float triangles[batch * 6][8];
    for (int ray = 0; ray < ray_count; ++ray)
    {
        const float sine = SgSinfd(angle + ray * angle_step);
        const float cosine = SgCosfd(angle + ray * angle_step);
        float positions[4][2];
        for (int corner = 0; corner < 4; ++corner)
        {
            const float *point = ray_vertices[corner];
            const float x = center[0] + point[0] * sine - point[1] * cosine;
            // The original NTSC-J star spans 100 pixels in frame coordinates.
            const float y = center[1] + (point[0] * cosine + point[1] * sine) * 0.5f;
            MikuPan_ConvertPs2GSCoordToNDC(
                positions[corner], window_width, window_height,
                std::trunc(x * 16.0f) / 16.0f, std::trunc(y * 16.0f) / 16.0f);
        }

        const int offset = (ray % batch) * 6;
        for (int vertex = 0; vertex < 6; ++vertex)
        {
            const int corner = triangle_indices[vertex];
            float *out = triangles[offset + vertex];
            out[0] = red;
            out[1] = green;
            out[2] = blue;
            out[3] = corner == 1 ? peak_alpha : 0.0f;
            out[4] = positions[corner][0];
            out[5] = positions[corner][1];
            out[6] = center[2];
            out[7] = 1.0f;
        }
        if (ray + 1 == ray_count || offset + 6 == batch * 6)
            MikuPan_RenderUntexturedTriangles3D(
                &triangles[0][0], offset + 6, MIKUPAN_DEPTH_LEQUAL, MIKUPAN_GPU_BLEND_NORMAL);
    }
}

void SetRenzFlare(EFFECT_CONT *ec)
{
    static float flicker = 0.0f;
    sceVu0FVECTOR tpos;
    sceVu0FVECTOR vpos;
    sceVu0FVECTOR trot;
    #include "data/efrenz.h" // EFRENZ efrenz[9];

    Vu0CopyVector(tpos, ec->pnt[0]);
    Vu0CopyVector(trot, ec->pnt[1]);
    const int ray_count = ec->dat.uc8[2];
    const bool player_light = ec->pnt[0] == plyr_wrk.spot_pos;
    if (ec->dat.uc8[1] & 1)
        ResetEffects(ec);

    auto& view = nowcamera ? *nowcamera : camera;
    tpos[3] = 1.0f;
    sceVu0FVECTOR clip;
    sceVu0ApplyMatrix(
        clip, *reinterpret_cast<sceVu0FMATRIX *>(MikuPan_GetWorldClipView()), tpos);
    if (!(clip[3] > 0.00001f) || !MikuPan_IsFiniteFloat(clip[3]))
        return;

    const float ndc_x = clip[0] / clip[3];
    const float ndc_y = clip[1] / clip[3];
    const float ndc_z = clip[2] / clip[3];
    if (!MikuPan_IsFiniteFloat(ndc_x) || !MikuPan_IsFiniteFloat(ndc_y) ||
        !(ndc_z >= -1.0f && ndc_z <= 1.0f))
        return;

    float camera_pitch;
    float camera_yaw;
    Get2PosRot(view.i, view.p, &camera_pitch, &camera_yaw);
    if (!MikuPan_IsFiniteFloat(camera_pitch) || !MikuPan_IsFiniteFloat(camera_yaw) ||
        !MikuPan_IsFiniteFloat(trot[0]) || !MikuPan_IsFiniteFloat(trot[1]))
        return;

    const float player_pitch = std::remainder(trot[0], PI2) * (180.0f / PI);
    const float player_yaw = std::remainder(trot[1], PI2) * (180.0f / PI);
    const float pitch_delta = std::trunc(std::fabs(std::remainder(
        player_pitch - (camera_pitch * 180.0f) / PI + 180.0f, 360.0f)));
    const float yaw_delta = std::trunc(std::fabs(std::remainder(
        player_yaw - (camera_yaw * 180.0f) / PI, 360.0f)));
    float half_width, half_height;
    MikuPan_GetFullScreenHalfExtent(&half_width, &half_height);
    const float mx = ndc_x * half_width;
    const float my = -ndc_y * half_height * 0.5f;
    vpos[2] = ndc_z;
    if ((plyr_wrk.sta & 1) == 0)
    {
        // The PS2 compared the lamp to 31/32 of reversed depth at this pixel.
        // Move its query along the view ray to keep that tolerance at the lens.
        const float depth_scale = 31.0f / (32.0f - clip[3] / view.farz);
        sceVu0FVECTOR query_pos = {
            view.p[0] + (tpos[0] - view.p[0]) * depth_scale,
            view.p[1] + (tpos[1] - view.p[1]) * depth_scale,
            view.p[2] + (tpos[2] - view.p[2]) * depth_scale, 1.0f,
        };
        const int visible = MikuPan_GPUDepthQueryPointVisibleWorldScreenQueued(
            MIKUPAN_POINT_DEPTH_KEY_LENS_FLARE, player_light ? 0 : 1, 0, query_pos,
            mx + PS2_CENTER_X, my + PS2_CENTER_Y * 0.5f);
        if (visible <= 0)
            return;
        vpos[2] = MikuPan_ConvertGsDepthToNDC(2.683945e+08f);
    }

    if (stop_effects == 0)
    {
        flicker = vu0Rand() / 100.0f + 0.25f;
    }
#ifdef __vita__
    // Hidden ticks still consult the visibility cache and advance the shared RNG.
    if (mikupan_hidden_game_tick)
        return;
#endif
    if (pitch_delta >= 60 || yaw_delta >= 60)
        return;

    const float strength = ((60.0f - pitch_delta) / 60.0f) *
                           ((60.0f - yaw_delta) / 60.0f) * flicker;
    if (strength <= 0.0f)
        return;

    const float ray_angle = (SgAtan2f(mx, my) * 180.0f) / PI + 45.0f;
    vpos[3] = 1.0f;
    for (int i = 0; i < 9; ++i)
    {
        const auto &flare = efrenz[i];
        vpos[0] = 2048.0f + mx * (1.0f + flare.lscl);
        vpos[1] = 2048.0f + my * (1.0f + flare.lscl);
        if (i == 3)
        {
            SetEffSQTex(0x16, vpos, 80.0f, 80.0f, 0xff, 0x80, 0x80,
                        static_cast<u_char>(strength * 16.0f));
            if (ray_count != 0)
                DrawStarRay(vpos, strength, ray_count, -ray_angle);
            SetEffSQTex(0x16, vpos, 24.0f, 24.0f, 0xff, 0xc0, 0xd0,
                        static_cast<u_char>(strength * 32.0f));
            SetEffSQTex(0x16, vpos, 12.0f, 12.0f, 0xff, 0xc0, 0xd0,
                        static_cast<u_char>(strength * 48.0f));
        }

        SetEffSQTex(flare.type, vpos, flare.tscl * 10.0f, flare.tscl * 10.0f,
                    flare.rgba[0], flare.rgba[1], flare.rgba[2],
                    static_cast<u_char>(flare.rgba[3] * strength));
    }
}

void SetNegaCircle(EFFECT_CONT *ec)
{
    int i;
    int n;
    int bak;
    int r;
    int g;
    int b;
    u_int alp;
    u_int z;
    float f;
    float add;
    float bx;
    float by;
    float rad;
    sceVu0FVECTOR ncf[37];
    sceVu0IVECTOR nci[37];
    sceVu0IVECTOR bipos;

    bx = ec->dat.fl32[1];
    by = ec->dat.fl32[2];
    rad = ec->dat.fl32[3];
    alp = ec->dat.uc8[3];

    r = ec->in;
    g = ec->keep;
    b = ec->out;
    z = 0xfffefff;

    add = 10.0f;

    n = 0;

    for (f = 0.0; f < 360.0f; f += add)
    {
        ncf[n][0] = rad * SgCosf((f * PI) / 180.0f);
        ncf[n][1] = rad * SgSinf((f * PI) / 180.0f);
        ncf[n][2] = 0.0f;
        ncf[n][3] = 1.0f;

        n++;
    }

    Vu0CopyVector(ncf[n], ncf[0]);

    n++;

    bipos[0] = (u_int)((bx + 2048.0f) * 16.0f);
    bipos[1] = (u_int)((by * 0.5f + 2048.0f) * 16.0f);

    for (i = 0; i < n; i++)
    {
        nci[i][0] = (u_int)((ncf[i][0] + bx + 2048.0f) * 16.0f);
        nci[i][1] = (u_int)(((ncf[i][1] + by) * 0.5f + 2048.0f) * 16.0f);
    }

    Reserve2DPacket(0x1000);

    bak = ndpkt;

    pbuf[ndpkt++].ul128 = u_long128_from_u64(0);

    pbuf[ndpkt].ul64[0] = SCE_GIF_SET_TAG(3, SCE_GS_TRUE, SCE_GS_FALSE, 0, SCE_GIF_PACKED, 1);
    pbuf[ndpkt++].ul64[1] = SCE_GIF_PACKED_AD;

    pbuf[ndpkt].ul64[0] = SCE_GS_SET_ALPHA_1(SCE_GS_ALPHA_CS, SCE_GS_ALPHA_CD, SCE_GS_ALPHA_AS, SCE_GS_ALPHA_ZERO, 0);
    pbuf[ndpkt++].ul64[1] = SCE_GS_ALPHA_1;

    pbuf[ndpkt].ul64[0] = SCE_GS_SET_TEST_1(1, SCE_GS_ALPHA_GREATER, 0, SCE_GS_AFAIL_KEEP, 0, 0, 1, SCE_GS_DEPTH_GEQUAL);
    pbuf[ndpkt++].ul64[1] = SCE_GS_TEST_1;

    pbuf[ndpkt].ul64[0] = SCE_GS_SET_ZBUF_1(0x8c, SCE_GS_PSMCT24, 1);
    pbuf[ndpkt++].ul64[1] = SCE_GS_ZBUF_1;

    pbuf[ndpkt].ul64[0] = SCE_GS_SET_SCISSOR_2(0x8001, 0, 0xc000, 0x2022);
    pbuf[ndpkt++].ul64[1] = SCE_GS_SCISSOR_2;

    pbuf[ndpkt].ui32[0] = r;
    pbuf[ndpkt].ui32[1] = g;
    pbuf[ndpkt].ui32[2] = b;
    pbuf[ndpkt++].ui32[3] = alp;

    pbuf[ndpkt].ui32[0] = bipos[0];
    pbuf[ndpkt].ui32[1] = bipos[1];
    pbuf[ndpkt].ui32[2] = z;
    pbuf[ndpkt++].ui32[3] = 0;

    pbuf[ndpkt].ul64[0] = SCE_GIF_SET_TAG(n, SCE_GS_TRUE, SCE_GS_TRUE, 69, SCE_GIF_PACKED, 1);
    pbuf[ndpkt++].ul64[1] = 0 \
        | SCE_GS_XYZF2 << (4 * 0);

    for (i = 0; i < n; i++)
    {
        pbuf[ndpkt].ui32[0] = nci[i][0];
        pbuf[ndpkt].ui32[1] = nci[i][1];
        pbuf[ndpkt].ui32[2] = z;
        pbuf[ndpkt++].ui32[3] = (i > 1) ? 0 : 0x8000;
    }

    pbuf[bak].ui32[0] = ndpkt + DMAend - bak - 1;

    if (ec->dat.uc8[1] & 1)
    {
        ResetEffects(ec);
    }
}

void _SetPartsDeformSTQRegs(sceVu0FVECTOR *params)
{
    /* PS2: loaded params[0..2] into VF registers vf8-vf10.
     * On PC we store them in the same global that dummy2() uses. */
    Vu0CopyVector(g_vu0_stq_params[0], params[0]);
    Vu0CopyVector(g_vu0_stq_params[1], params[1]);
    Vu0CopyVector(g_vu0_stq_params[2], params[2]);
}

void _CalcParstDeformSTQ(float *stq, float *vt)
{
    /* PS2: same computation as Vu0Func0000 but called as a function.
     * Delegate to the C implementation. */
    Vu0Func0000(stq, vt);
}

EFFINFO2 efi[8] = {0};

MIKUPAN_NAMESPACE_END
