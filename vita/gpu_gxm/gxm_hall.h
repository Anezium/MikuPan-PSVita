#pragma once

namespace Hall
{
// The final pack.f16 in the pair can move fractional blends across a
// UNORM8 midpoint. Only extend it to exact, full-weight centre samples.
inline bool exactPair(float weight) { return weight == 1.f; }

// Keep the original history vertices and diagonal. At every sample, the
// current UV is the inverse viewport transform, independent of history.
inline bool vertices(float (&out)[4][12], const float *v)
{
    const float left=v[8], top=v[9], right=v[68], bottom=v[69];
    // All 960x544 pixel centres must be covered, including the last row.
    if (!(left<=-.999f && left>=-1.01f && top>=.9982f && top<=1.01f &&
          right>=.999f && right<=1.01f && bottom<=-.9982f && bottom>=-1.01f &&
          v[7]>.004f && v[7]<=1)) return false;
    for (int i=0;i<6;++i) {
        const auto *p=v+i*12;
        const bool r=i==1 || i==4 || i==5, b=i==2 || i==3 || i==5;
        if (p[0]!=float(r) || p[1]!=float(b) || p[4]!=1 || p[5]!=1 || p[6]!=1 ||
            p[7]!=v[7] || p[8]!=(r ? right : left) || p[9]!=(b ? bottom : top) ||
            p[11]!=1) return false;
        float *d=out[int(r)+2*int(b)];
        d[0]=(1+p[8])*.5f; d[1]=(1-p[9])*.5f;
        d[2]=p[0]; d[3]=p[1];
        d[4]=d[5]=d[6]=1; d[7]=p[7];
        d[8]=p[8]; d[9]=p[9]; d[10]=0; d[11]=1;
    }
    return true;
}
}
