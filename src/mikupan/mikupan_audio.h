#include "mikupan/mikupan_region.h"
#ifndef AUDIO_COMMON_H
#define AUDIO_COMMON_H
#include "common.h"
#include "typedefs.h"
#include <SDL3/SDL_audio.h>
#if defined(__vita__) && defined(__ARM_FEATURE_SAT)
#include <arm_acle.h>
#endif

#define SAMPLE_RATE 48000
#define BIT_RATE 16
#define CHANNELS 2


MIKUPAN_NAMESPACE_BEGIN

static const s32 tbl_adpcm_filter[16][2] = {
    {  0,   0},
    { 60,   0},
    {115, -52},
    { 98, -55},
    {122, -60}
};

static inline s32 MikuPan_ClampPcm(s32 val)
{
#if defined(__vita__) && defined(__ARM_FEATURE_SAT)
    return __ssat(val, 16);
#else
    return val > 32767 ? 32767 : (val < -32768 ? -32768 : val);
#endif
}

static void MikuPan_DecodeAdpcmBlock(s16 *buffer, const s16 *block, s32 *prev1,
                                     s32 *prev2)
{
    const s32 header = *block;
    const s32 shift = (header & 0xF) + BIT_RATE;
    const int id = header >> 4 & 0xF;
    const s32 pred1 = tbl_adpcm_filter[id][0];
    const s32 pred2 = tbl_adpcm_filter[id][1];

    // The compressed SPU block, the output PCM and both predictor
    // histories are distinct. Commit the history once per 28-sample block.
    const u8 *bytes = (const u8 *)&block[1];
    s32 last = *prev1, before = *prev2;
    for (int i = 0; i < 14; ++i)
    {
        const u_int packed = bytes[i];
        const s32 lo = (s32)(packed << 28) >> shift;
        const s32 hi = (s32)((packed & 0xf0u) << 24) >> shift;
        before = MikuPan_ClampPcm(lo + ((pred1 * last + pred2 * before + 32) >> 6));
        last = MikuPan_ClampPcm(hi + ((pred1 * before + pred2 * last + 32) >> 6));
        buffer[i * 2] = (s16)before;
        buffer[i * 2 + 1] = (s16)last;
    }
    *prev1 = last;
    *prev2 = before;
}

static inline s16 ApplyVolume(s16 sample, s32 vol)
{
    return (sample * vol) >> 15;
}


MIKUPAN_NAMESPACE_END
#endif// AUDIO_COMMON_H
