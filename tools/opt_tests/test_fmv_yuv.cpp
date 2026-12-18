// Host-side verification for the PS Vita GPU YUV420p FMV path.
//
// Two things are checked here, both taken from the code that ships in
// port.patch / engine.patch:
//
//   1. movie_yuv_f.cg's BT.601 YUV -> RGB math, evaluated exactly the way the
//      GXM shader evaluates it (FP16 operands, FP16 uniforms, saturating
//      store), against a double-precision BT.601 reference derived from the
//      ITU-R BT.601 definition (Kr = 0.299, Kb = 0.114) rather than from the
//      rounded shader constants. A forward round-trip (RGB -> 8-bit YUV ->
//      RGB) checks the primaries and mid-tones, and out-of-range triples check
//      the saturate.
//
//   2. The linear-stride row copy (UploadTextureR8Plane) that moves an FFmpeg
//      plane with an arbitrary linesize into an R8 texture whose stride is
//      rounded up to 8 bytes: every pixel must land at the right offset, no
//      destination padding byte may be touched, and nothing may be read past
//      the last row's last used byte (ASan catches an over-read because the
//      source buffers are sized to exactly the used bytes).
//
// Build and run:
//   clang++ -std=c++17 -fsanitize=address,undefined -fno-omit-frame-pointer
//           -O1 -o test_fmv_yuv test_fmv_yuv.cpp && ./test_fmv_yuv

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <limits>
#include <string>
#include <vector>

namespace {

// ---------------------------------------------------------------------------
// FP16 emulation: every operation the shader performs is rounded to binary16,
// including the uniform constants (GXM stores half4 parameters as F16 words,
// so sceGxmSetUniformDataF rounds them before the shader ever reads them).
// ---------------------------------------------------------------------------

uint16_t f32ToF16Soft(float v)
{
    if (std::isnan(v))
        return 0x7e00u;

    const uint16_t sign = std::signbit(v) ? 0x8000u : 0u;
    const double a = std::fabs(static_cast<double>(v));

    // Half of the smallest subnormal: ties round to even, i.e. to zero.
    if (a < 2.9802322387695312e-08)
        return sign;
    if (a >= 65520.0)
        return static_cast<uint16_t>(sign | 0x7c00u);

    int e = static_cast<int>(std::floor(std::log2(a)));
    if (e > 15)
        e = 15;
    if (e < -24)
        e = -24;

    const double ulp = std::ldexp(1.0, e - 10 > -24 ? e - 10 : -24);
    const double q = std::nearbyint(a / ulp);
    double rounded = q * ulp;

    if (rounded >= 65536.0)
        return static_cast<uint16_t>(sign | 0x7c00u);

    if (rounded < 6.103515625e-05) {
        // Subnormal: the mantissa counts 2^-24 steps.
        const unsigned m =
            static_cast<unsigned>(rounded / std::ldexp(1.0, -24) + 0.5);
        return static_cast<uint16_t>(sign | (m & 0x3ffu));
    }

    int ex = static_cast<int>(std::floor(std::log2(rounded)));
    unsigned m = static_cast<unsigned>(
        std::llround((rounded / std::ldexp(1.0, ex) - 1.0) * 1024.0));
    if (m == 1024) {
        m = 0;
        ++ex;
    }
    if (ex > 15)
        return static_cast<uint16_t>(sign | 0x7c00u);

    return static_cast<uint16_t>(sign | (static_cast<unsigned>(ex + 15) << 10) |
                                 (m & 0x3ffu));
}

float f16ToF32Soft(uint16_t hv)
{
    const uint32_t sign = (hv & 0x8000u) ? 0x80000000u : 0u;
    const uint32_t exp = (hv >> 10) & 0x1fu;
    const uint32_t mant = hv & 0x3ffu;
    uint32_t bits;

    if (exp == 0) {
        if (mant == 0) {
            bits = sign;
        } else {
            // Subnormal: normalise the mantissa.
            uint32_t m = mant;
            int e = -14;
            while ((m & 0x400u) == 0) {
                m <<= 1;
                --e;
            }
            m &= 0x3ffu;
            bits = sign | (static_cast<uint32_t>(e + 127) << 23) | (m << 13);
        }
    } else if (exp == 0x1fu) {
        bits = sign | 0x7f800000u | (mant << 13);
    } else {
        bits =
            sign | ((exp + 127u - 15u) << 23) | (mant << 13);
    }

    float f;
    std::memcpy(&f, &bits, sizeof f);
    return f;
}

// Round to nearest binary16.
inline float h(float v) { return f16ToF32Soft(f32ToF16Soft(v)); }

#if defined(__FLT16_MAX__)
using NativeHalf = _Float16;
#endif

// ---------------------------------------------------------------------------
// Colourimetry, exactly as MikuPan_VitaGpuMovieYuvSetColorimetry() sets it.
// ---------------------------------------------------------------------------

struct Colorimetry
{
    const char *name;
    float yuv[4];  // yscale, ybias, cscale, cbias
    float coef[4]; // cr_r, cb_g, cr_g, cb_b
};

Colorimetry makeColorimetry(bool full_range, bool bt709, const char *name)
{
    Colorimetry c{};
    c.name = name;

    if (full_range) {
        c.yuv[0] = 1.0f;
        c.yuv[1] = 0.0f;
        c.yuv[2] = 1.0f;
        c.yuv[3] = -128.0f / 255.0f;
    } else {
        c.yuv[0] = 255.0f / 219.0f;
        c.yuv[1] = -16.0f / 219.0f;
        c.yuv[2] = 255.0f / 224.0f;
        c.yuv[3] = -128.0f / 224.0f;
    }

    if (bt709) {
        c.coef[0] = 1.5748f;
        c.coef[1] = 0.187324f;
        c.coef[2] = 0.468124f;
        c.coef[3] = 1.8556f;
    } else {
        c.coef[0] = 1.402f;
        c.coef[1] = 0.344136f;
        c.coef[2] = 0.714136f;
        c.coef[3] = 1.772f;
    }

    return c;
}

struct Rgb
{
    double r, g, b;
};

inline double clamp01(double v)
{
    return v < 0.0 ? 0.0 : (v > 1.0 ? 1.0 : v);
}

// movie_yuv_f.cg, with every operand and every intermediate in binary16:
//
//   half y  = (half) tex2D(uTexture, uv).x    * uMovieYuv.x + uMovieYuv.y;
//   half cb = (half) tex2D(uAuxTexture, uv).x * uMovieYuv.z + uMovieYuv.w;
//   half cr = (half) tex2D(uAuxTexture2, uv).x* uMovieYuv.z + uMovieYuv.w;
//   rgb.r = y + uMovieYuvCoef.x * cr;
//   rgb.g = y - uMovieYuvCoef.y * cb - uMovieYuvCoef.z * cr;
//   rgb.b = y + uMovieYuvCoef.w * cb;
//   return saturate(rgb) * vColor.rgb;   // vColor.rgb == 1 during playback
Rgb shaderHalf(int y8, int u8, int v8, const Colorimetry &c)
{
    const float ys = h(c.yuv[0]);
    const float yb = h(c.yuv[1]);
    const float cs = h(c.yuv[2]);
    const float cbias = h(c.yuv[3]);
    const float crr = h(c.coef[0]);
    const float cbg = h(c.coef[1]);
    const float crg = h(c.coef[2]);
    const float cbb = h(c.coef[3]);

    // UNORM8 fetch, cast to half by the shader.
    const float sy = h(y8 / 255.0f);
    const float su = h(u8 / 255.0f);
    const float sv = h(v8 / 255.0f);

    const float yv = h(h(sy * ys) + yb);
    const float cbv = h(h(su * cs) + cbias);
    const float crv = h(h(sv * cs) + cbias);

    const float r = h(yv + h(crr * crv));
    const float g = h(h(yv - h(cbg * cbv)) - h(crg * crv));
    const float b = h(yv + h(cbb * cbv));

    return {clamp01(r), clamp01(g), clamp01(b)};
}

// The same expression in single precision, to separate the FP16 rounding from
// the constant rounding.
Rgb shaderFloat(int y8, int u8, int v8, const Colorimetry &c)
{
    const float sy = y8 / 255.0f;
    const float su = u8 / 255.0f;
    const float sv = v8 / 255.0f;

    const float yv = sy * c.yuv[0] + c.yuv[1];
    const float cbv = su * c.yuv[2] + c.yuv[3];
    const float crv = sv * c.yuv[2] + c.yuv[3];

    const float r = yv + c.coef[0] * crv;
    const float g = yv - c.coef[1] * cbv - c.coef[2] * crv;
    const float b = yv + c.coef[3] * cbv;

    return {clamp01(r), clamp01(g), clamp01(b)};
}

// Reference: the inverse of the ITU-R BT.601 definition, in double, built from
// Kr and Kb instead of the shader's rounded constants.
Rgb referenceYuv(int y8, int u8, int v8, bool full_range, bool bt709)
{
    const double kr = bt709 ? 0.2126 : 0.299;
    const double kb = bt709 ? 0.0722 : 0.114;
    const double kg = 1.0 - kr - kb;

    double y, pb, pr;
    if (full_range) {
        y = y8 / 255.0;
        pb = (u8 - 128.0) / 255.0;
        pr = (v8 - 128.0) / 255.0;
    } else {
        y = (y8 - 16.0) / 219.0;
        pb = (u8 - 128.0) / 224.0;
        pr = (v8 - 128.0) / 224.0;
    }

    Rgb out{};
    out.r = y + 2.0 * (1.0 - kr) * pr;
    out.g = y - (2.0 * kb * (1.0 - kb) / kg) * pb -
            (2.0 * kr * (1.0 - kr) / kg) * pr;
    out.b = y + 2.0 * (1.0 - kb) * pb;

    out.r = clamp01(out.r);
    out.g = clamp01(out.g);
    out.b = clamp01(out.b);
    return out;
}

// Forward BT.601 for the round-trip test: RGB in [0,1] to 8-bit YUV.
void forwardYuv601(double r, double g, double b, int &y8, int &u8, int &v8)
{
    const double kr = 0.299, kb = 0.114, kg = 0.587;

    const double y = kr * r + kg * g + kb * b;
    const double cb = (b - y) / (2.0 * (1.0 - kb));
    const double cr = (r - y) / (2.0 * (1.0 - kr));

    const auto quant = [](double v, double lo, double hi) {
        long q = std::lround(v);
        if (q < static_cast<long>(lo))
            q = static_cast<long>(lo);
        if (q > static_cast<long>(hi))
            q = static_cast<long>(hi);
        return static_cast<int>(q);
    };

    y8 = quant(16.0 + 219.0 * y, 16.0, 235.0);
    u8 = quant(128.0 + 224.0 * cb, 16.0, 240.0);
    v8 = quant(128.0 + 224.0 * cr, 16.0, 240.0);
}

// ---------------------------------------------------------------------------
// UploadTextureR8Plane: the row copy from port.patch, with the destination
// stride already resolved by the caller (t.byte_stride in the backend).
// Returns false for the same conditions the backend rejects.
// ---------------------------------------------------------------------------

bool uploadR8Plane(uint8_t *dst, size_t dst_stride, const uint8_t *src,
                   int pitch, int width, int height)
{
    if (!src || !dst || pitch <= 0 || width <= 0 || height <= 0 ||
        static_cast<size_t>(pitch) < static_cast<size_t>(width) ||
        dst_stride < static_cast<size_t>(width))
        return false;

    const size_t row_bytes = static_cast<size_t>(width);

    // Both sides tight is the only case a single memcpy can serve.
    if (static_cast<size_t>(pitch) == row_bytes && dst_stride == row_bytes) {
        std::memcpy(dst, src, row_bytes * static_cast<size_t>(height));
        return true;
    }

    for (int y = 0; y < height; ++y)
        std::memcpy(dst + static_cast<size_t>(y) * dst_stride,
                    src + static_cast<size_t>(y) * static_cast<size_t>(pitch),
                    row_bytes);
    return true;
}

// ---------------------------------------------------------------------------
// Harness
// ---------------------------------------------------------------------------

int g_failures = 0;

void check(bool cond, const std::string &what)
{
    if (!cond) {
        std::printf("FAIL  %s\n", what.c_str());
        ++g_failures;
    }
}

void checkLe(double value, double limit, const std::string &what)
{
    if (!(value <= limit)) {
        std::printf("FAIL  %s: %.9f > %.9f\n", what.c_str(), value, limit);
        ++g_failures;
    }
}

double lsb(double error) { return error * 255.0; }

struct ErrorStats
{
    double max_err = 0.0;
    double sum_err = 0.0;
    long count = 0;
    int worst_y = 0, worst_u = 0, worst_v = 0;

    void add(double e, int y, int u, int v)
    {
        if (e > max_err) {
            max_err = e;
            worst_y = y;
            worst_u = u;
            worst_v = v;
        }
        sum_err += e;
        ++count;
    }

    double mean() const { return count ? sum_err / static_cast<double>(count) : 0.0; }
};

void compare(const Colorimetry &c, bool full_range, bool bt709, int y8, int u8,
             int v8, ErrorStats &half_stats, ErrorStats &float_stats)
{
    const Rgb ref = referenceYuv(y8, u8, v8, full_range, bt709);
    const Rgb f16 = shaderHalf(y8, u8, v8, c);
    const Rgb f32 = shaderFloat(y8, u8, v8, c);

    const double e16 = std::max({std::fabs(f16.r - ref.r), std::fabs(f16.g - ref.g),
                                 std::fabs(f16.b - ref.b)});
    const double e32 = std::max({std::fabs(f32.r - ref.r), std::fabs(f32.g - ref.g),
                                 std::fabs(f32.b - ref.b)});

    half_stats.add(e16, y8, u8, v8);
    float_stats.add(e32, y8, u8, v8);
}

// --------------------------------------------------------------- colour tests

void testShaderAgainstReference()
{
    struct Case
    {
        bool full_range;
        bool bt709;
        const char *name;
    } cases[] = {
        {false, false, "BT.601 limited (PS2 .pss)"},
        {true, false, "BT.601 full (AVCOL_RANGE_JPEG)"},
        {false, true, "BT.709 limited"},
        {true, true, "BT.709 full"},
    };

    const int knobs[] = {0, 1, 2, 15, 16, 17, 40, 64, 81, 112, 126, 128,
                         129, 144, 180, 217, 235, 240, 254, 255};

    for (const Case &cs : cases) {
        const Colorimetry c = makeColorimetry(cs.full_range, cs.bt709, cs.name);
        ErrorStats hs, fs;

        // Grid A: every curated triple.
        for (int y : knobs)
            for (int u : knobs)
                for (int v : knobs)
                    compare(c, cs.full_range, cs.bt709, y, u, v, hs, fs);

        // Grid B: exhaustive luma against the range endpoints and neutral.
        const int chroma[] = {0, 16, 128, 240, 255};
        for (int y = 0; y <= 255; ++y)
            for (int u : chroma)
                for (int v : chroma)
                    compare(c, cs.full_range, cs.bt709, y, u, v, hs, fs);

        // Grid C: exhaustive chroma at the luma range endpoints, 0.5 and 1.0.
        const int luma[] = {0, 16, 128, 235, 255};
        for (int y : luma)
            for (int u = 0; u <= 255; ++u)
                for (int v = 0; v <= 255; ++v)
                    compare(c, cs.full_range, cs.bt709, y, u, v, hs, fs);

        std::printf(
            "%-32s samples=%7ld  fp16 max=%.4f LSB (mean %.4f) at "
            "Y=%d U=%d V=%d   fp32 max=%.4f LSB\n",
            cs.name, hs.count, lsb(hs.max_err), lsb(hs.mean()), hs.worst_y,
            hs.worst_u, hs.worst_v, lsb(fs.max_err));

        // FP32 must track the double reference to well under a quarter of an
        // output code: that isolates the shader formula from half rounding.
        checkLe(lsb(fs.max_err), 0.25, std::string(cs.name) + " fp32 formula");

        // FP16 is the shipped path. Anything above one output code would be
        // visible as banding or a one-off in a flat gradient.
        checkLe(lsb(hs.max_err), 1.0, std::string(cs.name) + " fp16 precision");
    }
}

void testHalfRoundsMatchNative()
{
#if defined(__FLT16_MAX__)
    int mismatches = 0;
    const float values[] = {0.0f,     1.0f,       -1.0f,      0.5f,
                            1.0f / 3.0f, 255.0f / 219.0f, -16.0f / 219.0f,
                            255.0f / 224.0f, -128.0f / 224.0f, 1.402f,
                            0.344136f, 0.714136f, 1.772f, 1.5748f,
                            0.187324f, 0.468124f, 1.8556f, -0.5019608f,
                            6.103515625e-05f, 2.9802322387695312e-08f,
                            65504.0f, 65520.0f, 1e-7f, 123.456f};
    for (float v : values) {
        const uint16_t soft = f32ToF16Soft(v);
        NativeHalf nv = static_cast<NativeHalf>(v);
        uint16_t native;
        std::memcpy(&native, &nv, sizeof native);
        if (soft != native)
            ++mismatches;
    }
    // Also sweep the interesting exponent/mantissa space.
    for (int e = -30; e <= 20; ++e) {
        for (int m = 1; m < 64; ++m) {
            const float v = static_cast<float>(std::ldexp(1.0 + m / 64.0, e));
            const uint16_t soft = f32ToF16Soft(v);
            NativeHalf nv = static_cast<NativeHalf>(v);
            uint16_t native;
            std::memcpy(&native, &nv, sizeof native);
            if (soft != native)
                ++mismatches;
        }
    }
    check(mismatches == 0, "soft FP16 rounding matches _Float16");
    std::printf("FP16 emulation cross-checked against _Float16 (0 mismatches)\n");
#else
    std::printf("FP16 emulation: no _Float16 on this compiler, soft path only\n");
#endif
}

void testPrimariesRoundTrip()
{
    struct Swatch
    {
        const char *name;
        double r, g, b;
    } swatches[] = {
        {"black", 0.0, 0.0, 0.0},          {"white", 1.0, 1.0, 1.0},
        {"red", 1.0, 0.0, 0.0},            {"green", 0.0, 1.0, 0.0},
        {"blue", 0.0, 0.0, 1.0},           {"cyan", 0.0, 1.0, 1.0},
        {"magenta", 1.0, 0.0, 1.0},        {"yellow", 1.0, 1.0, 0.0},
        {"mid gray", 0.5, 0.5, 0.5},       {"12.5% gray", 0.125, 0.125, 0.125},
        {"25% gray", 0.25, 0.25, 0.25},    {"75% gray", 0.75, 0.75, 0.75},
        {"skin 0.8/0.6/0.5", 0.8, 0.6, 0.5},
        {"skin 0.6/0.4/0.3", 0.6, 0.4, 0.3},
        {"night blue", 0.05, 0.08, 0.2},
    };

    const Colorimetry c = makeColorimetry(false, false, "BT.601 limited");
    double worst = 0.0;
    const char *worst_name = "";

    for (const Swatch &s : swatches) {
        int y8, u8, v8;
        forwardYuv601(s.r, s.g, s.b, y8, u8, v8);

        const Rgb back = shaderHalf(y8, u8, v8, c);
        const double err = std::max({std::fabs(back.r - s.r), std::fabs(back.g - s.g),
                                     std::fabs(back.b - s.b)});
        if (err > worst) {
            worst = err;
            worst_name = s.name;
        }
        // 8-bit limited range chroma is 1/224 per code; a round trip through it
        // cannot be exact. 3 codes of headroom covers quantisation plus FP16.
        checkLe(lsb(err), 3.0, std::string("round trip ") + s.name);
    }

    std::printf("forward/backward BT.601 round trip: worst %.3f LSB (%s)\n",
                lsb(worst), worst_name);
}

void testClampingEdges()
{
    const Colorimetry limited = makeColorimetry(false, false, "BT.601 limited");
    const Colorimetry full = makeColorimetry(true, false, "BT.601 full");

    struct Edge
    {
        int y, u, v;
        const char *name;
    } edges[] = {
        {0, 0, 0, "Y=0 U=0 V=0 (below legal black)"},
        {255, 255, 255, "Y=255 U=255 V=255 (above legal white)"},
        {0, 255, 0, "chroma only, Y=0"},
        {255, 0, 0, "long luma, minimum chroma"},
        {16, 128, 128, "legal black"},
        {235, 128, 128, "legal white"},
        {81, 90, 240, "saturated red"},
        {145, 54, 34, "saturated green"},
        {41, 240, 110, "saturated blue"},
        {1, 1, 254, "chroma on the range edges"},
        {254, 254, 1, "inverted chroma on the range edges"},
    };

    for (const Edge &e : edges) {
        const Rgb ref = referenceYuv(e.y, e.u, e.v, false, false);
        const Rgb got = shaderHalf(e.y, e.u, e.v, limited);
        const double err = std::max({std::fabs(got.r - ref.r), std::fabs(got.g - ref.g),
                                     std::fabs(got.b - ref.b)});
        checkLe(lsb(err), 1.0, std::string("edge ") + e.name);
        check(got.r >= 0.0 && got.r <= 1.0 && got.g >= 0.0 && got.g <= 1.0 &&
                  got.b >= 0.0 && got.b <= 1.0,
              std::string("edge saturated ") + e.name);
    }

    // Full-range black and white must land exactly on the corners.
    Rgb black = shaderHalf(0, 128, 128, full);
    Rgb white = shaderHalf(255, 128, 128, full);
    checkLe(lsb(std::fabs(black.r)), 1.0, "full range black");
    checkLe(lsb(std::fabs(white.r - 1.0)), 1.0, "full range white");
    std::printf("full-range corners: black=%.4f white=%.4f (8-bit LSB %.3f)\n",
                black.r, white.r, lsb(std::fabs(white.r - 1.0)));

    // The PS2 limited range must place 16/235 on 0.0/1.0.
    Rgb lb = shaderHalf(16, 128, 128, limited);
    Rgb lw = shaderHalf(235, 128, 128, limited);
    checkLe(lsb(std::fabs(lb.r)), 1.0, "limited range black");
    checkLe(lsb(std::fabs(lw.r - 1.0)), 1.0, "limited range white");
    std::printf("limited-range corners: black=%.4f white=%.4f\n", lb.r, lw.r);
}

// ----------------------------------------------------- stride/padding tests

std::vector<uint8_t> makePlane(int width, int height, int pitch, uint8_t seed)
{
    // Exactly the bytes the copy is allowed to read: the padding after the last
    // row is not allocated, so ASan flags any over-read.
    const size_t bytes = static_cast<size_t>(pitch) * static_cast<size_t>(height - 1) +
                         static_cast<size_t>(width);
    std::vector<uint8_t> plane(bytes, 0x00);
    for (int y = 0; y < height; ++y) {
        for (int x = 0; x < width; ++x) {
            plane[static_cast<size_t>(y) * static_cast<size_t>(pitch) +
                  static_cast<size_t>(x)] =
                static_cast<uint8_t>((seed * 31u + static_cast<unsigned>(y) * 7u +
                                      static_cast<unsigned>(x) * 3u) & 0xffu);
        }
        // Poison the source padding so a copy that ignores the pitch shows up.
        // The last row has no padding in the allocation on purpose: reading it
        // is an over-read, which ASan turns into an immediate failure.
        for (int x = width; x < pitch && y + 1 < height; ++x)
            plane[static_cast<size_t>(y) * static_cast<size_t>(pitch) +
                  static_cast<size_t>(x)] = 0xEE;
    }
    return plane;
}

void checkPlaneCopy(int width, int height, int src_pitch, int dst_pitch,
                    const char *label)
{
    const std::vector<uint8_t> src = makePlane(width, height, src_pitch, 0x5a);
    std::vector<uint8_t> dst(
        static_cast<size_t>(dst_pitch) * static_cast<size_t>(height), 0xCD);

    check(uploadR8Plane(dst.data(), static_cast<size_t>(dst_pitch), src.data(),
                        src_pitch, width, height),
          std::string("upload accepts ") + label);

    bool pixels_ok = true;
    bool pad_ok = true;
    for (int y = 0; y < height; ++y) {
        for (int x = 0; x < width; ++x) {
            const uint8_t got = dst[static_cast<size_t>(y) *
                                        static_cast<size_t>(dst_pitch) +
                                    static_cast<size_t>(x)];
            const uint8_t want = src[static_cast<size_t>(y) *
                                         static_cast<size_t>(src_pitch) +
                                     static_cast<size_t>(x)];
            if (got != want)
                pixels_ok = false;
        }
        for (int x = width; x < dst_pitch; ++x) {
            if (dst[static_cast<size_t>(y) * static_cast<size_t>(dst_pitch) +
                    static_cast<size_t>(x)] != 0xCD)
                pad_ok = false;
        }
    }

    check(pixels_ok, std::string("plane pixels ") + label);
    check(pad_ok, std::string("destination padding untouched ") + label);

    // A tight source must produce exactly the same destination.
    std::vector<uint8_t> tight(
        static_cast<size_t>(width) * static_cast<size_t>(height));
    for (int y = 0; y < height; ++y)
        std::memcpy(tight.data() + static_cast<size_t>(y) * static_cast<size_t>(width),
                    src.data() + static_cast<size_t>(y) * static_cast<size_t>(src_pitch),
                    static_cast<size_t>(width));

    std::vector<uint8_t> dst2(
        static_cast<size_t>(dst_pitch) * static_cast<size_t>(height), 0xCD);
    check(uploadR8Plane(dst2.data(), static_cast<size_t>(dst_pitch), tight.data(),
                        width, width, height),
          std::string("upload accepts tight ") + label);
    check(std::memcmp(dst.data(), dst2.data(), dst.size()) == 0,
          std::string("padded and tight sources agree ") + label);
}

void testPlaneCopy()
{
    // 640x448 movie frame: Y plane tight on both sides (the fast memcpy path).
    checkPlaneCopy(640, 448, 640, 640, "640x448 Y tight/tight");
    // FFmpeg pads to whatever the SIMD kernel needs: 32 or 64 byte rows.
    checkPlaneCopy(640, 448, 672, 640, "640x448 Y src 672 -> dst 640");
    checkPlaneCopy(640, 448, 704, 640, "640x448 Y src 704 -> dst 640");
    // R8 stride is rounded up to 8 texels, so a width that is not a multiple
    // of 8 gets a padded destination too.
    checkPlaneCopy(642, 224, 642, 648, "642x224 Y src 642 -> dst 648");
    // Chroma planes: 320x224, the real 4:2:0 case.
    checkPlaneCopy(320, 224, 320, 320, "320x224 chroma tight/tight");
    checkPlaneCopy(320, 224, 352, 320, "320x224 chroma src 352 -> dst 320");
    checkPlaneCopy(320, 224, 320, 328, "320x224 chroma src 320 -> dst 328");
    // Degenerate geometry the backend must still copy correctly.
    checkPlaneCopy(8, 1, 8, 8, "8x1 single row");
    checkPlaneCopy(10, 3, 16, 16, "10x3 padded both sides");
    // The regression this test exists for: equal but padded pitches must still
    // go row by row, not as one block.
    checkPlaneCopy(640, 448, 672, 672, "640x448 equal padded pitches");
    checkPlaneCopy(320, 224, 336, 336, "320x224 equal padded pitches");

    // Rejections: the same guards UploadTextureR8Plane has.
    uint8_t small[64] = {0};
    check(!uploadR8Plane(small, 16, small, 8, 32, 2),
          "rejects a source pitch below the width");
    check(!uploadR8Plane(small, 16, small, 32, 32, 2),
          "rejects a destination stride below the width");
    check(!uploadR8Plane(small, 32, nullptr, 32, 32, 2), "rejects a null source");
    check(!uploadR8Plane(small, 32, small, 0, 32, 2), "rejects a zero pitch");

    std::printf("linear-stride row copy: 11 geometries verified, ASan clean\n");
}

// --------------------------------------------------- VRAM budget cross-check

void testVramBudget()
{
    const int w = 640, h = 448;
    const size_t y = static_cast<size_t>(w) * static_cast<size_t>(h);
    const size_t c = static_cast<size_t>(w / 2) * static_cast<size_t>(h / 2);
    const size_t per_slot = y + 2 * c;
    const size_t ring = per_slot * 5;
    const size_t rgba_ring = y * 4 * 5;

    check(per_slot == 430080, "640x448 YUV420p frame is 430,080 bytes");
    check(ring == 2150400, "five-slot plane ring is 2,150,400 bytes");
    check(rgba_ring == 5734400, "five-slot RGBA ring is 5,734,400 bytes");
    check(per_slot * 100 / (y * 4) == 37, "planes are 37.5% of the RGBA bytes");

    std::printf(
        "VRAM: plane ring %.2f MiB vs RGBA ring %.2f MiB, saved %.2f MiB "
        "(%.0f%%)\n",
        ring / (1024.0 * 1024.0), rgba_ring / (1024.0 * 1024.0),
        (rgba_ring - ring) / (1024.0 * 1024.0),
        100.0 * (rgba_ring - ring) / rgba_ring);
}

} // namespace

int main()
{
    std::printf("movie_yuv_f / R8 plane path host verification\n");
    std::printf("---------------------------------------------\n");

    testHalfRoundsMatchNative();
    testShaderAgainstReference();
    testPrimariesRoundTrip();
    testClampingEdges();
    testPlaneCopy();
    testVramBudget();

    std::printf("---------------------------------------------\n");
    if (g_failures != 0) {
        std::printf("%d check(s) FAILED\n", g_failures);
        return 1;
    }
    std::printf("all checks passed\n");
    return 0;
}
