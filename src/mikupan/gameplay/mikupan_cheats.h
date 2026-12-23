#pragma once

#include "mikupan/io/mikupan_xbox_costume.h"
#include "mikupan/mikupan_region.h"

MIKUPAN_NAMESPACE_BEGIN

// The Cheats section of Settings > Special. Main-thread only. The assists are
// in neither the configuration nor the game's save structures: starting the
// game always starts unassisted.
namespace MikuPanCheats
{
struct Assists
{
    bool one_shot = false;
    bool protect_hp = false;
    bool keep_film = false;
};
inline Assists assists;

// Keep the evidence of assisted play even after the assists are turned off.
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

// The costume to load: `forced` is the setting, 0 for the one picked in the
// story menu, else the costume plus one, counting the Xbox ones
// (mikupan_xbox_costume.h). An out of range value is ignored. Never written to the game's own state,
// so neither the save nor the unlocks change.
inline int Costume(int forced, int chosen)
{
    return forced >= 1 && forced <= MIKUPAN_COSTUME_COUNT ? forced - 1 : chosen;
}

// Stocks and camera upgrades of the story being played. These do go into the
// next save, so the menu asks first.
bool SuppliesFull(void);
void RefillSupplies(void);
bool CameraUpgraded(void);
void UpgradeCamera(void);
}

MIKUPAN_NAMESPACE_END
