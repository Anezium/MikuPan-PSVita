#pragma once

#include <cstdint>
#include <cstring>

namespace Alpha
{
constexpr uint64_t all = ~uint64_t(0);

enum Refusal { Material, Mode, Semi, Cut, NoTexture, Saved, Count };
struct Decision
{
    unsigned spot_mask = 4;
    Refusal blend = Count;
};

struct Grid
{
    // Unknown or GPU-written textures cannot certify a region.
    uint64_t non_opaque_mask = all, cutout_mask = all;

    template<class Read>
    void scan(int w, int h, Read alpha)
    {
        non_opaque_mask=cutout_mask=0;
        for (int row=0;row<8;row++) for (int col=0;col<8;col++)
        {
            const uint64_t bit=uint64_t(1)<<(row*8+col);
            const int x0=(w*col+7)/8, x1=(w*(col+1)+7)/8;
            const int y0=(h*row+7)/8, y1=(h*(row+1)+7)/8;
            unsigned low=255;
            for (int y=y0;y<y1 && low>1;y++)
                for (int x=x0;x<x1;x++)
                {
                    const unsigned a=alpha(x,y);
                    if (a<low) low=a;
                }
            if (low<255) non_opaque_mask|=bit;
            if (low<=1) cutout_mask|=bit;
        }
    }
};

// The rectangle of all uploaded UVs encloses every indexed triangle,
// including unused vertices. Quantize outwards and expand by one texel
// at draw time, since a static stream may be reused with another atlas.
struct Bounds
{
    uint16_t lo[2]={65535,65535}, hi[2]={};

    void build(const void *src, unsigned bytes, unsigned stride)
    {
        *this={};
        if (!src || (stride!=8 && stride!=32) || !bytes || bytes%stride) return;
        const auto *p=static_cast<const uint8_t *>(src);
        for (unsigned off=0;off<bytes;off+=stride)
        {
            float uv[2];
            memcpy(uv,p+off+stride-8,8);
            for (unsigned d=0;d<2;d++)
            {
                if (!(uv[d]>=0 && uv[d]<=1)) { *this={}; return; }
                const unsigned v=unsigned(uv[d]*32768);
                if (v<lo[d]) lo[d]=uint16_t(v);
                if (v+1>hi[d]) hi[d]=uint16_t(v+1);
            }
        }
    }

    unsigned axis(int d,int n,bool repeat) const
    {
        if (n<1 || n>4096 || lo[d]>hi[d]) return 255;
        int first=int(lo[d])*n/32768-1, last=int(hi[d])*n/32768+1;
        unsigned edges=0;
        if (first<0) { first=0; if (repeat) edges|=1u<<((n-1)*8/n); }
        if (last>=n) { last=n-1; if (repeat) edges|=1u; }
        const unsigned l=first*8/n, r=last*8/n;
        return edges | (((2u<<r)-1)&(255u<<l));
    }

    uint64_t mask(int w,int h,bool repeat) const
    {
        const unsigned cols=axis(0,w,repeat), rows=axis(1,h,repeat);
        uint64_t bits=0;
        for (unsigned j=0;j<8;j++)
            if (rows&(1u<<j)) bits |= uint64_t(cols)<<(8*j);
        return bits;
    }
};
}
