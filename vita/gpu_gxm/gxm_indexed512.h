#ifndef FFV_GXM_INDEXED512_H
#define FFV_GXM_INDEXED512_H

#include "gxm_swizzle.h"

// A single high nibble prevents the 16-colour lookup for this tile.
static inline bool GxmIndicesFit16(const uint8_t *src)
{
    constexpr unsigned bytes = 256;
    uint8x16_t a = vdupq_n_u8(0), b = a, c = a, d = a;
    for (unsigned i = 0; i < bytes; i += 64)
    {
        const uint8x16x4_t v = vld1q_u8_x4(src + i);
        a = vorrq_u8(a, v.val[0]);
        b = vorrq_u8(b, v.val[1]);
        c = vorrq_u8(c, v.val[2]);
        d = vorrq_u8(d, v.val[3]);
    }
    const uint8x16_t bits = vorrq_u8(vorrq_u8(a, b), vorrq_u8(c, d));
    const uint32x2_t t = vreinterpret_u32_u8(vorr_u8(vget_low_u8(bits), vget_high_u8(bits)));
    return ((vget_lane_u32(t, 0) | vget_lane_u32(t, 1)) & 0xf0f0f0f0U) == 0;
}

static inline bool GxmUniformIndexed16(const uint8_t *src, unsigned pitch)
{
    uint32_t first;
    memcpy(&first, src, sizeof(first));
    if (first != (uint32_t)src[0] * 0x01010101U || src[15 * pitch + 15] != src[0])
        return false;
    const uint8x16_t index = vdupq_n_u8(src[0]);
    uint8x16_t diff = veorq_u8(index, vld1q_u8(src));
    for (unsigned y = 1; y < 16; ++y)
        diff = vorrq_u8(diff, veorq_u8(index, vld1q_u8(src + y * pitch)));
    const uint32x2_t bits = vreinterpret_u32_u8(vorr_u8(vget_low_u8(diff), vget_high_u8(diff)));
    return (vget_lane_u32(bits, 0) | vget_lane_u32(bits, 1)) == 0;
}

// PSMT4 stores the lower nibble first.
template<bool packed>
static inline uint8x16_t GxmIndexRow(const uint8_t *p)
{
    if (!packed)
        return vld1q_u8(p);
    const uint8x8_t pair = vld1_u8(p);
    const auto row = vzip_u8(vand_u8(pair, vdup_n_u8(15)), vshr_n_u8(pair, 4));
    return vcombine_u8(row.val[0], row.val[1]);
}

// Morton order alternates two rows first, then two columns, then
// the next two rows. Four vectors describe four adjacent 4x4 squares.
template<bool packed>
static inline void GxmIndexTile(uint8_t *tile, const uint8_t *src, unsigned pitch)
{
    for (unsigned group = 0; group < 4; ++group)
    {
        const uint8_t *p = src + 4 * group * pitch;
        const auto a = vzipq_u8(GxmIndexRow<packed>(p), GxmIndexRow<packed>(p + pitch));
        const auto b = vzipq_u8(GxmIndexRow<packed>(p + 2 * pitch), GxmIndexRow<packed>(p + 3 * pitch));
        const auto c = vzipq_u32(vreinterpretq_u32_u8(a.val[0]), vreinterpretq_u32_u8(b.val[0]));
        const auto d = vzipq_u32(vreinterpretq_u32_u8(a.val[1]), vreinterpretq_u32_u8(b.val[1]));
        auto row = tile + ((group & 1) << 4) + ((group >> 1) << 6);
        vst1q_u8(row +   0, vreinterpretq_u8_u32(c.val[0]));
        vst1q_u8(row +  32, vreinterpretq_u8_u32(c.val[1]));
        vst1q_u8(row + 128, vreinterpretq_u8_u32(d.val[0]));
        vst1q_u8(row + 160, vreinterpretq_u8_u32(d.val[1]));
    }
}

// Match ScanRgba8AlphaFlags using the alpha values actually written.
// Unsigned byte subtraction sends 0 and 1 to 254 and 255, leaving
// precisely 2 through 244 below 243 after subtraction.
struct GxmIndexedAlpha
{
    uint8x8_t alpha = vdup_n_u8(255);
    uint8x8_t shifted = vdup_n_u8(255);

    void observe(uint8x8_t a)
    {
        alpha = vmin_u8(alpha, a);
        shifted = vmin_u8(shifted, vsub_u8(a, vdup_n_u8(2)));
    }

    void merge(bool *cutout, bool *semi) const
    {
        auto m = vpmin_u8(alpha, shifted);
        m = vpmin_u8(m, m);
        m = vpmin_u8(m, m);
        *cutout |= vget_lane_u8(m, 0) <= 1;
        *semi |= vget_lane_u8(m, 1) < 243;
    }
};

struct GxmClut16
{
    uint8x8x2_t channel[4];
    GxmIndexedAlpha used;

    explicit GxmClut16(const uint32_t *palette)
    {
        const auto rgba = vld4q_u8((const uint8_t *)palette);
        for (unsigned c = 0; c < 4; ++c)
            channel[c] = {{vget_low_u8(rgba.val[c]), vget_high_u8(rgba.val[c])}};
    }

    void store(uint32_t *dst, uint8x8_t index)
    {
        const uint8x8x4_t rgba = {{
            vtbl2_u8(channel[0], index), vtbl2_u8(channel[1], index),
            vtbl2_u8(channel[2], index), vtbl2_u8(channel[3], index)}};
        used.observe(rgba.val[3]);
        vst4_u8((uint8_t *)dst, rgba);
    }
};

// One 8x8 block of indices in Morton order. Keep 256-colour lookups
// in L1 and write full sequential bursts to GPU memory.
#if defined(__GNUC__) && !defined(__clang__)
// GCC 15 otherwise widens the indices and copies the palette gathers
// through the stack before writing the same pixels to the tile.
__attribute__((optimize("no-tree-slp-vectorize", "no-tree-loop-vectorize")))
#endif
static void GxmExpandPalette256(uint32_t *dst, const uint8_t *indices, const uint32_t *palette,
                                bool *cutout, bool *semi)
{
    alignas(16) uint32_t tile[64];
    for (unsigned j = 0; j < 64; j += 8)
    {
        tile[j + 0] = palette[indices[j + 0]];
        tile[j + 1] = palette[indices[j + 1]];
        tile[j + 2] = palette[indices[j + 2]];
        tile[j + 3] = palette[indices[j + 3]];
        tile[j + 4] = palette[indices[j + 4]];
        tile[j + 5] = palette[indices[j + 5]];
        tile[j + 6] = palette[indices[j + 6]];
        tile[j + 7] = palette[indices[j + 7]];
    }
    if (!*cutout || !*semi)
    {
        GxmIndexedAlpha used;
        for (unsigned j = 0; j < 64; j += 8)
            used.observe(vld4_u8((const uint8_t *)(tile + j)).val[3]);
        used.merge(cutout, semi);
    }
    for (unsigned j = 0; j < 64; j += 16)
        vst1q_u32_x4(dst + j, vld1q_u32_x4(tile + j));
}

static inline void GxmFillIndexedTile(uint32_t *dst, uint32_t color)
{
    const uint32x4_t px = vdupq_n_u32(color);
    const uint32x4x4_t batch = {{px, px, px, px}};
    for (unsigned j = 0; j < 256; j += 16)
        vst1q_u32_x4(dst + j, batch);
}

// Match DecodeTim2Texture's zero padding. A transparent CLUT entry may
// have nonzero RGB, so never substitute its colour for a missing pixel.
template<bool packed>
static void GxmIndexedEdge(uint32_t *dst, const uint8_t *src, unsigned pitch,
                           unsigned w, unsigned h, const uint32_t *palette, bool *semi)
{
    // Interleave three row bits and three column bits within an 8x8 block.
    static constexpr uint8_t spread[8] = {0, 1, 4, 5, 16, 17, 20, 21};
    unsigned s = 0;
    for (unsigned block = 0; block < 4; ++block)
    {
        const unsigned x0 = (block >> 1) * 8, y0 = (block & 1) * 8;
        alignas(16) uint32_t tile[64] = {};
        for (unsigned y = y0; y < h && y < y0 + 8; ++y)
        {
            const uint8_t *row = src + y * pitch;
            for (unsigned x = x0; x < w && x < x0 + 8; ++x)
            {
                const unsigned index = packed ? (row[x / 2] >> ((x & 1) * 4)) & 15 : row[x];
                const uint32_t c = palette[index];
                tile[spread[y - y0] + 2 * spread[x - x0]] = c;
                s |= ((c >> 24) - 2U) < 243U;
            }
        }
        for (unsigned j = 0; j < 64; j += 16)
            vst1q_u32_x4(dst + block * 64 + j, vld1q_u32_x4(tile + j));
    }
    *semi |= s != 0;
}

// Power-of-two sides of at least 16 pixels. On a rectangular texture
// the higher Morton bits enumerate squares along the longer axis.
template<bool packed>
static void GxmSwizzleIndexed(uint32_t *dst, const uint8_t *src, const uint32_t *palette,
                               unsigned width, unsigned height, bool *cutout, bool *semi,
                               unsigned image_width, unsigned image_height)
{
    const unsigned side = width < height ? width : height;
    const unsigned pitch = packed ? image_width / 2 : image_width;
    const unsigned length = width > height ? width : height;
    GxmClut16 clut(palette);
    bool small = true;
    bool any_cutout = false, any_semi = false;
    for (unsigned base = 0; base < length; base += side)
    {
        for (unsigned i = 0; i < side * side; i += 256, dst += 256)
        {
            const unsigned x = GxmCompact1By1(i >> 1) + (width > height ? base : 0);
            const unsigned y = GxmCompact1By1(i) + (width > height ? 0 : base);
            if (x >= image_width || y >= image_height)
            {
                any_cutout = true;
                GxmFillIndexedTile(dst, 0);
                continue;
            }
            const uint8_t *p = src + y * pitch + (packed ? x / 2 : x);
            const unsigned w = image_width - x, h = image_height - y;
            if (w < 16 || h < 16)
            {
                any_cutout = true;
                GxmIndexedEdge<packed>(dst, p, pitch, w < 16 ? w : 16, h < 16 ? h : 16,
                                       palette, &any_semi);
                continue;
            }
            if (!packed && GxmUniformIndexed16(p, pitch))
            {
                const uint32_t color = palette[*p];
                const unsigned a = color >> 24;
                any_cutout |= a <= 1U;
                any_semi |= (a - 2U) < 243U;
                GxmFillIndexedTile(dst, color);
                continue;
            }

            alignas(16) uint8_t tile[256];
            GxmIndexTile<packed>(tile, p, pitch);
            // Some 8-bit pictures use only the first 16 entries. Verify
            // each tile before its first write. Stop checking at the
            // first high index and use the full palette from then on.
            if (!packed && small)
                small = GxmIndicesFit16(tile);
            if (small)
            {
                // Keep the lookup and alpha reductions in NEON registers
                // for this tile, then merge the two running minima.
                GxmClut16 local = clut;
                for (unsigned j = 0; j < 256; j += 16)
                {
                    local.store(dst + j, vld1_u8(tile + j));
                    local.store(dst + j + 8, vld1_u8(tile + j + 8));
                }
                clut.used = local.used;
            }
            else
            {
                for (unsigned j = 0; j < 256; j += 64)
                    GxmExpandPalette256(dst + j, tile + j, palette, &any_cutout, &any_semi);
            }
        }
    }
    clut.used.merge(&any_cutout, &any_semi);
    *cutout = any_cutout;
    *semi = any_semi;
}

#endif
