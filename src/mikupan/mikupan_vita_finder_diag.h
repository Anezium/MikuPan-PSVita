#pragma once

#ifdef __vita__
enum {
    MIKUPAN_FINDER_SKIP_HUD      = 1u << 0,
    MIKUPAN_FINDER_SKIP_GRAIN    = 1u << 1,
    MIKUPAN_FINDER_SKIP_CONTRAST = 1u << 2,
    MIKUPAN_FINDER_SKIP_SURROUND = 1u << 3,
    MIKUPAN_FINDER_SKIP_DQ       = 1u << 4,
    MIKUPAN_FINDER_SKIP_GHOST    = 1u << 5,
    /* A/B the optimized programs against their full shader equivalents. */
    MIKUPAN_FINDER_SKIP_SPOT2    = 1u << 6,
    MIKUPAN_FINDER_SKIP_SPRITE_CUTOUT = 1u << 7,
    MIKUPAN_FINDER_SKIP_3DCLIP = 1u << 8,
    MIKUPAN_HALL_SKIP_BLURPAIR = 1u << 9,
    MIKUPAN_SKIP_MIRROR_HISTORY = 1u << 10,
    MIKUPAN_SKIP_GRID_HISTORY = 1u << 11,
    MIKUPAN_SKIP_SPOT_GROUPS = 1u << 12,
    MIKUPAN_SKIP_GRAIN_SIMD = 1u << 13,
    MIKUPAN_SKIP_GRAIN_WORKER = 1u << 14,
    MIKUPAN_SKIP_MPK_CURSOR = 1u << 15,
    MIKUPAN_SKIP_GRAIN_SPEC = 1u << 16,
    MIKUPAN_SKIP_BOUND_UNIFORMS = 1u << 17,
    MIKUPAN_SKIP_ACTOR_GRID = 1u << 19,
    MIKUPAN_SKIP_SPOT2DU_T1 = 1u << 20,
    MIKUPAN_SKIP_FAST_T2 = 1u << 21,
};

#ifdef __cplusplus
extern "C" {
#endif
extern unsigned int MikuPan_VitaFinderSkipMask;
extern int MikuPan_VitaSuppressFinderHudSprites;
int MikuPan_VitaFinderUp(void);
#ifdef __cplusplus
}
#endif

static inline int MikuPan_VitaFinderDiagSkip(unsigned int mask)
{
    return (MikuPan_VitaFinderSkipMask & mask) && MikuPan_VitaFinderUp();
}
#endif
