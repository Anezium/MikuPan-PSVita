#pragma once
#include <arm_neon.h>

// Four independent vertices. The scalar path handles other rounding
// modes and all distances outside the normal input and output domain.
namespace PreRenderMath
{
inline static uint32x4_t Significant(uint32x4_t bits)
{
    return vorrq_u32(vandq_u32(bits, vdupq_n_u32(0x7fffffU)), vdupq_n_u32(0x800000U));
}

inline static uint32x4_t Correct(uint32x4_t d, uint32x4_t y)
{
    // At exponent -e-1 the exact significand of 1/d is 2^47 / m.
    // Keep this scale through the power-of-two boundary. q may equal 2^24.
    const auto m = Significant(d);
    const auto q = vaddq_u32(y, vsubq_u32(vandq_u32(d, vdupq_n_u32(0x7f800000U)),
                                          vdupq_n_u32(0x7e000000U)));
    // Two reciprocal steps put q within a few units. The low product
    // gives the entire signed residual because 2^47 is zero modulo 2^32.
    // There is no tie. An odd multiple of m cannot be 2^48.
    auto r = vmlaq_u32(vshrq_n_u32(m, 1), m, q);
#if defined(__GNUC__) && !defined(__clang__)
#pragma GCC unroll 2
#endif
    for (int i = 0; i < 2; ++i)
    {
        const auto sign = vreinterpretq_u32_s32(vshrq_n_s32(vreinterpretq_s32_u32(r), 31));
        const auto high = vcgeq_s32(vreinterpretq_s32_u32(r), vreinterpretq_s32_u32(m));
        const auto step = vsubq_u32(high, sign);
        y = vaddq_u32(y, step);
        if (!i) r = vmlaq_u32(r, m, step);
    }
    return y;
}

inline static float32x4_t Inverse(float32x4_t d)
{
    auto y = vrecpeq_f32(d);
    y = vmulq_f32(y, vrecpsq_f32(d, y));
    y = vmulq_f32(y, vrecpsq_f32(d, y));
    return vreinterpretq_f32_u32(Correct(vreinterpretq_u32_f32(d), vreinterpretq_u32_f32(y)));
}

inline static float32x4_t Divide255(float32x4_t color)
{
    // For significand m < 255 * 2^16 the quotient has exponent e-8
    // and rounded significand m + floor((m+127)/255). Otherwise use
    // e-7 and floor((m + floor((m+255)/255))/2). There are no ties.
    // These two shift-adds divide the biased, bounded numerator by 255.
    // All 2^23 significands are exercised by the arithmetic test.
    const auto bits = vreinterpretq_u32_f32(color);
    const auto m = Significant(bits);
    const auto high = vcgeq_u32(m, vdupq_n_u32(0xff0000U));
    auto t = vaddq_u32(m, vsubq_u32(vdupq_n_u32(128), vshlq_n_u32(high, 7)));
    t = vsraq_n_u32(t, t, 8);
    t = vsraq_n_u32(t, t, 16);
    const auto q = vshlq_u32(vsraq_n_u32(m, t, 8), vreinterpretq_s32_u32(high));
    const auto delta = vshlq_n_u32(vaddq_u32(vdupq_n_u32(8), high), 23);
    const auto z = vsubq_u32(vaddq_u32(bits, q), vaddq_u32(m, delta));
    // Preserve signed zero. With flush-to-zero active a subnormal result
    // is zero as well. 0x047f0000 is the representation of 255 * 2^-126.
    const auto sign = vdupq_n_u32(0x80000000U);
    const auto tiny = vcltq_u32(vbicq_u32(bits, sign), vdupq_n_u32(0x047f0000U));
    return vreinterpretq_f32_u32(vbslq_u32(tiny, vandq_u32(bits, sign), z));
}
}
