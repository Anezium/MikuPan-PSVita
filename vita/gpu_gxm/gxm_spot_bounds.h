#pragma once

#include <cmath>
#include <cstdint>
#include <cstring>

// Static preset geometry only. Vertex positions live in local space, while
// vViewPos and the spotlight equations use the current model-view matrix.
namespace SpotClip
{
struct V3 { float x, y, z; };
struct Box { V3 centre, radius; unsigned stride; };
struct Cone { float cos_a, sin_a; };

static inline bool Finite(float v)
{
    uint32_t bits;
    memcpy(&bits, &v, 4);
    return (bits & 0x7f800000u) != 0x7f800000u;
}
static inline V3 Read3(const void *src)
{
    V3 v;
    memcpy(&v, src, sizeof(v));
    return v;
}
static inline V3 operator+(V3 a, V3 b) { return {a.x+b.x,a.y+b.y,a.z+b.z}; }
static inline V3 operator-(V3 a, V3 b) { return {a.x-b.x,a.y-b.y,a.z-b.z}; }
static inline V3 operator*(V3 a, float b) { return {a.x*b,a.y*b,a.z*b}; }
static inline float Dot(V3 a, V3 b) { return a.x*b.x+a.y*b.y+a.z*b.z; }
static inline float Norm1(V3 v) { return fabsf(v.x)+fabsf(v.y)+fabsf(v.z); }

static void Build(Box &box, const void *data, unsigned bytes, unsigned stride)
{
    box.stride = 0;
    if (!data || stride < sizeof(V3) || bytes < stride || bytes % stride) return;
    auto p = static_cast<const uint8_t *>(data);
    V3 lo = Read3(p), hi = lo;
    for (unsigned off = 0; off < bytes; off += stride)
    {
        const auto v = Read3(p + off);
        if (!Finite(v.x) || !Finite(v.y) || !Finite(v.z)) return;
        lo.x = v.x < lo.x ? v.x : lo.x;
        lo.y = v.y < lo.y ? v.y : lo.y;
        lo.z = v.z < lo.z ? v.z : lo.z;
        hi.x = v.x > hi.x ? v.x : hi.x;
        hi.y = v.y > hi.y ? v.y : hi.y;
        hi.z = v.z > hi.z ? v.z : hi.z;
    }
    if (Norm1(lo) + Norm1(hi) > 1e6f) return;
    box.centre = (hi + lo) * 0.5f;
    box.radius = (hi - lo) * 0.5f;
    box.stride = stride;
}

static Cone Prepare(const float *dir, const float *intens, const float *power,
                    const float *diff, const float *spec)
{
    // Reject malformed and unusually wide cones. Test against a wider cone
    // to cover rounding of the fragment direction, dot and cutoff to half.
    V3 d = Read3(dir);
    float len2 = Dot(d, d);
    float t = intens[0];
    if (!Finite(len2) || fabsf(len2 - 1.f) > .0001f || !Finite(t) ||
        t < .10f || t > 1.f || !Finite(intens[1]) || intens[1] <= 0 ||
        intens[1] > 4096.f || !Finite(power[0]) || power[0] <= 0 ||
        power[0] > 65504.f) return {};
    for (unsigned i = 0; i != 3; ++i)
        if (!Finite(diff[i]) || !Finite(spec[i]) ||
            fabsf(diff[i]) > 4096.f || fabsf(spec[i]) > 4096.f)
            return {};
    const float cos2 = t - .03f;
    return {sqrtf(cos2), sqrtf(1.f - cos2)};
}

static inline float Support(V3 n, V3 r, V3 x, V3 y, V3 z)
{
    return fabsf(Dot(n, x)) * r.x + fabsf(Dot(n, y)) * r.y + fabsf(Dot(n, z)) * r.z;
}

// Find a plane that separates the *whole transformed box* from this cone.
// The tangent normal is cos(a)*radial_unit - sin(a)*axis. Scale the plane
// by radial length to avoid a divide. If neither candidate separates, keep
// the whole set. The optional third cone is supplied only by three-light
// packs. Callers with storage for a pair cannot opt in via count alone.
template<class Lights>
static unsigned Mask(const Box &box, const float *mv, const Lights &s, const Cone *third = nullptr,
                     bool early_exit = false)
{
    const unsigned all = third ? 7u : s.count==1 ? 1u : 3u;
    unsigned mask = 0;
    if (third)
    {
        if (!box.stride || s.count != 3 || !mv ||
            sizeof(s.pos) < 3 * sizeof(s.pos[0]) || sizeof(s.dir) < 3 * sizeof(s.dir[0]))
            return all;
    }
    else if (!box.stride || s.count < 1 || s.count > 2 || !mv) return all;
    const V3 c = box.centre, r = box.radius;
    const V3 x = Read3(mv), y = Read3(mv+4), z = Read3(mv+8), t = Read3(mv+12);
    const V3 p = x*c.x + y*c.y + z*c.z + t;
    const float span = Norm1(x)*(fabsf(c.x)+r.x) + Norm1(y)*(fabsf(c.y)+r.y) +
                       Norm1(z)*(fabsf(c.z)+r.z) + Norm1(t);
    if (!Finite(span) || span > 1e7f) return all;
    for (int j = s.count - 1; j >= 0; --j)
    {
        const Cone cone = j == 2 ? *third : s.cone[j];
        if (!cone.cos_a || !Finite(cone.cos_a) || !Finite(cone.sin_a)) return all;
        const V3 light = Read3(s.pos[j]);
        const float l = Norm1(light);
        if (!Finite(l) || l > 1e7f) return all;
        const V3 v = light - p;
        const V3 d = Read3(s.dir[j]);
        if (!Finite(Norm1(d))) return all;
        const float h = Dot(d, v);
        const float guard = 1.f + .003f * (span + l);
        if (h < -guard && -h > guard + Support(d, r, x, y, z)) continue;
        const V3 radial = v - d*h;
        const float len = sqrtf(Dot(radial, radial));
        if (!Finite(len)) return all;
        if (len > guard)
        {
            const V3 n = radial*cone.cos_a - d*(len*cone.sin_a);
            if (Dot(n, v) > guard*len + Support(n, r, x, y, z)) continue;
        }
        mask |= 1u << j;
        if (early_exit) return mask;
    }
    return mask;
}

template<class Lights>
static bool Outside(const Box &box, const float *mv, const Lights &s, const Cone *third = nullptr)
{
    return Mask(box, mv, s, third, true) == 0;
}
} // namespace SpotClip

