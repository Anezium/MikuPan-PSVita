// Test the integer rounding corrections independently of the engine.
#include <cstdlib>
#include <cstdint>
#include <cstdio>

#include "graphics/graph3d/sg_prerender_neon.h"

namespace
{
constexpr uint32_t hidden = 1u << 23;
constexpr uint32_t signBit = 1u << 31;

uint32_t expectedInverse(uint32_t input)
{
    const unsigned exponent = input >> 23;
    const unsigned m = (input & (hidden - 1)) + hidden;
    const unsigned n = unsigned(((1ULL << 47) + m / 2) / m);
    return ((252 - exponent) << 23) + n;
}

uint32_t expectedColor(uint32_t input)
{
    const uint32_t v = input & ~signBit;
    const uint32_t sign = input & signBit;
    if (v < 0x047f0000u) return sign;
    const unsigned m = (v & (hidden - 1)) + hidden;
    const int shift = m >= 0xff0000u ? 7 : 8;
    const auto n = ((uint64_t(m) << shift) + 127) / 255;
    return sign | (uint32_t(n) + ((v >> 23) - shift - 1) * hidden);
}

void equal(const char *op, uint32_t input, uint32_t actual, uint32_t expected)
{
    if (actual != expected)
    {
        std::fprintf(stderr, "%s input %08x, got %08x, expected %08x\n", op, input, actual, expected);
        std::abort();
    }
}

void check(uint32x4_t input, bool reciprocal)
{
    const auto x = vreinterpretq_f32_u32(input);
    const auto colors = vreinterpretq_u32_f32(PreRenderMath::Divide255(x));
    const auto negative = veorq_u32(input, vdupq_n_u32(signBit));
    const auto darker = vreinterpretq_u32_f32(PreRenderMath::Divide255(vreinterpretq_f32_u32(negative)));
    for (int i = 0; i < 4; ++i)
    {
        equal("colour", input[i], colors[i], expectedColor(input[i]));
        equal("negative", negative[i], darker[i], expectedColor(negative[i]));
    }
    if (!reciprocal) return;

    const auto inv = vreinterpretq_u32_f32(PreRenderMath::Inverse(x));
    // ARMv7 may round the product in VRECPS before subtracting it.
    // Reproduce that path as well when testing on ARM64.
    auto approx = vrecpeq_f32(x);
    for (int step = 0; step < 2; ++step)
        approx = vmulq_f32(approx, vsubq_f32(vdupq_n_f32(2.0f), vmulq_f32(x, approx)));
    const auto split = PreRenderMath::Correct(input, vreinterpretq_u32_f32(approx));
    for (int i = 0; i < 4; ++i)
    {
        const auto expected = expectedInverse(input[i]);
        equal("inverse", input[i], inv[i], expected);
        equal("split", input[i], split[i], expected);
    }
}
} // namespace

int main()
{
    // Cover every significand, both distance limits, a power-of-two
    // boundary, the smallest non-flushed quotient and both signs of zero.
    const uint32_t exponents[] = {0, 7, 8, 9, 37, 126, 127, 128, 216, 254};
    for (uint32_t e : exponents)
    {
        for (uint32_t k = 0; k < hidden; k += 4)
        {
            const uint32_t x = e * hidden + k;
            const uint32x4_t input = {x, x + 1, x + 2, x + 3};
            check(input, e >= 37 && e < 217);
        }
    }
    std::puts("Vita lighting arithmetic passed for 167772160 colours and 41943040 reciprocal distances");
}
