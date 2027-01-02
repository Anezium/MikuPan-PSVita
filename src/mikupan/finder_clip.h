#pragma once

#include <cmath>

namespace FinderClip
{
struct Size { int w, h; };
struct Aperture { float left, top, right, bottom; };
struct Rect { int left, top, right, bottom; };
struct State
{
    bool finder, black;
    int alpha;
    bool stable, pause, hidden, photo, save, timer, shot, copy, deform;
};

inline bool Allowed(State s)
{
    return s.finder && s.black && s.alpha == 100 && s.stable && !s.pause && !s.hidden &&
           !s.photo && !s.save && !s.timer && !s.shot && !s.copy && !s.deform;
}

inline Aperture Opening(int w, int h, float x, float y, float vw, float vh, float pad)
{
    auto bound = [](float v, int n) { return v < 0 ? 0.f : v > n ? float(n) : v; };
    Aperture a{bound(x+pad,w), bound(y+pad,h), bound(x+vw-pad,w), bound(y+vh-pad,h)};
    if (a.left > a.right) a.left = a.right = (a.left + a.right) * .5f;
    if (a.top > a.bottom) a.top = a.bottom = (a.top + a.bottom) * .5f;
    return a;
}

// The mask is built in logical coordinates. Round outwards *after* scaling.
inline Rect Tiles(Aperture a, int lw, int lh, int w, int h)
{
    auto low = [](float x, int n, int logical) { return int(x*n/logical) & ~31; };
    auto high = [](float x, int n, int logical) {
        const int end = (int(ceilf(x*n/logical)) + 31) & ~31;
        return (end < n ? end : n) - 1;
    };
    return {low(a.left,w,lw), low(a.top,h,lh), high(a.right,w,lw), high(a.bottom,h,lh)};
}
}
