#pragma once

#include <cmath>

namespace FinderClip
{
// One outcome per rendered tick. Keep this order in the 300-frame log.
enum class Refusal : unsigned { Pad, State, Effect, Deform, Blur, Armed, Clear, Copy, DQ, Other, Count };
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

// Only the preceding frame's actual opaque mask can arm the next scene.
// Keep "used" latched through late queries even after the scene has ended.
struct Scene
{
    Rect rect{};
    bool pending=false, confirmed=false, armed=false, cleared=false, used=false;
    unsigned cooldown=0;

    void next()
    {
        armed=confirmed && !cooldown;
        pending=confirmed=cleared=used=false;
        if (cooldown) --cooldown;
    }

    void predict(bool safe, Rect current)
    {
        armed=armed && safe && rect.left==current.left && rect.top==current.top &&
              rect.right==current.right && rect.bottom==current.bottom;
    }

    bool mesh(bool main)
    {
        if (!armed || !cleared || !main) return false;
        used=true;
        return true;
    }

    bool probe(float x, float y)
    {
        if ((!armed && !used && !confirmed) ||
            (x>=rect.left+2 && x<=rect.right-2 && y>=rect.top+2 && y<=rect.bottom-2))
            return true;
        armed=false;
        cooldown=60;
        return !used; // Never report a hit against clear depth. Retain the prior result.
    }
};
}
