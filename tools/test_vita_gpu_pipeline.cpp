#include <cassert>
#include <cmath>
#include <initializer_list>
#include <cstdio>
#include "mikupan/finder_clip.h"

static void finder()
{
    using namespace FinderClip;
    const auto a = Opening(791,448,75.5f,0,640,448,28);
    assert(a.left == 103.5f && a.right == 687.5f && a.top == 28 && a.bottom == 420);
    for (auto [w,h] : {Size{960,544}, Size{768,448}, Size{672,384}, Size{576,320}}) {
        const auto c = Tiles(a,791,448,w,h);
        assert(c.left <= a.left*w/791 && c.right+1 >= a.right*w/791);
        assert(c.top <= a.top*h/448 && c.bottom+1 >= a.bottom*h/448);
        assert(!(c.left%32 || c.top%32 || (c.bottom+1)%32 || (c.right+1)%32));
        if (w==960) assert(c.left==96 && c.top==32 && c.right==863 && c.bottom==511);
    }
    State s{true,true,100,true,false,false,false,false,false,false,false,false};
    assert(Allowed(s));
    for (auto flag : {&State::finder,&State::black,&State::stable,&State::pause,&State::hidden,
                      &State::photo,&State::save,&State::timer,&State::shot,&State::copy,&State::deform}) {
        auto changed=s;
        changed.*flag=!(s.*flag);
        assert(!Allowed(changed));
    }
    for (int alpha=0;alpha<100;++alpha) { s.alpha=alpha; assert(!Allowed(s)); }
    std::puts("finder guards and 360/510 native tiles OK");
}

int main()
{
    finder();
}
