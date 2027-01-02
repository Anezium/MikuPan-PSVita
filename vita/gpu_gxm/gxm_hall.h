#pragma once

#include <cmath>

namespace Hall
{
// Only accept the actual two-triangle rectangle. A bounding box alone
// cannot establish complete coverage, constant colour or a linear UV map.
inline bool rectangle(const float *v, bool solid)
{
    const int stride=solid ? 8 : 12;
    const auto *a=v+stride-4, *b=a+5*stride;
    if (!(a[0]<=-.999f && a[0]>=-1.01f && a[1]>=.9982f && a[1]<=1.01f &&
          b[0]>=.99f && b[0]<=1.01f && b[1]<=-.99f && b[1]>=-1.01f)) return false;
    if (!solid && (b[0]<.999f || b[1]>-.9982f)) return false;
    for (int i=0;i<6;++i) {
        const auto *p=v+i*stride, *q=p+stride-4;
        const bool second=(i==1 || i==4), third=(i==2 || i==3);
        const bool right=i==5 || (solid ? third : second);
        const bool bottom=i==5 || (solid ? second : third);
        if (q[3]!=1 || q[0]!=(right ? b[0] : a[0]) || q[1]!=(bottom ? b[1] : a[1])) return false;
        if (!solid && (p[0]!=float(right) || p[1]!=float(bottom))) return false;
        for (int j=0;j<4;j++) if (q[j-4]!=a[j-4]) return false;
    }
    return solid ? (v[0]>=0 && v[0]<=1 && v[0]==v[1] && v[0]==v[2] && v[3]==1 && a[0]<=-1 && a[1]>=1) :
                   (v[4]==1 && v[5]==1 && v[6]==1 && v[7]>.004f && v[7]<=1);
}

inline bool vertices(float (&out)[4][12], const float *prev, const float *contrast, const float *grain)
{
    if (!rectangle(prev,false) || !rectangle(contrast,true)) return false;
    for (int i=0;i<4;i++) {
        const float *p=grain+12*i;
        const float x=i&1 ? 1.f : -1.f, y=i&2 ? -1.f : 1.f;
        if (p[8]!=x || p[9]!=y || p[11]!=1 || !std::isfinite(p[0]) || !std::isfinite(p[1]) ||
            p[4]!=1 || p[5]!=1 || p[6]!=1 || p[7]!=1) return false;
        float *d=out[i];
        d[0]=p[0]; d[1]=p[1];
        d[2]=(x-prev[8])/(prev[68]-prev[8]);
        d[3]=(y-prev[9])/(prev[69]-prev[9]);
        d[4]=prev[7]; d[5]=contrast[0];
        d[6]=(1+contrast[44])*480; d[7]=(1-contrast[45])*272;
        d[8]=x; d[9]=y; d[10]=0; d[11]=1;
    }
    return true;
}
}
