#pragma once

#ifdef MIKUPAN_VITA_QA
#include "mikupan/mikupan_region.h"

MIKUPAN_NAMESPACE_BEGIN

// Main-thread only. Neither the configuration nor the game's save structures
// contain these flags. Starting a new process always starts unassisted.
namespace MikuPanQA
{
struct Assists
{
    bool one_shot = false;
    bool protect_hp = false;
    bool keep_film = false;
};
inline Assists assists;

// Keep the evidence of assisted play even after "Reset" in the menu.
inline unsigned boosted_hits = 0;
inline unsigned blocked_hits = 0;
inline unsigned spared_frames = 0;

inline unsigned short PhotoDamage(unsigned short damage, unsigned short hp, unsigned status)
{
    // PhotoDmgChkSub is called only for framed combat targets. It will replace
    // 0x800 with the current shot's 0x20000 before EneDmgChk checks immunity.
    // Do not announce a kill on a protected target or reduce natural overkill.
    if (!assists.one_shot || !damage || damage >= hp ||
        ((status & 0x80000000u) && !(status & 0x20000u)))
        return damage;
    ++boosted_hits;
    return hp;
}
}

MIKUPAN_NAMESPACE_END
#endif
