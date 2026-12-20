// Compare a batched warm-up with 60 public single steps, including the
// untouched regions of the mesh and the animation packet.
#include <cassert>
#include <cstdio>
#include <cstring>
#include <initializer_list>
#include "graphics/motion/motion.h"

static unsigned inversions, checks;
static void inverse(sceVu0FMATRIX dst, sceVu0FMATRIX src)
{
    ++inversions;
    motSetInvMatrix(dst, src);
}

#define motSetInvMatrix inverse
#include "graphics/motion/accessory.cpp"
#undef motSetInvMatrix

MANMDL_DAT manmdl_dat[21];
static struct State {
    sceVu0FVECTOR mesh[4 + 40 + 1];
    CLOTH_CTRL panels[2];
    alignas(16) u_int packet[2048];
} state, initial, expected;

void *MikuPan_GetHostPointer(int offset)
{
    assert(offset == 0);
    return state.mesh;
}

enum Wrist { None, Separate, Shared };

static void check(u_int model, u_char type, Wrist wrist, bool contacts, bool crossed = false,
                  bool full = false)
{
    u_int pack[24] = {1};
    SgCOORDUNIT pose[3] = {};
    for (auto &bone : pose) sceVu0UnitMatrix(bone.lwmtx);
    pose[1].lwmtx[3][0] = 9.0f;
    SPHERE sphere = {{0, 0, 0}, 3};
    TUBE tube = {{-3, 0, 0}, {3, 0, 0}, 2, 0};
    COLLISION_DAT collision[] = {{&sphere, 0, 2}, {&tube, 1, 2}, {&sphere, 0, 1},
                                 {&tube, 1, 1}, {&sphere, 0, 2}};
    if (!full) collision[2].dat = nullptr;
    CLOTH data = {0.94f, 0.893f, 0.125f, 5, 4, type};
    sceVu0FVECTOR ends[4] = {{1, 2, 3, 1}, {2, 3, 4, 1}, {3, 1, 0, 1}, {1, 0, 0, 1}};
    auto *vtx = state.mesh + 4;
    CLOTH_DAT desc[2] = {{&data, wrist == Shared ? vtx : wrist == Separate ? ends : nullptr,
                          0, 1, 0, u_char(contacts)}};
    manmdl_dat[model].cdat = desc;
    std::memset(&state, 0, sizeof(state));
    for (int i = 0; i < 40; ++i)
    {
        vtx[i][0] = (i / 4) * 0.625f;
        vtx[i][1] = (i % 4) * 0.375f;
        vtx[i][2] = (i / 20) * 0.25f;
        vtx[i][3] = 1.0f;
    }
    vtx[0][3] = -0.0f;
    vtx[1][3] = 1.125f;
    auto *panel = state.panels;
    acsInitCloth(panel, pack, state.packet, model);
    if (crossed)
    {
        // Make the second sheet depend on a later update in the first.
        const unsigned split = (panel->spring_num - panel->p_num / 2) / 2;
        panel->spring[split].p1 = panel->spring[3].p2;
    }
    for (unsigned flags : {3u, 1u, 5u, 0xffu})
    {
        // Reuse the same addresses with a different pose and wrist input.
        pose[0].lwmtx[3][1] += 0.75f;
        ends[0][1] -= 0.25f;
        panel->reset_flg = flags;
        std::memcpy(&initial, &state, sizeof(state));
        for (int step = 0; step < 60; ++step)
            acsMoveCloth(vtx, panel, pose, collision, 1.919f, 1.0f, model);
        std::memcpy(&expected, &state, sizeof(state));
        std::memcpy(&state, &initial, sizeof(state));
        inversions = 0;
        acsWarmCloth(vtx, panel, pose, collision, 1.919f, model);
        assert(!std::memcmp(&state, &expected, sizeof(state)));
        const unsigned matrices = contacts ? (full ? 6u : 3u) : 1u;
        assert(inversions == matrices * (wrist == Shared ? 60u : 1u));
        ++checks;
    }
}

int main()
{
    check(M020_SAKASA, 1, Separate, false);
    check(M020_SAKASA, 1, Separate, false, true);
    check(M020_SAKASA, 1, None, false);
    check(M020_SAKASA, 1, Shared, false);
    check(M020_SAKASA, 1, Separate, true);
    check(M020_SAKASA, 1, Separate, true, false, true);
    check(M020_SAKASA, 1, Shared, true, false, true);
    check(M015_KOMUSO, 0, None, true);
    for (u_char type : {0, 2, 3, 4}) check(M020_SAKASA, type, None, false);
    std::printf("Cloth warm-up, %u full-state checks passed\n", checks);
}
