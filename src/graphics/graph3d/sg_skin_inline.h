#include "mikupan/mikupan_region.h"
#ifndef GRAPHICS_GRAPH3D_SG_SKIN_INLINE_H
#define GRAPHICS_GRAPH3D_SG_SKIN_INLINE_H

/* Inline forms of the per-vertex helpers the CPU skinning loops call
 * (MikuPan_GetHostPointer, calc_skinned_data, calc_skinned_position,
 * calc_skinned_normal). The originals live in other translation units, so
 * every vertex paid two or three calls plus a reload of both bone matrices
 * from globals. These copies keep each float expression and statement order
 * of the originals, so the results are bit-identical; the bone matrices are
 * passed in by the caller, which loads them into locals once per bone pair. */

#include "graphics/graph3d/libsg.h"
#include "mikupan/mikupan_memory.h"

#include <stdint.h>

/* Vita (Cortex-A9, VFPv3 + NEON, no fused multiply-add): the NEON paths below
 * evaluate every lane with the same operation order as the scalar code, and
 * ARMv7 VMLA rounds the product before the add, so each lane matches the
 * scalar result. The one difference is that NEON flushes denormals to zero.
 * Desktop builds keep the scalar code (AArch64 compilers may fuse vmlaq). */
#if defined(__vita__) && (defined(__ARM_NEON__) || defined(__ARM_NEON))
#include <arm_neon.h>
#define SG_SKIN_USE_NEON 1
#else
#define SG_SKIN_USE_NEON 0
#endif

MIKUPAN_NAMESPACE_BEGIN

/* Must match PS2_VIRTUAL_RAM_SIZE in mikupan/mikupan_memory.cpp. */
#define SG_SKIN_PS2_RAM_BYTES (32u * 1024u * 1024u)

/* MikuPan_GetHostPointer() for an in-range PS2 address, resolved inline.
 * Address 0 and out-of-range addresses take the original call, so their
 * result (and its log line) stay exactly as before. */
static inline void *SgSkinHostPtr(u_int addr)
{
    const uint32_t off = (uint32_t)addr & ~0x30000000u;

    if (addr != 0 && off < SG_SKIN_PS2_RAM_BYTES)
    {
        return (void *)(ps2_virtual_ram + off);
    }

    return MikuPan_GetHostPointer((int)addr);
}

#if SG_SKIN_USE_NEON
/* Lanes 0..2: ((c0 * v.x + c1 * v.y) + c2 * v.z), the column order of the
 * scalar code. Lane 3 is never used. */
static inline float32x4_t SgSkinNeonRot(float32x4_t c0, float32x4_t c1, float32x4_t c2,
                                        float32x4_t v)
{
    const float32x2_t lo = vget_low_f32(v);
    const float32x2_t hi = vget_high_f32(v);
    float32x4_t r = vmulq_lane_f32(c0, lo, 0);
    r = vmlaq_lane_f32(r, c1, lo, 1);
    r = vmlaq_lane_f32(r, c2, hi, 0);
    return r;
}

struct SgSkinBone
{
    float32x4_t c0, c1, c2, c3;
};

static inline SgSkinBone SgSkinLoadBone(const sceVu0FVECTOR *src)
{
    return {vld1q_f32(src[0]), vld1q_f32(src[1]), vld1q_f32(src[2]), vld1q_f32(src[3])};
}

static inline void SgSkinStoreBone(sceVu0FMATRIX dst, const SgSkinBone &bone)
{
    vst1q_f32(dst[0], bone.c0);
    vst1q_f32(dst[1], bone.c1);
    vst1q_f32(dst[2], bone.c2);
    vst1q_f32(dst[3], bone.c3);
}

static inline void SgSkinCalcData(sceVu0FVECTOR *dp, const float *_m, const float *_n,
                                  const SgSkinBone &a, const SgSkinBone &b)
{
    {
        const float32x4_t m = vld1q_f32(_m);
        const float32x2_t w0 = vdup_lane_f32(vget_high_f32(m), 1);
        const float32x2_t w1 = vsub_f32(vdup_n_f32(1.0f), w0);
        const float32x4_t p0 = vaddq_f32(SgSkinNeonRot(a.c0, a.c1, a.c2, m), a.c3);
        const float32x4_t p1 = vaddq_f32(SgSkinNeonRot(b.c0, b.c1, b.c2, vld1q_f32(_m + 4)), b.c3);
        float32x4_t r = vmulq_lane_f32(p0, w0, 0);
        r = vmlaq_lane_f32(r, p1, w1, 0);
        vst1q_f32(dp[0], vsetq_lane_f32(1.0f, r, 3));
    }

    {
        // Preserve the post-store read and the distinct position/normal weights.
        const float32x2_t w0 = vld1_dup_f32(_m + 3);
        const float32x4_t n = vld1q_f32(_n);
        const float32x2_t w1 = vsub_f32(vdup_n_f32(1.0f), vdup_lane_f32(vget_high_f32(n), 1));
        const float32x4_t q0 = SgSkinNeonRot(a.c0, a.c1, a.c2, n);
        const float32x4_t q1 = SgSkinNeonRot(b.c0, b.c1, b.c2, vld1q_f32(_n + 4));
        float32x4_t r = vmulq_lane_f32(q0, w0, 0);
        r = vmlaq_lane_f32(r, q1, w1, 0);
        r = vmulq_lane_f32(r, vget_high_f32(a.c3), 1);
        vst1q_f32(dp[1], vsetq_lane_f32(1.0f, r, 3));
    }
}
#else
/* calc_skinned_data() with the two bone matrices passed in. */
static inline void SgSkinCalcData(sceVu0FVECTOR *dp, const float *_m, const float *_n,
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

/* calc_skinned_position() with the two bone matrices passed in. */
static inline void SgSkinCalcPosition(float *dp, const sceVu0FVECTOR *v,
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

/* calc_skinned_normal() with the two bone matrices passed in. */
static inline void SgSkinCalcNormal(float *dp, const sceVu0FVECTOR *v,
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
#endif

// The weighted lists share a bone pair for every vertex. Load each column
// once per list, keep both weights in NEON registers and preserve the
// multiply/add order of the scalar helpers above. Normals apply the scale to
// each weight before blending. Positions instead add the bone translations.
template<bool normals>
static inline void SgSkinCalcList(sceVu0FVECTOR *dst, const sceVu0FVECTOR *src,
                                  int count, const sceVu0FVECTOR *m0,
                                  const sceVu0FVECTOR *m1)
{
#if SG_SKIN_USE_NEON
    if (count == 0)
        return;

    const float32x4_t a0 = vld1q_f32(m0[0]);
    const float32x4_t a1 = vld1q_f32(m0[1]);
    const float32x4_t a2 = vld1q_f32(m0[2]);
    const float32x4_t a3 = vld1q_f32(m0[3]);
    const float32x4_t b0 = vld1q_f32(m1[0]);
    const float32x4_t b1 = vld1q_f32(m1[1]);
    const float32x4_t b2 = vld1q_f32(m1[2]);
    const float32x4_t b3 = vld1q_f32(m1[3]);
    const float32x2_t scale = vdup_lane_f32(vget_high_f32(a3), 1);

    for (int i = 0; i < count; ++i, src += 2)
    {
        const float32x4_t v0 = vld1q_f32(src[0]);
        const float32x4_t v1 = vld1q_f32(src[1]);
        float32x2_t w0 = vdup_lane_f32(vget_high_f32(v0), 1);
        float32x2_t w1 = vsub_f32(vdup_n_f32(1.0f), w0);
        float32x4_t p0 = SgSkinNeonRot(a0, a1, a2, v0);
        float32x4_t p1 = SgSkinNeonRot(b0, b1, b2, v1);
        if (normals)
        {
            w0 = vmul_f32(w0, scale);
            w1 = vmul_f32(w1, scale);
        }
        else
        {
            p0 = vaddq_f32(p0, a3);
            p1 = vaddq_f32(p1, b3);
        }
        float32x4_t result = vmulq_lane_f32(p0, w0, 0);
        result = vmlaq_lane_f32(result, p1, w1, 0);
        vst1q_f32(dst[i], vsetq_lane_f32(1.0f, result, 3));
    }
#else
    for (int i = 0; i < count; ++i, src += 2)
    {
        if (normals)
            SgSkinCalcNormal(dst[i], src, m0, m1);
        else
            SgSkinCalcPosition(dst[i], src, m0, m1);
    }
#endif
}

MIKUPAN_NAMESPACE_END
#endif // GRAPHICS_GRAPH3D_SG_SKIN_INLINE_H
