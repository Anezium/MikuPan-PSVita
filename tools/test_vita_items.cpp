// Host fixtures for test_vita_items.py. Only projection, visibility and drawing
// are stubbed. The room lists and the selection of active sparkles are real.
#include <cassert>
#include <cstddef>
#include <cstring>

using u_char = unsigned char;
using u_short = unsigned short;
using u_int = unsigned int;
using sceVu0FVECTOR = float[4];
using sceVu0IVECTOR = int[4];
using sceVu0FMATRIX = float[4][4];
#include "items_types.inc"

struct OldItemDisplay { u_short item_no; u_char disp; sceVu0FVECTOR pos; };
static_assert(offsetof(ITEM_DISP_WRK, pos) == offsetof(OldItemDisplay, pos));
static_assert(sizeof(ITEM_DISP_WRK) == sizeof(OldItemDisplay));

static ITEM_DISP_WRK item_dsp_wrk[2][16];
static MAP_ITEM_DAT map_item_dat[162];
static MAP_FILE_DAT map_file_dat[4][50];
static u_short item_ap[300][2];
static u_char poss_file[4][50];
static struct { u_char disp_no[2], disp_bak[2]; float pos[2][4]; } room_wrk;
static struct { struct { sceVu0FVECTOR pos, rot; } move_box; } plyr_wrk;
static int init_newitem = 1;
static struct Spark { unsigned flow; float rot, cnt; sceVu0FVECTOR pos; } ni[24];
static int draws;
static sceVu0FMATRIX SgWSMtx;
static constexpr float PI = 3.14159265f;
static float vu0Rand() { return 0.1f; }
static int OutSightChk(float*, float*, float, float, float) { return 0; }
static int PlyrNoticeObjectChk(float*, float *dist) { dist[0] = 1.0f; return 1; }
static void Vu0CopyVector(float *o, const float *s) { std::memcpy(o, s, sizeof(sceVu0FVECTOR)); }
static void sceVu0UnitMatrix(sceVu0FMATRIX) {}
static void sceVu0TransMatrix(sceVu0FMATRIX, sceVu0FMATRIX, sceVu0FVECTOR) {}
static void sceVu0MulMatrix(sceVu0FMATRIX, sceVu0FMATRIX, sceVu0FMATRIX) {}
static void sceVu0RotTransPers(sceVu0IVECTOR v, sceVu0FMATRIX, sceVu0FVECTOR, int)
{
    v[0] = v[1] = v[2] = 0x8000;
}
static void SetNewItemEffect(Spark *) { ++draws; }

#include "items.inc"

static void check(int count)
{
    draws = 0;
    CheckItemEffect();
    assert(draws == count);
}

int main()
{
    sceVu0FVECTOR gaze{};
    room_wrk.disp_no[0] = 9;
    room_wrk.disp_no[1] = 3;
    ResetItemDisplayWork();
    for (const auto& room : item_dsp_wrk)
        for (const auto& slot : room)
            assert(slot.item_no == 0xffff && slot.room_id == 0xff);
    check(0);
    assert(GetMapItemJudge() == 0xffff && !NeckTargetItemChk(gaze));

    // Both rooms have all sixteen slots populated, with no trailing sentinel.
    // 32 eligible entries exceed both the 24-entry history and 16-draw limit.
    for (int i = 0; i < 32; ++i)
    {
        map_item_dat[i].room = room_wrk.disp_no[i / 16];
        map_item_dat[i].pos_x = 10 + i;
    }
    ItemDispCtrl();
    assert(item_dsp_wrk[0][15].item_no == 15 && item_dsp_wrk[1][15].item_no == 31);
    assert(GetMapItemJudge() == 0 && NeckTargetItemChk(gaze) && gaze[0] == 10);
    check(16);
    check(16);

    // Between a room switch and a refresh, none of the stale items may be used.
    room_wrk.disp_no[0] = 6;
    room_wrk.disp_no[1] = 0xff;
    assert(GetMapItemJudge() == 0xffff && !NeckTargetItemChk(gaze));
    check(0);
    SetItemDispData(1);
    assert(item_dsp_wrk[1][0].item_no == 0xffff);

    // Check the separate path for documents and a transition back to empty.
    poss_file[1][4] = 1;
    map_file_dat[1][4].room = 6;
    map_file_dat[1][4].map_dsp = 1;
    map_file_dat[1][4].pos_x = 74;
    SetItemDispData(0);
    assert(GetMapItemJudge() == 0xa004 && NeckTargetItemChk(gaze) && gaze[0] == 74);
    check(1);
    ResetItemDisplayWork();
    check(0);
    assert(GetMapItemJudge() == 0xffff && !NeckTargetItemChk(gaze));
}
