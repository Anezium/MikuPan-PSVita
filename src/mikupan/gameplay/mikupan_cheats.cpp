#include "mikupan/gameplay/mikupan_cheats.h"

#include "main/glob.h"

MIKUPAN_NAMESPACE_BEGIN

namespace MikuPanCheats
{
namespace
{
// Film types 1..4, spirit stones, herbs, sacred water and the Mirror Stone.
// The caps are those of the pick-up code: one mirror, 99 of the others.
constexpr int kFirstSupply = 1;
constexpr int kLastSupply = 8;
constexpr int kMirrorStone = 8;
constexpr int kMaxPower = 3;

// func_sub / func_spe: 0 hidden, 1 for sale, 2 owned, 3 equipped.
constexpr int kOwned = 2;

int SupplyCap(int item)
{
    return item == kMirrorStone ? 1 : 99;
}
}

bool SuppliesFull(void)
{
    for (int item = kFirstSupply; item <= kLastSupply; item++)
    {
        if (poss_item[item] < SupplyCap(item))
        {
            return false;
        }
    }
    return true;
}

void RefillSupplies(void)
{
    for (int item = kFirstSupply; item <= kLastSupply; item++)
    {
        if (poss_item[item] < SupplyCap(item))
        {
            poss_item[item] = static_cast<u_char>(SupplyCap(item));
        }
    }
}

bool CameraUpgraded(void)
{
    const auto& camera = cam_custom_wrk;
    if (camera.charge_range < kMaxPower || camera.charge_speed < kMaxPower
        || camera.charge_max < kMaxPower)
    {
        return false;
    }
    for (int i = 0; i < 5; i++)
    {
        if (camera.func_sub[i] < kOwned || camera.func_spe[i] < kOwned)
        {
            return false;
        }
    }
    return true;
}

void UpgradeCamera(void)
{
    auto& camera = cam_custom_wrk;
    camera.charge_range = kMaxPower;
    camera.charge_speed = kMaxPower;
    camera.charge_max = kMaxPower;
    for (int i = 0; i < 5; i++)
    {
        // What is equipped stays equipped.
        if (camera.func_sub[i] < kOwned)
        {
            camera.func_sub[i] = kOwned;
        }
        if (camera.func_spe[i] < kOwned)
        {
            camera.func_spe[i] = kOwned;
        }
    }
}
}

MIKUPAN_NAMESPACE_END
