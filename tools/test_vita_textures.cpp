// Synthetic regression tests for the Vita texture upload path. No game data.
#include "../vita/gpu_gxm/gxm_swizzle.h"
#if defined(__ARM_NEON) || defined(__ARM_NEON__)
#include "../vita/gpu_gxm/gxm_indexed512.h"
#endif
#include "mikupan/bake/mikupan_tim2.h"

#include <algorithm>
#include <cassert>
#include <cstdio>
#include <cstring>
#include <vector>

// Map (x, y) to the GPU address, independently of the inverse mapping used
// by the uploader. Rectangles consist of consecutive Morton-ordered squares.
static size_t morton(unsigned x, unsigned y, unsigned side)
{
    size_t index = (x / side + y / side) * side * side;
    for (unsigned bit = 1; bit < side; bit *= 2)
    {
        index += (y & bit) * bit;
        index += (x & bit) * bit * 2;
    }
    return index;
}

static void checkSwizzle(unsigned w, unsigned h, unsigned offset, unsigned padding)
{
    const size_t pitch = w * 4 + padding;
    // End the last row exactly at the allocation boundary for ASan.
    std::vector<uint8_t> bytes(offset + pitch * (h - 1) + w * 4, 0x7d);
    uint8_t* src = bytes.data() + offset;
    std::vector<uint32_t> expected(offset + w * h + 1, 0xabcdef01);
    auto actual = expected;
    for (unsigned y = 0; y < h; ++y)
        for (unsigned x = 0; x < w; ++x)
        {
            const uint32_t pixel = (y << 16) | x;
            std::memcpy(src + pitch * y + x * 4, &pixel, 4);
            expected[offset + morton(x, y, std::min(w, h))] = pixel;
        }
    SwizzleRgba8Pot(actual.data() + offset, src, pitch, w, h);
    assert(actual == expected);
}

// The battle screens use full-size PSMT8 images with a 16x16 RGBA palette.
// Generate the physical CLUT by swapping bits 3 and 4 of each logical index.
static void checkTim2(int log2Width, int log2Height, int width, int height, int colors)
{
    const int w = 1 << log2Width, h = 1 << log2Height;
    MikuPanBake::Tim2Picture p;
    p.tex0 = (8ull << 14) | (0x13ull << 20) | (uint64_t(log2Width) << 26)
             | (uint64_t(log2Height) << 30);
    p.width = width;
    p.height = height;
    p.image_size = width * height;
    p.clut_colors = colors;
    p.clut_size = colors * 4;
    std::vector<uint8_t> indices(1 + p.image_size), palette(3 + p.clut_size);
    p.image = indices.data() + 1;
    p.clut = palette.data() + 3;
    for (int i = 0; i < colors; ++i)
    {
        const int physical = (i & ~24) | ((i & 8) << 1) | ((i & 16) >> 1);
        uint8_t* c = palette.data() + 3 + physical * 4;
        c[0] = i;
        c[1] = 255 - i;
        c[2] = i ^ 0x5a;
        c[3] = i;
    }
    for (int i = 0; i < width * height; ++i)
        indices[1 + i] = (i * 73 + 19) % colors;

    std::vector<uint8_t> rgba(1 + w * h * 4 + 1, 0xbd);
    auto decode = [&] { return MikuPanBake::DecodeTim2Texture(p, p, p.tex0, rgba.data() + 1); };
    assert(decode());
    assert(rgba.front() == 0xbd && rgba.back() == 0xbd);
    for (int y = 0; y < h; ++y)
        for (int x = 0; x < w; ++x)
        {
            const uint8_t* c = rgba.data() + 1 + (y * w + x) * 4;
            if (x >= width || y >= height)
                assert(!(c[0] | c[1] | c[2] | c[3]));
            else
            {
                const int i = indices[1 + y * width + x];
                assert(c[0] == i && c[1] == 255 - i && c[2] == (i ^ 0x5a));
                assert(c[3] == std::min(255, 2 * i));
            }
        }

    // A truncated image, a truncated CLUT or a missing colour must fail.
    --p.image_size;
    assert(!decode());
    ++p.image_size;
    --p.clut_size;
    assert(!decode());
    ++p.clut_size;
    if (colors < 256)
    {
        indices[1] = 255;
        assert(!decode());
    }
}

#if defined(__ARM_NEON) || defined(__ARM_NEON__)
// Check rectangles in both directions, including a late high palette
// index, unaligned rows and colours whose RGB is nonzero at zero alpha.
template<bool packed>
static void checkIndexedRect(unsigned w, unsigned h, unsigned mode,
                             unsigned iw, unsigned ih)
{
    const unsigned size = iw * ih;
    uint32_t palette[packed ? 16 : 256];
    const unsigned alpha[] = {0, 1, 2, 244, 245, 255};
    for (unsigned i = 0; i < (packed ? 16 : 256); ++i)
        palette[i] = (alpha[i % 6] << 24) | (0x123456u + i * 57);

    std::vector<uint8_t> input(1 + size / (packed ? 2 : 1));
    uint8_t *src = input.data() + 1;
    std::vector<uint32_t> result(w * h + 2, 0xdecafbad), expected(result);
    std::fill_n(expected.data() + 1, w * h, 0u);
    bool cut = iw < w || ih < h, semi = false;
    for (unsigned y = 0; y < ih; ++y)
        for (unsigned x = 0; x < iw; ++x)
        {
            const unsigned i = y * iw + x;
            unsigned index = (x * 7 + y * 13 + 3) & 15;
            if (mode == 0) index = 4;
            if (mode == 1) index = i == size - 2 ? 1 : 5;
            if (mode == 2) index = i == size - 3 ? 3 : 4;
            if (!packed && mode == 4 && i == size - 5) index = 255;
            if (!packed && mode == 5) index = (x * 73 + y * 151) & 255;
            if (packed)
                src[i / 2] |= (uint8_t)(index << ((i & 1) * 4));
            else
                src[i] = (uint8_t)index;
            const uint32_t color = palette[index], a = color >> 24;
            expected[1 + morton(x, y, std::min(w, h))] = color;
            cut |= a <= 1;
            semi |= a >= 2 && a < 245;
        }
    bool got_cut = !cut, got_semi = !semi;
    GxmSwizzleIndexed<packed>(result.data() + 1, src, palette, w, h, &got_cut, &got_semi, iw, ih);
    assert(result == expected && got_cut == cut && got_semi == semi);
}

static void checkIndexed512()
{
    constexpr unsigned side = 512, count = side * side;
    std::vector<uint8_t> indices(count + 1);
    uint8_t* src = indices.data() + 1;
    std::vector<uint32_t> out(count + 2, 0x12345678);
    uint32_t palette[256];
    for (unsigned i = 0; i < 256; ++i)
        palette[i] = (i << 24) | (i * 197 + 0x401020);
    auto check = [&](bool cut, bool semi) {
        bool got_cut = !cut, got_semi = !semi;
        GxmSwizzleIndexed<false>(out.data() + 1, src, palette, side, side, &got_cut, &got_semi, side, side);
        assert(got_cut == cut && got_semi == semi);
        assert(out.front() == 0x12345678 && out.back() == 0x12345678);
        for (unsigned y = 0; y < side; ++y)
            for (unsigned x = 0; x < side; ++x)
                assert(out[1 + morton(x, y, side)] == palette[src[y * side + x]]);
    };
    // Unused palette entries must not set either flag. A single changed
    // texel inside the last tile must prevent the uniform-colour shortcut.
    std::fill_n(src, count, 245);
    check(false, false);
    src[count - 7 * side - 6] = 244;
    check(false, true);
    std::fill_n(src, count, 1);
    check(true, false);
    src[count - 1] = 2;
    check(true, true);
    for (unsigned y = 0; y < side; ++y)
        for (unsigned x = 0; x < side; ++x)
            src[y * side + x] = (uint8_t)(x * 73 + y * 137 + 19);
    check(true, true);
}
#endif

// Address a pixel through the 32x32 tile grid. Check padding before,
// between and after rows as well as a partial bottom or right tile.
static void checkReadback(unsigned w, unsigned h, unsigned pitch, unsigned offset,
                          unsigned shift = 0, unsigned extra_tiles = 0)
{
    const unsigned stride = ((w + 31) & ~31u) + 32 * extra_tiles;
    const size_t size = (size_t)stride * ((h + 31) & ~31u) * 4;
    std::vector<uint8_t> storage(size + 31 + shift);
    uint8_t *in = storage.data() + ((-(uintptr_t)storage.data()) & 31u) + shift;
    for (size_t i = 0; i < size; ++i)
        in[i] = (uint8_t)((i * 73) ^ (i >> 7) ^ (i >> 12));
    std::vector<uint8_t> out((size_t)(h + 1) * pitch * 4 + 16, 0xad), ref(out);
    for (unsigned y = 0; y < h; ++y)
        for (unsigned x = 0; x < w; ++x)
        {
            size_t tile = (y / 32) * (stride / 32) + x / 32;
            size_t px = tile * 1024 + (y % 32) * 32 + x % 32;
            memcpy(ref.data() + offset + (y * pitch + x) * 4, in + px * 4, 4);
        }
    GxmReadTiledRgba8(in, stride, w, h, out.data() + offset, pitch);
    assert(out == ref);
}

int main()
{
    for (unsigned w = 1; w <= 96; ++w)
        for (unsigned h = 1; h <= 65; ++h)
            checkReadback(w, h, w + h % 7, (w + h) % 16);
    for (unsigned i = 0; i < 16; ++i)
    {
        checkReadback(640, 224, 640, i);
        checkReadback(384, 256, 384, i);
        checkReadback(672, 384, 672, i);
        checkReadback(960, 544, 960, i);
    }
    checkReadback(959, 543, 975, 3);
    for (unsigned shift = 0; shift < 32; ++shift)
    {
        checkReadback(63, 45, 70, shift % 16, shift, 2);
        checkReadback(640, 224, 640, shift % 16, shift, 12); // 1024-pixel fade target
    }
    std::puts("Vita tiled RGBA8 readback and padding passed");
    for (unsigned w : {1u, 4u, 8u, 16u, 64u, 512u})
        for (unsigned h : {2u, 4u, 8u, 32u, 128u, 512u})
            for (unsigned i = 0; i < 16; ++i)
                checkSwizzle(w, h, i, i * 5 % 16);
    checkTim2(9, 9, 512, 512, 256);
    checkTim2(6, 5, 64, 32, 256);
    checkTim2(1, 3, 2, 8, 256);
    checkTim2(6, 5, 63, 31, 256);
    checkTim2(6, 5, 65, 33, 256);
    checkTim2(6, 5, 64, 32, 128);
#if defined(__ARM_NEON) || defined(__ARM_NEON__)
    checkIndexed512();
    for (unsigned w : {16u, 32u, 64u, 128u, 512u})
        for (unsigned h : {16u, 32u, 64u, 128u, 512u})
            for (unsigned mode = 0; mode < 6; ++mode)
            {
                checkIndexedRect<false>(w, h, mode, w, h);
                checkIndexedRect<true>(w, h, mode, w, h);
                checkIndexedRect<false>(w, h, mode, w - 3, h - 1);
                checkIndexedRect<true>(w, h, mode, w - 2, h - 5);
                checkIndexedRect<false>(w, h, mode, 1, 1);
                checkIndexedRect<true>(w, h, mode, 2, 1);
            }
    std::puts("Vita swizzle (NEON and scalar), indexed PSMT4/PSMT8 and TIM2 passed");
#else
    std::puts("Vita swizzle (scalar) and TIM2 PSMT8 passed");
#endif
}
