#pragma once

#ifdef MIKUPAN_VITA_LOT4_DIAG
#include <stdint.h>
namespace Lot4
{
enum Section { Grain, Swizzle, MirrorGirl, MainGirl, EnemyPrep, EnemyDraw, IG2, IG3, Tail, Sections };
extern "C" uint64_t MikuPan_Lot4Begin();
extern "C" void MikuPan_Lot4End(unsigned section,uint64_t start);
extern "C" void MikuPan_Lot4IG2();
extern "C" void MikuPan_Lot4Band(bool parallel);
struct Scope
{
    Section section;
    uint64_t start;
    explicit Scope(Section s):section(s),start(MikuPan_Lot4Begin()) { if (start && s==IG2) MikuPan_Lot4IG2(); }
    ~Scope() { if (start) MikuPan_Lot4End(section,start); }
};
}
#endif
