// Production functions are extracted by test_vita_cutscene.py. Use real scene
// layouts, scheduler and FOD clock with spies for the renderer and I/O.
#include <cassert>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <initializer_list>
#include "enums.h"
#include "graphics/scene/scene.h"
#include "graphics/graph2d/effect.h"
#include "graphics/graph2d/effect_sub.h"
#include "ingame/event/ev_main.h"
#include "gxm_adaptive.h"

#define __vita__ 1
constexpr float PI = 3.1415927f;
enum { INGAME_STTS_DSP3D_OFF = 0x20, SCENE_NO_1_25_0 = 24 };
struct { struct { int frame_rate_mode; } renderer; } mikupan_configuration;
struct { int game_mode, reset, pal_disp_mode, count; } sys_wrk;
struct { int mode, stts; } ingame_wrk;
struct { int play_event_sta; } movie_wrk;
struct { int mode; } pause_wrk, photo_wrk;
struct { int room_no; } room_wrk;
struct { int one; } pad[1];
int options, load, save, setup, pic_save_flag, furn_disp_flg, mikupan_game_initialized;
bool MikuPan_RmlOptionsIsOpen() { return options; }
bool MikuPan_RmlSaveLoadIsOpen() { return load; }
bool MikuPan_RmlSavePointIsOpen() { return save; }
bool MikuPan_RmlDataSetupIsOpen() { return setup; }

EVENT_WRK ev_wrk;
SCENE_CTRL scene_ctrl[2];
int scn_load_buf_id, scn_now_play_id, realtime_scene_flg, scene_bg_load_flg, change_efbank;
SgCAMERA camera;
FOD_EFF_PARAM eff_param;
FOD_FILE_HDR header;
FOD_CAM_FRAME cam_frame;
struct { FOD_EFF_FRAME header; FOD_EFF_DATA data[24]; } effects;
EFFECT_CONT overlap;
short overlap_passflg[2];
struct { int flow; } eff_focus;
struct { int pass, init, otype, type; } eff_deform;
sceVu0FMATRIX fod_cmn_mtx;
MANMDL_DAT manmdl_dat[64];
HeaderSection model, sub;
SgCOORDUNIT coord;
u_int mpk[] = {2};
struct { u_int *near_sgd, *ss_sgd; } room_addr_tbl[1];
bool mikupan_hidden_game_tick, pending, skip, loading, cg, fade_done, throttled;
int key, interval, ticks, trigger_skip, captures, capture_alpha;
float camera_x;
gxm_pacing::Adaptive scheduler;

struct Counts {
    int poses, mim, cloth, enemy, light, camera, ref, fog, vibrate;
    int blur, mono, contrast, fire, dither, deform, focus, zdepth, flare, fade_frame, rng;
    int fade_queued, queue_depth;
    int audio, leaves, start_leaves, stop_leaves, subtitles, font, messages;
    int mirrors, sorts, shadows, uploads, girls, ghosts, animations, flushes;
    int hidden_coords, hidden_zero_alpha;
    int ig0, ig1, ig2, ig3, stop, finish, restore, release, resets, discards;
} c;
int MikuPan_GPUFullSpeedInBackoff(bool enabled, int room) {
    key = room;
    return enabled && throttled;
}
bool MikuPan_GPUAdaptiveTick(int eligible, int room) {
    assert(room == key);
    return scheduler.begin(eligible != 0, room, 0, eligible == 1);
}
void MikuPan_GPURecordGameTicks(int n, uint64_t) { ticks = n; }
void MikuPan_GPUSetPresentInterval(int n) { interval = n; }
void MikuPan_GPUSetSkipDraw(int s) { skip = s; }
void MikuPan_BeginRenderedTick() { assert(!skip && !mikupan_hidden_game_tick); }
void MikuPan_FinderGyroBeginFrame() {}
void MikuPan_FinderMouseUpdate() {}
void MikuPan_RendererDiscardSkippedTick() { assert(skip); ++c.discards; c.fade_queued = 0; }
uint64_t SDL_GetPerformanceCounter() { return 0; }
int SgShouldPrepareMesh() { return !mikupan_hidden_game_tick || pending; }
int64_t MikuPan_GetHostAddress(int) { return reinterpret_cast<int64_t>(&coord); }
void *MikuPan_GetHostPointer(int) { return nullptr; }
void *GetFileInPak(void *, int i) { assert(i == 1); return &sub; }
void AdvanceHiddenRoomAnimations(HeaderSection *hs) { assert(skip && (hs->kind & 1)); ++c.animations; }
void SceneSetCoordFrame(ANI_CTRL *, u_int, u_int) { ++c.poses; }
void SceneMimSetVertex(ANI_CTRL *, u_int) { ++c.mim; }
void acsClothCtrl(ANI_CTRL *, u_int *, u_int, int) { ++c.cloth; }
void SceneSetEneEffect(SCN_ANM_MDL *) { ++c.enemy; }
void ManmdlSetAlpha(void *, u_char a) { c.hidden_zero_alpha += skip && a == 0; }
void sceVu0UnitMatrix(sceVu0FMATRIX) {}
void sceVu0RotMatrixX(sceVu0FMATRIX, sceVu0FMATRIX, float) {}
void sceVu0RotMatrixY(sceVu0FMATRIX, sceVu0FMATRIX, float) {}
void sceVu0RotMatrixZ(sceVu0FMATRIX, sceVu0FMATRIX, float) {}
float DEG2RAD(float v) { return v * PI / 180; }
float SgSqrtf(float v) { return std::sqrt(v); }
float SgAtan2f(float a, float b) { return std::atan2(a, b); }
float GetRndSP(int, int) { ++c.rng; return 1; }
void sceVu0MulMatrix(sceVu0FMATRIX, sceVu0FMATRIX, sceVu0FMATRIX) {}
void sceVu0ApplyMatrix(sceVu0FVECTOR, sceVu0FMATRIX, sceVu0FVECTOR) {}
void CalcCoordinate(SgCOORDUNIT *, int) { c.hidden_coords += skip; }
void SceneMirrorMdlDraw() {}
void MirrorDraw(SgCAMERA *, u_int *, void (*)()) { assert(SgShouldPrepareMesh()); ++c.mirrors; }
void SgSortUnitKind(void *, int) { assert(SgShouldPrepareMesh()); ++c.sorts; }
void SceneDrawManShadow(SCENE_CTRL *, SCN_ANM_MDL *) { assert(SgShouldPrepareMesh()); ++c.shadows; }
void DrawGirlSubObj(u_int *, u_char) { assert(SgShouldPrepareMesh()); ++c.girls; }
void DrawEneSubObj(u_int *, u_char, u_char) { assert(SgShouldPrepareMesh()); ++c.ghosts; }
void SetManmdlTm2(u_int *, int, char) { assert(SgShouldPrepareMesh()); ++c.uploads; }
void FodSetMyLight(FOD_LIGHT *, char *, float *) { assert(SgShouldPrepareMesh()); }
void FodGetToSgLight(FOD_CTRL *) { ++c.light; }
void FodGetCamData(SgCAMERA *cam, FOD_CTRL *) { cam->p[0] = camera_x; c.camera += cam == &camera; }
void SgSetRefCamera(SgCAMERA *) { ++c.ref; }
void SgSetFog(float, float, float, float, int, int, int) { ++c.fog; }
void SetEnvironment() {}
void SceneLightClear(SCENE_CTRL *) {}
void objInit() {}
void SceneSetVibrate(int, int) { ++c.vibrate; }
void AdpcmScenePreLoadEndPlay(int) { ++c.audio; }
void AdpcmSceneStop() { ++c.stop; }
void SetSubtitles(int type, int scene, u_int frame) {
    assert(type == 0 && scene == SCENE_NO_1_25_0 && frame == scene_ctrl[1].fod_ctrl.now_frame);
    ++c.subtitles;
}
void SendFontTex() { ++c.font; }
void MakeMovMes() { ++c.messages; }
void FinishSubtitlesSys() { ++c.finish; }
sceVu0FVECTOR *SceneGetMdlWaistPos(ANI_CTRL *, u_short) { return &camera.p; }
void StopFallenEffect() { ++c.stop_leaves; }
void CallFallenEffect(float *, int, int, int) { ++c.start_leaves; }
void FallenObjects() { ++c.leaves; }
void FallenObjectsDraw() { assert(!skip); ++c.flushes; }
void mimClearAllVertex(ANI_CTRL *) {}
void mimInitWeight(ANI_CTRL *) {}
void SetEneVram(u_int *, int offset) { assert(offset < 0); ++c.release; }
void SetTextureAfterScene() { ++c.restore; }
void mimLNigiriReq(int, int) {}
void ChangeMonochrome(int) { ++c.mono; }
void ResetEffects(void *p) { static_cast<EFFECT_CONT *>(p)->dat.uc8[0] = 0; ++c.resets; }
void *SetZDepthEffect(int) { ++c.zdepth; return nullptr; }
void *SetDitherEffect(int, int, float, float, int, int, u_int, u_int, u_int) { ++c.dither; return nullptr; }
void *SetBlurEffect(int, int, u_char *, u_int, u_int, float, float) { ++c.blur; return nullptr; }
void *SetDeformEffect(int, int, int, u_int, u_int, u_int) { ++c.deform; return nullptr; }
void *SetFocusEffect(int, int) { ++c.focus; return nullptr; }
void *SetContrastEffect(int, int, int, int) { ++c.contrast; return nullptr; }
void *SetFadeFrameEffect(int, int, u_int) { ++c.fade_frame; return nullptr; }
void *SetRenzFlareEffect(int, int, void *, void *) { ++c.flare; return nullptr; }
void *SetFireEffect(int, int, void *, int, int, int, float, int, int, int, float) { ++c.fire; return nullptr; }
void MikuPan_GetFullScreenHalfExtent(float *x, float *y) { *x = 320; *y = 224; }
void MikuPan_BeginLate2DOverlayQueue() { ++c.queue_depth; }
void MikuPan_EndLate2DOverlayQueue() { --c.queue_depth; }
void SceneSetSquare(int pri, float, float, float, float, u_char, u_char, u_char, u_char alpha) {
    assert(c.queue_depth == 1 && pri == 16 && alpha == 76);
    ++c.fade_queued;
}
void *SetPartsDeformEffect(int, int, u_int, float, float, void *, u_int, u_int, u_int,
                           float *, float *, float *, float *) { return &overlap; }
void *SetOverlapEffect(int flag, int volume) {
    overlap.dat.uc8[0] = EF_OVERLAP;
    overlap.dat.uc8[1] = flag;
    overlap.dat.uc8[2] = volume;
    return &overlap;
}
void SubFocus(int) {}
int MikuPan_CapturePauseScreen(int) { assert(!skip && c.sorts); ++captures; return 1; }
int MikuPan_RenderPauseScreen(int, int, int, int, u_char a) { assert(!skip); capture_alpha = a; return 1; }
void LocalCopyLtoB2(int, int) { assert(false); }
void LocalCopyBtoL(int, int) { assert(false); }
void SetTexDirectS2(int, SPRITE_DATA *, DRAW_ENV *, int) { assert(false); }

int SceneAllLoad(int, u_int *) { return !loading; }
int SceneDecisionMovie(int) { return cg; }
void EventLoadDataInit() {}
int EventLoadData(int) { return !loading; }
u_int *SceneDataLoadReq(int, u_int *) { return nullptr; }
int SceneDataLoadWait() { return !loading; }
int SceneFadeOut() { return fade_done; }
void ReqMpegEvent(short) { movie_wrk.play_event_sta = 1; }
void SeStopAndBackup() {}
void AdpcmMapNoUse() {}
void SetRenewDoorAddrForMovie() {}
void SetSysBackColor(int, int, int) {}
void Init3D() {}
void gra2dDraw(int);
void MikuPan_RunGameTick();

#include "cutscene.inc"

void gra2dDraw(int pass) {
    switch (pass) {
        case GRA2D_CALL_IG0E:
            ++c.ig0;
            InitEffectScrEF();
            break;
        case GRA2D_CALL_IG1E: assert(c.ig0 == ++c.ig1); break;
        case GRA2D_CALL_IG2: assert(c.ig1 == ++c.ig2 && !c.restore); break;
        case GRA2D_CALL_IG3:
            ++c.ig3;
            if (overlap.dat.uc8[0] == EF_OVERLAP) SetOverRap(&overlap);
            break;
        default: assert(false);
    }
}

void MikuPan_RunGameTick() {
    assert(skip == mikupan_hidden_game_tick);
    pad[0].one = ++sys_wrk.count == trigger_skip ? 0x800 : 0;
    EventSceneCtrl(SCENE_NO_1_25_0);
    gra2dDraw(GRA2D_CALL_IG3);
}

static SCENE_CTRL &start(int mode = MIKUPAN_FRAME_FULL_30) {
    c = {};
    scheduler.reset();
    sys_wrk = {GAME_MODE_INGAME, 0, 1, 0};
    ingame_wrk = {INGAME_MODE_EVENT, 0x28};
    ev_wrk.movie_on = 4;
    mikupan_configuration.renderer.frame_rate_mode = mode;
    mikupan_game_initialized = 1;
    trigger_skip = captures = capture_alpha = realtime_scene_flg = scn_now_play_id = 0;
    change_efbank = 0;
    overlap_passflg[0] = overlap_passflg[1] = 0;
    overlap_alpha = camera_x = 0;
    camera = {};
    loading = cg = fade_done = pending = false;
    scene_bg_load_flg = scn_load_buf_id = 1;
    eff_param = {};
    effects = {};
    effects.header.size = sizeof(effects);
    SCENE_CTRL &sc = scene_ctrl[1];
    sc = {};
    sc.cam = &camera;
    sc.init_flg = sc.count_flg = sc.mirror_flg = 1;
    sc.scene_no = SCENE_NO_1_25_0;
    auto &fc = sc.fod_ctrl;
    fc.eff_frame = fc.eff_frame_top = &effects.header;
    fc.cam_frame = fc.cam_frame_top = &cam_frame;
    fc.eff_file_hdr = fc.cam_file_hdr = fc.lit_file_hdr = &header;
    fc.now_frame = 1;
    fc.frame_max = 60;
    fc.resolution = 2;
    model.kind = 3;
    sub.kind = 1;
    model.blocks = 2;
    auto *base = reinterpret_cast<u_int *>(&model);
    room_addr_tbl[0] = {base, base};
    SCN_ANM_MDL actor{};
    actor.mdl_addr = actor.mdl_anm.base_p = base;
    actor.mdl_anm.mpk_p = mpk;
    actor.disp_flg = 1;
    actor.mdl_alpha = 0x80000046;
    sc.man_mdl_num = 3;
    sc.man_mdl[0] = sc.man_mdl[1] = sc.man_mdl[2] = actor;
    sc.man_mdl[2].mdl_no = M030_SAKKAGE;
    static SCN_ENE_EFCT enemy;
    sc.man_mdl[1].ene_efct = &enemy;
    sc.man_mdl_tex[1] = 0x2d00;
    manmdl_dat[0].scale = manmdl_dat[M030_SAKKAGE].scale = 1;
    sc.item_num = sc.furn_num = sc.door_num = 1;
    sc.item_mdl[0] = sc.furn_mdl[0] = sc.door_mdl[0] = actor;
    sc.furn_mdl[0].mdl_no = 140;
    return sc;
}

static void gates(int mode) {
    start(mode);
    for (int event : {INGAME_MODE_EVENT, INGAME_MODE_SPECIAL_EVENT}) {
        ingame_wrk.mode = event;
        for (int *gate : {&sys_wrk.reset, &movie_wrk.play_event_sta, &pause_wrk.mode,
                          &photo_wrk.mode, &pic_save_flag, &options, &load, &save, &setup}) {
            assert(MikuPan_FullSpeedEligible());
            *gate = 1;
            assert(!MikuPan_FullSpeedEligible());
            *gate = 0;
        }
        for (int state = 0; state <= 5; ++state) {
            ev_wrk.movie_on = state;
            ingame_wrk.stts = 0;
            assert(MikuPan_FullSpeedEligible() == (state == 0 || state == 1 || state == 2 || state == 4));
            ingame_wrk.stts = 0x28;
            assert(MikuPan_FullSpeedEligible() == (state == 4));
            furn_disp_flg = 1;
            assert(MikuPan_FullSpeedEligible() == (state == 0 || state == 4));
            furn_disp_flg = 0;
        }
        ev_wrk.movie_on = 4;
    }
    for (int menu : {INGAME_MODE_PAUSE, INGAME_MODE_MENU, INGAME_MODE_SPD_MAP, INGAME_MODE_SPD_OPT,
                     INGAME_MODE_SAVE_POINT, INGAME_MODE_LOAD_START, INGAME_MODE_MSN_TITLE,
                     INGAME_MODE_PHOTO_AFTER, INGAME_MODE_INTER_MSN, INGAME_MODE_ENDING}) {
        ingame_wrk.mode = menu;
        assert(!MikuPan_FullSpeedEligible());
    }
    ingame_wrk.mode = INGAME_MODE_EVENT;
    sys_wrk.game_mode = GAME_MODE_OUTGAME;
    assert(!MikuPan_FullSpeedEligible());
    sys_wrk.game_mode = GAME_MODE_INGAME;
    mikupan_game_initialized = 0;
    assert(!MikuPan_FullSpeedEligible());
    mikupan_game_initialized = 1;
    throttled = true;
    // Voiced cutscenes ignore 30 FPS backoff; normal gameplay honors it.
    assert(MikuPan_FullSpeedEligible());
    ev_wrk.movie_on = 0;
    ingame_wrk.stts = 0;
    assert(MikuPan_FullSpeedEligible() == (mode == MIKUPAN_FRAME_ADAPTIVE_60));
    ev_wrk.movie_on = 4;
    ingame_wrk.stts = 0x28;
    throttled = false;
    assert(MikuPan_FullSpeedEligible());
    const int scene_key = key;
    for (int room = 0; room < 256; ++room) {
        room_wrk.room_no = room;
        ev_wrk.movie_on = 4;
        assert(MikuPan_PacingKey() == scene_key);
        ev_wrk.movie_on = 0;
        assert(MikuPan_PacingKey() == room && room != scene_key);
    }
    ev_wrk.movie_on = 4;
    mikupan_configuration.renderer.frame_rate_mode = MIKUPAN_FRAME_VARIABLE;
    assert(!MikuPan_FullSpeedEligible());
}

static void transitions() {
    start();
    ev_wrk.movie_on = ingame_wrk.stts = 0;
    EventSceneCtrl(24);
    assert(ev_wrk.movie_on == 2 && MikuPan_FullSpeedEligible());
    ingame_wrk.stts = 0x28;
    assert(!MikuPan_FullSpeedEligible());
    fade_done = true;
    EventSceneCtrl(24);
    assert(ev_wrk.movie_on == 4 && MikuPan_FullSpeedEligible());
    start();
    ev_wrk.movie_on = 0;
    loading = true;
    EventSceneCtrl(24);
    assert(ev_wrk.movie_on == 0 && !MikuPan_FullSpeedEligible());
    loading = false;
    EventSceneCtrl(24);
    assert(ev_wrk.movie_on == 4 && MikuPan_FullSpeedEligible());
    ev_wrk.movie_on = ingame_wrk.stts = 0;
    cg = true;
    EventSceneCtrl(24);
    assert(ev_wrk.movie_on == 1 && MikuPan_FullSpeedEligible());
    ingame_wrk.stts = 0x28;
    assert(!MikuPan_FullSpeedEligible());
    fade_done = true;
    EventSceneCtrl(24);
    assert(ev_wrk.movie_on == 3 && !MikuPan_FullSpeedEligible());
    movie_wrk.play_event_sta = 0;
    assert(!MikuPan_FullSpeedEligible());
    assert(EventSceneCtrl(24) == 2 && ev_wrk.movie_on == 0);
}

static void pair(int mode) {
    auto &sc = start(mode);
    if (mode == MIKUPAN_FRAME_ADAPTIVE_60) {
        assert(!scheduler.begin(true, MikuPan_PacingKey(), 0));
        scheduler.displayed(scheduler.ticket(), true, 1);
        scheduler.displayed(scheduler.ticket(), true, 2);
    }
    run_frame();
    assert(ticks == 2 && interval == (mode == MIKUPAN_FRAME_FULL_30 ? 2 : 1));
    assert(c.discards == 1 && sc.fod_ctrl.now_frame == 2 && sc.fod_ctrl.now_reso == 0);
    assert(c.ig0 == 2 && c.ig1 == 2 && c.ig2 == 2 && c.ig3 == 2);
    assert(c.audio == 1 && c.light == 1 && c.camera == 1 && c.ref == 2 && c.fog == 2);
    assert(c.poses == 12 && c.mim == 12 && c.cloth == 6 && c.enemy == 2 && c.vibrate == 2);
    assert(c.subtitles == 2 && c.font == 2 && c.messages == 2);
    assert(c.leaves == 2 && c.start_leaves == 1 && c.flushes == 1);
    assert(c.mirrors == 1 && c.shadows == 1 && c.sorts == 8 && c.animations == 10);
    assert(c.hidden_coords == 7 && c.hidden_zero_alpha == 1);
    assert(c.girls == 1 && c.ghosts == 1 && c.uploads == 1);
    assert(sc.man_mdl[0].mdl_alpha == 70 && sc.furn_mdl[0].mdl_alpha == 70);
    // Without a mirror, the hidden tick skips the near-room CalcCoordinate.
    c.hidden_coords = 0;
    sc.mirror_flg = 0;
    if (mode == MIKUPAN_FRAME_ADAPTIVE_60) {
        scheduler.displayed(scheduler.ticket(), true, 2);
    }
    run_frame();
    assert(ticks == 2 && c.hidden_coords == 6);
}

static void endings() {
    for (bool skip_scene : {false, true}) for (int tick : {1, 2}) {
        auto &sc = start();
        sc.fod_ctrl.now_frame = 20;
        if (skip_scene) trigger_skip = tick;
        else {
            sc.fod_ctrl.frame_max = 20;
            sc.fod_ctrl.now_reso = 2 - tick;
        }
        EFFECT_CONT persistent{};
        sc.man_mdl[0].efct_addr[0] = &persistent;
        run_frame();
        assert(c.ig0 == tick && c.ig3 == 2 && c.finish == 1 && c.restore == 1 && c.release == 1);
        assert(c.stop == int(skip_scene) && c.stop_leaves == 1 && c.resets == 1);
        assert(!sc.init_flg && !realtime_scene_flg && !sc.man_mdl[0].efct_addr[0]);
        assert(ev_wrk.movie_on == (tick == 1 ? 0 : 5) && !MikuPan_FullSpeedEligible());
    }
    auto &sc = start();
    sc.fod_ctrl.now_frame = 20;
    loading = true;
    trigger_skip = 1;
    run_frame();
    assert(!c.stop && !c.restore && ev_wrk.movie_on == 4);
    loading = false;
    sc.fod_ctrl.now_frame = 10;
    trigger_skip = 3;
    run_frame();
    assert(!c.stop && !c.restore && ev_wrk.movie_on == 4);
}

static void crossfade() {
    // Gameplay fade (movie_on == 2, change_efbank == 0) must keep an active overlap.
    start();
    ev_wrk.movie_on = 2;
    overlap_passflg[0] = 1;
    InitEffectScrEF();
    assert(overlap_passflg[1] == 1 && overlap_passflg[0] == 0);

    // Chained scene with zero camera displacement relies on InitEffectScrEF's reset.
    auto &sc = start();
    overlap_passflg[0] = 1;
    overlap_position[0] = overlap_position[1] = overlap_position[2] = 0.0f;
    effects.data[0].dither.efct_id = FOD_EFF_CROSS_FADE;
    effects.data[0].cross_f.volume = 4;
    camera_x = 0;
    assert(SceneNeedsOverlapCapture() && camera.p[0] == 0 && !overlap.dat.uc8[0]);
    run_frame();
    assert(ticks == 1 && interval == 1 && captures == 1 && capture_alpha == 128);
    assert(!overlap.dat.uc8[0]);
    scn_load_buf_id = 0;
    run_frame();
    assert(ticks == 2 && captures == 1 && capture_alpha == 64 && c.resets == 3);
    run_frame();
    assert(!overlap_alpha && captures == 1);
    camera_x += 129;
    assert(sc.fod_ctrl.now_reso == 1 && !SceneNeedsOverlapCapture());
    sc.fod_ctrl.now_reso = 0;
    camera_x -= 0.5f;
    assert(!SceneNeedsOverlapCapture());
    camera_x += 0.5f;
    effects.header.size = sizeof(FOD_EFF_FRAME);
    assert(!SceneNeedsOverlapCapture());
    // Fixed parts-deform payload slots must not spoof FOD_EFF_CROSS_FADE.
    FOD_EFF_DATA pdf_trip[3]{};
    pdf_trip[0].dither.efct_id = 18;
    pdf_trip[1].dither.efct_id = FOD_EFF_CROSS_FADE;
    eff_param.fix_eff_num = 3;
    eff_param.fix[0] = &pdf_trip[0];
    eff_param.fix[1] = &pdf_trip[1];
    eff_param.fix[2] = &pdf_trip[2];
    assert(!SceneNeedsOverlapCapture());
    eff_param.fix_eff_num = 1;
    eff_param.fix[0] = &effects.data[0];
    run_frame();
    assert(ticks == 1 && captures == 2 && capture_alpha == 128);

    // A skip restores tmp_cam before IG32. Its large displacement must
    // never cause an extra copy from a discarded tick.
    run_frame();
    run_frame();
    sc.fod_ctrl.now_frame = 20;
    trigger_skip = sys_wrk.count + 1;
    run_frame();
    assert(c.stop == 1 && captures == 2 && !overlap.dat.uc8[0]);

    // Adaptive 60 FPS preserves its owed catch-up tick across a suppressed capture.
    auto &asc = start(MIKUPAN_FRAME_ADAPTIVE_60);
    effects.data[0].dither.efct_id = FOD_EFF_CROSS_FADE;
    effects.data[0].cross_f.volume = 4;
    assert(!scheduler.begin(true, MikuPan_PacingKey(), 0));
    scheduler.displayed(scheduler.ticket(), true, 1);
    scheduler.displayed(scheduler.ticket(), true, 2); // 1 owed catch-up tick
    run_frame();
    assert(ticks == 1 && captures == 1 && scheduler.ticket() != 0);
    run_frame();
    assert(ticks == 2 && captures == 1 && asc.fod_ctrl.now_frame == 2);
}

static void commands() {
    auto &sc = start();
    effects.header.mono = effects.header.zdepth = 1;
    int i = 0;
    for (int id : {FOD_EFF_BLUR_NORMAL, FOD_EFF_BLUR_BLACK, FOD_EFF_BLUR_WHITE,
                   FOD_EFF_DITHER, FOD_EFF_DEFORM, FOD_EFF_FOCUS, FOD_EFF_CONTRAST1,
                   FOD_EFF_CONTRAST2, FOD_EFF_CONTRAST3, FOD_EFF_FADE_FRAME,
                   FOD_EFF_FIRE, FOD_EFF_FIX_FIRE, FOD_EFF_SHIBATA})
        effects.data[i++].dither.efct_id = id;
    effects.data[i++].fade_scr = {FOD_EFF_FADE_SCREEN, {}, 255, 255, 255, 76};
    effects.data[i++].fade_mdl = {FOD_EFF_FADE_MODEL, 55, {}, {'f'}, 140};
    effects.data[i++].enemy = {FOD_EFF_ENEMY, {}, {'m','0','3','0'}};
    effects.data[i].dither.efct_id = FOD_EFF_LENZ_FLARE;
    effects.data[i+2].dither.efct_id = FOD_EFF_PARTS_DEFORM;
    run_frame();
    assert(c.mono == 1 && c.zdepth == 2 && c.dither == 2 && c.deform == 2 && c.focus == 2);
    assert(c.blur == 6 && c.contrast == 6 && c.fire == 4 && c.flare == 2 && c.rng == 2);
    assert(c.fade_frame == 2 && c.fade_queued == 1 && !c.queue_depth);
    assert(sc.furn_mdl[0].mdl_alpha == 55 && eff_param.mdl_efct_sw[0] == 30);
    effects.header.mono = 0;
    effects.header.size = sizeof(FOD_EFF_FRAME);
    run_frame();
    assert(c.mono == 2 && !eff_param.fade_mdl_cnt && eff_param.mdl_efct_sw[0] == -1);
    assert(!c.fade_queued && c.rng == 2 && c.fire == 4);
    for (int flow : {0, 3}) {
        EFFECT_CONT focus{};
        focus.dat.uc8[0] = EF_FOCUS;
        focus.dat.uc8[1] = 1;
        focus.dat.uc8[2] = flow == 3 ? 0 : 64;
        eff_focus.flow = flow;
        SetFocus1(&focus);
        assert(!focus.dat.uc8[0]);
    }
}

int main() {
    for (int mode : {MIKUPAN_FRAME_FULL_30, MIKUPAN_FRAME_ADAPTIVE_60}) {
        gates(mode);
        pair(mode);
    }
    transitions();
    endings();
    crossfade();
    commands();
    start();
    pending = true;
    run_frame();
    assert(c.sorts == 16 && c.uploads == 2 && !c.animations);
    auto &sc = start();
    sys_wrk.pal_disp_mode = 0;
    for (int i = 0; i < 5; ++i) run_frame();
    assert(sc.fod_ctrl.now_frame == 7 && c.audio == 1 && c.subtitles == 10);
    std::puts("Vita SCN pacing, transitions, effects, animation, skips and teardown passed");
}
