#pragma once

#ifdef __vita__
enum {
    MIKUPAN_FINDER_SKIP_HUD      = 1u << 0,
    MIKUPAN_FINDER_SKIP_GRAIN    = 1u << 1,
    MIKUPAN_FINDER_SKIP_CONTRAST = 1u << 2,
    MIKUPAN_FINDER_SKIP_SURROUND = 1u << 3,
    MIKUPAN_FINDER_SKIP_DQ       = 1u << 4,
    MIKUPAN_FINDER_SKIP_GHOST    = 1u << 5,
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
