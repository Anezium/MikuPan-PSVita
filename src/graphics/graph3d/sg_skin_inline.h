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

MIKUPAN_NAMESPACE_END
#endif // GRAPHICS_GRAPH3D_SG_SKIN_INLINE_H
