// Both negative programs consume screen UVs. The auxiliary program maps
// them to the content rectangle per fragment, as in the full postprocess.
// Generate only the four bands between the protected photo and the 4:3
// content. Do the coverage test at pixel centres so that a shared edge
// never becomes a seam under the rasterizer's subpixel rounding.
#pragma once

#include <cmath>

namespace gxm_photo
{
constexpr int kMaxVertices = 4 * 6;
using Vertex = float[12];

inline int NegativeBands(Vertex *vertices, const float *content, const float *photo,
                         int width, int height)
{
    if (width <= 0 || height <= 0)
        return 0;
    int c[4], p[4];
    for (int i = 0; i < 4; ++i)
    {
        const int dimension = (i & 1) ? height : width;
        const float cc = content[i], pp = photo[i];
        if (!(cc >= 0.0f && cc <= 1.0f && pp >= 0.0f && pp <= 1.0f))
            return 0;
        const float x = cc * dimension, y = pp * dimension;
        // An inclusive shader comparison very close to a pixel centre
        // depends on interpolator precision. Keep the general shader there.
        if (fabsf((x - floorf(x)) - 0.5f) <= 0.03125f ||
            fabsf((y - floorf(y)) - 0.5f) <= 0.03125f)
            return 0;
        c[i] = (int)(x + 0.5f);
        p[i] = (int)(y + 0.5f);
    }
    if (c[0] > p[0] || c[1] > p[1] || c[2] < p[2] || c[3] < p[3] ||
        p[0] >= p[2] || p[1] >= p[3])
        return 0;
    const float du = content[2] - content[0], dv = content[3] - content[1];
    if (du <= 0.0001f || dv <= 0.0001f)
        return 0;

    int count = 0;
    auto band = [&](int left, int top, int right, int bottom) {
        if (left >= right || top >= bottom)
            return;
        // Standard sprite quad winding. Use the same screen coordinates
        // for positioning and sampling at each rounded pixel edge.
        constexpr int corners[] = {2, 3, 0, 0, 3, 1};
        for (int corner : corners)
        {
            const float x = (float)((corner & 1) ? right : left) / width;
            const float y = (float)((corner & 2) ? bottom : top) / height;
            auto &v = vertices[count++];
            v[0] = x;
            v[1] = y;
            v[2] = v[3] = 0.0f;
            v[4] = v[5] = v[6] = v[7] = 1.0f;
            v[8] = 2.0f * x - 1.0f;
            v[9] = 1.0f - 2.0f * y;
            v[10] = 0.0f;
            v[11] = 1.0f;
        }
    };
    band(c[0], c[1], c[2], p[1]);
    band(c[0], p[3], c[2], c[3]);
    band(c[0], p[1], p[0], p[3]);
    band(p[2], p[1], c[2], p[3]);
    return count;
}
} // namespace gxm_photo
