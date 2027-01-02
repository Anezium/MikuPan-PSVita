#pragma once

#include <cmath>
#include <cstdint>
#include <cstring>

namespace Alpha
{
constexpr uint64_t all = ~uint64_t(0);

enum Refusal { Material, Mode, Semi, Cut, NoTexture, Saved, Count };
enum Detail { Invalid, Repeat, Missing, GridAll, OverlapSemi, OverlapCut, Details };
struct Decision
{
    unsigned spot_mask = 4;
    Refusal blend = Count;
    unsigned details=0;
    void note(Detail d) { details |= 1u<<d; }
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

// Keep continuous coordinates until the range has been established. A
// seam-crossing triangle is not bounded by the fractional parts of its ends.
struct Bounds
{
    float lo[2]={1,1}, hi[2]={-1,-1};

    bool valid() const { return lo[0]<=hi[0] && lo[1]<=hi[1]; }
    bool tiled() const { return lo[0]<0 || lo[1]<0 || hi[0]>1 || hi[1]>1; }

    bool add(const uint8_t *p)
    {
        float uv[2];
        memcpy(uv,p,8);
        const bool first=!valid();
        for (unsigned d=0;d<2;++d)
        {
            // Large coordinates lose sub-texel precision even before interpolation.
            if (!(uv[d]>=-1024 && uv[d]<=1024)) { *this={}; return false; }
            if (first || uv[d]<lo[d]) lo[d]=uv[d];
            if (first || uv[d]>hi[d]) hi[d]=uv[d];
        }
        return true;
    }

    void build(const void *src, unsigned bytes, unsigned stride)
    {
        *this={};
        if (!src || (stride!=8 && stride!=32) || !bytes || bytes%stride) return;
        const auto *p=static_cast<const uint8_t *>(src);
        for (unsigned off=0;off<bytes;off+=stride)
            if (!add(p+off+stride-8)) return;
    }

    unsigned axis(int d,int n,bool repeat) const
    {
        if (n<1 || n>4096 || !valid()) return 255;
        float a=lo[d], b=hi[d];
        if (repeat)
        {
            if (b-a>=1.f) return 255;
            const float tile=floorf(a);
            a-=tile;
            b-=tile;
        }
        else
        {
            a=a<0 ? 0 : a>1 ? 1 : a;
            b=b<0 ? 0 : b>1 ? 1 : b;
        }
        // A bilinear tap can start 1.5 texels below the UV. Include a float
        // interpolation guard scaled to the original (unwrapped) magnitude.
        const float pad=1.5f/n + (1.f+fabsf(lo[d])+fabsf(hi[d]))*0.0000005f;
        int first=int(floorf((a-pad)*8)), last=int(floorf((b+pad)*8));
        if (!repeat)
        {
            if (first<0) first=0;
            if (last>7) last=7;
        }
        if (last-first>=7) return 255;
        unsigned bits=0;
        for (int j=first;j<=last;++j) bits|=1u<<(unsigned(j)&7);
        return bits;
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

// The static mesh path uploads U32 triangle lists after the UV stream.
// Use the CPU indices during upload, never read an index buffer back.
// Padding computed for a 64-texel axis bounds both axes of every texture at least 64x64.
struct Indexed
{
    struct Entry { uint16_t uv,ibo; unsigned count; uint64_t bits; };
    static constexpr unsigned slots=1024;
    Entry entries[slots]={};
    uint16_t owner[slots]={};
    unsigned draw_count=0;

    void invalidate(unsigned id)
    {
        entries[id%slots]={};
        owner[id%slots]=0;
    }

    void build(unsigned uv,unsigned ibo,const void *src,unsigned bytes,unsigned stride,
               const void *indices,unsigned size)
    {
        invalidate(ibo);
        if (!src || !indices || !uv || !ibo || uv>65535 || ibo>65535 ||
            (stride!=8 && stride!=32) || bytes%stride || !size || size%12) return;
        uint64_t bits=0;
        for (unsigned off=0;off<size;off+=12)
        {
            unsigned tri[3];
            memcpy(tri,static_cast<const uint8_t *>(indices)+off,12);
            Bounds b;
            for (unsigned i:tri)
                if (i>=bytes/stride || !b.add(static_cast<const uint8_t *>(src)+i*stride+stride-8)) return;
            bits|=b.mask(64,64,true);
            if (bits==all) return;
        }
        entries[uv%slots]={uint16_t(uv),uint16_t(ibo),size/4,bits};
        owner[ibo%slots]=uint16_t(uv);
    }

    uint64_t lookup(unsigned uv,unsigned ibo,int w,int h) const
    {
        const auto &e=entries[uv%slots];
        if (!draw_count || draw_count!=e.count || w<64 || h<64 || w>4096 || h>4096 ||
            e.uv!=uv || e.ibo!=ibo || owner[ibo%slots]!=uv) return all;
        return e.bits;
    }
};
}
