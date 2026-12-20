// Compile SceneScenePrerender itself against a 64-room table. Record the
// lighting and model calls, including a cutscene with only embedded lights.
#include <cassert>
#include <cstdio>
#include <vector>

using u_int = unsigned int;
using sceVu0FVECTOR = float[4];
struct SgLIGHT { int num; };
struct SCN_ANM_MDL { int mdl_no; };
struct SCENE_CTRL {
    int room_no, furn_num, door_num;
    SCN_ANM_MDL furn_mdl[2], door_mdl[2];
};
static struct { u_int *near_sgd, *ss_sgd, *lit_data; } room_addr_tbl[64];
static SCENE_CTRL scene_ctrl[1];
static int scn_now_play_id;
static struct { sceVu0FVECTOR zd; } camera;
static u_int near_model = 1, ss_model = 2, furniture = 3, door = 4, pack = 5;
static u_int *furn_addr_tbl[] = {nullptr, &furniture};
static u_int *door_addr_tbl[] = {&door, nullptr};
static std::vector<unsigned> calls;

static void SgReadLights(u_int *model, u_int *lights, float *, SgLIGHT *, int,
                         SgLIGHT *, int, SgLIGHT *, int)
{
    assert(lights || model);
    calls.push_back(lights ? *lights : *model);
}
static void SgSetAmbient(float *) { calls.push_back(6); }
static void SgSetInfiniteLights(float *, SgLIGHT *, int) { calls.push_back(7); }
static void SgSetPointLights(SgLIGHT *, int) { calls.push_back(8); }
static void SgSetSpotLights(SgLIGHT *, int) { calls.push_back(9); }
static void SgResetPreRender(u_int *model) { calls.push_back(*model); }

#include "scene_prerender.inc"

static void check(int room, const std::vector<unsigned> &expected)
{
    calls.clear();
    scene_ctrl[0] = {room, 2, 2, {{0}, {1}}, {{0}, {1}}};
    SceneScenePrerender();
    assert(calls == expected);
}

int main()
{
    room_addr_tbl[0] = {&near_model, &ss_model, &pack};
    room_addr_tbl[12] = {&near_model, nullptr, nullptr};
    room_addr_tbl[63] = {nullptr, nullptr, &pack};
    check(-1, {});
    check(64, {});
    check(255, {});
    check(0, {5, 6, 7, 8, 9, 1, 2, 3, 4});
    check(11, {});
    check(12, {1, 6, 7, 8, 9, 1, 3, 4});
    check(63, {5, 6, 7, 8, 9, 3, 4});
    check(255, {});
    std::puts("Scene lighting passed for missing rooms, embedded lights and separate packs");
}
