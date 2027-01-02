#pragma once

#include <cmath>
#include <cstdint>
#include <cstring>

namespace Hud
{
struct Vertex { float u,v,du,dv,rgba[4],x,y,z,w; };
static_assert(sizeof(Vertex)==12*sizeof(float));

struct Grid
{
    uint32_t rows[32];

    void add(unsigned x, unsigned y, unsigned w, unsigned h)
    {
        rows[32*y/h] |= 1u << (32*x/w);
    }

    // Dilate in both directions, wrapping even for clamped textures. A
    // cell spans at least four texels on either axis for candidate uploads.
    uint32_t occupied(int y) const
    {
        uint32_t bits = rows[(y+31)&31] | rows[y] | rows[(y+1)&31];
        return bits | (bits<<1) | (bits>>1) | (bits<<31) | (bits>>31);
    }
};

// One rectangular hole keeps the output bounded by four disjoint bands.
// Use a row histogram and a monotone stack, intersecting with the UV crop.
inline int split(const Grid &grid, const Vertex *a, Vertex *out)
{
    const auto &p = a[0], &q = a[3];
    if (!std::isfinite(p.rgba[3])) return 0;
    for (unsigned j=0;j<4;++j)
    {
        const auto &v = a[j];
        const auto &x = j&1 ? q : p, &y = j&2 ? q : p;
        if (v.x!=x.x || v.u!=x.u || v.y!=y.y || v.v!=y.v ||
            v.z!=p.z || v.w!=1 || !std::isfinite(v.x) || !std::isfinite(v.y) ||
            !(v.u>=0 && v.u<=1 && v.v>=0 && v.v<=1) ||
            memcmp(v.rgba,p.rgba,sizeof(p.rgba))) return 0;
    }
    const float du=q.u-p.u, dv=q.v-p.v;
    if (fabsf(du)<.0625f || fabsf(dv)<.0625f) return 0;
    const int x0=int(32*(du>0?p.u:q.u)), x1=int(ceilf(32*(du>0?q.u:p.u)));
    const int y0=int(32*(dv>0?p.v:q.v)), y1=int(ceilf(32*(dv>0?q.v:p.v)));
    int heights[33]{}, stack[33], best=0, l=0,r=0,t=0,b=0;
    for (int y=y0;y<y1;++y)
    {
        const auto row=grid.occupied(y);
        int n=0;
        for (int x=x0;x<=x1;++x)
        {
            heights[x]=(x==x1 || (row & (1u<<x))) ? 0 : heights[x]+1;
            while (n && heights[stack[n-1]]>heights[x])
            {
                const int h=heights[stack[--n]], start=n?stack[n-1]+1:x0;
                if (h*(x-start)>best)
                {
                    best=h*(x-start);
                    l=start; r=x; t=y+1-h; b=y+1;
                }
            }
            stack[n++]=x;
        }
    }
    if (!best) return 0;
    auto fraction=[](int cell,float base,float span) {
        const float u=(cell/32.f-base)/span;
        return u<0 ? 0.f : u>1 ? 1.f : u;
    };
    float left=fraction(du>0?l:r,p.u,du), right=fraction(du>0?r:l,p.u,du);
    float top=fraction(dv>0?t:b,p.v,dv), bottom=fraction(dv>0?b:t,p.v,dv);
    if ((right-left)*(bottom-top)<.125f) return 0;

    int count=0;
    auto band=[&](float x0,float y0,float x1,float y1) {
        if (x0>=x1 || y0>=y1) return;
        auto mix=[](float a,float b,float s) { return s==1 ? b : a+(b-a)*s; };
        constexpr int order[]={0,1,2,2,1,3};
        for (int corner:order)
        {
            const float s=corner&1?x1:x0, f=corner&2?y1:y0;
            auto &v=out[count++];
            v=p;
            v.u=mix(p.u,q.u,s); v.v=mix(p.v,q.v,f);
            v.x=mix(p.x,q.x,s); v.y=mix(p.y,q.y,f);
        }
    };
    band(0,0,1,top);
    band(0,top,left,bottom);
    band(right,top,1,bottom);
    band(0,bottom,1,1);
    return count;
}
}
