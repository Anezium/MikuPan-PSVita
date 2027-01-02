// Check positive proofs against independently evaluated points. A false
// negative only costs shader work. A false positive changes the picture.
#include "gxm_spot_bounds.h"
#include <algorithm>
#include <cassert>
#include <cstdio>
#include <limits>
#include <random>

namespace
{
struct Pair
{
    int count = 2;
    float dir[2][4] = {{0, 0, 1, 0}, {0, 0, 1, 0}};
    float pos[2][4] = {};
    float scale[2][4] = {{.8f, 4.f}, {.8f, 4.f}};
    float power[2][4] = {{100.f}, {100.f}};
    float color[2][4] = {{1, .2f, .9f}, {1, 0, 1}};
    SpotClip::Cone cone[2] = {};
    void prepare()
    {
        for (int i = 0; i != 2; ++i)
            cone[i] = SpotClip::Prepare(dir[i], scale[i], power[i], color[i], color[i]);
    }
};

float identity[] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};

void reject_bad_inputs()
{
    const float inf = std::numeric_limits<float>::infinity();
    const float nan = std::numeric_limits<float>::quiet_NaN();
    SpotClip::Box b{};
    Pair p;
    p.prepare();
    float v[] = {-4, -2, 100, 4, 2, 120};
    SpotClip::Build(b, v, sizeof(v), 12);
    assert(b.stride == 12 && SpotClip::Outside(b, identity, p));
    for (unsigned stride : {0U, 1U, 8U, 13U, 25U})
    {
        SpotClip::Build(b, v, sizeof(v), stride);
        assert(!b.stride && !SpotClip::Outside(b, identity, p));
    }
    SpotClip::Build(b, nullptr, sizeof(v), 12);
    assert(!b.stride);
    for (float x : {nan, inf, -inf, 2e6f})
    {
        float old = v[4];
        v[4] = x;
        SpotClip::Build(b, v, sizeof(v), 12);
        assert(!b.stride);
        v[4] = old;
    }
    SpotClip::Build(b, v, sizeof(v), 12);
    assert(b.stride == 12 && !SpotClip::Outside(b, nullptr, p));
    for (int count : {-1, 0, 3})
    {
        Pair t = p;
        t.count = count;
        assert(!SpotClip::Outside(b, identity, t));
    }

    // One light can hit the box, although it faces away from the other.
    p.dir[1][2] = -1;
    p.prepare();
    assert(!SpotClip::Outside(b, identity, p));
    p.count = 1;
    assert(SpotClip::Outside(b, identity, p));
    p.pos[0][2] = 110;
    assert(!SpotClip::Outside(b, identity, p));
    p.pos[0][2] = 0;
    for (float x : {.0f, .09f, 1.1f, 65536.f, inf, nan})
    {
        Pair t = p;
        t.scale[0][0] = x;
        t.prepare();
        assert(!SpotClip::Outside(b, identity, t));
    }
    for (float x : {-10.f, .0f, 1e6f, inf, nan})
    {
        Pair t = p;
        t.power[0][0] = x;
        t.prepare();
        assert(!SpotClip::Outside(b, identity, t));
        t = p;
        t.scale[0][1] = x;
        t.prepare();
        assert(!SpotClip::Outside(b, identity, t));
    }
    for (float x : {2.f, -1.f, inf, nan})
    {
        Pair t = p;
        t.dir[0][1] = x;
        t.prepare();
        assert(!SpotClip::Outside(b, identity, t));
    }
    for (float x : {inf, nan, 2e7f})
    {
        Pair t = p;
        t.pos[0][0] = x;
        assert(!SpotClip::Outside(b, identity, t));
        t = p;
        t.color[0][0] = x;
        t.prepare();
        assert(!SpotClip::Outside(b, identity, t));
        float m[16];
        memcpy(m, identity, sizeof(m));
        m[0] = x;
        assert(!SpotClip::Outside(b, m, p));
    }
}

float half_round(float f)
{
    // Match binary16 round-to-nearest on hosts without a half type.
    if (!f) return f;
    int e;
    std::frexp(f, &e);
    const int shift = e > -13 ? 11 - e : 24;
    return std::ldexp(std::nearbyint(std::ldexp(f, shift)), -shift);
}

// Evaluate the shader in view space, independently of the separation
// plane. Include both per-operation half rounding and a fused dot product.
void check_point(const float *v, const float *m, const Pair &p)
{
    double view[3];
    for (int k = 0; k < 3; ++k)
        view[k] = m[12+k] + double(v[0])*m[k] + double(v[1])*m[4+k] + double(v[2])*m[8+k];
    for (int j = 0; j < p.count; ++j)
    {
        double len2 = 0, dir[3], dot = 0;
        for (int k = 0; k < 3; ++k)
        {
            dir[k] = p.pos[j][k] - view[k];
            len2 += dir[k] * dir[k];
            dot += dir[k] * p.dir[j][k];
        }
        assert(len2 > 0);
        const double inv = 1 / std::sqrt(len2);
        assert(dot <= 0 || dot*dot < (p.scale[j][0] - .019) * len2);
        float sum = 0, fused = 0;
        for (int k = 0; k < 3; ++k)
        {
            float term = half_round(float(dir[k]*inv)) * half_round(p.dir[j][k]);
            sum = half_round(sum + half_round(term));
            fused += term;
        }
        for (float x : {sum, half_round(fused)})
            assert(x <= 0 || half_round(x*x) <= half_round(p.scale[j][0]));
    }
}

void randomized()
{
    std::mt19937 rnd(0x43abe);
    auto sample = [&rnd](float radius) {
        return (int(rnd() >> 8) - 8388608) * (radius / 8388608.f);
    };
    unsigned culled = 0, behind = 0, points = 0;
    for (unsigned iter = 0; iter != 60000; ++iter)
    {
        const unsigned stride = (iter % 3 == 0) ? 12 : (iter % 3 == 1) ? 24 : 32;
        unsigned char raw[2 * 32 + 1] = {};
        float lo[3], hi[3], m[16] = {};
        for (int k = 0; k < 3; ++k)
        {
            lo[k] = sample(64);
            hi[k] = lo[k] + (iter % 11 ? std::fabs(sample(28)) : 0);
            m[12+k] = sample(400);
            for (int i = 0; i < 3; ++i)
                m[4*k+i] = iter % 13 ? sample(4) : 0;
        }
        m[15] = 1;
        memcpy(raw + 1, lo, 12);
        memcpy(raw + 1 + stride, hi, 12);
        SpotClip::Box b{};
        SpotClip::Build(b, raw + 1, 2 * stride, stride);
        assert(b.stride == stride);
        Pair p;
        p.count = 1 + (iter / 2) % 2;
        for (int j = 0; j < p.count; ++j)
        {
            p.scale[j][0] = .55f + sample(.45f);
            float len2 = 0;
            for (int k = 0; k < 3; ++k)
            {
                p.pos[j][k] = sample(500);
                p.dir[j][k] = sample(1);
                len2 += p.dir[j][k] * p.dir[j][k];
            }
            assert(len2 > 0);
            const float norm = (1.f + sample(.00004f)) / std::sqrt(len2);
            for (int k = 0; k < 3; ++k) p.dir[j][k] *= norm;
        }
        p.prepare();
        if (!SpotClip::Outside(b, m, p)) continue;
        ++culled;
        for (int index = 0; index != 16; ++index)
        {
            float point[3];
            for (int k = 0; k < 3; ++k)
            {
                const float f = index < 8 ? float((index >> k) & 1) : .5f + sample(.5f);
                point[k] = lo[k] + f * (hi[k] - lo[k]);
            }
            check_point(point, m, p);
            ++points;
        }
    }

    // Sweep a single point through the exact half-precision cutoff.
    for (int j = 1; j <= 100; ++j)
    {
        Pair p;
        p.count = 1;
        p.scale[0][0] = .1f + .009f * j;
        p.prepare();
        for (int i = -500; i <= 500; ++i)
        {
            const float c = std::sqrt(std::min(1.f,p.scale[0][0] + i / 10000.f));
            float v[] = {2000 * std::sqrt(1.f - c*c), 0, -2000 * c};
            SpotClip::Box b{};
            SpotClip::Build(b, v, sizeof(v), 12);
            const bool outside = SpotClip::Outside(b, identity, p);
            if (i >= -100) assert(!outside);
            if (outside)
            {
                check_point(v, identity, p);
                ++behind;
            }
        }
    }
    assert(culled > 30000 && behind > 5000 && points == 16 * culled);
    std::printf("Spotlight rejection: %u boxes, %u points, %u cutoff cases\n",
                culled, points, behind);
}
}

static void indexed()
{
    using namespace SpotClip;
    Pair p;
    p.scale[0][0]=.7f; p.scale[1][0]=.4f; p.prepare();
    V3 vertices[]={{0,0,-1000},{-1200,0,-1000},{-1201,1,-1000},{-1199,-1,-1000},
                   {1200,0,-1000},{1201,1,-1000},{1199,-1,-1000}};
    uint16_t ids[]={99,99,99,0,1,2,3,4,5};
    Groups groups;
    Range range={3,6,1,2,12,false};
    auto mask=[&] {
        assert(groups.build(vertices,sizeof(vertices),ids,sizeof(ids),range));
        assert(Mask(groups.whole,identity,p)==3);
        return groups.refine(3,identity,p,false);
    };
    assert(mask()==2);
    // Between the nominal and widened cut, the guard must keep light zero.
    const auto saved=vertices[1];
    vertices[1].x=-680;
    assert(mask()==3);
    vertices[1]=saved;
    assert(mask()==2);
    assert(groups.refine(3,identity,p,true)==3);
    ids[5]=4; // one triangle crosses the axis although all its vertices miss
    assert(mask()==3);
    ids[5]=2;
    for (auto &v:vertices) v.x*=2;
    assert(mask()==0);
    vertices[1].x=0;
    assert(mask()==3);
    vertices[1].x=NAN;
    assert(!groups.build(vertices,sizeof(vertices),ids,sizeof(ids),range));
    vertices[1].x=-2400;
    range.stride=8;
    assert(!groups.build(vertices,sizeof(vertices)-4,ids,sizeof(ids),range));
    range.stride=12;
    range.first=0;
    assert(!groups.build(vertices,sizeof(vertices),ids,sizeof(ids),range));
    uint32_t wide[]={1,2,3,4,5,6};
    range={0,6,0,4,12,true};
    assert(groups.build(vertices,sizeof(vertices),wide,sizeof(wide),range));
    assert(groups.refine(3,identity,p,false)==3);
    range.strip=false;
    Cache<8,8> cache{};
    assert(cache.lookup(1,2,3,vertices,sizeof(vertices),wide,sizeof(wide),range)->refine(3,identity,p,false)==0);
    wide[1]=5;
    cache.invalidate(3);
    assert(cache.lookup(1,2,3,vertices,sizeof(vertices),wide,sizeof(wide),range)->refine(3,identity,p,false)==3);
    wide[2]=UINT32_MAX;
    cache.invalidate(3);
    assert(!cache.lookup(1,2,3,vertices,sizeof(vertices),wide,sizeof(wide),range));
    std::puts("indexed 11 -> 10/00, complete crossing triangles, strips, offsets and IBO rewrites OK");
}

int main()
{
    indexed();
    reject_bad_inputs();
    randomized();
}

