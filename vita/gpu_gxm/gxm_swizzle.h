#ifndef FFV_GXM_SWIZZLE_H
#define FFV_GXM_SWIZZLE_H

#include <stddef.h>
#include <stdint.h>
#include <string.h>
#if defined(__ARM_NEON) || defined(__ARM_NEON__)
#include <arm_neon.h>
#endif

static inline uint32_t GxmCompact1By1(uint32_t v)
{
    v &= 0x55555555u;
    v = (v ^ (v >> 1)) & 0x33333333u;
    v = (v ^ (v >> 2)) & 0x0F0F0F0Fu;
    v = (v ^ (v >> 4)) & 0x00FF00FFu;
    v = (v ^ (v >> 8)) & 0x0000FFFFu;
    return v;
}

#if defined(__ARM_NEON) || defined(__ARM_NEON__)
// Morton order starts with y, x. Zip vertical pairs, then alternate
// the top and bottom pairs of rows before advancing two columns.
static inline void GxmSwizzle4x4(uint32_t *dst, const uint8_t *src, size_t pitch)
{
    const uint32x4_t a = vreinterpretq_u32_u8(vld1q_u8(src));
    const uint32x4_t b = vreinterpretq_u32_u8(vld1q_u8(src + pitch));
    const uint32x4_t c = vreinterpretq_u32_u8(vld1q_u8(src + pitch * 2));
    const uint32x4_t d = vreinterpretq_u32_u8(vld1q_u8(src + pitch * 3));
    const uint32x4x2_t top = vzipq_u32(a, b);
    const uint32x4x2_t bottom = vzipq_u32(c, d);
    vst1q_u32(dst, top.val[0]);
    vst1q_u32(dst + 4, bottom.val[0]);
    vst1q_u32(dst + 8, top.val[1]);
    vst1q_u32(dst + 12, bottom.val[1]);
}

static inline void GxmSwizzle8x8(uint32_t *dst, const uint8_t *src, size_t pitch)
{
    GxmSwizzle4x4(dst, src, pitch);
    GxmSwizzle4x4(dst + 16, src + pitch * 4, pitch);
    GxmSwizzle4x4(dst + 32, src + 16, pitch);
    GxmSwizzle4x4(dst + 48, src + pitch * 4 + 16, pitch);
}
#endif

// The texture allocation path has already verified power-of-two dimensions.
static void SwizzleRgba8Pot(uint32_t *dst, const uint8_t *src, size_t src_pitch,
                            uint32_t width, uint32_t height)
{
    const uint32_t min_dim = (width < height) ? width : height;
    unsigned k = 0;
    while ((1u << k) < min_dim)
        ++k;
    const uint32_t mask = min_dim - 1u;
    const uint32_t shift = 2u * k;
    const uint32_t total = width * height;
    const bool wide = (width >= height);
#if defined(__ARM_NEON) || defined(__ARM_NEON__)
    if (min_dim >= 8U)
    {
        // The low 6 Morton bits enumerate one 8x8 tile.
        for (uint32_t i = 0; i < total; i += 64U)
        {
            uint32_t lx = GxmCompact1By1(i >> 1) & mask;
            uint32_t ly = GxmCompact1By1(i) & mask;
            const uint32_t upper = (i >> shift) << k;
            if (wide)
                lx |= upper;
            else
                ly |= upper;
            const uint8_t *p = src + (size_t)ly * src_pitch + (size_t)lx * 4U;
            GxmSwizzle8x8(dst + i, p, src_pitch);
        }
        return;
    }
#endif
    for (uint32_t i = 0; i < total; ++i)
    {
        uint32_t lx = GxmCompact1By1(i >> 1) & mask;
        uint32_t ly = GxmCompact1By1(i) & mask;
        const uint32_t upper = (i >> shift) << k;
        if (wide)
            lx |= upper;
        else
            ly |= upper;
        uint32_t px;
        memcpy(&px, src + (size_t)ly * src_pitch + (size_t)lx * 4U, 4U);
        dst[i] = px;
    }
}

#if defined(__ARM_NEON) || defined(__ARM_NEON__)
// GXM surfaces start on a 64-byte boundary. Keep all four uncached loads
// together, then write the (possibly unaligned) row in CPU memory.
static inline void GxmReadAlignedRow128(const uint8_t *src, uint8_t *dst)
{
    const uint8_t *s = (const uint8_t *)__builtin_assume_aligned(src, 32);
    const uint8x16x2_t a = vld1q_u8_x2(s);
    const uint8x16x2_t b = vld1q_u8_x2(s + 32);
    const uint8x16x2_t c = vld1q_u8_x2(s + 64);
    const uint8x16x2_t d = vld1q_u8_x2(s + 96);
    vst1q_u8_x2(dst, a);
    vst1q_u8_x2(dst + 32, b);
    vst1q_u8_x2(dst + 64, c);
    vst1q_u8_x2(dst + 96, d);
}
#endif

// GXM's 32x32 RGBA8 tiles are contiguous in CDRAM. Read each tile once in
// address order, retaining the requested (possibly larger) output stride.
static inline void GxmReadTiledRgba8(const uint8_t *src, int stride_px, int cw, int ch,
                           uint8_t *dst, int pitch_px)
{
    const size_t pitch = (size_t)pitch_px * 4;
    for (int y = 0; y < ch; y += 32)
    {
        const int rows = ch - y < 32 ? ch - y : 32;
        const uint8_t *tile = src + (size_t)y * stride_px * 4;
        int x = 0;
        for (; x + 32 <= cw; x += 32, tile += 4096)
        {
            uint8_t *out = dst + (size_t)y * pitch + (size_t)x * 4;
#if defined(__ARM_NEON) || defined(__ARM_NEON__)
            if (((uintptr_t)tile & 31U) == 0)
            {
                for (int i = 0; i < rows; ++i)
                    GxmReadAlignedRow128(tile + i * 128, out + (size_t)i * pitch);
                continue;
            }
#endif
            for (int i = 0; i < rows; ++i)
                memcpy(out + (size_t)i * pitch, tile + i * 128, 128);
        }
        if (x != cw)
        {
            uint8_t *out = dst + (size_t)y * pitch + (size_t)x * 4;
            for (int i = 0; i < rows; ++i)
                memcpy(out + (size_t)i * pitch, tile + i * 128, (size_t)(cw - x) * 4);
        }
    }
}

#endif
