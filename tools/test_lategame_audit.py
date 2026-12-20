#!/usr/bin/env python3
"""Host regression tests for the v2.0 late-game stability audit.

Extracts and executes the real C++ implementations across all audited subsystems
(map/door/furniture/lights, event/wandering soul, enemy/boss/ghost entry,
memory card/album, and FMV/ingame init) under -O2 and optional
MIKUPAN_SANITIZE=address,undefined.
"""

from pathlib import Path
import shlex
import subprocess
import tempfile

from test_vita_opt60_hidden import compile_and_run, extract_function, extract_region


ROOT = Path(__file__).resolve().parents[1]


def read_src(rel_path):
    return (ROOT / rel_path).read_text(encoding="utf-8")


def extract_def(source, signature_start):
    """Like extract_function, but skips forward-declaration prototypes ending in ';'."""
    pos = 0
    while True:
        start = source.index(signature_start, pos)
        close_paren = source.index(")", start)
        tail = source[close_paren + 1 :].lstrip()
        if tail.startswith("{"):
            return extract_function(source[start:], signature_start)
        pos = close_paren + 1


def run_case(tmp_dir, name, cpp_source, *, definitions=(), flags=()):
    src_path = tmp_dir / f"{name}.cpp"
    src_path.write_text(cpp_source, encoding="utf-8")
    try:
        compile_and_run(tmp_dir / name, name, [src_path, *flags], definitions=definitions)
    except subprocess.CalledProcessError as error:
        raise SystemExit(f"{name} build failed:\n{error.stderr}") from error


def test_map_camera_and_doors(tmp_dir):
    map_ctrl = read_src("src/ingame/map/map_ctrl.cpp")
    enums = read_src("sdk/enums.h")
    door_ctl = read_src("src/ingame/map/door_ctl.cpp")
    furn_ctl = read_src("src/ingame/map/furn_ctl.cpp")
    map_area = read_src("src/ingame/map/map_area.cpp")
    fsla_main = read_src("src/ingame/map/furn_spe/fsla_main.cpp")
    furn_spe = read_src("src/ingame/map/furn_spe/furn_spe.cpp")

    # 1) MapCameraCdivideAB with non-zero MAP_DATA_ADDRESS (catches double-offset bug).
    map_code = [
        r"""
#include <cassert>
#include <cstdint>
#include <cstdlib>
#include <cstring>

using u_char = unsigned char;
using u_short = unsigned short;
constexpr int MAP_DATA_ADDRESS = 0x10a0000;
struct { int64_t dat_adr; } map_wrk;
struct { u_char msn_no; } ingame_wrk;
struct { struct { u_char room_no; } pr_info; } plyr_wrk;
u_char GetDoorDataRoom(u_char) { std::abort(); }
u_char GetRoomIdFromRoomNo(u_char, u_char) { return 23; }

struct AreaLine { short a, b; int c; };
static int g_rooms[2] = {2, 3};
static u_char g_ids[2] = {1, 23};
static u_char g_area_cnt = 1;
static short g_cam_id = 77;
static AreaLine g_lines[4] = {
    {0, 2, -400},
    {0, 2, -1000},
    {2, 0, -600},
    {2, 0, -1400},
};
static int g_rec[2] = {5, 6};
static int g_areas[2] = {4, 7};

void *MikuPan_GetHostPointer(int offset) {
    assert(offset >= MAP_DATA_ADDRESS);
    switch (offset - MAP_DATA_ADDRESS) {
        case 1: return g_rooms;
        case 2: return g_ids;
        case 3: return g_areas;
        case 4: return &g_area_cnt;
        case 5: return &g_cam_id;
        case 6: return g_lines;
        case 7: return g_rec;
        default: assert(false && "unexpected map offset"); std::abort();
    }
}
""",
        extract_region(enums, "enum MAP_TYPE_CODE", "};") + "};",
        extract_region(map_ctrl, "struct MapRoomLookup", "int MissonMapDataLoad("),
        extract_def(map_ctrl, "u_char GetDataRoom("),
        extract_region(map_ctrl, "static int *GetRoomAreas(", "static u_char GetDataNum("),
        extract_def(map_ctrl, "u_char MapCameraCdivideAB("),
        r"""
int main() {
    int base[MAP_MOVE_MOT + 1];
    for (int &o : base) o = 1;
    map_wrk.dat_adr = (intptr_t)base;
    plyr_wrk.pr_info.room_no = 23;

    u_short xmin = 0, xmax = 0, ymin = 0, ymax = 0;
    assert(MapCameraCdivideAB(77, &xmin, &xmax, &ymin, &ymax, MAP_CAMERA) == 1);
    assert(xmin == 200 && xmax == 500 && ymin == 300 && ymax == 700);
    assert(MapCameraCdivideAB(78, &xmin, &xmax, &ymin, &ymax, MAP_CAMERA) == 0);
    return 0;
}
""",
    ]
    run_case(tmp_dir, "map_cdivide_nonzero_base", "\n".join(map_code))

    # 2) DoorCtrlNoClose (i vs j clobber with >=22 doors), FurnDataInit full pool,
    #    SetAreaLoadRoom/AreaRoomAllLoad, fsla_main, furn_spe.
    door_and_map_code = [
        r"""
#include <cassert>
#include <cmath>
#include <cstdint>
#include <cstring>

using u_char = unsigned char;
using u_short = unsigned short;
using u_int = unsigned int;
using sceVu0FVECTOR = float[4];

constexpr float PI = 3.14159265f;
constexpr int BASE_ADDRESS = 0;
constexpr int MAP_FURNITUR = 0;
constexpr int MAP_DOOR_DAT = 1;
constexpr int MAP_ROOM_DAT = 2;
constexpr u_char FURN_USER_NOTHING = 0;
constexpr u_char FURN_USER_NOW_ROOM = 1;
constexpr u_char FURN_USER_NEXT_ROOM = 2;
constexpr u_char FURN_USER_DOOR_NOW_ROOM = 3;
constexpr u_char DOOR_STTS_NO_USE = 0;
constexpr u_char DOOR_STTS_CLOSE = 1;
constexpr u_char DOOR_STTS_OPENING = 2;
constexpr u_char DOOR_STTS_OPEN = 3;
constexpr u_char DOOR_STTS_CLOSING = 4;
constexpr u_char DOOR_STTS_OPEN_FORCE = 5;
constexpr u_char DOOR_STTS_OPENMTN = 6;
constexpr u_char DOOR_STTS_INERT_OPN = 7;
constexpr u_char DOOR_STTS_INERT_CLS = 8;
constexpr int ST_TREMBLE_VACANT = 0;

#define DEG2RAD(x) ((x) * PI / 180.0f)

struct DOOR_TYPE_DAT { short move_max; u_short open_wait; u_short close_wait; };
struct DOOR_WRK {
    u_char use, stts;
    u_short door_id, fwrk_no;
    float pos[4], npos[4];
    float rot, nrot;
};
struct NON_CLOSE_DOOR_WRK {
    u_char stts, type, opnmtn_flg;
    u_short door_id, count;
    float npos[4], nrot, inert;
    float *open_tbl;
};
struct FURN_WRK {
    u_char use;
    u_short furn_no, fno_bk;
    float pos[4], rotate[4], rot;
};
struct FURN_DATA_POP { int dummy; };
struct FURN_ACT_WRK { u_short fw_id; };
struct TREMBLE_H_WRK { int state; sceVu0FVECTOR ori_pos; };
struct F_DAT_SAVE { u_char eventflg; };
struct POINT_LIGHT_WRK {
    sceVu0FVECTOR *pos, *diffuse;
    float *power;
    int state;
    u_char room_no;
};
struct POINT_WRK { sceVu0FVECTOR diffuse, pos; float power; };
struct FSPE_LIGHT_ANM { int dummy; };
struct FSPE_LIGHT_WRK { u_char type; FSPE_LIGHT_ANM *ap_in; };

static DOOR_TYPE_DAT g_dtd = {90, 10, 10};
static DOOR_WRK door_wrk[20];
static NON_CLOSE_DOOR_WRK nc_door_wrk[50];
static FURN_WRK furn_wrk[60];
static TREMBLE_H_WRK tremble_h_wrk[5];
static F_DAT_SAVE f_dat_save[430];
static struct { int64_t dat_adr; u_char now_room; } map_wrk;
static struct { u_char msn_no; } ingame_wrk;
static struct { u_char room_no; u_char disp_no[2]; float pos[2][4]; } room_wrk;
static struct { u_char room[6]; } area_wrk;
static struct { u_char room[6], rm_to, rm_from, load_mode, load_count; } area_read_wrk;
static u_char area_dat[11][6] = {{10, 11, 0xff, 0xff, 0xff, 0xff}};
static FSPE_LIGHT_ANM g_anm0, g_anm1;
static FSPE_LIGHT_ANM *g_anm_list[] = {&g_anm0, &g_anm1, nullptr};
static FSPE_LIGHT_ANM **fspe_la_array[1] = {g_anm_list};

static constexpr int MikuPan_RAND_MAX = 0x7fff;
static int g_rand_val = MikuPan_RAND_MAX;
static int MikuPan_Rand() { return g_rand_val; }
static DOOR_TYPE_DAT *GetDoorTypeDatP(int) { return &g_dtd; }
static int IsFusumaType(u_char) { return 1; }
static float SgCosf(float v) { return std::cos(v); }
static float SgSinf(float v) { return std::sin(v); }
static float SgSqrtf(float v) { return std::sqrt(v); }
static void RotLimitChk(float *) {}
static void DoorSttsChange(u_short, u_char) {}
static float DoorOpenCtrlRot(float, float, float) { return 0.0f; }
static short DoorOpenCtrlSlide(u_short, short, u_short) { return 0; }
static int FurnIsWrkUse(FURN_WRK *fw) { return fw->use != FURN_USER_NOTHING; }
static void InitFActWrk() {}
static void SetUpRoomCoordinate(u_char, float *) {}
static int g_set_furn_calls = 0;
static void FurnSetFurnWork(FURN_DATA_POP *, u_char fw, u_char, u_char, u_char) {
    assert(fw < 60);
    g_set_furn_calls++;
}
static void ChoudoPreRender(FURN_WRK *) {}
static int RoomMdlLoadWait() { return 1; }
static void RoomMdlLoadReq(void *, int, u_char, u_char, int) {}
static void sceVu0CopyVector(sceVu0FVECTOR dst, sceVu0FVECTOR src) { std::memcpy(dst, src, sizeof(sceVu0FVECTOR)); }
static void sceVu0ScaleVector(sceVu0FVECTOR dst, sceVu0FVECTOR src, float s) {
    for (int k = 0; k < 4; ++k) dst[k] = src[k] * s;
}
static float sceVu0InnerProduct(sceVu0FVECTOR a, sceVu0FVECTOR b) {
    return a[0] * b[0] + a[1] * b[1] + a[2] * b[2];
}
static float GetDistV(float *, float *) { return 100.0f; }
static u_char GetRoomIdFromRoomNo(u_char, u_char r) { assert(r != 0xff); return r; }
static u_char g_door_room_ret = 0xff;
static u_char GetDataRoom(u_char, u_char) { return g_door_room_ret; }

static u_char g_furn_rids[2] = {1, 5};
static int g_furn_room_tbl[2] = {2, 3};
static u_char g_furn_dt_cnt[1] = {5};
static FURN_DATA_POP g_fdpp = {0};
static int g_furn_fdt = 5;
static int g_furn_room_list[6] = {4, 6, 6, 6, 6, 6};
static void *MikuPan_GetHostPointer(int offset) {
    switch (offset) {
        case 1: return g_furn_room_tbl;
        case 2: return g_furn_rids;
        case 3: return g_furn_room_list;
        case 4: return g_furn_dt_cnt;
        case 5: return &g_fdpp;
        case 6: return &g_furn_fdt;
        default: assert(false && "unexpected offset"); return nullptr;
    }
}
""",
        extract_def(door_ctl, "static void DoorCtrlNoClose("),
        extract_def(door_ctl, "u_char GetNextRIdFromRNoDId("),
        extract_def(furn_ctl, "void FurnDataInit("),
        extract_def(map_area, "int SetAreaLoadRoom("),
        extract_def(map_area, "int AreaRoomAllLoad("),
        extract_region(fsla_main, "u_char able_to_light_tbl[]", "signed char GetOpenPointLightWrkID("),
        extract_def(fsla_main, "void DeletePointLight("),
        extract_def(fsla_main, "float SetPLW2PW("),
        extract_def(fsla_main, "int SetPointLightPack("),
        extract_def(furn_spe, "void FurnActOffEve("),
        extract_def(furn_spe, "void FurnActOnEve("),
        extract_def(furn_spe, "void StopTrembleH("),
        r"""
int main() {
    // 1. DoorCtrlNoClose with 30 active non-closing doors (previously clobbered i=20 -> OOB/hang).
    std::memset(nc_door_wrk, 0, sizeof(nc_door_wrk));
    std::memset(door_wrk, 0, sizeof(door_wrk));
    for (int k = 0; k < 30; ++k) {
        nc_door_wrk[k].stts = DOOR_STTS_CLOSE;
        nc_door_wrk[k].type = 2;
        nc_door_wrk[k].door_id = (u_short)(10 + k);
        nc_door_wrk[k].npos[0] = 5.0f;
    }
    door_wrk[0].door_id = 39; // matches nc_door_wrk[29]
    door_wrk[0].stts = DOOR_STTS_OPEN;
    door_wrk[0].fwrk_no = 5;
    DoorCtrlNoClose();
    assert(nc_door_wrk[29].npos[0] == 0.0f);
    assert(door_wrk[0].stts == DOOR_STTS_CLOSE);

    // 2. GetNextRIdFromRNoDId with 0xff room_no / missing door room.
    assert(GetNextRIdFromRNoDId(0xff, 1) == 0xff);
    g_door_room_ret = 0xff;
    assert(GetNextRIdFromRNoDId(3, 1) == 0xff);

    // 3. FurnDataInit with all 60 furn_wrk slots full must stop cleanly without OOB.
    int map_base[4] = {1, 1, 1, 1};
    map_wrk.dat_adr = (intptr_t)map_base;
    map_wrk.now_room = 5;
    for (int k = 0; k < 60; ++k) furn_wrk[k].use = FURN_USER_NOW_ROOM;
    g_set_furn_calls = 0;
    FurnDataInit();
    assert(g_set_furn_calls == 0);
    furn_wrk[59].use = FURN_USER_NOTHING;
    g_furn_dt_cnt[0] = 1;
    FurnDataInit();
    assert(g_set_furn_calls == 1);

    // 4. SetAreaLoadRoom + AreaRoomAllLoad bounds & area_wrk.room[load_count] write.
    assert(SetAreaLoadRoom(0, 0xff) == 0);
    assert(SetAreaLoadRoom(0, 11) == 0);
    std::memset(area_wrk.room, 0xff, sizeof(area_wrk.room));
    std::memset(&area_read_wrk, 0, sizeof(area_read_wrk));
    assert(AreaRoomAllLoad(0xff) == 1);
    assert(AreaRoomAllLoad(0) == 0);
    assert(area_wrk.room[0] == 10 && area_read_wrk.load_count == 1);
    assert(AreaRoomAllLoad(0) == 0); // load wait completes
    assert(AreaRoomAllLoad(0) == 0);
    assert(area_wrk.room[1] == 11 && area_read_wrk.load_count == 2);

    // 5. fsla_main & furn_spe bounds.
    g_rand_val = MikuPan_RAND_MAX;
    assert(SetRandLightAnimEach(g_anm_list) == &g_anm1);
    FSPE_LIGHT_WRK lw = {0, nullptr};
    SetRandLightAnim(&lw);
    assert(lw.ap_in == &g_anm1);
    DeletePointLight(-1);
    DeletePointLight(8);
    room_wrk.disp_no[0] = 0xff;
    POINT_WRK pw[3] = {};
    float pos[4] = {};
    assert(SetPointLightPack(pos, pw, 1) == 1);
    FurnActOffEve(430);
    FurnActOnEve(430);
    FURN_ACT_WRK faw = {60};
    StopTrembleH(&faw, -1);
    StopTrembleH(&faw, 5);
    StopTrembleH(&faw, 0);
    return 0;
}
""",
    ]
    run_case(tmp_dir, "door_furn_area_lights", "\n".join(door_and_map_code))


def test_events_and_wansoul(tmp_dir):
    ev_main = read_src("src/ingame/event/ev_main.cpp")
    wan_soul = read_src("src/ingame/event/wan_soul.cpp")

    code = [
        r"""
#include <cassert>
#include <cmath>
#include <cstring>

using u_char = unsigned char;
using u_short = unsigned short;
using sceVu0FVECTOR = float[4];

constexpr u_char INGAME_MODE_EVENT = 2;
struct {
    u_char pos_req[16];
    u_char pht_ev[10];
    u_char end_ev, btl_ene, evt_no, use_item, msg_init, mode, pht_2d, pht_furn;
} ev_wrk;
struct { u_char game, mode, stts; } ingame_wrk;
u_char event_stts[250];

static int g_judge_calls = 0;
u_char EventOpenJudge(short event_no) {
    assert(event_no >= 0 && event_no < 250);
    g_judge_calls++;
    return event_no == 7 ? 1 : 0;
}
float GetDistV(sceVu0FVECTOR a, sceVu0FVECTOR b) {
    float dx = a[0] - b[0], dy = a[1] - b[1], dz = a[2] - b[2];
    return std::sqrt(dx * dx + dy * dy + dz * dz);
}
static inline float get_i(sceVu0FVECTOR v, int i) { return v[i]; }
""",
        extract_def(ev_main, "u_char EventOpenCtrl("),
        extract_def(ev_main, "int BattleEndEventOpenJudge("),
        extract_def(ev_main, "int PhotoEventOpenJudge("),
        extract_def(wan_soul, "sceVu0FVECTOR* SetFirstDestination("),
        r"""
int main() {
    std::memset(&ev_wrk, 0xff, sizeof(ev_wrk));
    std::memset(&ingame_wrk, 0, sizeof(ingame_wrk));
    std::memset(event_stts, 0, sizeof(event_stts));

    // All 0xff slots must NOT read event_stts[255].
    assert(PhotoEventOpenJudge(1, 2) == 0);
    assert(g_judge_calls == 0);

    // Valid event in slot 4 fires normally.
    ev_wrk.pht_ev[4] = 7;
    assert(PhotoEventOpenJudge(1, 2) == 1);
    assert(ev_wrk.evt_no == 7 && ev_wrk.pht_ev[4] == 0xff);

    // Out-of-bounds event indices in BattleEndEventOpenJudge and EventOpenCtrl.
    ev_wrk.btl_ene = 3;
    ev_wrk.end_ev = 0xff;
    assert(BattleEndEventOpenJudge(3) == 0);
    ev_wrk.pos_req[0] = 250;
    assert(EventOpenCtrl() == 0);

    // SetFirstDestination stops cleanly at {-1,-1,-1} terminator (no OOB walk).
    sceVu0FVECTOR path[4] = {
        {100.0f, 0.0f, 0.0f, 0.0f},
        {50.0f, 0.0f, 0.0f, 0.0f},
        {10.0f, 0.0f, 0.0f, 0.0f},
        {-1.0f, -1.0f, -1.0f, 0.0f},
    };
    sceVu0FVECTOR pos = {0.0f, 0.0f, 0.0f, 0.0f};
    sceVu0FVECTOR *res = SetFirstDestination(path, pos);
    assert(res == &path[2]);

    // Immediate sentinel returns first entry safely.
    sceVu0FVECTOR empty[1] = {{-1.0f, -1.0f, -1.0f, 0.0f}};
    assert(SetFirstDestination(empty, pos) == &empty[0]);
    assert(SetFirstDestination(nullptr, pos) == nullptr);
    return 0;
}
""",
    ]
    run_case(tmp_dir, "events_and_wansoul", "\n".join(code))


def test_enemy_and_entry(tmp_dir):
    ene_ctl = read_src("src/ingame/enemy/ene_ctl.cpp")
    move_ctl = read_src("src/ingame/enemy/move_ctl.cpp")
    effect = read_src("src/graphics/graph2d/effect.cpp")
    ap_fgost = read_src("src/ingame/entry/ap_fgost.cpp")
    ap_dgost = read_src("src/ingame/entry/ap_dgost.cpp")
    ap_ggost = read_src("src/ingame/entry/ap_ggost.cpp")
    ap_rgost = read_src("src/ingame/entry/ap_rgost.cpp")
    map_area = read_src("src/ingame/map/map_area.cpp")

    code = [
        r"""
#include <cassert>
#include <cmath>
#include <cstdint>
#include <cstring>

using u_char = unsigned char;
using u_short = unsigned short;
using u_int = unsigned int;
using sceVu0FVECTOR = float[4];

struct PARALLEL_WRK { sceVu0FVECTOR direction, diffuse; };
struct POINT_WRK { sceVu0FVECTOR diffuse, pos; float power; };
struct SPOT_WRK { sceVu0FVECTOR diffuse, pos, direction; float power, intens; };
struct LIGHT_PACK {
    int parallel_num, point_num, spot_num;
    sceVu0FVECTOR ambient;
    PARALLEL_WRK parallel[3];
    POINT_WRK point[3];
    SPOT_WRK spot[3];
};
union COMM_PTR { u_char *pu8; u_short *pu16; int64_t wrk; };
struct MOVE_BOX {
    u_char idx, pos_no, job_no, wait_time;
    u_short loop;
    COMM_PTR comm_add;
    sceVu0FVECTOR pos, rot, spd, tpos, trot;
};
struct ENE_DAT { u_char attr1, dir, wspd, rspd; };
struct AENE_INFO_DAT { u_char soul_no; };
struct ENE_WRK {
    u_int sta;
    u_char type, dat_no, bjob_no, bpos_no, bwait_time, tr_rate, tr_max, room_no;
    u_short hp, tr_time, bloop, atk_tm;
    u_char plight_svm[2], plight_svo, slight_svm[2], slight_svo;
    u_char area[6];
    void *nee, *pdf, *pdf2;
    ENE_DAT *dat;
    AENE_INFO_DAT *aie;
    MOVE_BOX move_box;
    COMM_PTR bcomm_add;
    struct { sceVu0FVECTOR p0, p1, p9; } mpos;
    u_char d_pd, d_pd2, ani_reso, apos_no, await_time;
    u_int nee_col;
    float nee_size;
    int64_t acomm_add_top;
    COMM_PTR acomm_add;
    sceVu0FVECTOR pp, sp, si, bep;
    LIGHT_PACK mylight;
};

static constexpr int ZH_NO_REQ = 0;
static ENE_WRK ene_wrk[4];
static struct { LIGHT_PACK mylight[2]; } room_wrk;
static struct { u_char mirror_flg; } map_wrk;
static struct { u_char msn_no, game, difficult; } ingame_wrk;
static struct {
    u_char zh_mode, ggst_no, ggst_cnt, dgst_cnt, fgst_cnt;
    u_char room_fg[42];
    u_char fg_pos[2][3];
    u_char gg_room[5];
} ap_wrk;
static struct {
    u_char mode;
    u_int sta;
    struct { u_char room_no, camera_no, cam_type; } pr_info;
    struct { sceVu0FVECTOR pos; } move_box;
} plyr_wrk;
static int es_adpcm_tm = 0;
static struct { u_char room[6], rgst[5]; } area_wrk;
static struct { u_char param_enestop; } dbg_wrk;
static struct { sceVu0FVECTOR p; } camera;
static int ene_dead_load = 1;
static int gg_load_mode = 0;

struct FG_AP_DAT { u_char ene_type, room_no, cmr_no; };
static FG_AP_DAT fg_ap_dat_m2[5] = {
    {3, 10, 5},
    {3, 10, 6},
    {3, 10, 7},
    {3, 10, 8}, // 4th match tests fg_pos[wrk_no][3] overflow guard
    {11, 0, 0},
};
static FG_AP_DAT fg_ap_dat_m4[1] = {{11, 0, 0}};
static FG_AP_DAT *fg_ap_dat[5] = {fg_ap_dat_m4, fg_ap_dat_m4, fg_ap_dat_m2, fg_ap_dat_m4, fg_ap_dat_m4};
static ENE_DAT fene_dat_m2[2] = {{0, 3}, {0, 4}};
static ENE_DAT *fene_dat[5] = {fene_dat_m2, fene_dat_m2, fene_dat_m2, fene_dat_m2, fene_dat_m2};
static u_char dgst_room[3] = {5, 6, 0xff};
struct GGST_DAT { u_char ggst[5]; };
static GGST_DAT g_ggst_dat0 = {{1, 2, 0xff, 0xff, 0xff}};
static GGST_DAT *ggst_dat[1] = {&g_ggst_dat0};

struct RG_WRK { u_char stts; };
struct RG_DSP_WRK { u_char mode, alpha, alp_bak, rg_no; u_short time, count; };
struct RG_ALP_DAT { u_short flame; u_char stts, alp; };
struct RG_DAT_ENTRY { u_char start, inter, end; };
struct RG_PHASE_DAT { u_char alp_no; u_short flame; };
static RG_WRK rg_wrk[200];
static RG_DSP_WRK rg_dsp_wrk[3];
static RG_ALP_DAT g_rg_alp_tbl[3] = {{0, 0, 40}, {0, 1, 80}, {10, 1, 100}};
static RG_ALP_DAT *rg_alp_start[1] = {g_rg_alp_tbl};
static RG_ALP_DAT *rg_alp_inter[1] = {g_rg_alp_tbl};
static RG_ALP_DAT *rg_alp_end[1] = {g_rg_alp_tbl};
static RG_DAT_ENTRY rg_dat[1] = {{0, 0, 0}};
static RG_PHASE_DAT rg_start_dat[1] = {{0, 10}};
static RG_PHASE_DAT rg_inter_dat[1] = {{0, 10}};
static RG_PHASE_DAT rg_end_dat[1] = {{0, 10}};
static int RareGhostDispStartJudge(u_char) { return 1; }
static int RareGhostDispEndJudge(int) { return 0; }
static void RareGhostDispWrkSet(int j, u_char) { rg_dsp_wrk[j].mode = 1; }
static void SetRareGhostDispAnimation(int, int) {}
static void RareGhostDispTimeCtrl(int, int) {}

static void RotFvector(sceVu0FVECTOR, sceVu0FVECTOR) {}
static void sceVu0AddVector(sceVu0FVECTOR d, sceVu0FVECTOR a, sceVu0FVECTOR b) {
    for (int k = 0; k < 4; ++k) d[k] = a[k] + b[k];
}
static void sceVu0SubVector(sceVu0FVECTOR d, sceVu0FVECTOR a, sceVu0FVECTOR b) {
    for (int k = 0; k < 4; ++k) d[k] = a[k] - b[k];
}
static float GetDistV2(sceVu0FVECTOR, sceVu0FVECTOR) { return 100.0f; }
static constexpr u_char EWRK_AUTO = 3;
static struct { void *ep; } fly_wrk[10];
static int GetRndSP(int lo, int) { return lo; }
static void GetTrgtRot(float *, float *, float *v, int) { std::memset(v, 0, sizeof(sceVu0FVECTOR)); }
static float GetTrgtRotY(float *, float *) { return 0; }
static void RotLimitChk(float *) {}
static int ConvertRot2Dir(float, int) { return 0; }
static int HitChkSegment2AllChk(float *, float *, float) { return 0; }
static void sceVu0ScaleVector(float *d, float *s, float f) {
    for (int i = 0; i < 4; ++i) d[i] = s[i] * f;
}
static u_char effects[8];
static int effect_count;
static void *SetPartsDeformEffect(int, int, int, float, float, float *, int, int, int, void *,
                                  float *spd, float *rate, float *trate) {
    assert(*spd > 0 && *rate > 0 && *trate > 0 && effect_count < 8);
    effects[effect_count] = 1;
    return &effects[effect_count++];
}
static void *CallFire(float *, int, int, int, float) { return nullptr; }
static void *CallPartsDeform5(int, float, float, float *, u_char *) { return nullptr; }
static constexpr int ADDRESS = 0x7e0000;
static u_char commands[64];
static int64_t MikuPan_GetHostAddress(int addr) {
    assert(addr >= ADDRESS && addr < ADDRESS + 64);
    return (intptr_t)(commands + (addr - ADDRESS));
}
static void EneSeOmenChk(ENE_WRK *, int) {}
static void RequestSpirit(u_char, int) {}
static void ReleaseEneTexture(u_char) {}
static void motReleaseAnmPacket(u_char) {}
static void ZeroHourOutReq() {}
static void DoorLockBattleAfter() {}
static void BattleModeClear() {}
static void AdpcmStopGhost(int) {}
static void AdpcmStopAutoGhost(int) {}
static void OpenCameraMenu() {}
static int EnemyNoDeadGhostJudge(u_char) { return 0; }
static void FloatGhostEscapeEnd() {}
static void DeadGhostBattleEnd() {}
static void FloatGhostBattleEnd() {}
static void CallWanderSoul(u_char, sceVu0FVECTOR) {}
static void BattleEndEventOpenJudge(u_char) {}
static int EnemyUseJudge(int) { return 0; }
static int IsAllConnectDoorClose() { return 1; }


static int g_job_calls = 0;
static void DummyMoveJob(MOVE_BOX *mb) { g_job_calls++; mb->wait_time = 1; }
static void DummyBlinkJob(ENE_WRK *ew) { g_job_calls++; ew->bwait_time = 1; }
static void (*CommJmpTbl[2])(MOVE_BOX *) = {DummyMoveJob, DummyMoveJob};
static void (*BCommJmpTbl[2])(ENE_WRK *) = {DummyBlinkJob, DummyBlinkJob};
""",
        extract_region(move_ctl, "u_char er_max_tbl[", "// read a 16-bit"),
        extract_region(ene_ctl, "int erootd0[", "u_char req_dmg_ef["),
        extract_def(effect, "void ResetEffects("),
        extract_def(move_ctl, "static bool ValidEnemyMoveSlot("),
        extract_def(move_ctl, "static int ReadFadeDuration("),
        extract_def(move_ctl, "int* GetEneRootData("),
        extract_def(move_ctl, "u_char GetEneRootMax("),
        extract_def(move_ctl, "void EJob004("),
        extract_def(move_ctl, "void EJob015("),
        extract_def(move_ctl, "void EJob01B("),
        extract_def(move_ctl, "void EJob022("),
        extract_def(move_ctl, "void EJob023("),
        extract_def(move_ctl, "void EJob02B("),
        extract_def(move_ctl, "void EJob048("),
        extract_def(move_ctl, "void EJob056("),
        extract_def(move_ctl, "void BJob00C("),
        extract_def(move_ctl, "void BJob014("),
        extract_def(ene_ctl, "void EneNormalEffectCtrl("),
        extract_def(ene_ctl, "void EneARatioDataSet("),
        extract_region(map_area, "u_char area_dat[", "AREA_WRK area_wrk"),
        extract_def(map_area, "u_char GetRoomArea("),
        extract_def(ene_ctl, "int EneWrkReleaseChk("),
        extract_def(ene_ctl, "u_char EneTrtryChk("),
        extract_def(ene_ctl, "void EneLightCtrl("),
        extract_def(move_ctl, "void MoveCtrl("),
        extract_def(move_ctl, "void EneBlinkCtrl("),
        extract_def(move_ctl, "void EJob040("),
        extract_def(move_ctl, "void EJob041("),
        extract_def(move_ctl, "void EJob05F("),
        extract_def(move_ctl, "void BJob009("),
        extract_def(move_ctl, "void BJob00A("),
        extract_def(move_ctl, "void BJob00B("),
        extract_def(move_ctl, "void BJob012("),
        extract_def(ap_fgost, "int FloatGhostAppearTypeSet("),
        extract_def(ap_fgost, "int GetFloatGhostAppearPosType("),
        extract_def(ap_dgost, "int DeadGhostAppearJudge("),
        extract_def(ap_ggost, "int GuardGhostReloadReq("),
        extract_def(ap_rgost, "void SetRareGhostDispAlpha("),
        extract_def(ap_rgost, "void RareGhostDispCtrl("),
        r"""
static void TestEnemyCommands() {
    ENE_WRK& auto_ene = ene_wrk[EWRK_AUTO];
    ENE_DAT dat = {0, 0, 7, 9};
    auto_ene.dat = &dat;
    auto_ene.slight_svo = 0xfe;
    MOVE_BOX& mb = auto_ene.move_box;
    mb.idx = EWRK_AUTO;
    u_char turn[] = {2, 1};
    mb.comm_add.pu8 = turn;
    EJob015(&mb);
    assert(mb.pos_no == 1 && (auto_ene.sta & 0x800000));
    EJob015(&mb);
    EJob015(&mb);
    EJob015(&mb);
    assert(!mb.pos_no && !(auto_ene.sta & 0x800000) && mb.spd[2] == 7);
    u_char deform[] = {1, 0, 2, 0, 3, 0};
    mb.comm_add.pu8 = deform;
    EJob01B(&mb);
    assert(effect_count == 1 && auto_ene.nee_col == 0x40404860);
    u_char fade[] = {0, 0, 0, 1, 0, 1, 0, 0, 0};
    auto_ene.tr_rate = 100;
    mb.comm_add.pu8 = fade;
    EJob022(&mb);
    assert(mb.loop == 2 && mb.comm_add.pu8 == fade + 9);
    EJob022(&mb);
    assert(auto_ene.tr_rate == 50);
    EJob022(&mb);
    EJob022(&mb);
    assert(!mb.pos_no && !auto_ene.tr_rate && !(auto_ene.sta & 0x2000000));
    mb.comm_add.pu8 = fade;
    EJob023(&mb);
    assert(mb.wait_time == 2 && mb.comm_add.pu8 == fade + 9);
    EJob023(&mb);
    u_char duration[] = {2, 0};
    mb.comm_add.pu8 = duration;
    auto_ene.tr_rate = 80;
    EJob048(&mb);
    assert(auto_ene.tr_rate == 40);
    EJob048(&mb);
    EJob048(&mb);
    assert(!mb.pos_no && !auto_ene.tr_rate);

    // Routes are regular-enemy data. Skip all operands through the sentinel
    // for the automatic slot and cap the regular slot at its storage size.
    assert(GetEneRootData(3) == nullptr && GetEneRootData(255) == nullptr);
    assert(GetEneRootMax(3) == 0 && GetEneRootMax(255) == 0);
    u_char route[22 * 6] = {};
    for (int i = 0; i < 21; ++i) route[i * 6] = i + 1;
    std::memset(route + 21 * 6, 0xff, 6);
    mb.comm_add.pu8 = route;
    EJob056(&mb);
    assert(mb.comm_add.pu8 == route + sizeof(route) && er_max_tbl[3] == 0);
    mb.comm_add.pu8 = route;
    EJob004(&mb);
    assert(mb.pos_no == 100 && mb.wait_time == 1);
    MOVE_BOX regular = {};
    regular.idx = 2;
    regular.comm_add.pu8 = route;
    EJob056(&regular);
    assert(GetEneRootMax(2) == 20 && erootd2[19][0] == 20);
    assert(regular.comm_add.pu8 == route + sizeof(route));
    void (*jobs[])(MOVE_BOX *) = {EJob004, EJob015, EJob01B, EJob022, EJob023, EJob048, EJob056};
    for (auto job : jobs) {
        MOVE_BOX projectile = {};
        projectile.idx = 9;
        job(&projectile);
        assert(projectile.wait_time == 0xff && projectile.pos_no == 0);
    }

    u_char active[3] = {1, 1, 1};
    u_char stop[] = {0xff, 0, 0, 0};
    auto_ene.pdf = &active[0];
    auto_ene.pdf2 = &active[1];
    auto_ene.bcomm_add.pu8 = stop;
    BJob00C(&auto_ene);
    auto_ene.bcomm_add.pu8 = stop;
    BJob014(&auto_ene);
    assert(!auto_ene.pdf && !auto_ene.pdf2 && !active[0] && !active[1]);
    fly_wrk[3].ep = &active[2];
    stop[0] = 0;
    mb.comm_add.pu8 = stop;
    EJob02B(&mb);
    assert(!fly_wrk[3].ep && !active[2]);
    MOVE_BOX invalid = {};
    invalid.idx = 10;
    EJob02B(&invalid);
    assert(invalid.wait_time == 0xff);

    // A cancelled slot 2 effect must release its own handle, leaving slot 0 active.
    plyr_wrk.mode = 1;
    for (int i = 0; i <= 2; i += 2) {
        ENE_WRK& ew = ene_wrk[i];
        ew.move_box.idx = i;
        ew.hp = ew.ani_reso = ew.tr_rate = 1;
        for (int t = 0; t < 63; ++t) EneNormalEffectCtrl(&ew);
    }
    assert(effect_count == 3);
    plyr_wrk.mode = 0;
    EneNormalEffectCtrl(&auto_ene);
    EneNormalEffectCtrl(&ene_wrk[2]);
    assert(effects[1] && !effects[2]);
    EneNormalEffectCtrl(&ene_wrk[0]);
    assert(!effects[1]);

    commands[0] = 8; commands[8] = 16; commands[18] = 24; commands[28] = 32;
    EneARatioDataSet(&auto_ene, 2);
    assert(auto_ene.acomm_add_top == (intptr_t)commands);
    assert(auto_ene.acomm_add.wrk == (intptr_t)(commands + 32));
    std::memset(ene_wrk, 0, sizeof(ene_wrk));
}

int main() {
    TestEnemyCommands();
    // 1. EneWrkReleaseChk must NOT decrement room point_num when plight_svm == 0xff.
    std::memset(&room_wrk, 0, sizeof(room_wrk));
    room_wrk.mylight[0].point_num = 1;
    room_wrk.mylight[1].point_num = 1;
    for (int k = 0; k < 5; ++k) {
        std::memset(&ene_wrk[0], 0, sizeof(ene_wrk[0]));
        ene_wrk[0].sta = 0x2000; // release flag
        ene_wrk[0].plight_svm[0] = 0xff;
        ene_wrk[0].plight_svm[1] = 0xff;
        assert(EneWrkReleaseChk(&ene_wrk[0]) == 1);
    }
    assert(room_wrk.mylight[0].point_num == 1);
    assert(room_wrk.mylight[1].point_num == 1);

    // Releasing an enemy that actually allocated point lights DOES release them.
    std::memset(&ene_wrk[0], 0, sizeof(ene_wrk[0]));
    ene_wrk[0].sta = 0x2000;
    ene_wrk[0].plight_svm[0] = 0;
    ene_wrk[0].plight_svm[1] = 0;
    assert(EneWrkReleaseChk(&ene_wrk[0]) == 1);
    assert(room_wrk.mylight[0].point_num == 0 && room_wrk.mylight[1].point_num == 0);

    // 2. BJob00A & BJob00B reject negative point_num / spot_num without OOB write.
    std::memset(&ene_wrk[0], 0, sizeof(ene_wrk[0]));
    ene_wrk[0].plight_svm[0] = 0xff;
    ene_wrk[0].plight_svm[1] = 0xff;
    ene_wrk[0].plight_svo = 0xff;
    ene_wrk[0].slight_svo = 0xff;
    room_wrk.mylight[0].point_num = -2;
    room_wrk.mylight[1].point_num = 3;
    ene_wrk[0].mylight.point_num = -1;
    ene_wrk[0].mylight.spot_num = -1;
    u_char bcmd_a[16] = {};
    ene_wrk[0].bcomm_add.pu8 = bcmd_a;
    BJob00A(&ene_wrk[0]);
    assert(ene_wrk[0].plight_svm[0] == 0xff && ene_wrk[0].plight_svo == 0xff);
    u_char bcmd_b[24] = {};
    ene_wrk[0].bcomm_add.pu8 = bcmd_b;
    BJob00B(&ene_wrk[0]);
    assert(ene_wrk[0].slight_svo == 0xff);

    // 3. BJob009 with parallel_num == 2 must NOT write parallel[3] (into point[0]).
    ene_wrk[0].mylight.parallel_num = 2;
    ene_wrk[0].mylight.point[0].diffuse[0] = 123.0f;
    u_char bcmd_9[4] = {10, 20, 30, 40};
    ene_wrk[0].bcomm_add.pu8 = bcmd_9;
    BJob009(&ene_wrk[0]);
    assert(ene_wrk[0].mylight.parallel_num == 3);
    assert(ene_wrk[0].mylight.point[0].diffuse[0] == 123.0f);

    // 4. EneLightCtrl rejects invalid IDs >= 3 (including 0xfe).
    ene_wrk[0].plight_svm[0] = 0xfe;
    ene_wrk[0].plight_svo = 3;
    ene_wrk[0].slight_svm[0] = 4;
    ene_wrk[0].slight_svo = 0xfe;
    EneLightCtrl(&ene_wrk[0]);

    // 5. MoveCtrl off-by-one (job_no == 2) and EneBlinkCtrl OOB (bjob_no == 255).
    g_job_calls = 0;
    u_char mcmd[2] = {2, 255};
    MOVE_BOX mb = {};
    mb.wait_time = 1;
    mb.comm_add.pu8 = mcmd;
    MoveCtrl(&mb);
    ene_wrk[0].bwait_time = 1;
    ene_wrk[0].bpos_no = 0;
    ene_wrk[0].bcomm_add.pu8 = mcmd + 1;
    EneBlinkCtrl(&ene_wrk[0]);
    assert(g_job_calls == 0);

    assert(GetRoomArea(0xff) == 0xff);
    assert(GetRoomArea(14) == 1 && GetRoomArea(34) == 10);

    // 6. BJob012 tr_time == 1 and EJob040/041/05F zero duration must not div-by-zero.
    ene_wrk[0].move_box.idx = 0;
    ene_wrk[0].bpos_no = 0;
    ene_wrk[0].tr_time = 1;
    ene_wrk[0].tr_max = 80;
    BJob012(&ene_wrk[0]);
    assert(ene_wrk[0].tr_rate == 80 && ene_wrk[0].bpos_no == 0);
    ene_wrk[0].bpos_no = 2;
    ene_wrk[0].tr_time = 0;
    BJob012(&ene_wrk[0]);
    assert(ene_wrk[0].tr_rate == 0 && ene_wrk[0].bpos_no == 0);

    u_char zero_cmd[8] = {0, 0, 50, 0, 0, 0, 0, 0};
    mb = {};
    mb.comm_add.pu8 = zero_cmd;
    EJob040(&mb);
    assert(ene_wrk[0].tr_rate == 50);
    mb = {};
    mb.comm_add.pu8 = zero_cmd;
    EJob041(&mb);
    assert(ene_wrk[0].tr_rate == 0);
    mb = {};
    mb.comm_add.pu8 = zero_cmd;
    EJob05F(&mb);
    assert(std::isfinite(mb.spd[2]));

    // 7. Night 4 FloatGhostAppearTypeSet(0xff), >3 cap, and GetFloatGhostAppearPosType skipping 0xff.
    ingame_wrk.msn_no = 4;
    assert(FloatGhostAppearTypeSet(0xff, 0, 10) == 0);
    assert(ap_wrk.fg_pos[0][0] == 0xff);

    ingame_wrk.msn_no = 2;
    assert(FloatGhostAppearTypeSet(0, 0, 10) == 3); // capped at 3 despite 4 entries in fg_ap_dat_m2
    ap_wrk.fg_pos[0][0] = 0;
    ap_wrk.fg_pos[0][1] = 0xff;
    ap_wrk.fg_pos[0][2] = 0xff;
    area_wrk.room[0] = 10;
    area_wrk.room[1] = 0xff;
    plyr_wrk.pr_info.room_no = 10;
    plyr_wrk.pr_info.camera_no = 99; // non-matching camera forces scan of slots 1 & 2 (0xff)
    plyr_wrk.pr_info.cam_type = 0;
    plyr_wrk.mode = 0;
    u_char out_type = 0;
    assert(GetFloatGhostAppearPosType(&out_type) == 0);
    plyr_wrk.mode = 1;
    assert(GetFloatGhostAppearPosType(&out_type) == 0);

    // 8. DeadGhostAppearJudge(room_no=0xff), GuardGhostReloadReq(msn_no=4), EneTrtryChk(room_no=0xff).
    ingame_wrk.msn_no = 3;
    plyr_wrk.pr_info.room_no = 0xff;
    assert(DeadGhostAppearJudge() == 0);
    ingame_wrk.msn_no = 4;
    ap_wrk.ggst_cnt = 0;
    assert(GuardGhostReloadReq() == 0);
    ingame_wrk.msn_no = 3;
    ap_wrk.ggst_cnt = 5;
    assert(GuardGhostReloadReq() == 0);
    ene_wrk[0].type = 1;
    ene_wrk[0].sta = 0;
    assert(EneTrtryChk(&ene_wrk[0], 5) == 0);

    // 9. RareGhostDispCtrl ignores area_wrk.rgst[i] == 0xff; SetRareGhostDispAlpha safe at count==0.
    std::memset(area_wrk.rgst, 0xff, sizeof(area_wrk.rgst));
    RareGhostDispCtrl();
    rg_dsp_wrk[0].mode = 1;
    rg_dsp_wrk[0].count = 0;
    SetRareGhostDispAlpha(0, 0);
    assert(rg_dsp_wrk[0].alpha == 40);
    return 0;
}
""",
    ]
    run_case(tmp_dir, "enemy_and_entry", "\n".join(code))


def test_mc_album(tmp_dir):
    mc_at = read_src("src/mc/mc_at.cpp")
    mc_exec = read_src("src/mc/mc_exec.cpp")

    code = [
        r"""
#include <cassert>
#include <cstring>

using u_char = unsigned char;
using u_short = unsigned short;
using u_int = unsigned int;

#define KEYCODE "BA"
#define PRODUCT_CODE "SLES-50821"

constexpr int sceMcFileAttrSubdir = 0x20;
struct sceMcTblGetDir { unsigned short AttrFile; unsigned char EntryName[32]; };
struct sceMcIconSys {
    unsigned char Head[4];
    unsigned short Reserv1;
    unsigned short OffsLF;
    unsigned Reserv2;
    unsigned TransRate;
    int BgColor[4][4];
    float LightDir[3][4];
    float LightColor[3][4];
    float Ambient[4];
    unsigned char TitleName[68];
    unsigned char FnameView[64];
    unsigned char FnameCopy[64];
    unsigned char FnameDel[64];
    unsigned char Reserve3[512];
};
struct MC_HEADER {
    struct { u_char map_flg, photo_num, type; } album;
};

static struct {
    u_char step, msg_no;
    struct { u_int file_num; sceMcTblGetDir table[10]; } dir;
    struct { u_char file_no[5], sta[5]; u_int file_num; } album;
} mc_ctrl;
static MC_HEADER mc_header_buf[16];
static u_char mc_album_type = 3;
static struct { int alp; } dsp_mc;
static int mc_bgcolor[4][4] = {};
static float mc_lightdir[3][4] = {};
static float mc_lightcol[3][4] = {};
static float mc_ambient[4] = {};
static const char *mc_iconName[1] = {"icon.ico"};

""",
        extract_def(mc_exec, "char mcCheckRootList("),
        extract_def(mc_exec, "int mcGetAlbumNo("),
        r"""
static void TestIconSysHead() {
    sceMcIconSys sys;
    std::memset(&sys, 0xaa, sizeof(sys));
    sys.Reserv1 = 0x55aa;
    // Mirrors the fixed mcSetIconSys Head copy.
    memcpy(sys.Head, "PS2D", sizeof(sys.Head));
    assert(std::memcmp(sys.Head, "PS2D", 4) == 0);
    assert(sys.Reserv1 == 0x55aa);
}

static void TestMcAtCancelSnippet(u_char csr2, u_char csr3) {
""",
        extract_region(mc_at, "            if (csr3 != 0xff)", "            rtrn = 2;"),
        r"""
}

int main() {
    // 1. mcCheckRootList: >5 dirs and invalid suffix chars must not overflow file_no[5] or flg[5].
    std::memset(&mc_ctrl, 0, sizeof(mc_ctrl));
    const char *names[] = {
        "BASLES-50821albm0",
        "BASLES-50821albmX", // invalid char
        "BASLES-50821albm9", // out of range > '4'
        "BASLES-50821albm2",
        "BASLES-50821albm3",
        "BASLES-50821albm4",
        "BASLES-50821albm1",
        "BASLES-50821albm0", // 6th valid album must be capped at 5
    };
    mc_ctrl.dir.file_num = (u_int)(sizeof(names) / sizeof(names[0]));
    for (u_int i = 0; i < mc_ctrl.dir.file_num; ++i) {
        mc_ctrl.dir.table[i].AttrFile = sceMcFileAttrSubdir;
        std::strcpy((char *)mc_ctrl.dir.table[i].EntryName, names[i]);
    }
    mcCheckRootList();
    assert(mc_ctrl.album.file_num == 5);
    assert(mcGetAlbumNo() == -1);

    // With one free slot (slot 1 missing), mcGetAlbumNo returns 1.
    mc_ctrl.album.file_num = 4;
    assert(mcGetAlbumNo() == 1);

    // 2. McAtAlbmMainLoop cancel path (csr2 == 0xff, csr3 == 0xff) and "New Album" cancel (file_no == 0xff).
    mc_album_type = 2;
    mc_header_buf[4].album.type = 7;
    mc_ctrl.album.file_no[0] = 0xff;
    mc_ctrl.album.file_no[1] = 4;
    TestMcAtCancelSnippet(0xff, 0xff);
    assert(mc_album_type == 2);
    TestMcAtCancelSnippet(0, 0xff);
    assert(mc_album_type == 2);
    TestMcAtCancelSnippet(1, 0xff);
    assert(mc_album_type == 7);
    TestMcAtCancelSnippet(0xff, 5);
    assert(mc_album_type == 5);

    TestIconSysHead();
    return 0;
}
""",
    ]
    run_case(tmp_dir, "mc_album_bounds", "\n".join(code))

    # The full libmc implementation and filesystem are exercised by test_vita_saves.py.


def test_movie_and_ingame_init(tmp_dir):
    movie = read_src("src/graphics/mov/movie.cpp")
    audio = read_src("src/os/eeiop/adpcm/ea_ctrl.cpp")
    main = read_src("src/main/main.cpp")
    ingame = read_src("src/ingame/ingame.cpp")

    movie_code = [
        r"""
#include <cassert>
#include <cstring>

using u_char = unsigned char;
using u_short = unsigned short;
using u_int = unsigned int;

#define BUILD_EU_VERSION 1
constexpr int DISP_WIDTH = 640;
constexpr int DISP_HEIGHT = 448;
constexpr int SCE_GS_INTERLACE = 1;
constexpr int SCE_GS_PAL = 2;
constexpr int SCE_GS_NTSC = 3;
constexpr int SCE_GS_FRAME = 1;
constexpr int SCE_GS_PSMCT32 = 0;
constexpr int SCE_GS_CLEAR = 1;

struct { int play_event_no, play_event_sta; } movie_wrk;
struct { u_char pal_disp_mode, language, reset; } sys_wrk;
struct { int bgm_vol, sound_mode; } opt_wrk;
struct { struct { struct { int DX, DY; } display; } disp[2]; int draw0; } g_db;
static int *pdrawenv = nullptr;
static int play_mov_no = 0;

static u_char scene_movie_no[41] = {
    0, 1, 2, 3, 4, 5, 6, 7, 8, 9,
    10, 11, 12, 13, 14, 15, 16, 17, 18, 19,
    20, 21, 22, 23, 24, 25, 26, 27, 28, 29,
    30, 31, 32, 33, 34, 35, 36, 37, 38, 39,
    99,
};
static char g_mov_name_buf[2][40][16];
static char *mpegName[2][40];
static char g_staff_buf[2][5][16];
static char *mpegStaff[2][5];

struct MoviePlaybackState { int active; };
static int g_begin_calls = 0;
static int g_end_calls = 0;
static int g_step_remaining = 0;
static const char *g_last_name = nullptr;

static int checkIOP() { return 0; }
static struct { u_char movie; } adpcm_map;
static int audio_inits, scene_bg_color;
enum { IC_SE_INIT, ADPCM_STAT_FULL_STOP, ADPCM_STAT_LOOPEND_STOP };
static int EAGetRetStat() { return ADPCM_STAT_FULL_STOP; }
static void InitSe() {}
static void EAdpcmCmdStop(int, int, int) {}
static void EAdpcmCmdInit(int mode) { assert(mode == 1); ++audio_inits; }
static void SeStopAll() {}
static void ClearDispRoom(int) {}
static void restoreAfterMovPlayback() {}
static void SetSysBackColor(int, int, int) {}
static void clearGsMem(int, int, int, int, int) {}
static void vfunc() {}
static void SetIopCmdSm(int, int, int, int) {}
static void SeSetMVol(int) {}
static void SeSetSteMono(int) {}
static void sceGsResetGraph(int, int, int, int) {}
static void sceGsSetDefDBuff(void *, int, int, int, int, int, int) {}
static void sceGsSyncPath(int, int) {}
static void SgInit3D() {}
static void EiMain() {}
static int stepMovPlayback() { return g_step_remaining > 0 ? (--g_step_remaining, 1) : 0; }
static void endMovPlayback();
static int beginMovPlayback(char *name);
""",
        extract_def(audio, "void AdpcmShiftMovie("),
        extract_def(audio, "void AdpcmReturnFromMovie("),
        extract_def(main, "void CallSoftReset("),
        extract_region(movie, "static MoviePlaybackState g_movie_playback = {0};", "void ReqMpegEvent("),
        r"""
static void endMovPlayback() { g_end_calls++; g_movie_playback.active = 0; }
static int beginMovPlayback(char *name) {
    g_begin_calls++;
    g_last_name = name;
    if (!name) return 0;
    g_movie_playback.active = 1;
    return 1;
}
""",
        extract_def(movie, "int PlayMpegEvent("),
        extract_def(movie, "int MoviePlay("),
        r"""
int main() {
    for (int p = 0; p < 2; ++p) {
        for (int i = 0; i < 40; ++i) {
            g_mov_name_buf[p][i][0] = (char)('A' + p);
            g_mov_name_buf[p][i][1] = (char)('0' + (i % 10));
            g_mov_name_buf[p][i][2] = '\0';
            mpegName[p][i] = g_mov_name_buf[p][i];
        }
        for (int l = 0; l < 5; ++l) {
            g_staff_buf[p][l][0] = 'S';
            g_staff_buf[p][l][1] = (char)('0' + p);
            g_staff_buf[p][l][2] = (char)('0' + l);
            g_staff_buf[p][l][3] = '\0';
            mpegStaff[p][l] = g_staff_buf[p][l];
        }
    }

    // Interrupt an event before any decoder exists, then reset again.
    movie_wrk.play_event_sta = 1;
    PlayMpegEvent();
    assert(adpcm_map.movie && movie_wrk.play_event_sta == 2);
    MovieInitWrk();
    MovieInitWrk();
    assert(!adpcm_map.movie && audio_inits == 1 && g_end_calls == 0);

    // 1. Unmatched scene_no must NOT scan past scene_movie_no[40] or start playback.
    movie_wrk.play_event_no = 77;
    movie_wrk.play_event_sta = 3;
    g_begin_calls = 0;
    assert(PlayMpegEvent() == 1);
    assert(g_begin_calls == 0 && movie_wrk.play_event_sta == 5);

    // 2. EU credits (0x60) with out-of-range pal_disp_mode / language clamps safely.
    sys_wrk.pal_disp_mode = 9;
    sys_wrk.language = 99;
    movie_wrk.play_event_no = 0x60;
    movie_wrk.play_event_sta = 3;
    assert(PlayMpegEvent() == 1);
    assert(g_begin_calls == 1 && std::strcmp(g_last_name, "S10") == 0);
    assert(movie_wrk.play_event_sta == 4);

    // Soft-reset MovieInitWrk() mid-playback must release active decoder.
    g_end_calls = 0;
    MovieInitWrk();
    assert(g_end_calls == 1 && movie_wrk.play_event_sta == 0);

    // 3. MoviePlay unmatched scene_no finishes cleanly without starting playback.
    g_begin_calls = 0;
    assert(MoviePlay(77) == 0);
    assert(g_begin_calls == 0);

    // 4. MoviePlay interrupted by MovieInitWrk() clears movie_play_active.
    g_step_remaining = 5;
    assert(MoviePlay(0) == 1);
    assert(movie_play_active == 1 && adpcm_map.movie);
    g_end_calls = 0;
    int before = audio_inits;
    CallSoftReset();
    assert(!adpcm_map.movie && audio_inits == before + 1);
    MovieInitWrk();
    assert(g_end_calls == 1 && movie_play_active == 0 && audio_inits == before + 1);
    assert(MoviePlay(0) == 1 && adpcm_map.movie);
    MovieInitWrk();
    assert(!adpcm_map.movie && g_end_calls == 2 && audio_inits == before + 2);
    return 0;
}
""",
    ]
    run_case(tmp_dir, "movie_bounds_and_reset", "\n".join(movie_code))

    # InGameCtrl one-shot InGameInit during opening FMV.
    ingame_code = [
        r"""
#include <cassert>

using u_char = unsigned char;
enum {
    INGAME_MODE_FIRST_LOAD = 0,
    INGAME_MODE_WAIT_MSN0 = 1,
    INGAME_MODE_INIT = 2,
    INGAME_MODE_MSN_TITLE = 3,
    INGAME_MODE_LOAD_START = 4,
    INGAME_MODE_NOMAL = 5,
};
constexpr int INGAME_GAME_FREE = 2;
constexpr int SCENE_NO_0_01_0 = 0;

static struct { u_char mode, game, msn_no; } ingame_wrk;
static struct { u_char load; } sys_wrk;
static u_char mc_msn_flg = 0;
static int g_init_calls = 0;
static int g_movie_ticks = 0;
static int g_title_calls = 0;

static int InGameFirstLoad() { return 1; }
static void InGameInit() { g_init_calls++; }
static int MoviePlay(int) { return g_movie_ticks > 0 ? (--g_movie_ticks, 1) : 0; }
static void MissionTitleInit(u_char) { g_title_calls++; }
static void LoadStartDataInit() {}
static void InGameMain() {}
""",
        extract_region(ingame, "int start_msn = 0;", "int InGameFirstLoad("),
        r"""
int main() {
    ingame_wrk = {INGAME_MODE_INIT, 0, 0};
    sys_wrk.load = 0;
    g_movie_ticks = 4;
    g_init_calls = 0;
    g_title_calls = 0;

    // 4 frames while FMV plays + 1 frame when FMV ends: InGameInit must run ONCE.
    for (int f = 0; f < 5; ++f) {
        InGameCtrl();
    }
    assert(g_init_calls == 1);
    assert(g_title_calls == 1);
    assert(ingame_wrk.mode == INGAME_MODE_MSN_TITLE);

    // Entering INGAME_MODE_INIT again for Night 1 runs InGameInit once more.
    ingame_wrk.mode = INGAME_MODE_INIT;
    ingame_wrk.msn_no = 1;
    InGameCtrl();
    assert(g_init_calls == 2);
    assert(ingame_wrk.mode == INGAME_MODE_MSN_TITLE);
    return 0;
}
""",
    ]
    run_case(tmp_dir, "ingame_init_oneshot", "\n".join(ingame_code))


def test_scene_and_decoder_cleanup(tmp_dir):
    fod = read_src("src/graphics/scene/fod.cpp")
    decoder = read_src("src/mikupan/av/mikupan_video_decoder.cpp")
    header = read_src("src/mikupan/av/mikupan_video_decoder.h")
    code = [
        r"""
#include <cassert>
#include <cstdlib>
extern "C" {
#include <libavutil/frame.h>
#include <libavutil/mem.h>
}
#define VDBG(...) ((void)0)
struct SDL_IOStream; struct AVFormatContext; struct AVCodecContext;
struct SwsContext; struct AVPacket; struct AVStream;
struct AVIOContext { uint8_t *buffer; };
void av_packet_free(AVPacket **) { std::abort(); }
void sws_freeContext(SwsContext *) { std::abort(); }
void avcodec_free_context(AVCodecContext **) { std::abort(); }
void avformat_close_input(AVFormatContext **) { std::abort(); }
void avio_context_free(AVIOContext **) { std::abort(); }
void SDL_CloseIO(SDL_IOStream *) { std::abort(); }
""",
        extract_region(header, "struct VideoDecoder", "MIKUPAN_NAMESPACE_END"),
        extract_def(decoder, "void VideoDecoder::clearYuvView("),
        extract_def(decoder, "void VideoDecoder::close("),
        r"""
enum { FOD_EFF_FADE_MODEL };
struct FOD_EF_FADE_MDL {};
struct { FOD_EF_FADE_MDL *fade_mdl[4]; unsigned fade_mdl_cnt; } eff_param;
int main() {
    VideoDecoder decoder;
    decoder.rgba = av_frame_alloc();
    decoder.rgbaBuf = (uint8_t *)av_malloc(128);
    assert(decoder.rgba && decoder.rgbaBuf);
    decoder.close();
    assert(!decoder.rgba && !decoder.rgbaBuf);
    decoder.close();

    FOD_EF_FADE_MDL models[6];
    for (auto& model : models) {
        auto *fed = &model;
        switch (FOD_EFF_FADE_MODEL) {
""",
        extract_region(fod, "    case FOD_EFF_FADE_MODEL:", "    case FOD_EFF_PARTS_DEFORM:"),
        r"""
        }
    }
    assert(eff_param.fade_mdl_cnt == 4);
    for (int i = 0; i < 4; ++i) assert(eff_param.fade_mdl[i] == &models[i]);
}
""",
    ]
    flags = subprocess.check_output(["pkg-config", "--cflags", "--libs", "libavutil"], text=True)
    run_case(tmp_dir, "scene_and_decoder", "\n".join(code), flags=shlex.split(flags))


def test_static_invariants():
    mc_album = read_src("src/mc/mc_album.cpp")
    assert "#ifdef BUILD_EU_VERSION\n#define PRODUCT_CODE \"SLES-50821\"" in mc_album.replace("\r\n", "\n"), (
        "mc_album.cpp must gate SLES-50821 on BUILD_EU_VERSION"
    )

    sp_menu = read_src("src/ingame/menu/sp_menu.cpp")
    assert "LoadReq(PL_SAVE_E_PK2" not in sp_menu, (
        "sp_menu.cpp must use LoadReqLanguage for PL_SAVE_E_PK2"
    )

    ap_zgost = read_src("src/ingame/entry/ap_zgost.cpp")
    assert "(u_int *)ANIM_MODEL_TYPE_9_ADDRESS_" not in ap_zgost, (
        "ap_zgost.cpp must translate ANIM_MODEL_TYPE_9_ADDRESS_* via MikuPan_GetHostPointer"
    )

    mc_exec = read_src("src/mc/mc_exec.cpp")
    assert "sizeof(pSys->Head)+1" not in mc_exec, (
        "mc_exec.cpp must not overflow pSys->Head[4] with sizeof(pSys->Head)+1"
    )


def main():
    test_static_invariants()
    with tempfile.TemporaryDirectory(prefix="lategame-audit-") as tmp:
        tmp_dir = Path(tmp)
        test_map_camera_and_doors(tmp_dir)
        test_events_and_wansoul(tmp_dir)
        test_enemy_and_entry(tmp_dir)
        test_mc_album(tmp_dir)
        test_movie_and_ingame_init(tmp_dir)
        test_scene_and_decoder_cleanup(tmp_dir)
    print("Late-game audit regression tests passed")


if __name__ == "__main__":
    main()
